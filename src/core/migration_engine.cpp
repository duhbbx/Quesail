#include "quesail/migration_engine.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/package_design.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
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

QString composeStage2TableDdl(const TableSplitDdl &split) {
    const QString base = split.baseTableSql.trimmed();
    if (base.isEmpty())
        return {};
    const QString pk = split.primaryKeySql.trimmed();
    if (pk.isEmpty())
        return base;
    QString normalizedBase = base;
    if (!normalizedBase.endsWith(QLatin1Char(';')))
        normalizedBase += QLatin1Char(';');
    QString normalizedPk = pk;
    if (!normalizedPk.endsWith(QLatin1Char(';')))
        normalizedPk += QLatin1Char(';');
    return normalizedBase + QLatin1Char('\n') + normalizedPk;
}

bool manualTableDdlContainsSubObject(const QString &tableDdl, const TableSubObjectPlan &sub) {
    QString cleaned = tableDdl;
    cleaned.remove(QRegularExpression(QStringLiteral("/\\*[\\s\\S]*?\\*/")));
    cleaned.remove(QRegularExpression(QStringLiteral("(?m)--[^\\n]*")));
    cleaned = cleaned.trimmed();
    if (cleaned.isEmpty())
        return false;

    QStringList names;
    auto addName = [&names](const QString &n) {
        const QString t = n.trimmed();
        if (!t.isEmpty() && !names.contains(t, Qt::CaseInsensitive))
            names.append(t);
    };
    addName(sub.targetName);
    addName(sub.name);

    auto identPattern = [](const QString &name) -> QString {
        const QString esc = QRegularExpression::escape(name);
        return QStringLiteral("(?:[`\"\\[]%1[`\"\\]]|(?<![A-Za-z0-9_$])%1(?![A-Za-z0-9_$]))").arg(esc);
    };

    if (sub.kind == MigrationObjectKind::Index) {
        for (const QString &nm : names) {
            const QRegularExpression idxRx(
                QStringLiteral("\\bCREATE\\s+(?:UNIQUE\\s+)?INDEX\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?"
                               "(?:(?:[`\"\\[]?[^`\"\\[\\]\\s.]+[`\"\\]]?\\s*\\.\\s*)?)%1")
                    .arg(identPattern(nm)),
                QRegularExpression::CaseInsensitiveOption);
            if (idxRx.match(cleaned).hasMatch())
                return true;
        }
        return false;
    }

    if (sub.kind == MigrationObjectKind::ForeignKey) {
        const bool hasFkKeyword = QRegularExpression(QStringLiteral("\\bFOREIGN\\s+KEY\\b"),
                                                     QRegularExpression::CaseInsensitiveOption)
                                      .match(cleaned)
                                      .hasMatch();
        if (!hasFkKeyword)
            return false;
        if (names.isEmpty())
            return true;
        for (const QString &nm : names) {
            const QRegularExpression nameRx(identPattern(nm), QRegularExpression::CaseInsensitiveOption);
            if (nameRx.match(cleaned).hasMatch())
                return true;
        }
        return false;
    }

    if (sub.kind == MigrationObjectKind::Constraint) {
        for (const QString &nm : names) {
            const QRegularExpression ckRx(
                QStringLiteral("\\bCONSTRAINT\\s+%1").arg(identPattern(nm)),
                QRegularExpression::CaseInsensitiveOption);
            if (ckRx.match(cleaned).hasMatch())
                return true;
        }
        return false;
    }

    return false;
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
    QStringList srcColNames;
    QStringList srcColTypes;
    QStringList dstColNames;
    QStringList dstColTypes;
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
        out.srcColNames.append(srcColName);
        out.dstColNames.append(dstColName);
        const QString srcType = (cm && !cm->sourceType.trimmed().isEmpty()) ? cm->sourceType.trimmed() : col.type.trimmed();
        const QString dstType = (cm && !cm->targetType.trimmed().isEmpty()) ? cm->targetType.trimmed() : col.type.trimmed();
        out.srcColTypes.append(srcType);
        out.dstColTypes.append(dstType);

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
        case DdlConversionStatus::Degradable: return 2;
        case DdlConversionStatus::Skippable: return 3;
        case DdlConversionStatus::ManualRequired: return 4;
        case DdlConversionStatus::ManuallyEdited: return 5;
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

QStringList renderPlannedTableObjects(const ConnectionProfile &target, TableDefinition def) {
    def.objects.erase(std::remove_if(def.objects.begin(), def.objects.end(),
        [](const auto &item) { return !item.migrationIssue.isEmpty(); }), def.objects.end());
    return tableObjectCreates(target, {}, def);
}

bool hasExecutableSqlTokens(const QString &ddl, DatabaseKind targetKind) {
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty())
        return false;
    try {
        const auto bytes = trimmed.toUtf8();
        const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(targetKind));
        for (const auto &tok : lexed.tokens) {
            if (tok.kind == sql::TokenKind::Comment)
                continue;
            if (tok.kind == sql::TokenKind::Symbol && tok.end > tok.begin) {
                const QByteArray sym = bytes.mid(static_cast<int>(tok.begin), static_cast<int>(tok.end - tok.begin));
                if (sym.trimmed() == ";")
                    continue;
            }
            return true;
        }
        return false;
    } catch (const std::exception &) {
        const QStringList lines = trimmed.split(QLatin1Char('\n'));
        for (const QString &rawLine : lines) {
            const QString line = rawLine.trimmed();
            if (!line.isEmpty() && !line.startsWith(QLatin1String("--")))
                return true;
        }
        return false;
    }
}

