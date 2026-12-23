// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "duckdb_catalog.hpp"

#include "quesail/i18n.hpp"
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QStringList>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxDuckDbViewValidations = 64;
constexpr int kMaxAttachedCatalogs = 16;

bool isValidAttachAlias(const QString &alias) {
    static const QRegularExpression re(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    if (!re.match(alias).hasMatch())
        return false;
    return alias.compare(QLatin1String("main"), Qt::CaseInsensitive) != 0 &&
           alias.compare(QLatin1String("temp"), Qt::CaseInsensitive) != 0 &&
           alias.compare(QLatin1String("system"), Qt::CaseInsensitive) != 0;
}

bool hasControlLineBreakOrNull(const QString &value) {
    return value.contains(QChar(0)) || value.contains(QLatin1Char('\r')) ||
           value.contains(QLatin1Char('\n'));
}

QString validateAttachAlias(const QString &rawAlias) {
    const QString alias = rawAlias.trimmed();
    if (!isValidAttachAlias(alias)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("附加目录别名无效（不能为 main、temp 或 system，且需符合标识符规则）。"))
                .toStdString());
    }
    return alias;
}

QString normalizeAttachType(const QString &rawType) {
    const QString up = rawType.trimmed().toUpper();
    if (up.isEmpty())
        return {};
    if (up == QLatin1String("DUCKDB") || up == QLatin1String("SQLITE") ||
        up == QLatin1String("POSTGRES") || up == QLatin1String("MYSQL") ||
        up == QLatin1String("DUCKLAKE") || up == QLatin1String("ICEBERG")) {
        return up;
    }
    throw std::invalid_argument(
        quesail::trText(QStringLiteral("不支持的附加目录类型：%1")).arg(up).toStdString());
}

QString sanitizeAttachError(QString error, const QString &encryptionKey) {
    if (!encryptionKey.isEmpty())
        error.replace(encryptionKey, QStringLiteral("***"));
    return error;
}

void ensureDuckDbProfile(const ConnectionProfile &profile) {
    if (profile.driver != DatabaseKind::DuckDb)
        throw std::runtime_error(quesail::trText(QStringLiteral("当前连接不是 DuckDB 数据库。")).toStdString());
}

QString quoteIdent(QString ident) {
    return QLatin1Char('"') + ident.replace(QLatin1Char('"'), QStringLiteral("\"\"")) + QLatin1Char('"');
}

QString sqlLit(QString value) {
    return QLatin1Char('\'') + value.replace(QLatin1Char('\''), QStringLiteral("''")) + QLatin1Char('\'');
}

bool looksLikeFilePath(const QString &name) {
    return name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\')) ||
           name.endsWith(QLatin1String(".duckdb"), Qt::CaseInsensitive) ||
           name.endsWith(QLatin1String(".ddb"), Qt::CaseInsensitive) ||
           name.endsWith(QLatin1String(".db"), Qt::CaseInsensitive) ||
           name == QLatin1String(":memory:");
}

QueryResult executeSoft(Database &db, const QString &sql, const QueryLimits &limits,
                        const Cancellation &cancel) {
    try {
        return db.execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        QueryResult res;
        res.error = QString::fromUtf8(e.what());
        return res;
    }
}

bool isInvalidViewError(const QString &err) {
    const QString low = err.toLower();
    return low.contains(QLatin1String("does not exist")) ||
           low.contains(QLatin1String("not found")) ||
           low.contains(QLatin1String("catalog error")) ||
           low.contains(QLatin1String("binder error")) ||
           low.contains(QLatin1String("referenced table")) ||
           low.contains(QLatin1String("no such table")) ||
           low.contains(QLatin1String("cannot find"));
}

QString compactInvalidReason(const QString &err) {
    QString line = err.section(QLatin1Char('\n'), 0, 0).trimmed();
    if (line.size() > 160)
        line = line.left(157) + QStringLiteral("...");
    return line;
}

