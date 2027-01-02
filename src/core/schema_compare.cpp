#include "quesail/schema_compare.hpp"
#include "firebird_schema_compare.hpp"
#include "mariadb_schema_compare.hpp"
#include "postgres_view_comments.hpp"
#include "quesail/i18n.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/er_model.hpp"
#include "quesail/table_design.hpp"
#include <QHash>
#include <QQueue>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>
namespace quesail {
namespace {
using K = DatabaseKind;
QString normalizeName(const QString &name, bool caseInsensitive) { return caseInsensitive ? name.toCaseFolded() : name; }

// Keep MySQL's legacy and explicit three-byte UTF-8 names equivalent.
// Do not assume the same alias policy on compatible servers.
bool sameEncodingName(const QString &a, const QString &b, DatabaseKind source, DatabaseKind target) {
    if (a.compare(b, Qt::CaseInsensitive) == 0)
        return true;
    if (source != K::MySQL || target != K::MySQL)
        return false;
    const auto canonical = [](QString name) {
        name = name.toLower();
        if (name == "utf8" || name.startsWith("utf8_"))
            name.insert(4, "mb3");
        return name;
    };
    return canonical(a) == canonical(b);
}

QString effectiveSchema(const er::Project &project, const TableDefinition &table) {
    if (!table.node.schema.isEmpty())
        return table.node.schema;
    if (isMySqlFamily(project.driver))
        return project.database.isEmpty() ? project.schema : project.database;
    return project.schema;
}

QString effectiveTargetSchema(const ConnectionProfile &target, const QString &schema) {
    if (!schema.isEmpty())
        return schema;
    if (target.driver == K::SQLite)
        return QStringLiteral("main");
    return target.database;
}

bool supportsTransactionalDdl(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind) ||
           (usesNativePostgres(kind) && !isDistributedPostgres(kind)) ||
           kind == K::SQLServer || kind == K::DuckDb || kind == K::OpenGauss ||
           kind == K::Firebird || kind == K::Db2 || kind == K::Derby ||
           usesPostgresTableDesignJdbc(kind);
}

QStringList extractForeignKeyTargets(const TableDefinition &table) {
    QStringList targets;
    QSet<QString> seen;
    for (const auto &obj : table.objects) {
        if (obj.kind != TableObjectKind::ForeignKey || obj.referenceTable.isEmpty())
            continue;
        const QString key = obj.referenceTable.toCaseFolded();
        if (!seen.contains(key)) {
            seen.insert(key);
            targets.append(obj.referenceTable);
        }
    }
    return targets;
}

QString formatColumnSummary(const TableColumn &col) {
    QStringList parts{col.type};
    parts << (col.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
    if (col.primaryKey > 0)
        parts << QStringLiteral("PK(%1)").arg(col.primaryKey);
    if (!col.defaultExpression.trimmed().isEmpty())
        parts << QStringLiteral("DEFAULT %1").arg(col.defaultExpression.trimmed());
    if (col.autoIncrement)
        parts << QStringLiteral("AUTO_INCREMENT");
    return parts.join(QStringLiteral(" "));
}

QString formatObjectSummary(const TableObject &obj) {
    switch (obj.kind) {
    case TableObjectKind::Index: {
        QStringList parts;
        parts << (obj.unique ? QStringLiteral("UNIQUE") : QStringLiteral("INDEX"));
        if (!obj.expression.trimmed().isEmpty())
            parts << QStringLiteral("(%1)").arg(obj.expression.trimmed());
        else if (!obj.columns.isEmpty())
            parts << QStringLiteral("(%1)").arg(obj.columns.join(QStringLiteral(", ")));
        if (!obj.predicate.trimmed().isEmpty())
            parts << QStringLiteral("WHERE %1").arg(obj.predicate.trimmed());
        return parts.join(QStringLiteral(" "));
    }
    case TableObjectKind::ForeignKey:
        return QStringLiteral("(%1) -> %2(%3) [DELETE %4, UPDATE %5]")
            .arg(obj.columns.join(QStringLiteral(", ")),
                 obj.referenceTable,
                 obj.referenceColumns.join(QStringLiteral(", ")),
                 obj.onDelete,
                 obj.onUpdate);
    case TableObjectKind::Check:
        return QStringLiteral("CHECK (%1)").arg(obj.expression.trimmed());
    case TableObjectKind::Trigger:
        return obj.sql.simplified().left(160);
    }
    return {};
}

// Compare SQL fragments without changing the content of string literals,
// quoted identifiers or comments. A line break ending a comment is significant.
QString comparableSql(const QString &text, DatabaseKind dialect, bool foldWords = false) {
    if (text.isEmpty())
        return {};
    const auto bytes = text.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), std::size_t(bytes.size())), scriptDialect(dialect));
    if (!lexed.diagnostics.empty() || lexed.tokens.empty())
        return text.trimmed();
    QString result;
    result.reserve(text.size());
    std::size_t offset = 0;
    bool afterComment = false;
    for (const auto &token : lexed.tokens) {
        if (offset && token.begin > offset) {
            const std::string_view gap(bytes.constData() + offset, token.begin - offset);
            result += afterComment && gap.find_first_of("\r\n") != std::string_view::npos ? '\n' : ' ';
        }
        const auto part = QString::fromUtf8(bytes.constData() + token.begin, int(token.end - token.begin));
        result += foldWords && token.kind == sql::TokenKind::Word ? part.toCaseFolded() : part;
        offset = token.end;
        afterComment = token.kind == sql::TokenKind::Comment;
    }
    return result;
}

// Replacing these index classes by a normal B-tree changes what can be
// indexed, even if physical table options are excluded from comparison.
bool specializedIndex(const TableObject &obj) {
    const auto method = obj.method.trimmed().toUpper();
    return method == "SPATIAL" || method == "BITMAP" || method == "FULLTEXT";
}

QString normalizedIndexExpression(const TableObject &obj, DatabaseKind dialect, bool caseInsensitive) {
    const QString expr = obj.expression.trimmed();
    if (!expr.isEmpty()) {
        try {
            const auto ids = parseIdentifierList(expr, dialect);
            if (!ids.isEmpty()) {
                QStringList norm;
                norm.reserve(ids.size());
                for (const auto &id : ids)
                    norm.append(normalizeName(id, caseInsensitive));
                return norm.join(QStringLiteral(", "));
            }
        } catch (const std::exception &) {
        }
        return comparableSql(expr, dialect, caseInsensitive);
    }
    if (!obj.columns.isEmpty()) {
        QStringList norm;
        norm.reserve(obj.columns.size());
        for (const auto &col : obj.columns)
            norm.append(normalizeName(col, caseInsensitive));
        return norm.join(QStringLiteral(", "));
    }
    return {};
}

QString normalizedViewQuery(const TableDefinition &view, DatabaseKind dialect) {
    const QString raw = view.rawSql.trimmed();
    if (raw.isEmpty())
        return {};
    try {
        return comparableSql(er::viewBody(raw, dialect), dialect);
    } catch (const std::exception &) {
        return comparableSql(raw, dialect);
    }
}

QStringList normalizedIdentifierList(const QStringList &items, bool caseInsensitive) {
    QStringList out;
    out.reserve(items.size());
    for (const auto &item : items)
        out.append(normalizeName(item, caseInsensitive));
    return out;
}