QStringList splitExecutableStatementsImpl(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind) {
    const QString trimmed = ddl.trimmed();
    if (trimmed.isEmpty() || !hasExecutableSqlTokens(trimmed, targetKind))
        return {};

    // For Oracle/Dameng scripts, split on standalone SQL*Plus '/' lines (even if indented) outside strings/comments.
    QStringList blocks;
    if (isOracleFamily(targetKind) || targetKind == K::Dameng) {
        QString cleaned = trimmed;
        cleaned.remove(QRegularExpression(QStringLiteral("(?m)^[ \\t]*/[ \\t]*\\r?\\n?")));
        if (cleaned.trimmed().isEmpty())
            return {};
        const QStringList rawLines = trimmed.split(QLatin1Char('\n'));
        QString acc;
        bool inBlockComment = false;
        bool inSingleQuote = false;
        for (const QString &rawLine : rawLines) {
            if (!inBlockComment && !inSingleQuote && rawLine.trimmed() == QLatin1String("/")) {
                if (!acc.trimmed().isEmpty())
                    blocks.append(acc.trimmed());
                acc.clear();
                continue;
            }
            const int n = rawLine.size();
            for (int i = 0; i < n; ++i) {
                const QChar c = rawLine.at(i);
                const QChar nxt = (i + 1 < n) ? rawLine.at(i + 1) : QChar();
                if (inBlockComment) {
                    if (c == QLatin1Char('*') && nxt == QLatin1Char('/')) {
                        inBlockComment = false;
                        ++i;
                    }
                    continue;
                }
                if (inSingleQuote) {
                    if (c == QLatin1Char('\'') && nxt == QLatin1Char('\'')) {
                        ++i;
                    } else if (c == QLatin1Char('\'')) {
                        inSingleQuote = false;
                    }
                    continue;
                }
                if (c == QLatin1Char('-') && nxt == QLatin1Char('-'))
                    break;
                if (c == QLatin1Char('/') && nxt == QLatin1Char('*')) {
                    inBlockComment = true;
                    ++i;
                    continue;
                }
                if (c == QLatin1Char('\''))
                    inSingleQuote = true;
            }
            if (!acc.isEmpty())
                acc.append(QLatin1Char('\n'));
            acc.append(rawLine);
        }
        if (!acc.trimmed().isEmpty())
            blocks.append(acc.trimmed());
    } else {
        blocks.append(trimmed);
    }

    const bool isRoutine = (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
                            kind == MigrationObjectKind::Trigger || kind == MigrationObjectKind::Package);
    QStringList allStmts;
    const sql::Dialect dialect = scriptDialect(targetKind);
    for (const QString &block : blocks) {
        if (block.trimmed().isEmpty() || !hasExecutableSqlTokens(block, targetKind))
            continue;
        bool splitOk = false;
        try {
            const std::string utf8 = block.toStdString();
            const auto spans = sql::splitStatements(utf8, dialect);
            if (!spans.empty()) {
                for (const auto &sp : spans) {
                    const auto sv = sql::statementSource(utf8, sp, dialect);
                    QString s = QString::fromUtf8(sv.data(), static_cast<int>(sv.size())).trimmed();
                    const bool keepCompoundSemicolon =
                        sp.compound || targetKind == K::SQLServer ||
                        (isRoutine && s.endsWith(QStringLiteral("END;"), Qt::CaseInsensitive));
                    if (s.endsWith(QLatin1Char(';')) && !keepCompoundSemicolon)
                        s.chop(1);
                    s = s.trimmed();
                    if (!s.isEmpty() && hasExecutableSqlTokens(s, targetKind))
                        allStmts.append(std::move(s));
                }
                splitOk = true;
            }
        } catch (const std::exception &) {
        }
        if (!splitOk) {
            if (isRoutine) {
                allStmts.append(block.trimmed());
            } else {
                allStmts.append(block.trimmed());
            }
        }
    }
    if (allStmts.isEmpty() && !isRoutine)
        return {};
    return allStmts.isEmpty() ? QStringList{trimmed} : allStmts;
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

QString renderSourceIndexFallbackSql(const ConnectionProfile &source, const TableDefinition &def, const TableObject &obj) {
    if (obj.kind != TableObjectKind::Index || obj.constraint)
        return {};
    if (!obj.sql.trimmed().isEmpty())
        return obj.sql.trimmed();
    const QString idxName = quoteIdentifier(obj.name.trimmed(), source.driver);
    const QString qualTable = tableQualifiedName(source, def.node);
    if (idxName.isEmpty() || qualTable.isEmpty())
        return {};

    const QString upperMethod = obj.method.trimmed().toUpper();
    if (upperMethod.contains(QLatin1String("COLUMNSTORE"))) {
        if (upperMethod.contains(QLatin1String("NONCLUSTERED"))) {
            const QStringList cols = !obj.columns.isEmpty() ? obj.columns : obj.referenceColumns;
            const QString colExpr = !obj.expression.trimmed().isEmpty()
                                        ? obj.expression.trimmed()
                                        : formatIdentifierList(cols, source.driver);
            return colExpr.isEmpty()
                       ? QStringLiteral("CREATE NONCLUSTERED COLUMNSTORE INDEX %1 ON %2").arg(idxName, qualTable)
                       : QStringLiteral("CREATE NONCLUSTERED COLUMNSTORE INDEX %1 ON %2 (%3)")
                             .arg(idxName, qualTable, colExpr);
        }
        return QStringLiteral("CREATE CLUSTERED COLUMNSTORE INDEX %1 ON %2").arg(idxName, qualTable);
    }

    const QString keyExpr = !obj.expression.trimmed().isEmpty()
                                ? obj.expression.trimmed()
                                : formatIdentifierList(obj.columns, source.driver);
    if (keyExpr.isEmpty())
        return {};

    QString clusterClause;
    if (source.driver == K::SQLServer) {
        if (upperMethod == QLatin1String("CLUSTERED"))
            clusterClause = QStringLiteral("CLUSTERED ");
        else if (upperMethod == QLatin1String("NONCLUSTERED"))
            clusterClause = QStringLiteral("NONCLUSTERED ");
    }

    QString sql = QStringLiteral("CREATE %1%2INDEX %3 ON %4 (%5)")
                      .arg(obj.unique ? QStringLiteral("UNIQUE ") : QString{},
                           clusterClause,
                           idxName,
                           qualTable,
                           keyExpr);
    if (!obj.referenceColumns.isEmpty()) {
        sql += QStringLiteral(" INCLUDE (%1)").arg(formatIdentifierList(obj.referenceColumns, source.driver));
    }
    if (!obj.predicate.trimmed().isEmpty()) {
        sql += QStringLiteral(" WHERE %1").arg(obj.predicate.trimmed());
    }
    return sql;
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

QString normalizeTimestampLikeString(const QString &raw) {
    const QString trimmed = raw.trimmed();
    static const QRegularExpression dtRx(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?(Z|[+-]\\d{2}:?\\d{2})?$"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = dtRx.match(trimmed); m.hasMatch()) {
        QString frac = m.captured(3);
        while (frac.endsWith(QLatin1Char('0')))
            frac.chop(1);
        QString out = m.captured(1) + QLatin1Char(' ') + m.captured(2);
        if (!frac.isEmpty())
            out += QLatin1Char('.') + frac;
        if (!m.captured(4).isEmpty())
            out += m.captured(4).toUpper();
        return out;
    }
    static const QRegularExpression timeRx(
        QStringLiteral("^(\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?$"));
    if (const auto m = timeRx.match(trimmed); m.hasMatch()) {
        QString frac = m.captured(2);
        while (frac.endsWith(QLatin1Char('0')))
            frac.chop(1);
        QString out = m.captured(1);
        if (!frac.isEmpty())
            out += QLatin1Char('.') + frac;
        return out;
    }
    return trimmed;
}

qint64 measureSchemaStorageBytes(const ConnectionProfile &profile, const QString &schemaName, const Cancellation &cancel) {
    try {
        const K k = profile.driver;
        if (isSqliteFamily(k)) {
            if (!profile.database.trimmed().isEmpty() && profile.database != QLatin1String(":memory:")) {
                const QFileInfo fi(profile.database);
                if (fi.exists() && fi.size() > 0)
                    return fi.size();
            }
            auto db = connectDatabase(profile);
            const QueryResult pc = db->execute(QStringLiteral("PRAGMA page_count"), {2, 4096, 64}, cancel);
            const QueryResult ps = db->execute(QStringLiteral("PRAGMA page_size"), {2, 4096, 64}, cancel);
            if (pc.error.isEmpty() && !pc.rows.isEmpty() && ps.error.isEmpty() && !ps.rows.isEmpty())
                return qMax<qint64>(0, pc.rows.front().value(0).toLongLong() * ps.rows.front().value(0).toLongLong());
            return 0;
        }
        if (k == K::DuckDb) {
            if (!profile.database.trimmed().isEmpty() && profile.database != QLatin1String(":memory:")) {
                const QFileInfo fi(profile.database);
                if (fi.exists() && fi.size() > 0)
                    return fi.size();
            }
            return 0;
        }

        const QString effSchema = effectiveSchemaName(profile, schemaName);
        if (effSchema.trimmed().isEmpty())
            return 0;
        const ConnectionProfile scoped = scopedProfileForSchema(profile, effSchema);
        auto db = connectDatabase(scoped);
        const QString lit = sqlStringLiteral(effSchema, k);

        auto runScalar = [&](const QString &sql) -> qint64 {
            const QueryResult qr = db->execute(sql, {2, 4096, 64}, cancel);
            if (qr.error.isEmpty() && !qr.rows.isEmpty())
                return qMax<qint64>(0, qr.rows.front().value(0).toLongLong());
            return -1;
        };

        if (isMySqlFamily(k)) {
            const qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(COALESCE(data_length,0)+COALESCE(index_length,0)),0) "
                               "FROM information_schema.tables WHERE table_schema = %1")
                    .arg(lit));
            return qMax<qint64>(0, val);
        }
        if (isPostgresFamily(k)) {
            const qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(pg_total_relation_size(c.oid)),0) "
                               "FROM pg_catalog.pg_class c "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = %1 AND c.relkind IN ('r','p','m')")
                    .arg(lit));
            return qMax<qint64>(0, val);
        }
        if (k == K::Dameng) {
            qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(TABLE_USED_SPACE(OWNER, TABLE_NAME)) * PAGE(), 0) "
                               "FROM ALL_TABLES WHERE UPPER(OWNER) = UPPER(%1)")
                    .arg(lit));
            if (val <= 0) {
                val = runScalar(
                    QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM DBA_SEGMENTS WHERE UPPER(OWNER) = UPPER(%1)")
                        .arg(lit));
            }
            if (val <= 0)
                val = runScalar(QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM USER_SEGMENTS"));
            return qMax<qint64>(0, val);
        }
        if (isOracleFamily(k)) {
            qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM DBA_SEGMENTS WHERE UPPER(OWNER) = UPPER(%1)")
                    .arg(lit));
            if (val <= 0)
                val = runScalar(QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM USER_SEGMENTS"));
            return qMax<qint64>(0, val);
        }
        if (k == K::SQLServer) {
            const qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(a.total_pages) * 8192, 0) "
                               "FROM sys.tables t "
                               "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                               "JOIN sys.indexes i ON i.object_id = t.object_id "
                               "JOIN sys.partitions p ON p.object_id = i.object_id AND p.index_id = i.index_id "
                               "JOIN sys.allocation_units a ON a.container_id = p.partition_id "
                               "WHERE s.name = %1")
                    .arg(lit));
            return qMax<qint64>(0, val);
        }
    } catch (const std::exception &) {
    }
    return 0;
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
            return normalizeTimestampLikeString(v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz")));
        if (v.userType() == QMetaType::QDate)
            return v.toDate().toString(QStringLiteral("yyyy-MM-dd"));
        if (v.userType() == QMetaType::QTime)
            return normalizeTimestampLikeString(v.toTime().toString(QStringLiteral("HH:mm:ss.zzz")));
        if (v.userType() == QMetaType::QByteArray)
            return QString::fromLatin1(v.toByteArray().toHex());
        return normalizeTimestampLikeString(v.toString());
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
    report.sourceVersion = source.serverVersion.trimmed();
    report.targetVersion = target.serverVersion.trimmed();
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
    report.modeSummary = quesail::trText(QStringLiteral("%1 · 对象:%2 · 数据:%3")).arg(selModeStr, objPolStr, dataPolStr);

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

    // Always respect the caller's execution options for identifier case and matching sensitivity.
    const bool effectiveCaseSensitive = options.caseSensitiveMatching;
    const auto casePolicy = options.identifierCasePolicy;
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
            if (livePlan.identifierCasePolicy != casePolicy ||
                livePlan.caseSensitiveMatching != effectiveCaseSensitive) {
                applyIdentifierCaseAndSchemaPolicy(
                    source, target, livePlan, casePolicy, effectiveCaseSensitive);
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
        if (!obj.manuallyEdited && !split.baseTableSql.trimmed().isEmpty())
            return composeStage2TableDdl(split);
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
        res.semanticAudit = obj.semanticAudit;
        if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView)
            res.semanticAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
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
                dRes.objectName = quesail::trText(QStringLiteral("%1 [数据]")).arg(obj.name);
                dRes.targetName = quesail::trText(QStringLiteral("%1 [数据]")).arg(effectiveTargetName);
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
                    sRes.semanticAudit = sub.semanticAudit;
                    sRes.disposition = sub.disposition;
                    sRes.storageTypeLabel = sub.storageTypeLabel;
                    sRes.incompatibilityCategory = sub.incompatibilityCategory;
                    sRes.incompatibilityReason = sub.incompatibilityReason;
                    sRes.migrationImpact = sub.migrationImpact;
                    sRes.migrationRecommendation = sub.migrationRecommendation;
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
    std::atomic<bool> sourceVersionCaptured{!report.sourceVersion.isEmpty()};

    auto getSourceDb = [&](const QString &schemaName) -> Database & {
        const QString eff = effectiveSchemaName(source, schemaName);
        auto it = srcDbBySchema.find(eff);
        if (it != srcDbBySchema.end())
            return *it.value();
        const ConnectionProfile scopedSrc = scopedProfileForSchema(source, eff);
        std::shared_ptr<Database> db(connectDatabase(scopedSrc).release());
        if (!sourceVersionCaptured.load()) {
            const QString v = db->serverVersion().trimmed();
            if (!v.isEmpty()) {
                QMutexLocker lock(&stateMutex);
                if (report.sourceVersion.isEmpty())
                    report.sourceVersion = v;
                sourceVersionCaptured.store(true);
            }
        }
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

    QElapsedTimer schemaStageTimer;
    schemaStageTimer.start();
    qint64 stage3ElapsedMs = 0;
    qint64 stage4ElapsedMs = 0;
    std::atomic<qint64> migratedPayloadBytes{0};

    try {
        dstDbHandle = connectDatabase(scopedDst);
        Database &dstDb = *dstDbHandle;
        if (report.targetVersion.isEmpty())
            report.targetVersion = dstDb.serverVersion().trimmed();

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
                    (obj.conversionStatus == DdlConversionStatus::ManualRequired ||
                     obj.conversionStatus == DdlConversionStatus::Skippable ||
                     obj.conversionStatus == DdlConversionStatus::Degradable) &&
                    !obj.manuallyEdited)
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
                emitProgressLocked({}, quesail::trText(QStringLiteral("开始 %1（共 %2 个对象）")).arg(stageTitle).arg(stageSlots.size()));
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
                        emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("断点续传跳过已建结构 %1")).arg(obj.name));
                    }
                    continue;
                }

                {
                    QMutexLocker lock(&stateMutex);
                    objRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[%1] 正在创建 %2 %3"))
                                                       .arg(migrationStageShortLabel(stage), migrationObjectKindLabel(obj.kind), obj.name));
                }

                if ((obj.conversionStatus == DdlConversionStatus::Skippable ||
                     obj.conversionStatus == DdlConversionStatus::Degradable) &&
                    !obj.manuallyEdited) {
                    const QString category = obj.incompatibilityCategory.trimmed().isEmpty()
                                                 ? QStringLiteral("物理存储能力不兼容")
                                                 : obj.incompatibilityCategory.trimmed();
                    const QString typeText = obj.storageTypeLabel.trimmed().isEmpty()
                                                 ? migrationObjectKindLabel(obj.kind)
                                                 : obj.storageTypeLabel.trimmed();
                    const QString reasonText = obj.incompatibilityReason.trimmed().isEmpty()
                                                   ? (obj.conversionNotes.isEmpty()
                                                          ? QStringLiteral("目标数据库缺少等价能力。")
                                                          : obj.conversionNotes.join(QStringLiteral("；")))
                                                   : obj.incompatibilityReason.trimmed();
                    const QString impactText = obj.migrationImpact.trimmed().isEmpty()
                                                   ? QStringLiteral("不影响表结构及数据完整性。")
                                                   : obj.migrationImpact.trimmed();
                    const QString recText = obj.migrationRecommendation.trimmed().isEmpty()
                                                ? QStringLiteral("迁移完成后根据实际查询负载优化。")
                                                : obj.migrationRecommendation.trimmed();
                    objRes.status = QStringLiteral("skipped");
                    objRes.disposition = obj.disposition;
                    objRes.storageTypeLabel = typeText;
                    objRes.incompatibilityCategory = category;
                    objRes.incompatibilityReason = reasonText;
                    objRes.migrationImpact = impactText;
                    objRes.migrationRecommendation = recText;
                    objRes.errorSummary = quesail::trText(QStringLiteral("已跳过 · %1\n对象：%2\n类型：%3\n原因：%4\n影响：%5\n建议：%6"))
                                              .arg(category, obj.name, typeText, reasonText, impactText, recText);
                    objRes.elapsedMs = objTimer.elapsed();
                    {
                        QMutexLocker lock(&stateMutex);
                        ++prog.s4Done;
                        emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[WARN] 已跳过 %1 · %2：%3"))
                                                           .arg(obj.name, category, reasonText));
                    }
                    continue;
                }

                if (options.prepareObjectBeforeExecute &&
                    obj.conversionStatus == DdlConversionStatus::ManualRequired && !obj.manuallyEdited &&
                    !obj.aiPreConverted && obj.disposition != ConversionDisposition::Skippable &&
                    obj.allowAiSuggestion) {
                    {
                        QMutexLocker lock(&stateMutex);
                        emitObjectStatusLocked(objRes,
                                               quesail::trText(QStringLiteral("等待并行 AI 等价转换完成：%1")).arg(obj.name));
                    }
                    options.prepareObjectBeforeExecute(obj);
                    if (isCancelled()) {
                        report.cancelled = true;
                        break;
                    }
                }

                if (source.driver != target.driver &&
                    obj.conversionStatus == DdlConversionStatus::ManualRequired && !obj.manuallyEdited) {
                    const QString message = quesail::trText(QStringLiteral("目标 DDL 需人工调整：%1"))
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
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("已跳过目标已存在对象 %1")).arg(effectiveTargetName));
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
                    } catch (const std::exception &) {
                    }
                    obj.splitDdl = buildSplitTableDdl(scopedDst, syncedDef);
                    const QStringList objSrcQuals = collectSourceQualifiers(
                        source, plan.sourceSchemas, effectiveSchemaName(source, obj.schema));
                    rewriteSplitDdlQualifiers(obj.splitDdl, objSrcQuals, effTargetSchema,
                                              source.driver, target.driver, plan.caseSensitiveMatching);
                    populateTableSubObjects(source, target, obj, objSrcQuals, effTargetSchema,
                                            plan.caseSensitiveMatching, nullptr);
                    const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
                    if (!stage2Ddl.isEmpty())
                        obj.convertedDdl = stage2Ddl;
                    else if (!obj.tablePlan.createTableDdl.trimmed().isEmpty())
                        obj.convertedDdl = obj.tablePlan.createTableDdl.trimmed();
                }

                QStringList stmts;
                QString executedTargetDdl;
                if (obj.kind == MigrationObjectKind::Table && !obj.manuallyEdited) {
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
                        stmts.append(splitExecutableStatementsImpl(splitToRun.baseTableSql, obj.kind, target.driver));
                    if (!splitToRun.primaryKeySql.trimmed().isEmpty())
                        stmts.append(splitExecutableStatementsImpl(splitToRun.primaryKeySql, obj.kind, target.driver));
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
                            const QString stage2Ddl = composeStage2TableDdl(buildSplitTableDdl(scopedDst, renamedDef));
                            if (!stage2Ddl.isEmpty()) {
                                ddl = stage2Ddl;
                            } else {
                                try {
                                    ddl = createTableSql(scopedDst, renamedDef);
                                } catch (const std::exception &) {
                                    ddl = rewriteObjectNameInDdl(ddl, obj.kind, obj.name, effectiveTargetName, target.driver);
                                }
                            }
                        } else {
                            ddl = rewriteObjectNameInDdl(ddl, obj.kind, obj.name, effectiveTargetName, target.driver);
                        }
                    }
                    executedTargetDdl = ddl;
                    stmts = splitExecutableStatementsImpl(ddl, obj.kind, target.driver);
                }
                objRes.targetDdl = executedTargetDdl;

                if (stmts.isEmpty()) {
                    const QString msg = quesail::trText(QStringLiteral("目标 DDL 为空，无法创建 %1")).arg(obj.name);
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
                        emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[%1] 创建失败 %2: %3"))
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
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[%1] 已完成 %2 %3"))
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
                emitObjectStatusLocked(dRes, quesail::trText(QStringLiteral("断点续传跳过已完成数据表 %1")).arg(obj.name));
                continue;
            }
            s5Slots.push_back(slot);
        }

        if (!report.cancelled && !report.paused && !abortedFatal && !s5Slots.isEmpty()) {
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = migrationStageLabel(MigrationStage::TableData);
                emitProgressLocked({}, quesail::trText(QStringLiteral("开始 %1（待迁移 %2 张表）"))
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
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[3. 表数据迁移] 正在迁移 %1 数据")).arg(obj.name));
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
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 无可迁移字段，已跳过数据写入")).arg(obj.name));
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
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 清空目标数据失败: %2")).arg(obj.name, delRes.error));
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
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 读取源数据失败: %2")).arg(obj.name, page.error));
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
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 写入数据失败: %2")).arg(obj.name, msg));
                            tableFailed = true;
                            break;
                        }

                        const qint64 batchCount = batchRows.size();
                        const qint64 batchBytes = estimateRowPayloadBytes(batchRows);
                        migratedPayloadBytes.fetch_add(batchBytes);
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
                            emitObjectStatusLocked(objRes,
                                                   quesail::trText(QStringLiteral("表 %1 已迁移 %2 行")).arg(obj.name).arg(tblCp.migratedRows));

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
                                           quesail::trText(QStringLiteral("表 %1 数据迁移完成 (%2 行)")).arg(obj.name).arg(tblCp.migratedRows));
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
                    t->setStackSize(sql::compiler::workerStackBytes);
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
        qint64 stage4IndexElapsedMs = 0;
        qint64 stage4ConstraintElapsedMs = 0;
        qint64 stage4FkElapsedMs = 0;
        auto addSubStageElapsed = [&](MigrationObjectKind subKind, qint64 ms) {
            const qint64 safeMs = qMax<qint64>(0, ms);
            if (subKind == MigrationObjectKind::Index)
                stage4IndexElapsedMs += safeMs;
            else if (subKind == MigrationObjectKind::ForeignKey)
                stage4FkElapsedMs += safeMs;
            else if (subKind == MigrationObjectKind::Constraint)
                stage4ConstraintElapsedMs += safeMs;
        };
        if (!report.cancelled && !report.paused && !abortedFatal && !stage4SubTasks.isEmpty()) {
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = migrationStageLabel(MigrationStage::ForeignKeysAndIndexes);
                emitProgressLocked({}, quesail::trText(QStringLiteral("开始 %1（共 %2 项）"))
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
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[%1] 跳过 %2: %3"))
                                                       .arg(migrationObjectKindLabel(sub.kind), subRes.objectName, subRes.errorSummary));
                    continue;
                }

                const bool emptyEdit = sub.manuallyEdited && !hasExecutableSqlTokens(sub.editedDdl, target.driver);
                const bool optionalIndex = sub.kind == MigrationObjectKind::Index && !sub.unique &&
                    (sub.disposition == ConversionDisposition::Skippable ||
                     sub.disposition == ConversionDisposition::Degradable);
                if (optionalIndex && (!sub.manuallyEdited || emptyEdit)) {
                    subRes.semanticAudit.check = SemanticCheck::Skipped;
                    subRes.targetDdl.clear();
                    const QString category = sub.incompatibilityCategory.trimmed().isEmpty()
                                                 ? QStringLiteral("物理存储能力不兼容")
                                                 : sub.incompatibilityCategory.trimmed();
                    const QString typeText = sub.storageTypeLabel.trimmed().isEmpty()
                                                 ? migrationObjectKindLabel(sub.kind)
                                                 : sub.storageTypeLabel.trimmed();
                    const QString reasonText = sub.incompatibilityReason.trimmed().isEmpty()
                                                   ? (sub.conversionNotes.isEmpty()
                                                          ? QStringLiteral("目标数据库缺少等价的物理存储或扩展索引能力。")
                                                          : sub.conversionNotes.join(QStringLiteral("；")))
                                                   : sub.incompatibilityReason.trimmed();
                    const QString impactText = sub.migrationImpact.trimmed().isEmpty()
                                                   ? QStringLiteral("可能影响查询性能，不影响表结构、主键及数据完整性。")
                                                   : sub.migrationImpact.trimmed();
                    const QString recText = sub.migrationRecommendation.trimmed().isEmpty()
                                                ? QStringLiteral("迁移完成后根据实际查询负载优化索引。")
                                                : sub.migrationRecommendation.trimmed();
                    const QString summary = quesail::trText(QStringLiteral("已跳过 · %1\n对象：%2\n类型：%3\n原因：%4\n影响：%5\n建议：%6"))
                                                .arg(category, sub.name, typeText, reasonText, impactText, recText);
                    subRes.status = QStringLiteral("skipped");
                    subRes.disposition = sub.disposition;
                    subRes.storageTypeLabel = typeText;
                    subRes.incompatibilityCategory = category;
                    subRes.incompatibilityReason = reasonText;
                    subRes.migrationImpact = impactText;
                    subRes.migrationRecommendation = recText;
                    subRes.errorSummary = summary;
                    subRes.elapsedMs = subTimer.elapsed();
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    incrementKindCompletedLocked(sub.kind);
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[WARN] 已跳过 %1 · %2：%3"))
                                                       .arg(sub.name, category, reasonText));
                    continue;
                }

                if (emptyEdit || (!sub.manuallyEdited && (sub.conversionStatus == DdlConversionStatus::ManualRequired ||
                    (sub.unique && sub.convertedDdl.trimmed().isEmpty())))) {
                    const QString message = emptyEdit ? QStringLiteral("目标 DDL 为空或仅含注释")
                        : quesail::trText(QStringLiteral("目标 DDL 需人工调整：%1")).arg(sub.conversionNotes.join(QStringLiteral("；")));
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
                        addSubStageElapsed(sub.kind, subRes.elapsedMs);
                        ++prog.s6Done;
                        emitObjectStatusLocked(subRes, message);
                        if (!options.continueOnError)
                            abortedFatal = true;
                    }
                    continue;
                }

                const bool embeddedInManualTableDdl =
                    obj.manuallyEdited && manualTableDdlContainsSubObject(obj.editedDdl, sub);
                if (slotConfigs[slot].runSchema && embeddedInManualTableDdl) {
                    subRes.status = QStringLiteral("skipped");
                    subRes.schemaApplied = true;
                    subRes.errorSummary = QStringLiteral("已随基础表 DDL 合并执行");
                    subRes.elapsedMs = subTimer.elapsed();
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    incrementKindCompletedLocked(sub.kind);
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("%1 已随基础表建表语句执行")).arg(subRes.objectName));
                    continue;
                }

                {
                    QMutexLocker lock(&stateMutex);
                    subRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[4. 外键与索引] 正在创建 %1 %2"))
                                                       .arg(migrationObjectKindLabel(sub.kind), subRes.objectName));
                }

                if (plan.objectConflict == ObjectConflictPolicy::Overwrite && sub.kind == MigrationObjectKind::Index) {
                    const QString effIdxName = sub.targetName.trimmed().isEmpty() ? sub.name : sub.targetName.trimmed();
                    safeDropObject(MigrationObjectKind::Index, effIdxName);
                }

                const QString activeSql = sub.activeTargetDdl();
                subRes.targetDdl = activeSql;
                const QStringList subStmts = splitExecutableStatementsImpl(activeSql, MigrationObjectKind::Table, target.driver);
                bool subFailed = false;
                if (subStmts.isEmpty()) {
                    const QString msg = quesail::trText(QStringLiteral("目标 SQL 为空，无法应用 %1")).arg(subRes.objectName);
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
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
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
                        emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[4. 外键与索引] 已完成 %1 %2"))
                                                           .arg(migrationObjectKindLabel(sub.kind), subRes.objectName));
                    } else {
                        emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[4. 外键与索引] 失败 %1: %2"))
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
        report.stepElapsedMs[QStringLiteral("S6_INDEX")] = stage4IndexElapsedMs;
        report.stepElapsedMs[QStringLiteral("S6_CONSTRAINT")] = stage4ConstraintElapsedMs;
        report.stepElapsedMs[QStringLiteral("S6_FK")] = stage4FkElapsedMs;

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
                    bool subHit = false;
                    for (auto &sub : obj.subObjects) {
                        if (filterKeys->contains(sub.objectKey))
                            subHit = sub.selected = true;
                        else if (!tableHit)
                            sub.selected = false;
                    }
                    if (!tableHit && !subHit)
                        obj.selected = false;
                }
            }
            // Never credit an existing namesake for an object that was not applied by this run.
            QSet<QString> appliedKeys;
            for (const auto &item : report.objects) {
                if (item.schemaApplied)
                    appliedKeys.insert(item.objectKey);
            }
            for (auto &obj : verifyPlan.objects) {
                for (auto &sub : obj.subObjects)
                    sub.selected = sub.selected && appliedKeys.contains(sub.objectKey);
            }
            report.verification = runPostMigrationVerification(source, target, verifyPlan, options.sampleVerifyRows, cancel);
            for (auto &item : report.objects) {
                const auto audit = report.verification.semanticChecks.constFind(item.objectKey);
                if (!item.schemaApplied || audit == report.verification.semanticChecks.cend())
                    continue;
                item.semanticAudit = *audit;
                if (audit->check == SemanticCheck::Mismatch || audit->check == SemanticCheck::Inconclusive) {
                    if (item.status == QLatin1String("success") || item.status == QLatin1String("skipped"))
                        item.status = QStringLiteral("warning");
                    if (!item.errorSummary.isEmpty())
                        item.errorSummary += QStringLiteral("；");
                    item.errorSummary += audit->detail;
                }
            }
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
            else
                report.verification.warnings << QStringLiteral("结果校验未完成，未核对的对象仍需复核。");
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

    if (!report.cancelled) {
        const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
        const ConnectionProfile scopedDst = scopedProfileForSchema(target, effTargetSchema);
        const qint64 measuredTarget = measureSchemaStorageBytes(scopedDst, effTargetSchema, cancel);
        report.targetTotalBytes = measuredTarget > 0 ? measuredTarget : migratedPayloadBytes.load();
        if (report.sourceTotalBytes <= 0) {
            qint64 srcMeasuredSum = 0;
            for (const QString &srcSchema : plan.sourceSchemas) {
                const QString effSrc = effectiveSchemaName(source, srcSchema);
                srcMeasuredSum += measureSchemaStorageBytes(scopedProfileForSchema(source, effSrc), effSrc, cancel);
            }
            report.sourceTotalBytes = srcMeasuredSum > 0 ? srcMeasuredSum : migratedPayloadBytes.load();
        }
    }

    report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    report.elapsedMs = totalTimer.elapsed();
    return report;
}

} // namespace

QStringList splitExecutableStatements(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind) {
    return splitExecutableStatementsImpl(ddl, kind, targetKind);
}

QString migrationErrorCategoryLabel(MigrationErrorCategory category) {
    switch (category) {
    case MigrationErrorCategory::Syntax: return quesail::trText(QStringLiteral("语法错误"));
    case MigrationErrorCategory::Permission: return quesail::trText(QStringLiteral("权限不足"));
    case MigrationErrorCategory::DataTypeIncompatible: return quesail::trText(QStringLiteral("数据类型不兼容"));
    case MigrationErrorCategory::MissingDependency: return quesail::trText(QStringLiteral("缺少依赖对象"));
    case MigrationErrorCategory::UniqueOrPkConflict: return quesail::trText(QStringLiteral("主键/唯一约束冲突"));
    case MigrationErrorCategory::Timeout: return quesail::trText(QStringLiteral("超时或锁等待"));
    case MigrationErrorCategory::Charset: return quesail::trText(QStringLiteral("字符集或编码冲突"));
    case MigrationErrorCategory::Other: break;
    }
    return quesail::trText(QStringLiteral("其他错误"));
}

QString migrationPhaseLabel(MigrationPhase phase) {
    switch (phase) {
    case MigrationPhase::SchemaCreate: return quesail::trText(QStringLiteral("结构创建"));
    case MigrationPhase::DataInsert: return quesail::trText(QStringLiteral("数据写入"));
    case MigrationPhase::RoutineCompile: return quesail::trText(QStringLiteral("例程编译"));
    case MigrationPhase::ConstraintAdd: return quesail::trText(QStringLiteral("约束添加"));
    case MigrationPhase::IndexCreate: return quesail::trText(QStringLiteral("索引创建"));
    case MigrationPhase::Verification: return quesail::trText(QStringLiteral("结果校验"));
    }
    return quesail::trText(QStringLiteral("结构创建"));
}

static QString resultDetail(const MigrationObjectResult &obj) {
    const auto summary = semanticAuditSummary(obj.semanticAudit);
    if (summary.isEmpty())
        return obj.errorSummary;
    return obj.errorSummary.isEmpty() ? summary : quesail::trText(QStringLiteral("%1；%2")).arg(obj.errorSummary, summary);
}

QString ddlConversionStatusLabel(DdlConversionStatus status) {
    switch (status) {
    case DdlConversionStatus::AutoSuccess: return quesail::trText(QStringLiteral("等价转换"));
    case DdlConversionStatus::Warning: return quesail::trText(QStringLiteral("兼容转换"));
    case DdlConversionStatus::Degradable: return quesail::trText(QStringLiteral("可降级"));
    case DdlConversionStatus::Skippable: return quesail::trText(QStringLiteral("可跳过"));
    case DdlConversionStatus::ManualRequired: return quesail::trText(QStringLiteral("必须人工处理"));
    case DdlConversionStatus::ManuallyEdited: return quesail::trText(QStringLiteral("已人工编辑"));
    }
    return quesail::trText(QStringLiteral("等价转换"));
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
    case IdentifierCasePolicy::TargetDefault: return quesail::trText(QStringLiteral("目标库默认"));
    case IdentifierCasePolicy::Preserve: return quesail::trText(QStringLiteral("保持源大小写"));
    case IdentifierCasePolicy::LowerCase: return quesail::trText(QStringLiteral("全部小写"));
    case IdentifierCasePolicy::UpperCase: return quesail::trText(QStringLiteral("全部大写"));
    }
    return quesail::trText(QStringLiteral("目标库默认"));
}

IdentifierCasePolicy identifierCasePolicyFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("target_default") || k == QLatin1String("targetdefault"))
        return IdentifierCasePolicy::TargetDefault;
    if (k == QLatin1String("lower") || k == QLatin1String("lowercase") || k == QLatin1String("lower_case"))
        return IdentifierCasePolicy::LowerCase;
    if (k == QLatin1String("upper") || k == QLatin1String("uppercase") || k == QLatin1String("upper_case"))
        return IdentifierCasePolicy::UpperCase;
    return IdentifierCasePolicy::Preserve;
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

static bool needsQuotingForTargetCase(const QString &ident, DatabaseKind targetKind) {
    if (ident.isEmpty())
        return false;
    if (isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2)
        return ident != ident.toUpper();
    if (isPostgresFamily(targetKind))
        return ident != ident.toLower();
    return false;
}