QString validateDuckDbView(Database &db, const QString &catalogName, const QString &schemaName,
                           const QString &viewName, const Cancellation &cancel) {
    QString target;
    if (!catalogName.isEmpty() && !looksLikeFilePath(catalogName))
        target = quoteIdent(catalogName) + QLatin1Char('.');
    if (!schemaName.isEmpty())
        target += quoteIdent(schemaName) + QLatin1Char('.');
    target += quoteIdent(viewName);
    const QString sql = QStringLiteral("EXPLAIN SELECT * FROM ") + target + QStringLiteral(" LIMIT 0");
    const auto res = executeSoft(db, sql, {16, 65536, 4096}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        return {};
    if (!res.error.isEmpty() && isInvalidViewError(res.error))
        return compactInvalidReason(res.error);
    return {};
}

CatalogNode makeChild(const CatalogNode &parent, const QString &kind, const QString &name,
                      const QString &detail = {}, bool expandable = true, const QString &comment = {}) {
    CatalogNode node = parent;
    node.kind = kind;
    node.name = name;
    node.detail = detail;
    node.comment = comment;
    node.expandable = expandable;
    node.tableProperties.clear();
    if (kind == QLatin1String("database")) {
        node.database = name;
        node.schema.clear();
    } else if (kind == QLatin1String("schema")) {
        node.schema = name;
    } else if (kind == QLatin1String("view")) {
        node.object = name;
    }
    return node;
}

} // namespace

QString duckDbCatalogExpr(const QString &nodeDatabase) {
    const QString trimmed = nodeDatabase.trimmed();
    if (trimmed.isEmpty() || looksLikeFilePath(trimmed))
        return QStringLiteral("current_database()");
    return sqlLit(trimmed);
}

QString buildDuckDbAttachSql(const DuckDbAttachSpec &spec) {
    const QString alias = validateAttachAlias(spec.alias);
    if (hasControlLineBreakOrNull(spec.target) || spec.target.trimmed().isEmpty()) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("附加目录路径或连接串为空或包含无效字符。")).toStdString());
    }
    const QString target = spec.target.trimmed();
    const QString type = normalizeAttachType(spec.type);
    if (hasControlLineBreakOrNull(spec.encryptionKey)) {
        throw std::invalid_argument(
            quesail::trText(QStringLiteral("加密密钥包含无效字符。")).toStdString());
    }
    QStringList opts;
    if (!type.isEmpty())
        opts << (QStringLiteral("TYPE ") + type);
    if (spec.readOnly)
        opts << QStringLiteral("READ_ONLY");
    if (!spec.encryptionKey.isEmpty())
        opts << (QStringLiteral("ENCRYPTION_KEY ") + sqlLit(spec.encryptionKey));
    QString sql = QStringLiteral("ATTACH ") + sqlLit(target) + QStringLiteral(" AS ") + quoteIdent(alias);
    if (!opts.isEmpty())
        sql += QStringLiteral(" (") + opts.join(QStringLiteral(", ")) + QLatin1Char(')');
    sql += QLatin1Char(';');
    return sql;
}

QString buildDuckDbDetachSql(const QString &alias) {
    const QString valid = validateAttachAlias(alias);
    return QStringLiteral("DETACH ") + quoteIdent(valid) + QLatin1Char(';');
}

DuckDbOpResult attachDuckDbCatalog(const ConnectionProfile &profile,
                                   const DuckDbAttachSpec &spec,
                                   const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString alias = validateAttachAlias(spec.alias);
        const QString sql = buildDuckDbAttachSql(spec);
        if (cancel && cancel->load())
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
        auto db = connectDatabase(profile);
        const auto res = db->execute(sql, {64, 1024 * 1024, 4096}, cancel);
        if (res.cancelled || (cancel && cancel->load()))
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
        if (!res.error.isEmpty())
            throw std::runtime_error(sanitizeAttachError(res.error, spec.encryptionKey).toStdString());
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已附加 DuckDB 目录：%1")).arg(alias);
    } catch (const std::exception &e) {
        result.error = sanitizeAttachError(QString::fromUtf8(e.what()), spec.encryptionKey);
    }
    return result;
}