void compareTableProperties(const TableDefinition &src, const TableDefinition &dst,
                            DatabaseKind srcDialect, DatabaseKind dstDialect,
                            const QString &srcSchema, const QString &dstSchema,
                            const SchemaCompareOptions &options,
                            bool renamed,
                            QVector<SchemaPropertyDiff> &out) {
    const auto differentSql = [&](const QString &a, const QString &b, bool foldWords = false) {
        return a != b && comparableSql(a, srcDialect, foldWords) != comparableSql(b, dstDialect, foldWords);
    };
    if (renamed)
        out.push_back({QStringLiteral("表名"), src.node.object, dst.node.object});

    const QString kind = src.node.kind.isEmpty() ? QStringLiteral("table") : src.node.kind;
    if (kind == QLatin1String("view")) {
        const QString srcBody = normalizedViewQuery(src, srcDialect);
        const QString dstBody = normalizedViewQuery(dst, dstDialect);
        if (srcBody != dstBody)
            out.push_back({QStringLiteral("视图定义"), srcBody, dstBody});
        if (!options.ignoreComments && src.comment != dst.comment)
            out.push_back({QStringLiteral("视图注释"), src.comment, dst.comment});
        if (!options.ignoreComments && design::supportsPostgresViewComments(dstDialect)) {
            QHash<QString,QString> comments;
            for (const auto &column : dst.columns)
                if (!column.comment.isEmpty()) comments.insert(column.name, column.comment);
            for (const auto &column : src.columns) {
                const auto prior = comments.value(column.name);
                if (column.comment != prior)
                    out.push_back({quesail::trText(QStringLiteral("字段 %1.注释")).arg(column.name), column.comment, prior});
            }
        }
        return;
    }

    if (!options.ignoreComments && src.comment != dst.comment)
        out.push_back({QStringLiteral("表注释"), src.comment, dst.comment});

    if (!options.ignoreTableOptions) {
        if (src.engine.compare(dst.engine, Qt::CaseInsensitive) != 0)
            out.push_back({QStringLiteral("存储引擎"), src.engine, dst.engine});
        if (!sameEncodingName(src.charset, dst.charset, srcDialect, dstDialect))
            out.push_back({QStringLiteral("字符集"), src.charset, dst.charset});
        if (!sameEncodingName(src.collation, dst.collation, srcDialect, dstDialect))
            out.push_back({QStringLiteral("排序规则"), src.collation, dst.collation});
        if (src.rowFormat.compare(dst.rowFormat, Qt::CaseInsensitive) != 0)
            out.push_back({QStringLiteral("行格式"), src.rowFormat, dst.rowFormat});
        if (src.tablespace != dst.tablespace)
            out.push_back({QStringLiteral("表空间"), src.tablespace, dst.tablespace});
        if (src.withoutRowid != dst.withoutRowid)
            out.push_back({QStringLiteral("WITHOUT ROWID"),
                           src.withoutRowid ? QStringLiteral("是") : QStringLiteral("否"),
                           dst.withoutRowid ? QStringLiteral("是") : QStringLiteral("否")});
        if (src.strict != dst.strict)
            out.push_back({QStringLiteral("STRICT"),
                           src.strict ? QStringLiteral("是") : QStringLiteral("否"),
                           dst.strict ? QStringLiteral("是") : QStringLiteral("否")});
    }

    const bool matchColumnNames = options.caseInsensitiveNames ||
                                  (isMySqlFamily(srcDialect) && isMySqlFamily(dstDialect));
    QHash<QString, int> dstColIndex;
    for (int i = 0; i < dst.columns.size(); ++i)
        dstColIndex.insert(normalizeName(dst.columns[i].name, matchColumnNames), i);

    QSet<QString> matchedDstCols;
    for (const auto &sc : src.columns) {
        const QString key = normalizeName(sc.name, matchColumnNames);
        const auto it = dstColIndex.constFind(key);
        if (it == dstColIndex.cend()) {
            out.push_back({quesail::trText(QStringLiteral("字段 %1")).arg(sc.name), formatColumnSummary(sc), QStringLiteral("(不存在)")});
            continue;
        }
        matchedDstCols.insert(key);
        const auto &dc = dst.columns[*it];
        if (!options.caseInsensitiveNames && sc.name != dc.name)
            out.push_back({quesail::trText(QStringLiteral("字段 %1")).arg(sc.name), sc.name, dc.name});
        if (differentSql(sc.type, dc.type, true))
            out.push_back({quesail::trText(QStringLiteral("字段 %1.类型")).arg(sc.name), sc.type, dc.type});
        if (sc.nullable != dc.nullable)
            out.push_back({quesail::trText(QStringLiteral("字段 %1.可空")).arg(sc.name),
                           sc.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"),
                           dc.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL")});
        if (sc.primaryKey != dc.primaryKey)
            out.push_back({quesail::trText(QStringLiteral("字段 %1.主键")).arg(sc.name),
                           sc.primaryKey ? QString::number(sc.primaryKey) : QStringLiteral("否"),
                           dc.primaryKey ? QString::number(dc.primaryKey) : QStringLiteral("否")});
        const auto normalizedDefault = [](const TableColumn &col) {
            const QString expr = col.defaultExpression.trimmed();
            if (col.nullable && expr.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0)
                return QString{};
            return expr;
        };
        if (normalizedDefault(sc) != normalizedDefault(dc))
            out.push_back({quesail::trText(QStringLiteral("字段 %1.默认值")).arg(sc.name),
                           sc.defaultExpression.trimmed(), dc.defaultExpression.trimmed()});
        if (!options.ignoreAutoIncrement && sc.autoIncrement != dc.autoIncrement)
            out.push_back({quesail::trText(QStringLiteral("字段 %1.自增")).arg(sc.name),
                           sc.autoIncrement ? QStringLiteral("是") : QStringLiteral("否"),
                           dc.autoIncrement ? QStringLiteral("是") : QStringLiteral("否")});
        if (!options.ignoreComments && sc.comment != dc.comment)
            out.push_back({quesail::trText(QStringLiteral("字段 %1.注释")).arg(sc.name), sc.comment, dc.comment});
        if (differentSql(sc.generatedExpression, dc.generatedExpression) ||
            sc.generation.compare(dc.generation, Qt::CaseInsensitive) != 0) {
            out.push_back({quesail::trText(QStringLiteral("字段 %1.生成表达式")).arg(sc.name),
                           sc.generatedExpression.trimmed(),
                           dc.generatedExpression.trimmed()});
        }
        if (!options.ignoreTableOptions) {
            if (!sameEncodingName(sc.collation, dc.collation, srcDialect, dstDialect))
                out.push_back({quesail::trText(QStringLiteral("字段 %1.排序规则")).arg(sc.name), sc.collation, dc.collation});
            if (differentSql(sc.attributes, dc.attributes))
                out.push_back({quesail::trText(QStringLiteral("字段 %1.属性")).arg(sc.name), sc.attributes.trimmed(), dc.attributes.trimmed()});
        }
    }

    for (const auto &dc : dst.columns) {
        const QString key = normalizeName(dc.name, matchColumnNames);
        if (!matchedDstCols.contains(key))
            out.push_back({quesail::trText(QStringLiteral("字段 %1")).arg(dc.name), QStringLiteral("(不存在)"), formatColumnSummary(dc)});
    }

    auto objectKey = [&](const TableObject &obj) {
        return QString::number(int(obj.kind)) + QLatin1Char(':') + normalizeName(obj.name, options.caseInsensitiveNames);
    };

    QHash<QString, int> dstObjIndex;
    for (int i = 0; i < dst.objects.size(); ++i)
        dstObjIndex.insert(objectKey(dst.objects[i]), i);

    QSet<QString> matchedDstObjs;
    for (const auto &so : src.objects) {
        const QString key = objectKey(so);
        const auto it = dstObjIndex.constFind(key);
        const QString labelPrefix = tableObjectKindName(so.kind) + QLatin1Char(' ') + so.name;
        if (it == dstObjIndex.cend()) {
            out.push_back({labelPrefix, formatObjectSummary(so), QStringLiteral("(不存在)")});
            continue;
        }
        matchedDstObjs.insert(key);
        const auto &do_ = dst.objects[*it];
        switch (so.kind) {
        case TableObjectKind::Index: {
            if (so.unique != do_.unique)
                out.push_back({quesail::trText(QStringLiteral("%1.唯一")).arg(labelPrefix),
                               so.unique ? QStringLiteral("是") : QStringLiteral("否"),
                               do_.unique ? QStringLiteral("是") : QStringLiteral("否")});
            if (so.constraint != do_.constraint)
                out.push_back({quesail::trText(QStringLiteral("%1.约束")).arg(labelPrefix),
                               so.constraint ? QStringLiteral("是") : QStringLiteral("否"),
                               do_.constraint ? QStringLiteral("是") : QStringLiteral("否")});
            const QString sExpr = normalizedIndexExpression(so, srcDialect, options.caseInsensitiveNames);
            const QString dExpr = normalizedIndexExpression(do_, dstDialect, options.caseInsensitiveNames);
            if (sExpr != dExpr)
                out.push_back({quesail::trText(QStringLiteral("%1.字段")).arg(labelPrefix), sExpr, dExpr});
            if (normalizedIdentifierList(so.includedColumns, options.caseInsensitiveNames) !=
                normalizedIdentifierList(do_.includedColumns, options.caseInsensitiveNames))
                out.push_back({labelPrefix + ".INCLUDE", formatIdentifierList(so.includedColumns, srcDialect),
                               formatIdentifierList(do_.includedColumns, dstDialect)});
            if (so.nullsNotDistinct != do_.nullsNotDistinct)
                out.push_back({labelPrefix + ".NULLS", so.nullsNotDistinct ? "NOT DISTINCT" : "DISTINCT",
                               do_.nullsNotDistinct ? "NOT DISTINCT" : "DISTINCT"});
            if (!options.ignoreTableOptions && differentSql(so.indexStorageParameters, do_.indexStorageParameters))
                out.push_back({labelPrefix + ".WITH", so.indexStorageParameters, do_.indexStorageParameters});
            if (differentSql(so.predicate, do_.predicate))
                out.push_back({quesail::trText(QStringLiteral("%1.条件")).arg(labelPrefix), so.predicate.trimmed(), do_.predicate.trimmed()});
            if (so.enabled != do_.enabled)
                out.push_back({quesail::trText(QStringLiteral("%1.启用")).arg(labelPrefix),
                               so.enabled ? QStringLiteral("是") : QStringLiteral("否"),
                               do_.enabled ? QStringLiteral("是") : QStringLiteral("否")});
            if (!options.ignoreComments && so.comment != do_.comment)
                out.push_back({quesail::trText(QStringLiteral("%1.注释")).arg(labelPrefix), so.comment, do_.comment});
            if ((!options.ignoreTableOptions || specializedIndex(so) || specializedIndex(do_)) &&
                so.method.compare(do_.method, Qt::CaseInsensitive) != 0)
                out.push_back({quesail::trText(QStringLiteral("%1.方法")).arg(labelPrefix), so.method, do_.method});
            if (!options.ignoreTableOptions) {
                if (so.tablespace != do_.tablespace)
                    out.push_back({quesail::trText(QStringLiteral("%1.表空间")).arg(labelPrefix), so.tablespace, do_.tablespace});
            }
            break;
        }
        case TableObjectKind::ForeignKey: {
            const auto sCols = normalizedIdentifierList(so.columns, options.caseInsensitiveNames);
            const auto dCols = normalizedIdentifierList(do_.columns, options.caseInsensitiveNames);
            if (sCols != dCols)
                out.push_back({quesail::trText(QStringLiteral("%1.本表字段")).arg(labelPrefix),
                               so.columns.join(QStringLiteral(", ")),
                               do_.columns.join(QStringLiteral(", "))});
            const QString sRefTable = normalizeName(so.referenceTable, options.caseInsensitiveNames);
            const QString dRefTable = normalizeName(do_.referenceTable, options.caseInsensitiveNames);
            if (sRefTable != dRefTable)
                out.push_back({quesail::trText(QStringLiteral("%1.引用表")).arg(labelPrefix), so.referenceTable, do_.referenceTable});
            const auto sRefCols = normalizedIdentifierList(so.referenceColumns, options.caseInsensitiveNames);
            const auto dRefCols = normalizedIdentifierList(do_.referenceColumns, options.caseInsensitiveNames);
            if (sRefCols != dRefCols)
                out.push_back({quesail::trText(QStringLiteral("%1.引用字段")).arg(labelPrefix),
                               so.referenceColumns.join(QStringLiteral(", ")),
                               do_.referenceColumns.join(QStringLiteral(", "))});
            const QString sRefSchema = (so.referenceSchema.isEmpty() || so.referenceSchema == srcSchema)
                                           ? QString() : so.referenceSchema;
            const QString dRefSchema = (do_.referenceSchema.isEmpty() || do_.referenceSchema == dstSchema)
                                           ? QString() : do_.referenceSchema;
            if (normalizeName(sRefSchema, options.caseInsensitiveNames) !=
                normalizeName(dRefSchema, options.caseInsensitiveNames)) {
                out.push_back({quesail::trText(QStringLiteral("%1.引用 Schema")).arg(labelPrefix), sRefSchema, dRefSchema});
            }
            if (so.onDelete.compare(do_.onDelete, Qt::CaseInsensitive) != 0)
                out.push_back({labelPrefix + QStringLiteral(".ON DELETE"), so.onDelete, do_.onDelete});
            if (so.onUpdate.compare(do_.onUpdate, Qt::CaseInsensitive) != 0)
                out.push_back({labelPrefix + QStringLiteral(".ON UPDATE"), so.onUpdate, do_.onUpdate});
            if (so.deferrable != do_.deferrable || so.initiallyDeferred != do_.initiallyDeferred)
                out.push_back({quesail::trText(QStringLiteral("%1.延迟检查")).arg(labelPrefix),
                               QStringLiteral("%1/%2").arg(so.deferrable).arg(so.initiallyDeferred),
                               QStringLiteral("%1/%2").arg(do_.deferrable).arg(do_.initiallyDeferred)});
            if (so.enabled != do_.enabled)
                out.push_back({quesail::trText(QStringLiteral("%1.启用")).arg(labelPrefix),
                               so.enabled ? QStringLiteral("是") : QStringLiteral("否"),
                               do_.enabled ? QStringLiteral("是") : QStringLiteral("否")});
            break;
        }
        case TableObjectKind::Check:
            if (differentSql(so.expression, do_.expression))
                out.push_back({quesail::trText(QStringLiteral("%1.表达式")).arg(labelPrefix),
                               so.expression.trimmed(), do_.expression.trimmed()});
            if (so.enabled != do_.enabled)
                out.push_back({quesail::trText(QStringLiteral("%1.启用")).arg(labelPrefix),
                               so.enabled ? QStringLiteral("是") : QStringLiteral("否"),
                               do_.enabled ? QStringLiteral("是") : QStringLiteral("否")});
            break;
        case TableObjectKind::Trigger:
            if (differentSql(so.sql, do_.sql))
                out.push_back({quesail::trText(QStringLiteral("%1.定义")).arg(labelPrefix), so.sql.trimmed(), do_.sql.trimmed()});
            if (so.enabled != do_.enabled)
                out.push_back({quesail::trText(QStringLiteral("%1.启用")).arg(labelPrefix),
                               so.enabled ? QStringLiteral("是") : QStringLiteral("否"),
                               do_.enabled ? QStringLiteral("是") : QStringLiteral("否")});
            break;
        }
    }

    for (const auto &do_ : dst.objects) {
        const QString key = objectKey(do_);
        if (!matchedDstObjs.contains(key)) out.push_back({tableObjectKindName(do_.kind) + QLatin1Char(' ') + do_.name, QStringLiteral("(不存在)"), formatObjectSummary(do_)});
    }
    appendTablePartitionDiffs(src, dst, srcDialect, dstDialect, options, out);
}

void fillSqliteMissingReferenceColumns(er::Project &project) {
    if (project.driver != K::SQLite && !usesRemoteSqliteDialect(project.driver))
        return;
    const auto graph = er::makeGraph(project);
    for (const auto &edge : graph.edges) {
        auto &entity = project.entities[edge.from];
        auto &fk = entity.table.objects[edge.constraint];
        if (std::none_of(fk.referenceColumns.cbegin(), fk.referenceColumns.cend(),
                         [](const QString &col) { return col.isEmpty(); })) {
            continue;
        }
        QVector<QString> pkNames;
        const auto &target = std::as_const(project.entities)[edge.to].table;
        for (const auto &c : target.columns) {
            if (c.primaryKey > 0 && c.primaryKey <= target.columns.size()) {
                if (pkNames.size() < c.primaryKey)
                    pkNames.resize(c.primaryKey);
                pkNames[c.primaryKey - 1] = c.name;
            }
        }
        if (pkNames.size() == fk.referenceColumns.size()) {
            for (int i = 0; i < pkNames.size(); ++i)
                fk.referenceColumns[i] = pkNames[i];
        }
    }
}

er::Project reverseSchemaProject(const ConnectionProfile &profile, const QString &schema,
                                 const Cancellation &cancel, QStringList &warnings) {
    auto scoped = profile;
    if (isMySqlFamily(scoped.driver) && !schema.isEmpty())
        scoped.database = schema;
    scoped.advanced.initialSql.clear();
    auto db = connectDatabase(scoped);

    if (cancel && cancel->load())
        return {};

    if (er::supportsReverse(scoped.driver)) {
        er::ImportOptions opts;
        opts.schema = schema;
        opts.includeViews = true;
        auto imported = er::reverse(*db, scoped, opts, cancel);
        warnings.append(imported.notices);
        auto &project = imported.project;
        if (scoped.driver == K::SQLite || usesRemoteSqliteDialect(scoped.driver)) {
            for (auto &entity : project.entities) {
                if (cancel && cancel->load())
                    return project;
                if (entity.removed || entity.table.node.kind != QLatin1String("table"))
                    continue;
                entity.table = readTableDefinition(*db, scoped, entity.table.node, cancel, true);
                entity.baseline = entity.table;
            }
            fillSqliteMissingReferenceColumns(project);
        }
        return project;
    }

    er::Project project;
    project.driver = scoped.driver;
    project.version = detectVersion(scoped.driver, db->serverVersion());
    if (project.version == DatabaseVersion::Unknown)
        project.version = scoped.version;
    project.profileId = scoped.id;
    project.database = scoped.database;
    project.schema = schema;

    for (const auto &folderKind : {QStringLiteral("tables"), QStringLiteral("views")}) {
        if (cancel && cancel->load())
            return project;
        CatalogNode folder;
        folder.kind = folderKind;
        folder.database = scoped.database;
        folder.schema = schema;
        const auto cat = loadCatalog(*db, scoped, folder, cancel);
        if (cat.cancelled || (cancel && cancel->load()))
            return project;
        if (!cat.error.isEmpty())
            throw std::runtime_error(cat.error.toStdString());
        for (const auto &node : cat.nodes) {
            if (cancel && cancel->load())
                return project;
            project.add(readTableDefinition(*db, scoped, node, cancel, true), true);
        }
    }
    return project;
}

void prepareTableForCreate(TableDefinition &tbl, const ConnectionProfile &target,
                           const QString &targetSchema, const QString &sourceSchema) {
    tbl.exists = false;
    tbl.node.database = target.database;
    if (isMySqlFamily(target.driver)) {
        if (!targetSchema.isEmpty()) tbl.node.database = targetSchema;
        tbl.node.schema.clear();
    } else {
        tbl.node.schema = target.driver == K::SQLite
            ? (targetSchema.isEmpty() ? QStringLiteral("main") : targetSchema) : targetSchema;
    }
    for (auto &col : tbl.columns) col.originalName.clear();
    if (tbl.primaryKeySystemGenerated || isSystemGeneratedConstraintName(target.driver, tbl.primaryKeyName))
        { tbl.primaryKeyName.clear(); tbl.primaryKeySystemGenerated = false; }
    for (auto &obj : tbl.objects) {
        obj.originalName.clear();
        if (obj.systemGenerated || isSystemGeneratedConstraintName(target.driver, obj.name))
            { obj.name.clear(); obj.systemGenerated = false; }
        if (obj.kind != TableObjectKind::Trigger) obj.sql.clear();
        if (obj.kind == TableObjectKind::Index && obj.expression.trimmed().isEmpty() && !obj.columns.isEmpty())
            obj.expression = formatIdentifierList(obj.columns, target.driver);
        if (obj.kind == TableObjectKind::ForeignKey) {
            if (target.driver == K::SQLite || usesRemoteSqliteDialect(target.driver))
                { obj.referenceSchema.clear(); obj.referenceDatabase.clear(); }
            else if (!targetSchema.isEmpty() && (obj.referenceSchema.isEmpty() || obj.referenceSchema == sourceSchema))
                obj.referenceSchema = targetSchema;
        }
    }
}

void alignTableForModify(const TableDefinition &before, TableDefinition &desired,
                         const ConnectionProfile &target, const QString &targetSchema,
                         const QString &sourceSchema, const SchemaCompareOptions &options) {
    const bool caseInsensitive = options.caseInsensitiveNames;
    if (options.ignoreComments)
        desired.comment = before.comment;
    if (options.ignoreTableOptions) {
        desired.engine = before.engine;
        desired.charset = before.charset;
        desired.collation = before.collation;
        desired.rowFormat = before.rowFormat;
        desired.tablespace = before.tablespace;
        desired.withoutRowid = before.withoutRowid;
        desired.strict = before.strict;
    }
    if (target.driver == K::MySQL) {
        if (sameEncodingName(desired.charset, before.charset, target.driver, target.driver))
            desired.charset = before.charset;
        if (sameEncodingName(desired.collation, before.collation, target.driver, target.driver))
            desired.collation = before.collation;
    }
    desired.node = before.node;
    desired.exists = before.exists;
    if (!options.comparePartitions) desired.partitionSpec = before.partitionSpec;
    if (!before.node.tableProperties.isEmpty() && desired.node.tableProperties.isEmpty()) desired.node.tableProperties = before.node.tableProperties;

    // A case-only MySQL column edit is a rename. Treating it as a
    // deletion plus an addition would destroy the column's data.
    const bool mysqlColumns = isMySqlFamily(target.driver);
    const bool matchColumnCaseInsensitively = caseInsensitive || mysqlColumns;
    QHash<QString, const TableColumn *> beforeColumns;
    for (const auto &c : before.columns)
        beforeColumns.insert(normalizeName(c.name, matchColumnCaseInsensitively), &c);

    for (auto &c : desired.columns) {
        const auto *old = beforeColumns.value(normalizeName(c.name, matchColumnCaseInsensitively));
        if (!old) {
            c.originalName.clear();
            continue;
        }
        c.originalName = old->name;
        if (mysqlColumns && caseInsensitive)
            c.name = old->name;
        if (target.driver == K::MySQL && sameEncodingName(c.collation, old->collation, target.driver, target.driver))
            c.collation = old->collation;
        if (options.ignoreAutoIncrement) {
            c.autoIncrement = old->autoIncrement;
            if (c.generatedExpression.isEmpty() && old->generatedExpression.isEmpty())
                c.generation = old->generation;
        }
        if (options.ignoreComments)
            c.comment = old->comment;
        if (options.ignoreTableOptions) {
            c.collation = old->collation;
            c.attributes = old->attributes;
        }
    }

    auto objKey = [&](const TableObject &obj) {
        return QString::number(int(obj.kind)) + QLatin1Char(':') + normalizeName(obj.name, caseInsensitive);
    };
    QHash<QString, const TableObject *> beforeObjects;
    for (const auto &o : before.objects)
        beforeObjects.insert(objKey(o), &o);

    for (auto &o : desired.objects) {
        const auto *old = beforeObjects.value(objKey(o));
        o.originalName = old ? old->name : QString();
        if (old && o.kind == TableObjectKind::Index) {
            if (options.ignoreComments)
                o.comment = old->comment;
            if (options.ignoreTableOptions) {
                if (!specializedIndex(o) && !specializedIndex(*old)) o.method = old->method;
                o.indexStorageParameters = old->indexStorageParameters;
                o.tablespace = old->tablespace;
            }
        }
        if (o.kind != TableObjectKind::Trigger)
            o.sql.clear();
        if (o.kind == TableObjectKind::Index && o.expression.trimmed().isEmpty() && !o.columns.isEmpty()) {
            o.expression = formatIdentifierList(o.columns, target.driver);
        }
        if (o.kind == TableObjectKind::ForeignKey) {
            if (target.driver == K::SQLite || usesRemoteSqliteDialect(target.driver)) {
                o.referenceSchema.clear();
                o.referenceDatabase.clear();
            } else if (!targetSchema.isEmpty() && (o.referenceSchema.isEmpty() || o.referenceSchema == sourceSchema)) {
                o.referenceSchema = targetSchema;
            }
        }
    }
}

QString renameTableSql(const ConnectionProfile &target, const TableDefinition &before, const QString &newObjectName) {
    const QString oldTable = tableQualifiedName(target, before.node);
    if (target.driver == K::SQLServer) {
        QString escapedOld = oldTable;
        escapedOld.replace(QLatin1Char('\''), QStringLiteral("''"));
        QString escapedNew = newObjectName;
        escapedNew.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("EXEC sys.sp_rename @objname=N'%1', @newname=N'%2'").arg(escapedOld, escapedNew);
    }
    return QStringLiteral("ALTER TABLE %1 RENAME TO %2").arg(oldTable, quoteIdentifier(newObjectName, target.driver));
}

QString viewCreateOrReplaceSql(const ConnectionProfile &target, const TableDefinition &view, bool exists) {
    const auto body = er::viewBody(view.rawSql, target.driver);
    const QString qualified = tableQualifiedName(target, view.node);
    const QString stmt = QStringLiteral("VIEW %1 AS\n%2").arg(qualified, body);
    if (!exists)
        return QStringLiteral("CREATE ") + stmt;
    if (target.driver == K::SQLServer)
        return QStringLiteral("ALTER ") + stmt;
    return QStringLiteral("CREATE OR REPLACE ") + stmt;
}

QVector<int> topologicalOrderTables(const QVector<int> &indices,
                                    const QVector<SchemaObjectDiff> &diffs,
                                    bool useSourceSide) {
    if (indices.size() <= 1)
        return indices;

    QHash<QString, int> nameToLocal;
    for (int i = 0; i < indices.size(); ++i) {
        const auto &d = diffs[indices[i]];
        const QString &name = useSourceSide && !d.sourceMatchedName.isEmpty() ? d.sourceMatchedName : d.objectName;
        nameToLocal.insert(name.toCaseFolded(), i);
    }

    QVector<int> inDegree(indices.size(), 0);
    QVector<QVector<int>> dependents(indices.size());

    for (int i = 0; i < indices.size(); ++i) {
        const auto &d = diffs[indices[i]];
        const auto &tblOpt = useSourceSide ? d.sourceTable : d.targetTable;
        QStringList refs;
        if (tblOpt) {
            for (const auto &obj : tblOpt->objects) {
                if (obj.kind == TableObjectKind::ForeignKey && !obj.referenceTable.isEmpty())
                    refs.append(obj.referenceTable);
            }
        } else {
            refs = d.foreignKeyTargets;
        }

        QSet<int> uniqueParents;
        for (const QString &ref : refs) {
            const int parentLocal = nameToLocal.value(ref.toCaseFolded(), -1);
            if (parentLocal >= 0 && parentLocal != i && !uniqueParents.contains(parentLocal)) {
                uniqueParents.insert(parentLocal);
                dependents[parentLocal].push_back(i);
                ++inDegree[i];
            }
        }
    }

    // Min-priority ordering by objectName for deterministic output among zero-in-degree nodes.
    QVector<int> ready;
    for (int i = 0; i < indices.size(); ++i) {
        if (inDegree[i] == 0)
            ready.push_back(i);
    }
    auto byName = [&](int a, int b) {
        return diffs[indices[a]].objectName.compare(diffs[indices[b]].objectName, Qt::CaseInsensitive) < 0;
    };
    std::sort(ready.begin(), ready.end(), byName);

    QVector<int> orderedLocal;
    orderedLocal.reserve(indices.size());
    QVector<bool> visited(indices.size(), false);

    while (!ready.isEmpty()) {
        const int u = ready.front();
        ready.removeFirst();
        if (visited[u])
            continue;
        visited[u] = true;
        orderedLocal.push_back(u);
        for (int v : dependents[u]) {
            if (--inDegree[v] == 0) {
                ready.push_back(v);
                std::sort(ready.begin(), ready.end(), byName);
            }
        }
    }

    // Append any cycle participants in deterministic order.
    if (orderedLocal.size() < indices.size()) {
        QVector<int> remaining;
        for (int i = 0; i < indices.size(); ++i) {
            if (!visited[i])
                remaining.push_back(i);
        }
        std::sort(remaining.begin(), remaining.end(), byName);
        for (int u : remaining)
            orderedLocal.push_back(u);
    }

    QVector<int> result;
    result.reserve(indices.size());
    for (int local : orderedLocal)
        result.push_back(indices[local]);
    return result;
}

} // namespace

bool matchesSchemaCompareFilter(const TableDefinition &table, const SchemaCompareOptions &options) {
    const QString kind = table.node.kind.isEmpty() ? QStringLiteral("table") : table.node.kind.toLower();
    if (kind == QLatin1String("view")) {
        if (!options.includeViews)
            return false;
    } else if (!options.includeTables) {
        return false;
    }

    const QString pat = options.nameFilter.trimmed();
    if (pat.isEmpty())
        return true;

    const Qt::CaseSensitivity cs = options.caseInsensitiveNames ? Qt::CaseInsensitive : Qt::CaseSensitive;
    if (pat.contains(QLatin1Char('*')) || pat.contains(QLatin1Char('?'))) {
        const QRegularExpression re(
            QRegularExpression::wildcardToRegularExpression(pat),
            options.caseInsensitiveNames ? QRegularExpression::CaseInsensitiveOption
                                         : QRegularExpression::NoPatternOption);
        return re.match(table.node.object).hasMatch();
    }
    return table.node.object.contains(pat, cs);
}

SchemaCompareResult compareSchemaProjects(const er::Project &source, const er::Project &target,
                                          const SchemaCompareOptions &options,
                                          const Cancellation &cancel) {
    SchemaCompareResult result;
    result.options = options;
    result.sourceSchema = source.schema.isEmpty() ? source.database : source.schema;
    result.targetSchema = target.schema.isEmpty() ? target.database : target.schema;

    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }

    if (source.driver != target.driver &&
        !(isMySqlFamily(source.driver) && isMySqlFamily(target.driver))) {
        result.warnings.append(quesail::trText(QStringLiteral("源数据库 (%1) 与目标数据库 (%2) 方言不同，部分类型或选项差异可能需要手动调整。"))
                                   .arg(databaseKindName(source.driver), databaseKindName(target.driver)));
    }

    auto makeKey = [&](const TableDefinition &tbl) {
        const QString kind = tbl.node.kind.isEmpty() ? QStringLiteral("table") : tbl.node.kind;
        return kind + QLatin1Char(':') + normalizeName(tbl.node.object, options.caseInsensitiveNames);
    };

    QHash<QString, int> sourceMap, targetMap;
    QVector<int> sourceActive, targetActive;
    for (int i = 0; i < source.entities.size(); ++i) {
        const auto &e = source.entities[i];
        if (e.removed || !matchesSchemaCompareFilter(e.table, options))
            continue;
        const QString key = makeKey(e.table);
        if (!sourceMap.contains(key)) {
            sourceMap.insert(key, i);
            sourceActive.push_back(i);
        }
    }
    for (int i = 0; i < target.entities.size(); ++i) {
        const auto &e = target.entities[i];
        if (e.removed || !matchesSchemaCompareFilter(e.table, options))
            continue;
        const QString key = makeKey(e.table);
        if (!targetMap.contains(key)) {
            targetMap.insert(key, i);
            targetActive.push_back(i);
        }
    }

    QSet<int> pairedSource, pairedTarget;

    // 1. Exact key matches (respecting caseInsensitiveNames).
    for (int si : sourceActive) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const auto &st = source.entities[si].table;
        const QString key = makeKey(st);
        const auto tit = targetMap.constFind(key);
        if (tit == targetMap.cend())
            continue;
        const int ti = *tit;
        const auto &dt = target.entities[ti].table;
        pairedSource.insert(si);
        pairedTarget.insert(ti);

        SchemaObjectDiff diff;
        diff.objectKind = st.node.kind.isEmpty() ? QStringLiteral("table") : st.node.kind;
        diff.objectName = dt.node.object;
        diff.sourceSchema = effectiveSchema(source, st);
        diff.targetSchema = effectiveSchema(target, dt);
        diff.sourceTable = st;
        diff.targetTable = dt;
        diff.foreignKeyTargets = extractForeignKeyTargets(st);

        compareTableProperties(st, dt, source.driver, target.driver,
                               diff.sourceSchema, diff.targetSchema, options, false, diff.properties);
        if (diff.properties.isEmpty()) {
            diff.kind = SchemaDiffKind::Identical;
            ++result.identicalCount;
        } else {
            diff.kind = SchemaDiffKind::Modified;
            ++result.modifiedCount;
        }
        result.diffs.push_back(std::move(diff));
    }

    // 2. Heuristic table rename detection between unmatched source and target tables.
    if (options.detectRenames) {
        struct RenameCandidate {
            int si = -1;
            int ti = -1;
            double score = 0.0;
            int overlap = 0;
        };
        QVector<int> unmatchedSrc, unmatchedDst;
        for (int si : sourceActive) {
            if (!pairedSource.contains(si) &&
                (source.entities[si].table.node.kind.isEmpty() ||
                 source.entities[si].table.node.kind == QLatin1String("table"))) {
                unmatchedSrc.push_back(si);
            }
        }
        for (int ti : targetActive) {
            if (!pairedTarget.contains(ti) &&
                (target.entities[ti].table.node.kind.isEmpty() ||
                 target.entities[ti].table.node.kind == QLatin1String("table"))) {
                unmatchedDst.push_back(ti);
            }
        }

        auto columnSet = [&](const TableDefinition &t) {
            QSet<QString> s;
            for (const auto &c : t.columns)
                s.insert(normalizeName(c.name, options.caseInsensitiveNames));
            return s;
        };

        QVector<RenameCandidate> candidates;
        for (int si : unmatchedSrc) {
            if (cancel && cancel->load()) {
                result.cancelled = true;
                return result;
            }
            const auto sCols = columnSet(source.entities[si].table);
            if (sCols.size() < 2)
                continue;
            for (int ti : unmatchedDst) {
                const auto dCols = columnSet(target.entities[ti].table);
                if (dCols.size() < 2)
                    continue;
                int inter = 0;
                for (const auto &c : sCols) {
                    if (dCols.contains(c))
                        ++inter;
                }
                const int uni = sCols.size() + dCols.size() - inter;
                if (inter >= 2 && uni > 0) {
                    const double jaccard = static_cast<double>(inter) / static_cast<double>(uni);
                    if (jaccard >= 0.6)
                        candidates.push_back({si, ti, jaccard, inter});
                }
            }
        }

        std::sort(candidates.begin(), candidates.end(), [&](const RenameCandidate &a, const RenameCandidate &b) {
            if (a.score != b.score)
                return a.score > b.score;
            if (a.overlap != b.overlap)
                return a.overlap > b.overlap;
            return source.entities[a.si].table.node.object < source.entities[b.si].table.node.object;
        });

        for (const auto &cand : candidates) {
            if (pairedSource.contains(cand.si) || pairedTarget.contains(cand.ti))
                continue;
            pairedSource.insert(cand.si);
            pairedTarget.insert(cand.ti);

            const auto &st = source.entities[cand.si].table;
            const auto &dt = target.entities[cand.ti].table;

            SchemaObjectDiff diff;
            diff.objectKind = QStringLiteral("table");
            diff.objectName = dt.node.object;
            diff.sourceMatchedName = st.node.object;
            diff.sourceSchema = effectiveSchema(source, st);
            diff.targetSchema = effectiveSchema(target, dt);
            diff.sourceTable = st;
            diff.targetTable = dt;
            diff.foreignKeyTargets = extractForeignKeyTargets(st);
            diff.kind = SchemaDiffKind::Modified;

            compareTableProperties(st, dt, source.driver, target.driver,
                                   diff.sourceSchema, diff.targetSchema, options, true, diff.properties);
            ++result.modifiedCount;
            result.diffs.push_back(std::move(diff));
        }
    }

    // 3. Remaining unmatched source objects -> OnlyInSource.
    for (int si : sourceActive) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        if (pairedSource.contains(si))
            continue;
        const auto &st = source.entities[si].table;
        SchemaObjectDiff diff;
        diff.objectKind = st.node.kind.isEmpty() ? QStringLiteral("table") : st.node.kind;
        diff.objectName = st.node.object;
        diff.sourceSchema = effectiveSchema(source, st);
        diff.targetSchema = result.targetSchema;
        diff.kind = SchemaDiffKind::OnlyInSource;
        diff.sourceTable = st;
        diff.foreignKeyTargets = extractForeignKeyTargets(st);
        diff.properties.push_back({QStringLiteral("对象状态"), QStringLiteral("存在"), QStringLiteral("(不存在)")});
        for (const auto &col : st.columns)
            diff.properties.push_back({quesail::trText(QStringLiteral("字段 %1")).arg(col.name), formatColumnSummary(col), QStringLiteral("(不存在)")});
        for (const auto &obj : st.objects)
            diff.properties.push_back({tableObjectKindName(obj.kind) + QLatin1Char(' ') + obj.name, formatObjectSummary(obj), QStringLiteral("(不存在)")});
        ++result.onlyInSourceCount;
        result.diffs.push_back(std::move(diff));
    }

    // 4. Remaining unmatched target objects -> OnlyInTarget.
    for (int ti : targetActive) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        if (pairedTarget.contains(ti))
            continue;
        const auto &dt = target.entities[ti].table;
        SchemaObjectDiff diff;
        diff.objectKind = dt.node.kind.isEmpty() ? QStringLiteral("table") : dt.node.kind;
        diff.objectName = dt.node.object;
        diff.sourceSchema = result.sourceSchema;
        diff.targetSchema = effectiveSchema(target, dt);
        diff.kind = SchemaDiffKind::OnlyInTarget;
        diff.targetTable = dt;
        diff.foreignKeyTargets = extractForeignKeyTargets(dt);
        diff.properties.push_back({QStringLiteral("对象状态"), QStringLiteral("(不存在)"), QStringLiteral("存在")});
        for (const auto &col : dt.columns)
            diff.properties.push_back({quesail::trText(QStringLiteral("字段 %1")).arg(col.name), QStringLiteral("(不存在)"), formatColumnSummary(col)});
        for (const auto &obj : dt.objects)
            diff.properties.push_back({tableObjectKindName(obj.kind) + QLatin1Char(' ') + obj.name, QStringLiteral("(不存在)"), formatObjectSummary(obj)});
        ++result.onlyInTargetCount;
        result.diffs.push_back(std::move(diff));
    }

    std::sort(result.diffs.begin(), result.diffs.end(), [](const SchemaObjectDiff &a, const SchemaObjectDiff &b) {
        const int kindCmp = a.objectKind.compare(b.objectKind, Qt::CaseInsensitive);
        if (kindCmp != 0)
            return kindCmp < 0;
        return a.objectName.compare(b.objectName, Qt::CaseInsensitive) < 0;
    });

    return result;
}