static bool isCommonSqlKeywordUpper(const QString &upperWord) {
    static const QSet<QString> kw = {
        QStringLiteral("SELECT"),     QStringLiteral("FROM"),      QStringLiteral("WHERE"),     QStringLiteral("ORDER"),
        QStringLiteral("BY"),         QStringLiteral("GROUP"),     QStringLiteral("HAVING"),    QStringLiteral("TOP"),
        QStringLiteral("AS"),         QStringLiteral("IS"),        QStringLiteral("IN"),        QStringLiteral("OUT"),
        QStringLiteral("INOUT"),      QStringLiteral("DEFAULT"),   QStringLiteral("BEGIN"),     QStringLiteral("END"),
        QStringLiteral("DECLARE"),    QStringLiteral("RETURN"),    QStringLiteral("RETURNS"),   QStringLiteral("IF"),
        QStringLiteral("THEN"),       QStringLiteral("ELSE"),      QStringLiteral("ELSIF"),     QStringLiteral("ELSEIF"),
        QStringLiteral("LOOP"),       QStringLiteral("FOR"),       QStringLiteral("WHILE"),     QStringLiteral("NULL"),
        QStringLiteral("NOT"),        QStringLiteral("AND"),       QStringLiteral("OR"),        QStringLiteral("ASC"),
        QStringLiteral("DESC"),       QStringLiteral("LIMIT"),     QStringLiteral("OFFSET"),    QStringLiteral("FETCH"),
        QStringLiteral("FIRST"),      QStringLiteral("NEXT"),      QStringLiteral("ROW"),       QStringLiteral("ROWS"),
        QStringLiteral("ONLY"),       QStringLiteral("INTO"),      QStringLiteral("VALUES"),    QStringLiteral("SET"),
        QStringLiteral("INSERT"),     QStringLiteral("UPDATE"),    QStringLiteral("DELETE"),    QStringLiteral("MERGE"),
        QStringLiteral("CREATE"),     QStringLiteral("REPLACE"),   QStringLiteral("ALTER"),     QStringLiteral("DROP"),
        QStringLiteral("PROCEDURE"),  QStringLiteral("PROC"),      QStringLiteral("FUNCTION"),  QStringLiteral("TRIGGER"),
        QStringLiteral("VIEW"),       QStringLiteral("MATERIALIZED"), QStringLiteral("TABLE"),  QStringLiteral("INDEX"),
        QStringLiteral("SEQUENCE"),   QStringLiteral("TYPE"),      QStringLiteral("PACKAGE"),   QStringLiteral("BODY"),
        QStringLiteral("OBJECT"),     QStringLiteral("RECORD"),    QStringLiteral("INT"),       QStringLiteral("INTEGER"),
        QStringLiteral("BIGINT"),     QStringLiteral("SMALLINT"),  QStringLiteral("DECIMAL"),   QStringLiteral("NUMERIC"),
        QStringLiteral("NUMBER"),     QStringLiteral("FLOAT"),     QStringLiteral("DOUBLE"),    QStringLiteral("VARCHAR"),
        QStringLiteral("VARCHAR2"),   QStringLiteral("NVARCHAR"),  QStringLiteral("NVARCHAR2"), QStringLiteral("CHAR"),
        QStringLiteral("NCHAR"),      QStringLiteral("TEXT"),      QStringLiteral("CLOB"),      QStringLiteral("NCLOB"),
        QStringLiteral("BLOB"),       QStringLiteral("DATE"),      QStringLiteral("DATETIME"),  QStringLiteral("DATETIME2"),
        QStringLiteral("TIMESTAMP"),  QStringLiteral("BIT"),       QStringLiteral("BOOLEAN"),   QStringLiteral("BOOL"),
        QStringLiteral("ON"),         QStringLiteral("AFTER"),     QStringLiteral("BEFORE"),    QStringLiteral("INSTEAD"),
        QStringLiteral("OF"),         QStringLiteral("EACH"),      QStringLiteral("STATEMENT"), QStringLiteral("PRIMARY"),
        QStringLiteral("KEY"),        QStringLiteral("FOREIGN"),   QStringLiteral("REFERENCES"), QStringLiteral("CHECK"),
        QStringLiteral("UNIQUE"),     QStringLiteral("CONSTRAINT"), QStringLiteral("JOIN"),     QStringLiteral("INNER"),
        QStringLiteral("LEFT"),       QStringLiteral("RIGHT"),     QStringLiteral("FULL"),      QStringLiteral("CROSS"),
        QStringLiteral("OUTER"),      QStringLiteral("UNION"),     QStringLiteral("ALL"),       QStringLiteral("DISTINCT"),
        QStringLiteral("EXISTS"),     QStringLiteral("BETWEEN"),   QStringLiteral("LIKE"),      QStringLiteral("ILIKE"),
        QStringLiteral("CASE"),       QStringLiteral("WHEN"),      QStringLiteral("CAST"),      QStringLiteral("CONVERT"),
        QStringLiteral("COALESCE"),   QStringLiteral("NVL"),       QStringLiteral("COUNT"),     QStringLiteral("SUM"),
        QStringLiteral("AVG"),        QStringLiteral("MIN"),       QStringLiteral("MAX"),       QStringLiteral("OVER"),
        QStringLiteral("PARTITION"),  QStringLiteral("WITH"),      QStringLiteral("IDENTITY"),  QStringLiteral("COMMIT"),
        QStringLiteral("ROLLBACK"),   QStringLiteral("SAVEPOINT"), QStringLiteral("EXCEPTION"), QStringLiteral("RAISE"),
        QStringLiteral("PRAGMA"),     QStringLiteral("NOCOUNT"),   QStringLiteral("NOCACHE"),   QStringLiteral("NOCYCLE"),
        QStringLiteral("CYCLE"),      QStringLiteral("CACHE"),     QStringLiteral("START"),     QStringLiteral("INCREMENT"),
        QStringLiteral("MINVALUE"),   QStringLiteral("MAXVALUE"),  QStringLiteral("CURRENT_TIMESTAMP"), QStringLiteral("SYSDATE"),
        QStringLiteral("SYSTIMESTAMP"), QStringLiteral("DUAL"),    QStringLiteral("NEW"),       QStringLiteral("OLD"),
        QStringLiteral("NEXTVAL"),    QStringLiteral("CURRVAL"),   QStringLiteral("USING"),     QStringLiteral("OPEN"),
        QStringLiteral("CLOSE"),      QStringLiteral("CURSOR"),    QStringLiteral("BULK"),      QStringLiteral("COLLECT"),
        QStringLiteral("FORALL"),     QStringLiteral("EXIT"),      QStringLiteral("CONTINUE"),  QStringLiteral("GOTO"),
        QStringLiteral("READONLY"),   QStringLiteral("OUTPUT"),    QStringLiteral("EXEC"),      QStringLiteral("EXECUTE"),
        QStringLiteral("CALL"),       QStringLiteral("GRANT"),     QStringLiteral("TRUE"),      QStringLiteral("FALSE"),
        QStringLiteral("ROWNUM"),     QStringLiteral("ROWID"),     QStringLiteral("LEVEL")};
    return kw.contains(upperWord);
}

static QString unquoteSqlTokenLocal(const QString &raw) {
    int endPos = 0;
    SqlIdentToken tok;
    return parseSqlIdentAt(raw.trimmed(), 0, endPos, tok) ? tok.unquoted : raw.trimmed();
}

static QString alignBodyIdentifiersToTargetCase(const QString &ddl,
                                                DatabaseKind targetKind,
                                                const QString &effTargetSchema,
                                                const QHash<QString, QString> &objectTargetNameMap,
                                                const QHash<QString, QString> &columnTargetNameMap,
                                                IdentifierCasePolicy casePolicy) {
    if (ddl.trimmed().isEmpty())
        return ddl;
    const bool upperFoldTarget = isOracleFamily(targetKind) || targetKind == K::Dameng || targetKind == K::Db2;
    const bool lowerFoldTarget = isPostgresFamily(targetKind);
    if (!upperFoldTarget && !lowerFoldTarget)
        return ddl;

    // Collect declared parameter and local variable identifiers so we never quote them as table columns.
    QSet<QString> localSymbols;
    {
        static const QRegularExpression paramBlockRx(
            QStringLiteral("^\\s*CREATE\\s+(?:OR\\s+(?:REPLACE|ALTER)\\s+)?(?:PROCEDURE|PROC|FUNCTION)\\s+"
                           "(?:[^(\\s]+)\\s*\\(([\\s\\S]*?)\\)\\s*(?:RETURN\\b|\\bAS\\b|\\bIS\\b|\\bBEGIN\\b)"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto pm = paramBlockRx.match(ddl); pm.hasMatch()) {
            const QStringList items = pm.captured(1).split(QLatin1Char(','));
            for (const QString &item : items) {
                const auto m = QRegularExpression(QStringLiteral("^\\s*([`\"\\[]?[A-Za-z_][A-Za-z0-9_$#]*[`\"\\]]?)"))
                                   .match(item);
                if (m.hasMatch())
                    localSymbols.insert(unquoteSqlTokenLocal(m.captured(1)).toCaseFolded());
            }
        }
        static const QRegularExpression declVarRx(
            QStringLiteral("\\bDECLARE\\b([\\s\\S]*?)\\bBEGIN\\b"),
            QRegularExpression::CaseInsensitiveOption);
        if (const auto dm = declVarRx.match(ddl); dm.hasMatch()) {
            const QStringList items = dm.captured(1).split(QLatin1Char(';'));
            for (const QString &item : items) {
                const auto m = QRegularExpression(QStringLiteral("^\\s*([`\"\\[]?[A-Za-z_][A-Za-z0-9_$#]*[`\"\\]]?)"))
                                   .match(item);
                if (m.hasMatch())
                    localSymbols.insert(unquoteSqlTokenLocal(m.captured(1)).toCaseFolded());
            }
        }
    }

    const QByteArray bytes = ddl.toUtf8();
    const auto lexed = sql::lex({bytes.constData(), size_t(bytes.size())}, scriptDialect(targetKind));
    if (lexed.tokens.empty())
        return ddl;

    QVector<size_t> codeIndices;
    codeIndices.reserve(lexed.tokens.size());
    for (size_t idx = 0; idx < lexed.tokens.size(); ++idx) {
        if (lexed.tokens[idx].kind != sql::TokenKind::Comment)
            codeIndices.push_back(idx);
    }
    if (codeIndices.isEmpty())
        return ddl;

    auto tokenSlice = [&](size_t idx) -> QString {
        const auto &tk = lexed.tokens[idx];
        return QString::fromUtf8(bytes.constData() + tk.begin, static_cast<int>(tk.end - tk.begin));
    };
    auto isIdentOrWord = [&](size_t idx) -> bool {
        const auto k = lexed.tokens[idx].kind;
        return k == sql::TokenKind::Word || k == sql::TokenKind::Identifier;
    };
    auto decodeIdent = [&](size_t idx) -> QString {
        return unquoteSqlTokenLocal(tokenSlice(idx));
    };
    auto isSymbolChar = [&](size_t idx, QLatin1Char ch) -> bool {
        return lexed.tokens[idx].kind == sql::TokenKind::Symbol && tokenSlice(idx) == QString(ch);
    };

    struct ReplacementSpan {
        qsizetype begin = 0;
        qsizetype end = 0;
        QString replacement;
    };
    QVector<ReplacementSpan> replacements;

    const int nCode = codeIndices.size();
    for (int ci = 0; ci < nCode; ++ci) {
        const size_t tIdx = codeIndices[ci];
        if (!isIdentOrWord(tIdx))
            continue;

        const QString ident = decodeIdent(tIdx);
        const QString fold = ident.toCaseFolded();
        const QString upperWord = ident.toUpper();
        const bool wasQuoted = (lexed.tokens[tIdx].kind == sql::TokenKind::Identifier);

        // 1. Check schema.object pair (or table_alias.col)
        if (ci + 2 < nCode && isSymbolChar(codeIndices[ci + 1], QLatin1Char('.')) && isIdentOrWord(codeIndices[ci + 2])) {
            const size_t objTIdx = codeIndices[ci + 2];
            const QString childIdent = decodeIdent(objTIdx);
            const QString childFold = childIdent.toCaseFolded();
            const bool childQuoted = (lexed.tokens[objTIdx].kind == sql::TokenKind::Identifier);

            if (!effTargetSchema.trimmed().isEmpty() && ident.compare(effTargetSchema.trimmed(), Qt::CaseInsensitive) == 0) {
                // Schema qualifier + target object
                const QString qSchema = quoteIdentifier(effTargetSchema.trimmed(), targetKind);
                if (tokenSlice(tIdx) != qSchema) {
                    replacements.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                            static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                            qSchema});
                }
                const QString mappedObj = objectTargetNameMap.contains(childFold)
                                              ? objectTargetNameMap.value(childFold)
                                              : transformIdentifierCase(childIdent, casePolicy, targetKind);
                const QString qObj = quoteIdentifier(mappedObj, targetKind);
                if (tokenSlice(objTIdx) != qObj) {
                    replacements.push_back({static_cast<qsizetype>(lexed.tokens[objTIdx].begin),
                                            static_cast<qsizetype>(lexed.tokens[objTIdx].end),
                                            qObj});
                }
                ci += 2;
                continue;
            }
            if (columnTargetNameMap.contains(childFold)) {
                const QString mappedCol = columnTargetNameMap.value(childFold);
                if (childQuoted || needsQuotingForTargetCase(mappedCol, targetKind)) {
                    const QString qCol = quoteIdentifier(mappedCol, targetKind);
                    if (tokenSlice(objTIdx) != qCol) {
                        replacements.push_back({static_cast<qsizetype>(lexed.tokens[objTIdx].begin),
                                                static_cast<qsizetype>(lexed.tokens[objTIdx].end),
                                                qCol});
                    }
                }
            }
            ci += 2;
            continue;
        }

        // Skip dot suffixes already handled, bind prefixes (:param), or SQL Server @params
        if (ci > 0 && (isSymbolChar(codeIndices[ci - 1], QLatin1Char('.')) ||
                       isSymbolChar(codeIndices[ci - 1], QLatin1Char(':')) ||
                       isSymbolChar(codeIndices[ci - 1], QLatin1Char('@')))) {
            continue;
        }

        // 2. Unqualified object after FROM / JOIN / INTO / UPDATE / REFERENCES / VIEW / TABLE / PROCEDURE / FUNCTION / TRIGGER
        if (ci > 0 && !wasQuoted && isIdentOrWord(codeIndices[ci - 1])) {
            const QString prevUpper = decodeIdent(codeIndices[ci - 1]).toUpper();
            if ((prevUpper == QLatin1String("FROM") || prevUpper == QLatin1String("JOIN") ||
                 prevUpper == QLatin1String("INTO") || prevUpper == QLatin1String("UPDATE") ||
                 prevUpper == QLatin1String("REFERENCES") || prevUpper == QLatin1String("TABLE") ||
                 prevUpper == QLatin1String("VIEW") || prevUpper == QLatin1String("PROCEDURE") ||
                 prevUpper == QLatin1String("FUNCTION") || prevUpper == QLatin1String("TRIGGER")) &&
                objectTargetNameMap.contains(fold)) {
                const QString mappedObj = objectTargetNameMap.value(fold);
                if (needsQuotingForTargetCase(mappedObj, targetKind) || casePolicy != IdentifierCasePolicy::Preserve) {
                    const QString qObj = quoteIdentifier(mappedObj, targetKind);
                    if (tokenSlice(tIdx) != qObj) {
                        replacements.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                                static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                                qObj});
                    }
                }
                continue;
            }
        }

        // 3. Column / view projection identifier references
        const bool nextIsCallParen = (ci + 1 < nCode && isSymbolChar(codeIndices[ci + 1], QLatin1Char('(')));
        if (!nextIsCallParen && !localSymbols.contains(fold) &&
            (wasQuoted || !isCommonSqlKeywordUpper(upperWord)) &&
            columnTargetNameMap.contains(fold)) {
            const QString mappedCol = columnTargetNameMap.value(fold);
            if (wasQuoted || needsQuotingForTargetCase(mappedCol, targetKind)) {
                const QString qCol = quoteIdentifier(mappedCol, targetKind);
                if (tokenSlice(tIdx) != qCol) {
                    replacements.push_back({static_cast<qsizetype>(lexed.tokens[tIdx].begin),
                                            static_cast<qsizetype>(lexed.tokens[tIdx].end),
                                            qCol});
                }
            }
        }
    }

    if (replacements.isEmpty())
        return ddl;

    QByteArray out;
    out.reserve(bytes.size() + replacements.size() * 4);
    qsizetype cursor = 0;
    for (const auto &rep : replacements) {
        if (rep.begin < cursor || rep.end > bytes.size())
            continue;
        out.append(bytes.constData() + cursor, rep.begin - cursor);
        out.append(rep.replacement.toUtf8());
        cursor = rep.end;
    }
    out.append(bytes.constData() + cursor, bytes.size() - cursor);
    return QString::fromUtf8(out);
}

void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt);