DuckDbOpResult detachDuckDbCatalog(const ConnectionProfile &profile,
                                   const QString &alias,
                                   const Cancellation &cancel) {
    DuckDbOpResult result;
    try {
        ensureDuckDbProfile(profile);
        const QString validAlias = validateAttachAlias(alias);
        const QString sql = buildDuckDbDetachSql(validAlias);
        if (cancel && cancel->load())
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
        auto db = connectDatabase(profile);
        const auto res = db->execute(sql, {64, 1024 * 1024, 4096}, cancel);
        if (res.cancelled || (cancel && cancel->load()))
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止。")).toStdString());
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        result.ok = true;
        result.summary = quesail::trText(QStringLiteral("已分离 DuckDB 目录：%1")).arg(validAlias);
    } catch (const std::exception &e) {
        result.error = QString::fromUtf8(e.what());
    }
    return result;
}

void appendDuckDbAttachedMetadata(Database &db, const ConnectionProfile &profile,
                                  MetadataSnapshot &out, const Cancellation &cancel) {
    Q_UNUSED(profile);
    // Note: MetadataObject has no separate `complete` field; MetadataCatalog treats any view
    // with zero columns (`object.kind == "view" && object.columns.isEmpty()`) as incomplete
    // (`table.complete = false`, `table.arityKnown = false`), preventing false unknown-column errors.
    const auto dbs = executeSoft(
        db,
        QStringLiteral("SELECT database_name FROM duckdb_databases() "
                       "WHERE NOT internal AND database_name <> current_database() "
                       "ORDER BY database_name"),
        {64, 1024 * 1024, 4096}, cancel);
    if (dbs.cancelled || (cancel && cancel->load()) || !dbs.error.isEmpty())
        return;

    const int dbCount = qMin(int(dbs.rows.size()), kMaxAttachedCatalogs);
    for (int d = 0; d < dbCount; ++d) {
        if (cancel && cancel->load())
            return;
        const QString attachedDb = dbs.rows.at(d).value(0).toString();
        if (attachedDb.isEmpty())
            continue;
        const QString dbLit = sqlLit(attachedDb);
        const QString objSql =
            QStringLiteral("SELECT schema_name, table_name, 'table' FROM duckdb_tables() "
                           "WHERE database_name=") + dbLit +
            QStringLiteral(" AND NOT internal UNION ALL "
                           "SELECT schema_name, view_name, 'view' FROM duckdb_views() "
                           "WHERE database_name=") + dbLit +
            QStringLiteral(" AND NOT internal ORDER BY 1, 2");
        const auto objs = executeSoft(db, objSql, {5000, 8 * 1024 * 1024, 4096}, cancel);
        if (objs.cancelled || (cancel && cancel->load()))
            return;
        if (!objs.error.isEmpty())
            continue;

        const QString colSql =
            QStringLiteral("SELECT schema_name, table_name, column_name, data_type, column_index "
                           "FROM duckdb_columns() WHERE database_name=") + dbLit +
            QStringLiteral(" ORDER BY 1, 2, 5");
        const auto cols = executeSoft(db, colSql, {25000, 16 * 1024 * 1024, 4096}, cancel);
        if (cols.cancelled || (cancel && cancel->load()))
            return;

        QHash<QString, int> indexes;
        indexes.reserve(int(objs.rows.size()));
        for (int i = 0; i < int(objs.rows.size()); ++i) {
            const auto &row = objs.rows.at(i);
            const QString schemaName = row.value(0).toString();
            const QString tableName = row.value(1).toString();
            const QString kind = row.value(2).toString();
            if (tableName.isEmpty())
                continue;
            MetadataObject object;
            object.database = attachedDb;
            object.schema = schemaName;
            object.kind = kind;
            object.name = tableName;
            object.key = attachedDb + QLatin1Char('.') + schemaName + QLatin1Char(':') +
                         kind + QLatin1Char(':') + tableName;
            indexes.insert(schemaName + QChar(0) + tableName, int(out.objects.size()));
            out.objects.push_back(std::move(object));
        }

        if (cols.error.isEmpty()) {
            for (int i = 0; i < int(cols.rows.size()); ++i) {
                const auto &row = cols.rows.at(i);
                const QString schemaName = row.value(0).toString();
                const QString tableName = row.value(1).toString();
                const auto it = indexes.constFind(schemaName + QChar(0) + tableName);
                if (it == indexes.cend())
                    continue;
                MetadataColumn col;
                col.name = row.value(2).toString();
                col.type = row.value(3).toString();
                col.ordinal = row.value(4).toInt();
                out.objects[*it].columns.push_back(std::move(col));
            }
        }
    }
}