SchemaCompareResult compareSchemas(const ConnectionProfile &source, const QString &sourceSchema,
                                   const ConnectionProfile &target, const QString &targetSchema,
                                   const SchemaCompareOptions &options,
                                   const Cancellation &cancel) {
    SchemaCompareResult result;
    result.sourceSchema = sourceSchema.isEmpty() ? source.database : sourceSchema;
    result.targetSchema = targetSchema.isEmpty() ? target.database : targetSchema;

    if (cancel && cancel->load()) {
        result.cancelled = true;
        return result;
    }

    QStringList warnings;
    try {
        const auto sourceProject = reverseSchemaProject(source, sourceSchema, cancel, warnings);
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        const auto targetProject = reverseSchemaProject(target, targetSchema, cancel, warnings);
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        result = compareSchemaProjects(sourceProject, targetProject, options, cancel);
        if (source.driver == K::Firebird && target.driver == K::Firebird && !(cancel && cancel->load())) {
            try { auto sDb = connectDatabase(source), tDb = connectDatabase(target); appendFirebirdExtendedSchemaDiffs(*sDb, *tDb, options, cancel, result); } catch (const std::exception &e) { warnings << QString::fromUtf8(e.what()); }
        } else if (source.driver == K::MariaDB && target.driver == K::MariaDB && !(cancel && cancel->load())) { try { auto sDb = connectDatabase(source), tDb = connectDatabase(target); appendMariaDbExtendedSchemaDiffs(*sDb, *tDb, options, cancel, result); } catch (const std::exception &e) { warnings << QString::fromUtf8(e.what()); } }
        result.warnings = warnings + result.warnings;
        result.warnings.removeDuplicates();
        return result;
    } catch (const std::exception &) {
        if (cancel && cancel->load()) {
            result.cancelled = true;
            return result;
        }
        throw;
    }
}

