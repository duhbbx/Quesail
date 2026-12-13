#include "quesail/migration_engine.hpp"

#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/package_design.hpp"
#include "quesail/pro_runtime.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/table_design.hpp"
#include "quesail/trigger_design.hpp"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QThread>
#include <QTime>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>

namespace quesail {
void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt);

namespace {

using K = DatabaseKind;

bool isPostgresFamily(DatabaseKind kind) {
    return usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
           usesPostgresCatalogDdl(kind) || kind == K::Doltgres;
}

bool isSqliteFamily(DatabaseKind kind) {
    return kind == K::SQLite || usesRemoteSqliteDialect(kind);
}

bool isOracleFamily(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == K::YashanDb;
}

QString effectiveSchemaName(const ConnectionProfile &profile, const QString &schema) {
    const QString trimmed = schema.trimmed();
    if (!trimmed.isEmpty())
        return trimmed;
    if (isMySqlFamily(profile.driver))
        return profile.database;
    if (isSqliteFamily(profile.driver))
        return QStringLiteral("main");
    if (isPostgresFamily(profile.driver))
        return QStringLiteral("public");
    if (profile.driver == K::SQLServer)
        return QStringLiteral("dbo");
    return profile.database;
}

ConnectionProfile scopedProfileForSchema(const ConnectionProfile &profile, const QString &schema) {
    ConnectionProfile scoped = profile;
    if (isMySqlFamily(scoped.driver) && !schema.trimmed().isEmpty())
        scoped.database = schema.trimmed();
    scoped.advanced.initialSql.clear();
    return scoped;
}

QString sqlStringLiteral(QString text, DatabaseKind driver) {
    if (isMySqlFamily(driver))
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("'") + text + QStringLiteral("'");
}

QString formatSqlLiteralValue(const QVariant &value, DatabaseKind driver) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::Bool) {
        if (isPostgresFamily(driver) || driver == K::DuckDb)
            return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    }
    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong ||
        value.userType() == QMetaType::UInt || value.userType() == QMetaType::ULongLong) {
        return QString::number(value.toLongLong());
    }
    if (value.userType() == QMetaType::Double)
        return QString::number(value.toDouble(), 'g', 17);
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray hex = value.toByteArray().toHex();
        if (isSqliteFamily(driver) || isMySqlFamily(driver))
            return QStringLiteral("X'%1'").arg(QString::fromLatin1(hex));
        if (isPostgresFamily(driver))
            return QStringLiteral("'\\x%1'").arg(QString::fromLatin1(hex));
        if (driver == K::SQLServer)
            return QStringLiteral("0x%1").arg(QString::fromLatin1(hex));
        return QStringLiteral("'%1'").arg(QString::fromLatin1(hex));
    }
    QString text;
    if (value.userType() == QMetaType::QDateTime)
        text = value.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    else if (value.userType() == QMetaType::QDate)
        text = value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    else if (value.userType() == QMetaType::QTime)
        text = value.toTime().toString(QStringLiteral("HH:mm:ss"));
    else
        text = value.toString();
    return sqlStringLiteral(std::move(text), driver);
}

QVariant normalizeValueForTarget(const QVariant &value, const TableColumn &targetCol, DatabaseKind targetKind) {
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::QDateTime)
        return value.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (value.userType() == QMetaType::QDate)
        return value.toDate().toString(QStringLiteral("yyyy-MM-dd"));
    if (value.userType() == QMetaType::QTime)
        return value.toTime().toString(QStringLiteral("HH:mm:ss"));

    const QString upperType = targetCol.type.trimmed().toUpper();
    if (value.userType() == QMetaType::Bool) {
        if (isPostgresFamily(targetKind) || targetKind == K::DuckDb)
            return value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        if (upperType == QLatin1String("TEXT") || upperType.startsWith(QLatin1String("VARCHAR")))
            return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        return value.toBool() ? 1 : 0;
    }
    return value;
}

bool supportsMultiRowInsert(DatabaseKind kind) {
    return isSqliteFamily(kind) || isMySqlFamily(kind) || isPostgresFamily(kind) || kind == K::DuckDb;
}

bool supportsOnConflictUpsert(DatabaseKind kind) {
    return isSqliteFamily(kind) || isPostgresFamily(kind) || kind == K::DuckDb;
}

QString makeObjectKey(MigrationObjectKind kind, const QString &schema, const QString &name, const QString &detail = {}) {
    QString key = migrationObjectKindKey(kind) + QLatin1Char(':') + schema + QLatin1Char(':') + name;
    const QString trimmedDetail = detail.trimmed();
    const QString upperDetail = trimmedDetail.toUpper();
    if (!trimmedDetail.isEmpty() && !upperDetail.startsWith(QStringLiteral("SQL_")) &&
        (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure)) {
        key += QLatin1Char('(') + trimmedDetail.simplified() + QLatin1Char(')');
    }
    return key;
}

int objectKindOrderRank(MigrationObjectKind kind) {
    switch (kind) {
    case MigrationObjectKind::Sequence: return 0;
    case MigrationObjectKind::Type: return 1;
    case MigrationObjectKind::Table: return 2;
    case MigrationObjectKind::TableData: return 3;
    case MigrationObjectKind::Index: return 4;
    case MigrationObjectKind::Constraint: return 5;
    case MigrationObjectKind::ForeignKey: return 6;
    case MigrationObjectKind::View: return 7;
    case MigrationObjectKind::MaterializedView: return 8;
    case MigrationObjectKind::Function: return 9;
    case MigrationObjectKind::Procedure: return 10;
    case MigrationObjectKind::Package: return 11;
    case MigrationObjectKind::Trigger: return 12;
    case MigrationObjectKind::DbLink: return 13;
    }
    return 14;
}

QString suggestedActionForError(MigrationErrorCategory category, const QString &rawError) {
    const QString lower = rawError.toLower();
    switch (category) {
    case MigrationErrorCategory::Syntax:
        return QStringLiteral("在结构编辑器或 AI 转换中检查目标方言保留字、引号及语法差异后重试");
    case MigrationErrorCategory::Permission:
        return QStringLiteral("核对目标库账号的 CREATE / INSERT / ALTER 权限并确认未处于只读模式");
    case MigrationErrorCategory::DataTypeIncompatible:
        return QStringLiteral("调整目标字段类型精度或长度映射（如改用 TEXT / CLOB / NUMERIC）后重试");
    case MigrationErrorCategory::MissingDependency:
        return QStringLiteral("先迁移或补建缺失的基表、序列、函数或外键依赖对象后再重试");
    case MigrationErrorCategory::UniqueOrPkConflict:
        return QStringLiteral("切换数据冲突策略为“覆盖(Truncate)”或“主键冲突更新(Upsert)”，或清理目标重复数据");
    case MigrationErrorCategory::Timeout:
        return QStringLiteral("降低并发/批次大小或配置限流参数，检查目标库锁等待后断点续传");
    case MigrationErrorCategory::Charset:
        return QStringLiteral("将目标库或字段字符集调整为 UTF8MB4 / UTF-8 后重试");
    case MigrationErrorCategory::Other:
        if (lower.contains(QStringLiteral("already exists")) || lower.contains(QStringLiteral("已存在")))
            return QStringLiteral("对象冲突策略设为“覆盖”或“跳过”后重试");
        return QStringLiteral("查看原始 SQL 与错误详情，手工修正目标 DDL 后单独测试执行");
    }
    return {};
}

void addUniqueNote(QStringList &notes, const QString &note) {
    if (!note.isEmpty() && !notes.contains(note))
        notes.append(note);
}

bool matchesAnyQualifier(const QString &value, const QStringList &qualifiers, Qt::CaseSensitivity cs) {
    const QString trimmed = value.trimmed();
    if (trimmed.isEmpty())
        return false;
    for (const QString &q : qualifiers) {
        if (!q.isEmpty() && trimmed.compare(q, cs) == 0)
            return true;
    }
    return false;
}

QStringList collectSourceQualifiers(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                    const QString &extraSchema = {}) {
    QStringList quals;
    auto addQual = [&](const QString &raw) {
        const QString t = raw.trimmed();
        if (!t.isEmpty() && !quals.contains(t))
            quals.append(t);
    };
    if (!isSqliteFamily(source.driver))
        addQual(source.database);
    for (const QString &s : sourceSchemas)
        addQual(effectiveSchemaName(source, s));
    if (!extraSchema.trimmed().isEmpty())
        addQual(effectiveSchemaName(source, extraSchema));
    return quals;
}

bool isSqlIdentStart(QChar ch) {
    return ch.isLetter() || ch == QLatin1Char('_');
}

bool isSqlIdentChar(QChar ch) {
    return ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') || ch == QLatin1Char('#');
}

struct SqlIdentToken {
    QString raw;
    QString unquoted;
    bool wasQuoted = false;
};

bool parseSqlIdentAt(const QString &sql, int pos, int &endPos, SqlIdentToken &out) {
    const int len = sql.size();
    if (pos < 0 || pos >= len)
        return false;
    const QChar ch = sql[pos];

    if (ch == QLatin1Char('`')) {
        int j = pos + 1;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('`')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char('`')) {
                    ident.append(QLatin1Char('`'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if (ch == QLatin1Char('"')) {
        int j = pos + 1;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('"')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char('"')) {
                    ident.append(QLatin1Char('"'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if ((ch == QLatin1Char('U') || ch == QLatin1Char('u')) && pos + 2 < len &&
        sql[pos + 1] == QLatin1Char('&') && sql[pos + 2] == QLatin1Char('"')) {
        int j = pos + 3;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('"')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char('"')) {
                    ident.append(QLatin1Char('"'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if (ch == QLatin1Char('[')) {
        int j = pos + 1;
        QString ident;
        while (j < len) {
            if (sql[j] == QLatin1Char('\n') || sql[j] == QLatin1Char('\r'))
                return false;
            if (sql[j] == QLatin1Char(']')) {
                if (j + 1 < len && sql[j + 1] == QLatin1Char(']')) {
                    ident.append(QLatin1Char(']'));
                    j += 2;
                    continue;
                }
                endPos = j + 1;
                out = {sql.mid(pos, endPos - pos), ident, true};
                return !ident.isEmpty();
            }
            ident.append(sql[j++]);
        }
        return false;
    }

    if (isSqlIdentStart(ch)) {
        int j = pos + 1;
        while (j < len && isSqlIdentChar(sql[j]))
            ++j;
        endPos = j;
        const QString raw = sql.mid(pos, endPos - pos);
        out = {raw, raw, false};
        return true;
    }

    return false;
}

void rewriteSplitDdlQualifiers(TableSplitDdl &split,
                               const QStringList &sourceQualifiers,
                               const QString &targetQualifier,
                               DatabaseKind sourceKind,
                               DatabaseKind targetKind,
                               bool caseSensitive) {
    auto rw = [&](const QString &s) {
        return s.trimmed().isEmpty()
                   ? s
                   : rewriteSchemaAndDatabaseReferences(s, sourceQualifiers, targetQualifier,
                                                        sourceKind, targetKind, caseSensitive);
    };
    split.baseTableSql = rw(split.baseTableSql);
    split.primaryKeySql = rw(split.primaryKeySql);
    for (QString &s : split.uniqueIndexSqls)
        s = rw(s);
    for (QString &s : split.normalIndexSqls)
        s = rw(s);
    for (QString &s : split.constraintSqls)
        s = rw(s);
    for (QString &s : split.foreignKeySqls)
        s = rw(s);
}

void normalizeForeignKeyReferenceTarget(TableObject &tobj,
                                        DatabaseKind targetKind,
                                        const QString &effTargetSchema,
                                        const QString &effTargetDatabase,
                                        const QStringList &sourceQualifiers,
                                        Qt::CaseSensitivity cs) {
    if (tobj.kind != TableObjectKind::ForeignKey)
        return;
    if (isSqliteFamily(targetKind)) {
        tobj.referenceSchema.clear();
        tobj.referenceDatabase.clear();
        return;
    }
    if (isMySqlFamily(targetKind)) {
        if (tobj.referenceSchema.trimmed().isEmpty() ||
            matchesAnyQualifier(tobj.referenceSchema, sourceQualifiers, cs)) {
            tobj.referenceSchema = effTargetSchema;
        }
        if (tobj.referenceDatabase.trimmed().isEmpty() ||
            matchesAnyQualifier(tobj.referenceDatabase, sourceQualifiers, cs)) {
            tobj.referenceDatabase = effTargetSchema;
        }
        return;
    }
    if (tobj.referenceSchema.trimmed().isEmpty() ||
        matchesAnyQualifier(tobj.referenceSchema, sourceQualifiers, cs)) {
        tobj.referenceSchema = effTargetSchema;
    }
    if (!tobj.referenceDatabase.trimmed().isEmpty() &&
        matchesAnyQualifier(tobj.referenceDatabase, sourceQualifiers, cs)) {
        tobj.referenceDatabase = effTargetDatabase;
    }
}

struct ResolvedTransferColumns {
    QVector<TableColumn> transferCols;
    QStringList srcQuotedCols;
    QStringList dstQuotedCols;
    QVector<int> pkColIndices;
    QStringList srcPkQuoted;
    QStringList dstPkQuoted;
    TableDefinition srcOrderDef;
};

bool syncTableDefinitionFromMappings(MigrationObjectPlan &obj, DatabaseKind targetKind) {
    if (obj.kind != MigrationObjectKind::Table)
        return false;
    auto &tp = obj.tablePlan;
    if (tp.targetDefinition.columns.isEmpty() || tp.columnMappings.isEmpty())
        return false;

    bool changed = false;
    QHash<QString, QString> renamedCols;
    const int n = tp.targetDefinition.columns.size();
    for (int i = 0; i < n; ++i) {
        auto &col = tp.targetDefinition.columns[i];
        const ColumnTypeMapping *cm = nullptr;
        if (i < tp.columnMappings.size()) {
            const auto &cand = tp.columnMappings[i];
            const QString effCand = cand.effectiveTargetColumnName();
            if (effCand.compare(col.name, Qt::CaseInsensitive) == 0 ||
                cand.columnName.compare(col.name, Qt::CaseInsensitive) == 0 ||
                (!col.originalName.isEmpty() && cand.columnName.compare(col.originalName, Qt::CaseInsensitive) == 0) ||
                tp.columnMappings.size() == n) {
                cm = &cand;
            }
        }
        if (!cm) {
            for (const auto &cand : tp.columnMappings) {
                if (cand.effectiveTargetColumnName().compare(col.name, Qt::CaseInsensitive) == 0 ||
                    cand.columnName.compare(col.name, Qt::CaseInsensitive) == 0 ||
                    (!col.originalName.isEmpty() && cand.columnName.compare(col.originalName, Qt::CaseInsensitive) == 0)) {
                    cm = &cand;
                    break;
                }
            }
        }
        if (!cm)
            continue;

        const QString effName = cm->effectiveTargetColumnName().trimmed();
        if (!effName.isEmpty()) {
            if (!cm->columnName.trimmed().isEmpty() && effName != cm->columnName.trimmed())
                renamedCols.insert(cm->columnName.trimmed().toCaseFolded(), effName);
            if (col.name != effName) {
                renamedCols.insert(col.name.toCaseFolded(), effName);
                col.name = effName;
                changed = true;
            }
        }
        if (!cm->targetType.trimmed().isEmpty() && col.type != cm->targetType.trimmed()) {
            col.type = cm->targetType.trimmed();
            changed = true;
        }
    }

    if (!renamedCols.isEmpty()) {
        for (auto &tobj : tp.targetDefinition.objects) {
            bool objColsChanged = false;
            for (QString &c : tobj.columns) {
                const auto it = renamedCols.constFind(c.toCaseFolded());
                if (it != renamedCols.constEnd() && c != it.value()) {
                    c = it.value();
                    objColsChanged = true;
                    changed = true;
                }
            }
            if (objColsChanged && tobj.kind == TableObjectKind::Index && !tobj.columns.isEmpty()) {
                bool simpleList = tobj.expression.trimmed().isEmpty();
                if (!simpleList) {
                    try {
                        simpleList = (parseIdentifierList(tobj.expression, targetKind).size() == tobj.columns.size());
                    } catch (const std::exception &) {
                        simpleList = false;
                    }
                }
                if (simpleList)
                    tobj.expression = formatIdentifierList(tobj.columns, targetKind);
            }
        }
        for (QString &pk : obj.primaryKeyColumns) {
            const auto it = renamedCols.constFind(pk.toCaseFolded());
            if (it != renamedCols.constEnd() && pk != it.value()) {
                pk = it.value();
                changed = true;
            }
        }
    }
    return changed;
}

ResolvedTransferColumns resolveTransferColumns(const MigrationObjectPlan &obj,
                                               const TableDefinition &targetDef,
                                               DatabaseKind sourceKind,
                                               DatabaseKind targetKind,
                                               bool caseSensitive) {
    ResolvedTransferColumns out;
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const auto &mappings = obj.tablePlan.columnMappings;

    auto findMapping = [&](int idx, const TableColumn &col) -> const ColumnTypeMapping * {
        if (idx >= 0 && idx < mappings.size()) {
            const auto &m = mappings[idx];
            const QString effTarget = m.effectiveTargetColumnName();
            if (effTarget.compare(col.name, cs) == 0 ||
                m.columnName.compare(col.name, cs) == 0 ||
                (!col.originalName.isEmpty() && m.columnName.compare(col.originalName, cs) == 0)) {
                return &m;
            }
        }
        for (const auto &m : mappings) {
            const QString effTarget = m.effectiveTargetColumnName();
            if (!effTarget.isEmpty() && effTarget.compare(col.name, cs) == 0)
                return &m;
            if (!col.originalName.isEmpty() && m.columnName.compare(col.originalName, cs) == 0)
                return &m;
            if (m.columnName.compare(col.name, cs) == 0)
                return &m;
        }
        return nullptr;
    };

    QSet<QString> pkSet;
    for (const QString &pk : obj.primaryKeyColumns)
        pkSet.insert(caseSensitive ? pk : pk.toCaseFolded());

    QVector<QPair<int, int>> pkColOrderAndPos;
    out.srcOrderDef.withoutRowid = targetDef.withoutRowid;

    for (int i = 0; i < targetDef.columns.size(); ++i) {
        const auto &col = targetDef.columns[i];
        if (!col.generatedExpression.isEmpty())
            continue;
        const ColumnTypeMapping *cm = findMapping(i, col);
        const QString srcColName = (cm && !cm->columnName.trimmed().isEmpty())
                                       ? cm->columnName.trimmed()
                                       : (!col.originalName.trimmed().isEmpty() ? col.originalName.trimmed() : col.name);
        QString dstColName = cm ? cm->effectiveTargetColumnName().trimmed() : col.name;
        if (dstColName.isEmpty())
            dstColName = col.name;

        const int pos = out.transferCols.size();
        TableColumn dstCol = col;
        dstCol.name = dstColName;
        if (cm && !cm->targetType.trimmed().isEmpty())
            dstCol.type = cm->targetType.trimmed();
        out.transferCols.push_back(std::move(dstCol));

        TableColumn srcCol = col;
        srcCol.name = srcColName;
        out.srcOrderDef.columns.push_back(std::move(srcCol));

        out.srcQuotedCols.append(quoteIdentifier(srcColName, sourceKind));
        out.dstQuotedCols.append(quoteIdentifier(dstColName, targetKind));

        const QString dstKey = caseSensitive ? dstColName : dstColName.toCaseFolded();
        const QString colKey = caseSensitive ? col.name : col.name.toCaseFolded();
        const QString srcKey = caseSensitive ? srcColName : srcColName.toCaseFolded();
        if (col.primaryKey > 0 || pkSet.contains(dstKey) || pkSet.contains(colKey) || pkSet.contains(srcKey)) {
            const int order = col.primaryKey > 0 ? col.primaryKey : (pos + 1);
            pkColOrderAndPos.append({order, pos});
        }
    }

    std::stable_sort(pkColOrderAndPos.begin(), pkColOrderAndPos.end(),
                     [](const auto &a, const auto &b) { return a.first < b.first; });
    for (const auto &pair : pkColOrderAndPos) {
        out.pkColIndices.append(pair.second);
        out.srcPkQuoted.append(out.srcQuotedCols[pair.second]);
        out.dstPkQuoted.append(out.dstQuotedCols[pair.second]);
    }
    return out;
}

void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next) {
    auto rank = [](DdlConversionStatus s) {
        switch (s) {
        case DdlConversionStatus::AutoSuccess: return 0;
        case DdlConversionStatus::Warning: return 1;
        case DdlConversionStatus::ManualRequired: return 2;
        case DdlConversionStatus::ManuallyEdited: return 3;
        }
        return 0;
    };
    if (rank(next) > rank(status))
        status = next;
}

QString replaceOutsideStrings(const QString &sql, const QRegularExpression &rx,
                              const std::function<QString(const QRegularExpressionMatch &)> &replacer,
                              bool *changed = nullptr) {
    QString out;
    out.reserve(sql.size());
    int pos = 0;
    const int len = sql.size();

    auto processSegment = [&](const QString &seg) -> QString {
        if (seg.isEmpty())
            return seg;
        QString result;
        int last = 0;
        auto it = rx.globalMatch(seg);
        while (it.hasNext()) {
            const auto m = it.next();
            const QString rep = replacer(m);
            if (rep != m.captured(0) && changed)
                *changed = true;
            result.append(seg.mid(last, m.capturedStart() - last));
            result.append(rep);
            last = m.capturedEnd();
        }
        result.append(seg.mid(last));
        return result;
    };

    while (pos < len) {
        const int nextQuote = sql.indexOf(QLatin1Char('\''), pos);
        if (nextQuote < 0) {
            out.append(processSegment(sql.mid(pos)));
            break;
        }
        out.append(processSegment(sql.mid(pos, nextQuote - pos)));
        int endQuote = nextQuote + 1;
        while (endQuote < len) {
            if (sql[endQuote] == QLatin1Char('\'')) {
                if (endQuote + 1 < len && sql[endQuote + 1] == QLatin1Char('\''))
                    endQuote += 2;
                else {
                    ++endQuote;
                    break;
                }
            } else {
                ++endQuote;
            }
        }
        out.append(sql.mid(nextQuote, endQuote - nextQuote));
        pos = endQuote;
    }
    return out;
}

/** Reads SQLite objects directly from sqlite_schema / sqlite_master when needed. */
QVector<CatalogNode> loadSqliteMasterNodes(Database &db, const QString &schema, const QString &type,
                                           const QString &nodeKind, const Cancellation &cancel) {
    QVector<CatalogNode> nodes;
    const QString effectiveSchema = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    const QString sql = QStringLiteral(
                            "SELECT name, tbl_name, sql FROM %1.sqlite_schema "
                            "WHERE type=%2 AND name NOT LIKE 'sqlite_%' AND sql IS NOT NULL ORDER BY name")
                            .arg(quoteIdentifier(effectiveSchema, K::SQLite), sqlStringLiteral(type, K::SQLite));
    QueryResult res;
    try {
        res = db.execute(sql, {4096, 16 * 1024 * 1024, 1048576}, cancel);
    } catch (const std::exception &) {
        const QString legacySql = QStringLiteral(
                                      "SELECT name, tbl_name, sql FROM %1.sqlite_master "
                                      "WHERE type=%2 AND name NOT LIKE 'sqlite_%' AND sql IS NOT NULL ORDER BY name")
                                      .arg(quoteIdentifier(effectiveSchema, K::SQLite), sqlStringLiteral(type, K::SQLite));
        res = db.execute(legacySql, {4096, 16 * 1024 * 1024, 1048576}, cancel);
    }
    if (res.cancelled || (cancel && cancel->load()))
        return nodes;
    if (!res.error.isEmpty())
        return nodes;
    for (const auto &row : res.rows) {
        const QString name = row.value(0).toString();
        if (name.isEmpty())
            continue;
        CatalogNode node;
        node.kind = nodeKind;
        node.name = name;
        node.object = name;
        node.schema = effectiveSchema;
        node.key = row.value(1).toString();
        node.tableProperties[QStringLiteral("sqliteDdl")] = row.value(2).toString();
        nodes.push_back(std::move(node));
    }
    return nodes;
}

QString readSourceObjectDdl(Database &srcDb, const ConnectionProfile &scopedSrc, const CatalogNode &node,
                            MigrationObjectKind kind, const Cancellation &cancel) {
    if (const QString cachedSqlite = node.tableProperties.value(QStringLiteral("sqliteDdl")).toString();
        !cachedSqlite.trimmed().isEmpty()) {
        return cachedSqlite;
    }
    if (const QString cachedView = node.tableProperties.value(QStringLiteral("sqliteViewDefinition")).toString();
        !cachedView.trimmed().isEmpty()) {
        return cachedView;
    }

    try {
        if (kind == MigrationObjectKind::Sequence) {
            const SourceDefinition def = readSequenceDefinition(srcDb, scopedSrc, node, cancel);
            const QString createDdl = def.sql.trimmed();
            if (!createDdl.isEmpty())
                return createDdl;
            const QString editDdl = sequenceEditSql(def).trimmed();
            if (!editDdl.isEmpty())
                return editDdl;
        }
        if (kind == MigrationObjectKind::Type) {
            const K sk = scopedSrc.driver;
            const QString typeName = node.object.isEmpty() ? node.name : node.object;
            const QString typeSchema = effectiveSchemaName(scopedSrc, node.schema);
            if (sk == K::SQLServer) {
                const QString q = QStringLiteral(
                    "SELECT t.user_type_id, t.is_table_type, TYPE_NAME(t.system_type_id), "
                    "t.max_length, t.precision, t.scale, t.is_nullable "
                    "FROM sys.types t JOIN sys.schemas s ON s.schema_id=t.schema_id "
                    "WHERE t.is_user_defined=1 AND s.name=%1 AND t.name=%2")
                                      .arg(sqlStringLiteral(typeSchema, sk), sqlStringLiteral(typeName, sk));
                const QueryResult r = srcDb.execute(q, {4, 65536, 4096}, cancel);
                if (r.error.isEmpty() && !r.rows.isEmpty()) {
                    const QString userTypeId = r.rows.front().value(0).toString();
                    const bool isTableType = r.rows.front().value(1).toBool();
                    const QString qType = quoteIdentifier(typeSchema, sk) + QLatin1Char('.') + quoteIdentifier(typeName, sk);
                    if (isTableType) {
                        const QString colQuery = QStringLiteral(
                            "SELECT c.name, "
                            "CASE "
                            "  WHEN TYPE_NAME(c.system_type_id) IN (N'decimal',N'numeric') "
                            "    THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',c.precision,N',',c.scale,N')') "
                            "  WHEN TYPE_NAME(c.system_type_id) IN (N'char',N'varchar',N'binary',N'varbinary',N'nchar',N'nvarchar') "
                            "    THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',"
                            "      CASE WHEN c.max_length=-1 THEN N'max' "
                            "           WHEN TYPE_NAME(c.system_type_id) IN (N'nchar',N'nvarchar') THEN CONVERT(nvarchar(6),c.max_length/2) "
                            "           ELSE CONVERT(nvarchar(6),c.max_length) END,N')') "
                            "  WHEN TYPE_NAME(c.system_type_id) IN (N'datetime2',N'datetimeoffset',N'time') "
                            "    THEN CONCAT(TYPE_NAME(c.system_type_id),N'(',c.scale,N')') "
                            "  WHEN TYPE_NAME(c.system_type_id)=N'float' THEN CONCAT(N'float(',c.precision,N')') "
                            "  ELSE TYPE_NAME(c.system_type_id) "
                            "END, c.is_nullable "
                            "FROM sys.table_types tt "
                            "JOIN sys.columns c ON c.object_id=tt.type_table_object_id "
                            "WHERE tt.user_type_id=%1 ORDER BY c.column_id")
                                                     .arg(userTypeId);
                        const QueryResult cr = srcDb.execute(colQuery, {512, 262144, 8192}, cancel);
                        if (cr.error.isEmpty() && !cr.rows.isEmpty()) {
                            QStringList cols;
                            for (const auto &crow : cr.rows) {
                                const QString cn = quoteIdentifier(crow.value(0).toString(), sk);
                                const QString ct = crow.value(1).toString().trimmed();
                                const bool nullable = crow.value(2).toBool();
                                cols.append(QStringLiteral("  %1 %2 %3").arg(cn, ct, nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL")));
                            }
                            return QStringLiteral("CREATE TYPE %1 AS TABLE (\n%2\n);")
                                .arg(qType, cols.join(QStringLiteral(",\n")));
                        }
                    } else {
                        QString base = r.rows.front().value(2).toString().trimmed();
                        const QString baseUpper = base.toUpper();
                        const int maxLen = r.rows.front().value(3).toInt();
                        const int prec = r.rows.front().value(4).toInt();
                        const int scale = r.rows.front().value(5).toInt();
                        const bool nullable = r.rows.front().value(6).toBool();
                        if (baseUpper == QLatin1String("DECIMAL") || baseUpper == QLatin1String("NUMERIC"))
                            base += QStringLiteral("(%1,%2)").arg(prec).arg(scale);
                        else if (baseUpper == QLatin1String("NCHAR") || baseUpper == QLatin1String("NVARCHAR"))
                            base += (maxLen == -1) ? QStringLiteral("(max)") : QStringLiteral("(%1)").arg(maxLen / 2);
                        else if (baseUpper == QLatin1String("CHAR") || baseUpper == QLatin1String("VARCHAR") ||
                                 baseUpper == QLatin1String("BINARY") || baseUpper == QLatin1String("VARBINARY"))
                            base += (maxLen == -1) ? QStringLiteral("(max)") : QStringLiteral("(%1)").arg(maxLen);
                        return QStringLiteral("CREATE TYPE %1 FROM %2 %3;")
                            .arg(qType, base, nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
                    }
                }
            } else if (isPostgresFamily(sk)) {
                const QString qType = quoteIdentifier(typeSchema, sk) + QLatin1Char('.') + quoteIdentifier(typeName, sk);
                const QString infoQ = QStringLiteral(
                    "SELECT t.oid, t.typtype, t.typrelid FROM pg_catalog.pg_type t "
                    "JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace "
                    "WHERE n.nspname=%1 AND t.typname=%2")
                                          .arg(sqlStringLiteral(typeSchema, sk), sqlStringLiteral(typeName, sk));
                const QueryResult ir = srcDb.execute(infoQ, {4, 65536, 4096}, cancel);
                if (ir.error.isEmpty() && !ir.rows.isEmpty()) {
                    const QString oid = ir.rows.front().value(0).toString();
                    const QString typtype = ir.rows.front().value(1).toString();
                    const QString typrelid = ir.rows.front().value(2).toString();
                    if (typtype == QLatin1String("e")) {
                        const QueryResult er = srcDb.execute(
                            QStringLiteral("SELECT enumlabel FROM pg_catalog.pg_enum WHERE enumtypid=%1 ORDER BY enumsortorder").arg(oid),
                            {1024, 65536, 4096}, cancel);
                        if (er.error.isEmpty() && !er.rows.isEmpty()) {
                            QStringList labels;
                            for (const auto &lrow : er.rows)
                                labels.append(sqlStringLiteral(lrow.value(0).toString(), sk));
                            return QStringLiteral("CREATE TYPE %1 AS ENUM (%2);")
                                .arg(qType, labels.join(QStringLiteral(", ")));
                        }
                    } else if (typtype == QLatin1String("c") && !typrelid.isEmpty() && typrelid != QLatin1String("0")) {
                        const QueryResult ar = srcDb.execute(
                            QStringLiteral("SELECT a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod) "
                                           "FROM pg_catalog.pg_attribute a WHERE a.attrelid=%1 AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum")
                                .arg(typrelid),
                            {512, 65536, 4096}, cancel);
                        if (ar.error.isEmpty() && !ar.rows.isEmpty()) {
                            QStringList attrs;
                            for (const auto &arow : ar.rows)
                                attrs.append(QStringLiteral("  %1 %2").arg(quoteIdentifier(arow.value(0).toString(), sk), arow.value(1).toString()));
                            return QStringLiteral("CREATE TYPE %1 AS (\n%2\n);")
                                .arg(qType, attrs.join(QStringLiteral(",\n")));
                        }
                    }
                }
            } else if (isOracleFamily(sk) || sk == K::Dameng || sk == K::YashanDb) {
                const QString ddlQ = QStringLiteral("SELECT DBMS_METADATA.GET_DDL('TYPE', %1, %2) FROM dual")
                                         .arg(sqlStringLiteral(typeName.toUpper(), sk), sqlStringLiteral(typeSchema.toUpper(), sk));
                try {
                    const QueryResult dr = srcDb.execute(ddlQ, {4, 262144, 8192}, cancel);
                    if (dr.error.isEmpty() && !dr.rows.isEmpty()) {
                        const QString resDdl = dr.rows.front().value(0).toString().trimmed();
                        if (!resDdl.isEmpty())
                            return resDdl;
                    }
                } catch (const std::exception &) {
                }
            }
        }
        if (kind == MigrationObjectKind::Package) {
            const QString script = packageScript(srcDb, scopedSrc, node, cancel).trimmed();
            if (!script.isEmpty())
                return script;
        }
        if (kind == MigrationObjectKind::Trigger) {
            const SourceDefinition def = readTriggerDefinition(srcDb, scopedSrc, node, cancel);
            if (!def.sql.trimmed().isEmpty())
                return def.sql.trimmed();
        }
        if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure) {
            const SourceDefinition def = readRoutineDefinition(srcDb, scopedSrc, node, cancel);
            if (!def.sql.trimmed().isEmpty())
                return def.sql.trimmed();
        }
        if (kind == MigrationObjectKind::View || kind == MigrationObjectKind::MaterializedView) {
            const SourceDefinition def = readSourceDefinition(srcDb, scopedSrc, node, cancel);
            if (!def.sql.trimmed().isEmpty())
                return def.sql.trimmed();
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }

    // Generic fallback via definitionSql
    try {
        const QString defQuery = definitionSql(scopedSrc, node);
        if (!defQuery.trimmed().isEmpty()) {
            const QueryResult res = srcDb.execute(defQuery, {8, 4 * 1024 * 1024, 1048576}, cancel);
            if (res.error.isEmpty() && !res.rows.isEmpty()) {
                for (int c = 0; c < res.columns.size(); ++c) {
                    const QString col = res.columns[c].toLower();
                    if (col.startsWith(QStringLiteral("create ")) || col == QLatin1String("sql") ||
                        col == QLatin1String("definition") || col == QLatin1String("sql original statement")) {
                        const QString val = res.rows.front().value(c).toString().trimmed();
                        if (!val.isEmpty())
                            return val;
                    }
                }
                const QString firstVal = res.rows.front().value(0).toString().trimmed();
                if (!firstVal.isEmpty())
                    return firstVal;
            }
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }

    return {};
}

qint64 queryTableRowCountSafe(Database &db, const ConnectionProfile &profile, const CatalogNode &node,
                              const QString &whereFilter, const Cancellation &cancel) {
    const QString qualified = tableQualifiedName(profile, node);
    QString sql = QStringLiteral("SELECT COUNT(*) FROM ") + qualified;
    if (!whereFilter.trimmed().isEmpty())
        sql += QStringLiteral(" WHERE ") + whereFilter.trimmed();
    const QueryResult res = db.execute(sql, {1, 4096, 1024}, cancel);
    if (res.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    if (res.rows.isEmpty() || res.rows.front().isEmpty())
        return 0;
    return res.rows.front().front().toLongLong();
}

bool targetObjectExists(Database &dstDb, const ConnectionProfile &scopedDst, MigrationObjectKind kind,
                        const QString &schema, const QString &name, const Cancellation &cancel,
                        bool caseSensitive = false) {
    const K k = scopedDst.driver;
    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const QString effSchema = effectiveSchemaName(scopedDst, schema);
    CatalogNode node;
    node.kind = migrationObjectKindKey(kind);
    node.object = node.name = name;
    if (isMySqlFamily(k))
        node.database = effSchema;
    else
        node.schema = effSchema;

    auto anyRowMatchesName = [&](const QueryResult &r) -> bool {
        if (!r.error.isEmpty() || r.rows.isEmpty())
            return false;
        for (const auto &row : r.rows) {
            if (row.value(0).toString().compare(name, cs) == 0)
                return true;
        }
        return false;
    };

    try {
        if (isSqliteFamily(k)) {
            if (kind == MigrationObjectKind::Table || kind == MigrationObjectKind::View ||
                kind == MigrationObjectKind::MaterializedView || kind == MigrationObjectKind::Trigger) {
                const QString type = (kind == MigrationObjectKind::Table)
                                         ? QStringLiteral("table")
                                         : (kind == MigrationObjectKind::Trigger ? QStringLiteral("trigger")
                                                                                 : QStringLiteral("view"));
                const QString nameCond = caseSensitive
                                             ? QStringLiteral("name=%1").arg(sqlStringLiteral(name, k))
                                             : QStringLiteral("LOWER(name)=LOWER(%1)").arg(sqlStringLiteral(name, k));
                const QString q = QStringLiteral("SELECT name FROM %1.sqlite_schema WHERE type=%2 AND %3")
                                      .arg(quoteIdentifier(effSchema, k), sqlStringLiteral(type, k), nameCond);
                const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
                if (r.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (r.error.isEmpty())
                    return anyRowMatchesName(r);
                const QString legacyQ = QStringLiteral("SELECT name FROM %1.sqlite_master WHERE type=%2 AND %3")
                                            .arg(quoteIdentifier(effSchema, k), sqlStringLiteral(type, k), nameCond);
                const QueryResult lr = dstDb.execute(legacyQ, {16, 4096, 256}, cancel);
                if (lr.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (lr.error.isEmpty())
                    return anyRowMatchesName(lr);
            } else {
                return false;
            }
        }

        if (isMySqlFamily(k)) {
            QString q;
            const QString dbLit = sqlStringLiteral(effSchema, k);
            const QString nameLit = sqlStringLiteral(name, k);
            const auto schCond = [&](const QString &col) {
                return caseSensitive ? QStringLiteral("%1=%2").arg(col, dbLit)
                                     : QStringLiteral("LOWER(%1)=LOWER(%2)").arg(col, dbLit);
            };
            const auto objCond = [&](const QString &col) {
                return caseSensitive ? QStringLiteral("%1=%2").arg(col, nameLit)
                                     : QStringLiteral("LOWER(%1)=LOWER(%2)").arg(col, nameLit);
            };
            if (kind == MigrationObjectKind::Table) {
                q = QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE %1 AND %2 AND TABLE_TYPE <> 'VIEW'")
                        .arg(schCond(QStringLiteral("TABLE_SCHEMA")), objCond(QStringLiteral("TABLE_NAME")));
            } else if (kind == MigrationObjectKind::View || kind == MigrationObjectKind::MaterializedView) {
                q = QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE %1 AND %2 AND TABLE_TYPE = 'VIEW'")
                        .arg(schCond(QStringLiteral("TABLE_SCHEMA")), objCond(QStringLiteral("TABLE_NAME")));
            } else if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure) {
                q = QStringLiteral("SELECT ROUTINE_NAME FROM information_schema.ROUTINES WHERE %1 AND %2 AND ROUTINE_TYPE=%3")
                        .arg(schCond(QStringLiteral("ROUTINE_SCHEMA")),
                             objCond(QStringLiteral("ROUTINE_NAME")),
                             sqlStringLiteral(kind == MigrationObjectKind::Function ? QStringLiteral("FUNCTION") : QStringLiteral("PROCEDURE"), k));
            } else if (kind == MigrationObjectKind::Trigger) {
                q = QStringLiteral("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE %1 AND %2")
                        .arg(schCond(QStringLiteral("TRIGGER_SCHEMA")), objCond(QStringLiteral("TRIGGER_NAME")));
            } else if (kind == MigrationObjectKind::Sequence) {
                q = QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES WHERE %1 AND %2 AND TABLE_TYPE='SEQUENCE'")
                        .arg(schCond(QStringLiteral("TABLE_SCHEMA")), objCond(QStringLiteral("TABLE_NAME")));
            }
            if (!q.isEmpty()) {
                const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
                if (r.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (r.error.isEmpty())
                    return anyRowMatchesName(r);
            }
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (isPostgresFamily(k)) {
            const QString schLit = sqlStringLiteral(effSchema, k);
            const QString nameLit = sqlStringLiteral(name, k);
            const QString nspCond = caseSensitive ? QStringLiteral("n.nspname=%1").arg(schLit)
                                                  : QStringLiteral("LOWER(n.nspname)=LOWER(%1)").arg(schLit);
            const auto objCond = [&](const QString &col) {
                return caseSensitive ? QStringLiteral("%1=%2").arg(col, nameLit)
                                     : QStringLiteral("LOWER(%1)=LOWER(%2)").arg(col, nameLit);
            };
            QString q;
            if (kind == MigrationObjectKind::Table) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind IN ('r','p','f')")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::View) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind='v'")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::MaterializedView) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind='m'")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::Sequence) {
                q = QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE %1 AND %2 AND c.relkind='S'")
                        .arg(nspCond, objCond(QStringLiteral("c.relname")));
            } else if (kind == MigrationObjectKind::Type) {
                q = QStringLiteral("SELECT t.typname FROM pg_catalog.pg_type t JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace WHERE %1 AND %2")
                        .arg(nspCond, objCond(QStringLiteral("t.typname")));
            } else if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure) {
                q = QStringLiteral("SELECT p.proname FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace WHERE %1 AND %2")
                        .arg(nspCond, objCond(QStringLiteral("p.proname")));
            } else if (kind == MigrationObjectKind::Trigger) {
                q = QStringLiteral("SELECT t.tgname FROM pg_catalog.pg_trigger t JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE NOT t.tgisinternal AND %1 AND %2")
                        .arg(nspCond, objCond(QStringLiteral("t.tgname")));
            }
            if (!q.isEmpty()) {
                const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
                if (r.cancelled || (cancel && cancel->load()))
                    throw std::runtime_error("迁移已取消");
                if (r.error.isEmpty())
                    return anyRowMatchesName(r);
            }
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (isOracleFamily(k) || k == K::Dameng) {
            const QString ownerLit = sqlStringLiteral(caseSensitive ? effSchema : effSchema.toUpper(), k);
            const QString objLit = sqlStringLiteral(caseSensitive ? name : name.toUpper(), k);
            const QString q = caseSensitive
                                  ? QStringLiteral("SELECT object_name FROM all_objects WHERE owner=%1 AND object_name=%2")
                                        .arg(ownerLit, objLit)
                                  : QStringLiteral("SELECT object_name FROM all_objects WHERE UPPER(owner)=UPPER(%1) AND UPPER(object_name)=UPPER(%2)")
                                        .arg(ownerLit, objLit);
            const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
            if (r.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (r.error.isEmpty())
                return anyRowMatchesName(r);
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (k == K::SQLServer) {
            const QString schLit = sqlStringLiteral(effSchema, k);
            const QString nameLit = sqlStringLiteral(name, k);
            const QString q = caseSensitive
                                  ? QStringLiteral("SELECT o.name FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE s.name=%1 AND o.name=%2")
                                        .arg(schLit, nameLit)
                                  : QStringLiteral("SELECT o.name FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE LOWER(s.name)=LOWER(%1) AND LOWER(o.name)=LOWER(%2)")
                                        .arg(schLit, nameLit);
            const QueryResult r = dstDb.execute(q, {16, 4096, 256}, cancel);
            if (r.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (r.error.isEmpty())
                return anyRowMatchesName(r);
            if (kind != MigrationObjectKind::Table && kind != MigrationObjectKind::View &&
                kind != MigrationObjectKind::MaterializedView) {
                return false;
            }
        }

        if (kind == MigrationObjectKind::Table || kind == MigrationObjectKind::View ||
            kind == MigrationObjectKind::MaterializedView) {
            const QString q = QStringLiteral("SELECT 1 FROM ") + tableQualifiedName(scopedDst, node) +
                              QStringLiteral(" WHERE 1=0");
            const QueryResult r = dstDb.execute(q, {1, 4096, 256}, cancel);
            if (r.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            return r.error.isEmpty();
        }
    } catch (const std::exception &) {
        if (cancel && cancel->load())
            throw;
    }
    return false;
}

QString buildDropObjectSql(const ConnectionProfile &scopedDst, MigrationObjectKind kind,
                           const QString &schema, const QString &name) {
    const K k = scopedDst.driver;
    const QString effSchema = effectiveSchemaName(scopedDst, schema);
    QString qualified;
    if (isSqliteFamily(k)) {
        qualified = (effSchema.isEmpty() || effSchema == QLatin1String("main"))
                        ? quoteIdentifier(name, k)
                        : quoteIdentifier(effSchema, k) + QLatin1Char('.') + quoteIdentifier(name, k);
    } else if (effSchema.isEmpty()) {
        qualified = quoteIdentifier(name, k);
    } else {
        qualified = quoteIdentifier(effSchema, k) + QLatin1Char('.') + quoteIdentifier(name, k);
    }

    const bool supportsIfExists = !isOracleFamily(k) && k != K::Firebird && k != K::Db2;
    const QString ifExists = supportsIfExists ? QStringLiteral("IF EXISTS ") : QString{};
    const QString cascade = isPostgresFamily(k) ? QStringLiteral(" CASCADE") : QString{};
    const QString typeDropSuffix = (isOracleFamily(k) || k == K::Dameng || k == K::YashanDb || k == K::OceanBaseOracle)
                                       ? QStringLiteral(" FORCE")
                                       : cascade;

    switch (kind) {
    case MigrationObjectKind::Table:
        return QStringLiteral("DROP TABLE ") + ifExists + qualified + cascade;
    case MigrationObjectKind::View:
        return QStringLiteral("DROP VIEW ") + ifExists + qualified + cascade;
    case MigrationObjectKind::MaterializedView:
        if (isSqliteFamily(k) || isMySqlFamily(k))
            return QStringLiteral("DROP VIEW ") + ifExists + qualified;
        return QStringLiteral("DROP MATERIALIZED VIEW ") + ifExists + qualified + cascade;
    case MigrationObjectKind::Function:
        return QStringLiteral("DROP FUNCTION ") + ifExists + qualified + cascade;
    case MigrationObjectKind::Procedure:
        return QStringLiteral("DROP PROCEDURE ") + ifExists + qualified + cascade;
    case MigrationObjectKind::Trigger:
        if (isPostgresFamily(k))
            return {}; // PG DROP TRIGGER requires ON table_name
        return QStringLiteral("DROP TRIGGER ") + ifExists + qualified;
    case MigrationObjectKind::Sequence:
        return QStringLiteral("DROP SEQUENCE ") + ifExists + qualified + cascade;
    case MigrationObjectKind::Type:
        return QStringLiteral("DROP TYPE ") + ifExists + qualified + typeDropSuffix;
    case MigrationObjectKind::Package:
        return QStringLiteral("DROP PACKAGE ") + ifExists + qualified;
    case MigrationObjectKind::DbLink:
        return QStringLiteral("DROP DATABASE LINK ") + quoteIdentifier(name, k);
    case MigrationObjectKind::Index:
        return QStringLiteral("DROP INDEX ") + ifExists + qualified;
    case MigrationObjectKind::TableData:
    case MigrationObjectKind::Constraint:
    case MigrationObjectKind::ForeignKey:
        return {};
    }
    return {};
}

QString rewriteObjectNameInDdl(const QString &ddl, MigrationObjectKind kind, const QString &oldName,
                               const QString &newName, DatabaseKind targetKind) {
    if (oldName.compare(newName, Qt::CaseSensitive) == 0 || newName.trimmed().isEmpty())
        return ddl;
    const QString kindWord = [&]() -> QString {
        switch (kind) {
        case MigrationObjectKind::Table: return QStringLiteral("TABLE");
        case MigrationObjectKind::View: return QStringLiteral("VIEW");
        case MigrationObjectKind::MaterializedView: return QStringLiteral("MATERIALIZED\\s+VIEW");
        case MigrationObjectKind::Function: return QStringLiteral("FUNCTION");
        case MigrationObjectKind::Procedure: return QStringLiteral("PROCEDURE");
        case MigrationObjectKind::Trigger: return QStringLiteral("TRIGGER");
        case MigrationObjectKind::Sequence: return QStringLiteral("SEQUENCE");
        case MigrationObjectKind::Type: return QStringLiteral("TYPE");
        case MigrationObjectKind::Package: return QStringLiteral("PACKAGE(?:\\s+BODY)?");
        case MigrationObjectKind::DbLink: return QStringLiteral("(?:PUBLIC\\s+)?DATABASE\\s+LINK");
        case MigrationObjectKind::Index: return QStringLiteral("(?:UNIQUE\\s+)?INDEX");
        case MigrationObjectKind::TableData:
        case MigrationObjectKind::Constraint:
        case MigrationObjectKind::ForeignKey:
            return QStringLiteral("TABLE");
        }
        return QStringLiteral("TABLE");
    }();
    const QString escapedOld = QRegularExpression::escape(oldName);
    const QRegularExpression rx(
        QStringLiteral("^(\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:TEMP(?:ORARY)?\\s+)?") + kindWord +
            QStringLiteral("\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?(?:(?:[`\"\\[]?[^`\"\\[\\].\\s]+[`\"\\]]?\\.)?)?)") +
            QStringLiteral("(\"") + escapedOld + QStringLiteral("\"|`") + escapedOld + QStringLiteral("`|\\[") +
            escapedOld + QStringLiteral("\\]|\\b") + escapedOld + QStringLiteral("\\b(?=[\\s(;]|$))"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::MultilineOption);
    QString out = ddl;
    QVector<QRegularExpressionMatch> matches;
    for (auto it = rx.globalMatch(out); it.hasNext();)
        matches.push_back(it.next());
    const QString quotedNew = quoteIdentifier(newName, targetKind);
    for (int i = matches.size() - 1; i >= 0; --i)
        out.replace(matches[i].capturedStart(2), matches[i].capturedLength(2), quotedNew);
    if (kind == MigrationObjectKind::Type) {
        const QString escapedRow = QRegularExpression::escape(oldName + QStringLiteral("_ROW"));
        const QRegularExpression rowRx(
            QStringLiteral("(\"") + escapedRow + QStringLiteral("\"|`") + escapedRow + QStringLiteral("`|\\[") +
                escapedRow + QStringLiteral("\\]|\\b") + escapedRow + QStringLiteral("\\b(?=[\\s(.;]|$))"),
            QRegularExpression::CaseInsensitiveOption);
        out = replaceOutsideStrings(out, rowRx, [&](const QRegularExpressionMatch &) {
            return quoteIdentifier(newName + QStringLiteral("_ROW"), targetKind);
        });
    }
    return out;
}

QStringList splitExecutableStatements(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind) {
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
        kind == MigrationObjectKind::Trigger || kind == MigrationObjectKind::Package) {
        return {trimmed};
    }
    try {
        const sql::Dialect dialect = scriptDialect(targetKind);
        const auto spans = sql::splitStatements(trimmed.toStdString(), dialect);
        if (!spans.empty()) {
            QStringList stmts;
            const std::string utf8 = trimmed.toStdString();
            for (const auto &sp : spans) {
                const auto sv = sql::statementSource(utf8, sp, dialect);
                QString s = QString::fromUtf8(sv.data(), static_cast<int>(sv.size())).trimmed();
                if (s.endsWith(QLatin1Char(';')) && !sp.compound && targetKind != K::SQLServer)
                    s.chop(1);
                s = s.trimmed();
                if (!s.isEmpty())
                    stmts.append(std::move(s));
            }
            if (!stmts.isEmpty())
                return stmts;
        }
    } catch (const std::exception &) {
    }
    return {trimmed};
}

MigrationPhase phaseForStatement(MigrationObjectKind kind, const QString &stmt) {
    if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
        kind == MigrationObjectKind::Package || kind == MigrationObjectKind::Trigger) {
        return MigrationPhase::RoutineCompile;
    }
    const QString upper = stmt.trimmed().left(96).toUpper();
    if (upper.startsWith(QStringLiteral("CREATE INDEX")) || upper.startsWith(QStringLiteral("CREATE UNIQUE INDEX")) ||
        upper.startsWith(QStringLiteral("CREATE BITMAP INDEX")) || upper.startsWith(QStringLiteral("CREATE GLOBAL INDEX")) ||
        upper.startsWith(QStringLiteral("CREATE CONTEXT INDEX"))) {
        return MigrationPhase::IndexCreate;
    }
    if (upper.startsWith(QStringLiteral("ALTER TABLE")) &&
        (upper.contains(QStringLiteral("ADD CONSTRAINT")) || upper.contains(QStringLiteral("ADD PRIMARY KEY")) ||
         upper.contains(QStringLiteral("ADD FOREIGN KEY")) || upper.contains(QStringLiteral("ADD UNIQUE")) ||
         upper.contains(QStringLiteral("ADD CHECK")))) {
        return MigrationPhase::ConstraintAdd;
    }
    return MigrationPhase::SchemaCreate;
}

std::optional<int> findColumnLengthOverride(const ColumnLengthPolicy &policy,
                                            const QString &tableColKey,
                                            bool caseSensitive = false) {
    const QString trimmed = tableColKey.trimmed();
    if (trimmed.isEmpty() || policy.perColumnLengthOverrides.isEmpty())
        return std::nullopt;
    const auto exact = policy.perColumnLengthOverrides.constFind(trimmed);
    if (exact != policy.perColumnLengthOverrides.cend() && exact.value() > 0)
        return exact.value();
    if (!caseSensitive) {
        for (auto it = policy.perColumnLengthOverrides.cbegin(); it != policy.perColumnLengthOverrides.cend(); ++it) {
            if (it.value() > 0 && it.key().compare(trimmed, Qt::CaseInsensitive) == 0)
                return it.value();
        }
    }
    const int firstDot = trimmed.indexOf(QLatin1Char('.'));
    const int lastDot = trimmed.lastIndexOf(QLatin1Char('.'));
    if (firstDot >= 0 && lastDot > firstDot) {
        const QString shortKey = trimmed.mid(firstDot + 1);
        const auto exactShort = policy.perColumnLengthOverrides.constFind(shortKey);
        if (exactShort != policy.perColumnLengthOverrides.cend() && exactShort.value() > 0)
            return exactShort.value();
        if (!caseSensitive) {
            for (auto it = policy.perColumnLengthOverrides.cbegin(); it != policy.perColumnLengthOverrides.cend(); ++it) {
                if (it.value() > 0 && it.key().compare(shortKey, Qt::CaseInsensitive) == 0)
                    return it.value();
            }
        }
    }
    return std::nullopt;
}

int engineMaxInlineVarchar(DatabaseKind targetKind, bool isNational) {
    if (isOracleFamily(targetKind) || targetKind == K::Dameng)
        return 4000;
    if (isMySqlFamily(targetKind))
        return 16383;
    if (targetKind == K::SQLServer)
        return isNational ? 4000 : 8000;
    if (targetKind == K::Db2)
        return 32672;
    return 10000000;
}

QString targetLargeTextType(DatabaseKind targetKind) {
    if (isMySqlFamily(targetKind))
        return QStringLiteral("LONGTEXT");
    if (targetKind == K::SQLServer)
        return QStringLiteral("NVARCHAR(MAX)");
    if (isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2)
        return QStringLiteral("CLOB");
    return QStringLiteral("TEXT");
}

QString resolveBaseMappedTypeForPolicy(const ColumnTypeMapping &cm, const TableColumn &col, DatabaseKind targetKind) {
    if (col.autoIncrement && isSqliteFamily(targetKind))
        return QStringLiteral("INTEGER");
    const QString src = cm.sourceType.trimmed();
    if (!src.isEmpty()) {
        const QString tgtUpper = cm.targetType.trimmed().toUpper();
        if (src.toUpper().startsWith(QStringLiteral("NUMBER")) &&
            (tgtUpper == QLatin1String("SMALLINT") || tgtUpper == QLatin1String("INTEGER") ||
             tgtUpper == QLatin1String("INT") || tgtUpper == QLatin1String("BIGINT") ||
             tgtUpper == QLatin1String("BOOLEAN") || tgtUpper == QLatin1String("BOOL"))) {
            const QString oraMapped = mapColumnTypeBetweenDialects(src, K::Oracle, targetKind);
            if (!oraMapped.isEmpty())
                return oraMapped;
        }
        const QString mapped = mapColumnTypeBetweenDialects(src, K::Unknown, targetKind);
        if (!mapped.isEmpty())
            return mapped;
    }
    if (!cm.targetType.trimmed().isEmpty())
        return cm.targetType.trimmed();
    return col.type.trimmed();
}

QString fallbackSplitObjectSql(const ConnectionProfile &target, const TableDefinition &def, const TableObject &obj) {
    const K k = target.driver;
    const QString qualTable = tableQualifiedName(target, def.node);
    if (obj.kind == TableObjectKind::Check) {
        if (obj.expression.trimmed().isEmpty())
            return {};
        return QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 CHECK (%3)")
            .arg(qualTable, quoteIdentifier(obj.name, k), obj.expression.trimmed());
    }
    if (obj.kind == TableObjectKind::ForeignKey) {
        if (obj.columns.isEmpty() || obj.referenceTable.isEmpty() || obj.referenceColumns.isEmpty())
            return {};
        CatalogNode refNode;
        refNode.kind = QStringLiteral("table");
        refNode.object = refNode.name = obj.referenceTable;
        if (isMySqlFamily(k)) {
            refNode.database = obj.referenceSchema.isEmpty()
                                   ? (obj.referenceDatabase.isEmpty() ? def.node.database : obj.referenceDatabase)
                                   : obj.referenceSchema;
        } else if (!isSqliteFamily(k)) {
            refNode.schema = obj.referenceSchema.isEmpty() ? def.node.schema : obj.referenceSchema;
        }
        QString sql = QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 FOREIGN KEY (%3) REFERENCES %4 (%5)")
                          .arg(qualTable, quoteIdentifier(obj.name, k),
                               formatIdentifierList(obj.columns, k),
                               tableQualifiedName(target, refNode),
                               formatIdentifierList(obj.referenceColumns, k));
        const QString del = obj.onDelete.trimmed().toUpper();
        const QString upd = obj.onUpdate.trimmed().toUpper();
        if (!del.isEmpty() && del != QLatin1String("NO ACTION"))
            sql += QStringLiteral(" ON DELETE ") + del;
        if (!upd.isEmpty() && upd != QLatin1String("NO ACTION") && !isOracleFamily(k))
            sql += QStringLiteral(" ON UPDATE ") + upd;
        return sql;
    }
    return {};
}

void executeBoundOrLiteral(Database &dstDb, const QString &boundSql, const QVector<QVariant> &args,
                           const QString &literalSql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("迁移已取消");
    try {
        const QueryResult res = args.isEmpty()
                                    ? dstDb.execute(boundSql, {1, 65536, 4096}, cancel)
                                    : dstDb.executeBound(boundSql, args, {1, 65536, 4096}, cancel);
        if (res.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("迁移已取消");
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        return;
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        if (!msg.contains(QStringLiteral("未实现参数绑定")))
            throw;
    }

    const QueryResult fallback = dstDb.execute(literalSql, {1, 65536, 4096}, cancel);
    if (fallback.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!fallback.error.isEmpty())
        throw std::runtime_error(fallback.error.toStdString());
}

QStringList buildOrderByColumns(const TableDefinition &def, DatabaseKind kind) {
    QVector<TableColumn> pkCols;
    for (const auto &col : def.columns) {
        if (col.primaryKey > 0)
            pkCols.push_back(col);
    }
    std::stable_sort(pkCols.begin(), pkCols.end(), [](const TableColumn &a, const TableColumn &b) {
        return a.primaryKey < b.primaryKey;
    });

    QStringList order;
    if (!pkCols.isEmpty()) {
        for (const auto &pk : pkCols)
            order.append(quoteIdentifier(pk.name, kind));
        return order;
    }
    if (isSqliteFamily(kind) && !def.withoutRowid) {
        order.append(QStringLiteral("_rowid_"));
        return order;
    }
    for (const auto &col : def.columns) {
        const QString upper = col.type.trimmed().toUpper();
        if (upper.contains(QStringLiteral("BLOB")) || upper.contains(QStringLiteral("CLOB")) ||
            upper.contains(QStringLiteral("BYTEA")) || upper.contains(QStringLiteral("IMAGE")) ||
            upper.contains(QStringLiteral("JSON")) || upper.contains(QStringLiteral("TEXT"))) {
            continue;
        }
        order.append(quoteIdentifier(col.name, kind));
        if (order.size() >= 4)
            break;
    }
    if (order.isEmpty() && kind == K::SQLServer)
        order.append(QStringLiteral("(SELECT NULL)"));
    return order;
}

QString buildKeysetPredicate(const QStringList &quotedPkCols, const QVariantList &lastValues, DatabaseKind driver) {
    if (quotedPkCols.isEmpty() || lastValues.size() != quotedPkCols.size())
        return {};
    if (quotedPkCols.size() == 1) {
        return QStringLiteral("%1 > %2").arg(quotedPkCols.first(), formatSqlLiteralValue(lastValues.first(), driver));
    }
    QStringList disjuncts;
    for (int i = 0; i < quotedPkCols.size(); ++i) {
        QStringList conjuncts;
        for (int j = 0; j < i; ++j) {
            conjuncts.append(QStringLiteral("%1 = %2").arg(quotedPkCols[j], formatSqlLiteralValue(lastValues[j], driver)));
        }
        conjuncts.append(QStringLiteral("%1 > %2").arg(quotedPkCols[i], formatSqlLiteralValue(lastValues[i], driver)));
        disjuncts.append(QStringLiteral("(") + conjuncts.join(QStringLiteral(" AND ")) + QStringLiteral(")"));
    }
    return QStringLiteral("(") + disjuncts.join(QStringLiteral(" OR ")) + QStringLiteral(")");
}

QString buildFilteredPagedSelectSql(const ConnectionProfile &source, const CatalogNode &node,
                                    const QStringList &quotedColumns, const QStringList &orderColumns,
                                    const QStringList &wherePredicates, qint64 offset, int limit) {
    const QString qualified = tableQualifiedName(source, node);
    QString sql = QStringLiteral("SELECT ") + quotedColumns.join(QStringLiteral(", ")) +
                  QStringLiteral(" FROM ") + qualified;
    if (!wherePredicates.isEmpty())
        sql += QStringLiteral(" WHERE ") + wherePredicates.join(QStringLiteral(" AND "));
    if (!orderColumns.isEmpty())
        sql += QStringLiteral(" ORDER BY ") + orderColumns.join(QStringLiteral(", "));

    const K k = source.driver;
    if (k == K::SQLServer || k == K::Db2 || k == K::Derby || k == K::HsqlDb || k == K::YashanDb) {
        if (k == K::SQLServer && orderColumns.isEmpty())
            sql += QStringLiteral(" ORDER BY (SELECT NULL)");
        sql += QStringLiteral(" OFFSET %1 ROWS FETCH NEXT %2 ROWS ONLY").arg(offset).arg(limit);
    } else if (isOracleFamily(k) || k == K::Dameng) {
        if (offset > 0) {
            sql = QStringLiteral("SELECT * FROM (SELECT q.*, ROWNUM AS QUESAIL_RN__ FROM (%1) q WHERE ROWNUM <= %2) "
                                 "WHERE QUESAIL_RN__ > %3 ORDER BY QUESAIL_RN__")
                      .arg(sql)
                      .arg(offset + limit)
                      .arg(offset);
        } else {
            sql = QStringLiteral("SELECT * FROM (%1) WHERE ROWNUM <= %2").arg(sql).arg(limit);
        }
    } else if (k == K::Firebird) {
        sql += QStringLiteral(" ROWS %1 TO %2").arg(offset + 1).arg(offset + limit);
    } else {
        sql += QStringLiteral(" LIMIT %1").arg(limit);
        if (offset > 0)
            sql += QStringLiteral(" OFFSET %1").arg(offset);
    }
    return sql;
}

void writeBatchRowsWithPolicy(Database &dstDb, const ConnectionProfile &target, const TableDefinition &targetDef,
                              const QVector<TableColumn> &transferCols, const QStringList &dstQuotedCols,
                              const QVector<int> &pkColIndices, const QVector<QVector<QVariant>> &rows,
                              DataConflictPolicy dataConflict, bool transactionPerChunk,
                              QString &lastExecutedSql, const Cancellation &cancel) {
    if (rows.isEmpty())
        return;

    const QString qualified = tableQualifiedName(target, targetDef.node);
    const QString colList = dstQuotedCols.join(QStringLiteral(", "));
    const K k = target.driver;
    const bool doUpsert = (dataConflict == DataConflictPolicy::UpsertByPrimaryKey && !pkColIndices.isEmpty());

    QStringList pkQuoted;
    QSet<int> pkIndexSet;
    for (int idx : pkColIndices) {
        pkQuoted.append(dstQuotedCols[idx]);
        pkIndexSet.insert(idx);
    }

    QStringList nonPkUpdatesPg;
    QStringList nonPkUpdatesMysql;
    for (int c = 0; c < transferCols.size(); ++c) {
        if (pkIndexSet.contains(c))
            continue;
        const QString qc = dstQuotedCols[c];
        nonPkUpdatesPg.append(QStringLiteral("%1 = EXCLUDED.%1").arg(qc));
        nonPkUpdatesMysql.append(QStringLiteral("%1 = VALUES(%1)").arg(qc));
    }

    bool useTransaction = false;
    if (transactionPerChunk) {
        try {
            const auto tx = dstDb.transaction(TransactionAction::Begin, cancel);
            if (tx.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (tx.error.isEmpty())
                useTransaction = true;
        } catch (const std::exception &) {
            useTransaction = false;
        }
    }

    bool identityInsertOn = false;
    const bool hasIdentity = std::any_of(transferCols.cbegin(), transferCols.cend(),
                                         [](const TableColumn &c) { return c.autoIncrement; }) ||
                             std::any_of(targetDef.columns.cbegin(), targetDef.columns.cend(),
                                         [](const TableColumn &c) { return c.autoIncrement; });
    auto cleanupIdentityInsert = [&]() {
        if (identityInsertOn) {
            try {
                dstDb.executeDefinition(QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" OFF"),
                                        {}, cancellation());
            } catch (...) {
            }
            identityInsertOn = false;
        }
    };

    auto enableIdentityInsert = [&](bool requireSuccess) {
        const QString sql = QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" ON");
        try {
            const auto result = dstDb.executeDefinition(sql, {}, cancel);
            if (result.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (!result.error.isEmpty())
                throw std::runtime_error(result.error.toStdString());
            identityInsertOn = true;
        } catch (const std::exception &e) {
            if (requireSuccess || (cancel && cancel->load()))
                throw std::runtime_error(QStringLiteral("%1：%2").arg(sql, QString::fromUtf8(e.what())).toStdString());
        }
    };

    try {
        if ((k == K::SQLServer || k == K::Dameng) && hasIdentity)
            enableIdentityInsert(k == K::Dameng);

        auto executeWithIdentityRetry = [&](const QString &boundSql,
                                            const QVector<QVariant> &args,
                                            const QString &literalSql) {
            try {
                executeBoundOrLiteral(dstDb, boundSql, args, literalSql, cancel);
            } catch (const std::exception &ex) {
                const QString msg = QString::fromUtf8(ex.what());
                if ((k == K::SQLServer || k == K::Dameng) && !identityInsertOn &&
                    msg.contains(QStringLiteral("IDENTITY_INSERT"), Qt::CaseInsensitive)) {
                    enableIdentityInsert(true);
                    if (identityInsertOn) {
                        executeBoundOrLiteral(dstDb, boundSql, args, literalSql, cancel);
                        return;
                    }
                }
                throw;
            }
        };

        const bool useSingleStmtUpsert = !doUpsert || supportsOnConflictUpsert(k) || isMySqlFamily(k);
        if (useSingleStmtUpsert && supportsMultiRowInsert(k)) {
            const int colsPerRow = qMax(1, transferCols.size());
            const int maxRowsPerStmt = qBound(1, 900 / colsPerRow, 200);
            for (int start = 0; start < rows.size(); start += maxRowsPerStmt) {
                if (cancel && cancel->load())
                    throw std::runtime_error("迁移已取消");
                const int end = qMin(rows.size(), start + maxRowsPerStmt);
                QVector<QVariant> args;
                args.reserve((end - start) * colsPerRow);
                QStringList tuplePlaceholders;
                QStringList tupleLiterals;
                tuplePlaceholders.reserve(end - start);
                tupleLiterals.reserve(end - start);

                for (int r = start; r < end; ++r) {
                    const auto &row = rows[r];
                    QStringList rowPh;
                    QStringList rowLit;
                    rowPh.reserve(colsPerRow);
                    rowLit.reserve(colsPerRow);
                    for (int c = 0; c < transferCols.size(); ++c) {
                        const QVariant rawVal = (c < row.size()) ? row[c] : QVariant{};
                        const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[c], k);
                        rowPh.append(bindDataColumn(args, normVal, k, transferCols[c]));
                        rowLit.append(formatSqlLiteralValue(normVal, k));
                    }
                    tuplePlaceholders.append(QStringLiteral("(") + rowPh.join(QStringLiteral(", ")) + QStringLiteral(")"));
                    tupleLiterals.append(QStringLiteral("(") + rowLit.join(QStringLiteral(", ")) + QStringLiteral(")"));
                }

                QString suffix;
                if (doUpsert) {
                    if (supportsOnConflictUpsert(k)) {
                        suffix = QStringLiteral(" ON CONFLICT (%1) %2")
                                     .arg(pkQuoted.join(QStringLiteral(", ")),
                                          nonPkUpdatesPg.isEmpty()
                                              ? QStringLiteral("DO NOTHING")
                                              : QStringLiteral("DO UPDATE SET ") + nonPkUpdatesPg.join(QStringLiteral(", ")));
                    } else if (isMySqlFamily(k)) {
                        const QString updateClause = nonPkUpdatesMysql.isEmpty()
                                                         ? QStringLiteral("%1 = VALUES(%1)").arg(pkQuoted.first())
                                                         : nonPkUpdatesMysql.join(QStringLiteral(", "));
                        suffix = QStringLiteral(" ON DUPLICATE KEY UPDATE ") + updateClause;
                    }
                }

                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3%4")
                                             .arg(qualified, colList, tuplePlaceholders.join(QStringLiteral(", ")), suffix);
                const QString literalSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3%4")
                                               .arg(qualified, colList, tupleLiterals.join(QStringLiteral(", ")), suffix);
                lastExecutedSql = literalSql.left(2048);
                executeWithIdentityRetry(boundSql, args, literalSql);
            }
        } else {
            for (const auto &row : rows) {
                if (cancel && cancel->load())
                    throw std::runtime_error("迁移已取消");
                if (doUpsert && !supportsOnConflictUpsert(k) && !isMySqlFamily(k)) {
                    // Fallback DELETE by PK + INSERT inside the chunk transaction.
                    QStringList pkConds;
                    QVector<QVariant> delArgs;
                    QStringList delLitConds;
                    for (int idx : pkColIndices) {
                        const QVariant rawVal = (idx < row.size()) ? row[idx] : QVariant{};
                        const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[idx], k);
                        pkConds.append(dstQuotedCols[idx] + QStringLiteral(" = ") +
                                       bindDataColumn(delArgs, normVal, k, transferCols[idx]));
                        delLitConds.append(dstQuotedCols[idx] + QStringLiteral(" = ") +
                                           formatSqlLiteralValue(normVal, k));
                    }
                    const QString delBound = QStringLiteral("DELETE FROM %1 WHERE %2")
                                                 .arg(qualified, pkConds.join(QStringLiteral(" AND ")));
                    const QString delLit = QStringLiteral("DELETE FROM %1 WHERE %2")
                                               .arg(qualified, delLitConds.join(QStringLiteral(" AND ")));
                    lastExecutedSql = delLit.left(2048);
                    executeBoundOrLiteral(dstDb, delBound, delArgs, delLit, cancel);
                }

                QVector<QVariant> args;
                args.reserve(transferCols.size());
                QStringList rowPh;
                QStringList rowLit;
                rowPh.reserve(transferCols.size());
                rowLit.reserve(transferCols.size());
                for (int c = 0; c < transferCols.size(); ++c) {
                    const QVariant rawVal = (c < row.size()) ? row[c] : QVariant{};
                    const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[c], k);
                    rowPh.append(bindDataColumn(args, normVal, k, transferCols[c]));
                    rowLit.append(formatSqlLiteralValue(normVal, k));
                }
                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                             .arg(qualified, colList, rowPh.join(QStringLiteral(", ")));
                const QString literalSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                               .arg(qualified, colList, rowLit.join(QStringLiteral(", ")));
                lastExecutedSql = literalSql.left(2048);
                executeWithIdentityRetry(boundSql, args, literalSql);
            }
        }

        cleanupIdentityInsert();
        if (useTransaction) {
            const auto commitRes = dstDb.transaction(TransactionAction::Commit, cancel);
            if (commitRes.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (!commitRes.error.isEmpty())
                throw std::runtime_error(commitRes.error.toStdString());
            useTransaction = false;
        }
    } catch (...) {
        cleanupIdentityInsert();
        if (useTransaction) {
            try {
                dstDb.transaction(TransactionAction::Rollback, cancellation());
            } catch (...) {
            }
        }
        throw;
    }
}

qint64 estimateRowPayloadBytes(const QVector<QVector<QVariant>> &rows) {
    qint64 total = 0;
    for (const auto &row : rows) {
        for (const auto &cell : row) {
            if (cell.userType() == QMetaType::QByteArray)
                total += cell.toByteArray().size();
            else if (cell.userType() == QMetaType::QString)
                total += cell.toString().toUtf8().size();
            else
                total += 8;
        }
    }
    return total;
}

QString sanitizeCheckpointTaskId(const QString &taskId) {
    QString clean = taskId.trimmed();
    clean.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_\\-]")), QStringLiteral("_"));
    if (clean.isEmpty())
        clean = QStringLiteral("default");
    return clean;
}

QString checkpointFilePath(const QString &checkpointDir, const QString &taskId) {
    return QDir(checkpointDir).filePath(sanitizeCheckpointTaskId(taskId) + QStringLiteral(".json"));
}

QJsonValue variantToCheckpointJson(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QJsonValue::Null;
    if (v.userType() == QMetaType::Bool)
        return QJsonValue(v.toBool());
    if (v.userType() == QMetaType::Int || v.userType() == QMetaType::LongLong ||
        v.userType() == QMetaType::UInt || v.userType() == QMetaType::ULongLong) {
        return QJsonValue(v.toLongLong());
    }
    if (v.userType() == QMetaType::Double)
        return QJsonValue(v.toDouble());
    return QJsonValue(v.toString());
}

QVariant checkpointJsonToVariant(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return {};
    if (val.isBool())
        return val.toBool();
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::floor(d) == d &&
            d >= static_cast<double>(std::numeric_limits<qint64>::min()) &&
            d <= static_cast<double>(std::numeric_limits<qint64>::max())) {
            const qint64 asLong = val.toVariant().toLongLong();
            if (static_cast<double>(asLong) == d)
                return asLong;
        }
        return d;
    }
    return val.toString();
}

bool compareNormalizedVariants(const QVariant &a, const QVariant &b) {
    if ((!a.isValid() || a.isNull()) && (!b.isValid() || b.isNull()))
        return true;
    if ((!a.isValid() || a.isNull()) != (!b.isValid() || b.isNull()))
        return false;
    if (a == b)
        return true;
    auto normStr = [](const QVariant &v) -> QString {
        if (v.userType() == QMetaType::Bool)
            return v.toBool() ? QStringLiteral("1") : QStringLiteral("0");
        if (v.userType() == QMetaType::QDateTime)
            return v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (v.userType() == QMetaType::QDate)
            return v.toDate().toString(QStringLiteral("yyyy-MM-dd"));
        if (v.userType() == QMetaType::QTime)
            return v.toTime().toString(QStringLiteral("HH:mm:ss"));
        if (v.userType() == QMetaType::QByteArray)
            return QString::fromLatin1(v.toByteArray().toHex());
        return v.toString().trimmed();
    };
    const QString sa = normStr(a);
    const QString sb = normStr(b);
    if (sa == sb)
        return true;
    bool okA = false, okB = false;
    const double da = sa.toDouble(&okA);
    const double db = sb.toDouble(&okB);
    if (okA && okB)
        return std::abs(da - db) <= 1e-9 * qMax(1.0, qMax(std::abs(da), std::abs(db)));
    if ((sa.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 && sb == QLatin1String("1")) ||
        (sa.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 && sb == QLatin1String("0")) ||
        (sb.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 && sa == QLatin1String("1")) ||
        (sb.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 && sa == QLatin1String("0"))) {
        return true;
    }
    return false;
}

MigrationTaskReport runMigrationTaskInternal(const ConnectionProfile &source, const ConnectionProfile &target,
                                             MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                             const QSet<QString> *filterKeys,
                                             const QHash<QString, int> *prevRetryCounts,
                                             const QSet<QString> *skipSchemaKeys,
                                             MigrationCheckpoint *checkpoint,
                                             const Cancellation &cancel,
                                             const std::shared_ptr<std::atomic_bool> &pauseFlag,
                                             const MigrationProgressCallback &progress) {
    MigrationTaskReport report;
    if (plan.taskId.trimmed().isEmpty())
        plan.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    report.taskId = plan.taskId;
    report.sourceName = source.name.trimmed().isEmpty() ? source.database : source.name;
    report.targetName = target.name.trimmed().isEmpty() ? target.database : target.name;
    report.sourceDriver = source.driver;
    report.targetDriver = target.driver;
    report.startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    const QString selModeStr = plan.selectionMode == ObjectSelectionMode::AllLive
                                   ? QStringLiteral("全库实时")
                                   : (plan.selectionMode == ObjectSelectionMode::Snapshot ? QStringLiteral("规划快照") : QStringLiteral("自定义对象"));
    const QString objPolStr = plan.objectConflict == ObjectConflictPolicy::Overwrite
                                  ? QStringLiteral("覆盖")
                                  : (plan.objectConflict == ObjectConflictPolicy::Skip ? QStringLiteral("跳过") : QStringLiteral("重命名"));
    const QString dataPolStr = plan.dataConflict == DataConflictPolicy::TruncateAndInsert
                                   ? QStringLiteral("清空重写")
                                   : (plan.dataConflict == DataConflictPolicy::Append ? QStringLiteral("追加") : QStringLiteral("主键冲突更新"));
    report.modeSummary = QStringLiteral("%1 · 对象:%2 · 数据:%3").arg(selModeStr, objPolStr, dataPolStr);

    QElapsedTimer totalTimer;
    totalTimer.start();

    auto isCancelled = [&]() { return cancel && cancel->load(); };
    auto isPaused = [&]() { return pauseFlag && pauseFlag->load(); };

    if (isCancelled()) {
        report.cancelled = true;
        report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return report;
    }
    if (target.readOnly) {
        MigrationErrorRecord err;
        err.objectKey = QStringLiteral("task:target");
        err.objectName = report.targetName;
        err.phase = MigrationPhase::SchemaCreate;
        err.category = MigrationErrorCategory::Permission;
        err.rawMessage = QStringLiteral("目标连接处于只读模式，无法执行迁移");
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        err.suggestedAction = suggestedActionForError(err.category, err.rawMessage);
        report.errors.push_back(std::move(err));
        report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        report.elapsedMs = totalTimer.elapsed();
        return report;
    }

    // Sync V3.1 case/matching policy from options when explicitly overridden.
    const bool effectiveCaseSensitive = plan.caseSensitiveMatching || options.caseSensitiveMatching;
    const auto casePolicy = (options.identifierCasePolicy != IdentifierCasePolicy::Preserve)
                                ? options.identifierCasePolicy
                                : plan.identifierCasePolicy;
    if (casePolicy != plan.identifierCasePolicy || effectiveCaseSensitive != plan.caseSensitiveMatching ||
        source.driver != target.driver || target.driver == K::Dameng || target.driver == K::Db2 ||
        isOracleFamily(target.driver) || isPostgresFamily(target.driver)) {
        applyIdentifierCaseAndSchemaPolicy(source, target, plan, casePolicy, effectiveCaseSensitive);
    } else {
        plan.caseSensitiveMatching = effectiveCaseSensitive;
    }

    // AllLive re-scan: discover newly added source objects and append to plan.objects while preserving edits.
    if (!filterKeys && plan.selectionMode == ObjectSelectionMode::AllLive && !plan.sourceSchemas.isEmpty()) {
        try {
            MigrationTaskPlan livePlan = planMigrationTask(
                source, plan.sourceSchemas, target, plan.targetSchema,
                plan.selectionMode, plan.objectConflict, plan.dataConflict, cancel);
            if (livePlan.cancelled || isCancelled()) {
                report.cancelled = true;
                report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                return report;
            }
            if (plan.identifierCasePolicy != IdentifierCasePolicy::TargetDefault || plan.caseSensitiveMatching) {
                applyIdentifierCaseAndSchemaPolicy(
                    source, target, livePlan, plan.identifierCasePolicy, plan.caseSensitiveMatching);
            }
            QSet<QString> knownKeys;
            for (const auto &obj : plan.objects)
                knownKeys.insert(obj.objectKey);
            for (const auto &liveObj : livePlan.objects) {
                if (!knownKeys.contains(liveObj.objectKey)) {
                    plan.objects.push_back(liveObj);
                    knownKeys.insert(liveObj.objectKey);
                }
            }
            std::stable_sort(plan.objects.begin(), plan.objects.end(),
                             [](const MigrationObjectPlan &a, const MigrationObjectPlan &b) {
                                 return objectKindOrderRank(a.kind) < objectKindOrderRank(b.kind);
                             });
        } catch (const std::exception &) {
            if (isCancelled()) {
                report.cancelled = true;
                report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                return report;
            }
        }
    }

    if (options.autoCreateTargetSchema && !plan.targetSchema.trimmed().isEmpty()) {
        const QString schemaErr = ensureTargetSchemaExists(target, plan.targetSchema, cancel);
        if (isCancelled()) {
            report.cancelled = true;
            report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            return report;
        }
        if (!schemaErr.isEmpty()) {
            MigrationErrorRecord err;
            err.objectKey = QStringLiteral("schema:") + plan.targetSchema;
            err.schema = plan.targetSchema;
            err.objectName = plan.targetSchema;
            err.phase = MigrationPhase::SchemaCreate;
            err.errorCode = extractMigrationErrorCode(schemaErr);
            err.category = classifyMigrationError(schemaErr);
            err.rawMessage = schemaErr;
            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            err.suggestedAction = suggestedActionForError(err.category, schemaErr);
            report.errors.push_back(std::move(err));
            if (!options.continueOnError) {
                report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                report.elapsedMs = totalTimer.elapsed();
                return report;
            }
        }
    }

    if (checkpoint) {
        checkpoint->taskId = report.taskId;
        checkpoint->sourceProfileId = source.id;
        checkpoint->targetProfileId = target.id;
        checkpoint->sourceSchemas = plan.sourceSchemas;
        checkpoint->targetSchema = plan.targetSchema;
    }

    auto persistCheckpoint = [&]() {
        if (!checkpoint || options.checkpointDir.trimmed().isEmpty())
            return;
        checkpoint->updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        saveMigrationCheckpoint(options.checkpointDir, *checkpoint);
    };

    auto makeTableDataKey = [](const QString &schema, const QString &tableName) {
        return makeObjectKey(MigrationObjectKind::TableData, schema, tableName);
    };

    MigrationProgressUpdate prog;
    struct SelectedSlotConfig {
        int planIndex = -1;
        bool runSchema = true;
        bool runData = false;
        QVector<int> subIndices;
    };
    QVector<SelectedSlotConfig> slotConfigs;
    for (int i = 0; i < plan.objects.size(); ++i) {
        const auto &obj = plan.objects[i];
        if (!obj.selected)
            continue;
        SelectedSlotConfig cfg;
        cfg.planIndex = i;
        if (!filterKeys) {
            cfg.runSchema = true;
            cfg.runData = (obj.kind == MigrationObjectKind::Table && obj.migrateData);
            if (obj.kind == MigrationObjectKind::Table) {
                for (int s = 0; s < obj.subObjects.size(); ++s) {
                    if (obj.subObjects[s].selected)
                        cfg.subIndices.push_back(s);
                }
            }
        } else {
            const bool directHit = filterKeys->contains(obj.objectKey);
            const QString dataKey = makeTableDataKey(obj.schema, obj.name);
            const bool dataHit = (obj.kind == MigrationObjectKind::Table && filterKeys->contains(dataKey));
            QVector<int> matchingSubs;
            if (obj.kind == MigrationObjectKind::Table) {
                for (int s = 0; s < obj.subObjects.size(); ++s) {
                    if (directHit || filterKeys->contains(obj.subObjects[s].objectKey)) {
                        if (obj.subObjects[s].selected || filterKeys->contains(obj.subObjects[s].objectKey))
                            matchingSubs.push_back(s);
                    }
                }
            }
            if (!directHit && !dataHit && matchingSubs.isEmpty())
                continue;
            cfg.runSchema = directHit;
            cfg.runData = (obj.kind == MigrationObjectKind::Table) &&
                          (dataHit || (directHit && obj.migrateData));
            cfg.subIndices = std::move(matchingSubs);
        }

        if (cfg.runSchema) {
            ++prog.totalObjects;
            if (obj.kind == MigrationObjectKind::Table) {
                ++prog.totalTables;
            } else if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
                ++prog.totalViews;
            } else if (obj.kind == MigrationObjectKind::Function || obj.kind == MigrationObjectKind::Procedure ||
                       obj.kind == MigrationObjectKind::Package) {
                ++prog.totalRoutines;
            } else {
                ++prog.totalOther;
            }
        }
        if (cfg.runData) {
            ++prog.totalObjects;
            prog.estimatedTotalRows += qMax<qint64>(0, obj.rowCount);
        }
        prog.totalObjects += cfg.subIndices.size();
        prog.totalOther += cfg.subIndices.size();
        slotConfigs.push_back(std::move(cfg));
    }

    QVector<int> stage1Slots;
    QVector<int> stage2TableSlots;
    QVector<int> stage3DataSlots;
    QVector<int> stage5ViewSlots;
    QVector<int> stage6RoutineSlots;
    QVector<int> stage7TriggerLinkSlots;

    struct Stage4SubTask {
        int slot = -1;
        int subPlanIndex = -1;
        int subResultIndex = -1;
    };
    QVector<Stage4SubTask> stage4SubTasks;

    QVector<MigrationObjectResult> objectResults(slotConfigs.size());
    QVector<MigrationObjectResult> dataResults(slotConfigs.size());
    QVector<bool> hasDataResult(slotConfigs.size(), false);
    QVector<MigrationObjectResult> subResults;

    QVector<bool> slotSchemaDone(slotConfigs.size(), false);
    QVector<bool> tableFailedInStage2(slotConfigs.size(), false);
    QVector<bool> tableSkippedInStage2(slotConfigs.size(), false);
    QVector<QString> slotEffectiveTargetNames(slotConfigs.size());
    QSet<QString> stage2CreatedTableKeys;

    const Qt::CaseSensitivity matchCs = plan.caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);

    auto tableStage2Ddl = [&](const MigrationObjectPlan &obj, const TableSplitDdl &split) -> QString {
        if (options.splitTableConstraints && !obj.manuallyEdited && !split.baseTableSql.trimmed().isEmpty()) {
            QString combined = split.baseTableSql.trimmed();
            if (!split.primaryKeySql.trimmed().isEmpty())
                combined += QStringLiteral(";\n") + split.primaryKeySql.trimmed() + QLatin1Char(';');
            return combined;
        }
        return obj.activeTargetDdl();
    };

    for (int slot = 0; slot < slotConfigs.size(); ++slot) {
        const auto &cfg = slotConfigs[slot];
        MigrationObjectPlan &obj = plan.objects[cfg.planIndex];
        QString effectiveTargetName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        if (plan.objectConflict == ObjectConflictPolicy::Rename &&
            effectiveTargetName.compare(obj.name, matchCs) == 0) {
            effectiveTargetName = transformIdentifierCase(obj.name, plan.identifierCasePolicy, target.driver) +
                                  QStringLiteral("_migrated");
            obj.targetName = effectiveTargetName;
        }
        slotEffectiveTargetNames[slot] = effectiveTargetName;

        MigrationObjectResult &res = objectResults[slot];
        res.objectKey = obj.objectKey;
        res.schema = obj.schema;
        res.objectName = obj.name;
        res.targetName = effectiveTargetName;
        res.kind = obj.kind;
        res.stageOrder = migrationStageOrder(obj.kind);
        res.status = QStringLiteral("pending");
        res.sourceRows = obj.rowCount;
        res.sourceDdl = obj.sourceDdl;
        res.targetDdl = (obj.kind == MigrationObjectKind::Table)
                            ? tableStage2Ddl(obj, obj.splitDdl)
                            : obj.activeTargetDdl();
        if (cfg.runSchema)
            report.sourceTotalBytes += qMax<qint64>(0, obj.sizeBytes);

        if (obj.kind == MigrationObjectKind::Sequence || obj.kind == MigrationObjectKind::Type) {
            if (cfg.runSchema)
                stage1Slots.push_back(slot);
        } else if (obj.kind == MigrationObjectKind::Table) {
            if (cfg.runSchema)
                stage2TableSlots.push_back(slot);
            if (cfg.runData) {
                hasDataResult[slot] = true;
                MigrationObjectResult &dRes = dataResults[slot];
                dRes.objectKey = makeTableDataKey(obj.schema, obj.name);
                dRes.parentObjectKey = obj.objectKey;
                dRes.schema = obj.schema;
                dRes.objectName = obj.name + QStringLiteral(" [数据]");
                dRes.targetName = effectiveTargetName + QStringLiteral(" [数据]");
                dRes.kind = MigrationObjectKind::TableData;
                dRes.stageOrder = static_cast<int>(MigrationStage::TableData);
                dRes.status = QStringLiteral("pending");
                dRes.sourceRows = obj.rowCount;
                dRes.sourceDdl = obj.previewSelectSql;
                dRes.targetDdl = obj.previewInsertSql;
                stage3DataSlots.push_back(slot);
            }
            if (!cfg.subIndices.isEmpty()) {
                for (int subPlanIdx : cfg.subIndices) {
                    const TableSubObjectPlan &sub = obj.subObjects[subPlanIdx];
                    const int resIdx = subResults.size();
                    MigrationObjectResult sRes;
                    sRes.objectKey = sub.objectKey;
                    sRes.parentObjectKey = obj.objectKey;
                    sRes.schema = obj.schema;
                    sRes.objectName = obj.name + QLatin1Char('.') + sub.name;
                    sRes.targetName = effectiveTargetName + QLatin1Char('.') +
                                      (sub.targetName.isEmpty() ? sub.name : sub.targetName);
                    sRes.kind = sub.kind;
                    sRes.stageOrder = static_cast<int>(MigrationStage::ForeignKeysAndIndexes);
                    sRes.status = QStringLiteral("pending");
                    sRes.sourceDdl = sub.sourceDdl;
                    sRes.targetDdl = sub.activeTargetDdl();
                    subResults.push_back(std::move(sRes));
                    stage4SubTasks.push_back({slot, subPlanIdx, resIdx});
                }
            }
        } else if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
            if (cfg.runSchema)
                stage5ViewSlots.push_back(slot);
        } else if (obj.kind == MigrationObjectKind::Function || obj.kind == MigrationObjectKind::Procedure ||
                   obj.kind == MigrationObjectKind::Package) {
            if (cfg.runSchema)
                stage6RoutineSlots.push_back(slot);
        } else {
            if (cfg.runSchema)
                stage7TriggerLinkSlots.push_back(slot);
        }
    }

    // Order Stage 4 sub-tasks: Unique Index -> Normal Index -> Constraint -> Foreign Key
    std::stable_sort(stage4SubTasks.begin(), stage4SubTasks.end(),
                     [&](const Stage4SubTask &a, const Stage4SubTask &b) {
                         const auto &subA = plan.objects[slotConfigs[a.slot].planIndex].subObjects[a.subPlanIndex];
                         const auto &subB = plan.objects[slotConfigs[b.slot].planIndex].subObjects[b.subPlanIndex];
                         auto rankSub = [](const TableSubObjectPlan &s) {
                             if (s.kind == MigrationObjectKind::Index)
                                 return s.unique ? 0 : 1;
                             if (s.kind == MigrationObjectKind::Constraint)
                                 return 2;
                             return 3;
                         };
                         return rankSub(subA) < rankSub(subB);
                     });

    prog.s4Total = stage1Slots.size() + stage2TableSlots.size() + stage5ViewSlots.size() +
                   stage6RoutineSlots.size() + stage7TriggerLinkSlots.size();
    prog.s5TablesTotal = stage3DataSlots.size();
    prog.s6Total = stage4SubTasks.size();

    const int boundedBatch = qBound(1, options.batchSize, 5000);
    QElapsedTimer throttleTimer;
    throttleTimer.start();
    qint64 throttledRows = 0;
    qint64 throttledBytes = 0;
    QMutex stateMutex;
    std::atomic_int activeWorkers{0};

    std::unique_ptr<Database> dstDbHandle;
    QHash<QString, std::shared_ptr<Database>> srcDbBySchema;

    auto getSourceDb = [&](const QString &schemaName) -> Database & {
        const QString eff = effectiveSchemaName(source, schemaName);
        auto it = srcDbBySchema.find(eff);
        if (it != srcDbBySchema.end())
            return *it.value();
        const ConnectionProfile scopedSrc = scopedProfileForSchema(source, eff);
        std::shared_ptr<Database> db(connectDatabase(scopedSrc).release());
        auto *ptr = db.get();
        srcDbBySchema.insert(eff, std::move(db));
        return *ptr;
    };

    bool sqliteRestoreFk = false;
    bool abortedFatal = false;
    bool s7Done = false;

    auto updateWeightedProgressLocked = [&]() {
        prog.activeThreads = activeWorkers.load();
        prog.migratedRows = report.totalMigratedRows;
        prog.errorCount = report.errors.size();
        prog.elapsedMs = totalTimer.elapsed();
        const double sec = qMax(0.001, static_cast<double>(prog.elapsedMs) / 1000.0);
        prog.rowsPerSecond = static_cast<double>(report.totalMigratedRows) / sec;
        prog.mbPerSecond = (static_cast<double>(throttledBytes) / (1024.0 * 1024.0)) / sec;

        if (prog.totalObjects <= 0) {
            prog.overallWeightedPercent = 100;
        } else if (prog.s5TablesTotal == 0) {
            prog.overallWeightedPercent = qBound(0, prog.completedObjects * 100 / prog.totalObjects, 100);
        } else {
            const int s4W = prog.s4Total > 0 ? 20 : 0;
            const int s5W = 65;
            const int s6W = (prog.s6Total > 0) ? 10 : 0;
            const int s7W = 100 - s4W - s5W - s6W;
            const double s4Frac = prog.s4Total > 0 ? qMin(1.0, static_cast<double>(prog.s4Done) / prog.s4Total) : 1.0;
            const double tblFrac = prog.s5TablesTotal > 0
                                       ? qMin(1.0, static_cast<double>(prog.s5TablesDone) / prog.s5TablesTotal)
                                       : 1.0;
            const double rowFrac = prog.estimatedTotalRows > 0
                                       ? qMin(1.0, static_cast<double>(prog.migratedRows) / prog.estimatedTotalRows)
                                       : tblFrac;
            const double s5Frac = prog.estimatedTotalRows > 0 ? (0.8 * rowFrac + 0.2 * tblFrac) : tblFrac;
            const double s6Frac = (s6W > 0 && prog.s6Total > 0)
                                      ? qMin(1.0, static_cast<double>(prog.s6Done) / prog.s6Total)
                                      : 0.0;
            const double s7Frac = s7Done ? 1.0 : 0.0;
            prog.overallWeightedPercent = qBound(
                0,
                static_cast<int>(std::lround(s4W * s4Frac + s5W * s5Frac + s6W * s6Frac + s7W * s7Frac)),
                100);
        }

        if (prog.overallWeightedPercent >= 100) {
            prog.estimatedRemainingSeconds = 0;
        } else if (prog.overallWeightedPercent > 0) {
            prog.estimatedRemainingSeconds = qMax<qint64>(
                0, (prog.elapsedMs * (100 - prog.overallWeightedPercent)) / (prog.overallWeightedPercent * 1000));
        } else {
            prog.estimatedRemainingSeconds = -1;
        }
    };

    auto emitProgressLocked = [&](const QString &currentObj, const QString &logLine) {
        updateWeightedProgressLocked();
        if (!progress)
            return;
        prog.currentObject = currentObj;
        prog.logLine = logLine;
        prog.hasObjectUpdate = false;
        prog.objectUpdate = MigrationObjectResult{};
        progress(prog);
    };

    auto emitObjectStatusLocked = [&](const MigrationObjectResult &objRes, const QString &logLine) {
        updateWeightedProgressLocked();
        if (!progress)
            return;
        prog.currentObject = objRes.objectKey;
        prog.logLine = logLine;
        prog.hasObjectUpdate = true;
        prog.objectUpdate = objRes;
        progress(prog);
        prog.hasObjectUpdate = false;
        prog.objectUpdate = MigrationObjectResult{};
    };

    auto incrementKindCompletedLocked = [&](MigrationObjectKind kind) {
        ++prog.completedObjects;
        if (kind == MigrationObjectKind::Table || kind == MigrationObjectKind::TableData)
            ++prog.completedTables;
        else if (kind == MigrationObjectKind::View || kind == MigrationObjectKind::MaterializedView)
            ++prog.completedViews;
        else if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
                 kind == MigrationObjectKind::Package)
            ++prog.completedRoutines;
        else
            ++prog.completedOther;
    };

    std::atomic<quint64> liveMeterId{0};
    struct MigrationMeterGuard {
        std::atomic<quint64> &idRef;
        ~MigrationMeterGuard() {
            const quint64 id = idRef.exchange(0);
            if (id != 0)
                ProRuntime::instance().endMigrationMeter(id);
        }
    } liveMeterGuard{liveMeterId};

    {
        qint64 estimatedBytes = 0;
        for (int slot : stage2TableSlots)
            estimatedBytes += qMax<qint64>(0, plan.objects[slotConfigs[slot].planIndex].sizeBytes);
        const QString licenseStorageDir = options.checkpointDir.trimmed().isEmpty()
                                              ? QString{}
                                              : QDir(options.checkpointDir).filePath(QStringLiteral("../license"));
        QString limitErr;
        const QuesailProStatus limitStatus = ProRuntime::instance().checkMigrationPlanLimits(
            stage2TableSlots.size(), estimatedBytes, &limitErr, licenseStorageDir);
        if (limitStatus != QS_PRO_OK && limitStatus != QS_PRO_ERR_NOT_LOADED) {
            const QString errCodeStr = (limitStatus == QS_PRO_ERR_LICENSE_TABLE_LIMIT)
                                           ? QStringLiteral("QS_PRO_ERR_LICENSE_TABLE_LIMIT")
                                           : QStringLiteral("QS_PRO_ERR_LICENSE_DATA_LIMIT");
            MigrationErrorRecord err;
            err.stepId = QStringLiteral("S3");
            err.objectKey = QStringLiteral("task:license");
            err.objectName = report.targetName;
            err.phase = MigrationPhase::SchemaCreate;
            err.errorCode = errCodeStr;
            err.category = MigrationErrorCategory::Permission;
            err.rawMessage = limitErr;
            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            err.suggestedAction = QStringLiteral("请在「帮助 → 许可证与商业版激活」中激活商业版，或缩减迁移范围至 100 表 / 500 MB 以内。");
            report.errors.push_back(std::move(err));
            report.errorCategoryCounts[MigrationErrorCategory::Permission] += 1;
            {
                QMutexLocker lock(&stateMutex);
                emitProgressLocked({}, limitErr);
            }
            report.elapsedMs = totalTimer.elapsed();
            return report;
        }
        quint64 startedId = 0;
        if (ProRuntime::instance().beginMigrationMeter(stage2TableSlots.size(), &startedId, &limitErr, licenseStorageDir) == QS_PRO_OK)
            liveMeterId.store(startedId);
    }

    QElapsedTimer schemaStageTimer;
    schemaStageTimer.start();
    qint64 stage3ElapsedMs = 0;
    qint64 stage4ElapsedMs = 0;

    try {
        dstDbHandle = connectDatabase(scopedDst);
        Database &dstDb = *dstDbHandle;

        if ((plan.objectConflict == ObjectConflictPolicy::Overwrite || options.splitTableConstraints) &&
            isSqliteFamily(target.driver)) {
            try {
                const auto fk = dstDb.execute(QStringLiteral("PRAGMA foreign_keys"), {1, 4096, 1024}, cancel);
                if (fk.error.isEmpty() && !fk.rows.isEmpty() && fk.rows.front().value(0).toInt() != 0) {
                    sqliteRestoreFk = true;
                    dstDb.execute(QStringLiteral("PRAGMA foreign_keys=OFF"), {}, cancel);
                }
            } catch (const std::exception &) {
            }
        }

        auto isSlotSchemaInCheckpoint = [&](int slot) -> bool {
            const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
            return (checkpoint && checkpoint->completedObjects.contains(obj.objectKey)) ||
                   (skipSchemaKeys && skipSchemaKeys->contains(obj.objectKey));
        };

        auto safeTargetExists = [&](MigrationObjectKind kind, const QString &name) -> bool {
            try {
                return targetObjectExists(dstDb, scopedDst, kind, plan.targetSchema, name, cancel, plan.caseSensitiveMatching);
            } catch (const std::exception &) {
                if (cancel && cancel->load())
                    throw;
                return false;
            }
        };

        auto safeDropObject = [&](MigrationObjectKind kind, const QString &name) {
            const QString dropSql = buildDropObjectSql(scopedDst, kind, plan.targetSchema, name);
            if (dropSql.isEmpty())
                return;
            try {
                const QueryResult dropRes = dstDb.executeDefinition(dropSql, {}, cancel);
                if (dropRes.cancelled || isCancelled())
                    report.cancelled = true;
            } catch (const std::exception &) {
                if (cancel && cancel->load())
                    report.cancelled = true;
            }
        };

        // Pre-drop Overwrite targets in reverse dependency order:
        // Stage 7 -> Stage 6 -> Stage 5 -> Stage 2 reverse -> Stage 1 reverse
        if (plan.objectConflict == ObjectConflictPolicy::Overwrite) {
            QVector<int> dropOrder;
            for (int i = stage7TriggerLinkSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage7TriggerLinkSlots[i]);
            for (int i = stage6RoutineSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage6RoutineSlots[i]);
            for (int i = stage5ViewSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage5ViewSlots[i]);
            for (int i = stage2TableSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage2TableSlots[i]);
            for (int i = stage1Slots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage1Slots[i]);

            for (int slot : dropOrder) {
                if (isCancelled()) {
                    report.cancelled = true;
                    break;
                }
                if (isPaused()) {
                    report.paused = true;
                    persistCheckpoint();
                    break;
                }
                if (isSlotSchemaInCheckpoint(slot))
                    continue;
                const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                if (source.driver != target.driver &&
                    obj.conversionStatus == DdlConversionStatus::ManualRequired && !obj.manuallyEdited)
                    continue;
                const QString &effectiveTargetName = slotEffectiveTargetNames[slot];
                if (safeTargetExists(obj.kind, effectiveTargetName)) {
                    safeDropObject(obj.kind, effectiveTargetName);
                    if (report.cancelled)
                        break;
                }
            }
        }

        auto runSchemaStage = [&](const QVector<int> &stageSlots, MigrationStage stage) {
            if (stageSlots.isEmpty() || report.cancelled || report.paused || abortedFatal)
                return;
            const QString stageTitle = migrationStageLabel(stage);
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = stageTitle;
                emitProgressLocked({}, QStringLiteral("开始 %1（共 %2 个对象）").arg(stageTitle).arg(stageSlots.size()));
            }

            for (int slot : stageSlots) {
                if (report.cancelled || report.paused || abortedFatal)
                    break;
                if (isCancelled()) {
                    report.cancelled = true;
                    break;
                }
                if (isPaused()) {
                    report.paused = true;
                    persistCheckpoint();
                    break;
                }

                MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                MigrationObjectResult &objRes = objectResults[slot];
                QString &effectiveTargetName = slotEffectiveTargetNames[slot];
                QElapsedTimer objTimer;
                objTimer.start();

                const bool schemaAlreadyInCheckpoint = isSlotSchemaInCheckpoint(slot);
                if (schemaAlreadyInCheckpoint) {
                    objRes.status = QStringLiteral("success");
                    objRes.schemaApplied = true;
                    if (checkpoint && checkpoint->tables.contains(obj.objectKey))
                        objRes.migratedRows = checkpoint->tables.value(obj.objectKey).migratedRows;
                    objRes.elapsedMs = objTimer.elapsed();
                    slotSchemaDone[slot] = true;
                    {
                        QMutexLocker lock(&stateMutex);
                        ++prog.s4Done;
                        incrementKindCompletedLocked(obj.kind);
                        emitObjectStatusLocked(objRes, QStringLiteral("断点续传跳过已建结构 %1").arg(obj.name));
                    }
                    continue;
                }

                {
                    QMutexLocker lock(&stateMutex);
                    objRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(objRes, QStringLiteral("[%1] 正在创建 %2 %3")
                                                       .arg(migrationStageShortLabel(stage), migrationObjectKindLabel(obj.kind), obj.name));
                }

                if (source.driver != target.driver &&
                    obj.conversionStatus == DdlConversionStatus::ManualRequired && !obj.manuallyEdited) {
                    const QString message = QStringLiteral("目标 DDL 需人工调整：%1")
                                                .arg(obj.conversionNotes.join(QStringLiteral("；")));
                    MigrationErrorRecord error;
                    error.stepId = QStringLiteral("S4");
                    error.objectKey = obj.objectKey;
                    error.schema = obj.schema;
                    error.objectName = obj.name;
                    error.kind = obj.kind;
                    error.phase = phaseForStatement(obj.kind, obj.activeTargetDdl());
                    error.category = MigrationErrorCategory::Syntax;
                    error.failedSql = obj.activeTargetDdl();
                    error.rawMessage = message;
                    error.suggestedAction = suggestedActionForError(error.category, message);
                    error.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    {
                        QMutexLocker lock(&stateMutex);
                        report.errors.push_back(std::move(error));
                        objRes.status = QStringLiteral("failed");
                        objRes.errorSummary = message;
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableFailedInStage2[slot] = true;
                        ++prog.s4Done;
                        emitObjectStatusLocked(objRes, message);
                        abortedFatal = !options.continueOnError;
                    }
                    continue;
                }

                const bool existsOnTarget = safeTargetExists(obj.kind, effectiveTargetName);
                if (existsOnTarget) {
                    if (plan.objectConflict == ObjectConflictPolicy::Skip) {
                        objRes.status = QStringLiteral("skipped");
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableSkippedInStage2[slot] = true;
                        {
                            QMutexLocker lock(&stateMutex);
                            ++prog.s4Done;
                            incrementKindCompletedLocked(obj.kind);
                            emitObjectStatusLocked(objRes, QStringLiteral("已跳过目标已存在对象 %1").arg(effectiveTargetName));
                        }
                        continue;
                    } else if (plan.objectConflict == ObjectConflictPolicy::Overwrite) {
                        safeDropObject(obj.kind, effectiveTargetName);
                        if (report.cancelled)
                            break;
                    } else if (plan.objectConflict == ObjectConflictPolicy::Rename) {
                        int suffixNum = 2;
                        QString candidate = effectiveTargetName;
                        const QString baseTarget = transformIdentifierCase(obj.name, plan.identifierCasePolicy, target.driver);
                        while (safeTargetExists(obj.kind, candidate) && suffixNum < 100) {
                            candidate = baseTarget + QStringLiteral("_migrated_%1").arg(suffixNum++);
                        }
                        effectiveTargetName = candidate;
                        obj.targetName = effectiveTargetName;
                        objRes.targetName = effectiveTargetName;
                        if (obj.kind == MigrationObjectKind::Table) {
                            obj.tablePlan.targetTable.object = obj.tablePlan.targetTable.name = effectiveTargetName;
                            obj.tablePlan.targetDefinition.node.object = obj.tablePlan.targetDefinition.node.name = effectiveTargetName;
                        }
                    }
                }

                const bool mappingsSynced = (obj.kind == MigrationObjectKind::Table)
                                                ? syncTableDefinitionFromMappings(obj, target.driver)
                                                : false;
                if (mappingsSynced && !obj.manuallyEdited && !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                    TableDefinition syncedDef = obj.tablePlan.targetDefinition;
                    syncedDef.node.kind = QStringLiteral("table");
                    syncedDef.node.object = syncedDef.node.name = effectiveTargetName;
                    if (isMySqlFamily(target.driver)) {
                        syncedDef.node.database = effTargetSchema;
                        syncedDef.node.schema.clear();
                    } else {
                        syncedDef.node.database = scopedDst.database;
                        syncedDef.node.schema = effTargetSchema;
                    }
                    obj.tablePlan.targetDefinition.node = syncedDef.node;
                    obj.tablePlan.targetTable = syncedDef.node;
                    try {
                        obj.tablePlan.createTableDdl = createTableSql(scopedDst, syncedDef);
                        QString fullDdl = obj.tablePlan.createTableDdl;
                        const QStringList extraCreates = tableObjectCreates(scopedDst, {}, syncedDef);
                        if (!extraCreates.isEmpty())
                            fullDdl += QStringLiteral(";\n") + extraCreates.join(QStringLiteral(";\n"));
                        if (!fullDdl.trimmed().isEmpty())
                            obj.convertedDdl = fullDdl.trimmed();
                    } catch (const std::exception &) {
                    }
                    obj.splitDdl = buildSplitTableDdl(scopedDst, syncedDef);
                    const QStringList objSrcQuals = collectSourceQualifiers(
                        source, plan.sourceSchemas, effectiveSchemaName(source, obj.schema));
                    populateTableSubObjects(source, target, obj, objSrcQuals, effTargetSchema,
                                            plan.caseSensitiveMatching, nullptr);
                }

                QStringList stmts;
                QString executedTargetDdl;
                if (obj.kind == MigrationObjectKind::Table && options.splitTableConstraints && !obj.manuallyEdited) {
                    TableSplitDdl splitToRun = obj.splitDdl;
                    if ((splitToRun.baseTableSql.trimmed().isEmpty() || effectiveTargetName != obj.name) &&
                        !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                        TableDefinition renamedDef = obj.tablePlan.targetDefinition;
                        renamedDef.node.kind = QStringLiteral("table");
                        renamedDef.node.object = renamedDef.node.name = effectiveTargetName;
                        if (isMySqlFamily(target.driver)) {
                            renamedDef.node.database = effTargetSchema;
                            renamedDef.node.schema.clear();
                        } else {
                            renamedDef.node.database = scopedDst.database;
                            renamedDef.node.schema = effTargetSchema;
                        }
                        splitToRun = buildSplitTableDdl(scopedDst, renamedDef);
                        obj.splitDdl = splitToRun;
                    }
                    executedTargetDdl = tableStage2Ddl(obj, splitToRun);
                    if (!splitToRun.baseTableSql.trimmed().isEmpty())
                        stmts.append(splitExecutableStatements(splitToRun.baseTableSql, obj.kind, target.driver));
                    if (!splitToRun.primaryKeySql.trimmed().isEmpty())
                        stmts.append(splitExecutableStatements(splitToRun.primaryKeySql, obj.kind, target.driver));
                }

                if (stmts.isEmpty()) {
                    QString ddl = obj.activeTargetDdl();
                    if (effectiveTargetName != obj.name) {
                        if (obj.kind == MigrationObjectKind::Table && !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                            TableDefinition renamedDef = obj.tablePlan.targetDefinition;
                            renamedDef.node.object = renamedDef.node.name = effectiveTargetName;
                            if (isMySqlFamily(target.driver)) {
                                renamedDef.node.database = effTargetSchema;
                                renamedDef.node.schema.clear();
                            } else {
                                renamedDef.node.schema = effTargetSchema;
                            }
                            try {
                                ddl = createTableSql(scopedDst, renamedDef);
                                const QStringList idxSql = tableObjectCreates(scopedDst, {}, renamedDef);
                                if (!idxSql.isEmpty())
                                    ddl += QStringLiteral(";\n") + idxSql.join(QStringLiteral(";\n"));
                            } catch (const std::exception &) {
                                ddl = rewriteObjectNameInDdl(ddl, obj.kind, obj.name, effectiveTargetName, target.driver);
                            }
                        } else {
                            ddl = rewriteObjectNameInDdl(ddl, obj.kind, obj.name, effectiveTargetName, target.driver);
                        }
                    }
                    executedTargetDdl = ddl;
                    stmts = splitExecutableStatements(ddl, obj.kind, target.driver);
                }
                objRes.targetDdl = executedTargetDdl;

                if (stmts.isEmpty()) {
                    const QString msg = QStringLiteral("目标 DDL 为空，无法创建 %1").arg(obj.name);
                    {
                        QMutexLocker lock(&stateMutex);
                        MigrationErrorRecord err;
                        err.stepId = QStringLiteral("S4");
                        err.objectKey = obj.objectKey;
                        err.schema = obj.schema;
                        err.objectName = obj.name;
                        err.kind = obj.kind;
                        err.phase = (obj.kind == MigrationObjectKind::Function || obj.kind == MigrationObjectKind::Procedure ||
                                     obj.kind == MigrationObjectKind::Package || obj.kind == MigrationObjectKind::Trigger)
                                        ? MigrationPhase::RoutineCompile
                                        : MigrationPhase::SchemaCreate;
                        err.category = MigrationErrorCategory::Syntax;
                        err.rawMessage = msg;
                        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                        err.retryCount = prevRetryCounts ? prevRetryCounts->value(obj.objectKey, 0) + 1 : 0;
                        err.suggestedAction = suggestedActionForError(err.category, msg);
                        report.errors.push_back(std::move(err));

                        objRes.status = QStringLiteral("failed");
                        objRes.errorSummary = msg;
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableFailedInStage2[slot] = true;
                        ++prog.s4Done;
                        emitObjectStatusLocked(objRes, msg);
                    }
                    if (!options.continueOnError) {
                        abortedFatal = true;
                        break;
                    }
                    continue;
                }

                bool ddlFailed = false;
                for (const QString &stmt : stmts) {
                    if (isCancelled()) {
                        report.cancelled = true;
                        ddlFailed = true;
                        break;
                    }
                    QueryResult execRes;
                    try {
                        execRes = dstDb.executeDefinition(stmt, {}, cancel);
                    } catch (const std::exception &e) {
                        execRes.error = QString::fromUtf8(e.what());
                    }
                    if (execRes.cancelled || isCancelled()) {
                        report.cancelled = true;
                        ddlFailed = true;
                        break;
                    }
                    if (!execRes.error.isEmpty()) {
                        QMutexLocker lock(&stateMutex);
                        MigrationErrorRecord err;
                        err.stepId = QStringLiteral("S4");
                        err.objectKey = obj.objectKey;
                        err.schema = obj.schema;
                        err.objectName = obj.name;
                        err.kind = obj.kind;
                        err.phase = phaseForStatement(obj.kind, stmt);
                        err.failedSql = stmt;
                        err.errorCode = extractMigrationErrorCode(execRes.error);
                        err.category = classifyMigrationError(execRes.error);
                        err.rawMessage = execRes.error;
                        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                        err.retryCount = prevRetryCounts ? prevRetryCounts->value(obj.objectKey, 0) + 1 : 0;
                        err.suggestedAction = suggestedActionForError(err.category, execRes.error);
                        report.errors.push_back(std::move(err));

                        objRes.status = QStringLiteral("failed");
                        objRes.errorSummary = execRes.error;
                        ddlFailed = true;
                        break;
                    }
                }

                if (report.cancelled)
                    break;
                if (ddlFailed) {
                    {
                        QMutexLocker lock(&stateMutex);
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableFailedInStage2[slot] = true;
                        ++prog.s4Done;
                        persistCheckpoint();
                        emitObjectStatusLocked(objRes, QStringLiteral("[%1] 创建失败 %2: %3")
                                                           .arg(migrationStageShortLabel(stage), obj.name, objRes.errorSummary));
                    }
                    if (!options.continueOnError) {
                        abortedFatal = true;
                        break;
                    }
                    continue;
                }

                objRes.schemaApplied = true;
                if (obj.kind == MigrationObjectKind::Table)
                    stage2CreatedTableKeys.insert(obj.objectKey);
                if (checkpoint) {
                    checkpoint->completedObjects.insert(obj.objectKey);
                    persistCheckpoint();
                }

                {
                    QMutexLocker lock(&stateMutex);
                    ++prog.s4Done;
                    objRes.status = (obj.conversionStatus == DdlConversionStatus::Warning)
                                        ? QStringLiteral("warning")
                                        : QStringLiteral("success");
                    if (obj.conversionStatus == DdlConversionStatus::Warning &&
                        objRes.errorSummary.trimmed().isEmpty() && !obj.conversionNotes.isEmpty()) {
                        objRes.errorSummary = obj.conversionNotes.join(QStringLiteral("；"));
                    }
                    objRes.elapsedMs = objTimer.elapsed();
                    slotSchemaDone[slot] = true;
                    incrementKindCompletedLocked(obj.kind);
                    emitObjectStatusLocked(objRes, QStringLiteral("[%1] 已完成 %2 %3")
                                                       .arg(migrationStageShortLabel(stage), migrationObjectKindLabel(obj.kind), obj.name));
                }
            }
        };

        // Stage 1: Sequences & Custom Types
        // Stage 2: Base Tables & Primary Keys
        runSchemaStage(stage1Slots, MigrationStage::SequencesAndTypes);
        runSchemaStage(stage2TableSlots, MigrationStage::TablesAndPrimaryKeys);

        // Disable triggers on target tables before Stage 3 bulk data load.
        if (!report.cancelled && !report.paused && !abortedFatal && options.disableTriggersDuringDataLoad) {
            for (int slot : stage2TableSlots) {
                if (tableFailedInStage2[slot] || tableSkippedInStage2[slot])
                    continue;
                const QStringList disableSqls = buildTriggerToggleSql(
                    target.driver, effTargetSchema, slotEffectiveTargetNames[slot], QString{}, false);
                for (const QString &sql : disableSqls) {
                    try {
                        dstDb.executeDefinition(sql, {}, cancel);
                    } catch (const std::exception &) {
                    }
                }
            }
        }
        report.stepElapsedMs[QStringLiteral("S4")] = schemaStageTimer.elapsed();

        // =========================================================================
        // Stage 3: Table Data Batch Migration (Multi-Threaded)
        // =========================================================================
        QElapsedTimer s5Timer;
        s5Timer.start();

        QVector<int> s5Slots;
        for (int slot : stage3DataSlots) {
            if (tableFailedInStage2[slot] || tableSkippedInStage2[slot]) {
                MigrationObjectResult &dRes = dataResults[slot];
                dRes.status = QStringLiteral("skipped");
                dRes.errorSummary = tableFailedInStage2[slot]
                                        ? QStringLiteral("因基础表创建失败而跳过数据迁移")
                                        : QStringLiteral("因父表已跳过而跳过数据迁移");
                QMutexLocker lock(&stateMutex);
                ++prog.s5TablesDone;
                emitObjectStatusLocked(dRes, dRes.errorSummary);
                continue;
            }
            const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
            if (checkpoint && checkpoint->dataCompletedTables.contains(obj.objectKey)) {
                MigrationObjectResult &dRes = dataResults[slot];
                dRes.status = QStringLiteral("success");
                dRes.schemaApplied = true;
                if (checkpoint->tables.contains(obj.objectKey))
                    dRes.migratedRows = checkpoint->tables.value(obj.objectKey).migratedRows;
                objectResults[slot].migratedRows = dRes.migratedRows;
                QMutexLocker lock(&stateMutex);
                ++prog.s5TablesDone;
                incrementKindCompletedLocked(MigrationObjectKind::TableData);
                emitObjectStatusLocked(dRes, QStringLiteral("断点续传跳过已完成数据表 %1").arg(obj.name));
                continue;
            }
            s5Slots.push_back(slot);
        }

        if (!report.cancelled && !report.paused && !abortedFatal && !s5Slots.isEmpty()) {
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = migrationStageLabel(MigrationStage::TableData);
                emitProgressLocked({}, QStringLiteral("开始 %1（待迁移 %2 张表）")
                                           .arg(migrationStageLabel(MigrationStage::TableData))
                                           .arg(s5Slots.size()));
            }

            const int desiredThreads = qBound(1, options.workerThreads, 16);
            const int effectiveThreads = (isSqliteFamily(target.driver) || target.driver == K::DuckDb)
                                             ? 1
                                             : qMin(desiredThreads, static_cast<int>(s5Slots.size()));

            QVector<QVector<int>> buckets(effectiveThreads);
            if (effectiveThreads == 1) {
                buckets[0] = s5Slots;
            } else {
                QVector<int> sortedSlots = s5Slots;
                std::stable_sort(sortedSlots.begin(), sortedSlots.end(), [&](int a, int b) {
                    const auto &oa = plan.objects[slotConfigs[a].planIndex];
                    const auto &ob = plan.objects[slotConfigs[b].planIndex];
                    const qint64 wa = oa.sizeBytes > 0 ? oa.sizeBytes : qMax<qint64>(1, oa.rowCount);
                    const qint64 wb = ob.sizeBytes > 0 ? ob.sizeBytes : qMax<qint64>(1, ob.rowCount);
                    return wa > wb;
                });
                QVector<qint64> bucketWeights(effectiveThreads, 0);
                for (int slot : sortedSlots) {
                    int bestBucket = 0;
                    for (int b = 1; b < effectiveThreads; ++b) {
                        if (bucketWeights[b] < bucketWeights[bestBucket])
                            bestBucket = b;
                    }
                    buckets[bestBucket].push_back(slot);
                    const auto &o = plan.objects[slotConfigs[slot].planIndex];
                    bucketWeights[bestBucket] += (o.sizeBytes > 0 ? o.sizeBytes : qMax<qint64>(1, o.rowCount));
                }
            }

            std::atomic_bool workerAbort{false};
            std::atomic_bool atomicCancelled{report.cancelled};
            std::atomic_bool atomicPaused{report.paused};

            auto runTableSlot = [&](int slot, Database &workerDstDb,
                                    const std::function<Database &(const QString &)> &workerGetSrcDb) {
                if (isCancelled()) {
                    atomicCancelled.store(true);
                    return;
                }
                if (isPaused()) {
                    atomicPaused.store(true);
                    return;
                }
                if (workerAbort.load())
                    return;

                MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                MigrationObjectResult &tblRes = objectResults[slot];
                MigrationObjectResult &objRes = dataResults[slot];
                const QString &effectiveTargetName = slotEffectiveTargetNames[slot];
                QElapsedTimer objTimer;
                objTimer.start();

                {
                    QMutexLocker lock(&stateMutex);
                    objRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(objRes, QStringLiteral("[3. 表数据迁移] 正在迁移 %1 数据").arg(obj.name));
                }

                const ConnectionProfile scopedSrc = scopedProfileForSchema(source, effectiveSchemaName(source, obj.schema));
                Database &srcDb = workerGetSrcDb(obj.schema);

                TableDefinition targetDef = obj.tablePlan.targetDefinition;
                if (targetDef.columns.isEmpty()) {
                    CatalogNode srcNode;
                    srcNode.kind = QStringLiteral("table");
                    srcNode.object = srcNode.name = obj.name;
                    srcNode.schema = effectiveSchemaName(source, obj.schema);
                    srcNode.database = scopedSrc.database;
                    targetDef = readTableDefinition(srcDb, scopedSrc, srcNode, cancel, true);
                }
                targetDef.node.kind = QStringLiteral("table");
                targetDef.node.object = targetDef.node.name = effectiveTargetName;
                if (isMySqlFamily(target.driver)) {
                    targetDef.node.database = effTargetSchema;
                    targetDef.node.schema.clear();
                } else {
                    targetDef.node.database = scopedDst.database;
                    targetDef.node.schema = effTargetSchema;
                }
                obj.tablePlan.targetTable = targetDef.node;
                obj.tablePlan.targetDefinition.node = targetDef.node;

                CatalogNode srcTableNode = obj.tablePlan.sourceTable;
                if (srcTableNode.object.isEmpty()) {
                    srcTableNode.kind = QStringLiteral("table");
                    srcTableNode.object = srcTableNode.name = obj.name;
                    srcTableNode.schema = effectiveSchemaName(source, obj.schema);
                    srcTableNode.database = scopedSrc.database;
                }

                const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
                    obj, targetDef, source.driver, target.driver, plan.caseSensitiveMatching);
                const QVector<TableColumn> &transferCols = resolvedCols.transferCols;
                const QStringList &srcQuotedCols = resolvedCols.srcQuotedCols;
                const QStringList &dstQuotedCols = resolvedCols.dstQuotedCols;
                const QVector<int> &pkColIndices = resolvedCols.pkColIndices;
                const QStringList &srcPkQuoted = resolvedCols.srcPkQuoted;

                if (transferCols.isEmpty()) {
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint) {
                        checkpoint->dataCompletedTables.insert(obj.objectKey);
                        persistCheckpoint();
                    }
                    objRes.status = QStringLiteral("success");
                    objRes.schemaApplied = true;
                    objRes.elapsedMs = objTimer.elapsed();
                    ++prog.s5TablesDone;
                    incrementKindCompletedLocked(MigrationObjectKind::TableData);
                    emitObjectStatusLocked(objRes, QStringLiteral("表 %1 无可迁移字段，已跳过数据写入").arg(obj.name));
                    return;
                }

                TableCheckpoint tblCp;
                bool resumingTable = false;
                {
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint && checkpoint->tables.contains(obj.objectKey)) {
                        tblCp = checkpoint->tables.value(obj.objectKey);
                        if (tblCp.status == QLatin1String("in_progress") || tblCp.status == QLatin1String("paused"))
                            resumingTable = true;
                    }
                }

                if (!resumingTable) {
                    tblCp.schema = obj.schema;
                    tblCp.tableName = obj.name;
                    tblCp.migratedRows = 0;
                    tblCp.lastBatchIndex = 0;
                    tblCp.lastPkValues.clear();
                    tblCp.status = QStringLiteral("in_progress");
                    tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

                    if (plan.dataConflict == DataConflictPolicy::TruncateAndInsert) {
                        const QString qTarget = tableQualifiedName(scopedDst, targetDef.node);
                        const QueryResult delRes = workerDstDb.execute(QStringLiteral("DELETE FROM ") + qTarget, {}, cancel);
                        if (delRes.cancelled || isCancelled()) {
                            atomicCancelled.store(true);
                            return;
                        }
                        if (!delRes.error.isEmpty()) {
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = objRes.objectKey;
                            err.schema = obj.schema;
                            err.objectName = objRes.objectName;
                            err.kind = MigrationObjectKind::TableData;
                            err.phase = MigrationPhase::DataInsert;
                            err.failedSql = QStringLiteral("DELETE FROM ") + qTarget;
                            err.errorCode = extractMigrationErrorCode(delRes.error);
                            err.category = classifyMigrationError(delRes.error);
                            err.rawMessage = delRes.error;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.suggestedAction = suggestedActionForError(err.category, delRes.error);
                            report.errors.push_back(std::move(err));
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = delRes.error;
                            objRes.elapsedMs = objTimer.elapsed();
                            ++prog.s5TablesDone;
                            emitObjectStatusLocked(objRes, QStringLiteral("表 %1 清空目标数据失败: %2").arg(obj.name, delRes.error));
                            if (!options.continueOnError)
                                workerAbort.store(true);
                            return;
                        }
                    }
                }

                try {
                    const qint64 exactSrcRows = queryTableRowCountSafe(srcDb, scopedSrc, srcTableNode, obj.whereFilter, cancel);
                    objRes.sourceRows = exactSrcRows;
                    tblRes.sourceRows = exactSrcRows;
                } catch (const std::exception &) {
                    if (isCancelled()) {
                        atomicCancelled.store(true);
                        return;
                    }
                }

                QStringList chunkPredicates = buildRecordsetChunkPredicates(obj, source.driver);
                if (chunkPredicates.isEmpty())
                    chunkPredicates.append(QString{});

                const bool useSqliteRowid = pkColIndices.isEmpty() && isSqliteFamily(source.driver) && !targetDef.withoutRowid;
                QStringList selectCols = srcQuotedCols;
                if (useSqliteRowid)
                    selectCols.append(QStringLiteral("_rowid_"));
                const QStringList orderCols = !srcPkQuoted.isEmpty()
                                                  ? srcPkQuoted
                                                  : buildOrderByColumns(resolvedCols.srcOrderDef, source.driver);

                QString lastSql;
                bool tableFailed = false;
                bool localCancelled = false;
                bool localPaused = false;
                int startChunkIdx = 0;
                if (resumingTable && chunkPredicates.size() > 1 && tblCp.lastBatchIndex > 0)
                    startChunkIdx = qBound(0, tblCp.lastBatchIndex, chunkPredicates.size() - 1);

                for (int cIdx = startChunkIdx; cIdx < chunkPredicates.size(); ++cIdx) {
                    qint64 offset = 0;
                    if (resumingTable && chunkPredicates.size() == 1 && pkColIndices.isEmpty() && !useSqliteRowid)
                        offset = tblCp.migratedRows;

                    while (true) {
                        if (isCancelled()) {
                            localCancelled = true;
                            break;
                        }
                        if (isPaused()) {
                            localPaused = true;
                            tblCp.status = QStringLiteral("paused");
                            tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            QMutexLocker lock(&stateMutex);
                            if (checkpoint) {
                                checkpoint->tables.insert(obj.objectKey, tblCp);
                                persistCheckpoint();
                            }
                            break;
                        }
                        if (workerAbort.load())
                            break;

                        QStringList whereParts;
                        if (!obj.whereFilter.trimmed().isEmpty())
                            whereParts.append(QStringLiteral("(") + obj.whereFilter.trimmed() + QStringLiteral(")"));
                        if (!chunkPredicates[cIdx].isEmpty())
                            whereParts.append(QStringLiteral("(") + chunkPredicates[cIdx] + QStringLiteral(")"));

                        bool usingKeyset = false;
                        if (!pkColIndices.isEmpty() && tblCp.lastPkValues.size() == pkColIndices.size()) {
                            const QString ks = buildKeysetPredicate(srcPkQuoted, tblCp.lastPkValues, source.driver);
                            if (!ks.isEmpty()) {
                                whereParts.append(ks);
                                usingKeyset = true;
                            }
                        } else if (useSqliteRowid && tblCp.lastPkValues.size() == 1) {
                            whereParts.append(QStringLiteral("_rowid_ > %1").arg(tblCp.lastPkValues.first().toLongLong()));
                            usingKeyset = true;
                        }

                        const qint64 effectiveOffset = usingKeyset ? 0 : offset;
                        const QString selectSql = buildFilteredPagedSelectSql(
                            scopedSrc, srcTableNode, selectCols, orderCols, whereParts, effectiveOffset, boundedBatch);
                        lastSql = selectSql;

                        QueryLimits limits;
                        limits.maxRows = boundedBatch + 1;
                        limits.maxBytes = 32 * 1024 * 1024;
                        limits.maxCellBytes = 1048576;

                        const QueryResult page = srcDb.execute(selectSql, limits, cancel);
                        if (page.cancelled || isCancelled()) {
                            localCancelled = true;
                            break;
                        }
                        if (!page.error.isEmpty()) {
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = objRes.objectKey;
                            err.schema = obj.schema;
                            err.objectName = objRes.objectName;
                            err.kind = MigrationObjectKind::TableData;
                            err.phase = MigrationPhase::DataInsert;
                            err.failedSql = selectSql;
                            err.errorCode = extractMigrationErrorCode(page.error);
                            err.category = classifyMigrationError(page.error);
                            err.rawMessage = page.error;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.retryCount = prevRetryCounts ? prevRetryCounts->value(objRes.objectKey, 0) + 1 : 0;
                            err.suggestedAction = suggestedActionForError(err.category, page.error);
                            report.errors.push_back(std::move(err));
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = page.error;
                            emitObjectStatusLocked(objRes, QStringLiteral("表 %1 读取源数据失败: %2").arg(obj.name, page.error));
                            tableFailed = true;
                            break;
                        }
                        if (page.rows.isEmpty())
                            break;

                        QVector<QVector<QVariant>> batchRows = page.rows;
                        if ((isOracleFamily(source.driver) || source.driver == K::Dameng) && effectiveOffset > 0) {
                            for (auto &r : batchRows) {
                                if (r.size() > transferCols.size())
                                    r.resize(transferCols.size());
                            }
                        }

                        QVariantList nextLastPk;
                        const auto &lastRow = batchRows.back();
                        if (!pkColIndices.isEmpty()) {
                            for (int pkIdx : pkColIndices)
                                nextLastPk.append(pkIdx < lastRow.size() ? lastRow[pkIdx] : QVariant{});
                        } else if (useSqliteRowid && lastRow.size() > transferCols.size()) {
                            nextLastPk.append(lastRow[transferCols.size()]);
                        }

                        if (useSqliteRowid) {
                            for (auto &r : batchRows) {
                                if (r.size() > transferCols.size())
                                    r.resize(transferCols.size());
                            }
                        }

                        try {
                            writeBatchRowsWithPolicy(workerDstDb, scopedDst, targetDef, transferCols, dstQuotedCols,
                                                     pkColIndices, batchRows, plan.dataConflict,
                                                     options.transactionPerChunk, lastSql, cancel);
                        } catch (const std::exception &e) {
                            if (isCancelled()) {
                                localCancelled = true;
                                break;
                            }
                            const QString msg = QString::fromUtf8(e.what());
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = objRes.objectKey;
                            err.schema = obj.schema;
                            err.objectName = objRes.objectName;
                            err.kind = MigrationObjectKind::TableData;
                            err.phase = MigrationPhase::DataInsert;
                            err.failedSql = lastSql;
                            err.errorCode = extractMigrationErrorCode(msg);
                            err.category = classifyMigrationError(msg);
                            err.rawMessage = msg;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.retryCount = prevRetryCounts ? prevRetryCounts->value(objRes.objectKey, 0) + 1 : 0;
                            err.suggestedAction = suggestedActionForError(err.category, msg);
                            report.errors.push_back(std::move(err));
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = msg;
                            report.totalFailedRows += batchRows.size();
                            emitObjectStatusLocked(objRes, QStringLiteral("表 %1 写入数据失败: %2").arg(obj.name, msg));
                            tableFailed = true;
                            break;
                        }

                        const qint64 batchCount = batchRows.size();
                        const qint64 batchBytes = estimateRowPayloadBytes(batchRows);
                        tblCp.migratedRows += batchCount;
                        if (chunkPredicates.size() == 1)
                            ++tblCp.lastBatchIndex;
                        else
                            tblCp.lastBatchIndex = cIdx;
                        if (!nextLastPk.isEmpty())
                            tblCp.lastPkValues = nextLastPk;
                        tblCp.status = QStringLiteral("in_progress");
                        tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

                        if (!usingKeyset)
                            offset += batchCount;

                        qint64 targetThrottleMs = 0;
                        bool meterExceeded = false;
                        QString meterExceededMsg;
                        {
                            QMutexLocker lock(&stateMutex);
                            if (checkpoint) {
                                checkpoint->tables.insert(obj.objectKey, tblCp);
                                persistCheckpoint();
                            }
                            report.totalMigratedRows += batchCount;
                            objRes.status = QStringLiteral("running");
                            objRes.migratedRows = tblCp.migratedRows;
                            tblRes.migratedRows = tblCp.migratedRows;
                            throttledRows += batchCount;
                            throttledBytes += batchBytes;
                            const quint64 mId = liveMeterId.load();
                            if (mId != 0) {
                                const QString licDir = options.checkpointDir.trimmed().isEmpty()
                                                           ? QString{}
                                                           : QDir(options.checkpointDir).filePath(QStringLiteral("../license"));
                                QString mErr;
                                const QuesailProStatus mSt = ProRuntime::instance().recordMigrationBytes(
                                    mId, batchBytes, &mErr, licDir);
                                if (mSt == QS_PRO_ERR_LICENSE_DATA_LIMIT) {
                                    meterExceeded = true;
                                    meterExceededMsg = mErr;
                                    workerAbort.store(true);
                                    MigrationErrorRecord err;
                                    err.stepId = QStringLiteral("S5");
                                    err.objectKey = objRes.objectKey;
                                    err.schema = obj.schema;
                                    err.objectName = objRes.objectName;
                                    err.kind = MigrationObjectKind::TableData;
                                    err.phase = MigrationPhase::DataInsert;
                                    err.errorCode = QStringLiteral("QS_PRO_ERR_LICENSE_DATA_LIMIT");
                                    err.category = MigrationErrorCategory::Permission;
                                    err.rawMessage = mErr;
                                    err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                                    err.suggestedAction = QStringLiteral("免费版单次迁移上限为 500 MB，请激活商业版后继续。");
                                    report.errors.push_back(std::move(err));
                                    report.errorCategoryCounts[MigrationErrorCategory::Permission] += 1;
                                }
                            }
                            emitObjectStatusLocked(objRes,
                                                   meterExceeded
                                                       ? meterExceededMsg
                                                       : QStringLiteral("表 %1 已迁移 %2 行").arg(obj.name).arg(tblCp.migratedRows));

                            if (options.maxRowsPerSecond > 0 || options.maxBytesPerSecond > 0) {
                                const qint64 reqRowsMs = (options.maxRowsPerSecond > 0)
                                                             ? (throttledRows * 1000 / options.maxRowsPerSecond)
                                                             : 0;
                                const qint64 reqBytesMs = (options.maxBytesPerSecond > 0)
                                                              ? (throttledBytes * 1000 / options.maxBytesPerSecond)
                                                              : 0;
                                targetThrottleMs = qMax(reqRowsMs, reqBytesMs);
                            }
                        }

                        // Rate throttling in bounded 50ms slices checking cancel/pause.
                        if (targetThrottleMs > 0) {
                            while (throttleTimer.elapsed() < targetThrottleMs) {
                                if (isCancelled()) {
                                    localCancelled = true;
                                    break;
                                }
                                if (isPaused()) {
                                    localPaused = true;
                                    break;
                                }
                                const qint64 rem = targetThrottleMs - throttleTimer.elapsed();
                                QThread::msleep(static_cast<unsigned long>(qMin<qint64>(rem, 50)));
                            }
                            if (localCancelled)
                                break;
                            if (localPaused) {
                                tblCp.status = QStringLiteral("paused");
                                QMutexLocker lock(&stateMutex);
                                if (checkpoint) {
                                    checkpoint->tables.insert(obj.objectKey, tblCp);
                                    persistCheckpoint();
                                }
                                break;
                            }
                        }

                        if (meterExceeded) {
                            tableFailed = true;
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = meterExceededMsg;
                            break;
                        }

                        if (batchCount < boundedBatch)
                            break;
                    }

                    if (localCancelled || localPaused || tableFailed || workerAbort.load())
                        break;
                }

                if (localCancelled) {
                    atomicCancelled.store(true);
                    return;
                }
                if (localPaused) {
                    atomicPaused.store(true);
                    objRes.elapsedMs = objTimer.elapsed();
                    return;
                }
                if (tableFailed) {
                    tblCp.status = QStringLiteral("failed");
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint) {
                        checkpoint->tables.insert(obj.objectKey, tblCp);
                        persistCheckpoint();
                    }
                    objRes.elapsedMs = objTimer.elapsed();
                    ++prog.s5TablesDone;
                    if (!options.continueOnError)
                        workerAbort.store(true);
                    return;
                }

                if (workerAbort.load())
                    return;

                tblCp.status = QStringLiteral("completed");
                tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                {
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint) {
                        checkpoint->tables.insert(obj.objectKey, tblCp);
                        checkpoint->dataCompletedTables.insert(obj.objectKey);
                        persistCheckpoint();
                    }
                    objRes.migratedRows = tblCp.migratedRows;
                    tblRes.migratedRows = tblCp.migratedRows;
                    objRes.status = QStringLiteral("success");
                    objRes.schemaApplied = true;
                    objRes.elapsedMs = objTimer.elapsed();
                    ++prog.s5TablesDone;
                    incrementKindCompletedLocked(MigrationObjectKind::TableData);
                    emitObjectStatusLocked(objRes,
                                           QStringLiteral("表 %1 数据迁移完成 (%2 行)").arg(obj.name).arg(tblCp.migratedRows));
                }
            };

            if (effectiveThreads == 1) {
                activeWorkers.store(1);
                for (int slot : buckets[0]) {
                    if (atomicCancelled.load() || atomicPaused.load() || workerAbort.load())
                        break;
                    runTableSlot(slot, dstDb, getSourceDb);
                }
                activeWorkers.store(0);
            } else {
                QVector<QThread *> threads;
                threads.reserve(effectiveThreads);
                for (int b = 0; b < effectiveThreads; ++b) {
                    QThread *t = QThread::create([&, b]() {
                        activeWorkers.fetch_add(1);
                        struct WorkerGuard {
                            std::atomic_int &cnt;
                            ~WorkerGuard() { cnt.fetch_sub(1); }
                        } guard{activeWorkers};

                        try {
                            std::unique_ptr<Database> wDst = connectDatabase(scopedDst);
                            QHash<QString, std::shared_ptr<Database>> wSrcMap;
                            auto wGetSrc = [&](const QString &schemaName) -> Database & {
                                const QString eff = effectiveSchemaName(source, schemaName);
                                auto it = wSrcMap.find(eff);
                                if (it != wSrcMap.end())
                                    return *it.value();
                                const ConnectionProfile scopedSrc = scopedProfileForSchema(source, eff);
                                std::shared_ptr<Database> db(connectDatabase(scopedSrc).release());
                                auto *ptr = db.get();
                                wSrcMap.insert(eff, std::move(db));
                                return *ptr;
                            };

                            for (int slot : buckets[b]) {
                                if (isCancelled()) {
                                    atomicCancelled.store(true);
                                    break;
                                }
                                if (isPaused()) {
                                    atomicPaused.store(true);
                                    break;
                                }
                                if (workerAbort.load() || atomicCancelled.load() || atomicPaused.load())
                                    break;
                                runTableSlot(slot, *wDst, wGetSrc);
                            }
                        } catch (const std::exception &e) {
                            QMutexLocker lock(&stateMutex);
                            const QString msg = QString::fromUtf8(e.what());
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = QStringLiteral("task:worker_%1").arg(b);
                            err.objectName = report.targetName;
                            err.phase = MigrationPhase::DataInsert;
                            err.errorCode = extractMigrationErrorCode(msg);
                            err.category = classifyMigrationError(msg);
                            err.rawMessage = msg;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.suggestedAction = suggestedActionForError(err.category, msg);
                            report.errors.push_back(std::move(err));
                            if (!options.continueOnError)
                                workerAbort.store(true);
                        }
                    });
                    threads.push_back(t);
                    t->start();
                }
                for (QThread *t : threads) {
                    t->wait();
                    delete t;
                }
                activeWorkers.store(0);
            }

            if (atomicCancelled.load())
                report.cancelled = true;
            if (atomicPaused.load())
                report.paused = true;
            if (workerAbort.load() && !options.continueOnError)
                abortedFatal = true;
        }
        stage3ElapsedMs = s5Timer.elapsed();
        report.stepElapsedMs[QStringLiteral("S5")] = stage3ElapsedMs;

        // =========================================================================
        // Stage 4: Secondary Indexes, Constraints & Foreign Keys (Individual Tracking)
        // =========================================================================
        QElapsedTimer s6Timer;
        s6Timer.start();
        if (!report.cancelled && !report.paused && !abortedFatal && !stage4SubTasks.isEmpty()) {
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = migrationStageLabel(MigrationStage::ForeignKeysAndIndexes);
                emitProgressLocked({}, QStringLiteral("开始 %1（共 %2 项）")
                                           .arg(migrationStageLabel(MigrationStage::ForeignKeysAndIndexes))
                                           .arg(stage4SubTasks.size()));
            }

            for (const Stage4SubTask &taskItem : stage4SubTasks) {
                if (report.cancelled || report.paused || abortedFatal)
                    break;
                if (isCancelled()) {
                    report.cancelled = true;
                    break;
                }
                if (isPaused()) {
                    report.paused = true;
                    persistCheckpoint();
                    break;
                }

                const int slot = taskItem.slot;
                const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                const TableSubObjectPlan &sub = obj.subObjects[taskItem.subPlanIndex];
                MigrationObjectResult &subRes = subResults[taskItem.subResultIndex];
                QElapsedTimer subTimer;
                subTimer.start();

                if (tableFailedInStage2[slot] || tableSkippedInStage2[slot]) {
                    subRes.status = QStringLiteral("skipped");
                    subRes.errorSummary = tableFailedInStage2[slot]
                                              ? QStringLiteral("因父表结构创建失败而跳过")
                                              : QStringLiteral("因父表已跳过而跳过");
                    subRes.elapsedMs = subTimer.elapsed();
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    emitObjectStatusLocked(subRes, QStringLiteral("[%1] 跳过 %2: %3")
                                                       .arg(migrationObjectKindLabel(sub.kind), subRes.objectName, subRes.errorSummary));
                    continue;
                }

                if (sub.conversionStatus == DdlConversionStatus::ManualRequired && !sub.manuallyEdited) {
                    const QString message = QStringLiteral("目标 DDL 需人工调整：%1")
                                                .arg(sub.conversionNotes.join(QStringLiteral("；")));
                    MigrationErrorRecord err;
                    err.stepId = QStringLiteral("S6");
                    err.objectKey = sub.objectKey;
                    err.schema = obj.schema;
                    err.objectName = subRes.objectName;
                    err.kind = sub.kind;
                    err.phase = phaseForStatement(sub.kind, sub.activeTargetDdl());
                    err.category = MigrationErrorCategory::Syntax;
                    err.failedSql = sub.activeTargetDdl();
                    err.rawMessage = message;
                    err.suggestedAction = suggestedActionForError(err.category, message);
                    err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    {
                        QMutexLocker lock(&stateMutex);
                        report.errors.push_back(std::move(err));
                        subRes.status = QStringLiteral("failed");
                        subRes.errorSummary = message;
                        subRes.elapsedMs = subTimer.elapsed();
                        ++prog.s6Done;
                        emitObjectStatusLocked(subRes, message);
                        if (!options.continueOnError)
                            abortedFatal = true;
                    }
                    continue;
                }

                if (slotConfigs[slot].runSchema && (!options.splitTableConstraints || obj.manuallyEdited)) {
                    subRes.status = QStringLiteral("skipped");
                    subRes.schemaApplied = true;
                    subRes.errorSummary = QStringLiteral("已随基础表 DDL 合并执行");
                    subRes.elapsedMs = subTimer.elapsed();
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    incrementKindCompletedLocked(sub.kind);
                    emitObjectStatusLocked(subRes, QStringLiteral("%1 已随基础表建表语句执行").arg(subRes.objectName));
                    continue;
                }

                {
                    QMutexLocker lock(&stateMutex);
                    subRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(subRes, QStringLiteral("[4. 外键与索引] 正在创建 %1 %2")
                                                       .arg(migrationObjectKindLabel(sub.kind), subRes.objectName));
                }

                if (plan.objectConflict == ObjectConflictPolicy::Overwrite && sub.kind == MigrationObjectKind::Index) {
                    const QString effIdxName = sub.targetName.trimmed().isEmpty() ? sub.name : sub.targetName.trimmed();
                    safeDropObject(MigrationObjectKind::Index, effIdxName);
                }

                const QString activeSql = sub.activeTargetDdl();
                subRes.targetDdl = activeSql;
                const QStringList subStmts = splitExecutableStatements(activeSql, MigrationObjectKind::Table, target.driver);
                bool subFailed = false;
                if (subStmts.isEmpty()) {
                    const QString msg = QStringLiteral("目标 SQL 为空，无法应用 %1").arg(subRes.objectName);
                    QMutexLocker lock(&stateMutex);
                    MigrationErrorRecord err;
                    err.stepId = QStringLiteral("S6");
                    err.objectKey = sub.objectKey;
                    err.schema = obj.schema;
                    err.objectName = subRes.objectName;
                    err.kind = sub.kind;
                    err.phase = (sub.kind == MigrationObjectKind::Index) ? MigrationPhase::IndexCreate : MigrationPhase::ConstraintAdd;
                    err.category = MigrationErrorCategory::Syntax;
                    err.rawMessage = msg;
                    err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    err.retryCount = prevRetryCounts ? prevRetryCounts->value(sub.objectKey, 0) + 1 : 0;
                    err.suggestedAction = suggestedActionForError(err.category, msg);
                    report.errors.push_back(std::move(err));
                    subRes.status = QStringLiteral("failed");
                    subRes.errorSummary = msg;
                    subFailed = true;
                } else {
                    for (const QString &stmt : subStmts) {
                        if (isCancelled()) {
                            report.cancelled = true;
                            subFailed = true;
                            break;
                        }
                        QueryResult execRes;
                        try {
                            execRes = dstDb.executeDefinition(stmt, {}, cancel);
                        } catch (const std::exception &e) {
                            execRes.error = QString::fromUtf8(e.what());
                        }
                        if (execRes.cancelled || isCancelled()) {
                            report.cancelled = true;
                            subFailed = true;
                            break;
                        }
                        if (!execRes.error.isEmpty()) {
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S6");
                            err.objectKey = sub.objectKey;
                            err.schema = obj.schema;
                            err.objectName = subRes.objectName;
                            err.kind = sub.kind;
                            err.phase = (sub.kind == MigrationObjectKind::Index)
                                            ? MigrationPhase::IndexCreate
                                            : MigrationPhase::ConstraintAdd;
                            err.failedSql = stmt;
                            err.errorCode = extractMigrationErrorCode(execRes.error);
                            err.category = classifyMigrationError(execRes.error);
                            err.rawMessage = execRes.error;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.retryCount = prevRetryCounts ? prevRetryCounts->value(sub.objectKey, 0) + 1 : 0;
                            err.suggestedAction = suggestedActionForError(err.category, execRes.error);
                            report.errors.push_back(std::move(err));

                            subRes.status = QStringLiteral("failed");
                            subRes.errorSummary = execRes.error;
                            subFailed = true;
                            break;
                        }
                    }
                }

                if (report.cancelled)
                    break;
                {
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    subRes.elapsedMs = subTimer.elapsed();
                    if (!subFailed) {
                        subRes.schemaApplied = true;
                        subRes.status = (sub.conversionStatus == DdlConversionStatus::Warning)
                                            ? QStringLiteral("warning")
                                            : QStringLiteral("success");
                        if (sub.conversionStatus == DdlConversionStatus::Warning &&
                            subRes.errorSummary.trimmed().isEmpty() && !sub.conversionNotes.isEmpty()) {
                            subRes.errorSummary = sub.conversionNotes.join(QStringLiteral("；"));
                        }
                        incrementKindCompletedLocked(sub.kind);
                        emitObjectStatusLocked(subRes, QStringLiteral("[4. 外键与索引] 已完成 %1 %2")
                                                           .arg(migrationObjectKindLabel(sub.kind), subRes.objectName));
                    } else {
                        emitObjectStatusLocked(subRes, QStringLiteral("[4. 外键与索引] 失败 %1: %2")
                                                           .arg(subRes.objectName, subRes.errorSummary));
                        if (!options.continueOnError)
                            abortedFatal = true;
                    }
                }
            }
        }

        // Re-enable pre-existing triggers on target tables after Stage 3 & Stage 4.
        if (!report.cancelled && !report.paused && !abortedFatal && options.disableTriggersDuringDataLoad) {
            for (int slot : stage2TableSlots) {
                if (tableFailedInStage2[slot] || tableSkippedInStage2[slot])
                    continue;
                const QStringList enableSqls = buildTriggerToggleSql(
                    target.driver, effTargetSchema, slotEffectiveTargetNames[slot], QString{}, true);
                for (const QString &sql : enableSqls) {
                    try {
                        dstDb.executeDefinition(sql, {}, cancel);
                    } catch (const std::exception &) {
                    }
                }
            }
        }
        stage4ElapsedMs = s6Timer.elapsed();
        report.stepElapsedMs[QStringLiteral("S6")] = stage4ElapsedMs;

        // Stage 5: Views & Materialized Views
        // Stage 6: Functions, Procedures & Packages
        // Stage 7: Triggers & DBLinks
        runSchemaStage(stage5ViewSlots, MigrationStage::ViewsAndMaterialized);
        runSchemaStage(stage6RoutineSlots, MigrationStage::RoutinesAndPackages);
        runSchemaStage(stage7TriggerLinkSlots, MigrationStage::TriggersAndDbLinks);
        report.stepElapsedMs[QStringLiteral("S4")] = qMax<qint64>(0, schemaStageTimer.elapsed() - stage3ElapsedMs - stage4ElapsedMs);

        if (sqliteRestoreFk) {
            try {
                dstDb.execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            } catch (...) {
            }
            sqliteRestoreFk = false;
        }
    } catch (const std::exception &e) {
        if (sqliteRestoreFk && dstDbHandle) {
            try {
                dstDbHandle->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            } catch (...) {
            }
        }
        if (isCancelled()) {
            report.cancelled = true;
        } else {
            const QString msg = QString::fromUtf8(e.what());
            MigrationErrorRecord err;
            err.stepId = QStringLiteral("S4");
            err.objectKey = QStringLiteral("task:connection");
            err.objectName = report.targetName;
            err.phase = MigrationPhase::SchemaCreate;
            err.errorCode = extractMigrationErrorCode(msg);
            err.category = classifyMigrationError(msg);
            err.rawMessage = msg;
            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            err.suggestedAction = suggestedActionForError(err.category, msg);
            report.errors.push_back(std::move(err));
        }
    }

    auto normalizeResultState = [&](MigrationObjectResult &r) {
        if (r.status == QLatin1String("running")) {
            if (report.cancelled) {
                r.status = QStringLiteral("cancelled");
                if (r.errorSummary.isEmpty())
                    r.errorSummary = QStringLiteral("任务已取消");
            } else if (report.paused) {
                r.status = QStringLiteral("paused");
                if (r.errorSummary.isEmpty())
                    r.errorSummary = QStringLiteral("任务已暂停，可断点续传");
            } else {
                r.status = QStringLiteral("failed");
                if (r.errorSummary.isEmpty() && !report.errors.isEmpty())
                    r.errorSummary = report.errors.last().rawMessage;
            }
        } else if (r.status.isEmpty() || r.status == QLatin1String("pending")) {
            if (report.cancelled) {
                r.status = QStringLiteral("cancelled");
            } else if (report.paused) {
                r.status = QStringLiteral("paused");
            } else if (abortedFatal) {
                r.status = QStringLiteral("skipped");
                if (r.errorSummary.isEmpty())
                    r.errorSummary = QStringLiteral("因前置对象报错中止而跳过");
            } else {
                r.status = QStringLiteral("pending");
            }
        }
    };

    for (int slot : stage1Slots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage2TableSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage3DataSlots) {
        normalizeResultState(dataResults[slot]);
        report.objects.push_back(std::move(dataResults[slot]));
    }
    for (const Stage4SubTask &st : stage4SubTasks) {
        normalizeResultState(subResults[st.subResultIndex]);
        report.objects.push_back(std::move(subResults[st.subResultIndex]));
    }
    for (int slot : stage5ViewSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage6RoutineSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage7TriggerLinkSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }

    // =========================================================================
    // S7: Post-Migration Verification
    // =========================================================================
    if (!report.cancelled && !report.paused && !slotConfigs.isEmpty()) {
        QElapsedTimer s7Timer;
        s7Timer.start();
        try {
            MigrationTaskPlan verifyPlan = plan;
            if (filterKeys) {
                for (auto &obj : verifyPlan.objects) {
                    const bool tableHit = filterKeys->contains(obj.objectKey) ||
                                          filterKeys->contains(makeTableDataKey(obj.schema, obj.name));
                    if (!tableHit)
                        obj.selected = false;
                }
            }
            report.verification = runPostMigrationVerification(source, target, verifyPlan, options.sampleVerifyRows, cancel);
            QHash<QString, qint64> targetCountsByTable;
            for (const auto &rc : report.verification.rowCounts) {
                const QString rcKey = plan.caseSensitiveMatching ? rc.tableName : rc.tableName.toCaseFolded();
                targetCountsByTable.insert(rcKey, rc.targetRows);
            }
            for (auto &objRes : report.objects) {
                if (objRes.kind == MigrationObjectKind::Table || objRes.kind == MigrationObjectKind::TableData) {
                    QString rawName = objRes.targetName.isEmpty() ? objRes.objectName : objRes.targetName;
                    rawName.remove(QStringLiteral(" [数据]"));
                    const QString key = plan.caseSensitiveMatching ? rawName : rawName.toCaseFolded();
                    if (targetCountsByTable.contains(key))
                        objRes.targetRows = targetCountsByTable.value(key);
                }
            }
        } catch (const std::exception &) {
            if (isCancelled())
                report.cancelled = true;
        }
        report.stepElapsedMs[QStringLiteral("S7")] = s7Timer.elapsed();
        s7Done = true;
        if (!report.cancelled && progress) {
            QMutexLocker lock(&stateMutex);
            prog.currentStep = QStringLiteral("S7 结果校验");
            emitProgressLocked({}, QStringLiteral("迁移任务与一致性校验完成"));
        }
    }

    report.errorCategoryCounts.clear();
    for (const auto &err : report.errors)
        report.errorCategoryCounts[err.category] = report.errorCategoryCounts.value(err.category, 0) + 1;

    report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    report.elapsedMs = totalTimer.elapsed();
    return report;
}

} // namespace

QString migrationErrorCategoryLabel(MigrationErrorCategory category) {
    switch (category) {
    case MigrationErrorCategory::Syntax: return QStringLiteral("语法错误");
    case MigrationErrorCategory::Permission: return QStringLiteral("权限不足");
    case MigrationErrorCategory::DataTypeIncompatible: return QStringLiteral("数据类型不兼容");
    case MigrationErrorCategory::MissingDependency: return QStringLiteral("缺少依赖对象");
    case MigrationErrorCategory::UniqueOrPkConflict: return QStringLiteral("主键/唯一约束冲突");
    case MigrationErrorCategory::Timeout: return QStringLiteral("超时或锁等待");
    case MigrationErrorCategory::Charset: return QStringLiteral("字符集或编码冲突");
    case MigrationErrorCategory::Other: break;
    }
    return QStringLiteral("其他错误");
}

QString migrationPhaseLabel(MigrationPhase phase) {
    switch (phase) {
    case MigrationPhase::SchemaCreate: return QStringLiteral("结构创建");
    case MigrationPhase::DataInsert: return QStringLiteral("数据写入");
    case MigrationPhase::RoutineCompile: return QStringLiteral("例程编译");
    case MigrationPhase::ConstraintAdd: return QStringLiteral("约束添加");
    case MigrationPhase::IndexCreate: return QStringLiteral("索引创建");
    case MigrationPhase::Verification: return QStringLiteral("结果校验");
    }
    return QStringLiteral("结构创建");
}

QString ddlConversionStatusLabel(DdlConversionStatus status) {
    switch (status) {
    case DdlConversionStatus::AutoSuccess: return QStringLiteral("自动转换成功");
    case DdlConversionStatus::Warning: return QStringLiteral("自动转换(含警告)");
    case DdlConversionStatus::ManualRequired: return QStringLiteral("需人工调整");
    case DdlConversionStatus::ManuallyEdited: return QStringLiteral("已人工编辑");
    }
    return QStringLiteral("自动转换成功");
}

QString identifierCasePolicyKey(IdentifierCasePolicy policy) {
    switch (policy) {
    case IdentifierCasePolicy::TargetDefault: return QStringLiteral("target_default");
    case IdentifierCasePolicy::Preserve: return QStringLiteral("preserve");
    case IdentifierCasePolicy::LowerCase: return QStringLiteral("lower");
    case IdentifierCasePolicy::UpperCase: return QStringLiteral("upper");
    }
    return QStringLiteral("target_default");
}

QString identifierCasePolicyLabel(IdentifierCasePolicy policy) {
    switch (policy) {
    case IdentifierCasePolicy::TargetDefault: return QStringLiteral("目标库默认");
    case IdentifierCasePolicy::Preserve: return QStringLiteral("保持源大小写");
    case IdentifierCasePolicy::LowerCase: return QStringLiteral("全部小写");
    case IdentifierCasePolicy::UpperCase: return QStringLiteral("全部大写");
    }
    return QStringLiteral("目标库默认");
}

IdentifierCasePolicy identifierCasePolicyFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("preserve"))
        return IdentifierCasePolicy::Preserve;
    if (k == QLatin1String("lower") || k == QLatin1String("lowercase") || k == QLatin1String("lower_case"))
        return IdentifierCasePolicy::LowerCase;
    if (k == QLatin1String("upper") || k == QLatin1String("uppercase") || k == QLatin1String("upper_case"))
        return IdentifierCasePolicy::UpperCase;
    return IdentifierCasePolicy::TargetDefault;
}

QString transformIdentifierCase(const QString &identifier, IdentifierCasePolicy policy, DatabaseKind targetKind) {
    if (identifier.isEmpty())
        return identifier;
    IdentifierCasePolicy effective = policy;
    if (effective == IdentifierCasePolicy::TargetDefault) {
        if (isPostgresFamily(targetKind))
            effective = IdentifierCasePolicy::LowerCase;
        else if (isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2)
            effective = IdentifierCasePolicy::UpperCase;
        else
            effective = IdentifierCasePolicy::Preserve;
    }
    switch (effective) {
    case IdentifierCasePolicy::LowerCase:
        return identifier.toLower();
    case IdentifierCasePolicy::UpperCase:
        return identifier.toUpper();
    case IdentifierCasePolicy::Preserve:
    case IdentifierCasePolicy::TargetDefault:
        return identifier;
    }
    return identifier;
}

QString rewriteSchemaAndDatabaseReferences(const QString &ddl,
                                           const QStringList &sourceQualifiers,
                                           const QString &targetQualifier,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           bool caseSensitive) {
    if (ddl.isEmpty())
        return ddl;

    const Qt::CaseSensitivity cs = caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    QStringList cleanQuals;
    for (const QString &q : sourceQualifiers) {
        const QString t = q.trimmed();
        if (!t.isEmpty() && !cleanQuals.contains(t))
            cleanQuals.append(t);
    }

    const QString trimmedTarget = targetQualifier.trimmed();
    const bool stripQualifier = trimmedTarget.isEmpty() ||
                                (isSqliteFamily(targetKind) &&
                                 trimmedTarget.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0);
    const QString targetPrefix = stripQualifier
                                     ? QString{}
                                     : (quoteIdentifier(trimmedTarget, targetKind) + QLatin1Char('.'));

    bool hasDifferentTarget = (sourceKind != targetKind);
    if (!hasDifferentTarget) {
        for (const QString &q : cleanQuals) {
            if (q.compare(trimmedTarget, cs) != 0) {
                hasDifferentTarget = true;
                break;
            }
        }
    }
    if (cleanQuals.isEmpty() && !hasDifferentTarget)
        return ddl;

    auto formatTargetIdent = [&](const SqlIdentToken &tok) -> QString {
        return tok.wasQuoted ? quoteIdentifier(tok.unquoted, targetKind) : tok.raw;
    };

    auto skipSpaces = [&](int p, bool includeNewlines = true) -> int {
        const int len = ddl.size();
        while (p < len && ddl[p].isSpace() &&
               (includeNewlines || (ddl[p] != QLatin1Char('\n') && ddl[p] != QLatin1Char('\r')))) {
            ++p;
        }
        return p;
    };

    auto isObjectContextWord = [](const QString &upperWord) -> bool {
        static const QSet<QString> ctxWords = {
            QStringLiteral("TABLE"),    QStringLiteral("VIEW"),       QStringLiteral("INDEX"),
            QStringLiteral("TRIGGER"),  QStringLiteral("FUNCTION"),   QStringLiteral("PROCEDURE"),
            QStringLiteral("SEQUENCE"), QStringLiteral("TYPE"),       QStringLiteral("PACKAGE"),
            QStringLiteral("FROM"),     QStringLiteral("JOIN"),       QStringLiteral("INTO"),
            QStringLiteral("UPDATE"),   QStringLiteral("REFERENCES"), QStringLiteral("TRUNCATE"),
            QStringLiteral("EXEC"),     QStringLiteral("EXECUTE"),    QStringLiteral("CALL"),
            QStringLiteral("EXISTS"),   QStringLiteral("ONLY"),       QStringLiteral("REPLACE")};
        return ctxWords.contains(upperWord);
    };

    auto isWellKnownSchema = [](const QString &name) -> bool {
        return name.compare(QStringLiteral("dbo"), Qt::CaseInsensitive) == 0 ||
               name.compare(QStringLiteral("public"), Qt::CaseInsensitive) == 0 ||
               name.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0 ||
               name.compare(QStringLiteral("sys"), Qt::CaseInsensitive) == 0;
    };

    QString out;
    out.reserve(ddl.size() + 32);
    const int len = ddl.size();
    bool atStatementStart = true;
    QString lastWordUpper;

    for (int i = 0; i < len; ++i) {
        const QChar ch = ddl[i];

        // 1. Preserve single-quoted string literals verbatim.
        if (ch == QLatin1Char('\'')) {
            out.append(ch);
            ++i;
            while (i < len) {
                out.append(ddl[i]);
                if (ddl[i] == QLatin1Char('\'')) {
                    if (i + 1 < len && ddl[i + 1] == QLatin1Char('\'')) {
                        out.append(ddl[++i]);
                    } else {
                        break;
                    }
                } else if (isMySqlFamily(sourceKind) && ddl[i] == QLatin1Char('\\') && i + 1 < len) {
                    out.append(ddl[++i]);
                }
                ++i;
            }
            atStatementStart = false;
            lastWordUpper.clear();
            continue;
        }

        // 2. Preserve line comments verbatim.
        if (ch == QLatin1Char('-') && i + 1 < len && ddl[i + 1] == QLatin1Char('-')) {
            while (i < len && ddl[i] != QLatin1Char('\n'))
                out.append(ddl[i++]);
            if (i < len)
                out.append(ddl[i]);
            continue;
        }

        // 3. Preserve block comments verbatim.
        if (ch == QLatin1Char('/') && i + 1 < len && ddl[i + 1] == QLatin1Char('*')) {
            out.append(QStringLiteral("/*"));
            i += 2;
            while (i < len) {
                if (ddl[i] == QLatin1Char('*') && i + 1 < len && ddl[i + 1] == QLatin1Char('/')) {
                    out.append(QStringLiteral("*/"));
                    ++i;
                    break;
                }
                out.append(ddl[i++]);
            }
            continue;
        }

        // 4. Preserve whitespace.
        if (ch.isSpace()) {
            out.append(ch);
            continue;
        }

        // 5. Semicolon resets statement boundary.
        if (ch == QLatin1Char(';')) {
            out.append(ch);
            atStatementStart = true;
            lastWordUpper.clear();
            continue;
        }

        // 6. Strip or rewrite USE <srcDb>; when at statement start.
        if (atStatementStart && i + 3 < len &&
            ddl.mid(i, 3).compare(QStringLiteral("USE"), Qt::CaseInsensitive) == 0 &&
            ddl[i + 3].isSpace()) {
            const int dbStart = skipSpaces(i + 3, false);
            int dbEnd = dbStart;
            SqlIdentToken dbTok;
            if (parseSqlIdentAt(ddl, dbStart, dbEnd, dbTok)) {
                const int afterDb = skipSpaces(dbEnd, false);
                const bool hasSemi = (afterDb < len && ddl[afterDb] == QLatin1Char(';'));
                const bool matchesSrc = matchesAnyQualifier(dbTok.unquoted, cleanQuals, cs);
                if (matchesSrc || (sourceKind != targetKind && !cleanQuals.isEmpty())) {
                    if ((!isMySqlFamily(targetKind) && targetKind != K::SQLServer) || stripQualifier) {
                        int skipEnd = hasSemi ? (afterDb + 1) : afterDb;
                        skipEnd = skipSpaces(skipEnd, false);
                        if (skipEnd < len && ddl[skipEnd] == QLatin1Char('\r'))
                            ++skipEnd;
                        if (skipEnd < len && ddl[skipEnd] == QLatin1Char('\n'))
                            ++skipEnd;
                        i = skipEnd - 1;
                        atStatementStart = true;
                        lastWordUpper.clear();
                        continue;
                    }
                    out.append(QStringLiteral("USE "));
                    out.append(quoteIdentifier(trimmedTarget, targetKind));
                    if (hasSemi)
                        out.append(QLatin1Char(';'));
                    i = (hasSemi ? (afterDb + 1) : dbEnd) - 1;
                    atStatementStart = hasSemi;
                    lastWordUpper.clear();
                    continue;
                }
            }
        }

        // 7. Strip MySQL DEFINER=... clauses when source != target.
        if (hasDifferentTarget && i + 7 <= len &&
            ddl.mid(i, 7).compare(QStringLiteral("DEFINER"), Qt::CaseInsensitive) == 0 &&
            (i == 0 || !isSqlIdentChar(ddl[i - 1])) &&
            (i + 7 == len || ddl[i + 7].isSpace() || ddl[i + 7] == QLatin1Char('='))) {
            int j = skipSpaces(i + 7, false);
            if (j < len && ddl[j] == QLatin1Char('=')) {
                j = skipSpaces(j + 1, false);
                auto consumePrincipalPart = [&](int pos) -> int {
                    if (pos >= len)
                        return pos;
                    const QChar q = ddl[pos];
                    if (q == QLatin1Char('\'') || q == QLatin1Char('`') || q == QLatin1Char('"')) {
                        int p = pos + 1;
                        while (p < len) {
                            if (ddl[p] == q) {
                                if (p + 1 < len && ddl[p + 1] == q) {
                                    p += 2;
                                    continue;
                                }
                                return p + 1;
                            }
                            ++p;
                        }
                        return p;
                    }
                    int p = pos;
                    while (p < len && !ddl[p].isSpace() && ddl[p] != QLatin1Char('@') &&
                           ddl[p] != QLatin1Char('(') && ddl[p] != QLatin1Char(';')) {
                        ++p;
                    }
                    return p;
                };
                j = consumePrincipalPart(j);
                const int afterUser = skipSpaces(j, false);
                if (afterUser < len && ddl[afterUser] == QLatin1Char('@')) {
                    j = skipSpaces(afterUser + 1, false);
                    j = consumePrincipalPart(j);
                } else if (afterUser < len && ddl[afterUser] == QLatin1Char('(')) {
                    const int closeParen = ddl.indexOf(QLatin1Char(')'), afterUser + 1);
                    if (closeParen > afterUser)
                        j = closeParen + 1;
                }
                j = skipSpaces(j, false);
                i = j - 1;
                continue;
            }
        }

        // 8. Parse identifier chain p1[.p2[.p3]].
        int end1 = i;
        SqlIdentToken p1;
        if (parseSqlIdentAt(ddl, i, end1, p1)) {
            const int dot1 = skipSpaces(end1);
            if (dot1 < len && ddl[dot1] == QLatin1Char('.')) {
                const int start2 = skipSpaces(dot1 + 1);
                int end2 = start2;
                SqlIdentToken p2;
                if (parseSqlIdentAt(ddl, start2, end2, p2)) {
                    const int dot2 = skipSpaces(end2);
                    if (dot2 < len && ddl[dot2] == QLatin1Char('.')) {
                        const int start3 = skipSpaces(dot2 + 1);
                        int end3 = start3;
                        SqlIdentToken p3;
                        if (parseSqlIdentAt(ddl, start3, end3, p3)) {
                            const bool m1 = matchesAnyQualifier(p1.unquoted, cleanQuals, cs);
                            const bool m2 = matchesAnyQualifier(p2.unquoted, cleanQuals, cs);
                            if (!m1 && !m2) {
                                out.append(ddl.mid(i, end3 - i));
                            } else if (m2 || (m1 && (isWellKnownSchema(p2.unquoted) || isObjectContextWord(lastWordUpper)))) {
                                out.append(targetPrefix);
                                out.append(formatTargetIdent(p3));
                            } else {
                                out.append(targetPrefix);
                                out.append(formatTargetIdent(p2));
                                out.append(QLatin1Char('.'));
                                out.append(formatTargetIdent(p3));
                            }
                            lastWordUpper.clear();
                            atStatementStart = false;
                            i = end3 - 1;
                            continue;
                        }
                    }

                    // 2-part chain p1.p2
                    if (matchesAnyQualifier(p1.unquoted, cleanQuals, cs)) {
                        out.append(targetPrefix);
                        out.append(formatTargetIdent(p2));
                    } else {
                        out.append(ddl.mid(i, end2 - i));
                    }
                    lastWordUpper.clear();
                    atStatementStart = false;
                    i = end2 - 1;
                    continue;
                }
            }

            // Single identifier
            out.append(ddl.mid(i, end1 - i));
            lastWordUpper = p1.wasQuoted ? QString{} : p1.unquoted.toUpper();
            atStatementStart = false;
            i = end1 - 1;
            continue;
        }

        // 9. Any other symbol/digit
        out.append(ch);
        atStatementStart = false;
        if (ch != QLatin1Char(','))
            lastWordUpper.clear();
    }

    return out;
}

static QString foldDamengDdlIdentifiers(const QString &ddl, const QString &schema,
                                        IdentifierCasePolicy casePolicy) {
    if (casePolicy == IdentifierCasePolicy::Preserve)
        return ddl;
    const auto bytes = ddl.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(K::Dameng));
    QByteArray result;
    qsizetype start = 0;
    for (size_t i = 0; i < lexed.tokens.size(); ++i) {
        const auto &token = lexed.tokens[i];
        if (token.kind != sql::TokenKind::Identifier || bytes.at(token.begin) != '"')
            continue;
        const int pos = static_cast<int>(token.begin);
        const int length = static_cast<int>(token.end - token.begin);
        QString ident = QString::fromUtf8(bytes.constData() + pos + 1, length - 2);
        ident.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        if (!schema.isEmpty() && ident.compare(schema, Qt::CaseInsensitive) == 0 &&
            i + 1 < lexed.tokens.size() && bytes.at(lexed.tokens[i + 1].begin) == '.') {
            result.append(bytes.constData() + start, pos - start);
            result.append(quoteIdentifier(schema, K::Dameng).toUtf8());
            start = pos + length;
            continue;
        }
        result.append(bytes.constData() + start, pos - start);
        result.append(quoteIdentifier(transformIdentifierCase(ident, casePolicy, K::Dameng), K::Dameng).toUtf8());
        start = pos + length;
    }
    result.append(bytes.constData() + start, bytes.size() - start);
    return QString::fromUtf8(result);
}

void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt);

void applyIdentifierCaseAndSchemaPolicy(const ConnectionProfile &source,
                                        const ConnectionProfile &target,
                                        MigrationTaskPlan &plan,
                                        IdentifierCasePolicy casePolicy,
                                        bool caseSensitiveMatching) {
    plan.identifierCasePolicy = casePolicy;
    plan.caseSensitiveMatching = caseSensitiveMatching;
    if (plan.sourceDatabase.trimmed().isEmpty())
        plan.sourceDatabase = source.database;
    if (plan.targetDatabase.trimmed().isEmpty())
        plan.targetDatabase = target.database;

    const Qt::CaseSensitivity cs = caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;
    auto keyFor = [&](const QString &name) {
        return caseSensitiveMatching ? name : name.toCaseFolded();
    };

    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, effTargetSchema);
    QStringList srcQuals = collectSourceQualifiers(source, plan.sourceSchemas);
    if (!isSqliteFamily(source.driver) && !plan.sourceDatabase.trimmed().isEmpty() &&
        !srcQuals.contains(plan.sourceDatabase.trimmed())) {
        srcQuals.append(plan.sourceDatabase.trimmed());
    }

    // Pass 1: Update targetName and column names across all objects, collecting table/column rename maps for FKs.
    QHash<QString, QString> tableNameMap;
    QHash<QString, QHash<QString, QString>> tableColMaps;
    QHash<const MigrationObjectPlan *, QHash<QString, QString>> previousColumnMaps;

    for (auto &obj : plan.objects) {
        QString baseTarget = obj.targetName.trimmed();
        QString renameSuffix;
        if (plan.objectConflict == ObjectConflictPolicy::Rename) {
            static const QRegularExpression migratedSuffixRx(
                QStringLiteral("(_migrated(?:_\\d+)?)$"),
                QRegularExpression::CaseInsensitiveOption);
            const auto sm = migratedSuffixRx.match(baseTarget);
            if (sm.hasMatch()) {
                renameSuffix = sm.captured(1).toLower();
                baseTarget.chop(sm.captured(1).size());
            } else {
                renameSuffix = QStringLiteral("_migrated");
            }
        }
        if (baseTarget.isEmpty() || baseTarget.compare(obj.name, Qt::CaseInsensitive) == 0)
            baseTarget = obj.name;
        obj.targetName = transformIdentifierCase(baseTarget, casePolicy, target.driver) + renameSuffix;

        if (obj.kind != MigrationObjectKind::Table)
            continue;

        auto &tp = obj.tablePlan;
        tp.targetTable.kind = QStringLiteral("table");
        tp.targetTable.object = tp.targetTable.name = obj.targetName;
        if (isMySqlFamily(target.driver)) {
            tp.targetTable.database = effTargetSchema;
            tp.targetTable.schema.clear();
        } else {
            tp.targetTable.database = scopedDst.database;
            tp.targetTable.schema = effTargetSchema;
        }
        tp.targetDefinition.node = tp.targetTable;

        if (!tp.targetDefinition.primaryKeyName.trimmed().isEmpty()) {
            tp.targetDefinition.primaryKeyName =
                transformIdentifierCase(tp.targetDefinition.primaryKeyName, casePolicy, target.driver);
        }

        if (tp.columnMappings.size() != tp.targetDefinition.columns.size() &&
            !tp.targetDefinition.columns.isEmpty()) {
            tp.columnMappings.clear();
            tp.columnMappings.reserve(tp.targetDefinition.columns.size());
            for (const auto &c : tp.targetDefinition.columns) {
                ColumnTypeMapping cm;
                cm.columnName = c.originalName.trimmed().isEmpty() ? c.name : c.originalName.trimmed();
                cm.targetColumnName = c.name;
                cm.sourceType = c.type;
                cm.targetType = c.type;
                cm.nullable = c.nullable;
                cm.primaryKey = c.primaryKey;
                tp.columnMappings.push_back(std::move(cm));
            }
        }

        QHash<QString, QString> colMap;
        auto &previousColumns = previousColumnMaps[&obj];
        QVector<QPair<int, QString>> pkPairs;
        for (int i = 0; i < tp.targetDefinition.columns.size(); ++i) {
            auto &col = tp.targetDefinition.columns[i];
            QString srcColName = col.originalName.trimmed().isEmpty() ? col.name : col.originalName.trimmed();
            if (i < tp.columnMappings.size()) {
                auto &cm = tp.columnMappings[i];
                if (cm.columnName.trimmed().isEmpty())
                    cm.columnName = srcColName;
                else
                    srcColName = cm.columnName.trimmed();
            }

            QString baseCol = srcColName;
            if (i < tp.columnMappings.size() && !tp.columnMappings[i].targetColumnName.trimmed().isEmpty() &&
                tp.columnMappings[i].targetColumnName.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = tp.columnMappings[i].targetColumnName.trimmed();
            } else if (col.name.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = col.name;
            }

            const QString nextColName = transformIdentifierCase(baseCol, casePolicy, target.driver);
            colMap.insert(keyFor(srcColName), nextColName);
            colMap.insert(keyFor(col.name), nextColName);
            previousColumns.insert(keyFor(col.name), nextColName);
            col.name = nextColName;
            if (i < tp.columnMappings.size())
                tp.columnMappings[i].targetColumnName = nextColName;
            if (col.primaryKey > 0)
                pkPairs.append({col.primaryKey, nextColName});
        }
        std::stable_sort(pkPairs.begin(), pkPairs.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        obj.primaryKeyColumns.clear();
        for (const auto &p : pkPairs)
            obj.primaryKeyColumns.append(p.second);
        obj.hasPrimaryKey = !obj.primaryKeyColumns.isEmpty();

        tableNameMap.insert(keyFor(obj.name), obj.targetName);
        tableNameMap.insert(keyFor(obj.targetName), obj.targetName);
        tableColMaps.insert(keyFor(obj.name), colMap);
        tableColMaps.insert(keyFor(obj.targetName), std::move(colMap));
    }

    // Pass 2: Update table objects (indexes/constraints/FKs), regenerate DDLs/splitDdl/previews, and rewrite non-table DDLs.
    for (auto &obj : plan.objects) {
        QStringList objQuals = srcQuals;
        if (!obj.schema.trimmed().isEmpty() && !objQuals.contains(obj.schema.trimmed()))
            objQuals.append(obj.schema.trimmed());

        if (obj.kind == MigrationObjectKind::Table) {
            auto &tp = obj.tablePlan;
            const QHash<QString, QString> ownColMap = tableColMaps.value(keyFor(obj.name));

            for (auto &col : tp.targetDefinition.columns) {
                if (!col.defaultExpression.trimmed().isEmpty()) {
                    DefaultExprIR defIr = parseDefaultExprToIr(col.defaultExpression, target.driver);
                    if (defIr.kind == DefaultExprKind::RawExpression && source.driver != target.driver &&
                        !obj.manuallyEdited) {
                        defIr = parseDefaultExprToIr(col.defaultExpression, source.driver);
                    }
                    if (defIr.kind == DefaultExprKind::SequenceNextVal) {
                        if (!effTargetSchema.trimmed().isEmpty())
                            defIr.sequenceSchema = effTargetSchema.trimmed();
                        defIr.sequenceName = transformIdentifierCase(defIr.sequenceName, casePolicy, target.driver);
                        col.defaultExpression = renderDefaultExprFromIr(defIr, target.driver);
                    } else if (!obj.manuallyEdited && source.driver != target.driver &&
                               defIr.kind != DefaultExprKind::RawExpression) {
                        col.defaultExpression = renderDefaultExprFromIr(
                            defIr, target.driver, obj.name + QLatin1Char('.') + col.name, &obj.conversionNotes);
                    } else {
                        col.defaultExpression = rewriteSchemaAndDatabaseReferences(
                            col.defaultExpression, objQuals, effTargetSchema,
                            source.driver, target.driver, caseSensitiveMatching);
                    }
                }
            }

            for (auto &tobj : tp.targetDefinition.objects) {
                if (!tobj.name.trimmed().isEmpty())
                    tobj.name = transformIdentifierCase(tobj.name, casePolicy, target.driver);

                auto mappedColumn = [&](const QString &c) {
                    const QString ck = keyFor(c);
                    return ownColMap.contains(ck) ? ownColMap.value(ck)
                                                  : transformIdentifierCase(c, casePolicy, target.driver);
                };
                for (QString &c : tobj.columns) {
                    c = mappedColumn(c);
                }

                if (tobj.kind == TableObjectKind::Index && tobj.migrationIssue.isEmpty()) {
                    auto keys = parseIndexKeysToIr(tobj, target.driver);
                    if (!keys && source.driver != target.driver)
                        keys = parseIndexKeysToIr(tobj, source.driver);
                    if (keys) {
                        const auto &previous = previousColumnMaps[&obj];
                        for (auto &key : *keys) {
                            // The current definition may already use previously mapped target names.
                            const auto name = previous.constFind(keyFor(key.column));
                            key.column = name == previous.constEnd() ? mappedColumn(key.column) : *name;
                        }
                    }
                    if (!tobj.constraint && source.driver != target.driver) {
                        tobj.migrationIssue = unsupportedIndexMigration(tobj, keys, tp.targetDefinition.columns);
                        if (tobj.migrationIssue.isEmpty())
                            tobj.method.clear();
                    }
                    if (keys && tobj.migrationIssue.isEmpty()) {
                        tobj.columns.clear();
                        for (const auto &key : *keys)
                            tobj.columns.append(key.column);
                        tobj.expression = renderIndexKeysFromIr(*keys, target.driver);
                    }
                }

                if (tobj.kind == TableObjectKind::ForeignKey) {
                    const QString rawRefTable = tobj.referenceTable.trimmed();
                    if (!rawRefTable.isEmpty()) {
                        const QString refKey = keyFor(rawRefTable);
                        const QString nextRefTable = tableNameMap.contains(refKey)
                                                         ? tableNameMap.value(refKey)
                                                         : transformIdentifierCase(rawRefTable, casePolicy, target.driver);
                        const QHash<QString, QString> refColMap = tableColMaps.value(refKey);
                        for (QString &rc : tobj.referenceColumns) {
                            const QString rck = keyFor(rc);
                            rc = refColMap.contains(rck)
                                     ? refColMap.value(rck)
                                     : transformIdentifierCase(rc, casePolicy, target.driver);
                        }
                        tobj.referenceTable = nextRefTable;
                    }
                    normalizeForeignKeyReferenceTarget(tobj, target.driver, effTargetSchema,
                                                       scopedDst.database, objQuals, cs);
                }
            }

            if (!tp.targetDefinition.columns.isEmpty()) {
                try {
                    tp.createTableDdl = createTableSql(scopedDst, tp.targetDefinition);
                } catch (const std::exception &) {
                }

                obj.splitDdl = buildSplitTableDdl(scopedDst, tp.targetDefinition);
                rewriteSplitDdlQualifiers(obj.splitDdl, objQuals, effTargetSchema,
                                          source.driver, target.driver, caseSensitiveMatching);
                populateTableSubObjects(source, target, obj, objQuals, plan.targetSchema, caseSensitiveMatching, nullptr);

                if (!obj.manuallyEdited) {
                    QString fullTargetDdl = tp.createTableDdl;
                    try {
                        auto renderable = tp.targetDefinition;
                        renderable.objects.erase(std::remove_if(renderable.objects.begin(), renderable.objects.end(),
                            [](const auto &item) { return !item.migrationIssue.isEmpty(); }), renderable.objects.end());
                        const QStringList extraCreates = tableObjectCreates(scopedDst, {}, renderable);
                        if (!extraCreates.isEmpty())
                            fullTargetDdl += QStringLiteral(";\n") + extraCreates.join(QStringLiteral(";\n"));
                    } catch (const std::exception &) {
                    }
                    if (!fullTargetDdl.trimmed().isEmpty()) {
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            fullTargetDdl.trimmed(), objQuals, effTargetSchema,
                            source.driver, target.driver, caseSensitiveMatching);
                    } else {
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            obj.convertedDdl, objQuals, effTargetSchema,
                            source.driver, target.driver, caseSensitiveMatching);
                        obj.convertedDdl = rewriteObjectNameInDdl(
                            obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
                    }
                }
            } else {
                rewriteSplitDdlQualifiers(obj.splitDdl, objQuals, effTargetSchema,
                                          source.driver, target.driver, caseSensitiveMatching);
                if (!obj.manuallyEdited) {
                    obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                        obj.convertedDdl, objQuals, effTargetSchema,
                        source.driver, target.driver, caseSensitiveMatching);
                    obj.convertedDdl = rewriteObjectNameInDdl(
                        obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
                }
            }

            const auto preview = buildTableDataSqlPreview(source, scopedDst, obj, plan.dataConflict);
            obj.previewSelectSql = preview.first;
            obj.previewInsertSql = preview.second;
        } else if (!obj.manuallyEdited) {
            if ((source.driver != target.driver || obj.convertedDdl.trimmed().isEmpty()) &&
                !obj.sourceDdl.trimmed().isEmpty()) {
                obj.convertedDdl = convertObjectDdl(obj.sourceDdl, obj.kind, source.driver, target.driver,
                                                    obj.conversionNotes, obj.conversionStatus);
            }
            obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                obj.convertedDdl, objQuals, effTargetSchema,
                source.driver, target.driver, caseSensitiveMatching);
            if (obj.targetName.compare(obj.name, Qt::CaseSensitive) != 0) {
                obj.convertedDdl = rewriteObjectNameInDdl(
                    obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
            }
            if (target.driver == K::Dameng && source.driver != target.driver)
                obj.convertedDdl = foldDamengDdlIdentifiers(obj.convertedDdl, effTargetSchema, casePolicy);
        }
    }
}

QString extractMigrationErrorCode(const QString &rawError) {
    if (rawError.trimmed().isEmpty())
        return {};

    static const QRegularExpression oraRx(QStringLiteral("\\b((?:ORA|PLS|DM)-\\d{4,5})\\b"),
                                          QRegularExpression::CaseInsensitiveOption);
    if (const auto m = oraRx.match(rawError); m.hasMatch())
        return m.captured(1).toUpper();

    static const QRegularExpression sqliteRx(
        QStringLiteral("\\b(SQLITE_(?:ERROR|CONSTRAINT|BUSY|LOCKED|READONLY|PERM|AUTH|MISMATCH|TOOBIG|RANGE|CORRUPT|NOMEM|IOERR)(?:_[A-Z0-9]+)?)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqliteRx.match(rawError); m.hasMatch())
        return m.captured(1).toUpper();

    static const QRegularExpression sqlStateRx(
        QStringLiteral("\\bSQLSTATE\\s*[:=\\[]?\\s*([0-9A-Z]{5})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqlStateRx.match(rawError); m.hasMatch())
        return m.captured(1).toUpper();

    static const QRegularExpression mysqlRx(
        QStringLiteral("\\b(?:ERROR|Errno|MySQL\\s+error)\\s*[:#]?\\s*(\\d{4,5})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = mysqlRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression mssqlRx(
        QStringLiteral("\\b(?:Msg|Message)\\s+(\\d{1,6})\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = mssqlRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression dmBracketRx(QStringLiteral("\\[(-\\d{4,5})\\]"));
    if (const auto m = dmBracketRx.match(rawError); m.hasMatch())
        return m.captured(1);

    static const QRegularExpression codeParenRx(QStringLiteral("\\(code\\s+(\\d+)\\)"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (const auto m = codeParenRx.match(rawError); m.hasMatch())
        return m.captured(1);

    return {};
}

MigrationErrorCategory classifyMigrationError(const QString &rawError) {
    const QString code = extractMigrationErrorCode(rawError);
    const QString lower = rawError.toLower();

    // Unique / Primary Key Conflict
    if (code == QLatin1String("23505") || code == QLatin1String("ORA-00001") ||
        code == QLatin1String("1062") || code == QLatin1String("1586") ||
        code == QLatin1String("2627") || code == QLatin1String("2601") ||
        code.startsWith(QLatin1String("SQLITE_CONSTRAINT_UNIQUE")) ||
        code.startsWith(QLatin1String("SQLITE_CONSTRAINT_PRIMARYKEY")) ||
        lower.contains(QStringLiteral("duplicate entry")) ||
        lower.contains(QStringLiteral("duplicate key")) ||
        lower.contains(QStringLiteral("unique constraint")) ||
        lower.contains(QStringLiteral("violates unique")) ||
        lower.contains(QStringLiteral("primary key constraint")) ||
        (lower.contains(QStringLiteral("unique")) && lower.contains(QStringLiteral("failed")))) {
        return MigrationErrorCategory::UniqueOrPkConflict;
    }

    // Timeout / Lock wait
    if (code == QLatin1String("57014") || code == QLatin1String("55P03") || code == QLatin1String("40P01") ||
        code == QLatin1String("1205") || code == QLatin1String("1213") ||
        code == QLatin1String("ORA-01013") || code == QLatin1String("ORA-00054") || code == QLatin1String("ORA-00060") ||
        code == QLatin1String("SQLITE_BUSY") || code == QLatin1String("SQLITE_LOCKED") || code == QLatin1String("1222") ||
        lower.contains(QStringLiteral("timeout")) || lower.contains(QStringLiteral("timed out")) ||
        lower.contains(QStringLiteral("lock wait")) || lower.contains(QStringLiteral("deadlock")) ||
        lower.contains(QStringLiteral("database is locked")) ||
        lower.contains(QStringLiteral("canceling statement")) ||
        lower.contains(QStringLiteral("超时")) || lower.contains(QStringLiteral("锁等待"))) {
        return MigrationErrorCategory::Timeout;
    }

    // Permission
    if (code == QLatin1String("42501") || code == QLatin1String("1044") || code == QLatin1String("1045") ||
        code == QLatin1String("1142") || code == QLatin1String("1143") || code == QLatin1String("1227") ||
        code == QLatin1String("ORA-01031") || code == QLatin1String("ORA-01950") ||
        code == QLatin1String("229") || code == QLatin1String("230") || code == QLatin1String("262") ||
        code == QLatin1String("SQLITE_PERM") || code == QLatin1String("SQLITE_AUTH") || code == QLatin1String("SQLITE_READONLY") ||
        lower.contains(QStringLiteral("permission denied")) ||
        lower.contains(QStringLiteral("access denied")) ||
        lower.contains(QStringLiteral("insufficient privileges")) ||
        lower.contains(QStringLiteral("not authorized")) ||
        lower.contains(QStringLiteral("read-only")) ||
        lower.contains(QStringLiteral("readonly")) ||
        lower.contains(QStringLiteral("权限")) || lower.contains(QStringLiteral("只读"))) {
        return MigrationErrorCategory::Permission;
    }

    // Missing Dependency
    if (code == QLatin1String("42P01") || code == QLatin1String("42704") || code == QLatin1String("42883") ||
        code == QLatin1String("3F000") || code == QLatin1String("1146") || code == QLatin1String("1305") ||
        code == QLatin1String("ORA-00942") || code == QLatin1String("ORA-02289") || code == QLatin1String("ORA-04043") ||
        code == QLatin1String("208") || code == QLatin1String("2812") || code == QLatin1String("3701") ||
        lower.contains(QStringLiteral("does not exist")) || lower.contains(QStringLiteral("doesn't exist")) ||
        lower.contains(QStringLiteral("no such table")) || lower.contains(QStringLiteral("no such view")) ||
        lower.contains(QStringLiteral("no such function")) || lower.contains(QStringLiteral("unknown table")) ||
        lower.contains(QStringLiteral("unknown database")) || lower.contains(QStringLiteral("unknown schema")) ||
        lower.contains(QStringLiteral("table or view does not exist")) ||
        lower.contains(QStringLiteral("undefined table")) || lower.contains(QStringLiteral("invalid object name")) ||
        lower.contains(QStringLiteral("foreign key constraint")) || lower.contains(QStringLiteral("referenced table")) ||
        lower.contains(QStringLiteral("不存在"))) {
        return MigrationErrorCategory::MissingDependency;
    }

    // Charset / Encoding
    if (code == QLatin1String("22021") || code == QLatin1String("22P05") || code == QLatin1String("1366") ||
        code == QLatin1String("1267") || code == QLatin1String("1273") || code == QLatin1String("1115") ||
        code == QLatin1String("ORA-01401") || code == QLatin1String("ORA-12899") || code == QLatin1String("ORA-29275") ||
        code == QLatin1String("3850") ||
        lower.contains(QStringLiteral("charset")) || lower.contains(QStringLiteral("character set")) ||
        lower.contains(QStringLiteral("incorrect string value")) ||
        lower.contains(QStringLiteral("invalid byte sequence")) ||
        lower.contains(QStringLiteral("untranslatable character")) ||
        lower.contains(QStringLiteral("illegal mix of collations")) ||
        lower.contains(QStringLiteral("unknown collation")) ||
        lower.contains(QStringLiteral("字符集")) || lower.contains(QStringLiteral("编码"))) {
        return MigrationErrorCategory::Charset;
    }

    // DataType Incompatible / Truncation
    if (code == QLatin1String("42804") || code == QLatin1String("22P02") || code == QLatin1String("22001") ||
        code == QLatin1String("22003") || code == QLatin1String("22007") || code == QLatin1String("22008") ||
        code == QLatin1String("42703") || code == QLatin1String("1264") || code == QLatin1String("1265") ||
        code == QLatin1String("1292") || code == QLatin1String("1406") ||
        code == QLatin1String("ORA-01438") || code == QLatin1String("ORA-01722") ||
        code == QLatin1String("ORA-01843") || code == QLatin1String("ORA-01861") || code == QLatin1String("ORA-00902") ||
        code == QLatin1String("8115") || code == QLatin1String("8152") || code == QLatin1String("245") ||
        code == QLatin1String("241") || code == QLatin1String("SQLITE_MISMATCH") ||
        lower.contains(QStringLiteral("data too long")) || lower.contains(QStringLiteral("value too long")) ||
        lower.contains(QStringLiteral("out of range")) || lower.contains(QStringLiteral("datatype mismatch")) ||
        lower.contains(QStringLiteral("type mismatch")) || lower.contains(QStringLiteral("invalid input syntax")) ||
        lower.contains(QStringLiteral("cannot cast")) || lower.contains(QStringLiteral("cannot be cast")) ||
        lower.contains(QStringLiteral("incompatible")) || lower.contains(QStringLiteral("conversion failed")) ||
        lower.contains(QStringLiteral("invalid data type")) || lower.contains(QStringLiteral("unknown data type")) ||
        lower.contains(QStringLiteral("类型不兼容"))) {
        return MigrationErrorCategory::DataTypeIncompatible;
    }

    // Syntax
    if (code == QLatin1String("42601") || code == QLatin1String("1064") ||
        code == QLatin1String("ORA-00900") || code == QLatin1String("ORA-00904") ||
        code == QLatin1String("ORA-00905") || code == QLatin1String("ORA-00907") ||
        code == QLatin1String("ORA-00933") || code == QLatin1String("ORA-00936") ||
        code == QLatin1String("102") || code == QLatin1String("156") ||
        lower.contains(QStringLiteral("syntax error")) || lower.contains(QStringLiteral("parse error")) ||
        lower.contains(QStringLiteral("error in your sql syntax")) ||
        lower.contains(QStringLiteral("near \"")) || lower.contains(QStringLiteral("unexpected token")) ||
        lower.contains(QStringLiteral("missing keyword")) ||
        lower.contains(QStringLiteral("command not properly ended")) ||
        lower.contains(QStringLiteral("unrecognized token")) || lower.contains(QStringLiteral("语法错误")) ||
        lower.contains(QStringLiteral("语法分析出错")) ||
        lower.contains(QStringLiteral("无法解析的成员访问表达式")) ||
        lower.contains(QStringLiteral("default约束表达式无效"))) {
        return MigrationErrorCategory::Syntax;
    }

    return MigrationErrorCategory::Other;
}

QString convertObjectDdl(const QString &sourceDdl, MigrationObjectKind kind,
                         DatabaseKind sourceKind, DatabaseKind targetKind,
                         QStringList &notes, DdlConversionStatus &status) {
    notes.clear();
    status = DdlConversionStatus::AutoSuccess;

    const QString trimmed = sourceDdl.trimmed();
    if (trimmed.isEmpty()) {
        notes << QStringLiteral("源对象 DDL 为空，无法自动转换");
        status = DdlConversionStatus::ManualRequired;
        return {};
    }

    if (sourceKind == targetKind && sourceKind != K::Unknown)
        return trimmed;

    // 1. Structured metadata objects route through canonical M + N IR directly.
    if (kind == MigrationObjectKind::Sequence) {
        const SequenceSpecIR seqIr = parseSequenceDdlToIr(trimmed, sourceKind);
        if (seqIr.parsed) {
            const QString rendered = renderSequenceIr(seqIr, targetKind, notes, status);
            if (!rendered.trimmed().isEmpty())
                return rendered;
        }
    }
    if (kind == MigrationObjectKind::Type) {
        const CustomTypeSpecIR typeIr = parseCustomTypeDdlToIr(trimmed, sourceKind);
        if (typeIr.parsed) {
            const QString rendered = renderCustomTypeIr(typeIr, targetKind, notes, status);
            if (!rendered.trimmed().isEmpty())
                return rendered;
        }
    }

    if (kind == MigrationObjectKind::Trigger) {
        const auto ir = parseTriggerHeaderToIr(trimmed, sourceKind);
        if (ir.parsed)
            return renderTriggerFromIr(ir, targetKind, notes, status);
    }
    if (kind == MigrationObjectKind::Procedure || kind == MigrationObjectKind::Function) {
        const auto ir = parseRoutineHeaderToIr(trimmed, sourceKind, kind == MigrationObjectKind::Function);
        if (ir.parsed)
            return renderRoutineFromIr(ir, targetKind, notes, status);
    }

    // Convert query and table DDL through the SQL compiler IR.
    QString candidate = trimmed;
    QString compilerFailure;
    bool compilerSucceeded = false;
    const auto srcDialect = compilerDialectFor(sourceKind);
    const auto dstDialect = compilerDialectFor(targetKind);
    if (srcDialect && dstDialect && kind != MigrationObjectKind::Package && kind != MigrationObjectKind::DbLink) {
        auto tryCompiler = [&](const QString &input, sql::compiler::SqlExtension targetExtension,
                               bool viewQuery = false) -> bool {
            try {
                sql::compiler::ConversionOptions opts;
                if (const auto sp = compilerProfileFor(sourceKind))
                    opts.language.extension = sp->extension;
                sql::compiler::LanguageOptions tl;
                tl.extension = targetExtension;
                opts.targetLanguage = tl;
                opts.allowDamengReadOnlyQuery = viewQuery;
                opts.maxModelBytes = 0;
                const auto conv = sql::compiler::convertSql(*srcDialect, *dstDialect, input.toStdString(), opts);
                if (conv.ok() && !conv.sql.empty()) {
                    candidate = QString::fromStdString(conv.sql).trimmed();
                    for (const auto &n : conv.notes) {
                        if (notes.size() < 20)
                            addUniqueNote(notes, QString::fromStdString(n));
                    }
                    if (!conv.notes.empty())
                        escalateStatus(status, DdlConversionStatus::Warning);
                    if (!conv.changes.empty() && notes.isEmpty()) {
                        addUniqueNote(notes, QStringLiteral("统一 SQL 编译器 IR 已完成 %1 处跨方言语法转换").arg(conv.changes.size()));
                    }
                    return true;
                }
                if (!conv.diagnostics.empty()) {
                    const auto &diagnostic = conv.diagnostics.front();
                    compilerFailure = QString::fromStdString(diagnostic.message);
                }
            } catch (const std::exception &e) {
                compilerFailure = QString::fromUtf8(e.what());
            }
            return false;
        };

        const auto dstExt = compilerExtensionFor(targetKind);
        auto convertThroughCompilerIr = [&](const QString &input, bool viewQuery = false) {
            return tryCompiler(input, dstExt, viewQuery) ||
                   (dstExt != sql::compiler::SqlExtension::None &&
                    !(viewQuery && dstExt == sql::compiler::SqlExtension::Dameng) &&
                    tryCompiler(input, sql::compiler::SqlExtension::None, viewQuery));
        };
        compilerSucceeded = convertThroughCompilerIr(trimmed);
        if (!compilerSucceeded && kind == MigrationObjectKind::View) {
            const auto view = parseViewDdlToIr(trimmed, sourceKind);
            if (!view.name.isEmpty()) {
                bool queryOk = convertThroughCompilerIr(view.query, true);
                if (!queryOk) {
                    const QString normalizedQuery = lowerPortableQueryFunctionsForCompilerIr(
                        view.query, sourceKind, targetKind, notes, status);
                    if (!normalizedQuery.isEmpty() && normalizedQuery != view.query.trimmed())
                        queryOk = convertThroughCompilerIr(normalizedQuery, true);
                }
                if (queryOk) {
                    candidate = renderViewFromIr(view, candidate, targetKind);
                    compilerSucceeded = !candidate.isEmpty();
                    if (view.schemaBound) {
                        addUniqueNote(notes, QStringLiteral("视图迁移后需核验源库的 SCHEMABINDING 依赖限制"));
                        escalateStatus(status, DdlConversionStatus::Warning);
                    }
                }
            }
        }
    }

    if (compilerSucceeded)
        return candidate;

    if (compilerFailure.isEmpty())
        addUniqueNote(notes, QStringLiteral("源对象无法完整表示为迁移 IR，请核验目标 DDL 后再执行"));
    else
        addUniqueNote(notes, QStringLiteral("SQL 编译器无法生成目标定义：%1").arg(compilerFailure));
    escalateStatus(status, DdlConversionStatus::ManualRequired);
    return {};
}

QString applyColumnLengthPolicyImpl(const QString &mappedType, DatabaseKind targetKind,
                                    const ColumnLengthPolicy &policy,
                                    const QString &tableColKey,
                                    QString *adjustmentNote,
                                    bool caseSensitive) {
    if (adjustmentNote)
        adjustmentNote->clear();

    const QString trimmed = mappedType.simplified();
    if (trimmed.isEmpty())
        return mappedType;

    // 1. Narrow integer / unsigned / NUMBER widening when enabled.
    if (policy.widenUnsignedAndNumber) {
        static const QRegularExpression intNumRx(
            QStringLiteral("^(TINYINT|SMALLINT|MEDIUMINT|INT|INTEGER|NUMBER)(?:\\s*\\(\\s*(\\d+)(?:\\s*,\\s*(\\d+))?\\s*\\))?(\\s+UNSIGNED)?$"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto im = intNumRx.match(trimmed); im.hasMatch()) {
            const QString base = im.captured(1).toUpper();
            const bool hasPrecision = !im.captured(2).isEmpty();
            const int prec = hasPrecision ? im.captured(2).toInt() : -1;
            const bool hasScale = !im.captured(3).isEmpty();
            const int scale = hasScale ? im.captured(3).toInt() : 0;
            const bool hasUnsigned = !im.captured(4).trimmed().isEmpty();

            QString widened;
            if (base == QLatin1String("TINYINT")) {
                if (!(hasPrecision && prec == 1 && !hasUnsigned))
                    widened = QStringLiteral("SMALLINT");
            } else if (base == QLatin1String("SMALLINT") || base == QLatin1String("MEDIUMINT")) {
                widened = QStringLiteral("INTEGER");
            } else if (base == QLatin1String("INT") || base == QLatin1String("INTEGER")) {
                if (hasUnsigned || !isSqliteFamily(targetKind))
                    widened = QStringLiteral("BIGINT");
            } else if (base == QLatin1String("NUMBER") && hasPrecision && (!hasScale || scale == 0)) {
                if (prec > 0 && prec <= 4)
                    widened = QStringLiteral("NUMBER(5)");
                else if (prec > 4 && prec <= 9)
                    widened = QStringLiteral("NUMBER(10)");
                else if (prec >= 10 && prec <= 18)
                    widened = QStringLiteral("NUMBER(19)");
            }

            if (!widened.isEmpty() && widened.compare(trimmed, Qt::CaseInsensitive) != 0) {
                if (adjustmentNote) {
                    *adjustmentNote = QStringLiteral("数值类型放宽：%1 -> %2").arg(trimmed, widened);
                }
                return widened;
            }
        }
    }

    // 2. Character / binary length policy and per-column overrides.
    const std::optional<int> overrideLen = findColumnLengthOverride(policy, tableColKey, caseSensitive);

    static const QRegularExpression strLenRx(
        QStringLiteral("^(VARCHAR2|NVARCHAR2|VARCHAR|NVARCHAR|CHAR|NCHAR|VARBINARY)(?:\\s*\\(\\s*(\\d+)(?:\\s+(CHAR|BYTE))?\\s*\\))?$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto sm = strLenRx.match(trimmed);
    if (!sm.hasMatch()) {
        if (overrideLen.has_value()) {
            const QString upper = trimmed.toUpper();
            if ((upper == QLatin1String("TEXT") || upper == QLatin1String("CLOB") ||
                 upper == QLatin1String("LONGTEXT") || upper == QLatin1String("NVARCHAR(MAX)")) &&
                !isSqliteFamily(targetKind)) {
                const int hardCap = engineMaxInlineVarchar(targetKind, upper.startsWith(QLatin1Char('N')));
                if (*overrideLen <= hardCap) {
                    const QString baseKw = (isOracleFamily(targetKind) || targetKind == K::Dameng)
                                               ? QStringLiteral("VARCHAR2")
                                               : QStringLiteral("VARCHAR");
                    const QString res = QStringLiteral("%1(%2)").arg(baseKw).arg(*overrideLen);
                    if (adjustmentNote)
                        *adjustmentNote = QStringLiteral("指定列长度覆盖：%1 -> %2").arg(trimmed, res);
                    return res;
                }
            }
        }
        return trimmed;
    }

    const QString baseUpper = sm.captured(1).toUpper();
    const bool hasLen = !sm.captured(2).isEmpty();
    const int origLen = hasLen ? sm.captured(2).toInt() : 0;
    const QString unitSuffix = sm.captured(3).toUpper();

    const bool isBinary = (baseUpper == QLatin1String("VARBINARY"));
    const bool isCharFixed = (baseUpper == QLatin1String("CHAR") || baseUpper == QLatin1String("NCHAR"));
    const bool isNational = baseUpper.startsWith(QLatin1Char('N'));

    QString targetBase = baseUpper;
    if (isCharFixed && policy.widenCharToVarchar) {
        if (isOracleFamily(targetKind) || targetKind == K::Dameng)
            targetBase = isNational ? QStringLiteral("NVARCHAR2") : QStringLiteral("VARCHAR2");
        else if (isPostgresFamily(targetKind))
            targetBase = QStringLiteral("VARCHAR");
        else
            targetBase = isNational ? QStringLiteral("NVARCHAR") : QStringLiteral("VARCHAR");
    }

    const int hardCap = engineMaxInlineVarchar(targetKind, isNational);
    QString result = trimmed;

    if (overrideLen.has_value()) {
        int newLen = *overrideLen;
        if (!isBinary && policy.promoteOverLimitToText && newLen > hardCap) {
            result = targetLargeTextType(targetKind);
        } else {
            if (!isBinary && newLen > hardCap)
                newLen = hardCap;
            const QString suffix = (!unitSuffix.isEmpty() && (isOracleFamily(targetKind) || targetKind == K::Dameng))
                                       ? (QStringLiteral(" ") + unitSuffix)
                                       : QString{};
            result = QStringLiteral("%1(%2%3)").arg(targetBase).arg(newLen).arg(suffix);
        }
    } else if (hasLen && origLen > 0) {
        const double mult = qMax(0.1, policy.charLengthMultiplier);
        const int scaled = static_cast<int>(std::ceil(static_cast<double>(origLen) * mult));
        int expanded = qMax(policy.minVarcharLength, scaled);
        const int policyLimit = (policy.maxVarcharBeforeText > 0)
                                    ? qMin(policy.maxVarcharBeforeText, hardCap)
                                    : hardCap;
        if (!isBinary && policy.promoteOverLimitToText && expanded > policyLimit) {
            result = targetLargeTextType(targetKind);
        } else {
            if (!isBinary && expanded > hardCap)
                expanded = hardCap;
            const QString suffix = (!unitSuffix.isEmpty() && (isOracleFamily(targetKind) || targetKind == K::Dameng))
                                       ? (QStringLiteral(" ") + unitSuffix)
                                       : QString{};
            result = QStringLiteral("%1(%2%3)").arg(targetBase).arg(expanded).arg(suffix);
        }
    } else {
        if (policy.minVarcharLength > 0 && !isCharFixed) {
            const int policyLimit = (policy.maxVarcharBeforeText > 0)
                                        ? qMin(policy.maxVarcharBeforeText, hardCap)
                                        : hardCap;
            if (!isBinary && policy.promoteOverLimitToText && policy.minVarcharLength > policyLimit)
                result = targetLargeTextType(targetKind);
            else
                result = QStringLiteral("%1(%2)").arg(targetBase).arg(qMin(policy.minVarcharLength, hardCap));
        } else if (isCharFixed && policy.widenCharToVarchar) {
            result = targetBase;
        }
    }

    if (adjustmentNote && result.compare(trimmed, Qt::CaseInsensitive) != 0) {
        if (overrideLen.has_value())
            *adjustmentNote = QStringLiteral("指定列长度覆盖：%1 -> %2").arg(trimmed, result);
        else
            *adjustmentNote = QStringLiteral("列长度策略调整：%1 -> %2").arg(trimmed, result);
    }
    return result;
}

QString applyColumnLengthPolicy(const QString &mappedType, DatabaseKind targetKind,
                                const ColumnLengthPolicy &policy,
                                const QString &tableColKey,
                                QString *adjustmentNote) {
    return applyColumnLengthPolicyImpl(mappedType, targetKind, policy, tableColKey, adjustmentNote, false);
}

TableSplitDdl buildSplitTableDdl(const ConnectionProfile &target, const TableDefinition &def) {
    TableSplitDdl split;
    TableDefinition workDef = def;
    if (workDef.node.object.isEmpty() && !workDef.node.name.isEmpty())
        workDef.node.object = workDef.node.name;
    if (workDef.node.name.isEmpty() && !workDef.node.object.isEmpty())
        workDef.node.name = workDef.node.object;
    workDef.node.kind = QStringLiteral("table");

    const K k = target.driver;
    const bool inlineConstraintsOnly = isSqliteFamily(k) || k == K::DuckDb;

    for (auto &obj : workDef.objects) {
        if (obj.kind == TableObjectKind::ForeignKey) {
            if (isSqliteFamily(k)) {
                obj.referenceSchema.clear();
                obj.referenceDatabase.clear();
            } else if (isMySqlFamily(k)) {
                if (obj.referenceSchema.trimmed().isEmpty()) {
                    obj.referenceSchema = !obj.referenceDatabase.trimmed().isEmpty()
                                              ? obj.referenceDatabase.trimmed()
                                              : workDef.node.database;
                }
            } else {
                if (obj.referenceSchema.trimmed().isEmpty() && !workDef.node.schema.trimmed().isEmpty())
                    obj.referenceSchema = workDef.node.schema;
            }
        }
    }

    // 1. Build S4-a baseTableSql
    TableDefinition baseDef = workDef;
    baseDef.exists = false;
    if (inlineConstraintsOnly) {
        QVector<TableObject> keptInline;
        keptInline.reserve(workDef.objects.size());
        for (const auto &obj : workDef.objects) {
            if (obj.kind == TableObjectKind::ForeignKey || obj.kind == TableObjectKind::Check || obj.constraint)
                keptInline.push_back(obj);
        }
        baseDef.objects = std::move(keptInline);
        try {
            split.baseTableSql = createTableSql(target, baseDef).trimmed();
        } catch (const std::exception &) {
        }
    } else {
        baseDef.objects.clear();
        baseDef.primaryKeyName.clear();
        for (auto &col : baseDef.columns) {
            if (col.primaryKey > 0) {
                col.nullable = false;
                col.primaryKey = 0;
            }
        }
        try {
            split.baseTableSql = createTableSql(target, baseDef).trimmed();
        } catch (const std::exception &) {
        }

        // 2. Build S4-b primaryKeySql
        QVector<QPair<int, QString>> pkPairs;
        for (const auto &col : workDef.columns) {
            if (col.primaryKey > 0)
                pkPairs.append({col.primaryKey, col.name});
        }
        std::stable_sort(pkPairs.begin(), pkPairs.end(),
                         [](const auto &a, const auto &b) { return a.first < b.first; });
        if (!pkPairs.isEmpty()) {
            QStringList pkCols;
            pkCols.reserve(pkPairs.size());
            for (const auto &p : pkPairs)
                pkCols.append(p.second);
            const QString qualTable = tableQualifiedName(target, workDef.node);
            const QString pkName = !workDef.primaryKeyName.trimmed().isEmpty()
                                       ? workDef.primaryKeyName.trimmed()
                                       : QStringLiteral("pk_%1").arg(workDef.node.object);
            split.primaryKeySql = QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 PRIMARY KEY (%3)")
                                      .arg(qualTable,
                                           quoteIdentifier(pkName, k),
                                           formatIdentifierList(pkCols, k));
        }
    }

    // 3. Build S6 indexes, CHECK/UNIQUE constraints, and FOREIGN KEYs
    TableDefinition existingStub = workDef;
    existingStub.exists = true;
    existingStub.objects.clear();

    for (const auto &rawObj : workDef.objects) {
        if (!rawObj.migrationIssue.isEmpty())
            continue;
        TableObject obj = rawObj;
        obj.originalName.clear();
        if (obj.kind == TableObjectKind::Trigger)
            continue;

        if (obj.kind == TableObjectKind::Index && !obj.constraint) {
            if (obj.expression.trimmed().isEmpty() && !obj.columns.isEmpty())
                obj.expression = formatIdentifierList(obj.columns, k);
            QStringList stmts;
            try {
                TableDefinition singleDef = existingStub;
                singleDef.objects = {obj};
                stmts = tableObjectCreates(target, existingStub, singleDef);
            } catch (const std::exception &) {
                // The sub-object plan records the failure from the native index renderer.
            }
            for (const QString &s : stmts) {
                if (!s.trimmed().isEmpty()) {
                    if (obj.unique)
                        split.uniqueIndexSqls.append(s.trimmed());
                    else
                        split.normalIndexSqls.append(s.trimmed());
                }
            }
        } else if (!inlineConstraintsOnly) {
            if (obj.kind == TableObjectKind::Index && obj.constraint &&
                obj.expression.trimmed().isEmpty() && !obj.columns.isEmpty()) {
                obj.expression = formatIdentifierList(obj.columns, k);
            }
            QStringList stmts;
            try {
                TableDefinition singleDef = existingStub;
                singleDef.objects = {obj};
                stmts = tableObjectCreates(target, existingStub, singleDef);
            } catch (const std::exception &) {
                const QString fb = fallbackSplitObjectSql(target, workDef, obj);
                if (!fb.isEmpty())
                    stmts.append(fb);
            }
            for (const QString &s : stmts) {
                if (s.trimmed().isEmpty())
                    continue;
                if (obj.kind == TableObjectKind::ForeignKey)
                    split.foreignKeySqls.append(s.trimmed());
                else
                    split.constraintSqls.append(s.trimmed());
            }
        }
    }

    return split;
}

void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt = nullptr) {
    if (tableObj.kind != MigrationObjectKind::Table)
        return;

    struct PreservedSubState {
        bool selected = true;
        bool manuallyEdited = false;
        QString editedDdl;
        QString sourceDdl;
    };
    QHash<QString, PreservedSubState> prevByKey;
    for (const auto &oldSub : tableObj.subObjects) {
        PreservedSubState ps;
        ps.selected = oldSub.selected;
        ps.manuallyEdited = oldSub.manuallyEdited;
        ps.editedDdl = oldSub.editedDdl;
        ps.sourceDdl = oldSub.sourceDdl;
        prevByKey.insert(oldSub.objectKey, ps);
    }

    TableDefinition workDef = tableObj.tablePlan.targetDefinition;
    if (workDef.node.object.isEmpty() && !workDef.node.name.isEmpty())
        workDef.node.object = workDef.node.name;
    if (workDef.node.name.isEmpty() && !workDef.node.object.isEmpty())
        workDef.node.name = workDef.node.object;
    if (workDef.node.object.isEmpty())
        workDef.node.object = workDef.node.name = tableObj.targetName.trimmed().isEmpty() ? tableObj.name : tableObj.targetName.trimmed();
    workDef.node.kind = QStringLiteral("table");

    const ConnectionProfile scopedDst = scopedProfileForSchema(target, targetSchema);
    const QString effTargetSchema = effectiveSchemaName(target, targetSchema);
    if (isMySqlFamily(target.driver)) {
        workDef.node.database = effTargetSchema;
        workDef.node.schema.clear();
    } else {
        workDef.node.database = scopedDst.database;
        workDef.node.schema = effTargetSchema;
    }

    const K dstKind = target.driver;
    const bool inlineConstraintsOnly = isSqliteFamily(dstKind) || dstKind == K::DuckDb;

    TableDefinition existingDstStub = workDef;
    existingDstStub.exists = true;
    existingDstStub.objects.clear();

    TableDefinition srcWorkDef;
    if (sourceDefOpt && !sourceDefOpt->columns.isEmpty()) {
        srcWorkDef = *sourceDefOpt;
    } else {
        srcWorkDef = workDef;
        srcWorkDef.node = tableObj.tablePlan.sourceTable;
        if (srcWorkDef.node.object.isEmpty())
            srcWorkDef.node.object = srcWorkDef.node.name = tableObj.name;
        srcWorkDef.node.kind = QStringLiteral("table");
        if (isMySqlFamily(source.driver)) {
            srcWorkDef.node.database = tableObj.schema;
            srcWorkDef.node.schema.clear();
        } else {
            srcWorkDef.node.database = source.database;
            srcWorkDef.node.schema = effectiveSchemaName(source, tableObj.schema);
        }
    }
    TableDefinition existingSrcStub = srcWorkDef;
    existingSrcStub.exists = true;
    existingSrcStub.objects.clear();

    auto renderSingleObjectSql = [](const ConnectionProfile &prof,
                                    const TableDefinition &stub,
                                    const TableDefinition &fullDef,
                                    const TableObject &obj,
                                    QString *renderIssue = nullptr) -> QString {
        TableObject normObj = obj;
        normObj.originalName.clear();
        if (normObj.kind == TableObjectKind::Index &&
            normObj.expression.trimmed().isEmpty() && !normObj.columns.isEmpty()) {
            normObj.expression = formatIdentifierList(normObj.columns, prof.driver);
        }
        QStringList stmts;
        try {
            TableDefinition singleDef = stub;
            singleDef.objects = {normObj};
            stmts = tableObjectCreates(prof, stub, singleDef);
        } catch (const std::exception &error) {
            if (renderIssue)
                *renderIssue = QString::fromUtf8(error.what());
        }
        if (stmts.isEmpty() && (normObj.kind != TableObjectKind::Index || normObj.constraint)) {
            const QString fb = fallbackSplitObjectSql(prof, fullDef, normObj);
            if (!fb.trimmed().isEmpty())
                stmts.append(fb.trimmed());
        }
        return stmts.join(QStringLiteral(";\n")).trimmed();
    };

    auto findMatchingSourceObj = [&](const TableObject &targetObj, int fallbackIdx) -> std::optional<TableObject> {
        if (!sourceDefOpt)
            return std::nullopt;
        const QString wantOrig = targetObj.originalName.trimmed().isEmpty() ? targetObj.name : targetObj.originalName;
        for (const auto &so : sourceDefOpt->objects) {
            if (so.kind == targetObj.kind && !wantOrig.isEmpty() &&
                so.name.compare(wantOrig, Qt::CaseInsensitive) == 0) {
                return so;
            }
        }
        if (fallbackIdx >= 0 && fallbackIdx < sourceDefOpt->objects.size() &&
            sourceDefOpt->objects[fallbackIdx].kind == targetObj.kind) {
            return sourceDefOpt->objects[fallbackIdx];
        }
        return std::nullopt;
    };

    QVector<TableSubObjectPlan> uniqueIndexes;
    QVector<TableSubObjectPlan> normalIndexes;
    QVector<TableSubObjectPlan> constraints;
    QVector<TableSubObjectPlan> foreignKeys;
    QSet<QString> seenSubKeys;

    for (int i = 0; i < workDef.objects.size(); ++i) {
        const TableObject &rawObj = workDef.objects[i];
        if (rawObj.kind == TableObjectKind::Trigger)
            continue;

        const bool isSecondaryIndex = (rawObj.kind == TableObjectKind::Index && !rawObj.constraint);
        if (inlineConstraintsOnly && !isSecondaryIndex)
            continue;

        MigrationObjectKind subKind = MigrationObjectKind::Index;
        if (rawObj.kind == TableObjectKind::ForeignKey)
            subKind = MigrationObjectKind::ForeignKey;
        else if (!isSecondaryIndex)
            subKind = MigrationObjectKind::Constraint;

        const QString srcObjName = !rawObj.originalName.trimmed().isEmpty()
                                       ? rawObj.originalName.trimmed()
                                       : (!rawObj.name.trimmed().isEmpty()
                                              ? rawObj.name.trimmed()
                                              : QStringLiteral("%1_%2").arg(migrationObjectKindKey(subKind)).arg(i + 1));
        const QString tgtObjName = !rawObj.name.trimmed().isEmpty() ? rawObj.name.trimmed() : srcObjName;

        QString subKey = makeObjectKey(subKind, tableObj.schema, tableObj.name + QLatin1Char('.') + srcObjName);
        if (seenSubKeys.contains(subKey))
            subKey += QStringLiteral("_%1").arg(i + 1);
        seenSubKeys.insert(subKey);

        QString migrationIssue = rawObj.migrationIssue;
        QString dstSql;
        if (migrationIssue.isEmpty()) {
            QString renderIssue;
            dstSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, rawObj, &renderIssue);
            if (dstSql.isEmpty() && isSecondaryIndex)
                migrationIssue = renderIssue.isEmpty() ? QStringLiteral("目标库未生成可执行的索引定义") : renderIssue;
        }
        if (dstSql.isEmpty() && migrationIssue.isEmpty())
            continue;
        dstSql = rewriteSchemaAndDatabaseReferences(
            dstSql, srcQualifiers, effTargetSchema, source.driver, target.driver, caseSensitive);

        QString srcSql;
        if (const auto srcMatch = findMatchingSourceObj(rawObj, i)) {
            srcSql = renderSingleObjectSql(source, existingSrcStub, srcWorkDef, *srcMatch);
        }

        TableSubObjectPlan sub;
        sub.objectKey = subKey;
        sub.parentTableKey = tableObj.objectKey;
        sub.schema = tableObj.schema;
        sub.tableName = tableObj.name;
        sub.name = srcObjName;
        sub.targetName = tgtObjName;
        sub.kind = subKind;
        sub.unique = (subKind == MigrationObjectKind::Index && rawObj.unique);
        sub.convertedDdl = dstSql;
        if (!migrationIssue.isEmpty()) {
            sub.conversionStatus = DdlConversionStatus::ManualRequired;
            sub.conversionNotes.append(migrationIssue);
        }

        if (prevByKey.contains(subKey)) {
            const auto &prev = prevByKey.value(subKey);
            sub.selected = prev.selected;
            sub.manuallyEdited = prev.manuallyEdited;
            sub.editedDdl = prev.editedDdl;
            sub.sourceDdl = !srcSql.isEmpty() ? srcSql : prev.sourceDdl;
            if (sub.manuallyEdited && !sub.editedDdl.trimmed().isEmpty())
                sub.conversionStatus = DdlConversionStatus::ManuallyEdited;
        } else {
            sub.sourceDdl = srcSql;
        }

        if (subKind == MigrationObjectKind::ForeignKey)
            foreignKeys.push_back(std::move(sub));
        else if (subKind == MigrationObjectKind::Constraint)
            constraints.push_back(std::move(sub));
        else if (sub.unique)
            uniqueIndexes.push_back(std::move(sub));
        else
            normalIndexes.push_back(std::move(sub));
    }

    QVector<TableSubObjectPlan> allSubs;
    allSubs.reserve(uniqueIndexes.size() + normalIndexes.size() + constraints.size() + foreignKeys.size());
    allSubs += uniqueIndexes;
    allSubs += normalIndexes;
    allSubs += constraints;
    allSubs += foreignKeys;
    tableObj.subObjects = std::move(allSubs);

    // Keep splitDdl synchronized with active sub-object DDLs (including manual edits)
    tableObj.splitDdl.uniqueIndexSqls.clear();
    tableObj.splitDdl.normalIndexSqls.clear();
    tableObj.splitDdl.constraintSqls.clear();
    tableObj.splitDdl.foreignKeySqls.clear();
    for (const auto &sub : tableObj.subObjects) {
        const QString activeSql = sub.activeTargetDdl().trimmed();
        if (activeSql.isEmpty())
            continue;
        if (sub.kind == MigrationObjectKind::ForeignKey)
            tableObj.splitDdl.foreignKeySqls.append(activeSql);
        else if (sub.kind == MigrationObjectKind::Constraint)
            tableObj.splitDdl.constraintSqls.append(activeSql);
        else if (sub.unique)
            tableObj.splitDdl.uniqueIndexSqls.append(activeSql);
        else
            tableObj.splitDdl.normalIndexSqls.append(activeSql);
    }
}

void reapplyColumnLengthPolicy(const ConnectionProfile &target, MigrationTaskPlan &plan,
                               const ColumnLengthPolicy &policy) {
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    const QString effSchema = effectiveSchemaName(target, plan.targetSchema);

    for (auto &obj : plan.objects) {
        if (obj.kind != MigrationObjectKind::Table)
            continue;

        auto &tp = obj.tablePlan;
        auto &cols = tp.targetDefinition.columns;
        if (cols.isEmpty())
            continue;

        if (tp.columnMappings.size() != cols.size()) {
            tp.columnMappings.clear();
            tp.columnMappings.reserve(cols.size());
            for (const auto &c : cols) {
                ColumnTypeMapping cm;
                cm.columnName = c.originalName.trimmed().isEmpty() ? c.name : c.originalName.trimmed();
                cm.targetColumnName = c.name;
                cm.sourceType = c.type;
                cm.targetType = c.type;
                cm.nullable = c.nullable;
                cm.primaryKey = c.primaryKey;
                tp.columnMappings.push_back(std::move(cm));
            }
        }

        for (int i = 0; i < cols.size(); ++i) {
            auto &col = cols[i];
            auto &cm = tp.columnMappings[i];
            if (cm.targetColumnName.trimmed().isEmpty())
                cm.targetColumnName = col.name;
            const QString effTargetCol = cm.effectiveTargetColumnName().trimmed();
            if (!effTargetCol.isEmpty())
                col.name = effTargetCol;

            const QString baseType = resolveBaseMappedTypeForPolicy(cm, col, target.driver);
            const QString srcColName = cm.columnName.trimmed().isEmpty() ? col.name : cm.columnName.trimmed();
            const QString tableColKey = obj.name + QLatin1Char('.') + srcColName;

            QString adjNote;
            QString nextType = applyColumnLengthPolicyImpl(
                baseType, target.driver, policy, tableColKey, &adjNote, plan.caseSensitiveMatching);
            if (adjNote.isEmpty() && col.name != srcColName) {
                const QString tgtKey = (obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed()) +
                                       QLatin1Char('.') + col.name;
                nextType = applyColumnLengthPolicyImpl(
                    baseType, target.driver, policy, tgtKey, &adjNote, plan.caseSensitiveMatching);
            }
            if (col.autoIncrement && isSqliteFamily(target.driver))
                nextType = QStringLiteral("INTEGER");

            cm.targetType = nextType;
            col.type = nextType;

            if (!adjNote.isEmpty()) {
                addUniqueNote(obj.conversionNotes, QStringLiteral("字段 %1: %2").arg(col.name, adjNote));
                if (!obj.manuallyEdited)
                    escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
            }
        }

        TableDefinition defForDdl = tp.targetDefinition;
        const QString effTargetName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        defForDdl.node.kind = QStringLiteral("table");
        defForDdl.node.object = defForDdl.node.name = effTargetName;
        if (isMySqlFamily(target.driver)) {
            defForDdl.node.database = effSchema;
            defForDdl.node.schema.clear();
        } else {
            defForDdl.node.database = scopedDst.database;
            defForDdl.node.schema = effSchema;
        }
        tp.targetDefinition.node = defForDdl.node;
        tp.targetTable = defForDdl.node;

        try {
            tp.createTableDdl = createTableSql(scopedDst, defForDdl);
        } catch (const std::exception &) {
        }

        obj.splitDdl = buildSplitTableDdl(scopedDst, defForDdl);
        populateTableSubObjects(target, target, obj, collectSourceQualifiers(target, {plan.targetSchema}, effSchema),
                                plan.targetSchema, plan.caseSensitiveMatching, nullptr);

        if (!obj.manuallyEdited) {
            QString fullTargetDdl = tp.createTableDdl;
            try {
                const QStringList extraCreates = tableObjectCreates(scopedDst, {}, defForDdl);
                if (!extraCreates.isEmpty())
                    fullTargetDdl += QStringLiteral(";\n") + extraCreates.join(QStringLiteral(";\n"));
            } catch (const std::exception &) {
            }
            if (!fullTargetDdl.trimmed().isEmpty())
                obj.convertedDdl = fullTargetDdl.trimmed();
        }

        const auto preview = buildTableDataSqlPreview(scopedDst, scopedDst, obj, plan.dataConflict);
        obj.previewInsertSql = preview.second;
    }
}

QStringList buildTriggerToggleSql(DatabaseKind driver, const QString &schema, const QString &tableName,
                                  const QString &triggerName, bool enable) {
    if (isMySqlFamily(driver) || isSqliteFamily(driver) || driver == K::DuckDb || driver == K::Unknown)
        return {};

    const QString trimmedSchema = schema.trimmed();
    const QString trimmedTable = tableName.trimmed();
    const QString trimmedTrigger = triggerName.trimmed();

    auto qualify = [&](const QString &name) -> QString {
        const QString qName = quoteIdentifier(name, driver);
        if (trimmedSchema.isEmpty())
            return qName;
        return quoteIdentifier(trimmedSchema, driver) + QLatin1Char('.') + qName;
    };

    if (isPostgresFamily(driver)) {
        if (trimmedTable.isEmpty())
            return {};
        const QString qualTable = qualify(trimmedTable);
        const QString trigRef = trimmedTrigger.isEmpty() ? QStringLiteral("ALL") : quoteIdentifier(trimmedTrigger, driver);
        return {QStringLiteral("ALTER TABLE %1 %2 TRIGGER %3")
                    .arg(qualTable, enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"), trigRef)};
    }

    if (isOracleFamily(driver) || driver == K::Dameng) {
        if (!trimmedTrigger.isEmpty()) {
            return {QStringLiteral("ALTER TRIGGER %1 %2")
                        .arg(qualify(trimmedTrigger), enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"))};
        }
        if (!trimmedTable.isEmpty()) {
            return {QStringLiteral("ALTER TABLE %1 %2 ALL TRIGGERS")
                        .arg(qualify(trimmedTable), enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"))};
        }
        return {};
    }

    if (driver == K::SQLServer) {
        if (trimmedTable.isEmpty())
            return {};
        const QString qualTable = qualify(trimmedTable);
        const QString trigRef = trimmedTrigger.isEmpty() ? QStringLiteral("ALL") : quoteIdentifier(trimmedTrigger, driver);
        return {QStringLiteral("%1 TRIGGER %2 ON %3")
                    .arg(enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"), trigRef, qualTable)};
    }

    return {};
}

QVector<DdlDiffLine> computeDdlLineDiff(const QString &sourceDdl, const QString &targetDdl) {
    QString normSrc = sourceDdl;
    normSrc.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    QString normDst = targetDdl;
    normDst.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));

    if (normSrc.isEmpty() && normDst.isEmpty())
        return {};

    const QStringList srcLines = normSrc.isEmpty() ? QStringList{} : normSrc.split(QLatin1Char('\n'));
    const QStringList dstLines = normDst.isEmpty() ? QStringList{} : normDst.split(QLatin1Char('\n'));

    const int m = srcLines.size();
    const int n = dstLines.size();

    // Trim matching prefix & suffix to keep DP compact.
    int prefix = 0;
    while (prefix < m && prefix < n && srcLines[prefix] == dstLines[prefix])
        ++prefix;

    int suffix = 0;
    while (suffix < (m - prefix) && suffix < (n - prefix) &&
           srcLines[m - 1 - suffix] == dstLines[n - 1 - suffix]) {
        ++suffix;
    }

    QVector<DdlDiffLine> out;
    out.reserve(qMax(m, n));

    for (int i = 0; i < prefix; ++i)
        out.push_back({i, i, DdlDiffKind::Unchanged, srcLines[i], dstLines[i]});

    const int midM = m - prefix - suffix;
    const int midN = n - prefix - suffix;

    struct RawOp {
        int sIdx = -1;
        int dIdx = -1;
        DdlDiffKind kind = DdlDiffKind::Unchanged;
    };
    QVector<RawOp> midOps;

    if (midM > 0 && midN > 0) {
        const qint64 cells = static_cast<qint64>(midM + 1) * static_cast<qint64>(midN + 1);
        if (cells <= 4000000) {
            QVector<int> dp((midM + 1) * (midN + 1), 0);
            const int stride = midN + 1;
            for (int i = midM - 1; i >= 0; --i) {
                for (int j = midN - 1; j >= 0; --j) {
                    if (srcLines[prefix + i] == dstLines[prefix + j]) {
                        dp[i * stride + j] = 1 + dp[(i + 1) * stride + (j + 1)];
                    } else {
                        const int down = dp[(i + 1) * stride + j];
                        const int right = dp[i * stride + (j + 1)];
                        dp[i * stride + j] = (down >= right) ? down : right;
                    }
                }
            }
            int i = 0, j = 0;
            while (i < midM && j < midN) {
                if (srcLines[prefix + i] == dstLines[prefix + j]) {
                    midOps.push_back({prefix + i, prefix + j, DdlDiffKind::Unchanged});
                    ++i;
                    ++j;
                } else if (dp[(i + 1) * stride + j] >= dp[i * stride + (j + 1)]) {
                    midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
                    ++i;
                } else {
                    midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
                    ++j;
                }
            }
            while (i < midM) {
                midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
                ++i;
            }
            while (j < midN) {
                midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
                ++j;
            }
        } else {
            // Bounded fallback for unusually massive DDLs
            for (int i = 0; i < midM; ++i)
                midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
            for (int j = 0; j < midN; ++j)
                midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
        }
    } else {
        for (int i = 0; i < midM; ++i)
            midOps.push_back({prefix + i, -1, DdlDiffKind::Removed});
        for (int j = 0; j < midN; ++j)
            midOps.push_back({-1, prefix + j, DdlDiffKind::Added});
    }

    // Coalesce consecutive Removed + Added hunks into Modified pairs.
    int k = 0;
    while (k < midOps.size()) {
        if (midOps[k].kind == DdlDiffKind::Unchanged) {
            const int s = midOps[k].sIdx;
            const int d = midOps[k].dIdx;
            out.push_back({s, d, DdlDiffKind::Unchanged, srcLines[s], dstLines[d]});
            ++k;
            continue;
        }
        QVector<int> removed;
        QVector<int> added;
        while (k < midOps.size() && midOps[k].kind != DdlDiffKind::Unchanged) {
            if (midOps[k].kind == DdlDiffKind::Removed)
                removed.push_back(midOps[k].sIdx);
            else
                added.push_back(midOps[k].dIdx);
            ++k;
        }
        const int paired = qMin(removed.size(), added.size());
        for (int p = 0; p < paired; ++p) {
            out.push_back({removed[p], added[p], DdlDiffKind::Modified,
                           srcLines[removed[p]], dstLines[added[p]]});
        }
        for (int p = paired; p < removed.size(); ++p)
            out.push_back({removed[p], -1, DdlDiffKind::Removed, srcLines[removed[p]], {}});
        for (int p = paired; p < added.size(); ++p)
            out.push_back({-1, added[p], DdlDiffKind::Added, {}, dstLines[added[p]]});
    }

    for (int i = 0; i < suffix; ++i) {
        const int s = m - suffix + i;
        const int d = n - suffix + i;
        out.push_back({s, d, DdlDiffKind::Unchanged, srcLines[s], dstLines[d]});
    }

    return out;
}

QPair<QString, QString> buildTableDataSqlPreview(const ConnectionProfile &source,
                                                 const ConnectionProfile &target,
                                                 const MigrationObjectPlan &obj,
                                                 DataConflictPolicy dataConflict) {
    CatalogNode srcNode = obj.tablePlan.sourceTable;
    if (srcNode.object.isEmpty()) {
        srcNode.kind = QStringLiteral("table");
        srcNode.object = srcNode.name = obj.name;
        if (isMySqlFamily(source.driver))
            srcNode.database = effectiveSchemaName(source, obj.schema);
        else
            srcNode.schema = effectiveSchemaName(source, obj.schema);
    }
    CatalogNode dstNode = obj.tablePlan.targetTable;
    const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
    if (dstNode.object.isEmpty()) {
        dstNode.kind = QStringLiteral("table");
        dstNode.object = dstNode.name = tgtName;
        if (isMySqlFamily(target.driver))
            dstNode.database = effectiveSchemaName(target, obj.schema);
        else
            dstNode.schema = effectiveSchemaName(target, obj.schema);
    } else {
        dstNode.object = dstNode.name = tgtName;
    }

    const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
        obj, obj.tablePlan.targetDefinition, source.driver, target.driver, false);
    QStringList srcCols = resolvedCols.srcQuotedCols;
    const QStringList &dstCols = resolvedCols.dstQuotedCols;
    const QStringList &pkSrcCols = resolvedCols.srcPkQuoted;
    const QStringList &pkDstCols = resolvedCols.dstPkQuoted;

    if (srcCols.isEmpty()) {
        srcCols.append(QStringLiteral("*"));
    }

    const QString srcQualified = tableQualifiedName(source, srcNode);
    const QString dstQualified = tableQualifiedName(target, dstNode);

    QString selectSql = QStringLiteral("SELECT ") + srcCols.join(QStringLiteral(", ")) +
                        QStringLiteral(" FROM ") + srcQualified;
    if (!obj.whereFilter.trimmed().isEmpty())
        selectSql += QStringLiteral(" WHERE ") + obj.whereFilter.trimmed();
    if (!pkSrcCols.isEmpty())
        selectSql += QStringLiteral(" ORDER BY ") + pkSrcCols.join(QStringLiteral(", "));

    QString insertSql;
    if (dstCols.isEmpty()) {
        insertSql = QStringLiteral("INSERT INTO ") + dstQualified + QStringLiteral(" VALUES (?)");
        return {selectSql, insertSql};
    }

    QStringList placeholders;
    placeholders.reserve(dstCols.size());
    for (int i = 0; i < dstCols.size(); ++i)
        placeholders.append(QStringLiteral("?"));

    if (dataConflict == DataConflictPolicy::UpsertByPrimaryKey && !pkDstCols.isEmpty()) {
        QStringList nonPkAssignPg;
        QStringList nonPkAssignMysql;
        QStringList nonPkAssignMerge;
        for (const QString &dc : dstCols) {
            if (pkDstCols.contains(dc))
                continue;
            nonPkAssignPg.append(QStringLiteral("%1 = EXCLUDED.%1").arg(dc));
            nonPkAssignMysql.append(QStringLiteral("%1 = VALUES(%1)").arg(dc));
            nonPkAssignMerge.append(QStringLiteral("t.%1 = s.%1").arg(dc));
        }

        if (supportsOnConflictUpsert(target.driver)) {
            insertSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON CONFLICT (%4) %5")
                            .arg(dstQualified,
                                 dstCols.join(QStringLiteral(", ")),
                                 placeholders.join(QStringLiteral(", ")),
                                 pkDstCols.join(QStringLiteral(", ")),
                                 nonPkAssignPg.isEmpty()
                                     ? QStringLiteral("DO NOTHING")
                                     : QStringLiteral("DO UPDATE SET ") + nonPkAssignPg.join(QStringLiteral(", ")));
        } else if (isMySqlFamily(target.driver)) {
            const QString upd = nonPkAssignMysql.isEmpty()
                                    ? QStringLiteral("%1 = VALUES(%1)").arg(pkDstCols.first())
                                    : nonPkAssignMysql.join(QStringLiteral(", "));
            insertSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3) ON DUPLICATE KEY UPDATE %4")
                            .arg(dstQualified,
                                 dstCols.join(QStringLiteral(", ")),
                                 placeholders.join(QStringLiteral(", ")),
                                 upd);
        } else {
            QStringList srcPairs;
            for (const QString &dc : dstCols)
                srcPairs.append(QStringLiteral("? AS %1").arg(dc));
            QStringList onParts;
            for (const QString &pk : pkDstCols)
                onParts.append(QStringLiteral("t.%1 = s.%1").arg(pk));
            QStringList srcRefs;
            for (const QString &dc : dstCols)
                srcRefs.append(QStringLiteral("s.%1").arg(dc));
            const QString usingSource = (isOracleFamily(target.driver) || target.driver == K::Dameng)
                                            ? QStringLiteral("SELECT %1 FROM DUAL").arg(srcPairs.join(QStringLiteral(", ")))
                                            : QStringLiteral("SELECT %1").arg(srcPairs.join(QStringLiteral(", ")));
            insertSql = QStringLiteral("MERGE INTO %1 t USING (%2) s ON (%3)")
                            .arg(dstQualified, usingSource, onParts.join(QStringLiteral(" AND ")));
            if (!nonPkAssignMerge.isEmpty())
                insertSql += QStringLiteral(" WHEN MATCHED THEN UPDATE SET ") + nonPkAssignMerge.join(QStringLiteral(", "));
            insertSql += QStringLiteral(" WHEN NOT MATCHED THEN INSERT (%1) VALUES (%2)")
                             .arg(dstCols.join(QStringLiteral(", ")), srcRefs.join(QStringLiteral(", ")));
        }
    } else {
        insertSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                        .arg(dstQualified, dstCols.join(QStringLiteral(", ")), placeholders.join(QStringLiteral(", ")));
    }

    return {selectSql, insertSql};
}

QStringList buildRecordsetChunkPredicates(const MigrationObjectPlan &obj, DatabaseKind sourceDriver) {
    const QString col = obj.splitColumn.trimmed();
    const QString startStr = obj.splitRangeStart.trimmed();
    const QString endStr = obj.splitRangeEnd.trimmed();
    const int chunks = qBound(1, obj.splitChunkCount, 4096);

    if (col.isEmpty() || chunks <= 1 || startStr.isEmpty() || endStr.isEmpty())
        return {};

    const QString qCol = quoteIdentifier(col, sourceDriver);

    // 1. Integer range partitioning
    bool okInt1 = false, okInt2 = false;
    qint64 iStart = startStr.toLongLong(&okInt1);
    qint64 iEnd = endStr.toLongLong(&okInt2);
    if (okInt1 && okInt2) {
        if (iStart > iEnd)
            std::swap(iStart, iEnd);
        if (iStart == iEnd)
            return {QStringLiteral("%1 >= %2 AND %1 <= %3").arg(qCol).arg(iStart).arg(iEnd)};
        const qint64 span = iEnd - iStart;
        const int actualChunks = static_cast<int>(qMin<qint64>(chunks, span + 1));
        QStringList out;
        out.reserve(actualChunks);
        const qint64 step = span / actualChunks;
        const qint64 rem = span % actualChunks;
        qint64 cur = iStart;
        for (int i = 0; i < actualChunks; ++i) {
            const qint64 next = (i == actualChunks - 1) ? iEnd : (cur + step + (i < rem ? 1 : 0));
            const QString op = (i == actualChunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4").arg(qCol).arg(cur).arg(op).arg(next));
            cur = next;
        }
        return out;
    }

    // 2. Floating-point range partitioning
    bool okDbl1 = false, okDbl2 = false;
    double dStart = startStr.toDouble(&okDbl1);
    double dEnd = endStr.toDouble(&okDbl2);
    if (okDbl1 && okDbl2 && std::isfinite(dStart) && std::isfinite(dEnd)) {
        if (dStart > dEnd)
            std::swap(dStart, dEnd);
        if (dStart == dEnd) {
            const QString lit = QString::number(dStart, 'g', 15);
            return {QStringLiteral("%1 >= %2 AND %1 <= %2").arg(qCol, lit)};
        }
        const double step = (dEnd - dStart) / static_cast<double>(chunks);
        QStringList out;
        out.reserve(chunks);
        for (int i = 0; i < chunks; ++i) {
            const double lo = dStart + static_cast<double>(i) * step;
            const double hi = (i == chunks - 1) ? dEnd : (dStart + static_cast<double>(i + 1) * step);
            const QString op = (i == chunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4")
                           .arg(qCol, QString::number(lo, 'g', 15), op, QString::number(hi, 'g', 15)));
        }
        return out;
    }

    // 3. ISO Date range partitioning
    QDate dateStart = QDate::fromString(startStr, Qt::ISODate);
    QDate dateEnd = QDate::fromString(endStr, Qt::ISODate);
    if (dateStart.isValid() && dateEnd.isValid()) {
        if (dateStart > dateEnd)
            std::swap(dateStart, dateEnd);
        const qint64 days = dateStart.daysTo(dateEnd);
        if (days <= 0) {
            const QString s = sqlStringLiteral(dateStart.toString(Qt::ISODate), sourceDriver);
            return {QStringLiteral("%1 >= %2 AND %1 <= %2").arg(qCol, s)};
        }
        const int actualChunks = static_cast<int>(qMin<qint64>(chunks, days + 1));
        QStringList out;
        out.reserve(actualChunks);
        const qint64 step = days / actualChunks;
        const qint64 rem = days % actualChunks;
        QDate cur = dateStart;
        for (int i = 0; i < actualChunks; ++i) {
            const QDate next = (i == actualChunks - 1) ? dateEnd : cur.addDays(step + (i < rem ? 1 : 0));
            const QString op = (i == actualChunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4")
                           .arg(qCol,
                                sqlStringLiteral(cur.toString(Qt::ISODate), sourceDriver),
                                op,
                                sqlStringLiteral(next.toString(Qt::ISODate), sourceDriver)));
            cur = next;
        }
        return out;
    }

    // 4. String fallback
    QString s1 = startStr;
    QString s2 = endStr;
    if (s1 > s2)
        std::swap(s1, s2);
    if (s1.size() == 1 && s2.size() == 1 && s1[0].unicode() < s2[0].unicode()) {
        const int c1 = s1[0].unicode();
        const int c2 = s2[0].unicode();
        const int span = c2 - c1;
        const int actualChunks = qMin(chunks, span + 1);
        QStringList out;
        out.reserve(actualChunks);
        const int step = span / actualChunks;
        const int rem = span % actualChunks;
        int cur = c1;
        for (int i = 0; i < actualChunks; ++i) {
            const int next = (i == actualChunks - 1) ? c2 : (cur + step + (i < rem ? 1 : 0));
            const QString op = (i == actualChunks - 1) ? QStringLiteral("<=") : QStringLiteral("<");
            out.append(QStringLiteral("%1 >= %2 AND %1 %3 %4")
                           .arg(qCol,
                                sqlStringLiteral(QString(QChar(cur)), sourceDriver),
                                op,
                                sqlStringLiteral(QString(QChar(next)), sourceDriver)));
            cur = next;
        }
        return out;
    }

    return {QStringLiteral("%1 >= %2 AND %1 <= %3")
                .arg(qCol, sqlStringLiteral(s1, sourceDriver), sqlStringLiteral(s2, sourceDriver))};
}

MigrationTaskPlan planMigrationTask(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                    const ConnectionProfile &target, const QString &targetSchema,
                                    ObjectSelectionMode selectionMode,
                                    ObjectConflictPolicy objectConflict,
                                    DataConflictPolicy dataConflict,
                                    const Cancellation &cancel) {
    MigrationTaskPlan plan;
    plan.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    plan.sourceProfileId = source.id;
    plan.targetProfileId = target.id;
    plan.sourceDatabase = source.database;
    plan.targetDatabase = target.database;
    plan.sourceSchemas = sourceSchemas;
    if (plan.sourceSchemas.isEmpty())
        plan.sourceSchemas.append(effectiveSchemaName(source, {}));
    plan.targetSchema = effectiveSchemaName(target, targetSchema);
    plan.selectionMode = selectionMode;
    plan.objectConflict = objectConflict;
    plan.dataConflict = dataConflict;

    if (cancel && cancel->load()) {
        plan.cancelled = true;
        return plan;
    }

    QVector<MigrationObjectPlan> allObjects;
    QSet<QString> seenKeys;

    for (const QString &rawSchema : plan.sourceSchemas) {
        if (cancel && cancel->load()) {
            plan.cancelled = true;
            return plan;
        }
        const QString effSrcSchema = effectiveSchemaName(source, rawSchema);
        const ConnectionProfile scopedSrc = scopedProfileForSchema(source, effSrcSchema);
        auto srcDb = connectDatabase(scopedSrc);

        // 1. Discover and plan tables via planDataTransfer (includes FK topological sorting).
        DataTransferPlan dtPlan = planDataTransfer(
            source, effSrcSchema, target, plan.targetSchema, {},
            DataTransferMode::SchemaAndData, DataTransferConflict::Fail, cancel);
        if (dtPlan.cancelled || (cancel && cancel->load())) {
            plan.cancelled = true;
            return plan;
        }
        plan.warnings += dtPlan.warnings;

        // Read catalog table stats for size estimates.
        QHash<QString, qint64> tableBytesMap;
        QHash<QString, qint64> tableRowsMap;
        {
            CatalogNode tblFolder;
            tblFolder.kind = QStringLiteral("tables");
            tblFolder.database = scopedSrc.database;
            tblFolder.schema = effSrcSchema;
            try {
                const CatalogResult tblCat = loadCatalog(*srcDb, scopedSrc, tblFolder, cancel);
                for (const auto &n : tblCat.nodes) {
                    const qint64 bytes = n.tableProperties.value(QStringLiteral("dataLength"),
                                                               n.tableProperties.value(QStringLiteral("bytes"), 0))
                                             .toLongLong();
                    const qint64 rows = n.tableProperties.value(QStringLiteral("rows"),
                                                              n.tableProperties.value(QStringLiteral("rowCount"), 0))
                                            .toLongLong();
                    tableBytesMap.insert(n.object.toCaseFolded(), bytes);
                    tableRowsMap.insert(n.object.toCaseFolded(), rows);
                }
            } catch (const std::exception &) {
                if (cancel && cancel->load()) {
                    plan.cancelled = true;
                    return plan;
                }
            }
        }

        const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);

        for (auto &tp : dtPlan.tables) {
            if (cancel && cancel->load()) {
                plan.cancelled = true;
                return plan;
            }
            MigrationObjectPlan obj;
            obj.kind = MigrationObjectKind::Table;
            obj.schema = effSrcSchema;
            obj.name = tp.sourceTable.object;
            obj.targetName = (objectConflict == ObjectConflictPolicy::Rename)
                                 ? (obj.name + QStringLiteral("_migrated"))
                                 : obj.name;
            obj.objectKey = makeObjectKey(obj.kind, obj.schema, obj.name);
            obj.selected = true;
            obj.sizeBytes = tableBytesMap.value(obj.name.toCaseFolded(), 0);
            obj.rowCount = tableRowsMap.value(obj.name.toCaseFolded(), 0);
            if (obj.rowCount <= 0) {
                try {
                    obj.rowCount = queryTableRowCountSafe(*srcDb, scopedSrc, tp.sourceTable, {}, cancel);
                } catch (const std::exception &) {
                }
            }

            QVector<QPair<int, QString>> pkPairs;
            for (const auto &col : tp.targetDefinition.columns) {
                if (col.primaryKey > 0)
                    pkPairs.append({col.primaryKey, col.name});
            }
            std::stable_sort(pkPairs.begin(), pkPairs.end(),
                             [](const auto &a, const auto &b) { return a.first < b.first; });
            for (const auto &p : pkPairs)
                obj.primaryKeyColumns.append(p.second);
            obj.hasPrimaryKey = !obj.primaryKeyColumns.isEmpty();

            for (const QString &fkTarget : tp.foreignKeyTargets)
                obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Table, effSrcSchema, fkTarget));

            // Source DDL
            TableDefinition srcDefStorage;
            const TableDefinition *srcDefPtr = nullptr;
            try {
                if (isSqliteFamily(source.driver)) {
                    const QString q = QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE type='table' AND name=%2")
                                          .arg(quoteIdentifier(effSrcSchema, source.driver),
                                               sqlStringLiteral(obj.name, source.driver));
                    const QueryResult r = srcDb->execute(q, {1, 4 * 1024 * 1024, 1048576}, cancel);
                    if (r.error.isEmpty() && !r.rows.isEmpty())
                        obj.sourceDdl = r.rows.front().value(0).toString().trimmed();
                } else {
                    srcDefStorage = readTableDefinition(*srcDb, scopedSrc, tp.sourceTable, cancel, true);
                    srcDefPtr = &srcDefStorage;
                    if (!srcDefStorage.rawSql.trimmed().isEmpty())
                        obj.sourceDdl = srcDefStorage.rawSql.trimmed();
                    else
                        obj.sourceDdl = createTableSql(scopedSrc, srcDefStorage);
                }
            } catch (const std::exception &) {
            }
            if (obj.sourceDdl.isEmpty())
                obj.sourceDdl = tp.createTableDdl;

            // Ensure targetColumnName defaults cleanly and target node/FK references point to targetSchema/database.
            if (tp.columnMappings.size() != tp.targetDefinition.columns.size() &&
                !tp.targetDefinition.columns.isEmpty()) {
                tp.columnMappings.clear();
                tp.columnMappings.reserve(tp.targetDefinition.columns.size());
                for (const auto &c : tp.targetDefinition.columns) {
                    ColumnTypeMapping cm;
                    cm.columnName = c.originalName.trimmed().isEmpty() ? c.name : c.originalName.trimmed();
                    cm.targetColumnName = c.name;
                    cm.sourceType = c.type;
                    cm.targetType = c.type;
                    cm.nullable = c.nullable;
                    cm.primaryKey = c.primaryKey;
                    tp.columnMappings.push_back(std::move(cm));
                }
            } else {
                for (auto &cm : tp.columnMappings) {
                    if (cm.targetColumnName.trimmed().isEmpty())
                        cm.targetColumnName = cm.columnName;
                }
            }

            const QStringList objSrcQuals = collectSourceQualifiers(source, plan.sourceSchemas, effSrcSchema);

            tp.targetDefinition.node.kind = QStringLiteral("table");
            tp.targetDefinition.node.object = tp.targetDefinition.node.name = obj.targetName;
            if (isMySqlFamily(target.driver)) {
                tp.targetDefinition.node.database = plan.targetSchema;
                tp.targetDefinition.node.schema.clear();
            } else {
                tp.targetDefinition.node.database = scopedDst.database;
                tp.targetDefinition.node.schema = plan.targetSchema;
            }
            tp.targetTable = tp.targetDefinition.node;

            for (auto &tobj : tp.targetDefinition.objects) {
                if (tobj.kind == TableObjectKind::ForeignKey) {
                    normalizeForeignKeyReferenceTarget(tobj, target.driver, plan.targetSchema,
                                                       scopedDst.database, objSrcQuals, Qt::CaseInsensitive);
                }
            }

            // Target DDL (table + indexes)
            TableDefinition targetDefForDdl = tp.targetDefinition;
            if (!targetDefForDdl.columns.isEmpty()) {
                try {
                    tp.createTableDdl = createTableSql(scopedDst, targetDefForDdl);
                } catch (const std::exception &) {
                }
            }
            QString fullTargetDdl = tp.createTableDdl;
            try {
                const QStringList extraCreates = tableObjectCreates(scopedDst, {}, targetDefForDdl);
                if (!extraCreates.isEmpty())
                    fullTargetDdl += QStringLiteral(";\n") + extraCreates.join(QStringLiteral(";\n"));
            } catch (const std::exception &) {
            }
            if (!fullTargetDdl.trimmed().isEmpty()) {
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    fullTargetDdl.trimmed(), objSrcQuals, plan.targetSchema,
                    source.driver, target.driver, plan.caseSensitiveMatching);
            } else {
                obj.convertedDdl = convertObjectDdl(obj.sourceDdl, obj.kind, source.driver, target.driver,
                                                    obj.conversionNotes, obj.conversionStatus);
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    obj.convertedDdl, objSrcQuals, plan.targetSchema,
                    source.driver, target.driver, plan.caseSensitiveMatching);
            }

            // Add type adaptation notes when column mappings widened/changed.
            for (const auto &cm : tp.columnMappings) {
                if (cm.sourceType.compare(cm.targetType, Qt::CaseInsensitive) != 0 &&
                    source.driver != target.driver) {
                    if (cm.sourceType.contains(QStringLiteral("VARCHAR"), Qt::CaseInsensitive) &&
                        (cm.targetType == QLatin1String("TEXT") || cm.targetType == QLatin1String("CLOB"))) {
                        addUniqueNote(obj.conversionNotes,
                                      QStringLiteral("字段 %1 (%2 -> %3) 长度限制已适配")
                                          .arg(cm.columnName, cm.sourceType, cm.targetType));
                        escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
                    }
                }
            }

            obj.tablePlan = tp;
            obj.splitDdl = buildSplitTableDdl(scopedDst, targetDefForDdl);
            rewriteSplitDdlQualifiers(obj.splitDdl, objSrcQuals, plan.targetSchema,
                                      source.driver, target.driver, plan.caseSensitiveMatching);
            populateTableSubObjects(source, target, obj, objSrcQuals, plan.targetSchema,
                                    plan.caseSensitiveMatching, srcDefPtr);
            const auto preview = buildTableDataSqlPreview(source, scopedDst, obj, dataConflict);
            obj.previewSelectSql = preview.first;
            obj.previewInsertSql = preview.second;

            if (!seenKeys.contains(obj.objectKey)) {
                seenKeys.insert(obj.objectKey);
                allObjects.push_back(std::move(obj));
            }
        }

        // 2. Discover non-table objects across all kinds.
        auto discoverFolder = [&](const QString &folderKind, MigrationObjectKind objKind) {
            if (cancel && cancel->load())
                return;
            QVector<CatalogNode> nodes;
            if (isSqliteFamily(source.driver)) {
                if (objKind == MigrationObjectKind::View)
                    nodes = loadSqliteMasterNodes(*srcDb, effSrcSchema, QStringLiteral("view"), QStringLiteral("view"), cancel);
                else if (objKind == MigrationObjectKind::Trigger)
                    nodes = loadSqliteMasterNodes(*srcDb, effSrcSchema, QStringLiteral("trigger"), QStringLiteral("trigger"), cancel);
            }
            if (nodes.isEmpty()) {
                CatalogNode folder;
                folder.kind = folderKind;
                folder.database = scopedSrc.database;
                folder.schema = effSrcSchema;
                try {
                    const CatalogResult res = loadCatalog(*srcDb, scopedSrc, folder, cancel);
                    if (res.cancelled)
                        return;
                    nodes = res.nodes;
                } catch (const std::exception &) {
                    if (cancel && cancel->load())
                        throw;
                }
            }

            for (const auto &node : nodes) {
                if (cancel && cancel->load())
                    return;
                if (node.kind == QLatin1String("note") || node.kind == QLatin1String("builtin"))
                    continue;
                if (isSystemCatalogNode(source.driver, node))
                    continue;

                const QString objName = node.object.isEmpty() ? node.name : node.object;
                if (objName.isEmpty())
                    continue;

                MigrationObjectPlan obj;
                obj.kind = objKind;
                obj.schema = node.schema.isEmpty() ? effSrcSchema : node.schema;
                obj.name = objName;
                obj.targetName = (objectConflict == ObjectConflictPolicy::Rename)
                                     ? (objName + QStringLiteral("_migrated"))
                                     : objName;
                obj.objectKey = makeObjectKey(objKind, obj.schema, objName, node.detail);
                if (seenKeys.contains(obj.objectKey))
                    continue;

                obj.sourceDdl = readSourceObjectDdl(*srcDb, scopedSrc, node, objKind, cancel);
                obj.convertedDdl = convertObjectDdl(obj.sourceDdl, objKind, source.driver, target.driver,
                                                    obj.conversionNotes, obj.conversionStatus);
                const QStringList nonTblSrcQuals = collectSourceQualifiers(source, plan.sourceSchemas, obj.schema);
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    obj.convertedDdl, nonTblSrcQuals, plan.targetSchema,
                    source.driver, target.driver, plan.caseSensitiveMatching);
                if (objectConflict == ObjectConflictPolicy::Rename) {
                    obj.convertedDdl = rewriteObjectNameInDdl(
                        obj.convertedDdl, objKind, obj.name, obj.targetName, target.driver);
                }
                obj.selected = true;

                // Extract lexical dependencies
                if (!obj.sourceDdl.isEmpty()) {
                    const auto refs = extractCatalogDependencyReferences(obj.sourceDdl, source.driver, obj.schema);
                    for (const auto &ref : refs) {
                        const QString rSchema = ref.schema.isEmpty() ? obj.schema : ref.schema;
                        if (ref.object.compare(obj.name, Qt::CaseInsensitive) == 0 &&
                            rSchema.compare(obj.schema, Qt::CaseInsensitive) == 0) {
                            continue;
                        }
                        if (ref.functionCall)
                            obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Function, rSchema, ref.object));
                        else if (ref.procedureCall)
                            obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Procedure, rSchema, ref.object));
                        else
                            obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Table, rSchema, ref.object));
                    }
                }
                if (objKind == MigrationObjectKind::Trigger && !node.key.isEmpty())
                    obj.dependsOn.append(makeObjectKey(MigrationObjectKind::Table, obj.schema, node.key));

                seenKeys.insert(obj.objectKey);
                allObjects.push_back(std::move(obj));
            }
        };

        discoverFolder(QStringLiteral("sequences"), MigrationObjectKind::Sequence);
        discoverFolder(QStringLiteral("types"), MigrationObjectKind::Type);
        discoverFolder(QStringLiteral("views"), MigrationObjectKind::View);
        discoverFolder(QStringLiteral("materializedViews"), MigrationObjectKind::MaterializedView);
        discoverFolder(QStringLiteral("functions"), MigrationObjectKind::Function);
        discoverFolder(QStringLiteral("procedures"), MigrationObjectKind::Procedure);
        discoverFolder(QStringLiteral("packages"), MigrationObjectKind::Package);
        discoverFolder(QStringLiteral("triggers"), MigrationObjectKind::Trigger);

        // Oracle / Dameng DbLink discovery
        if (isOracleFamily(source.driver) || source.driver == K::Dameng) {
            try {
                const QString linkSql = QStringLiteral(
                    "SELECT owner, db_link, host FROM all_db_links WHERE owner IN (%1, 'PUBLIC') ORDER BY db_link")
                                            .arg(sqlStringLiteral(effSrcSchema.toUpper(), source.driver));
                const QueryResult lr = srcDb->execute(linkSql, {512, 1024 * 1024, 4096}, cancel);
                if (lr.error.isEmpty()) {
                    for (const auto &row : lr.rows) {
                        const QString linkOwner = row.value(0).toString();
                        const QString linkName = row.value(1).toString();
                        const QString linkHost = row.value(2).toString();
                        if (linkName.isEmpty())
                            continue;
                        MigrationObjectPlan obj;
                        obj.kind = MigrationObjectKind::DbLink;
                        obj.schema = linkOwner.isEmpty() ? effSrcSchema : linkOwner;
                        obj.name = linkName;
                        obj.targetName = (objectConflict == ObjectConflictPolicy::Rename)
                                             ? (linkName + QStringLiteral("_migrated"))
                                             : linkName;
                        obj.objectKey = makeObjectKey(obj.kind, obj.schema, obj.name);
                        if (seenKeys.contains(obj.objectKey))
                            continue;
                        // Never embed passwords or remote usernames in generated DDL.
                        obj.sourceDdl = QStringLiteral("CREATE DATABASE LINK %1 USING '%2';")
                                            .arg(quoteIdentifier(linkName, source.driver), linkHost);
                        obj.convertedDdl = convertObjectDdl(obj.sourceDdl, obj.kind, source.driver, target.driver,
                                                            obj.conversionNotes, obj.conversionStatus);
                        const QStringList linkQuals = collectSourceQualifiers(source, plan.sourceSchemas, obj.schema);
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            obj.convertedDdl, linkQuals, plan.targetSchema,
                            source.driver, target.driver, plan.caseSensitiveMatching);
                        seenKeys.insert(obj.objectKey);
                        allObjects.push_back(std::move(obj));
                    }
                }
            } catch (const std::exception &) {
            }
        }
    }

    // 3. Resolve cross-references (referencedBy) against discovered objects.
    QHash<QString, int> keyToIdx;
    QHash<QString, int> schemaNameToIdx;
    for (int i = 0; i < allObjects.size(); ++i) {
        keyToIdx.insert(allObjects[i].objectKey.toCaseFolded(), i);
        schemaNameToIdx.insert((allObjects[i].schema + QLatin1Char('.') + allObjects[i].name).toCaseFolded(), i);
    }

    for (int i = 0; i < allObjects.size(); ++i) {
        QStringList resolvedDeps;
        QSet<QString> depSeen;
        for (const QString &dep : allObjects[i].dependsOn) {
            int targetIdx = keyToIdx.value(dep.toCaseFolded(), -1);
            if (targetIdx < 0) {
                const int firstColon = dep.indexOf(QLatin1Char(':'));
                const int secondColon = dep.indexOf(QLatin1Char(':'), firstColon + 1);
                if (secondColon > firstColon) {
                    const QString schAndObj = dep.mid(firstColon + 1).replace(QLatin1Char(':'), QLatin1Char('.'));
                    targetIdx = schemaNameToIdx.value(schAndObj.toCaseFolded(), -1);
                }
            }
            if (targetIdx >= 0 && targetIdx != i) {
                const QString canonicalDep = allObjects[targetIdx].objectKey;
                if (!depSeen.contains(canonicalDep)) {
                    depSeen.insert(canonicalDep);
                    resolvedDeps.append(canonicalDep);
                    if (!allObjects[targetIdx].referencedBy.contains(allObjects[i].objectKey))
                        allObjects[targetIdx].referencedBy.append(allObjects[i].objectKey);
                }
            } else if (!depSeen.contains(dep)) {
                depSeen.insert(dep);
                resolvedDeps.append(dep);
            }
        }
        allObjects[i].dependsOn = std::move(resolvedDeps);
    }

    // 4. Sort by migration order: Sequence -> Type -> Table (keeping FK topological order) -> View -> MV -> Function/Procedure/Package -> Trigger -> DbLink.
    std::stable_sort(allObjects.begin(), allObjects.end(),
                     [](const MigrationObjectPlan &a, const MigrationObjectPlan &b) {
                         return objectKindOrderRank(a.kind) < objectKindOrderRank(b.kind);
                     });

    plan.objects = std::move(allObjects);
    if (source.driver != target.driver || isOracleFamily(target.driver) ||
        target.driver == K::Dameng || target.driver == K::Db2 || isPostgresFamily(target.driver)) {
        applyIdentifierCaseAndSchemaPolicy(source, target, plan, plan.identifierCasePolicy, plan.caseSensitiveMatching);
    }
    return plan;
}

bool saveMigrationCheckpoint(const QString &checkpointDir, const MigrationCheckpoint &checkpoint, QString *errorOut) {
    if (checkpointDir.trimmed().isEmpty() || checkpoint.taskId.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("检查点目录或任务 ID 为空");
        return false;
    }

    QDir dir(checkpointDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = QStringLiteral("无法创建检查点目录：%1").arg(checkpointDir);
        return false;
    }

    QJsonObject root;
    root.insert(QStringLiteral("taskId"), checkpoint.taskId);
    root.insert(QStringLiteral("sourceProfileId"), checkpoint.sourceProfileId);
    root.insert(QStringLiteral("targetProfileId"), checkpoint.targetProfileId);
    root.insert(QStringLiteral("sourceSchemas"), QJsonArray::fromStringList(checkpoint.sourceSchemas));
    root.insert(QStringLiteral("targetSchema"), checkpoint.targetSchema);
    root.insert(QStringLiteral("updatedAt"),
                checkpoint.updatedAt.isEmpty() ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate)
                                               : checkpoint.updatedAt);

    QStringList compList(checkpoint.completedObjects.cbegin(), checkpoint.completedObjects.cend());
    std::sort(compList.begin(), compList.end());
    root.insert(QStringLiteral("completedObjects"), QJsonArray::fromStringList(compList));

    QStringList dataCompList(checkpoint.dataCompletedTables.cbegin(), checkpoint.dataCompletedTables.cend());
    std::sort(dataCompList.begin(), dataCompList.end());
    root.insert(QStringLiteral("dataCompletedTables"), QJsonArray::fromStringList(dataCompList));

    QJsonObject tablesObj;
    for (auto it = checkpoint.tables.cbegin(); it != checkpoint.tables.cend(); ++it) {
        const TableCheckpoint &tc = it.value();
        QJsonObject tObj;
        tObj.insert(QStringLiteral("schema"), tc.schema);
        tObj.insert(QStringLiteral("tableName"), tc.tableName);
        tObj.insert(QStringLiteral("migratedRows"), tc.migratedRows);
        tObj.insert(QStringLiteral("lastBatchIndex"), tc.lastBatchIndex);
        tObj.insert(QStringLiteral("status"), tc.status);
        tObj.insert(QStringLiteral("updatedAt"), tc.updatedAt);
        QJsonArray pkArr;
        for (const QVariant &v : tc.lastPkValues)
            pkArr.append(variantToCheckpointJson(v));
        tObj.insert(QStringLiteral("lastPkValues"), pkArr);
        tablesObj.insert(it.key(), tObj);
    }
    root.insert(QStringLiteral("tables"), tablesObj);

    const QString path = checkpointFilePath(checkpointDir, checkpoint.taskId);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("打开检查点文件失败：%1").arg(file.errorString());
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("提交检查点文件失败：%1").arg(file.errorString());
        return false;
    }
    return true;
}

bool loadMigrationCheckpoint(const QString &checkpointDir, const QString &taskId, MigrationCheckpoint &out) {
    if (checkpointDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;
    QFile file(checkpointFilePath(checkpointDir, taskId));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    const QJsonObject root = doc.object();

    out = MigrationCheckpoint{};
    out.taskId = root.value(QStringLiteral("taskId")).toString();
    out.sourceProfileId = root.value(QStringLiteral("sourceProfileId")).toString();
    out.targetProfileId = root.value(QStringLiteral("targetProfileId")).toString();
    out.targetSchema = root.value(QStringLiteral("targetSchema")).toString();
    out.updatedAt = root.value(QStringLiteral("updatedAt")).toString();

    for (const auto &v : root.value(QStringLiteral("sourceSchemas")).toArray())
        out.sourceSchemas.append(v.toString());
    for (const auto &v : root.value(QStringLiteral("completedObjects")).toArray())
        out.completedObjects.insert(v.toString());
    for (const auto &v : root.value(QStringLiteral("dataCompletedTables")).toArray())
        out.dataCompletedTables.insert(v.toString());

    const QJsonObject tablesObj = root.value(QStringLiteral("tables")).toObject();
    for (auto it = tablesObj.begin(); it != tablesObj.end(); ++it) {
        const QJsonObject tObj = it.value().toObject();
        TableCheckpoint tc;
        tc.schema = tObj.value(QStringLiteral("schema")).toString();
        tc.tableName = tObj.value(QStringLiteral("tableName")).toString();
        tc.migratedRows = tObj.value(QStringLiteral("migratedRows")).toVariant().toLongLong();
        tc.lastBatchIndex = tObj.value(QStringLiteral("lastBatchIndex")).toInt();
        tc.status = tObj.value(QStringLiteral("status")).toString();
        tc.updatedAt = tObj.value(QStringLiteral("updatedAt")).toString();
        for (const auto &pv : tObj.value(QStringLiteral("lastPkValues")).toArray())
            tc.lastPkValues.append(checkpointJsonToVariant(pv));
        out.tables.insert(it.key(), std::move(tc));
    }

    return !out.taskId.isEmpty();
}

QVector<MigrationCheckpoint> listMigrationCheckpoints(const QString &checkpointDir) {
    QVector<MigrationCheckpoint> list;
    QDir dir(checkpointDir);
    if (!dir.exists())
        return list;
    const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo &fi : files) {
        MigrationCheckpoint cp;
        if (loadMigrationCheckpoint(checkpointDir, fi.completeBaseName(), cp))
            list.push_back(std::move(cp));
    }
    std::sort(list.begin(), list.end(), [](const MigrationCheckpoint &a, const MigrationCheckpoint &b) {
        return a.updatedAt > b.updatedAt;
    });
    return list;
}

bool deleteMigrationCheckpoint(const QString &checkpointDir, const QString &taskId) {
    if (checkpointDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;
    return QFile::remove(checkpointFilePath(checkpointDir, taskId));
}

MigrationTaskReport runMigrationTask(const ConnectionProfile &source, const ConnectionProfile &target,
                                     MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                     MigrationCheckpoint *checkpoint,
                                     const Cancellation &cancel,
                                     const std::shared_ptr<std::atomic_bool> &pauseFlag,
                                     const MigrationProgressCallback &progress) {
    return runMigrationTaskInternal(source, target, plan, options, nullptr, nullptr, nullptr,
                                    checkpoint, cancel, pauseFlag, progress);
}

MigrationTaskReport remigrateSingleTable(const ConnectionProfile &source, const ConnectionProfile &target,
                                         MigrationTaskPlan &plan, const QString &objectKey,
                                         const MigrationExecutionOptions &options,
                                         MigrationCheckpoint *checkpoint,
                                         const Cancellation &cancel,
                                         const MigrationProgressCallback &progress) {
    MigrationTaskReport errReport;
    errReport.taskId = plan.taskId;
    errReport.sourceName = source.name.trimmed().isEmpty() ? source.database : source.name;
    errReport.targetName = target.name.trimmed().isEmpty() ? target.database : target.name;
    errReport.sourceDriver = source.driver;
    errReport.targetDriver = target.driver;
    errReport.startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    if (cancel && cancel->load()) {
        errReport.cancelled = true;
        errReport.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return errReport;
    }

    if (target.readOnly) {
        MigrationErrorRecord err;
        err.stepId = QStringLiteral("S5");
        err.objectKey = objectKey;
        err.phase = MigrationPhase::DataInsert;
        err.category = MigrationErrorCategory::Permission;
        err.rawMessage = QStringLiteral("目标连接处于只读模式，无法重迁单表");
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        err.suggestedAction = suggestedActionForError(err.category, err.rawMessage);
        errReport.errors.push_back(std::move(err));
        errReport.errorCategoryCounts[MigrationErrorCategory::Permission] = 1;
        errReport.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return errReport;
    }

    int foundIdx = -1;
    for (int i = 0; i < plan.objects.size(); ++i) {
        if (plan.objects[i].kind == MigrationObjectKind::Table &&
            plan.objects[i].objectKey == objectKey) {
            foundIdx = i;
            break;
        }
    }
    if (foundIdx < 0 && !plan.caseSensitiveMatching) {
        for (int i = 0; i < plan.objects.size(); ++i) {
            if (plan.objects[i].kind == MigrationObjectKind::Table &&
                plan.objects[i].objectKey.compare(objectKey, Qt::CaseInsensitive) == 0) {
                foundIdx = i;
                break;
            }
        }
    }

    if (foundIdx < 0) {
        MigrationErrorRecord err;
        err.stepId = QStringLiteral("S5");
        err.objectKey = objectKey;
        err.phase = MigrationPhase::DataInsert;
        err.category = MigrationErrorCategory::MissingDependency;
        err.rawMessage = QStringLiteral("未在迁移计划中找到表对象：%1").arg(objectKey);
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        err.suggestedAction = suggestedActionForError(err.category, err.rawMessage);
        errReport.errors.push_back(std::move(err));
        errReport.errorCategoryCounts[MigrationErrorCategory::MissingDependency] = 1;
        errReport.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return errReport;
    }

    MigrationObjectPlan &obj = plan.objects[foundIdx];
    obj.selected = true;
    const QString effectiveKey = obj.objectKey;
    const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);

    QSet<QString> skipSchemaKeys;
    bool tableExists = false;
    try {
        auto dstDb = connectDatabase(scopedDst);
        tableExists = targetObjectExists(*dstDb, scopedDst, MigrationObjectKind::Table, plan.targetSchema, tgtName, cancel,
                                         plan.caseSensitiveMatching);
        if (tableExists) {
            skipSchemaKeys.insert(effectiveKey);
            CatalogNode tblNode = obj.tablePlan.targetTable;
            tblNode.kind = QStringLiteral("table");
            tblNode.object = tblNode.name = tgtName;
            if (isMySqlFamily(target.driver)) {
                tblNode.database = effTargetSchema;
                tblNode.schema.clear();
            } else {
                tblNode.database = scopedDst.database;
                tblNode.schema = effTargetSchema;
            }
            const QString qTarget = tableQualifiedName(scopedDst, tblNode);

            bool sqliteRestoreFk = false;
            if (isSqliteFamily(target.driver)) {
                const auto fk = dstDb->execute(QStringLiteral("PRAGMA foreign_keys"), {1, 4096, 1024}, cancel);
                if (fk.error.isEmpty() && !fk.rows.isEmpty() && fk.rows.front().value(0).toInt() != 0) {
                    sqliteRestoreFk = true;
                    dstDb->execute(QStringLiteral("PRAGMA foreign_keys=OFF"), {}, cancel);
                }
            }

            if (options.disableTriggersDuringDataLoad) {
                for (const QString &trigSql : buildTriggerToggleSql(target.driver, effTargetSchema, tgtName, {}, false)) {
                    try {
                        dstDb->executeDefinition(trigSql, {}, cancel);
                    } catch (const std::exception &) {
                    }
                }
            }

            const QueryResult delRes = dstDb->execute(QStringLiteral("DELETE FROM ") + qTarget, {}, cancel);
            if (!delRes.error.isEmpty()) {
                // Fallback to TRUNCATE TABLE when DELETE fails or is restricted
                dstDb->execute(QStringLiteral("TRUNCATE TABLE ") + qTarget, {}, cancel);
            }

            if (sqliteRestoreFk) {
                try {
                    dstDb->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
                } catch (...) {
                }
            }
        }
    } catch (const std::exception &) {
    }

    if (checkpoint) {
        if (tableExists)
            checkpoint->completedObjects.insert(effectiveKey);
        else
            checkpoint->completedObjects.remove(effectiveKey);
        checkpoint->dataCompletedTables.remove(effectiveKey);
        TableCheckpoint &tc = checkpoint->tables[effectiveKey];
        tc.schema = obj.schema;
        tc.tableName = obj.name;
        tc.migratedRows = 0;
        tc.lastPkValues.clear();
        tc.lastBatchIndex = 0;
        tc.status = QStringLiteral("in_progress");
        tc.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        if (!options.checkpointDir.trimmed().isEmpty())
            saveMigrationCheckpoint(options.checkpointDir, *checkpoint);
    }

    const QSet<QString> filterKeys{effectiveKey};
    return runMigrationTaskInternal(source, target, plan, options, &filterKeys, nullptr,
                                    tableExists ? &skipSchemaKeys : nullptr,
                                    checkpoint, cancel, {}, progress);
}

MigrationTaskReport retryFailedMigrationObjects(const ConnectionProfile &source, const ConnectionProfile &target,
                                                MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                                const QSet<QString> &objectKeys,
                                                const QVector<MigrationErrorRecord> &previousErrors,
                                                MigrationCheckpoint *checkpoint,
                                                const Cancellation &cancel,
                                                const MigrationProgressCallback &progress) {
    QSet<QString> targetKeys = objectKeys;
    if (targetKeys.isEmpty()) {
        for (const auto &e : previousErrors) {
            if (!e.resolvedManually)
                targetKeys.insert(e.objectKey);
        }
    }

    QHash<QString, int> prevRetryCounts;
    QHash<QString, MigrationPhase> prevFailurePhases;
    for (const auto &e : previousErrors) {
        if (!targetKeys.contains(e.objectKey))
            continue;
        prevRetryCounts[e.objectKey] = qMax(prevRetryCounts.value(e.objectKey, 0), e.retryCount);
        prevFailurePhases[e.objectKey] = e.phase;
    }

    QSet<QString> skipSchemaKeys;
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    std::unique_ptr<Database> dstDbHandle;

    for (auto &obj : plan.objects) {
        const QString dataKey = makeObjectKey(MigrationObjectKind::TableData, obj.schema, obj.name);
        const bool directHit = targetKeys.contains(obj.objectKey);
        const bool dataHit = (obj.kind == MigrationObjectKind::Table && targetKeys.contains(dataKey));
        bool subHit = false;
        if (obj.kind == MigrationObjectKind::Table) {
            for (auto &sub : obj.subObjects) {
                if (targetKeys.contains(sub.objectKey)) {
                    sub.selected = true;
                    subHit = true;
                }
            }
        }
        if (!directHit && !dataHit && !subHit)
            continue;

        obj.selected = true;
        if (dataHit)
            obj.migrateData = true;

        MigrationPhase failPhase = prevFailurePhases.value(obj.objectKey, MigrationPhase::SchemaCreate);
        if (dataHit || (!prevFailurePhases.contains(obj.objectKey) && prevFailurePhases.contains(dataKey)))
            failPhase = prevFailurePhases.value(dataKey, MigrationPhase::DataInsert);

        if (failPhase == MigrationPhase::DataInsert && obj.kind == MigrationObjectKind::Table && (directHit || dataHit)) {
            // Yashan-style recovery: clear target table data without dropping/recreating schema.
            skipSchemaKeys.insert(obj.objectKey);
            if (checkpoint) {
                checkpoint->completedObjects.insert(obj.objectKey);
                checkpoint->dataCompletedTables.remove(obj.objectKey);
                checkpoint->tables.remove(obj.objectKey);
            }
            try {
                if (!dstDbHandle)
                    dstDbHandle = connectDatabase(scopedDst);
                CatalogNode tblNode = obj.tablePlan.targetTable;
                const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
                if (tblNode.object.isEmpty()) {
                    tblNode.kind = QStringLiteral("table");
                    tblNode.object = tblNode.name = tgtName;
                    if (isMySqlFamily(target.driver))
                        tblNode.database = effectiveSchemaName(target, plan.targetSchema);
                    else
                        tblNode.schema = effectiveSchemaName(target, plan.targetSchema);
                } else {
                    tblNode.object = tblNode.name = tgtName;
                }
                const QString qTarget = tableQualifiedName(scopedDst, tblNode);
                dstDbHandle->execute(QStringLiteral("DELETE FROM ") + qTarget, {}, cancel);
            } catch (const std::exception &) {
            }
        } else if (directHit) {
            if (checkpoint) {
                checkpoint->completedObjects.remove(obj.objectKey);
                checkpoint->dataCompletedTables.remove(obj.objectKey);
                checkpoint->tables.remove(obj.objectKey);
            }
        }
    }
    dstDbHandle.reset();

    return runMigrationTaskInternal(source, target, plan, options, &targetKeys, &prevRetryCounts, &skipSchemaKeys,
                                    checkpoint, cancel, {}, progress);
}

QString exportFailedObjectsSql(const MigrationTaskPlan &plan, const QVector<MigrationErrorRecord> &errors,
                               const QSet<QString> &selectedKeys) {
    QHash<QString, MigrationErrorRecord> errorByKey;
    for (const auto &e : errors) {
        if (!selectedKeys.isEmpty() && !selectedKeys.contains(e.objectKey))
            continue;
        if (!errorByKey.contains(e.objectKey))
            errorByKey.insert(e.objectKey, e);
    }

    QStringList blocks;
    QSet<QString> exported;
    for (const auto &obj : plan.objects) {
        if (errorByKey.contains(obj.objectKey) && !exported.contains(obj.objectKey)) {
            exported.insert(obj.objectKey);
            const auto &err = errorByKey.value(obj.objectKey);
            QString ddl = obj.activeTargetDdl().trimmed();
            if (!ddl.isEmpty() && !ddl.endsWith(QLatin1Char(';')))
                ddl.append(QLatin1Char(';'));
            QString block = QStringLiteral("-- Object: %1.%2 (%3)\n-- Phase: %4 | Category: %5\n-- Error: %6\n%7")
                                .arg(obj.schema,
                                     obj.targetName.isEmpty() ? obj.name : obj.targetName,
                                     migrationObjectKindLabel(obj.kind),
                                     migrationPhaseLabel(err.phase),
                                     migrationErrorCategoryLabel(err.category),
                                     err.rawMessage.simplified(),
                                     ddl);
            blocks.append(block);
        }
        for (const auto &sub : obj.subObjects) {
            if (!errorByKey.contains(sub.objectKey) || exported.contains(sub.objectKey))
                continue;
            exported.insert(sub.objectKey);
            const auto &err = errorByKey.value(sub.objectKey);
            QString ddl = sub.activeTargetDdl().trimmed();
            if (!ddl.isEmpty() && !ddl.endsWith(QLatin1Char(';')))
                ddl.append(QLatin1Char(';'));
            QString block = QStringLiteral("-- Object: %1.%2.%3 (%4)\n-- Phase: %5 | Category: %6\n-- Error: %7\n%8")
                                .arg(obj.schema, obj.name, sub.targetName.isEmpty() ? sub.name : sub.targetName,
                                     migrationObjectKindLabel(sub.kind),
                                     migrationPhaseLabel(err.phase),
                                     migrationErrorCategoryLabel(err.category),
                                     err.rawMessage.simplified(),
                                     ddl);
            blocks.append(block);
        }
    }

    for (auto it = errorByKey.cbegin(); it != errorByKey.cend(); ++it) {
        if (exported.contains(it.key()))
            continue;
        const auto &err = it.value();
        QString sql = err.failedSql.trimmed();
        if (!sql.isEmpty() && !sql.endsWith(QLatin1Char(';')))
            sql.append(QLatin1Char(';'));
        blocks.append(QStringLiteral("-- Object: %1.%2\n-- Error: %3\n%4")
                          .arg(err.schema, err.objectName, err.rawMessage.simplified(), sql));
    }

    return blocks.join(QStringLiteral("\n\n"));
}

QJsonArray buildAiRoutineConversionMessages(const AiConversionContext &ctx) {
    const QString systemPrompt = QStringLiteral(
        "你是资深异构数据库迁移与 SQL/PLSQL 专家。请将源库例程/触发器/视图定义转换为目标数据库方言。\n"
        "严格要求：\n"
        "1. 保持业务逻辑、参数语义、空值行为和事务边界等价；\n"
        "2. 只输出单个 JSON 对象，不要包含额外解释，结构如下：\n"
        "{\n"
        "  \"converted_code\": \"目标库完整可执行 DDL\",\n"
        "  \"changes\": [{\"source_snippet\": \"原片段\", \"target_snippet\": \"目标片段\", \"reason\": \"修改原因\"}],\n"
        "  \"risks\": [\"潜在行为差异或人工注意事项\"],\n"
        "  \"confidence\": \"高\" | \"中\" | \"低\"\n"
        "}");

    QJsonObject userPayload;
    userPayload.insert(QStringLiteral("sourceDialect"), databaseKindName(ctx.sourceKind));
    userPayload.insert(QStringLiteral("sourceVersion"), ctx.sourceVersion);
    userPayload.insert(QStringLiteral("targetDialect"), databaseKindName(ctx.targetKind));
    userPayload.insert(QStringLiteral("targetVersion"), ctx.targetVersion);
    userPayload.insert(QStringLiteral("objectKind"), migrationObjectKindKey(ctx.kind));
    userPayload.insert(QStringLiteral("schema"), ctx.schema);
    userPayload.insert(QStringLiteral("objectName"), ctx.objectName);
    userPayload.insert(QStringLiteral("callsObjects"), QJsonArray::fromStringList(ctx.callsObjects));
    userPayload.insert(QStringLiteral("calledByObjects"), QJsonArray::fromStringList(ctx.calledByObjects));
    userPayload.insert(QStringLiteral("knownRuleNotes"), QJsonArray::fromStringList(ctx.knownRuleNotes));
    userPayload.insert(QStringLiteral("sourceDdl"), ctx.sourceDdl);
    if (!ctx.previousCompileError.trimmed().isEmpty()) {
        userPayload.insert(QStringLiteral("previousAttemptDdl"), ctx.previousAttemptDdl);
        userPayload.insert(QStringLiteral("previousCompileError"), ctx.previousCompileError);
        userPayload.insert(QStringLiteral("instruction"),
                           QStringLiteral("上一次生成的代码在目标库编译失败，请结合编译报错修正目标 DDL。"));
    }

    QJsonArray messages;
    messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("system")},
        {QStringLiteral("content"), systemPrompt}
    });
    messages.append(QJsonObject{
        {QStringLiteral("role"), QStringLiteral("user")},
        {QStringLiteral("content"), QString::fromUtf8(QJsonDocument(userPayload).toJson(QJsonDocument::Indented))}
    });
    return messages;
}

bool parseAiRoutineConversionResponse(const QString &rawText, AiConversionSuggestion &out) {
    out = AiConversionSuggestion{};
    out.rawResponse = rawText;

    const QString trimmed = rawText.trimmed();
    if (trimmed.isEmpty())
        return false;

    auto tryParseJsonObj = [&](const QString &jsonCandidate) -> bool {
        const QJsonDocument doc = QJsonDocument::fromJson(jsonCandidate.toUtf8());
        if (!doc.isObject())
            return false;
        const QJsonObject obj = doc.object();
        QString code = obj.value(QStringLiteral("converted_code")).toString();
        if (code.isEmpty())
            code = obj.value(QStringLiteral("convertedCode")).toString();
        if (code.isEmpty())
            code = obj.value(QStringLiteral("sql")).toString();
        if (code.trimmed().isEmpty())
            return false;

        out.convertedCode = code.trimmed();
        for (const auto &chVal : obj.value(QStringLiteral("changes")).toArray()) {
            const QJsonObject chObj = chVal.toObject();
            AiConversionChange ch;
            ch.sourceSnippet = chObj.value(QStringLiteral("source_snippet")).toString();
            if (ch.sourceSnippet.isEmpty())
                ch.sourceSnippet = chObj.value(QStringLiteral("sourceSnippet")).toString();
            ch.targetSnippet = chObj.value(QStringLiteral("target_snippet")).toString();
            if (ch.targetSnippet.isEmpty())
                ch.targetSnippet = chObj.value(QStringLiteral("targetSnippet")).toString();
            ch.reason = chObj.value(QStringLiteral("reason")).toString();
            ch.accepted = true;
            if (!ch.sourceSnippet.isEmpty() || !ch.targetSnippet.isEmpty() || !ch.reason.isEmpty())
                out.changes.push_back(std::move(ch));
        }
        for (const auto &rVal : obj.value(QStringLiteral("risks")).toArray()) {
            const QString r = rVal.toString().trimmed();
            if (!r.isEmpty())
                out.risks.append(r);
        }
        const QString conf = obj.value(QStringLiteral("confidence")).toString().trimmed();
        if (conf == QStringLiteral("高") || conf == QStringLiteral("中") || conf == QStringLiteral("低"))
            out.confidence = conf;
        else if (conf.compare(QStringLiteral("high"), Qt::CaseInsensitive) == 0)
            out.confidence = QStringLiteral("高");
        else if (conf.compare(QStringLiteral("low"), Qt::CaseInsensitive) == 0)
            out.confidence = QStringLiteral("低");
        else
            out.confidence = QStringLiteral("中");
        return true;
    };

    if (tryParseJsonObj(trimmed))
        return true;

    static const QRegularExpression jsonFenceRx(QStringLiteral("```(?:json)?\\s*\\n([\\s\\S]*?)\\n```"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (const auto m = jsonFenceRx.match(trimmed); m.hasMatch()) {
        if (tryParseJsonObj(m.captured(1).trimmed()))
            return true;
    }

    const int firstBrace = trimmed.indexOf(QLatin1Char('{'));
    const int lastBrace = trimmed.lastIndexOf(QLatin1Char('}'));
    if (firstBrace >= 0 && lastBrace > firstBrace) {
        if (tryParseJsonObj(trimmed.mid(firstBrace, lastBrace - firstBrace + 1)))
            return true;
    }

    static const QRegularExpression sqlFenceRx(QStringLiteral("```(?:sql)?\\s*\\n([\\s\\S]*?)\\n```"),
                                               QRegularExpression::CaseInsensitiveOption);
    if (const auto m = sqlFenceRx.match(trimmed); m.hasMatch()) {
        const QString sql = m.captured(1).trimmed();
        if (!sql.isEmpty()) {
            out.convertedCode = sql;
            out.confidence = QStringLiteral("低");
            out.risks << QStringLiteral("模型返回纯 SQL 代码块而非结构化 JSON，请人工复核");
            return true;
        }
    }

    return false;
}

AiConversionSuggestion runRuleBasedRoutineConversion(const AiConversionContext &ctx) {
    AiConversionSuggestion out;
    DdlConversionStatus status = DdlConversionStatus::AutoSuccess;
    out.convertedCode = convertObjectDdl(ctx.sourceDdl, ctx.kind, ctx.sourceKind, ctx.targetKind, out.risks, status);
    if (!out.convertedCode.isEmpty() && out.convertedCode != ctx.sourceDdl.trimmed()) {
        out.changes.push_back({ctx.sourceDdl.left(120), out.convertedCode.left(120),
                               QStringLiteral("通过迁移 IR 生成目标对象定义"), true});
    }
    if (status == DdlConversionStatus::ManualRequired || out.convertedCode.isEmpty())
        out.confidence = QStringLiteral("低");
    else if (status == DdlConversionStatus::Warning)
        out.confidence = QStringLiteral("中");
    else
        out.confidence = QStringLiteral("高");
    return out;
}

SingleObjectExecutionResult executeSingleObjectDdl(const ConnectionProfile &target, const QString &targetSchema,
                                                   const QString &ddl, MigrationObjectKind kind,
                                                   const QString &objectName, ObjectConflictPolicy conflict,
                                                   const Cancellation &cancel) {
    SingleObjectExecutionResult res;
    if (target.readOnly) {
        res.errorMessage = QStringLiteral("目标连接处于只读模式，禁止执行 DDL");
        return res;
    }
    if (ddl.trimmed().isEmpty()) {
        res.errorMessage = QStringLiteral("目标 DDL 为空");
        return res;
    }

    const ConnectionProfile scopedDst = scopedProfileForSchema(target, targetSchema);
    try {
        auto db = connectDatabase(scopedDst);
        if (conflict == ObjectConflictPolicy::Overwrite && !objectName.trimmed().isEmpty()) {
            if (targetObjectExists(*db, scopedDst, kind, targetSchema, objectName, cancel)) {
                const QString dropSql = buildDropObjectSql(scopedDst, kind, targetSchema, objectName);
                if (!dropSql.isEmpty())
                    db->executeDefinition(dropSql, {}, cancel);
            }
        }

        const QStringList stmts = splitExecutableStatements(ddl, kind, target.driver);
        QStringList executed;
        for (const QString &stmt : stmts) {
            executed.append(stmt);
            const QueryResult qr = db->executeDefinition(stmt, {}, cancel);
            if (qr.cancelled || (cancel && cancel->load())) {
                res.executedSql = executed.join(QStringLiteral(";\n"));
                res.errorMessage = QStringLiteral("执行已取消");
                return res;
            }
            if (!qr.error.isEmpty()) {
                res.executedSql = stmt;
                res.errorCode = extractMigrationErrorCode(qr.error);
                res.errorMessage = qr.error;
                return res;
            }
        }
        res.ok = true;
        res.executedSql = executed.join(QStringLiteral(";\n"));
        return res;
    } catch (const std::exception &e) {
        res.executedSql = ddl.trimmed();
        res.errorMessage = QString::fromUtf8(e.what());
        res.errorCode = extractMigrationErrorCode(res.errorMessage);
        return res;
    }
}

PostMigrationVerification runPostMigrationVerification(const ConnectionProfile &source,
                                                       const ConnectionProfile &target,
                                                       const MigrationTaskPlan &plan,
                                                       int sampleRows,
                                                       const Cancellation &cancel) {
    PostMigrationVerification out;
    if (cancel && cancel->load())
        return out;

    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    auto dstDb = connectDatabase(scopedDst);
    QHash<QString, std::shared_ptr<Database>> srcDbBySchema;
    auto getSrcDb = [&](const QString &schema) -> Database & {
        const QString eff = effectiveSchemaName(source, schema);
        auto it = srcDbBySchema.find(eff);
        if (it != srcDbBySchema.end())
            return *it.value();
        std::shared_ptr<Database> db(connectDatabase(scopedProfileForSchema(source, eff)).release());
        auto *ptr = db.get();
        srcDbBySchema.insert(eff, std::move(db));
        return *ptr;
    };

    QMap<MigrationObjectKind, QPair<int, int>> counts;
    const int boundedSample = qBound(0, sampleRows, 200);
    const Qt::CaseSensitivity matchCs = plan.caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;

    for (const auto &obj : plan.objects) {
        if (!obj.selected)
            continue;
        if (cancel && cancel->load())
            break;

        const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        auto &pair = counts[obj.kind];
        ++pair.first;

        const bool exists = targetObjectExists(
            *dstDb, scopedDst, obj.kind, plan.targetSchema, tgtName, cancel, plan.caseSensitiveMatching);
        if (exists)
            ++pair.second;

        if (obj.kind == MigrationObjectKind::Table) {
            TableRowCountCheck rcc;
            rcc.schema = obj.schema;
            rcc.tableName = tgtName;

            const QString effSrcSchema = effectiveSchemaName(source, obj.schema);
            const ConnectionProfile scopedSrc = scopedProfileForSchema(source, effSrcSchema);
            Database &srcDb = getSrcDb(obj.schema);

            CatalogNode srcNode = obj.tablePlan.sourceTable;
            if (srcNode.object.isEmpty()) {
                srcNode.kind = QStringLiteral("table");
                srcNode.object = srcNode.name = obj.name;
                srcNode.schema = effSrcSchema;
                srcNode.database = scopedSrc.database;
            }
            CatalogNode dstNode = obj.tablePlan.targetTable;
            if (dstNode.object.isEmpty()) {
                dstNode.kind = QStringLiteral("table");
                dstNode.object = dstNode.name = tgtName;
                if (isMySqlFamily(target.driver))
                    dstNode.database = effectiveSchemaName(target, plan.targetSchema);
                else
                    dstNode.schema = effectiveSchemaName(target, plan.targetSchema);
            } else {
                dstNode.object = dstNode.name = tgtName;
            }

            try {
                rcc.sourceRows = queryTableRowCountSafe(srcDb, scopedSrc, srcNode, obj.whereFilter, cancel);
            } catch (const std::exception &) {
                rcc.sourceRows = obj.rowCount;
            }
            if (exists) {
                try {
                    rcc.targetRows = queryTableRowCountSafe(*dstDb, scopedDst, dstNode, {}, cancel);
                } catch (const std::exception &) {
                    rcc.targetRows = 0;
                }
            }
            rcc.matched = exists && (rcc.sourceRows == rcc.targetRows);
            if (!rcc.matched) {
                out.warnings << QStringLiteral("表 %1 行数校验不一致（源 %2，目标 %3）")
                                    .arg(tgtName)
                                    .arg(rcc.sourceRows)
                                    .arg(rcc.targetRows);
            }
            out.rowCounts.push_back(std::move(rcc));

            // Sampled PK data verification
            if (boundedSample > 0 && exists && obj.hasPrimaryKey && !obj.primaryKeyColumns.isEmpty() &&
                !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                SampledDataDiff diff;
                diff.schema = obj.schema;
                diff.tableName = tgtName;

                const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
                    obj, obj.tablePlan.targetDefinition, source.driver, target.driver, plan.caseSensitiveMatching);
                const QStringList &srcCols = resolvedCols.srcQuotedCols;
                const QStringList &dstCols = resolvedCols.dstQuotedCols;
                const QStringList &srcPkCols = resolvedCols.srcPkQuoted;
                const QStringList &dstPkCols = resolvedCols.dstPkQuoted;
                const QVector<int> &pkPositions = resolvedCols.pkColIndices;

                if (!srcCols.isEmpty() && !srcPkCols.isEmpty()) {
                    QStringList whereParts;
                    if (!obj.whereFilter.trimmed().isEmpty())
                        whereParts.append(QStringLiteral("(") + obj.whereFilter.trimmed() + QStringLiteral(")"));
                    const QString sampleSql = buildFilteredPagedSelectSql(
                        scopedSrc, srcNode, srcCols, srcPkCols, whereParts, 0, boundedSample);
                    try {
                        const QueryResult srcSample = srcDb.execute(
                            sampleSql, {boundedSample + 1, 8 * 1024 * 1024, 1048576}, cancel);
                        if (srcSample.error.isEmpty()) {
                            for (const auto &sRow : srcSample.rows) {
                                if (cancel && cancel->load())
                                    break;
                                ++diff.sampledRows;
                                QStringList conds;
                                for (int i = 0; i < pkPositions.size(); ++i) {
                                    const QVariant pkVal = sRow.value(pkPositions[i]);
                                    conds.append(QStringLiteral("%1 = %2")
                                                     .arg(dstPkCols[i], formatSqlLiteralValue(pkVal, target.driver)));
                                }
                                const QString lookupSql = QStringLiteral("SELECT %1 FROM %2 WHERE %3")
                                                              .arg(dstCols.join(QStringLiteral(", ")),
                                                                   tableQualifiedName(scopedDst, dstNode),
                                                                   conds.join(QStringLiteral(" AND ")));
                                const QueryResult dstRowRes = dstDb->execute(lookupSql, {2, 1024 * 1024, 1048576}, cancel);
                                if (!dstRowRes.error.isEmpty() || dstRowRes.rows.isEmpty()) {
                                    ++diff.mismatchedRows;
                                    if (diff.mismatchExamples.size() < 5)
                                        diff.mismatchExamples.append(QStringLiteral("目标缺失主键行：%1").arg(conds.join(QStringLiteral(", "))));
                                    continue;
                                }
                                const auto &dRow = dstRowRes.rows.front();
                                bool rowMatch = true;
                                for (int c = 0; c < srcCols.size(); ++c) {
                                    if (!compareNormalizedVariants(sRow.value(c), dRow.value(c))) {
                                        rowMatch = false;
                                        if (diff.mismatchExamples.size() < 5) {
                                            diff.mismatchExamples.append(
                                                QStringLiteral("行(%1) 字段#%2 不一致：源=%3, 目标=%4")
                                                    .arg(conds.join(QStringLiteral(", ")))
                                                    .arg(c)
                                                    .arg(sRow.value(c).toString().left(64),
                                                         dRow.value(c).toString().left(64)));
                                        }
                                        break;
                                    }
                                }
                                if (!rowMatch)
                                    ++diff.mismatchedRows;
                            }
                        }
                    } catch (const std::exception &) {
                    }
                }
                out.sampledDiffs.push_back(std::move(diff));
            }

            // Foreign key integrity check on target
            QVector<TableObject> expectedFks;
            for (const auto &tobj : obj.tablePlan.targetDefinition.objects) {
                if (tobj.kind == TableObjectKind::ForeignKey)
                    expectedFks.push_back(tobj);
            }
            if (!expectedFks.isEmpty()) {
                QVector<QPair<QString, QString>> foundFks; // (constraintName, referenceTable)
                if (exists) {
                    const K tk = target.driver;
                    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
                    try {
                        QString fkQuery;
                        if (isSqliteFamily(tk)) {
                            fkQuery = QStringLiteral("PRAGMA %1.foreign_key_list(%2)")
                                          .arg(quoteIdentifier(effTargetSchema, tk),
                                               quoteIdentifier(tgtName, tk));
                        } else if (isMySqlFamily(tk)) {
                            const QString schExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("tc.TABLE_SCHEMA = %1")
                                                        : QStringLiteral("LOWER(tc.TABLE_SCHEMA) = LOWER(%1)");
                            const QString tblExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("tc.TABLE_NAME = %2")
                                                        : QStringLiteral("LOWER(tc.TABLE_NAME) = LOWER(%2)");
                            fkQuery = QStringLiteral(
                                "SELECT tc.CONSTRAINT_NAME, COALESCE(kcu.REFERENCED_TABLE_NAME, ''), tc.TABLE_NAME "
                                "FROM information_schema.TABLE_CONSTRAINTS tc "
                                "LEFT JOIN information_schema.KEY_COLUMN_USAGE kcu "
                                "ON kcu.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA "
                                "AND kcu.TABLE_NAME = tc.TABLE_NAME "
                                "AND kcu.CONSTRAINT_NAME = tc.CONSTRAINT_NAME "
                                "WHERE tc.CONSTRAINT_TYPE = 'FOREIGN KEY' "
                                "AND %1 AND %2")
                                          .arg(schExpr.arg(sqlStringLiteral(effTargetSchema, tk)),
                                               tblExpr.arg(sqlStringLiteral(tgtName, tk)));
                        } else if (isPostgresFamily(tk)) {
                            const QString schExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("nsp.nspname = %1")
                                                        : QStringLiteral("LOWER(nsp.nspname) = LOWER(%1)");
                            const QString tblExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("rel.relname = %2")
                                                        : QStringLiteral("LOWER(rel.relname) = LOWER(%2)");
                            fkQuery = QStringLiteral(
                                "SELECT con.conname, COALESCE(ref.relname, ''), rel.relname "
                                "FROM pg_catalog.pg_constraint con "
                                "JOIN pg_catalog.pg_class rel ON rel.oid = con.conrelid "
                                "JOIN pg_catalog.pg_namespace nsp ON nsp.oid = rel.relnamespace "
                                "LEFT JOIN pg_catalog.pg_class ref ON ref.oid = con.confrelid "
                                "WHERE con.contype = 'f' AND %1 AND %2")
                                          .arg(schExpr.arg(sqlStringLiteral(effTargetSchema, tk)),
                                               tblExpr.arg(sqlStringLiteral(tgtName, tk)));
                        } else if (isOracleFamily(tk) || tk == K::Dameng) {
                            const QString schLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? effTargetSchema : effTargetSchema.toUpper(), tk);
                            const QString tblLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? tgtName : tgtName.toUpper(), tk);
                            fkQuery = QStringLiteral(
                                "SELECT c.constraint_name, COALESCE(r.table_name, ''), c.table_name "
                                "FROM all_constraints c "
                                "LEFT JOIN all_constraints r ON r.owner = c.r_owner AND r.constraint_name = c.r_constraint_name "
                                "WHERE c.constraint_type = 'R' AND %1 AND %2")
                                          .arg(plan.caseSensitiveMatching
                                                   ? QStringLiteral("c.owner = %1").arg(schLit)
                                                   : QStringLiteral("UPPER(c.owner) = UPPER(%1)").arg(schLit),
                                               plan.caseSensitiveMatching
                                                   ? QStringLiteral("c.table_name = %1").arg(tblLit)
                                                   : QStringLiteral("UPPER(c.table_name) = UPPER(%1)").arg(tblLit));
                        } else if (tk == K::SQLServer) {
                            const QString schExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("s.name = %1")
                                                        : QStringLiteral("LOWER(s.name) = LOWER(%1)");
                            const QString tblExpr = plan.caseSensitiveMatching
                                                        ? QStringLiteral("t.name = %2")
                                                        : QStringLiteral("LOWER(t.name) = LOWER(%2)");
                            fkQuery = QStringLiteral(
                                "SELECT fk.name, COALESCE(rt.name, ''), t.name "
                                "FROM sys.foreign_keys fk "
                                "JOIN sys.tables t ON t.object_id = fk.parent_object_id "
                                "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                                "LEFT JOIN sys.tables rt ON rt.object_id = fk.referenced_object_id "
                                "WHERE %1 AND %2")
                                          .arg(schExpr.arg(sqlStringLiteral(effTargetSchema, tk)),
                                               tblExpr.arg(sqlStringLiteral(tgtName, tk)));
                        } else if (tk == K::Db2) {
                            const QString schLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? effTargetSchema : effTargetSchema.toUpper(), tk);
                            const QString tblLit = sqlStringLiteral(
                                plan.caseSensitiveMatching ? tgtName : tgtName.toUpper(), tk);
                            fkQuery = QStringLiteral(
                                "SELECT tc.CONSTNAME, COALESCE(rc.REFTABNAME, ''), tc.TABNAME "
                                "FROM SYSCAT.TABCONST tc "
                                "LEFT JOIN SYSCAT.REFERENCES rc ON rc.TABSCHEMA = tc.TABSCHEMA "
                                "AND rc.TABNAME = tc.TABNAME AND rc.CONSTNAME = tc.CONSTNAME "
                                "WHERE tc.TYPE = 'F' AND %1 AND %2")
                                          .arg(plan.caseSensitiveMatching
                                                   ? QStringLiteral("tc.TABSCHEMA = %1").arg(schLit)
                                                   : QStringLiteral("UPPER(tc.TABSCHEMA) = UPPER(%1)").arg(schLit),
                                               plan.caseSensitiveMatching
                                                   ? QStringLiteral("tc.TABNAME = %1").arg(tblLit)
                                                   : QStringLiteral("UPPER(tc.TABNAME) = UPPER(%1)").arg(tblLit));
                        }

                        if (!fkQuery.isEmpty()) {
                            const QueryResult fkRes = dstDb->execute(fkQuery, {1024, 4 * 1024 * 1024, 65536}, cancel);
                            if (fkRes.error.isEmpty()) {
                                for (const auto &row : fkRes.rows) {
                                    if (isSqliteFamily(tk)) {
                                        foundFks.append({QString{}, row.value(2).toString()});
                                    } else {
                                        const QString rowTbl = row.value(2).toString();
                                        if (!rowTbl.isEmpty() && rowTbl.compare(tgtName, matchCs) != 0)
                                            continue;
                                        foundFks.append({row.value(0).toString(), row.value(1).toString()});
                                    }
                                }
                            }
                        }
                    } catch (const std::exception &) {
                    }
                }

                for (const auto &expFk : expectedFks) {
                    ForeignKeyIntegrityCheck fkc;
                    fkc.schema = obj.schema;
                    fkc.tableName = tgtName;
                    fkc.constraintName = expFk.name;
                    fkc.referenceTable = expFk.referenceTable;

                    bool matched = false;
                    for (const auto &found : foundFks) {
                        if (!expFk.name.isEmpty() && !found.first.isEmpty() &&
                            found.first.compare(expFk.name, matchCs) == 0) {
                            matched = true;
                            break;
                        }
                        if (!expFk.referenceTable.isEmpty() &&
                            found.second.compare(expFk.referenceTable, matchCs) == 0) {
                            matched = true;
                            break;
                        }
                    }
                    fkc.existsInTarget = exists && matched;
                    fkc.detail = fkc.existsInTarget
                                     ? QStringLiteral("目标外键约束已存在")
                                     : QStringLiteral("目标库缺少外键约束（引用 %1）").arg(expFk.referenceTable);
                    if (!fkc.existsInTarget) {
                        out.warnings << QStringLiteral("表 %1 外键 %2（引用 %3）在目标库未就绪")
                                            .arg(tgtName,
                                                 expFk.name.isEmpty() ? QStringLiteral("<unnamed>") : expFk.name,
                                                 expFk.referenceTable);
                    }
                    out.foreignKeyChecks.push_back(std::move(fkc));
                }
            }
        } else if (obj.kind == MigrationObjectKind::View ||
                   obj.kind == MigrationObjectKind::MaterializedView ||
                   obj.kind == MigrationObjectKind::Function ||
                   obj.kind == MigrationObjectKind::Procedure ||
                   obj.kind == MigrationObjectKind::Trigger ||
                   obj.kind == MigrationObjectKind::Package) {
            RoutineCompileCheck rcc;
            rcc.schema = obj.schema;
            rcc.objectName = tgtName;
            rcc.kind = obj.kind;
            rcc.valid = exists;
            rcc.statusText = exists ? QStringLiteral("已存在") : QStringLiteral("缺失");

            if (exists) {
                const K tk = target.driver;
                const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
                try {
                    if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
                        CatalogNode vNode;
                        vNode.kind = migrationObjectKindKey(obj.kind);
                        vNode.object = vNode.name = tgtName;
                        if (isMySqlFamily(tk))
                            vNode.database = effTargetSchema;
                        else
                            vNode.schema = effTargetSchema;
                        const QueryResult vr = dstDb->execute(
                            QStringLiteral("SELECT * FROM ") + tableQualifiedName(scopedDst, vNode) + QStringLiteral(" WHERE 1=0"),
                            {1, 4096, 256}, cancel);
                        if (!vr.error.isEmpty()) {
                            rcc.valid = false;
                            rcc.statusText = QStringLiteral("视图失效：%1").arg(vr.error);
                        } else {
                            rcc.statusText = QStringLiteral("VALID");
                        }
                    } else if (isOracleFamily(tk) || tk == K::Dameng) {
                        const QString schLit = sqlStringLiteral(
                            plan.caseSensitiveMatching ? effTargetSchema : effTargetSchema.toUpper(), tk);
                        const QString objLit = sqlStringLiteral(
                            plan.caseSensitiveMatching ? tgtName : tgtName.toUpper(), tk);
                        const QString statusSql = plan.caseSensitiveMatching
                                                      ? QStringLiteral("SELECT status FROM all_objects WHERE owner=%1 AND object_name=%2").arg(schLit, objLit)
                                                      : QStringLiteral("SELECT status FROM all_objects WHERE UPPER(owner)=UPPER(%1) AND UPPER(object_name)=UPPER(%2)").arg(schLit, objLit);
                        const QueryResult sr = dstDb->execute(statusSql, {2, 4096, 256}, cancel);
                        if (sr.error.isEmpty() && !sr.rows.isEmpty()) {
                            const QString st = sr.rows.front().value(0).toString().toUpper();
                            rcc.valid = (st == QLatin1String("VALID"));
                            rcc.statusText = st;
                        }
                    } else if (isSqliteFamily(tk)) {
                        rcc.statusText = QStringLiteral("VALID");
                    } else {
                        rcc.statusText = QStringLiteral("VALID");
                    }
                } catch (const std::exception &e) {
                    rcc.valid = false;
                    rcc.statusText = QString::fromUtf8(e.what());
                }
            }
            if (!rcc.valid) {
                out.warnings << QStringLiteral("%1 %2 编译或校验未通过：%3")
                                    .arg(migrationObjectKindLabel(obj.kind), tgtName, rcc.statusText);
            }
            out.routineChecks.push_back(std::move(rcc));
        }
    }

    for (auto it = counts.cbegin(); it != counts.cend(); ++it) {
        ObjectCountCheck occ;
        occ.kind = it.key();
        occ.sourceCount = it.value().first;
        occ.targetCount = it.value().second;
        out.objectCounts.push_back(std::move(occ));
    }

    return out;
}

QString renderMigrationReportHtml(const MigrationTaskReport &report) {
    auto esc = [](const QString &s) { return s.toHtmlEscaped(); };
    const QString stateText = report.cancelled ? QStringLiteral("已取消")
                                               : (report.paused ? QStringLiteral("已暂停（可断点续传）")
                                                                : (report.errors.isEmpty() ? QStringLiteral("全部成功") : QStringLiteral("完成（含失败项）")));

    QString html;
    html.reserve(16384);
    html += QStringLiteral(
        "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"UTF-8\">"
        "<title>Quesail 异构数据库迁移报告</title>"
        "<style>"
        "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:28px;color:#1f2328;background:#fff;}"
        "h1{font-size:20px;margin:0 0 8px 0;} h2{font-size:15px;margin:22px 0 8px 0;border-bottom:1px solid #d0d7de;padding-bottom:4px;}"
        ".meta{color:#57606a;font-size:12px;margin-bottom:16px;}"
        ".grid{display:grid;grid-template-columns:repeat(4,1fr);gap:10px;margin-bottom:16px;}"
        ".card{border:1px solid #d0d7de;border-radius:6px;padding:10px 12px;background:#f6f8fa;}"
        ".card .k{font-size:11px;color:#57606a;} .card .v{font-size:16px;font-weight:600;margin-top:4px;}"
        "table{width:100%;border-collapse:collapse;font-size:12px;margin-bottom:14px;}"
        "th,td{border:1px solid #d0d7de;padding:6px 8px;text-align:left;vertical-align:top;}"
        "th{background:#f6f8fa;font-weight:600;}"
        ".ok{color:#1a7f37;font-weight:600;} .warn{color:#9a6700;font-weight:600;} .err{color:#cf222e;font-weight:600;}"
        "code{background:#f6f8fa;padding:1px 4px;border-radius:3px;font-family:ui-monospace,monospace;font-size:11px;}"
        "</style></head><body>");

    html += QStringLiteral("<h1>Quesail 数据库迁移报告</h1>");
    html += QStringLiteral("<div class=\"meta\">任务 ID: <code>%1</code> · 源库: <b>%2</b> (%3) → 目标库: <b>%4</b> (%5) · 模式: %6<br>"
                           "开始: %7 · 结束: %8 · 耗时: %9 ms · 状态: <b>%10</b></div>")
                .arg(esc(report.taskId),
                     esc(report.sourceName),
                     esc(databaseKindName(report.sourceDriver)),
                     esc(report.targetName),
                     esc(databaseKindName(report.targetDriver)),
                     esc(report.modeSummary),
                     esc(report.startedAt),
                     esc(report.finishedAt),
                     QString::number(report.elapsedMs),
                     esc(stateText));

    html += QStringLiteral(
                "<div class=\"grid\">"
                "<div class=\"card\"><div class=\"k\">迁移对象数</div><div class=\"v\">%1</div></div>"
                "<div class=\"card\"><div class=\"k\">累计写入行数</div><div class=\"v\">%2</div></div>"
                "<div class=\"card\"><div class=\"k\">失败行数</div><div class=\"v\">%3</div></div>"
                "<div class=\"card\"><div class=\"k\">错误记录数</div><div class=\"v\">%4</div></div>"
                "</div>")
                .arg(report.objects.size())
                .arg(report.totalMigratedRows)
                .arg(report.totalFailedRows)
                .arg(report.errors.size());

    if (!report.stepElapsedMs.isEmpty()) {
        html += QStringLiteral("<h2>阶段耗时分布</h2><table><thead><tr><th>阶段</th><th>耗时 (ms)</th></tr></thead><tbody>");
        auto stepLabel = [](const QString &step) -> QString {
            if (step == QLatin1String("S4")) return QStringLiteral("S4 结构创建与触发器禁用");
            if (step == QLatin1String("S5")) return QStringLiteral("S5 表数据迁移");
            if (step == QLatin1String("S6")) return QStringLiteral("S6 索引、约束与外键重建");
            if (step == QLatin1String("S7")) return QStringLiteral("S7 迁移后一致性校验");
            return step;
        };
        for (auto it = report.stepElapsedMs.cbegin(); it != report.stepElapsedMs.cend(); ++it) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td></tr>")
                        .arg(esc(stepLabel(it.key())))
                        .arg(it.value());
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.errorCategoryCounts.isEmpty()) {
        html += QStringLiteral("<h2>错误分类统计</h2><table><thead><tr><th>错误类别</th><th>次数</th></tr></thead><tbody>");
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            html += QStringLiteral("<tr><td>%1</td><td class=\"err\">%2</td></tr>")
                        .arg(esc(migrationErrorCategoryLabel(it.key())))
                        .arg(it.value());
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.objects.isEmpty()) {
        html += QStringLiteral("<h2>对象迁移明细</h2><table><thead><tr>"
                               "<th>执行阶段</th><th>对象</th><th>类型</th><th>源 → 目标</th><th>状态</th>"
                               "<th>源行数</th><th>写入行数</th><th>目标行数</th><th>耗时(ms)</th><th>备注</th>"
                               "</tr></thead><tbody>");
        for (const auto &obj : report.objects) {
            const MigrationStage st = obj.stageOrder > 0
                                          ? static_cast<MigrationStage>(qBound(1, obj.stageOrder, 7))
                                          : migrationStageForKind(obj.kind);
            const QString cls = (obj.status == QLatin1String("failed"))
                                    ? QStringLiteral("err")
                                    : (obj.status == QLatin1String("warning") || obj.status == QLatin1String("skipped") ||
                                               obj.status == QLatin1String("pending") || obj.status == QLatin1String("cancelled")
                                           ? QStringLiteral("warn")
                                           : QStringLiteral("ok"));
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4 → %5</td><td class=\"%6\">%7</td>"
                                   "<td>%8</td><td>%9</td><td>%10</td><td>%11</td><td>%12</td></tr>")
                        .arg(esc(migrationStageShortLabel(st)),
                             esc(obj.schema + QLatin1Char('.') + obj.objectName),
                             esc(migrationObjectKindLabel(obj.kind)),
                             esc(obj.objectName),
                             esc(obj.targetName.isEmpty() ? obj.objectName : obj.targetName),
                             cls,
                             esc(obj.status),
                             QString::number(obj.sourceRows),
                             QString::number(obj.migratedRows),
                             QString::number(obj.targetRows),
                             QString::number(obj.elapsedMs),
                             esc(obj.errorSummary));
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.verification.objectCounts.isEmpty() || !report.verification.rowCounts.isEmpty() ||
        !report.verification.foreignKeyChecks.isEmpty()) {
        html += QStringLiteral("<h2>迁移后一致性校验</h2>");
        if (!report.verification.objectCounts.isEmpty()) {
            html += QStringLiteral("<table><thead><tr><th>对象类型</th><th>源数量</th><th>目标存在数量</th></tr></thead><tbody>");
            for (const auto &oc : report.verification.objectCounts) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>")
                            .arg(esc(migrationObjectKindLabel(oc.kind)))
                            .arg(oc.sourceCount)
                            .arg(oc.targetCount);
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.routineChecks.isEmpty()) {
            html += QStringLiteral("<table><thead><tr><th>例程/视图</th><th>类型</th><th>编译/状态</th></tr></thead><tbody>");
            for (const auto &rc : report.verification.routineChecks) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td></tr>")
                            .arg(esc(rc.schema + QLatin1Char('.') + rc.objectName),
                                 esc(migrationObjectKindLabel(rc.kind)),
                                 rc.valid ? QStringLiteral("ok") : QStringLiteral("err"),
                                 esc(rc.statusText));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.sampledDiffs.isEmpty()) {
            html += QStringLiteral("<table><thead><tr><th>抽样表</th><th>抽样行数</th><th>差异行数</th><th>示例</th></tr></thead><tbody>");
            for (const auto &sd : report.verification.sampledDiffs) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td><td>%5</td></tr>")
                            .arg(esc(sd.schema + QLatin1Char('.') + sd.tableName))
                            .arg(sd.sampledRows)
                            .arg(sd.mismatchedRows == 0 ? QStringLiteral("ok") : QStringLiteral("err"))
                            .arg(sd.mismatchedRows)
                            .arg(esc(sd.mismatchExamples.join(QStringLiteral("; "))));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.foreignKeyChecks.isEmpty()) {
            html += QStringLiteral("<table><thead><tr><th>表</th><th>外键约束</th><th>引用表</th><th>目标存在</th><th>详情</th></tr></thead><tbody>");
            for (const auto &fk : report.verification.foreignKeyChecks) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td><td>%6</td></tr>")
                            .arg(esc(fk.schema + QLatin1Char('.') + fk.tableName),
                                 esc(fk.constraintName.isEmpty() ? QStringLiteral("<unnamed>") : fk.constraintName),
                                 esc(fk.referenceTable),
                                 fk.existsInTarget ? QStringLiteral("ok") : QStringLiteral("err"),
                                 fk.existsInTarget ? QStringLiteral("通过") : QStringLiteral("缺失"),
                                 esc(fk.detail));
            }
            html += QStringLiteral("</tbody></table>");
        }
    }

    if (!report.errors.isEmpty()) {
        html += QStringLiteral("<h2>错误明细与恢复建议</h2><table><thead><tr>"
                               "<th>对象</th><th>阶段</th><th>分类</th><th>错误码</th><th>错误信息</th><th>重试次数</th><th>建议操作</th>"
                               "</tr></thead><tbody>");
        for (const auto &e : report.errors) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td><code>%4</code></td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(esc(e.objectName),
                             esc(migrationPhaseLabel(e.phase)),
                             esc(migrationErrorCategoryLabel(e.category)),
                             esc(e.errorCode),
                             esc(e.rawMessage),
                             QString::number(e.retryCount),
                             esc(e.suggestedAction));
        }
        html += QStringLiteral("</tbody></table>");
    }

    html += QStringLiteral("</body></html>");
    return html;
}

bool exportMigrationReportCsv(const MigrationTaskReport &report, const QString &filePath, QString *errorOut) {
    if (filePath.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("导出路径为空");
        return false;
    }

    auto csvField = [](QString val) {
        const bool needsQuotes = val.contains(QLatin1Char(',')) || val.contains(QLatin1Char('"')) ||
                                 val.contains(QLatin1Char('\n')) || val.contains(QLatin1Char('\r'));
        if (needsQuotes) {
            val.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            return QStringLiteral("\"") + val + QStringLiteral("\"");
        }
        return val;
    };

    QSaveFile file(filePath);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = QStringLiteral("无法写入 CSV 文件：%1").arg(file.errorString());
        return false;
    }

    QByteArray utf8;
    utf8.append("\xEF\xBB\xBF");
    QStringList lines;
    lines.append(QStringLiteral("Stage,ObjectKey,Schema,SourceName,TargetName,Kind,Status,SourceRows,MigratedRows,TargetRows,ElapsedMs,SchemaApplied,ErrorSummary"));
    for (const auto &obj : report.objects) {
        const MigrationStage st = obj.stageOrder > 0
                                      ? static_cast<MigrationStage>(qBound(1, obj.stageOrder, 7))
                                      : migrationStageForKind(obj.kind);
        const QStringList cols{
            csvField(migrationStageLabel(st)),
            csvField(obj.objectKey),
            csvField(obj.schema),
            csvField(obj.objectName),
            csvField(obj.targetName.isEmpty() ? obj.objectName : obj.targetName),
            csvField(migrationObjectKindLabel(obj.kind)),
            csvField(obj.status),
            QString::number(obj.sourceRows),
            QString::number(obj.migratedRows),
            QString::number(obj.targetRows),
            QString::number(obj.elapsedMs),
            obj.schemaApplied ? QStringLiteral("true") : QStringLiteral("false"),
            csvField(obj.errorSummary)
        };
        lines.append(cols.join(QLatin1Char(',')));
    }
    utf8.append(lines.join(QStringLiteral("\r\n")).toUtf8());
    utf8.append("\r\n");

    file.write(utf8);
    if (!file.commit()) {
        if (errorOut)
            *errorOut = QStringLiteral("提交 CSV 文件失败：%1").arg(file.errorString());
        return false;
    }
    return true;
}

} // namespace quesail