void loadDuckDbConnectionCatalog(Database &db, const CatalogNode &parent, CatalogResult &out,
                                 const Cancellation &cancel) {
    const QueryLimits limits{1000, 4 * 1024 * 1024, 8192};
    const auto dbs = executeSoft(
        db,
        QStringLiteral("SELECT database_name, COALESCE(path, ''), COALESCE(readonly, false) "
                       "FROM duckdb_databases() WHERE NOT internal "
                       "ORDER BY CASE WHEN database_name = current_database() THEN 0 ELSE 1 END, database_name"),
        limits, cancel);
    if (dbs.cancelled || (cancel && cancel->load())) {
        out.cancelled = true;
        return;
    }

    if (dbs.error.isEmpty() && int(dbs.rows.size()) >= 2) {
        out.truncated |= dbs.truncated || dbs.cellTruncated;
        for (int i = 0; i < int(dbs.rows.size()); ++i) {
            const auto &row = dbs.rows.at(i);
            const QString name = row.value(0).toString();
            if (name.isEmpty())
                continue;
            const QString path = row.value(1).toString();
            const bool ro = row.value(2).toBool();
            const QString detail = ro
                ? (path.isEmpty() ? quesail::trText(QStringLiteral("只读"))
                                  : quesail::trText(QStringLiteral("只读 · %1")).arg(path))
                : path;
            out.nodes << makeChild(parent, QStringLiteral("database"), name, detail, true);
        }
        return;
    }

    // Single-catalog mode: keep schemas directly under connection for backwards compatibility.
    const auto schemas = db.execute(
        QStringLiteral("SELECT schema_name, catalog_name FROM information_schema.schemata "
                       "WHERE catalog_name = current_database() ORDER BY schema_name"),
        {10000, 8 * 1024 * 1024, 8192}, cancel);
    if (schemas.cancelled || (cancel && cancel->load())) {
        out.cancelled = true;
        return;
    }
    if (!schemas.error.isEmpty())
        throw std::runtime_error(schemas.error.toStdString());
    out.truncated |= schemas.truncated || schemas.cellTruncated;
    for (int i = 0; i < int(schemas.rows.size()); ++i) {
        const auto &row = schemas.rows.at(i);
        const QString schemaName = row.value(0).toString();
        if (schemaName.isEmpty())
            continue;
        auto node = makeChild(parent, QStringLiteral("schema"), schemaName, {}, true);
        node.database = row.value(1).toString();
        out.nodes << std::move(node);
    }
}

void loadDuckDbDatabaseSchemas(Database &db, const CatalogNode &parent, CatalogResult &out,
                               const Cancellation &cancel) {
    const QString catalogExpr = duckDbCatalogExpr(parent.database);
    const auto schemas = db.execute(
        QStringLiteral("SELECT schema_name FROM information_schema.schemata "
                       "WHERE catalog_name = ") + catalogExpr + QStringLiteral(" ORDER BY schema_name"),
        {10000, 8 * 1024 * 1024, 8192}, cancel);
    if (schemas.cancelled || (cancel && cancel->load())) {
        out.cancelled = true;
        return;
    }
    if (!schemas.error.isEmpty())
        throw std::runtime_error(schemas.error.toStdString());
    out.truncated |= schemas.truncated || schemas.cellTruncated;
    for (int i = 0; i < int(schemas.rows.size()); ++i) {
        const QString schemaName = schemas.rows.at(i).value(0).toString();
        if (schemaName.isEmpty())
            continue;
        auto node = makeChild(parent, QStringLiteral("schema"), schemaName, {}, true);
        node.database = parent.database;
        out.nodes << std::move(node);
    }
}