QStringList generateSchemaSyncSql(const ConnectionProfile &target, const SchemaCompareResult &result,
                                  const QStringList &selectedObjects, bool reverseDirection) {
    if (selectedObjects.isEmpty())
        return {};

    QSet<QString> selectedSet;
    for (const QString &name : selectedObjects)
        selectedSet.insert(name);

    const QString destSchemaRaw = reverseDirection ? result.sourceSchema : result.targetSchema;
    const QString originSchemaRaw = reverseDirection ? result.targetSchema : result.sourceSchema;
    const QString destSchema = effectiveTargetSchema(target, destSchemaRaw);

    QVector<int> dropViewIdx, dropTableIdx, createTableIdx, modifyTableIdx, upsertViewIdx;
    for (int i = 0; i < result.diffs.size(); ++i) {
        const auto &diff = result.diffs[i];
        if (diff.kind == SchemaDiffKind::Identical)
            continue;
        const bool selected = selectedSet.contains(diff.objectName) ||
                              (!diff.sourceMatchedName.isEmpty() && selectedSet.contains(diff.sourceMatchedName));
        if (!selected)
            continue;

        const bool isView = diff.objectKind == QLatin1String("view");
        SchemaDiffKind effectiveKind = diff.kind;
        if (reverseDirection) {
            if (diff.kind == SchemaDiffKind::OnlyInSource)
                effectiveKind = SchemaDiffKind::OnlyInTarget;
            else if (diff.kind == SchemaDiffKind::OnlyInTarget)
                effectiveKind = SchemaDiffKind::OnlyInSource;
        }

        if (effectiveKind == SchemaDiffKind::OnlyInSource) {
            if (isView)
                upsertViewIdx.push_back(i);
            else
                createTableIdx.push_back(i);
        } else if (effectiveKind == SchemaDiffKind::OnlyInTarget) {
            if (isView)
                dropViewIdx.push_back(i);
            else
                dropTableIdx.push_back(i);
        } else if (effectiveKind == SchemaDiffKind::Modified) {
            if (isView)
                upsertViewIdx.push_back(i);
            else
                modifyTableIdx.push_back(i);
        }
    }

    QStringList statements;

    // 1. Drop views.
    for (int idx : dropViewIdx) {
        const auto &diff = result.diffs[idx];
        const auto &tblOpt = reverseDirection ? diff.sourceTable : diff.targetTable;
        CatalogNode node;
        if (tblOpt) {
            node = tblOpt->node;
        } else {
            node.kind = QStringLiteral("view");
            node.object = node.name = diff.objectName;
            node.database = target.database;
            node.schema = destSchema;
        }
        statements << QStringLiteral("DROP VIEW ") + tableQualifiedName(target, node);
    }

    // 2. Drop tables in reverse FK dependency order (child tables dropped before parents).
    const QVector<int> dropOrderForward = topologicalOrderTables(dropTableIdx, result.diffs, reverseDirection);
    for (int i = dropOrderForward.size() - 1; i >= 0; --i) {
        const auto &diff = result.diffs[dropOrderForward[i]];
        const auto &tblOpt = reverseDirection ? diff.sourceTable : diff.targetTable;
        CatalogNode node;
        if (tblOpt) {
            node = tblOpt->node;
        } else {
            node.kind = QStringLiteral("table");
            node.object = node.name = diff.objectName;
            node.database = target.database;
            node.schema = destSchema;
        }
        statements << QStringLiteral("DROP TABLE ") + tableQualifiedName(target, node);
    }

    // 3. Create tables in FK topological order (parent tables created before children).
    const QVector<int> createOrder = topologicalOrderTables(createTableIdx, result.diffs, !reverseDirection);
    for (int idx : createOrder) {
        const auto &diff = result.diffs[idx];
        const auto &srcOpt = reverseDirection ? diff.targetTable : diff.sourceTable;
        if (!srcOpt)
            continue;
        TableDefinition tbl = *srcOpt;
        prepareTableForCreate(tbl, target, destSchema, originSchemaRaw);
        statements << generateTablePartitionCreateExtras(target, tbl, true, result.options);
        statements << createTableSql(target, tbl);
        statements << generateTablePartitionCreateExtras(target, tbl, false, result.options);
        statements << tableObjectCreates(target, {}, tbl) << tablePropertySql(target, {}, tbl);
    }

    // 4. Modify tables via tableChangeSql(target, beforeTable, desiredTable).
    for (int idx : modifyTableIdx) {
        const auto &diff = result.diffs[idx];
        const auto &beforeOpt = reverseDirection ? diff.sourceTable : diff.targetTable;
        const auto &desiredOpt = reverseDirection ? diff.targetTable : diff.sourceTable;
        if (!beforeOpt || !desiredOpt)
            continue;
        TableDefinition before = *beforeOpt;
        TableDefinition desired = *desiredOpt;

        if (!diff.sourceMatchedName.isEmpty()) {
            const QString newName = desired.node.object;
            if (!newName.isEmpty() && newName != before.node.object) {
                statements << renameTableSql(target, before, newName);
                before.node.object = before.node.name = newName;
            }
        }

        alignTableForModify(before, desired, target, destSchema, originSchemaRaw, result.options);
        statements << tableChangeSql(target, before, desired);
    }

    // 5. Create or update views.
    for (int idx : upsertViewIdx) {
        const auto &diff = result.diffs[idx];
        const auto &srcOpt = reverseDirection ? diff.targetTable : diff.sourceTable;
        if (!srcOpt)
            continue;
        TableDefinition view = *srcOpt;
        view.node.kind = QStringLiteral("view");
        view.node.database = target.database;
        if (isMySqlFamily(target.driver)) {
            if (!destSchema.isEmpty())
                view.node.database = destSchema;
            view.node.schema.clear();
        } else if (target.driver == K::SQLite) {
            view.node.schema = destSchema.isEmpty() ? QStringLiteral("main") : destSchema;
        } else {
            view.node.schema = destSchema;
        }
        const bool isModify = (diff.kind == SchemaDiffKind::Modified);
        if (design::supportsPostgresViewComments(target.driver)) {
            const auto &previous = reverseDirection ? diff.sourceTable : diff.targetTable;
            const auto *before = isModify && previous ? &*previous : nullptr;
            if (!before || normalizedViewQuery(*before, target.driver) != normalizedViewQuery(view, target.driver))
                statements << viewCreateOrReplaceSql(target, view, isModify);
            if (!result.options.ignoreComments)
                statements << design::postgresViewComments(target, view, before);
        } else if (isModify && target.driver == K::SQLite) {
            statements << QStringLiteral("DROP VIEW ") + tableQualifiedName(target, view.node);
            statements << viewCreateOrReplaceSql(target, view, false);
        } else {
            statements << viewCreateOrReplaceSql(target, view, isModify);
        }
    }

    if (target.driver == K::Firebird) statements << generateFirebirdExtendedSyncSql(result, selectedObjects, reverseDirection); else if (target.driver == K::MariaDB) statements << generateMariaDbExtendedSyncSql(result, selectedObjects, reverseDirection);
    statements.erase(std::remove_if(statements.begin(), statements.end(),
                                    [](const QString &s) { return s.trimmed().isEmpty(); }),
                     statements.end());
    return statements;
}