static QString computeAlignedObjectTargetName(const MigrationObjectPlan &obj,
                                              ObjectConflictPolicy objectConflict,
                                              IdentifierCasePolicy casePolicy,
                                              DatabaseKind targetDriver) {
    QString baseTarget = obj.targetName.trimmed();
    QString renameSuffix;
    if (objectConflict == ObjectConflictPolicy::Rename) {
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
    return transformIdentifierCase(baseTarget, casePolicy, targetDriver) + renameSuffix;
}

static void collectViewAliasesForAlignment(const MigrationObjectPlan &obj,
                                           IdentifierCasePolicy casePolicy,
                                           DatabaseKind targetDriver,
                                           QHash<QString, QString> &globalColumnTargetNameMap) {
    if (obj.kind != MigrationObjectKind::View && obj.kind != MigrationObjectKind::MaterializedView)
        return;
    static const QRegularExpression viewAliasRx(
        QStringLiteral("\\bAS\\s+(?:(?:\"([^\"]+)\")|(?:\\[([^\\]]+)\\])|(?:`([^`]+)`)|([A-Za-z_][A-Za-z0-9_$#]*)\\b)"),
        QRegularExpression::CaseInsensitiveOption);
    const QString viewSrc = obj.sourceDdl.isEmpty() ? obj.convertedDdl : obj.sourceDdl;
    auto vm = viewAliasRx.globalMatch(viewSrc);
    while (vm.hasNext()) {
        const auto m = vm.next();
        QString alias;
        for (int g = 1; g <= 4; ++g) {
            if (!m.captured(g).isEmpty()) {
                alias = m.captured(g);
                break;
            }
        }
        const QString upperAlias = alias.toUpper();
        if (!alias.isEmpty() && upperAlias != QLatin1String("SELECT") &&
            upperAlias != QLatin1String("WITH") && !isCommonSqlKeywordUpper(upperAlias)) {
            const QString tgtAlias = transformIdentifierCase(alias, casePolicy, targetDriver);
            globalColumnTargetNameMap.insert(alias.toCaseFolded(), tgtAlias);
        }
    }
}

static QStringList buildAlignmentSourceQualifiers(const ConnectionProfile &source,
                                                const MigrationTaskPlan &plan,
                                                const QString &objectSchema) {
    QStringList srcQuals = collectSourceQualifiers(source, plan.sourceSchemas);
    const QString srcDb = plan.sourceDatabase.trimmed().isEmpty() ? source.database.trimmed() : plan.sourceDatabase.trimmed();
    if (!isSqliteFamily(source.driver) && !srcDb.isEmpty() && !srcQuals.contains(srcDb))
        srcQuals.append(srcDb);
    if (!objectSchema.trimmed().isEmpty() && !srcQuals.contains(objectSchema.trimmed()))
        srcQuals.append(objectSchema.trimmed());
    return srcQuals;
}

static void rewriteNonTableObjectWithPolicy(const ConnectionProfile &source,
                                          const ConnectionProfile &target,
                                          const QString &effTargetSchema,
                                          const QStringList &objQuals,
                                          IdentifierCasePolicy casePolicy,
                                          bool caseSensitiveMatching,
                                          const QHash<QString, QString> &objectTargetNameMap,
                                          const QHash<QString, QString> &globalColumnTargetNameMap,
                                          MigrationObjectPlan &obj) {
    if (obj.manuallyEdited)
        return;
    if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView)
        obj.semanticAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
    if (!obj.aiPreConverted &&
        (source.driver != target.driver || obj.convertedDdl.trimmed().isEmpty()) &&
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
    if (source.driver != target.driver) {
        obj.convertedDdl = alignBodyIdentifiersToTargetCase(
            obj.convertedDdl, target.driver, effTargetSchema,
            objectTargetNameMap, globalColumnTargetNameMap, casePolicy);
    }
    if (target.driver == K::Dameng && source.driver != target.driver)
        obj.convertedDdl = foldDamengDdlIdentifiers(obj.convertedDdl, effTargetSchema, casePolicy);
}

void alignSingleObjectIdentifierCaseAndSchema(const ConnectionProfile &source,
                                              const ConnectionProfile &target,
                                              const MigrationTaskPlan &contextPlan,
                                              MigrationObjectPlan &obj) {
    const IdentifierCasePolicy casePolicy = contextPlan.identifierCasePolicy;
    const bool caseSensitiveMatching = contextPlan.caseSensitiveMatching;
    const QString effTargetSchema = effectiveSchemaName(target, contextPlan.targetSchema);

    QHash<QString, QString> objectTargetNameMap;
    QHash<QString, QString> globalColumnTargetNameMap;

    for (const auto &ctxObj : contextPlan.objects) {
        const QString tgt = computeAlignedObjectTargetName(ctxObj, contextPlan.objectConflict, casePolicy, target.driver);
        objectTargetNameMap.insert(ctxObj.name.toCaseFolded(), tgt);
        objectTargetNameMap.insert(tgt.toCaseFolded(), tgt);
        collectViewAliasesForAlignment(ctxObj, casePolicy, target.driver, globalColumnTargetNameMap);
        if (ctxObj.kind != MigrationObjectKind::Table)
            continue;
        const auto &tp = ctxObj.tablePlan;
        for (int i = 0; i < tp.targetDefinition.columns.size(); ++i) {
            const auto &col = tp.targetDefinition.columns[i];
            QString srcColName = col.originalName.trimmed().isEmpty() ? col.name : col.originalName.trimmed();
            if (i < tp.columnMappings.size() && !tp.columnMappings[i].columnName.trimmed().isEmpty())
                srcColName = tp.columnMappings[i].columnName.trimmed();
            QString baseCol = srcColName;
            if (i < tp.columnMappings.size() && !tp.columnMappings[i].targetColumnName.trimmed().isEmpty() &&
                tp.columnMappings[i].targetColumnName.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = tp.columnMappings[i].targetColumnName.trimmed();
            } else if (col.name.compare(srcColName, Qt::CaseInsensitive) != 0) {
                baseCol = col.name;
            }
            const QString nextColName = transformIdentifierCase(baseCol, casePolicy, target.driver);
            globalColumnTargetNameMap.insert(srcColName.toCaseFolded(), nextColName);
            globalColumnTargetNameMap.insert(col.name.toCaseFolded(), nextColName);
        }
    }

    obj.targetName = computeAlignedObjectTargetName(obj, contextPlan.objectConflict, casePolicy, target.driver);
    objectTargetNameMap.insert(obj.name.toCaseFolded(), obj.targetName);
    objectTargetNameMap.insert(obj.targetName.toCaseFolded(), obj.targetName);
    collectViewAliasesForAlignment(obj, casePolicy, target.driver, globalColumnTargetNameMap);

    const QStringList objQuals = buildAlignmentSourceQualifiers(source, contextPlan, obj.schema);
    if (obj.kind != MigrationObjectKind::Table) {
        rewriteNonTableObjectWithPolicy(source, target, effTargetSchema, objQuals, casePolicy,
                                        caseSensitiveMatching, objectTargetNameMap,
                                        globalColumnTargetNameMap, obj);
    } else if (!obj.manuallyEdited) {
        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
            obj.convertedDdl, objQuals, effTargetSchema,
            source.driver, target.driver, caseSensitiveMatching);
        obj.convertedDdl = rewriteObjectNameInDdl(
            obj.convertedDdl, obj.kind, obj.name, obj.targetName, target.driver);
    }
}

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

    // Pass 1: Update targetName and column names across all objects, collecting table/column rename maps for FKs and bodies.
    QHash<QString, QString> tableNameMap;
    QHash<QString, QString> objectTargetNameMap;
    QHash<QString, QString> globalColumnTargetNameMap;
    QHash<QString, QHash<QString, QString>> tableColMaps;
    QHash<const MigrationObjectPlan *, QHash<QString, QString>> previousColumnMaps;

    for (auto &obj : plan.objects) {
        obj.targetName = computeAlignedObjectTargetName(obj, plan.objectConflict, casePolicy, target.driver);
        objectTargetNameMap.insert(obj.name.toCaseFolded(), obj.targetName);
        objectTargetNameMap.insert(obj.targetName.toCaseFolded(), obj.targetName);
        collectViewAliasesForAlignment(obj, casePolicy, target.driver, globalColumnTargetNameMap);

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
            globalColumnTargetNameMap.insert(srcColName.toCaseFolded(), nextColName);
            globalColumnTargetNameMap.insert(col.name.toCaseFolded(), nextColName);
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
                if (!tobj.name.trimmed().isEmpty()) {
                    QString baseObjName = tobj.name.trimmed();
                    if (!tobj.originalName.trimmed().isEmpty() &&
                        tobj.originalName.trimmed().compare(baseObjName, Qt::CaseInsensitive) == 0) {
                        baseObjName = tobj.originalName.trimmed();
                    }
                    tobj.name = transformIdentifierCase(baseObjName, casePolicy, target.driver);
                }

                auto mappedColumn = [&](const QString &c) {
                    const QString ck = keyFor(c);
                    return ownColMap.contains(ck) ? ownColMap.value(ck)
                                                  : transformIdentifierCase(c, casePolicy, target.driver);
                };
                for (QString &c : tobj.columns) {
                    c = mappedColumn(c);
                }

                if (tobj.kind == TableObjectKind::Index) {
                    if (classifyIndexStorageType(tobj.method) != IndexStorageType::ColumnStore) {
                        for (auto &included : tobj.referenceColumns)
                            included = mappedColumn(included);
                    }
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
                        tobj.columns.clear();
                        for (const auto &key : *keys)
                            tobj.columns.append(key.column);
                        tobj.expression = renderIndexKeysFromIr(*keys, target.driver);
                    }
                    if (!tobj.constraint && source.driver != target.driver) {
                        const IndexMigrationDecision decision =
                            evaluateIndexMigration(tobj, source.driver, target.driver, tp.targetDefinition.columns);
                        tobj.migrationIssue =
                            decision.disposition == ConversionDisposition::Equivalent ? QString{} : decision.reason;
                        if (tobj.migrationIssue.isEmpty() && decision.ir.storageKind == IndexStorageType::BTree &&
                            !decision.ir.clustered)
                            tobj.method.clear();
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
                    const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
                    if (!stage2Ddl.isEmpty()) {
                        obj.convertedDdl = stage2Ddl;
                    } else if (!tp.createTableDdl.trimmed().isEmpty()) {
                        obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                            tp.createTableDdl.trimmed(), objQuals, effTargetSchema,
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
            rewriteNonTableObjectWithPolicy(source, target, effTargetSchema, objQuals, casePolicy,
                                            caseSensitiveMatching, objectTargetNameMap,
                                            globalColumnTargetNameMap, obj);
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
                        addUniqueNote(notes, quesail::trText(QStringLiteral("统一 SQL 编译器 IR 已完成 %1 处跨方言语法转换")).arg(conv.changes.size()));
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
        addUniqueNote(notes, quesail::trText(QStringLiteral("SQL 编译器无法生成目标定义：%1")).arg(compilerFailure));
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
                    *adjustmentNote = quesail::trText(QStringLiteral("数值类型放宽：%1 -> %2")).arg(trimmed, widened);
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
                        *adjustmentNote = quesail::trText(QStringLiteral("指定列长度覆盖：%1 -> %2")).arg(trimmed, res);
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
            *adjustmentNote = quesail::trText(QStringLiteral("指定列长度覆盖：%1 -> %2")).arg(trimmed, result);
        else
            *adjustmentNote = quesail::trText(QStringLiteral("列长度策略调整：%1 -> %2")).arg(trimmed, result);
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

        std::optional<IndexMigrationDecision> indexDecision;
        QString migrationIssue = rawObj.migrationIssue;
        QString dstSql;
        QString degradedSql;
        if (isSecondaryIndex) {
            indexDecision = evaluateIndexMigration(rawObj, source.driver, target.driver, workDef.columns);
            if (indexDecision->disposition == ConversionDisposition::Equivalent ||
                indexDecision->disposition == ConversionDisposition::Compatible) {
                TableObject renderObj = rawObj;
                if (indexDecision->disposition == ConversionDisposition::Equivalent) {
                    renderObj.migrationIssue.clear();
                    renderObj.protectedReason.clear();
                }
                QString renderIssue;
                dstSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, renderObj, &renderIssue);
                if (dstSql.isEmpty()) {
                    if (migrationIssue.isEmpty())
                        migrationIssue = !indexDecision->reason.isEmpty()
                                             ? indexDecision->reason
                                             : (renderIssue.isEmpty() ? QStringLiteral("目标库未生成可执行的索引定义") : renderIssue);
                    indexDecision->disposition = ConversionDisposition::ManualRequired;
                    indexDecision->conversionStatus = DdlConversionStatus::ManualRequired;
                }
            } else if (indexDecision->disposition == ConversionDisposition::Degradable &&
                       indexDecision->canDegradeToBTree) {
                TableObject btreeObj = rawObj;
                btreeObj.method.clear();
                btreeObj.referenceColumns.clear();
                btreeObj.protectedReason.clear();
                btreeObj.migrationIssue.clear();
                if (!indexDecision->ir.keyColumns.isEmpty()) {
                    btreeObj.columns.clear();
                    for (const auto &kcol : indexDecision->ir.keyColumns)
                        btreeObj.columns.append(kcol.column);
                    btreeObj.expression = renderIndexKeysFromIr(indexDecision->ir.keyColumns, target.driver);
                }
                degradedSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, btreeObj);
                degradedSql = rewriteSchemaAndDatabaseReferences(
                    degradedSql, srcQualifiers, effTargetSchema, source.driver, target.driver, caseSensitive);
            }
            if (migrationIssue.isEmpty() && indexDecision->disposition != ConversionDisposition::Equivalent)
                migrationIssue = indexDecision->reason;
        } else {
            if (migrationIssue.isEmpty()) {
                QString renderIssue;
                dstSql = renderSingleObjectSql(scopedDst, existingDstStub, workDef, rawObj, &renderIssue);
            }
            if (dstSql.isEmpty() && migrationIssue.isEmpty())
                continue;
        }
        dstSql = rewriteSchemaAndDatabaseReferences(
            dstSql, srcQualifiers, effTargetSchema, source.driver, target.driver, caseSensitive);

        QString srcSql;
        if (const auto srcMatch = findMatchingSourceObj(rawObj, i)) {
            srcSql = renderSingleObjectSql(source, existingSrcStub, srcWorkDef, *srcMatch);
            if (srcSql.isEmpty() && srcMatch->kind == TableObjectKind::Index && !srcMatch->constraint)
                srcSql = renderSourceIndexFallbackSql(source, srcWorkDef, *srcMatch);
        } else if (!prevByKey.contains(subKey) || prevByKey.value(subKey).sourceDdl.trimmed().isEmpty()) {
            if (rawObj.kind == TableObjectKind::Index && !rawObj.constraint)
                srcSql = renderSourceIndexFallbackSql(source, srcWorkDef, rawObj);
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
        sub.degradedDdl = degradedSql;
        if (indexDecision) {
            sub.semanticAudit = indexDecision->audit;
            sub.expectedIndex = indexDecision->ir;
            sub.disposition = indexDecision->disposition;
            sub.indexStorageKind = indexDecision->ir.storageKind;
            sub.indexClustered = indexDecision->ir.clustered;
            sub.storageTypeLabel = indexDecision->storageLabel;
            sub.incompatibilityCategory = indexDecision->categoryLabel;
            sub.incompatibilityReason = !migrationIssue.isEmpty() ? migrationIssue : indexDecision->reason;
            sub.migrationImpact = indexDecision->impact;
            sub.migrationRecommendation = indexDecision->recommendation;
            sub.allowAiSuggestion = indexDecision->allowAiSuggestion;
            sub.conversionStatus = indexDecision->conversionStatus;

            if (sub.disposition == ConversionDisposition::Skippable ||
                sub.disposition == ConversionDisposition::Degradable) {
                sub.convertedDdl.clear();
                sub.conversionNotes.append(
                    quesail::trText(QStringLiteral("默认跳过 · %1")).arg(sub.incompatibilityCategory));
                sub.conversionNotes.append(quesail::trText(QStringLiteral("类型：%1")).arg(sub.storageTypeLabel));
                sub.conversionNotes.append(quesail::trText(QStringLiteral("原因：%1")).arg(sub.incompatibilityReason));
                if (!sub.migrationImpact.isEmpty())
                    sub.conversionNotes.append(quesail::trText(QStringLiteral("影响：%1")).arg(sub.migrationImpact));
                if (!sub.migrationRecommendation.isEmpty())
                    sub.conversionNotes.append(quesail::trText(QStringLiteral("建议：%1")).arg(sub.migrationRecommendation));
            } else if (!migrationIssue.isEmpty()) {
                sub.conversionNotes.append(migrationIssue);
            }
        } else if (!migrationIssue.isEmpty()) {
            sub.disposition = ConversionDisposition::ManualRequired;
            sub.conversionStatus = DdlConversionStatus::ManualRequired;
            sub.conversionNotes.append(migrationIssue);
        }

        if (indexDecision)
            addUniqueNote(sub.conversionNotes, semanticAuditSummary(sub.semanticAudit));

        if (prevByKey.contains(subKey)) {
            const auto &prev = prevByKey.value(subKey);
            sub.selected = prev.selected;
            sub.manuallyEdited = prev.manuallyEdited;
            sub.editedDdl = prev.editedDdl;
            sub.sourceDdl = !srcSql.isEmpty() ? srcSql : prev.sourceDdl;
            sub.manuallyEdited = sub.manuallyEdited && hasExecutableSqlTokens(sub.editedDdl, dstKind);
            if (sub.manuallyEdited)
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
                addUniqueNote(obj.conversionNotes, quesail::trText(QStringLiteral("字段 %1: %2")).arg(col.name, adjNote));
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
            const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
            if (!stage2Ddl.isEmpty())
                obj.convertedDdl = stage2Ddl;
            else if (!tp.createTableDdl.trimmed().isEmpty())
                obj.convertedDdl = tp.createTableDdl.trimmed();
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

            // Target DDL (Stage 2 only: base table + primary key; secondary indexes & foreign keys run in Stage 4)
            TableDefinition targetDefForDdl = tp.targetDefinition;
            if (!targetDefForDdl.columns.isEmpty()) {
                try {
                    tp.createTableDdl = createTableSql(scopedDst, targetDefForDdl);
                } catch (const std::exception &) {
                }
            }
            obj.splitDdl = buildSplitTableDdl(scopedDst, targetDefForDdl);
            rewriteSplitDdlQualifiers(obj.splitDdl, objSrcQuals, plan.targetSchema,
                                      source.driver, target.driver, plan.caseSensitiveMatching);
            const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
            if (!stage2Ddl.isEmpty()) {
                obj.convertedDdl = stage2Ddl;
            } else if (!tp.createTableDdl.trimmed().isEmpty()) {
                obj.convertedDdl = rewriteSchemaAndDatabaseReferences(
                    tp.createTableDdl.trimmed(), objSrcQuals, plan.targetSchema,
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
                                      quesail::trText(QStringLiteral("字段 %1 (%2 -> %3) 长度限制已适配"))
                                          .arg(cm.columnName, cm.sourceType, cm.targetType));
                        escalateStatus(obj.conversionStatus, DdlConversionStatus::Warning);
                    }
                }
            }

            obj.tablePlan = tp;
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
                if (objKind == MigrationObjectKind::View || objKind == MigrationObjectKind::MaterializedView)
                    obj.semanticAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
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
            *errorOut = quesail::trText(QStringLiteral("无法创建检查点目录：%1")).arg(checkpointDir);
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
            *errorOut = quesail::trText(QStringLiteral("打开检查点文件失败：%1")).arg(file.errorString());
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("提交检查点文件失败：%1")).arg(file.errorString());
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
    errReport.sourceVersion = source.serverVersion.trimmed();
    errReport.targetVersion = target.serverVersion.trimmed();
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
        err.rawMessage = quesail::trText(QStringLiteral("未在迁移计划中找到表对象：%1")).arg(objectKey);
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

namespace {

QString formatDbTypeAndVersion(DatabaseKind kind, const QString &version) {
    const QString name = kind == DatabaseKind::Unknown ? QStringLiteral("未知数据库") : databaseKindName(kind);
    const QString ver = version.trimmed();
    return ver.isEmpty() ? quesail::trText(QStringLiteral("%1（版本未提供）")).arg(name)
                         : QStringLiteral("%1 %2").arg(name, ver);
}

void appendCommentedSqlBlock(QStringList &out, const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return;
    const QStringList lines = trimmed.split(QLatin1Char('\n'));
    for (const QString &line : lines)
        out.append(QStringLiteral("-- ") + line);
}

QString ensureExecutableSqlSemicolon(const QString &sql) {
    QString out = sql.trimmed();
    if (!out.isEmpty() && !out.endsWith(QLatin1Char(';')))
        out.append(QLatin1Char(';'));
    return out;
}

const MigrationObjectPlan *findParentObjectPlan(const MigrationTaskPlan &plan,
                                                const QString &parentKeyHint,
                                                const QStringList &dependsOn,
                                                const QString &schema,
                                                const QString &objectName) {
    if (!parentKeyHint.trimmed().isEmpty()) {
        for (const auto &cand : plan.objects) {
            if (cand.objectKey == parentKeyHint)
                return &cand;
        }
    }
    if (objectName.startsWith(QStringLiteral("data:"), Qt::CaseInsensitive)) {
        const QStringList parts = objectName.split(QLatin1Char(':'));
        if (parts.size() >= 3) {
            const QString tblName = parts.mid(2).join(QLatin1Char(':'));
            for (const auto &cand : plan.objects) {
                if (cand.kind == MigrationObjectKind::Table &&
                    cand.name.compare(tblName, Qt::CaseInsensitive) == 0 &&
                    (parts[1].isEmpty() || cand.schema.compare(parts[1], Qt::CaseInsensitive) == 0)) {
                    return &cand;
                }
            }
        }
    }
    for (const QString &dep : dependsOn) {
        const QString depName = dep.contains(QLatin1Char('.')) ? dep.section(QLatin1Char('.'), -1) : dep;
        for (const auto &cand : plan.objects) {
            if (cand.kind == MigrationObjectKind::Table &&
                (cand.objectKey == dep || cand.name.compare(depName, Qt::CaseInsensitive) == 0)) {
                return &cand;
            }
        }
    }
    for (const auto &cand : plan.objects) {
        if (cand.kind == MigrationObjectKind::Table &&
            !cand.sourceDdl.trimmed().isEmpty() &&
            cand.name.compare(objectName, Qt::CaseInsensitive) == 0 &&
            (schema.isEmpty() || cand.schema.compare(schema, Qt::CaseInsensitive) == 0)) {
            return &cand;
        }
    }
    return nullptr;
}

} // namespace