void loadDuckDbSchemaViews(Database &db, const CatalogNode &parent, CatalogResult &out,
                           const Cancellation &cancel) {
    const QString catalogExpr = duckDbCatalogExpr(parent.database);
    const QString schemaLit = sqlLit(parent.schema.isEmpty() ? QStringLiteral("main") : parent.schema);
    const QString withCommentsSql =
        QStringLiteral("SELECT view_name, comment FROM duckdb_views() "
                       "WHERE database_name = ") + catalogExpr +
        QStringLiteral(" AND NOT internal AND schema_name = ") + schemaLit +
        QStringLiteral(" ORDER BY view_name");
    auto res = executeSoft(db, withCommentsSql, {10000, 8 * 1024 * 1024, 8192}, cancel);
    if (!res.error.isEmpty() && !res.cancelled && !(cancel && cancel->load())) {
        const QString fallbackSql =
            QStringLiteral("SELECT table_name, '' FROM information_schema.tables "
                           "WHERE table_catalog = ") + catalogExpr +
            QStringLiteral(" AND table_schema = ") + schemaLit +
            QStringLiteral(" AND table_type LIKE '%VIEW%' ORDER BY table_name");
        res = db.execute(fallbackSql, {10000, 8 * 1024 * 1024, 8192}, cancel);
    }
    if (res.cancelled || (cancel && cancel->load())) {
        out.cancelled = true;
        return;
    }
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    out.truncated |= res.truncated || res.cellTruncated;

    int validated = 0;
    for (int i = 0; i < int(res.rows.size()); ++i) {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            return;
        }
        const auto &row = res.rows.at(i);
        const QString name = row.value(0).toString();
        if (name.isEmpty())
            continue;
        auto node = makeChild(parent, QStringLiteral("view"), name, {}, true, row.value(1).toString());
        if (validated < kMaxDuckDbViewValidations) {
            ++validated;
            const QString reason = validateDuckDbView(db, parent.database, parent.schema, name, cancel);
            if (!reason.isEmpty()) {
                node.tableProperties[QStringLiteral("objectStatus")] = QStringLiteral("INVALID");
                node.tableProperties[QStringLiteral("invalidReason")] = reason;
                node.detail = quesail::trText(QStringLiteral("无效视图 · %1")).arg(reason);
            }
        }
        out.nodes << std::move(node);
    }
}

QVector<QPair<QString, QString>> listDuckDbInvalidViews(Database &db, const QString &databaseName,
                                                        const Cancellation &cancel) {
    QVector<QPair<QString, QString>> invalid;
    const QString catalogExpr = duckDbCatalogExpr(databaseName);
    const auto res = executeSoft(
        db,
        QStringLiteral("SELECT schema_name, view_name FROM duckdb_views() "
                       "WHERE database_name = ") + catalogExpr +
            QStringLiteral(" AND NOT internal ORDER BY schema_name, view_name"),
        {500, 4 * 1024 * 1024, 4096}, cancel);
    if (!res.error.isEmpty() || res.cancelled || (cancel && cancel->load()))
        return invalid;
    for (int i = 0; i < int(res.rows.size()) && i < kMaxDuckDbViewValidations; ++i) {
        if (cancel && cancel->load())
            break;
        const QString schemaName = res.rows.at(i).value(0).toString();
        const QString viewName = res.rows.at(i).value(1).toString();
        if (viewName.isEmpty())
            continue;
        const QString reason = validateDuckDbView(db, databaseName, schemaName, viewName, cancel);
        if (!reason.isEmpty()) {
            const QString full = schemaName.isEmpty() ? viewName : (schemaName + QLatin1Char('.') + viewName);
            invalid.push_back(qMakePair(full, reason));
        }
    }
    return invalid;
}

} // namespace quesail