SchemaSyncApplyResult applySchemaSyncSql(const ConnectionProfile &target, const QStringList &statements,
                                         const Cancellation &cancel,
                                         bool continueOnError) {
    SchemaSyncApplyResult result;
    if (cancel && cancel->load()) {
        result.cancelled = true;
        result.error = QStringLiteral("结构同步已取消");
        return result;
    }
    if (target.readOnly) {
        result.error = QStringLiteral("目标连接为只读模式，无法执行结构同步");
        return result;
    }

    QStringList nonEmpty;
    nonEmpty.reserve(statements.size());
    for (const QString &stmt : statements) {
        if (!stmt.trimmed().isEmpty())
            nonEmpty.append(stmt);
    }
    if (nonEmpty.isEmpty())
        return result;

    std::unique_ptr<Database> db;
    bool inTransaction = false;
    bool commitAttempted = false;
    bool sqliteRestoreFk = false;
    bool sqliteHasRebuild = false;

    try {
        auto scoped = target;
        scoped.advanced.initialSql.clear();
        db = connectDatabase(scoped);

        if (target.driver == K::SQLite) {
            for (const QString &stmt : nonEmpty) {
                if (stmt.contains(QStringLiteral("__quesail_rebuild_")) ||
                    stmt.trimmed().startsWith(QStringLiteral("DROP TABLE "), Qt::CaseInsensitive)) {
                    sqliteHasRebuild = true;
                    break;
                }
            }
            if (sqliteHasRebuild) {
                const auto fk = db->execute(QStringLiteral("PRAGMA foreign_keys"), {}, cancel);
                if (fk.error.isEmpty() && !fk.rows.isEmpty() && fk.rows.front().value(0).toInt() != 0) {
                    sqliteRestoreFk = true;
                    const auto off = db->execute(QStringLiteral("PRAGMA foreign_keys=OFF"), {}, cancel);
                    if (off.cancelled || (cancel && cancel->load())) {
                        result.cancelled = true;
                        result.error = QStringLiteral("结构同步已取消");
                        return result;
                    }
                    if (!off.error.isEmpty())
                        throw std::runtime_error(off.error.toStdString());
                }
                db->execute(QStringLiteral("PRAGMA legacy_alter_table=ON"), {}, cancel);
            }
        }

        if (!continueOnError && supportsTransactionalDdl(target.driver)) {
            const auto tx = db->transaction(TransactionAction::Begin, cancel);
            if (tx.cancelled || (cancel && cancel->load())) {
                result.cancelled = true;
                result.error = QStringLiteral("结构同步已取消");
                return result;
            }
            if (tx.error.isEmpty())
                inTransaction = true;
        }

        for (int idx = 0; idx < nonEmpty.size(); ++idx) {
            const QString &stmt = nonEmpty.at(idx);
            if (cancel && cancel->load()) {
                result.cancelled = true;
                throw std::runtime_error("结构同步已取消");
            }
            QueryResult execRes;
            try {
                execRes = db->executeDefinition(stmt, {}, cancel);
            } catch (const std::exception &stmtErr) {
                if (continueOnError) {
                    ++result.failedStatements;
                    result.statementErrors.push_back({idx, stmt, QString::fromUtf8(stmtErr.what())});
                    continue;
                }
                throw;
            }
            if (execRes.cancelled || (cancel && cancel->load())) {
                result.cancelled = true;
                throw std::runtime_error("结构同步已取消");
            }
            if (!execRes.error.isEmpty()) {
                if (continueOnError) {
                    ++result.failedStatements;
                    result.statementErrors.push_back({idx, stmt, execRes.error});
                    continue;
                }
                throw std::runtime_error(execRes.error.toStdString());
            }
            ++result.appliedStatements;
        }
        if (result.failedStatements > 0) {
            result.error = quesail::trText(QStringLiteral("部分语句执行失败：%1 条成功，%2 条失败"))
                               .arg(result.appliedStatements)
                               .arg(result.failedStatements);
        }

        if (target.driver == K::SQLite && sqliteHasRebuild && sqliteRestoreFk) {
            const auto check = db->execute(QStringLiteral("PRAGMA foreign_key_check"), {}, cancel);
            if (!check.error.isEmpty())
                throw std::runtime_error(check.error.toStdString());
            if (!check.rows.isEmpty())
                throw std::runtime_error("同步后存在外键约束冲突，已取消提交");
        }

        if (inTransaction) {
            commitAttempted = true;
            const auto commitRes = db->transaction(TransactionAction::Commit, cancel);
            if (commitRes.cancelled || (cancel && cancel->load())) {
                result.cancelled = true;
                throw std::runtime_error("结构同步在提交阶段被取消");
            }
            if (!commitRes.error.isEmpty())
                throw std::runtime_error(commitRes.error.toStdString());
            inTransaction = false;
        }

        if (target.driver == K::SQLite && sqliteHasRebuild) {
            db->execute(QStringLiteral("PRAGMA legacy_alter_table=OFF"), {}, cancellation());
            if (sqliteRestoreFk)
                db->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
        }
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
        if (cancel && cancel->load())
            result.cancelled = true;
        if (inTransaction && db) {
            try {
                const auto rb = db->transaction(TransactionAction::Rollback, cancellation());
                result.rolledBack = !commitAttempted && !rb.cancelled && rb.error.isEmpty();
            } catch (...) {
            }
        }
        if (target.driver == K::SQLite && sqliteHasRebuild && db) {
            try {
                db->execute(QStringLiteral("PRAGMA legacy_alter_table=OFF"), {}, cancellation());
                if (sqliteRestoreFk)
                    db->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            } catch (...) {
            }
        }
    }

    return result;
}