QString exportFailedObjectsSql(const MigrationTaskPlan &plan, const QVector<MigrationErrorRecord> &errors,
                               const QSet<QString> &selectedKeys,
                               const FailedObjectExportContext &context) {
    QHash<QString, MigrationErrorRecord> errorByKey;
    QStringList orderedKeys;
    for (const auto &e : errors) {
        if (!selectedKeys.isEmpty() && !selectedKeys.contains(e.objectKey))
            continue;
        if (!errorByKey.contains(e.objectKey)) {
            errorByKey.insert(e.objectKey, e);
            orderedKeys.append(e.objectKey);
        }
    }

    QHash<QString, MigrationObjectResult> resultByKey;
    for (const auto &r : context.objectResults) {
        if (!r.objectKey.isEmpty() && !resultByKey.contains(r.objectKey))
            resultByKey.insert(r.objectKey, r);
    }

    // Also allow single-object export for selectedKeys whose failure came from DDL conversion / report warnings
    // without a runtime execution error entry.
    for (const QString &selKey : selectedKeys) {
        if (errorByKey.contains(selKey))
            continue;
        const auto resIt = resultByKey.constFind(selKey);
        MigrationErrorRecord synth;
        synth.objectKey = selKey;
        synth.phase = MigrationPhase::SchemaCreate;
        synth.category = MigrationErrorCategory::Syntax;
        if (resIt != resultByKey.cend()) {
            synth.schema = resIt->schema;
            synth.objectName = resIt->objectName;
            synth.kind = resIt->kind;
            synth.rawMessage = resIt->errorSummary;
            synth.failedSql = resIt->targetDdl;
        }
        bool foundInPlan = false;
        for (const auto &obj : plan.objects) {
            if (obj.objectKey == selKey) {
                foundInPlan = true;
                synth.schema = obj.schema;
                synth.objectName = obj.name;
                synth.kind = obj.kind;
                if (synth.failedSql.isEmpty())
                    synth.failedSql = obj.activeTargetDdl();
                if (synth.rawMessage.isEmpty() && !obj.conversionNotes.isEmpty())
                    synth.rawMessage = obj.conversionNotes.join(QStringLiteral("；"));
                break;
            }
            for (const auto &sub : obj.subObjects) {
                if (sub.objectKey == selKey) {
                    foundInPlan = true;
                    synth.schema = sub.schema;
                    synth.objectName = QStringLiteral("%1.%2").arg(obj.name, sub.name);
                    synth.kind = sub.kind;
                    if (synth.failedSql.isEmpty())
                        synth.failedSql = sub.activeTargetDdl();
                    if (synth.rawMessage.isEmpty() && !sub.conversionNotes.isEmpty())
                        synth.rawMessage = sub.conversionNotes.join(QStringLiteral("；"));
                    break;
                }
            }
            if (foundInPlan)
                break;
        }
        if (foundInPlan || resIt != resultByKey.cend()) {
            errorByKey.insert(selKey, synth);
            orderedKeys.append(selKey);
        }
    }

    if (orderedKeys.isEmpty())
        return {};

    const QString srcDesc = formatDbTypeAndVersion(context.sourceDriver, context.sourceVersion);
    const QString dstDesc = formatDbTypeAndVersion(context.targetDriver, context.targetVersion);

    struct ResolvedFailedEntry {
        QString key;
        QString schema;
        QString sourceName;
        QString targetName;
        MigrationObjectKind kind = MigrationObjectKind::Table;
        MigrationErrorRecord err;
        QString sourceDdl;
        QString parentLabel;
        QString parentSourceDdl;
        bool hasConversionInfo = false;
        DdlConversionStatus convStatus = DdlConversionStatus::AutoSuccess;
        QStringList convNotes;
        QString plannedTargetDdl;
    };

    QVector<ResolvedFailedEntry> entries;
    QSet<QString> seenKeys;

    auto resolveForPlanObject = [&](const MigrationObjectPlan &obj, const QString &key, const MigrationErrorRecord &err) {
        ResolvedFailedEntry item;
        item.key = key;
        item.schema = obj.schema;
        item.sourceName = obj.name;
        item.targetName = obj.targetName.isEmpty() ? obj.name : obj.targetName;
        item.kind = obj.kind;
        item.err = err;
        item.sourceDdl = obj.sourceDdl.trimmed();
        item.hasConversionInfo = true;
        item.convStatus = obj.conversionStatus;
        item.convNotes = obj.conversionNotes;
        item.plannedTargetDdl = obj.activeTargetDdl().trimmed();

        const auto repIt = resultByKey.constFind(key);
        const QString parentHint = repIt != resultByKey.cend() ? repIt->parentObjectKey : QString{};
        if (repIt != resultByKey.cend()) {
            if (item.sourceDdl.isEmpty())
                item.sourceDdl = repIt->sourceDdl.trimmed();
            if (item.plannedTargetDdl.isEmpty())
                item.plannedTargetDdl = repIt->targetDdl.trimmed();
        }
        if (item.sourceDdl.isEmpty()) {
            if (const auto *p = findParentObjectPlan(plan, parentHint, obj.dependsOn, obj.schema, obj.name)) {
                item.parentLabel = QStringLiteral("%1 %2").arg(
                    migrationObjectKindLabel(p->kind),
                    p->schema.isEmpty() ? p->name : QStringLiteral("%1.%2").arg(p->schema, p->name));
                item.parentSourceDdl = p->sourceDdl.trimmed();
            }
        }
        entries.push_back(std::move(item));
    };

    for (const auto &obj : plan.objects) {
        if (errorByKey.contains(obj.objectKey) && !seenKeys.contains(obj.objectKey)) {
            seenKeys.insert(obj.objectKey);
            resolveForPlanObject(obj, obj.objectKey, errorByKey.value(obj.objectKey));
        }

        const QString dataKey = QStringLiteral("data:%1:%2").arg(obj.schema, obj.name);
        if (errorByKey.contains(dataKey) && !seenKeys.contains(dataKey)) {
            seenKeys.insert(dataKey);
            const auto &err = errorByKey.value(dataKey);
            ResolvedFailedEntry item;
            item.key = dataKey;
            item.schema = obj.schema;
            item.sourceName = obj.name;
            item.targetName = obj.targetName.isEmpty() ? obj.name : obj.targetName;
            item.kind = MigrationObjectKind::TableData;
            item.err = err;
            item.parentLabel = QStringLiteral("%1 %2").arg(
                migrationObjectKindLabel(obj.kind),
                obj.schema.isEmpty() ? obj.name : QStringLiteral("%1.%2").arg(obj.schema, obj.name));
            item.parentSourceDdl = obj.sourceDdl.trimmed();
            item.plannedTargetDdl = obj.previewInsertSql.trimmed();
            if (item.plannedTargetDdl.isEmpty())
                item.plannedTargetDdl = err.failedSql.trimmed();
            entries.push_back(std::move(item));
        }

        for (const auto &sub : obj.subObjects) {
            if (!errorByKey.contains(sub.objectKey) || seenKeys.contains(sub.objectKey))
                continue;
            seenKeys.insert(sub.objectKey);
            const auto &err = errorByKey.value(sub.objectKey);
            ResolvedFailedEntry item;
            item.key = sub.objectKey;
            item.schema = obj.schema;
            item.sourceName = QStringLiteral("%1.%2").arg(obj.name, sub.name);
            item.targetName = QStringLiteral("%1.%2").arg(
                obj.targetName.isEmpty() ? obj.name : obj.targetName,
                sub.targetName.isEmpty() ? sub.name : sub.targetName);
            item.kind = sub.kind;
            item.err = err;
            item.sourceDdl = sub.sourceDdl.trimmed();
            item.parentLabel = QStringLiteral("%1 %2").arg(
                migrationObjectKindLabel(obj.kind),
                obj.schema.isEmpty() ? obj.name : QStringLiteral("%1.%2").arg(obj.schema, obj.name));
            item.parentSourceDdl = obj.sourceDdl.trimmed();
            item.hasConversionInfo = true;
            item.convStatus = sub.conversionStatus;
            item.convNotes = sub.conversionNotes;
            item.plannedTargetDdl = sub.activeTargetDdl().trimmed();
            const auto repIt = resultByKey.constFind(sub.objectKey);
            if (repIt != resultByKey.cend()) {
                if (item.sourceDdl.isEmpty())
                    item.sourceDdl = repIt->sourceDdl.trimmed();
                if (item.plannedTargetDdl.isEmpty())
                    item.plannedTargetDdl = repIt->targetDdl.trimmed();
            }
            entries.push_back(std::move(item));
        }
    }

    for (const QString &key : orderedKeys) {
        if (seenKeys.contains(key))
            continue;
        seenKeys.insert(key);
        const auto &err = errorByKey.value(key);
        ResolvedFailedEntry item;
        item.key = key;
        item.schema = err.schema;
        item.sourceName = err.objectName.isEmpty() ? key : err.objectName;
        item.targetName = item.sourceName;
        item.kind = err.kind;
        item.err = err;
        item.plannedTargetDdl = err.failedSql.trimmed();

        const auto repIt = resultByKey.constFind(key);
        const QString parentHint = repIt != resultByKey.cend() ? repIt->parentObjectKey : QString{};
        if (repIt != resultByKey.cend()) {
            item.sourceDdl = repIt->sourceDdl.trimmed();
            if (!repIt->targetDdl.trimmed().isEmpty())
                item.plannedTargetDdl = repIt->targetDdl.trimmed();
            if (!repIt->targetName.trimmed().isEmpty())
                item.targetName = repIt->targetName.trimmed();
        }
        if (item.sourceDdl.isEmpty()) {
            if (const auto *p = findParentObjectPlan(plan, parentHint, {}, err.schema, key.startsWith(QStringLiteral("data:")) ? key : err.objectName)) {
                item.parentLabel = QStringLiteral("%1 %2").arg(
                    migrationObjectKindLabel(p->kind),
                    p->schema.isEmpty() ? p->name : QStringLiteral("%1.%2").arg(p->schema, p->name));
                item.parentSourceDdl = p->sourceDdl.trimmed();
            }
        }
        entries.push_back(std::move(item));
    }

    QStringList blocks;
    QStringList header;
    header << QStringLiteral("-- ======================================================================");
    header << QStringLiteral("-- Quesail 跨库迁移失败对象诊断与修复 SQL 导出");
    header << quesail::trText(QStringLiteral("-- 导出范围: %1（共 %2 个对象）"))
                  .arg(selectedKeys.size() == 1 ? QStringLiteral("单对象导出") : QStringLiteral("批量导出"))
                  .arg(entries.size());
    header << quesail::trText(QStringLiteral("-- 导出时间 (UTC): %1")).arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    header << quesail::trText(QStringLiteral("-- 源库类型与版本: %1")).arg(srcDesc);
    header << quesail::trText(QStringLiteral("-- 目标库类型与版本: %1")).arg(dstDesc);
    header << QStringLiteral("-- ======================================================================");
    blocks.append(header.join(QLatin1Char('\n')));

    for (int i = 0; i < entries.size(); ++i) {
        const auto &item = entries[i];
        const QString fullSrc = item.schema.isEmpty() ? item.sourceName : QStringLiteral("%1.%2").arg(item.schema, item.sourceName);
        const QString tgtSch = plan.targetSchema.trimmed().isEmpty() ? item.schema : plan.targetSchema.trimmed();
        const QString fullDst = tgtSch.isEmpty() ? item.targetName : QStringLiteral("%1.%2").arg(tgtSch, item.targetName);

        QStringList b;
        b << QStringLiteral("-- ----------------------------------------------------------------------");
        b << quesail::trText(QStringLiteral("-- 失败对象 #%1: %2 -> %3")).arg(i + 1).arg(fullSrc, fullDst);
        b << quesail::trText(QStringLiteral("-- 源库类型与版本: %1")).arg(srcDesc);
        b << quesail::trText(QStringLiteral("-- 目标库类型与版本: %1")).arg(dstDesc);
        b << quesail::trText(QStringLiteral("-- 对象类型: %1 (%2)")).arg(migrationObjectKindLabel(item.kind), migrationStageShortLabel(migrationStageForKind(item.kind)));
        b << quesail::trText(QStringLiteral("-- 失败阶段: %1 | 错误分类: %2%3"))
                 .arg(migrationPhaseLabel(item.err.phase),
                      migrationErrorCategoryLabel(item.err.category),
                      item.err.errorCode.isEmpty() ? QString{} : quesail::trText(QStringLiteral(" | 错误码: %1")).arg(item.err.errorCode));
        if (!item.parentLabel.isEmpty() && !item.sourceDdl.isEmpty())
            b << quesail::trText(QStringLiteral("-- 所属父对象: %1")).arg(item.parentLabel);

        b << QStringLiteral("--");
        b << QStringLiteral("-- [源对象 DDL]");
        if (!item.sourceDdl.isEmpty()) {
            appendCommentedSqlBlock(b, item.sourceDdl);
        } else {
            b << QStringLiteral("-- (源对象无独立 DDL 语句)");
            if (!item.parentLabel.isEmpty()) {
                b << quesail::trText(QStringLiteral("-- 所属父对象: %1")).arg(item.parentLabel);
                b << QStringLiteral("-- [父对象源库 DDL]");
                if (!item.parentSourceDdl.isEmpty())
                    appendCommentedSqlBlock(b, item.parentSourceDdl);
                else
                    b << QStringLiteral("-- (父对象未采集到源库 DDL)");
            } else {
                b << QStringLiteral("-- (未关联到所属父对象或父对象 DDL)");
            }
        }

        // Target DDL conversion status & failure reason
        const bool isDataRow = (item.kind == MigrationObjectKind::TableData);
        const bool notesSayUnsupported =
            std::any_of(item.convNotes.cbegin(), item.convNotes.cend(), [](const QString &n) {
                return n.contains(QStringLiteral("不支持")) ||
                       n.contains(QStringLiteral("不能转换")) ||
                       n.contains(QStringLiteral("无法"));
            });
        QString conversionConclusion;
        if (isDataRow) {
            conversionConclusion = QStringLiteral("表数据行迁移（使用目标库 INSERT/UPSERT 语句模板）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::Skippable) {
            conversionConclusion = QStringLiteral("已跳过（物理存储能力不兼容，不影响表结构与数据完整性）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::Degradable) {
            conversionConclusion = QStringLiteral("可降级（未确认降级方案，默认跳过或采用替代索引）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManualRequired &&
                   (item.plannedTargetDdl.isEmpty() || notesSayUnsupported)) {
            conversionConclusion = QStringLiteral("不能转换（目标库不支持或无直接等价语法）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManualRequired) {
            conversionConclusion = QStringLiteral("转换失败（存在不兼容语法，需人工改写）");
        } else if (item.plannedTargetDdl.isEmpty() && item.err.failedSql.trimmed().isEmpty()) {
            conversionConclusion = QStringLiteral("转换失败（未能生成目标库可执行 DDL）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::Warning) {
            conversionConclusion = QStringLiteral("转换存在告警/部分不兼容（已生成目标库参考 DDL，执行可能受影响）");
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManuallyEdited) {
            conversionConclusion = QStringLiteral("已人工编辑目标库 DDL（目标库执行失败）");
        } else {
            conversionConclusion = QStringLiteral("DDL 转换完成（在目标库执行阶段失败）");
        }

        b << QStringLiteral("--");
        b << QStringLiteral("-- [目标库 DDL 转换失败 / 不能转换原因]");
        b << quesail::trText(QStringLiteral("-- 转换状态: %1")).arg(conversionConclusion);
        if (!item.convNotes.isEmpty()) {
            for (const QString &note : item.convNotes)
                b << QStringLiteral("--   - %1").arg(note.simplified());
        } else if (item.hasConversionInfo && item.convStatus == DdlConversionStatus::ManualRequired) {
            b << quesail::trText(QStringLiteral("--   - 源方言结构在目标库 %1 中无法自动等价转换，请人工重写")).arg(dstDesc);
        }

        if (!item.err.rawMessage.trimmed().isEmpty()) {
            b << QStringLiteral("-- [目标库执行错误详情]");
            const QStringList errLines = item.err.rawMessage.trimmed().split(QLatin1Char('\n'));
            for (const QString &el : errLines)
                b << QStringLiteral("--   %1").arg(el);
            if (!item.err.suggestedAction.trimmed().isEmpty())
                b << quesail::trText(QStringLiteral("--   建议操作: %1")).arg(item.err.suggestedAction.trimmed());
        }

        QStringList aiDiagLines;
        for (const QString &note : item.convNotes) {
            const QString n = note.trimmed();
            if (n.contains(QStringLiteral("AI")) ||
                n.contains(QStringLiteral("架构降级")) ||
                n.contains(QStringLiteral("远程 LLM")))
                aiDiagLines << n;
        }
        aiDiagLines.removeDuplicates();
        if (!aiDiagLines.isEmpty() || !item.err.suggestedAction.trimmed().isEmpty()) {
            b << QStringLiteral("-- [AI 转换 / 精修诊断]");
            if (!item.err.suggestedAction.trimmed().isEmpty())
                b << quesail::trText(QStringLiteral("--   干预状态与根因: %1")).arg(item.err.suggestedAction.trimmed());
            for (const QString &line : aiDiagLines)
                b << QStringLiteral("--   - %1").arg(line.simplified());
        }

        const QString execPlanned = ensureExecutableSqlSemicolon(item.plannedTargetDdl);
        const QString execFailed = ensureExecutableSqlSemicolon(item.err.failedSql);
        if (!execFailed.isEmpty() && !execPlanned.isEmpty() && execFailed != execPlanned) {
            b << QStringLiteral("--");
            b << QStringLiteral("-- [失败时实际执行的 SQL]");
            appendCommentedSqlBlock(b, execFailed);
        }

        b << QStringLiteral("--");
        b << QStringLiteral("-- [将要执行的目标库 DDL / SQL]");
        if (!execPlanned.isEmpty()) {
            b << execPlanned;
        } else if (!execFailed.isEmpty()) {
            b << execFailed;
        } else {
            b << QStringLiteral("-- (无将要执行的目标库 DDL：该对象不能转换或未能生成目标 SQL)");
        }

        blocks.append(b.join(QLatin1Char('\n')));
    }

    return blocks.join(QStringLiteral("\n\n")) + QLatin1Char('\n');
}

QJsonArray buildAiRoutineConversionMessages(const AiConversionContext &ctx) {
    const UiLanguage uiLang = currentUiLanguage();
    const QString uiLangCode = uiLanguageKey(uiLang);
    const QString uiLangName = uiLanguageLabel(uiLang);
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
        "}") +
        QStringLiteral("\nCurrent Quesail UI language: %1 (%2). Write changes[].reason and risks[] in this UI language.")
            .arg(uiLangName, uiLangCode);

    QJsonObject userPayload;
    userPayload.insert(QStringLiteral("uiLanguage"), uiLangCode);
    userPayload.insert(QStringLiteral("uiLanguageName"), uiLangName);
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
    if (!hasExecutableSqlTokens(ddl, target.driver)) {
        res.errorMessage = QStringLiteral("目标 DDL 不包含可执行 SQL 语句（请勿将纯注释作为目标 DDL 执行）");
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
        if (stmts.isEmpty()) {
            res.errorMessage = QStringLiteral("目标 DDL 不包含可执行 SQL 语句");
            return res;
        }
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

static void verifyPlannedIndexes(Database &db, const ConnectionProfile &target, const CatalogNode &node,
                                 const MigrationObjectPlan &table, bool tableExists, Qt::CaseSensitivity cs,
                                 const Cancellation &cancel, PostMigrationVerification &out) {
    // One bounded metadata read per table, regardless of the number of indexes.
    TableDefinition catalog;
    catalog.node = node;
    catalog.columns = table.tablePlan.targetDefinition.columns;
    bool loaded = false;
    bool unavailable = false;
    for (const auto &sub : table.subObjects) {
        if (cancel && cancel->load())
            return;
        if (!sub.selected || sub.kind != MigrationObjectKind::Index || sub.objectKey.isEmpty())
            continue;
        auto &audit = out.semanticChecks[sub.objectKey];
        audit = sub.semanticAudit;
        if (!sub.manuallyEdited && (sub.disposition == ConversionDisposition::Skippable ||
                                    sub.disposition == ConversionDisposition::Degradable)) {
            audit.check = SemanticCheck::Skipped;
            continue;
        }
        if (!sub.expectedIndex || sub.activeTargetDdl().trimmed().isEmpty())
            continue;
        const QString name = sub.targetName.isEmpty() ? sub.name : sub.targetName;
        if (!loaded && !unavailable && tableExists) {
            try {
                readTableDetails(db, target, catalog, cancel);
                loaded = catalog.detailsLoaded;
                unavailable = !loaded;
            } catch (const std::exception &) {
                unavailable = true;
            }
        }
        if (cancel && cancel->load())
            return;
        const auto found = std::find_if(catalog.objects.cbegin(), catalog.objects.cend(), [&](const auto &o) {
            return o.kind == TableObjectKind::Index && o.name.compare(name, cs) == 0;
        });
        if (!loaded) {
            audit.check = SemanticCheck::Inconclusive;
            audit.detail = QStringLiteral("未取得目标表的索引目录");
        } else if (found == catalog.objects.cend()) {
            audit.check = sub.manuallyEdited ? SemanticCheck::Inconclusive : SemanticCheck::Mismatch;
            audit.detail = quesail::trText(QStringLiteral("目标表目录中未找到计划索引 %1")).arg(name);
        } else {
            auto expected = *sub.expectedIndex;
            // The accepted fallback changes the expected physical method, never the source risk list.
            if (sub.manuallyEdited && !sub.degradedDdl.isEmpty() &&
                sub.editedDdl.trimmed() == sub.degradedDdl.trimmed()) {
                expected.storageKind = IndexStorageType::BTree;
                expected.clustered = false;
                expected.includeColumns.clear();
            }
            compareIndexSemantics(audit, expected, parseIndexToIr(*found, target.driver), cs);
        }
        if (audit.check == SemanticCheck::Mismatch || audit.check == SemanticCheck::Inconclusive)
            out.warnings << quesail::trText(QStringLiteral("索引 %1.%2：%3")).arg(node.object, name, audit.detail);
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

            verifyPlannedIndexes(*dstDb, scopedDst, dstNode, obj, exists, matchCs, cancel, out);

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
                out.warnings << quesail::trText(QStringLiteral("表 %1 行数校验不一致（源 %2，目标 %3）"))
                                    .arg(tgtName)
                                    .arg(rcc.sourceRows)
                                    .arg(rcc.targetRows);
            }
            out.rowCounts.push_back(std::move(rcc));

            // Sampled PK data verification
            if (boundedSample > 0 && exists && obj.hasPrimaryKey && !obj.primaryKeyColumns.isEmpty() &&
                !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                constexpr int kMaxSampleDiffDetailsPerTable = 200;
                constexpr int kMaxSampleDiffValueChars = 2048;
                auto clipSampleVal = [](const QVariant &v) -> QString {
                    if (!v.isValid() || v.isNull())
                        return QStringLiteral("<NULL>");
                    const QString raw = v.userType() == QMetaType::QByteArray
                                            ? QStringLiteral("0x") + QString::fromLatin1(v.toByteArray().toHex())
                                            : v.toString();
                    if (raw.size() <= kMaxSampleDiffValueChars)
                        return raw;
                    return raw.left(kMaxSampleDiffValueChars) +
                           quesail::trText(QStringLiteral("...(已截断，原始长度 %1 字符)")).arg(raw.size());
                };

                SampledDataDiff diff;
                diff.schema = obj.schema;
                diff.tableName = tgtName;
                diff.sourceTableName = obj.name;
                diff.targetSchema = !dstNode.schema.trimmed().isEmpty()
                                        ? dstNode.schema
                                        : effectiveSchemaName(target, plan.targetSchema);

                const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
                    obj, obj.tablePlan.targetDefinition, source.driver, target.driver, plan.caseSensitiveMatching);
                const QStringList &srcCols = resolvedCols.srcQuotedCols;
                const QStringList &dstCols = resolvedCols.dstQuotedCols;
                const QStringList &srcPkCols = resolvedCols.srcPkQuoted;
                const QStringList &dstPkCols = resolvedCols.dstPkQuoted;
                const QVector<int> &pkPositions = resolvedCols.pkColIndices;

                diff.columnTypes.reserve(srcCols.size());
                for (int c = 0; c < srcCols.size(); ++c) {
                    SampledColumnTypeInfo ct;
                    ct.columnIndex = c;
                    ct.sourceColumnName = resolvedCols.srcColNames.value(c);
                    ct.sourceColumnType = resolvedCols.srcColTypes.value(c);
                    ct.targetColumnName = resolvedCols.dstColNames.value(c);
                    ct.targetColumnType = resolvedCols.dstColTypes.value(c);
                    diff.columnTypes.push_back(std::move(ct));
                }

                if (!srcCols.isEmpty() && !srcPkCols.isEmpty()) {
                    QStringList whereParts;
                    if (!obj.whereFilter.trimmed().isEmpty())
                        whereParts.append(QStringLiteral("(") + obj.whereFilter.trimmed() + QStringLiteral(")"));
                    const QString sampleSql = buildFilteredPagedSelectSql(
                        scopedSrc, srcNode, srcCols, srcPkCols, whereParts, 0, boundedSample);
                    diff.sourceSampleSql = sampleSql;
                    try {
                        const QueryResult srcSample = srcDb.execute(
                            sampleSql, {boundedSample + 1, 8 * 1024 * 1024, 1048576}, cancel);
                        if (srcSample.error.isEmpty()) {
                            for (const auto &sRow : srcSample.rows) {
                                if (cancel && cancel->load())
                                    break;
                                ++diff.sampledRows;
                                QStringList srcConds;
                                QStringList dstConds;
                                for (int i = 0; i < pkPositions.size(); ++i) {
                                    const QVariant pkVal = sRow.value(pkPositions[i]);
                                    srcConds.append(QStringLiteral("%1 = %2")
                                                        .arg(srcPkCols[i], formatSqlLiteralValue(pkVal, source.driver)));
                                    dstConds.append(QStringLiteral("%1 = %2")
                                                        .arg(dstPkCols[i], formatSqlLiteralValue(pkVal, target.driver)));
                                }
                                const QString pkSummary = dstConds.join(QStringLiteral(", "));
                                const QString sourceLookupSql = QStringLiteral("SELECT %1 FROM %2 WHERE %3")
                                                                    .arg(srcCols.join(QStringLiteral(", ")),
                                                                         tableQualifiedName(scopedSrc, srcNode),
                                                                         srcConds.join(QStringLiteral(" AND ")));
                                const QString lookupSql = QStringLiteral("SELECT %1 FROM %2 WHERE %3")
                                                              .arg(dstCols.join(QStringLiteral(", ")),
                                                                   tableQualifiedName(scopedDst, dstNode),
                                                                   dstConds.join(QStringLiteral(" AND ")));
                                const QueryResult dstRowRes = dstDb->execute(lookupSql, {2, 1024 * 1024, 1048576}, cancel);
                                if (!dstRowRes.error.isEmpty() || dstRowRes.rows.isEmpty()) {
                                    ++diff.mismatchedRows;
                                    const QString reason = !dstRowRes.error.isEmpty()
                                                               ? QStringLiteral("target_query_error")
                                                               : QStringLiteral("missing_in_target");
                                    if (diff.details.size() < kMaxSampleDiffDetailsPerTable) {
                                        SampledDiffDetail detail;
                                        detail.pkCondition = pkSummary;
                                        detail.columnIndex = -1;
                                        detail.reason = reason;
                                        detail.targetValue = dstRowRes.error.trimmed().left(kMaxSampleDiffValueChars);
                                        detail.sourceLookupSql = sourceLookupSql;
                                        detail.targetLookupSql = lookupSql;
                                        diff.details.push_back(std::move(detail));
                                    }
                                    if (diff.mismatchExamples.size() < 5) {
                                        diff.mismatchExamples.append(
                                            !dstRowRes.error.isEmpty()
                                                ? quesail::trText(QStringLiteral("目标查询失败(%1)：%2")).arg(pkSummary, dstRowRes.error.left(80))
                                                : quesail::trText(QStringLiteral("目标缺失主键行：%1")).arg(pkSummary));
                                    }
                                    continue;
                                }
                                const auto &dRow = dstRowRes.rows.front();
                                bool rowMatch = true;
                                for (int c = 0; c < srcCols.size(); ++c) {
                                    if (!compareNormalizedVariants(sRow.value(c), dRow.value(c))) {
                                        rowMatch = false;
                                        const QString srcColName = resolvedCols.srcColNames.value(c);
                                        const QString srcColType = resolvedCols.srcColTypes.value(c);
                                        const QString dstColName = resolvedCols.dstColNames.value(c);
                                        const QString dstColType = resolvedCols.dstColTypes.value(c);
                                        const QString srcValStr = clipSampleVal(sRow.value(c));
                                        const QString dstValStr = clipSampleVal(dRow.value(c));
                                        if (diff.details.size() < kMaxSampleDiffDetailsPerTable) {
                                            SampledDiffDetail detail;
                                            detail.pkCondition = pkSummary;
                                            detail.columnIndex = c;
                                            detail.sourceColumnName = srcColName;
                                            detail.sourceColumnType = srcColType;
                                            detail.targetColumnName = dstColName;
                                            detail.targetColumnType = dstColType;
                                            detail.sourceValue = srcValStr;
                                            detail.targetValue = dstValStr;
                                            detail.reason = QStringLiteral("value_mismatch");
                                            detail.sourceLookupSql = sourceLookupSql;
                                            detail.targetLookupSql = lookupSql;
                                            diff.details.push_back(std::move(detail));
                                        }
                                        if (diff.mismatchExamples.size() < 5) {
                                            const QString colDesc = !srcColName.isEmpty()
                                                                        ? QStringLiteral("%1(%2 -> %3)")
                                                                              .arg(srcColName,
                                                                                   srcColType.isEmpty() ? QStringLiteral("未知") : srcColType,
                                                                                   dstColType.isEmpty() ? QStringLiteral("未知") : dstColType)
                                                                        : QStringLiteral("#%1").arg(c);
                                            diff.mismatchExamples.append(
                                                quesail::trText(QStringLiteral("行(%1) 字段 %2 不一致：源=%3, 目标=%4"))
                                                    .arg(pkSummary, colDesc, srcValStr.left(64), dstValStr.left(64)));
                                        }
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
                                     : quesail::trText(QStringLiteral("目标库缺少外键约束（引用 %1）")).arg(expFk.referenceTable);
                    if (!fkc.existsInTarget) {
                        out.warnings << quesail::trText(QStringLiteral("表 %1 外键 %2（引用 %3）在目标库未就绪"))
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
            const bool isView = obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView;
            SemanticAudit viewAudit;
            if (isView) {
                viewAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
                viewAudit.check = exists ? SemanticCheck::Inconclusive : SemanticCheck::Mismatch;
                viewAudit.detail = exists ? QStringLiteral("无法读取目标视图输出列") : QStringLiteral("未找到目标视图");
            }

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
                            rcc.statusText = quesail::trText(QStringLiteral("视图失效：%1")).arg(vr.error);
                        } else {
                            rcc.statusText = QStringLiteral("VALID");
                            // A valid target view can still expose different columns. Never read its data here.
                            viewAudit.detail = QStringLiteral("无法读取源视图输出列");
                            if (!vr.cancelled && !(cancel && cancel->load())) {
                                try {
                                    const auto schema = effectiveSchemaName(source, obj.schema);
                                    const auto scopedSrc = scopedProfileForSchema(source, schema);
                                    CatalogNode srcView;
                                    srcView.kind = vNode.kind;
                                    srcView.object = srcView.name = obj.name;
                                    if (isMySqlFamily(source.driver))
                                        srcView.database = schema;
                                    else
                                        srcView.schema = schema;
                                    const auto sr = getSrcDb(schema).execute(
                                        QStringLiteral("SELECT * FROM ") + tableQualifiedName(scopedSrc, srcView) +
                                        QStringLiteral(" WHERE 1=0"), {1, 4096, 256}, cancel);
                                    if (sr.error.isEmpty() && !sr.cancelled && !sr.truncated && !vr.truncated)
                                        compareViewColumns(viewAudit, sr.columns, vr.columns, matchCs);
                                } catch (const std::exception &) {
                                    // A source permission failure must not mark the target view invalid.
                                }
                            }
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
                out.warnings << quesail::trText(QStringLiteral("%1 %2 编译或校验未通过：%3"))
                                    .arg(migrationObjectKindLabel(obj.kind), tgtName, rcc.statusText);
            }
            if (isView) {
                out.semanticChecks.insert(obj.objectKey, viewAudit);
                if (viewAudit.check != SemanticCheck::Matched)
                    out.warnings << quesail::trText(QStringLiteral("视图 %1：%2")).arg(tgtName, viewAudit.detail);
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

QString exportSampledDataDiffReport(const MigrationTaskPlan &plan,
                                    const QVector<SampledDataDiff> &diffs,
                                    int filterDiffIndex,
                                    const FailedObjectExportContext &context) {
    if (diffs.isEmpty())
        return {};

    QVector<int> selectedIndices;
    if (filterDiffIndex >= 0 && filterDiffIndex < diffs.size()) {
        selectedIndices.push_back(filterDiffIndex);
    } else {
        for (int i = 0; i < diffs.size(); ++i) {
            const auto &d = diffs[i];
            if (d.mismatchedRows > 0 || !d.details.isEmpty() || !d.mismatchExamples.isEmpty())
                selectedIndices.push_back(i);
        }
        if (selectedIndices.isEmpty()) {
            for (int i = 0; i < diffs.size(); ++i)
                selectedIndices.push_back(i);
        }
    }

    const QString srcDesc = formatDbTypeAndVersion(context.sourceDriver, context.sourceVersion);
    const QString dstDesc = formatDbTypeAndVersion(context.targetDriver, context.targetVersion);

    QStringList sections;
    {
        QStringList header;
        header << QStringLiteral("======================================================================");
        header << QStringLiteral("Quesail 跨库迁移抽样数据比对差异诊断报告");
        header << quesail::trText(QStringLiteral("导出范围: %1（共 %2 张表）"))
                      .arg(filterDiffIndex >= 0 ? QStringLiteral("单表详情") : QStringLiteral("批量差异导出"))
                      .arg(selectedIndices.size());
        if (!plan.taskId.trimmed().isEmpty())
            header << quesail::trText(QStringLiteral("任务 ID: %1")).arg(plan.taskId);
        header << quesail::trText(QStringLiteral("导出时间 (UTC): %1")).arg(QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
        header << quesail::trText(QStringLiteral("源库类型与版本: %1")).arg(srcDesc);
        header << quesail::trText(QStringLiteral("目标库类型与版本: %1")).arg(dstDesc);
        header << QStringLiteral("======================================================================");
        sections.append(header.join(QLatin1Char('\n')));
    }

    auto findFallbackColumnTypes = [&](const SampledDataDiff &d) -> QVector<SampledColumnTypeInfo> {
        QVector<SampledColumnTypeInfo> cols;
        for (const auto &obj : plan.objects) {
            if (obj.kind != MigrationObjectKind::Table)
                continue;
            const bool schemaMatch = d.schema.isEmpty() || obj.schema.isEmpty() ||
                                     obj.schema.compare(d.schema, Qt::CaseInsensitive) == 0;
            if (!schemaMatch)
                continue;
            const bool nameMatch =
                (!d.sourceTableName.isEmpty() && obj.name.compare(d.sourceTableName, Qt::CaseInsensitive) == 0) ||
                obj.targetName.compare(d.tableName, Qt::CaseInsensitive) == 0 ||
                obj.name.compare(d.tableName, Qt::CaseInsensitive) == 0;
            if (!nameMatch)
                continue;
            const auto &maps = obj.tablePlan.columnMappings;
            for (int i = 0; i < maps.size(); ++i) {
                SampledColumnTypeInfo info;
                info.columnIndex = i;
                info.sourceColumnName = maps[i].columnName;
                info.sourceColumnType = maps[i].sourceType;
                info.targetColumnName = maps[i].effectiveTargetColumnName();
                info.targetColumnType = maps[i].targetType;
                cols.push_back(std::move(info));
            }
            if (!cols.isEmpty())
                break;
        }
        return cols;
    };

    for (int pos = 0; pos < selectedIndices.size(); ++pos) {
        const auto &d = diffs[selectedIndices[pos]];
        const QString srcTbl = d.sourceTableName.trimmed().isEmpty() ? d.tableName : d.sourceTableName;
        const QString dstSch = !d.targetSchema.trimmed().isEmpty()
                                   ? d.targetSchema
                                   : (plan.targetSchema.trimmed().isEmpty() ? d.schema : plan.targetSchema);
        const QString fullSrc = d.schema.isEmpty() ? srcTbl : QStringLiteral("%1.%2").arg(d.schema, srcTbl);
        const QString fullDst = dstSch.isEmpty() ? d.tableName : QStringLiteral("%1.%2").arg(dstSch, d.tableName);

        QStringList b;
        b << QStringLiteral("----------------------------------------------------------------------");
        b << quesail::trText(QStringLiteral("表 #%1: 源表 %2 -> 目标表 %3")).arg(pos + 1).arg(fullSrc, fullDst);
        b << quesail::trText(QStringLiteral("抽样行数: %1 | 不一致行数: %2 | 差异明细条数: %3"))
                 .arg(d.sampledRows)
                 .arg(d.mismatchedRows)
                 .arg(d.details.size());

        b << QString();
        b << QStringLiteral("[源库抽样查询方式 (SQL)]");
        b << (d.sourceSampleSql.trimmed().isEmpty() ? QStringLiteral("(未记录抽样 SQL)") : d.sourceSampleSql.trimmed());

        const QVector<SampledColumnTypeInfo> cols = d.columnTypes.isEmpty() ? findFallbackColumnTypes(d) : d.columnTypes;
        b << QString();
        b << QStringLiteral("[两端字段类型对照]");
        if (cols.isEmpty()) {
            b << QStringLiteral("(未采集到字段类型映射)");
        } else {
            for (const auto &c : cols) {
                b << quesail::trText(QStringLiteral("  #%1  源字段: %2 (%3)  ->  目标字段: %4 (%5)"))
                         .arg(c.columnIndex)
                         .arg(c.sourceColumnName.isEmpty() ? QStringLiteral("-") : c.sourceColumnName,
                              c.sourceColumnType.isEmpty() ? QStringLiteral("未知") : c.sourceColumnType,
                              c.targetColumnName.isEmpty() ? QStringLiteral("-") : c.targetColumnName,
                              c.targetColumnType.isEmpty() ? QStringLiteral("未知") : c.targetColumnType);
            }
        }

        b << QString();
        b << QStringLiteral("[差异数据明细]");
        if (!d.details.isEmpty()) {
            for (int k = 0; k < d.details.size(); ++k) {
                const auto &dt = d.details[k];
                QString reasonLabel = QStringLiteral("字段值不一致");
                if (dt.reason == QLatin1String("missing_in_target"))
                    reasonLabel = QStringLiteral("目标库缺失对应主键行");
                else if (dt.reason == QLatin1String("target_query_error"))
                    reasonLabel = QStringLiteral("目标库查询失败");

                b << quesail::trText(QStringLiteral("  [差异 #%1] 类型: %2 | 主键条件: %3"))
                         .arg(k + 1)
                         .arg(reasonLabel, dt.pkCondition);
                if (dt.columnIndex >= 0) {
                    b << quesail::trText(QStringLiteral("    差异字段与类型: #%1 源 %2 [%3]  ->  目标 %4 [%5]"))
                             .arg(dt.columnIndex)
                             .arg(dt.sourceColumnName.isEmpty() ? QStringLiteral("-") : dt.sourceColumnName,
                                  dt.sourceColumnType.isEmpty() ? QStringLiteral("未知") : dt.sourceColumnType,
                                  dt.targetColumnName.isEmpty() ? QStringLiteral("-") : dt.targetColumnName,
                                  dt.targetColumnType.isEmpty() ? QStringLiteral("未知") : dt.targetColumnType);
                    b << quesail::trText(QStringLiteral("    源库值: %1")).arg(dt.sourceValue);
                    b << quesail::trText(QStringLiteral("    目标库值: %1")).arg(dt.targetValue);
                } else if (!dt.targetValue.isEmpty()) {
                    b << quesail::trText(QStringLiteral("    目标库错误/返回: %1")).arg(dt.targetValue);
                }
                if (!dt.sourceLookupSql.trimmed().isEmpty())
                    b << quesail::trText(QStringLiteral("    源库核对查询 SQL: %1")).arg(dt.sourceLookupSql.trimmed());
                if (!dt.targetLookupSql.trimmed().isEmpty())
                    b << quesail::trText(QStringLiteral("    目标库核对查询 SQL: %1")).arg(dt.targetLookupSql.trimmed());
            }
        } else if (!d.mismatchExamples.isEmpty()) {
            for (int k = 0; k < d.mismatchExamples.size(); ++k)
                b << quesail::trText(QStringLiteral("  [差异 #%1] %2")).arg(k + 1).arg(d.mismatchExamples[k]);
        } else {
            b << QStringLiteral("  完全一致，未发现差异数据。");
        }

        sections.append(b.join(QLatin1Char('\n')));
    }

    return sections.join(QStringLiteral("\n\n")) + QLatin1Char('\n');
}

MigrationReportAnalysis analyzeMigrationReport(const MigrationTaskReport &report) {
    MigrationReportAnalysis out;
    out.totalItems = report.objects.size();
    out.migratedRows = report.totalMigratedRows;
    out.failedRows = report.totalFailedRows;
    out.totalElapsedMs = qMax<qint64>(0, report.elapsedMs);
    out.sourceTotalBytes = qMax<qint64>(0, report.sourceTotalBytes);
    out.targetTotalBytes = qMax<qint64>(0, report.targetTotalBytes);
    if (out.sourceTotalBytes > 0 && out.targetTotalBytes > 0)
        out.storageRatio = static_cast<double>(out.targetTotalBytes) / static_cast<double>(out.sourceTotalBytes);

    QHash<int, MigrationObjectKindStat> kindMap;
    qint64 fallbackIndexMs = 0;
    qint64 fallbackConstraintMs = 0;
    qint64 fallbackFkMs = 0;
    qint64 fallbackSchemaMs = 0;
    qint64 fallbackDataMs = 0;

    for (const auto &obj : report.objects) {
        const bool isData = (obj.kind == MigrationObjectKind::TableData);
        if (isData) {
            ++out.dataTableCount;
            fallbackDataMs += qMax<qint64>(0, obj.elapsedMs);
        } else {
            ++out.schemaObjectCount;
            if (obj.schemaApplied || obj.status == QLatin1String("success") ||
                obj.status == QLatin1String("warning") || obj.status == QLatin1String("resolved")) {
                ++out.createdObjectCount;
            }
            if (obj.kind == MigrationObjectKind::Index)
                fallbackIndexMs += qMax<qint64>(0, obj.elapsedMs);
            else if (obj.kind == MigrationObjectKind::Constraint)
                fallbackConstraintMs += qMax<qint64>(0, obj.elapsedMs);
            else if (obj.kind == MigrationObjectKind::ForeignKey)
                fallbackFkMs += qMax<qint64>(0, obj.elapsedMs);
            else
                fallbackSchemaMs += qMax<qint64>(0, obj.elapsedMs);
        }

        auto &ks = kindMap[static_cast<int>(obj.kind)];
        ks.kind = obj.kind;
        ++ks.total;
        ks.totalElapsedMs += qMax<qint64>(0, obj.elapsedMs);

        if (obj.status == QLatin1String("success")) {
            ++out.successCount;
            ++ks.success;
        } else if (obj.status == QLatin1String("warning")) {
            ++out.warningCount;
            ++ks.warning;
        } else if (obj.status == QLatin1String("failed")) {
            ++out.failedCount;
            ++ks.failed;
        } else if (obj.status == QLatin1String("skipped")) {
            ++out.skippedCount;
            ++ks.skipped;
        } else if (obj.status == QLatin1String("resolved")) {
            ++out.resolvedCount;
            ++ks.resolved;
        }
    }

    for (const auto &err : report.errors) {
        if (!err.resolvedManually)
            ++out.unresolvedErrorCount;
    }

    const int attemptedObjects = qMax(0, out.totalItems - out.skippedCount);
    const int effectiveGood = out.successCount + out.warningCount + out.resolvedCount;
    if (attemptedObjects > 0)
        out.objectSuccessRatePercent = qBound(0.0, (100.0 * static_cast<double>(effectiveGood)) / attemptedObjects, 100.0);
    else
        out.objectSuccessRatePercent = (out.unresolvedErrorCount == 0 && !report.cancelled) ? 100.0 : 0.0;

    out.schemaElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S4"))
                              ? report.stepElapsedMs.value(QStringLiteral("S4"))
                              : fallbackSchemaMs;
    out.dataElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S5"))
                            ? report.stepElapsedMs.value(QStringLiteral("S5"))
                            : fallbackDataMs;
    out.indexElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6_INDEX"))
                             ? report.stepElapsedMs.value(QStringLiteral("S6_INDEX"))
                             : fallbackIndexMs;
    out.constraintElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6_CONSTRAINT"))
                                  ? report.stepElapsedMs.value(QStringLiteral("S6_CONSTRAINT"))
                                  : fallbackConstraintMs;
    out.foreignKeyElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6_FK"))
                                  ? report.stepElapsedMs.value(QStringLiteral("S6_FK"))
                                  : fallbackFkMs;
    const qint64 subSum = out.indexElapsedMs + out.constraintElapsedMs + out.foreignKeyElapsedMs;
    out.postConstraintsElapsedMs = report.stepElapsedMs.contains(QStringLiteral("S6"))
                                       ? report.stepElapsedMs.value(QStringLiteral("S6"))
                                       : subSum;
    out.verifyElapsedMs = report.stepElapsedMs.value(QStringLiteral("S7"), 0);

    const qint64 rateBasisMs = out.dataElapsedMs > 0 ? out.dataElapsedMs : out.totalElapsedMs;
    if (out.migratedRows > 0 && rateBasisMs > 0)
        out.throughputRowsPerSec = static_cast<double>(out.migratedRows) * 1000.0 / static_cast<double>(rateBasisMs);

    const qint64 phaseSum = qMax<qint64>(
        1, out.schemaElapsedMs + out.dataElapsedMs + out.indexElapsedMs + out.constraintElapsedMs +
               out.foreignKeyElapsedMs + out.verifyElapsedMs);
    const qint64 shareDenom = qMax(out.totalElapsedMs, phaseSum);
    auto addPhase = [&](const QString &key, const QString &label, qint64 ms) {
        MigrationPhaseTimingStat pt;
        pt.key = key;
        pt.label = label;
        pt.elapsedMs = qMax<qint64>(0, ms);
        pt.sharePercent = shareDenom > 0 ? qBound(0.0, (100.0 * static_cast<double>(pt.elapsedMs)) / shareDenom, 100.0) : 0.0;
        out.phaseTimings.push_back(std::move(pt));
    };
    addPhase(QStringLiteral("S4"), QStringLiteral("对象结构创建 (S4)"), out.schemaElapsedMs);
    addPhase(QStringLiteral("S5"), QStringLiteral("表数据迁移 (S5)"), out.dataElapsedMs);
    addPhase(QStringLiteral("S6_INDEX"), QStringLiteral("加索引耗时 (S6)"), out.indexElapsedMs);
    addPhase(QStringLiteral("S6_CONSTRAINT"), QStringLiteral("加约束耗时 (S6)"), out.constraintElapsedMs);
    addPhase(QStringLiteral("S6_FK"), QStringLiteral("加外键耗时 (S6)"), out.foreignKeyElapsedMs);
    addPhase(QStringLiteral("S7"), QStringLiteral("迁移后校验 (S7)"), out.verifyElapsedMs);

    for (const auto kindVal : {MigrationObjectKind::Sequence, MigrationObjectKind::Type,
                               MigrationObjectKind::Table, MigrationObjectKind::TableData,
                               MigrationObjectKind::Index, MigrationObjectKind::Constraint,
                               MigrationObjectKind::ForeignKey, MigrationObjectKind::View,
                               MigrationObjectKind::MaterializedView, MigrationObjectKind::Function,
                               MigrationObjectKind::Procedure, MigrationObjectKind::Package,
                               MigrationObjectKind::Trigger, MigrationObjectKind::DbLink}) {
        const auto it = kindMap.constFind(static_cast<int>(kindVal));
        if (it != kindMap.cend() && it->total > 0)
            out.kindStats.push_back(*it);
    }

    out.slowestObjects = report.objects;
    std::stable_sort(out.slowestObjects.begin(), out.slowestObjects.end(),
                     [](const MigrationObjectResult &a, const MigrationObjectResult &b) {
                         return a.elapsedMs > b.elapsedMs;
                     });
    if (out.slowestObjects.size() > 15)
        out.slowestObjects.resize(15);

    // Build potential issues and risk analysis
    if (report.cancelled) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("任务状态"),
                              QStringLiteral("迁移任务被手动中止或取消"),
                              QStringLiteral("任务在完成全部步骤前被取消，部分后续对象可能未创建或数据未写完。"),
                              QStringLiteral("检查未完成对象清单，必要时清理目标库后重新启动任务。")});
    } else if (report.paused) {
        out.issues.push_back({QStringLiteral("medium"), QStringLiteral("任务状态"),
                              QStringLiteral("迁移任务处于暂停状态"),
                              QStringLiteral("当前任务已保存断点，仍有对象或表数据尚未继续执行。"),
                              QStringLiteral("可通过「恢复迁移 / 恢复断点」从中断位置继续完成剩余对象。")});
    }

    if (out.unresolvedErrorCount > 0) {
        QStringList catParts;
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            if (it.value() > 0)
                catParts.append(quesail::trText(QStringLiteral("%1 %2 项")).arg(migrationErrorCategoryLabel(it.key())).arg(it.value()));
        }
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("执行错误"),
                              quesail::trText(QStringLiteral("存在 %1 项未处理失败错误")).arg(out.unresolvedErrorCount),
                              catParts.isEmpty()
                                  ? QStringLiteral("部分结构 DDL 或数据写入在目标端执行失败。")
                                  : quesail::trText(QStringLiteral("错误分类分布：%1。")).arg(catParts.join(QStringLiteral("、"))),
                              QStringLiteral("在「待处理错误队列」查看完整错误 SQL 与建议操作，在线改写后单对象或批量重试。")});
    }

    if (out.failedRows > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("数据写入"),
                              quesail::trText(QStringLiteral("累计有 %1 行数据写入失败")).arg(out.failedRows),
                              QStringLiteral("表数据批次写入过程中遇到约束冲突、类型溢出或自增列插入限制。"),
                              QStringLiteral("核对失败表的字段长度/类型映射及数据冲突策略，修正后使用单表重迁或批量重试。")});
    }

    int rowDiffTables = 0;
    QStringList rowDiffNames;
    for (const auto &rc : report.verification.rowCounts) {
        if (!rc.matched) {
            ++rowDiffTables;
            if (rowDiffNames.size() < 4)
                rowDiffNames.append(QStringLiteral("%1(%2->%3)").arg(rc.tableName).arg(rc.sourceRows).arg(rc.targetRows));
        }
    }
    if (rowDiffTables > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("行数校验"),
                              quesail::trText(QStringLiteral("%1 张表源端与目标端行数不一致")).arg(rowDiffTables),
                              quesail::trText(QStringLiteral("差异示例：%1")).arg(rowDiffNames.join(QStringLiteral("、"))),
                              QStringLiteral("查看对应表的数据过滤条件（WHERE）或错误记录，核对缺失数据后进行单表重迁。")});
    }

    int sampleDiffTables = 0;
    QStringList sampleDiffNames;
    for (const auto &sd : report.verification.sampledDiffs) {
        if (sd.mismatchedRows > 0) {
            ++sampleDiffTables;
            if (sampleDiffNames.size() < 4)
                sampleDiffNames.append(quesail::trText(QStringLiteral("%1(差异 %2/%3 行)")).arg(sd.tableName).arg(sd.mismatchedRows).arg(sd.sampledRows));
        }
    }
    if (sampleDiffTables > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("抽样数据比对"),
                              quesail::trText(QStringLiteral("%1 张表抽样比对存在数据值差异")).arg(sampleDiffTables),
                              quesail::trText(QStringLiteral("存在差异的表：%1")).arg(sampleDiffNames.join(QStringLiteral("、"))),
                              QStringLiteral("在「迁移后数据校验 → 抽样数据比对」查看两端字段类型与核对查询 SQL 并排查精度/字符集问题。")});
    }

    int invalidRoutines = 0;
    for (const auto &rc : report.verification.routineChecks) {
        if (!rc.valid)
            ++invalidRoutines;
    }
    if (invalidRoutines > 0) {
        out.issues.push_back({QStringLiteral("medium"), QStringLiteral("例程与视图编译"),
                              quesail::trText(QStringLiteral("%1 个视图/函数/存储过程编译无效")).arg(invalidRoutines),
                              QStringLiteral("目标库系统视图检测显示部分例程或视图处于 INVALID 或不可查询状态。"),
                              QStringLiteral("确认依赖对象已就绪，或利用「AI 修复建议」改写目标方言语法后重新编译。")});
    }

    int missingFks = 0;
    for (const auto &fk : report.verification.foreignKeyChecks) {
        if (!fk.existsInTarget)
            ++missingFks;
    }
    if (missingFks > 0) {
        out.issues.push_back({QStringLiteral("high"), QStringLiteral("外键完整性"),
                              quesail::trText(QStringLiteral("目标库缺失 %1 个外键约束")).arg(missingFks),
                              QStringLiteral("S6 外键补全阶段可能因脏数据违背参照完整性或引用表缺失而未能创建外键。"),
                              QStringLiteral("清理或补齐父子表关联数据，或在全部对象页查看外键失败 SQL 并补执行。")});
    }

    int mismatched = 0, uncertain = 0;
    for (const auto &item : report.objects) {
        if (item.semanticAudit.check == SemanticCheck::Mismatch)
            ++mismatched;
        if (item.semanticAudit.check == SemanticCheck::Inconclusive)
            ++uncertain;
    }
    if (mismatched || uncertain)
        out.issues.push_back({mismatched ? QStringLiteral("high") : QStringLiteral("medium"),
            QStringLiteral("对象语义校验"), quesail::trText(QStringLiteral("有 %1 项不一致，%2 项无法确认")).arg(mismatched).arg(uncertain),
            QStringLiteral("已创建的对象仍可能与源定义有差异。"),
            QStringLiteral("在对象详情核对索引键、唯一性或视图输出列。")});

    QStringList skippedStorageDetails;
    QString skippedRecommendation;
    for (const auto &objRes : report.objects) {
        if (objRes.status == QLatin1String("skipped") && !objRes.schemaApplied &&
            (objRes.disposition == ConversionDisposition::Skippable ||
             objRes.disposition == ConversionDisposition::Degradable ||
             !objRes.incompatibilityCategory.trimmed().isEmpty())) {
            const QString typeText = objRes.storageTypeLabel.trimmed().isEmpty()
                                         ? migrationObjectKindLabel(objRes.kind)
                                         : objRes.storageTypeLabel.trimmed();
            skippedStorageDetails.append(QStringLiteral("%1（%2）").arg(objRes.objectName, typeText));
            if (skippedRecommendation.isEmpty() && !objRes.migrationRecommendation.trimmed().isEmpty())
                skippedRecommendation = objRes.migrationRecommendation.trimmed();
        }
    }
    if (!skippedStorageDetails.isEmpty()) {
        out.issues.push_back({QStringLiteral("low"),
                              QStringLiteral("物理存储兼容"),
                              quesail::trText(QStringLiteral("已跳过 %1 项物理存储能力不兼容对象")).arg(skippedStorageDetails.size()),
                              quesail::trText(QStringLiteral("已跳过：%1。可能影响分析或检索性能，不影响表结构、主键及数据完整性。"))
                                  .arg(skippedStorageDetails.join(QStringLiteral("、"))),
                              skippedRecommendation.isEmpty()
                                  ? QStringLiteral("迁移完成后根据实际查询负载优化索引。")
                                  : skippedRecommendation});
    }

    if (out.warningCount > 0) {
        out.issues.push_back({QStringLiteral("medium"), QStringLiteral("结构告警"),
                              quesail::trText(QStringLiteral("%1 个对象存在方言转换或兼容性告警")).arg(out.warningCount),
                              QStringLiteral("部分数据类型、默认值表达式或触发器定义在跨库转换时采用了近似映射。"),
                              QStringLiteral("逐一复核「警告」状态对象的目标 DDL 与业务语义，确认无误后可点击确认告警已处理。")});
    }

    int preCheckWarns = 0;
    int preCheckBlockers = 0;
    for (const auto &pc : report.preChecks) {
        if (pc.severity == PreCheckSeverity::Blocker && !pc.userOverridden)
            ++preCheckBlockers;
        else if (pc.severity == PreCheckSeverity::Warning)
            ++preCheckWarns;
    }
    if (preCheckBlockers > 0 || preCheckWarns > 0) {
        out.issues.push_back({preCheckBlockers > 0 ? QStringLiteral("medium") : QStringLiteral("info"),
                              QStringLiteral("迁移前预检查"),
                              quesail::trText(QStringLiteral("预检查记录到 %1 项阻塞 / %2 项警告")).arg(preCheckBlockers).arg(preCheckWarns),
                              QStringLiteral("字符集兼容性、无主键表或外键循环引用等因素可能影响迁移精度或断点续迁。"),
                              QStringLiteral("重点复查预检查警告清单，必要时在生产切流前修正目标库初始化参数。")});
    }

    // Performance bottleneck observation
    if (out.totalElapsedMs >= 100) {
        MigrationPhaseTimingStat dominant;
        for (const auto &pt : out.phaseTimings) {
            if (pt.elapsedMs > dominant.elapsedMs)
                dominant = pt;
        }
        if (dominant.sharePercent >= 55.0) {
            QString hint = quesail::trText(QStringLiteral("当前任务整体执行耗时主要集中在「%1」，占比 %2%（%3 ms）。"))
                               .arg(dominant.label)
                               .arg(QString::number(dominant.sharePercent, 'f', 1))
                               .arg(dominant.elapsedMs);
            QString suggest = QStringLiteral("可结合后续耗时排行进一步优化大数据量表或复杂索引的迁移批次与并行策略。");
            if (dominant.key == QLatin1String("S5"))
                suggest = QStringLiteral("可适当提高并发线程数、增大单批提交行数或对大表启用分段切分以提升吞吐。");
            else if (dominant.key == QLatin1String("S6_INDEX") || dominant.key == QLatin1String("S6_FK"))
                suggest = QStringLiteral("大表在数据写入后集中建索引/外键已避免逐行检查开销；若仍较慢，建议提升目标库排序内存。");
            out.issues.push_back({QStringLiteral("info"), QStringLiteral("性能瓶颈分析"),
                                  quesail::trText(QStringLiteral("耗时主要集中在 %1")).arg(dominant.label), hint, suggest});
        }
    }

    if (out.sourceTotalBytes > 0 && out.targetTotalBytes > 0 && out.storageRatio >= 1.5) {
        out.issues.push_back({QStringLiteral("info"), QStringLiteral("空间占用分析"),
                              quesail::trText(QStringLiteral("目标库占用空间约为源库的 %1 倍")).arg(QString::number(out.storageRatio, 'f', 2)),
                              quesail::trText(QStringLiteral("源库约 %1，迁移后目标占用 %2（包含字段扩容、字符集编码及索引开销）。"))
                                  .arg(formatMigrationBytes(out.sourceTotalBytes), formatMigrationBytes(out.targetTotalBytes)),
                              QStringLiteral("如目标存储空间紧张，可复核 VARCHAR 倍率、LOB 存储页设置或清理冗余二级索引。")});
    }

    // Health score computation (0..100)
    double score = 100.0;
    if (report.cancelled)
        score -= 35.0;
    else if (report.paused)
        score -= 15.0;
    score -= (100.0 - out.objectSuccessRatePercent) * 0.45;
    score -= qMin(25.0, out.unresolvedErrorCount * 5.0);
    score -= qMin(15.0, (out.failedRows > 0 ? 5.0 : 0.0) + rowDiffTables * 4.0 + sampleDiffTables * 5.0);
    score -= qMin(10.0, invalidRoutines * 3.0 + missingFks * 4.0);
    score -= qMin(8.0, out.warningCount * 1.5);
    out.healthScore = qBound(0, static_cast<int>(std::lround(score)), 100);

    if (out.healthScore >= 90 && out.unresolvedErrorCount == 0 && !report.cancelled && !report.paused &&
        rowDiffTables == 0 && sampleDiffTables == 0 && missingFks == 0) {
        out.healthGrade = QStringLiteral("优秀");
    } else if (out.healthScore >= 75) {
        out.healthGrade = QStringLiteral("良好");
    } else if (out.healthScore >= 50) {
        out.healthGrade = QStringLiteral("存在风险");
    } else {
        out.healthGrade = QStringLiteral("需重点修复");
    }

    auto fmtMs = [](qint64 ms) -> QString {
        if (ms < 1000)
            return QStringLiteral("%1 ms").arg(ms);
        if (ms < 60000)
            return QStringLiteral("%1 s").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2));
        const qint64 sec = ms / 1000;
        return QStringLiteral("%1m %2s").arg(sec / 60).arg(sec % 60);
    };

    QString overallEval;
    if (report.cancelled) {
        overallEval = QStringLiteral("迁移过程在未全部完成前被取消，当前仅部分对象与数据到达目标库。");
    } else if (report.paused) {
        overallEval = QStringLiteral("迁移过程已按断点暂停，已完成部分已安全落盘并等待续迁。");
    } else if (out.unresolvedErrorCount == 0 && rowDiffTables == 0 && sampleDiffTables == 0 && missingFks == 0) {
        overallEval = quesail::trText(out.warningCount > 0
                          ? QStringLiteral("整体迁移流程顺利完成，核心结构与数据均已准确落地，仅存在少量跨库转换告警需复核。")
                          : QStringLiteral("整体迁移流程运行顺畅，所有对象结构、表数据、索引外键及一致性校验均高质量通过。"));
    } else {
        overallEval = quesail::trText(QStringLiteral("迁移过程已完成主体传输，但检测到未解决错误或校验差异，建议按待处理清单逐项闭环修复后再切流。"));
    }

    QString targetSpaceStr = out.targetTotalBytes > 0 ? formatMigrationBytes(out.targetTotalBytes) : quesail::trText(QStringLiteral("未采集"));
    QString sourceSpaceStr = out.sourceTotalBytes > 0 ? formatMigrationBytes(out.sourceTotalBytes) : quesail::trText(QStringLiteral("未采集"));
    out.executiveSummary = quesail::trText(QStringLiteral("综合评估【%1 · %2分】：%3 共处理 %4 条迁移项（结构对象 %5 个，其中已成功创建 %6 个；数据表 %7 张），成功 %8 / 告警 %9 / 失败 %10 / 跳过 %11，累计迁移数据 %12 行（均速 %13 行/秒）。总耗时 %14（对象结构 %15、数据迁移 %16、加索引 %17、加约束 %18、加外键 %19、后置校验 %20）；空间占用方面，源库约 %21，迁移后目标库实际占用 %22。"))
        .arg(quesail::trText(out.healthGrade))
        .arg(out.healthScore)
        .arg(overallEval)
        .arg(out.totalItems)
        .arg(out.schemaObjectCount)
        .arg(out.createdObjectCount)
        .arg(out.dataTableCount)
        .arg(out.successCount + out.resolvedCount)
        .arg(out.warningCount)
        .arg(out.failedCount)
        .arg(out.skippedCount)
        .arg(out.migratedRows)
        .arg(out.throughputRowsPerSec > 0.0 ? QString::number(out.throughputRowsPerSec, 'f', 1) : QStringLiteral("0"))
        .arg(fmtMs(out.totalElapsedMs),
             fmtMs(out.schemaElapsedMs),
             fmtMs(out.dataElapsedMs),
             fmtMs(out.indexElapsedMs),
             fmtMs(out.constraintElapsedMs),
             fmtMs(out.foreignKeyElapsedMs),
             fmtMs(out.verifyElapsedMs),
             sourceSpaceStr,
             targetSpaceStr);

    return out;
}

QString renderMigrationReportHtml(const MigrationTaskReport &report) {
    auto esc = [](const QString &s) { return s.toHtmlEscaped(); };
    auto fmtMs = [](qint64 ms) -> QString {
        if (ms < 1000)
            return QStringLiteral("%1 ms").arg(ms);
        if (ms < 60000)
            return QStringLiteral("%1 s (%2 ms)").arg(QString::number(static_cast<double>(ms) / 1000.0, 'f', 2)).arg(ms);
        const qint64 sec = ms / 1000;
        return QStringLiteral("%1m %2s (%3 ms)").arg(sec / 60).arg(sec % 60).arg(ms);
    };
    auto htmlBar = [](double pct, const QString &color) -> QString {
        const int w = qBound(0, static_cast<int>(std::lround(pct)), 100);
        const QString fill = (w > 0)
                                 ? QStringLiteral("<td width=\"%1%\" style=\"background:%2;height:10px;\"></td>").arg(w).arg(color)
                                 : QString{};
        const QString rest = (w < 100)
                                 ? QStringLiteral("<td width=\"%1%\" style=\"background:#e5e7eb;height:10px;\"></td>").arg(100 - w)
                                 : QString{};
        return QStringLiteral("<table width=\"100%\" cellspacing=\"0\" cellpadding=\"0\" style=\"border:0;margin:0;\"><tr>%1%2</tr></table>")
            .arg(fill, rest);
    };

    const MigrationReportAnalysis a = analyzeMigrationReport(report);
    const QString stateText = report.cancelled ? QStringLiteral("已取消")
                                               : (report.paused ? QStringLiteral("已暂停（可断点续传）")
                                                                : (a.unresolvedErrorCount == 0 ? QStringLiteral("全部完成") : QStringLiteral("完成（含失败项）")));
    const QString gradeColor = (a.healthScore >= 90) ? QStringLiteral("#1a7f37")
                                                     : ((a.healthScore >= 75) ? QStringLiteral("#0969da")
                                                                              : ((a.healthScore >= 50) ? QStringLiteral("#9a6700")
                                                                                                       : QStringLiteral("#cf222e")));
    const QString srcVer = report.sourceVersion.trimmed().isEmpty() ? QString{} : QStringLiteral(" ") + report.sourceVersion.trimmed();
    const QString dstVer = report.targetVersion.trimmed().isEmpty() ? QString{} : QStringLiteral(" ") + report.targetVersion.trimmed();

    QString html;
    html.reserve(32768);
    html += QStringLiteral(
        "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"UTF-8\">"
        "<title>Quesail 异构数据库迁移分析报告</title>"
        "<style>"
        "body{font-family:-apple-system,BlinkMacSystemFont,'PingFang SC','Segoe UI',sans-serif;margin:24px;color:#1f2328;background:#ffffff;}"
        "h1{font-size:20px;margin:0 0 6px 0;} h2{font-size:14px;margin:20px 0 8px 0;border-bottom:1px solid #d0d7de;padding-bottom:4px;color:#0f172a;}"
        ".meta{color:#57606a;font-size:12px;margin-bottom:12px;line-height:1.6;}"
        ".summary-box{border:1px solid #d0d7de;background:#f8fafc;padding:12px 14px;margin-bottom:14px;font-size:12px;line-height:1.65;}"
        "table.data{width:100%;border-collapse:collapse;font-size:12px;margin-bottom:12px;}"
        "table.data th,table.data td{border:1px solid #d0d7de;padding:6px 8px;text-align:left;vertical-align:middle;}"
        "table.data th{background:#f1f5f9;font-weight:600;color:#1e293b;}"
        "table.kpi{width:100%;border-collapse:separate;border-spacing:6px;margin-bottom:12px;}"
        "table.kpi td{border:1px solid #d0d7de;background:#f8fafc;padding:8px 10px;width:25%;vertical-align:top;}"
        ".k{font-size:11px;color:#64748b;} .v{font-size:15px;font-weight:700;color:#0f172a;margin:3px 0;} .sub{font-size:11px;color:#475569;}"
        ".ok{color:#1a7f37;font-weight:600;} .warn{color:#9a6700;font-weight:600;} .err{color:#cf222e;font-weight:600;} .info{color:#0969da;font-weight:600;}"
        "code{background:#f1f5f9;padding:1px 4px;font-family:ui-monospace,monospace;font-size:11px;}"
        "</style></head><body>");

    const auto trH = [&](const QString &s) { return esc(quesail::trText(s)); };
    const auto headerRow = [&](std::initializer_list<const char *> cols) {
        QString r = QStringLiteral("<table class=\"data\"><thead><tr>");
        for (const char *c : cols)
            r += QStringLiteral("<th>%1</th>").arg(trH(QString::fromUtf8(c)));
        r += QStringLiteral("</tr></thead><tbody>");
        return r;
    };

    html += QStringLiteral("<h1>%1</h1>").arg(trH(QStringLiteral("Quesail 跨库迁移详细分析报告")));
    html += QStringLiteral("<div class=\"meta\">%1 · %2<br>%3</div>")
                .arg(quesail::trText(QStringLiteral("任务 ID: %1 · 源库: %2 (%3%4) → 目标库: %5 (%6%7)"))
                         .arg(QStringLiteral("<code>%1</code>").arg(esc(report.taskId)),
                              QStringLiteral("<b>%1</b>").arg(esc(report.sourceName)),
                              esc(databaseKindName(report.sourceDriver)), esc(srcVer),
                              QStringLiteral("<b>%1</b>").arg(esc(report.targetName)),
                              esc(databaseKindName(report.targetDriver)), esc(dstVer)),
                     trH(report.modeSummary),
                     quesail::trText(QStringLiteral("开始: %1 · 结束: %2 · 执行状态: %3"))
                         .arg(esc(report.startedAt),
                              esc(report.finishedAt),
                              QStringLiteral("<b>%1</b>").arg(trH(stateText))));

    // Executive Summary Box
    html += QStringLiteral("<div class=\"summary-box\"><div style=\"font-size:14px;font-weight:700;color:%1;margin-bottom:4px;\">%2</div>%3</div>")
                .arg(gradeColor,
                     quesail::trText(QStringLiteral("迁移健康度评分：%1 / 100（%2） · 对象成功率：%3%"))
                         .arg(a.healthScore)
                         .arg(trH(a.healthGrade), QString::number(a.objectSuccessRatePercent, 'f', 1)),
                     trH(a.executiveSummary));

    // AI Health Summary & Pre-Go-Live Checklist (Phase 2)
    if (!report.aiHealthSummary.trimmed().isEmpty()
        || !report.aiResidualRisks.isEmpty()
        || !report.aiPreGoLiveChecklist.isEmpty()
        || !report.aiIndexRecommendations.isEmpty()) {
        auto renderListBlock = [&](const QString &heading, const QStringList &items) {
            if (items.isEmpty())
                return;
            html += QStringLiteral("<div style=\"margin-top:8px;\"><b>%1</b><ul style=\"margin:4px 0 4px 18px;padding:0;\">")
                        .arg(trH(heading));
            for (const QString &item : items) {
                if (!item.trimmed().isEmpty())
                    html += QStringLiteral("<li>%1</li>").arg(trH(item));
            }
            html += QStringLiteral("</ul></div>");
        };
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("AI 迁移健康总结与上线前检查清单")));
        html += QStringLiteral("<div class=\"summary-box\">");
        if (!report.aiHealthSummary.trimmed().isEmpty()) {
            html += QStringLiteral("<div style=\"font-weight:600;color:#0f172a;margin-bottom:4px;\">%1</div><div>%2</div>")
                        .arg(trH(QStringLiteral("AI 综合诊断结论")), trH(report.aiHealthSummary));
        }
        renderListBlock(QStringLiteral("遗留风险与注意事项"), report.aiResidualRisks);
        renderListBlock(QStringLiteral("上线前核对清单"), report.aiPreGoLiveChecklist);
        renderListBlock(QStringLiteral("迁移后索引与存储优化建议"), report.aiIndexRecommendations);
        html += QStringLiteral("</div>");
    }

    // KPI Cards Table (2 rows x 4 cols)
    const QString srcSpaceText = a.sourceTotalBytes > 0 ? formatMigrationBytes(a.sourceTotalBytes)
                                                      : quesail::trText(QStringLiteral("未采集"));
    const QString tgtSpaceText = a.targetTotalBytes > 0 ? formatMigrationBytes(a.targetTotalBytes)
                                                      : quesail::trText(QStringLiteral("未采集"));
    const QString ratioSub = a.storageRatio > 0.0
                                 ? quesail::trText(QStringLiteral("源库 %1 · 倍率 %2x")).arg(srcSpaceText, QString::number(a.storageRatio, 'f', 2))
                                 : quesail::trText(QStringLiteral("源库 %1")).arg(srcSpaceText);

    html += QStringLiteral("<table class=\"kpi\"><tr>"
                           "<td><div class=\"k\">%1</div><div class=\"v\">%2 / %3</div><div class=\"sub\">%4</div></td>"
                           "<td><div class=\"k\">%5</div><div class=\"v\">%6</div><div class=\"sub\">%7</div></td>"
                           "<td><div class=\"k\">%8</div><div class=\"v\"><span class=\"ok\">%9</span> / <span class=\"err\">%10</span></div><div class=\"sub\">%11</div></td>"
                           "<td><div class=\"k\">%12</div><div class=\"v\">%13</div><div class=\"sub\">S4 %14 · S5 %15</div></td>"
                           "</tr><tr>"
                           "<td><div class=\"k\">%16</div><div class=\"v\">%17</div><div class=\"sub\">%18</div></td>"
                           "<td><div class=\"k\">%19</div><div class=\"v\">%20</div><div class=\"sub\">%21</div></td>"
                           "<td><div class=\"k\">%22</div><div class=\"v\">%23</div><div class=\"sub\">%24</div></td>"
                           "<td><div class=\"k\">%25</div><div class=\"v\">%26</div><div class=\"sub\">%27</div></td>"
                           "</tr></table>")
                .arg(trH(QStringLiteral("迁移总条目 / 结构对象")))
                .arg(a.totalItems)
                .arg(a.schemaObjectCount)
                .arg(esc(quesail::trText(QStringLiteral("已创建结构对象 %1 个 · 数据表 %2 张")).arg(a.createdObjectCount).arg(a.dataTableCount)),
                     trH(QStringLiteral("迁移数据总量与速率")),
                     esc(quesail::trText(QStringLiteral("%1 行")).arg(a.migratedRows)),
                     esc(quesail::trText(QStringLiteral("失败 %1 行 · 均速 %2 行/秒"))
                             .arg(a.failedRows)
                             .arg(a.throughputRowsPerSec > 0.0 ? QString::number(a.throughputRowsPerSec, 'f', 1) : QStringLiteral("0"))),
                     trH(QStringLiteral("对象结果分布")),
                     esc(quesail::trText(QStringLiteral("%1 成功")).arg(a.successCount + a.resolvedCount)),
                     esc(quesail::trText(QStringLiteral("%1 失败")).arg(a.failedCount)),
                     esc(quesail::trText(QStringLiteral("告警 %1 · 跳过 %2 · 已修复 %3")).arg(a.warningCount).arg(a.skippedCount).arg(a.resolvedCount)))
                .arg(trH(QStringLiteral("迁移总耗时")),
                     esc(fmtMs(a.totalElapsedMs)),
                     esc(fmtMs(a.schemaElapsedMs)),
                     esc(fmtMs(a.dataElapsedMs)),
                     trH(QStringLiteral("加索引耗时 (S6)")),
                     esc(fmtMs(a.indexElapsedMs)),
                     trH(QStringLiteral("二级索引 / 唯一索引重建耗时")),
                     trH(QStringLiteral("加约束与外键耗时 (S6)")),
                     esc(fmtMs(a.postConstraintsElapsedMs)),
                     esc(quesail::trText(QStringLiteral("加外键 %1 · 加约束 %2"))
                             .arg(fmtMs(a.foreignKeyElapsedMs), fmtMs(a.constraintElapsedMs))),
                     trH(QStringLiteral("后置校验耗时 (S7)")),
                     esc(fmtMs(a.verifyElapsedMs)),
                     trH(QStringLiteral("对象/行数/例程/抽样/外键校验")),
                     trH(QStringLiteral("迁移后目标占用空间")),
                     esc(tgtSpaceText),
                     esc(ratioSub));

    // Phase Timing Visual Chart Table
    html += QStringLiteral("<h2>%1</h2><table class=\"data\"><thead><tr><th>%2</th><th>%3</th><th>%4</th><th width=\"36%\">%5</th></tr></thead><tbody>")
                .arg(trH(QStringLiteral("一、全流程耗时拆解与可视化分布")),
                     trH(QStringLiteral("执行阶段")),
                     trH(QStringLiteral("耗时")),
                     trH(QStringLiteral("占比")),
                     trH(QStringLiteral("时间占比图示")));
    const QHash<QString, QString> phaseColors{
        {QStringLiteral("S4"), QStringLiteral("#2563eb")},
        {QStringLiteral("S5"), QStringLiteral("#16a34a")},
        {QStringLiteral("S6_INDEX"), QStringLiteral("#9333ea")},
        {QStringLiteral("S6_CONSTRAINT"), QStringLiteral("#0891b2")},
        {QStringLiteral("S6_FK"), QStringLiteral("#ea580c")},
        {QStringLiteral("S7"), QStringLiteral("#4f46e5")},
    };
    for (const auto &pt : a.phaseTimings) {
        html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3%</td><td>%4</td></tr>")
                    .arg(trH(pt.label),
                         esc(fmtMs(pt.elapsedMs)),
                         QString::number(pt.sharePercent, 'f', 1),
                         htmlBar(pt.sharePercent, phaseColors.value(pt.key, QStringLiteral("#3b82f6"))));
    }
    html += QStringLiteral("</tbody></table>");

    // Object Kind Breakdown
    if (!a.kindStats.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2><table class=\"data\"><thead><tr><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th>%7</th><th>%8</th><th>%9</th><th width=\"26%\">%10</th></tr></thead><tbody>")
                    .arg(trH(QStringLiteral("二、各类对象迁移结果统计")),
                         trH(QStringLiteral("对象类型")),
                         trH(QStringLiteral("总数")),
                         trH(QStringLiteral("成功")),
                         trH(QStringLiteral("告警")),
                         trH(QStringLiteral("失败")),
                         trH(QStringLiteral("跳过")),
                         trH(QStringLiteral("已修复")),
                         trH(QStringLiteral("累计耗时")),
                         trH(QStringLiteral("成功率图示")));
        for (const auto &ks : a.kindStats) {
            const int denom = qMax(1, ks.total - ks.skipped);
            const double rate = qBound(0.0, 100.0 * static_cast<double>(ks.success + ks.warning + ks.resolved) / denom, 100.0);
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"ok\">%3</td><td class=\"warn\">%4</td><td class=\"err\">%5</td><td>%6</td><td>%7</td><td>%8</td><td>%9</td></tr>")
                        .arg(trH(migrationObjectKindLabel(ks.kind)))
                        .arg(ks.total).arg(ks.success).arg(ks.warning).arg(ks.failed).arg(ks.skipped).arg(ks.resolved)
                        .arg(esc(fmtMs(ks.totalElapsedMs)))
                        .arg(htmlBar(rate, ks.failed > 0 ? QStringLiteral("#f59e0b") : QStringLiteral("#16a34a")));
        }
        html += QStringLiteral("</tbody></table>");
    }

    // Potential Issues & Risk Analysis
    html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("三、迁移过程诊断与潜在问题分析")));
    if (a.issues.isEmpty()) {
        html += QStringLiteral("<div class=\"summary-box\" style=\"border-color:#bbf7d0;background:#f0fdf4;color:#166534;\">%1</div>")
                    .arg(trH(QStringLiteral("本次迁移未检测到阻断性异常、数据一致性差异或外键/例程失效问题，可按正常上线流程安排后续切流。")));
    } else {
        html += headerRow({"级别", "问题分类", "问题描述", "详细分析", "改进建议"});
        for (const auto &iss : a.issues) {
            const QString cls = (iss.severity == QLatin1String("high")) ? QStringLiteral("err")
                                                                        : ((iss.severity == QLatin1String("medium")) ? QStringLiteral("warn") : QStringLiteral("info"));
            const QString sevLabel = (iss.severity == QLatin1String("high")) ? QStringLiteral("高风险")
                                                                             : ((iss.severity == QLatin1String("medium")) ? QStringLiteral("警告") : QStringLiteral("分析建议"));
            html += QStringLiteral("<tr><td class=\"%1\">%2</td><td>%3</td><td><b>%4</b></td><td>%5</td><td>%6</td></tr>")
                        .arg(cls, trH(sevLabel), trH(iss.category), trH(iss.title), trH(iss.detail), trH(iss.suggestion));
        }
        html += QStringLiteral("</tbody></table>");
    }

    // Slowest Objects Top 15
    if (!a.slowestObjects.isEmpty()) {
        const qint64 maxObjMs = qMax<qint64>(1, a.slowestObjects.first().elapsedMs);
        html += QStringLiteral("<h2>%1</h2><table class=\"data\"><thead><tr><th>#</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th width=\"26%\">%7</th></tr></thead><tbody>")
                    .arg(esc(quesail::trText(QStringLiteral("四、最慢对象耗时排行（Top %1）")).arg(a.slowestObjects.size())),
                         trH(QStringLiteral("对象")),
                         trH(QStringLiteral("类型")),
                         trH(QStringLiteral("状态")),
                         trH(QStringLiteral("写入行数")),
                         trH(QStringLiteral("耗时")),
                         trH(QStringLiteral("相对耗时图示")));
        for (int i = 0; i < a.slowestObjects.size(); ++i) {
            const auto &obj = a.slowestObjects[i];
            const double relPct = (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / static_cast<double>(maxObjMs);
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(i + 1)
                        .arg(esc(obj.schema.isEmpty() ? obj.objectName : obj.schema + QLatin1Char('.') + obj.objectName),
                             trH(migrationObjectKindLabel(obj.kind)),
                             trH(obj.status))
                        .arg(obj.migratedRows)
                        .arg(esc(fmtMs(obj.elapsedMs)),
                             htmlBar(relPct, QStringLiteral("#2563eb")));
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.errorCategoryCounts.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("五、错误分类统计")))
                + headerRow({"错误类别", "次数"});
        for (auto it = report.errorCategoryCounts.cbegin(); it != report.errorCategoryCounts.cend(); ++it) {
            html += QStringLiteral("<tr><td>%1</td><td class=\"err\">%2</td></tr>")
                        .arg(trH(migrationErrorCategoryLabel(it.key())))
                        .arg(it.value());
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.objects.isEmpty()) {
        const qint64 objTimeDenom = qMax<qint64>(1, a.totalElapsedMs);
        html += QStringLiteral("<h2>%1</h2>")
                    .arg(esc(quesail::trText(QStringLiteral("六、逐对象迁移与耗时明细（共 %1 项）")).arg(report.objects.size())))
                + headerRow({"执行阶段", "对象", "类型", "源 → 目标", "状态",
                             "源行数", "写入行数", "目标行数", "耗时 (ms)", "耗时占比", "备注"});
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
            const double share = qBound(0.0, (100.0 * static_cast<double>(qMax<qint64>(0, obj.elapsedMs))) / objTimeDenom, 100.0);
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4 → %5</td><td class=\"%6\">%7</td>"
                                   "<td>%8</td><td>%9</td><td>%10</td><td>%11</td><td>%12%</td><td>%13</td></tr>")
                        .arg(trH(migrationStageShortLabel(st)),
                             esc(obj.schema.isEmpty() ? obj.objectName : obj.schema + QLatin1Char('.') + obj.objectName),
                             trH(migrationObjectKindLabel(obj.kind)),
                             esc(obj.objectName),
                             esc(obj.targetName.isEmpty() ? obj.objectName : obj.targetName),
                             cls,
                             trH(obj.status),
                             QString::number(obj.sourceRows),
                             QString::number(obj.migratedRows),
                             QString::number(obj.targetRows),
                             QString::number(obj.elapsedMs),
                             QString::number(share, 'f', 1),
                             trH(resultDetail(obj)));
        }
        html += QStringLiteral("</tbody></table>");
    }

    if (!report.verification.objectCounts.isEmpty() || !report.verification.rowCounts.isEmpty() ||
        !report.verification.routineChecks.isEmpty() || !report.verification.sampledDiffs.isEmpty() ||
        !report.verification.foreignKeyChecks.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("七、迁移后一致性校验")));
        if (!report.verification.objectCounts.isEmpty()) {
            html += headerRow({"对象类型", "源数量", "目标存在数量"});
            for (const auto &oc : report.verification.objectCounts) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td></tr>")
                            .arg(trH(migrationObjectKindLabel(oc.kind)))
                            .arg(oc.sourceCount)
                            .arg(oc.targetCount);
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.rowCounts.isEmpty()) {
            html += headerRow({"表名", "源表行数", "目标表行数", "校验结果"});
            for (const auto &rc : report.verification.rowCounts) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td></tr>")
                            .arg(esc(rc.schema.isEmpty() ? rc.tableName : rc.schema + QLatin1Char('.') + rc.tableName))
                            .arg(rc.sourceRows)
                            .arg(rc.targetRows)
                            .arg(rc.matched ? QStringLiteral("ok") : QStringLiteral("err"))
                            .arg(trH(rc.matched ? QStringLiteral("一致") : QStringLiteral("不一致")));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.routineChecks.isEmpty()) {
            html += headerRow({"例程/视图", "类型", "编译/状态"});
            for (const auto &rc : report.verification.routineChecks) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td class=\"%3\">%4</td></tr>")
                            .arg(esc(rc.schema + QLatin1Char('.') + rc.objectName),
                                 trH(migrationObjectKindLabel(rc.kind)),
                                 rc.valid ? QStringLiteral("ok") : QStringLiteral("err"),
                                 trH(rc.statusText));
            }
            html += QStringLiteral("</tbody></table>");
        }
        if (!report.verification.sampledDiffs.isEmpty()) {
            html += headerRow({"抽样表", "抽样行数", "差异行数", "示例"});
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
            html += headerRow({"表", "外键约束", "引用表", "目标存在", "详情"});
            for (const auto &fk : report.verification.foreignKeyChecks) {
                html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td class=\"%4\">%5</td><td>%6</td></tr>")
                            .arg(esc(fk.schema + QLatin1Char('.') + fk.tableName),
                                 esc(fk.constraintName.isEmpty() ? QStringLiteral("<unnamed>") : fk.constraintName),
                                 esc(fk.referenceTable),
                                 fk.existsInTarget ? QStringLiteral("ok") : QStringLiteral("err"),
                                 trH(fk.existsInTarget ? QStringLiteral("通过") : QStringLiteral("缺失")),
                                 trH(fk.detail));
            }
            html += QStringLiteral("</tbody></table>");
        }
    }

    if (!report.errors.isEmpty()) {
        html += QStringLiteral("<h2>%1</h2>").arg(trH(QStringLiteral("八、错误明细与恢复建议")))
                + headerRow({"对象", "阶段", "分类", "错误码", "错误信息", "重试次数", "建议操作"});
        for (const auto &e : report.errors) {
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td><code>%4</code></td><td>%5</td><td>%6</td><td>%7</td></tr>")
                        .arg(esc(e.objectName),
                             trH(migrationPhaseLabel(e.phase)),
                             trH(migrationErrorCategoryLabel(e.category)),
                             esc(e.errorCode),
                             trH(e.rawMessage),
                             QString::number(e.retryCount),
                             trH(e.suggestedAction));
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
            *errorOut = quesail::trText(QStringLiteral("无法写入 CSV 文件：%1")).arg(file.errorString());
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
            csvField(resultDetail(obj))
        };
        lines.append(cols.join(QLatin1Char(',')));
    }
    utf8.append(lines.join(QStringLiteral("\r\n")).toUtf8());
    utf8.append("\r\n");

    file.write(utf8);
    if (!file.commit()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("提交 CSV 文件失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}

} // namespace quesail