QString adaptDdlForTargetVersion(const QString &ddl, DatabaseKind targetKind,
                                 DatabaseVersion targetVersion, QStringList *notes) {
    if (notes)
        notes->clear();
    QString out = ddl;
    if (out.trimmed().isEmpty())
        return out;

    const auto appendNote = [&](const QString &note) {
        if (notes && !notes->contains(note))
            notes->append(note);
    };

    if (isMySqlFamily(targetKind) &&
        (targetVersion == DatabaseVersion::MySQL5_7 || targetVersion == DatabaseVersion::PolarMySql5)) {
        static const QRegularExpression aiCiRe(QStringLiteral("\\butf8mb4_0900_ai_ci\\b"),
                                               QRegularExpression::CaseInsensitiveOption);
        if (aiCiRe.match(out).hasMatch()) {
            out.replace(aiCiRe, QStringLiteral("utf8mb4_general_ci"));
            appendNote(QStringLiteral("已将 MySQL 8 排序规则 utf8mb4_0900_ai_ci 降级为 utf8mb4_general_ci"));
        }
        static const QRegularExpression binRe(QStringLiteral("\\butf8mb4_0900_as_(?:cs|ci)\\b"),
                                              QRegularExpression::CaseInsensitiveOption);
        if (binRe.match(out).hasMatch()) {
            out.replace(binRe, QStringLiteral("utf8mb4_bin"));
            appendNote(QStringLiteral("已将 MySQL 8 严格区分大小写排序规则降级为 utf8mb4_bin"));
        }
        static const QRegularExpression invisibleRe(QStringLiteral("\\s+\\bINVISIBLE\\b"),
                                                    QRegularExpression::CaseInsensitiveOption);
        if (invisibleRe.match(out).hasMatch()) {
            out.replace(invisibleRe, QString());
            appendNote(QStringLiteral("MySQL 5.7 不支持 INVISIBLE 列/索引修饰符，已移除"));
        }
        static const QRegularExpression notEnforcedRe(QStringLiteral("\\s+\\bNOT\\s+ENFORCED\\b"),
                                                      QRegularExpression::CaseInsensitiveOption);
        if (notEnforcedRe.match(out).hasMatch()) {
            out.replace(notEnforcedRe, QString());
            appendNote(QStringLiteral("MySQL 5.7 不支持 NOT ENFORCED 检查约束修饰符，已移除"));
        }
    } else if (targetKind == DatabaseKind::PostgreSQL &&
               (targetVersion == DatabaseVersion::PostgreSQL12 ||
                targetVersion == DatabaseVersion::PostgreSQL13)) {
        static const QRegularExpression orReplaceTrigRe(
            QStringLiteral("\\bCREATE\\s+OR\\s+REPLACE\\s+TRIGGER\\b"),
            QRegularExpression::CaseInsensitiveOption);
        if (orReplaceTrigRe.match(out).hasMatch()) {
            out.replace(orReplaceTrigRe, QStringLiteral("CREATE TRIGGER"));
            appendNote(QStringLiteral("PostgreSQL 14 以下不支持 CREATE OR REPLACE TRIGGER，已改为 CREATE TRIGGER"));
        }
    }

    return out;
}

QVector<DumpTableDdlEntry> extractCreateTableDdlsFromMysqlDump(const QString &dumpSql, int maxTables) {
    const int cap = qBound(1, maxTables, 20000);
    QString cleaned = dumpSql;

    // Preserve regular MySQL statements while stripping conditional version comments /*!40101 ... */
    static const QRegularExpression condCommentRe(
        QStringLiteral("/\\*![0-9]{5}\\s.*?\\*/\\s*;?"),
        QRegularExpression::DotMatchesEverythingOption);
    cleaned.replace(condCommentRe, QStringLiteral("\n"));

    QVector<DumpTableDdlEntry> entries;
    QHash<QString, int> indexByLowerName;

    // Split top-level statements respecting ', ", `, -- line comments and /* */ block comments
    const int n = cleaned.size();
    int stmtStart = 0;
    QChar quote;
    bool inLineComment = false;
    bool inBlockComment = false;

    auto processStatement = [&](const QString &rawStmt) {
        QString s = rawStmt.trimmed();
        while (!s.isEmpty()) {
            if (s.startsWith(QLatin1String("--"))) {
                const int nl = s.indexOf(QLatin1Char('\n'));
                s = (nl >= 0) ? s.mid(nl + 1).trimmed() : QString{};
                continue;
            }
            if (s.startsWith(QLatin1String("/*"))) {
                const int end = s.indexOf(QLatin1String("*/"), 2);
                s = (end >= 0) ? s.mid(end + 2).trimmed() : QString{};
                continue;
            }
            break;
        }
        if (s.isEmpty())
            return;

        static const QRegularExpression createTableRe(
            QStringLiteral("^CREATE\\s+(?:TEMPORARY\\s+)?TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?(?:(?:`[^`]+`|[A-Za-z_][A-Za-z0-9_$]*)\\s*\\.\\s*)?(`[^`]+`|[A-Za-z_][A-Za-z0-9_$]*)"),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch m = createTableRe.match(s);
        if (!m.hasMatch())
            return;

        QString tableName = m.captured(1).trimmed();
        if (tableName.size() >= 2 && tableName.startsWith(QLatin1Char('`')) &&
            tableName.endsWith(QLatin1Char('`'))) {
            tableName = tableName.mid(1, tableName.size() - 2).replace(QStringLiteral("``"), QStringLiteral("`"));
        }
        if (tableName.isEmpty())
            return;

        QString ddl = s;
        if (!ddl.endsWith(QLatin1Char(';')))
            ddl.append(QLatin1Char(';'));

        const QString key = tableName.toLower();
        if (indexByLowerName.contains(key)) {
            entries[indexByLowerName.value(key)].createTableSql = ddl;
        } else if (entries.size() < cap) {
            indexByLowerName.insert(key, entries.size());
            entries.push_back({tableName, ddl});
        }
    };

    for (int i = 0; i < n; ++i) {
        const QChar ch = cleaned.at(i);
        if (inLineComment) {
            if (ch == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (ch == QLatin1Char('*') && i + 1 < n && cleaned.at(i + 1) == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (!quote.isNull()) {
            if (ch == QLatin1Char('\\') && quote != QLatin1Char('`') && i + 1 < n) {
                ++i;
                continue;
            }
            if (ch == quote) {
                if (i + 1 < n && cleaned.at(i + 1) == quote)
                    ++i;
                else
                    quote = QChar();
            }
            continue;
        }

        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"') || ch == QLatin1Char('`')) {
            quote = ch;
        } else if (ch == QLatin1Char('-') && i + 1 < n && cleaned.at(i + 1) == QLatin1Char('-') &&
                   (i + 2 >= n || cleaned.at(i + 2).isSpace())) {
            inLineComment = true;
            ++i;
        } else if (ch == QLatin1Char('/') && i + 1 < n && cleaned.at(i + 1) == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
        } else if (ch == QLatin1Char(';')) {
            processStatement(cleaned.mid(stmtStart, i - stmtStart));
            stmtStart = i + 1;
        }
    }
    if (stmtStart < n)
        processStatement(cleaned.mid(stmtStart));

    return entries;
}

TextDiffResult computeUnifiedTextDiff(const QString &leftText,
                                      const QString &rightText,
                                      const QString &leftLabel,
                                      const QString &rightLabel,
                                      int contextLines,
                                      int maxLines) {
    TextDiffResult res;
    const int cappedLines = qBound(1, maxLines, 20000);
    const int ctx = qBound(0, contextLines, 20);

    auto splitNorm = [](const QString &s) {
        QString n = s;
        n.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
        n.replace(QLatin1Char('\r'), QLatin1Char('\n'));
        if (n.isEmpty())
            return QStringList();
        return n.split(QLatin1Char('\n'));
    };

    QStringList left = splitNorm(leftText);
    QStringList right = splitNorm(rightText);
    if (left.size() > cappedLines) {
        left = left.mid(0, cappedLines);
        res.truncated = true;
    }
    if (right.size() > cappedLines) {
        right = right.mid(0, cappedLines);
        res.truncated = true;
    }

    int prefix = 0;
    while (prefix < left.size() && prefix < right.size() && left.at(prefix) == right.at(prefix))
        ++prefix;

    int suffix = 0;
    while (suffix < (left.size() - prefix) &&
           suffix < (right.size() - prefix) &&
           left.at(left.size() - 1 - suffix) == right.at(right.size() - 1 - suffix)) {
        ++suffix;
    }

    QVector<TextDiffLine> allOps;
    allOps.reserve(left.size() + right.size());

    for (int i = 0; i < prefix; ++i) {
        allOps.append({TextDiffOp::Equal, i + 1, i + 1, left.at(i)});
        ++res.unchangedLines;
    }

    const int midLStart = prefix;
    const int midRStart = prefix;
    const int midLM = left.size() - prefix - suffix;
    const int midRN = right.size() - prefix - suffix;

    if (qint64(midLM) * qint64(midRN) <= 2000000LL) {
        QVector<int> dp((midLM + 1) * (midRN + 1), 0);
        const int stride = midRN + 1;
        for (int i = midLM - 1; i >= 0; --i) {
            for (int j = midRN - 1; j >= 0; --j) {
                if (left.at(midLStart + i) == right.at(midRStart + j))
                    dp[i * stride + j] = dp[(i + 1) * stride + (j + 1)] + 1;
                else
                    dp[i * stride + j] = qMax(dp[(i + 1) * stride + j], dp[i * stride + (j + 1)]);
            }
        }
        int i = 0;
        int j = 0;
        while (i < midLM && j < midRN) {
            if (left.at(midLStart + i) == right.at(midRStart + j)) {
                allOps.append({TextDiffOp::Equal, midLStart + i + 1, midRStart + j + 1, left.at(midLStart + i)});
                ++res.unchangedLines;
                ++i;
                ++j;
            } else if (dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)]) {
                allOps.append({TextDiffOp::Delete, midLStart + i + 1, 0, left.at(midLStart + i)});
                ++res.removedLines;
                ++i;
            } else {
                allOps.append({TextDiffOp::Insert, 0, midRStart + j + 1, right.at(midRStart + j)});
                ++res.addedLines;
                ++j;
            }
        }
        while (i < midLM) {
            allOps.append({TextDiffOp::Delete, midLStart + i + 1, 0, left.at(midLStart + i)});
            ++res.removedLines;
            ++i;
        }
        while (j < midRN) {
            allOps.append({TextDiffOp::Insert, 0, midRStart + j + 1, right.at(midRStart + j)});
            ++res.addedLines;
            ++j;
        }
    } else {
        for (int i = 0; i < midLM; ++i) {
            allOps.append({TextDiffOp::Delete, midLStart + i + 1, 0, left.at(midLStart + i)});
            ++res.removedLines;
        }
        for (int j = 0; j < midRN; ++j) {
            allOps.append({TextDiffOp::Insert, 0, midRStart + j + 1, right.at(midRStart + j)});
            ++res.addedLines;
        }
    }

    const int leftSufStart = left.size() - suffix;
    const int rightSufStart = right.size() - suffix;
    for (int k = 0; k < suffix; ++k) {
        allOps.append({TextDiffOp::Equal, leftSufStart + k + 1, rightSufStart + k + 1, left.at(leftSufStart + k)});
        ++res.unchangedLines;
    }

    res.lines = allOps;

    // Emit unified diff text hunks around changes
    QVector<bool> include(allOps.size(), false);
    for (int idx = 0; idx < allOps.size(); ++idx) {
        if (allOps.at(idx).op != TextDiffOp::Equal) {
            const int lo = qMax(0, idx - ctx);
            const int hi = qMin(allOps.size() - 1, idx + ctx);
            for (int c = lo; c <= hi; ++c)
                include[c] = true;
        }
    }

    QStringList unified;
    unified << QStringLiteral("--- ") + leftLabel << QStringLiteral("+++ ") + rightLabel;
    int idx = 0;
    while (idx < allOps.size()) {
        if (!include.at(idx)) {
            ++idx;
            continue;
        }
        const int hunkStart = idx;
        while (idx < allOps.size() && include.at(idx))
            ++idx;
        const int hunkEnd = idx;
        int lStart = 1;
        int rStart = 1;
        for (int k = hunkStart; k < hunkEnd; ++k) {
            if (allOps.at(k).leftLine > 0) {
                lStart = allOps.at(k).leftLine;
                break;
            }
        }
        for (int k = hunkStart; k < hunkEnd; ++k) {
            if (allOps.at(k).rightLine > 0) {
                rStart = allOps.at(k).rightLine;
                break;
            }
        }
        int lCount = 0;
        int rCount = 0;
        for (int k = hunkStart; k < hunkEnd; ++k) {
            if (allOps.at(k).op != TextDiffOp::Insert)
                ++lCount;
            if (allOps.at(k).op != TextDiffOp::Delete)
                ++rCount;
        }
        unified << QStringLiteral("@@ -%1,%2 +%3,%4 @@").arg(lStart).arg(lCount).arg(rStart).arg(rCount);
        for (int k = hunkStart; k < hunkEnd; ++k) {
            const auto &ln = allOps.at(k);
            const QChar pfx = (ln.op == TextDiffOp::Delete)
                                  ? QLatin1Char('-')
                                  : (ln.op == TextDiffOp::Insert ? QLatin1Char('+') : QLatin1Char(' '));
            unified << (pfx + ln.text);
        }
    }
    res.unifiedText = unified.join(QLatin1Char('\n'));
    return res;
}

namespace {
bool matchesRegexFilterPatterns(const QStringList &includePatterns,
                                const QStringList &excludePatterns,
                                const QString &candidateName,
                                bool caseSensitive,
                                QStringList *invalidPatterns) {
    const auto opts = caseSensitive ? QRegularExpression::NoPatternOption
                                    : QRegularExpression::CaseInsensitiveOption;

    bool hasValidInclude = false;
    bool matchedInclude = false;
    for (const QString &rawPat : includePatterns) {
        const QString pat = rawPat.trimmed();
        if (pat.isEmpty())
            continue;
        const QRegularExpression re(pat, opts);
        if (!re.isValid()) {
            if (invalidPatterns)
                invalidPatterns->append(pat);
            continue;
        }
        hasValidInclude = true;
        if (re.match(candidateName).hasMatch())
            matchedInclude = true;
    }

    if (hasValidInclude && !matchedInclude)
        return false;

    for (const QString &rawPat : excludePatterns) {
        const QString pat = rawPat.trimmed();
        if (pat.isEmpty())
            continue;
        const QRegularExpression re(pat, opts);
        if (!re.isValid()) {
            if (invalidPatterns)
                invalidPatterns->append(pat);
            continue;
        }
        if (re.match(candidateName).hasMatch())
            return false;
    }
    return true;
}
} // namespace

bool schemaCompareMatchesTable(const SchemaCompareRegexFilter &filter,
                               const QString &tableName,
                               QStringList *invalidPatterns) {
    return matchesRegexFilterPatterns(filter.includeTablePatterns,
                                      filter.excludeTablePatterns,
                                      tableName,
                                      filter.caseSensitive,
                                      invalidPatterns);
}

bool schemaCompareMatchesColumn(const SchemaCompareRegexFilter &filter,
                                const QString &columnName,
                                QStringList *invalidPatterns) {
    return matchesRegexFilterPatterns(filter.includeColumnPatterns,
                                      filter.excludeColumnPatterns,
                                      columnName,
                                      filter.caseSensitive,
                                      invalidPatterns);
}

QString assembleOrderedSchemaExportScript(const SchemaExportObjectBundle &bundle,
                                          bool includeTables,
                                          bool includeIndexes,
                                          bool includeViews,
                                          bool includeTriggers) {
    QStringList sections;
    auto appendSection = [&](const QString &header, const QStringList &items) {
        QStringList normalized;
        for (const QString &raw : items) {
            QString stmt = raw.trimmed();
            if (stmt.isEmpty())
                continue;
            if (!stmt.endsWith(QLatin1Char(';')))
                stmt.append(QLatin1Char(';'));
            normalized << stmt;
        }
        if (!normalized.isEmpty())
            sections << (header + QLatin1Char('\n') + normalized.join(QStringLiteral("\n\n")));
    };

    if (includeTables)
        appendSection(QStringLiteral("-- Tables"), bundle.tableDdls);
    if (includeIndexes)
        appendSection(QStringLiteral("-- Indexes"), bundle.indexDdls);
    if (includeViews)
        appendSection(QStringLiteral("-- Views"), bundle.viewDdls);
    if (includeTriggers)
        appendSection(QStringLiteral("-- Triggers"), bundle.triggerDdls);

    return sections.join(QStringLiteral("\n\n"));
}

bool postgresRoutineChangeRequiresDropAndRecreate(const QString &oldReturnType,
                                                  const QString &newReturnType,
                                                  const QStringList &oldOutParams,
                                                  const QStringList &newOutParams) {
    auto norm = [](const QString &s) {
        return s.simplified().toLower();
    };
    if (norm(oldReturnType) != norm(newReturnType))
        return true;
    if (oldOutParams.size() != newOutParams.size())
        return true;
    for (int i = 0; i < oldOutParams.size(); ++i) {
        if (norm(oldOutParams.at(i)) != norm(newOutParams.at(i)))
            return true;
    }
    return false;
}

QStringList buildSchemaDiffCliArgs(const SchemaDiffCliSpec &spec) {
    const QString src = spec.sourceProfile.trimmed();
    const QString dst = spec.targetProfile.trimmed();
    if (src.isEmpty() || dst.isEmpty() || src.contains(QChar::Null) || dst.contains(QChar::Null) ||
        src.contains(QLatin1Char('\n')) || dst.contains(QLatin1Char('\n'))) {
        throw std::invalid_argument("Schema diff CLI requires valid source and target profiles.");
    }

    QStringList args{
        QStringLiteral("--source"), src,
        QStringLiteral("--target"), dst,
    };
    if (!spec.sourceSchema.trimmed().isEmpty())
        args << QStringLiteral("--source-schema") << spec.sourceSchema.trimmed();
    if (!spec.targetSchema.trimmed().isEmpty())
        args << QStringLiteral("--target-schema") << spec.targetSchema.trimmed();
    if (!spec.outputSqlPath.trimmed().isEmpty())
        args << QStringLiteral("--output") << spec.outputSqlPath.trimmed();
    if (spec.ignoreWhitespace)
        args << QStringLiteral("--ignore-whitespace");
    if (spec.includeDrops)
        args << QStringLiteral("--include-drops");
    return args;
}

QString normalizePostgresSerialEquivalentType(const QString &typeName,
                                              const QString &defaultExpr) {
    const QString t = typeName.simplified().toLower();
    const QString def = defaultExpr.trimmed().toLower();
    if (t == QLatin1String("smallserial") || t == QLatin1String("serial2") ||
        ((t == QLatin1String("smallint") || t == QLatin1String("int2")) &&
         def.contains(QLatin1String("nextval(")))) {
        return QStringLiteral("serial2");
    }
    if (t == QLatin1String("serial") || t == QLatin1String("serial4") ||
        ((t == QLatin1String("integer") || t == QLatin1String("int") || t == QLatin1String("int4")) &&
         def.contains(QLatin1String("nextval(")))) {
        return QStringLiteral("serial4");
    }
    if (t == QLatin1String("bigserial") || t == QLatin1String("serial8") ||
        ((t == QLatin1String("bigint") || t == QLatin1String("int8")) &&
         def.contains(QLatin1String("nextval(")))) {
        return QStringLiteral("serial8");
    }
    return t;
}

QStringList buildPostgresSchemaEnsureAndOwnerDdl(const QString &schemaName,
                                                 const QString &ownerName) {
    const QString s = schemaName.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    auto qPg = [](const QString &id) {
        QString q = id;
        q.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + q + QLatin1Char('"');
    };
    const QString qs = qPg(s);
    QStringList stmts{QStringLiteral("CREATE SCHEMA IF NOT EXISTS %1;").arg(qs)};
    const QString own = ownerName.trimmed();
    if (!own.isEmpty() && !own.contains(QChar::Null))
        stmts.append(QStringLiteral("ALTER SCHEMA %1 OWNER TO %2;").arg(qs, qPg(own)));
    return stmts;
}

bool isSchemaCompareCancellationRequested(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QVector<DdlDiffHunkLine> computeDdlLineDiffHunks(const QString &sourceDdl, const QString &targetDdl) {
    const QStringList srcLines = sourceDdl.split(QLatin1Char('\n'));
    const QStringList tgtLines = targetDdl.split(QLatin1Char('\n'));
    const int n = srcLines.size();
    const int m = tgtLines.size();
    QVector<QVector<int>> lcs(n + 1, QVector<int>(m + 1, 0));
    for (int i = n - 1; i >= 0; --i) {
        for (int j = m - 1; j >= 0; --j) {
            if (srcLines.at(i) == tgtLines.at(j))
                lcs[i][j] = 1 + lcs[i + 1][j + 1];
            else
                lcs[i][j] = qMax(lcs[i + 1][j], lcs[i][j + 1]);
        }
    }
    QVector<DdlDiffHunkLine> out;
    int i = 0, j = 0;
    while (i < n && j < m) {
        if (srcLines.at(i) == tgtLines.at(j)) {
            out.append({DdlDiffLineKind::Equal, srcLines.at(i)});
            ++i;
            ++j;
        } else if (lcs[i + 1][j] >= lcs[i][j + 1]) {
            out.append({DdlDiffLineKind::Removed, srcLines.at(i)});
            ++i;
        } else {
            out.append({DdlDiffLineKind::Added, tgtLines.at(j)});
            ++j;
        }
    }
    while (i < n)
        out.append({DdlDiffLineKind::Removed, srcLines.at(i++)});
    while (j < m)
        out.append({DdlDiffLineKind::Added, tgtLines.at(j++)});
    return out;
}

} // namespace quesail
