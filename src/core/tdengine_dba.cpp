// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tdengine_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultTdengineDbaMaxRows = 200;
constexpr qint64 kDefaultTdengineDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultTdengineDbaMaxCellBytes = 32768;

bool containsControlChars(const QString &text, bool allowNewlines) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

void ensureSingleLineField(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    return static_cast<qint64>(v.toDouble());
}

QString quoteShellArg(const QString &raw) {
    static const QRegularExpression safeRe(QStringLiteral("^[A-Za-z0-9_./:@%+=,-]+$"));
    if (safeRe.match(raw).hasMatch())
        return raw;
    QString escaped = raw;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QString firstNonEmpty(const QStringList &values) {
    for (int i = 0; i < int(values.size()); ++i) {
        if (!values.at(i).isEmpty())
            return values.at(i);
    }
    return {};
}

} // namespace

// ---------------------------------------------------------------------------
// Identifier, Literal & CLI Validation Helpers
// ---------------------------------------------------------------------------

QString quoteTdengineDbaIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureSingleLineField(identifier, fieldLabel, true);
    QString trimmed = identifier.trimmed();
    if (int(trimmed.size()) > 192) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 192 个字符限制")).arg(fieldLabel).toStdString());
    }
    trimmed.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + trimmed + QLatin1Char('`');
}

QString quoteTdengineDbaLiteral(const QString &value, const QString &label, bool allowNewlines) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(fieldLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool validateTdengineDbaDurationSpec(const QString &spec, bool allowTiers, QString *normalizedOut) {
    const QString trimmed = spec.trimmed();
    if (trimmed.isEmpty())
        return false;
    const QStringList parts = trimmed.split(QLatin1Char(','), Qt::KeepEmptyParts);
    if (!allowTiers && int(parts.size()) > 1)
        return false;
    if (int(parts.size()) < 1 || int(parts.size()) > 3)
        return false;

    static const QRegularExpression partRe(QStringLiteral("^\\d+[smhdwSMHDW]?$"));
    QStringList normalizedParts;
    normalizedParts.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString part = parts.at(i).trimmed();
        if (!partRe.match(part).hasMatch())
            return false;
        normalizedParts.append(part.toLower());
    }
    if (normalizedOut)
        *normalizedOut = normalizedParts.join(QLatin1Char(','));
    return true;
}

QString redactTdengineDbaCliSecrets(const QString &command) {
    QString out = command;
    // Case-sensitive matching ensures lowercase -p password flags are redacted
    // while uppercase -P port flags (e.g. -P 6030 / -P6030) are preserved intact.
    static const QRegularExpression shortPwdRe(
        R"re((^|[^A-Za-z0-9-])-p(?:'[^']*'|"[^"]*"|\S+))re");
    out.replace(shortPwdRe, QStringLiteral("\\1-p'<PASSWORD>'"));

    static const QRegularExpression longPwdRe(
        R"re((^|[^A-Za-z0-9])--password(?:=|\s+)(?:'[^']*'|"[^"]*"|\S+))re");
    out.replace(longPwdRe, QStringLiteral("\\1--password='<PASSWORD>'"));
    return out;
}

// ---------------------------------------------------------------------------
// 1. Cluster Nodes & Vnodes
// ---------------------------------------------------------------------------

QString buildTdengineDbaShowDnodesSql() {
    return QStringLiteral("SHOW DNODES;");
}

QVector<TdengineDbaDnodeInfo> parseTdengineDbaDnodes(const QueryResult &result) {
    QVector<TdengineDbaDnodeInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id"), QStringLiteral("dnode_id")});
    const int iEndpoint = findColumnIndex(result, QStringList{QStringLiteral("endpoint"), QStringLiteral("fqdn")});
    const int iVnodes = findColumnIndex(result, QStringList{QStringLiteral("vnodes")});
    const int iSupport = findColumnIndex(result, QStringList{QStringLiteral("support_vnodes")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iReboot = findColumnIndex(result, QStringList{QStringLiteral("reboot_time")});
    const int iNote = findColumnIndex(result, QStringList{QStringLiteral("note")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaDnodeInfo info;
        info.id = int64Cell(row, iId);
        info.endpoint = stringCell(row, iEndpoint);
        info.vnodes = int64Cell(row, iVnodes);
        info.supportVnodes = int64Cell(row, iSupport);
        info.status = stringCell(row, iStatus);
        info.createTime = stringCell(row, iCreate);
        info.rebootTime = stringCell(row, iReboot);
        info.note = stringCell(row, iNote);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaShowMnodesSql() {
    return QStringLiteral("SHOW MNODES;");
}

QVector<TdengineDbaMnodeInfo> parseTdengineDbaMnodes(const QueryResult &result) {
    QVector<TdengineDbaMnodeInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id"), QStringLiteral("mnode_id")});
    const int iEndpoint = findColumnIndex(result, QStringList{QStringLiteral("endpoint"), QStringLiteral("fqdn")});
    const int iRole = findColumnIndex(result, QStringList{QStringLiteral("role")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iRoleTime = findColumnIndex(result, QStringList{QStringLiteral("role_time")});
    const int iNote = findColumnIndex(result, QStringList{QStringLiteral("note")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaMnodeInfo info;
        info.id = int64Cell(row, iId);
        info.endpoint = stringCell(row, iEndpoint);
        info.role = stringCell(row, iRole);
        info.status = stringCell(row, iStatus);
        info.createTime = stringCell(row, iCreate);
        info.roleTime = stringCell(row, iRoleTime);
        info.note = stringCell(row, iNote);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaShowVgroupsSql(const QString &database) {
    const QString dbTrimmed = database.trimmed();
    if (dbTrimmed.isEmpty())
        return QStringLiteral("SHOW VGROUPS;");
    return QStringLiteral("SHOW %1.VGROUPS;")
        .arg(quoteTdengineDbaIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))));
}

QVector<TdengineDbaVgroupInfo> parseTdengineDbaVgroups(const QueryResult &result) {
    QVector<TdengineDbaVgroupInfo> out;
    const int iVgId = findColumnIndex(result, QStringList{QStringLiteral("vgroup_id"), QStringLiteral("id")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name"), QStringLiteral("database")});
    const int iTables = findColumnIndex(result, QStringList{QStringLiteral("tables"), QStringLiteral("ntables")});
    const int iV1 = findColumnIndex(result, QStringList{QStringLiteral("v1_dnode")});
    const int iV1St = findColumnIndex(result, QStringList{QStringLiteral("v1_status")});
    const int iV2 = findColumnIndex(result, QStringList{QStringLiteral("v2_dnode")});
    const int iV2St = findColumnIndex(result, QStringList{QStringLiteral("v2_status")});
    const int iV3 = findColumnIndex(result, QStringList{QStringLiteral("v3_dnode")});
    const int iV3St = findColumnIndex(result, QStringList{QStringLiteral("v3_status")});
    const int iCache = findColumnIndex(result, QStringList{QStringLiteral("cache_size")});
    const int iNote = findColumnIndex(result, QStringList{QStringLiteral("vgroup_note"), QStringLiteral("note")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaVgroupInfo info;
        info.vgroupId = int64Cell(row, iVgId);
        info.dbName = stringCell(row, iDb);
        info.tables = int64Cell(row, iTables);
        info.v1Dnode = int64Cell(row, iV1);
        info.v1Status = stringCell(row, iV1St);
        info.v2Dnode = int64Cell(row, iV2);
        info.v2Status = stringCell(row, iV2St);
        info.v3Dnode = int64Cell(row, iV3);
        info.v3Status = stringCell(row, iV3St);
        info.cacheSize = int64Cell(row, iCache);
        info.vgroupNote = stringCell(row, iNote);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaShowQnodesSql() {
    return QStringLiteral("SHOW QNODES;");
}

QVector<TdengineDbaQnodeInfo> parseTdengineDbaQnodes(const QueryResult &result) {
    QVector<TdengineDbaQnodeInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("id"), QStringLiteral("qnode_id")});
    const int iEndpoint = findColumnIndex(result, QStringList{QStringLiteral("endpoint"), QStringLiteral("fqdn")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iNote = findColumnIndex(result, QStringList{QStringLiteral("note")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaQnodeInfo info;
        info.id = int64Cell(row, iId);
        info.endpoint = stringCell(row, iEndpoint);
        info.status = stringCell(row, iStatus);
        info.createTime = stringCell(row, iCreate);
        info.note = stringCell(row, iNote);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Supertables, Subtables & Database Statistics
// ---------------------------------------------------------------------------

QString buildTdengineDbaShowStablesSql(const QString &database) {
    const QString dbTrimmed = database.trimmed();
    if (dbTrimmed.isEmpty())
        return QStringLiteral("SHOW STABLES;");
    return QStringLiteral("SHOW %1.STABLES;")
        .arg(quoteTdengineDbaIdentifier(dbTrimmed, trText(QStringLiteral("数据库名称"))));
}

QString buildTdengineDbaInsStablesSql(const QString &dbFilter,
                                      const QString &nameFilter,
                                      int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QStringList filters;
    const QString dbTrimmed = dbFilter.trimmed();
    if (!dbTrimmed.isEmpty()) {
        filters.append(QStringLiteral("db_name = %1")
                           .arg(quoteTdengineDbaLiteral(dbTrimmed, trText(QStringLiteral("数据库名称")))));
    }
    const QString nameTrimmed = nameFilter.trimmed();
    if (!nameTrimmed.isEmpty()) {
        filters.append(QStringLiteral("stable_name LIKE %1")
                           .arg(quoteTdengineDbaLiteral(nameTrimmed, trText(QStringLiteral("超级表名称")))));
    }
    QString sql = QStringLiteral(
        "SELECT db_name, stable_name, create_time, columns, tags, tables, table_comment\n"
        "FROM INFORMATION_SCHEMA.INS_STABLES");
    if (!filters.isEmpty())
        sql += QStringLiteral("\nWHERE ") + filters.join(QStringLiteral(" AND "));
    sql += QStringLiteral("\nLIMIT %1;").arg(bounded);
    return sql;
}

QVector<TdengineDbaStableInfo> parseTdengineDbaStables(const QueryResult &result) {
    QVector<TdengineDbaStableInfo> out;
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name"), QStringLiteral("database")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("stable_name"), QStringLiteral("name")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iCols = findColumnIndex(result, QStringList{QStringLiteral("columns")});
    const int iTags = findColumnIndex(result, QStringList{QStringLiteral("tags")});
    const int iTables = findColumnIndex(result, QStringList{QStringLiteral("tables"), QStringLiteral("ntables")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("table_comment"), QStringLiteral("comment")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaStableInfo info;
        info.dbName = stringCell(row, iDb);
        info.stableName = stringCell(row, iName);
        info.createTime = stringCell(row, iCreate);
        info.columns = int64Cell(row, iCols);
        info.tags = int64Cell(row, iTags);
        info.tables = int64Cell(row, iTables);
        info.comment = stringCell(row, iComment);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaInsTablesSql(const QString &dbFilter,
                                     const QString &stableFilter,
                                     const QString &nameFilter,
                                     int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QStringList filters;
    const QString dbTrimmed = dbFilter.trimmed();
    if (!dbTrimmed.isEmpty()) {
        filters.append(QStringLiteral("db_name = %1")
                           .arg(quoteTdengineDbaLiteral(dbTrimmed, trText(QStringLiteral("数据库名称")))));
    }
    const QString stableTrimmed = stableFilter.trimmed();
    if (!stableTrimmed.isEmpty()) {
        filters.append(QStringLiteral("stable_name = %1")
                           .arg(quoteTdengineDbaLiteral(stableTrimmed, trText(QStringLiteral("超级表名称")))));
    }
    const QString nameTrimmed = nameFilter.trimmed();
    if (!nameTrimmed.isEmpty()) {
        filters.append(QStringLiteral("table_name LIKE %1")
                           .arg(quoteTdengineDbaLiteral(nameTrimmed, trText(QStringLiteral("子表名称")))));
    }
    QString sql = QStringLiteral(
        "SELECT db_name, table_name, stable_name, type, vgroup_id, ttl, create_time, table_comment\n"
        "FROM INFORMATION_SCHEMA.INS_TABLES");
    if (!filters.isEmpty())
        sql += QStringLiteral("\nWHERE ") + filters.join(QStringLiteral(" AND "));
    sql += QStringLiteral("\nLIMIT %1;").arg(bounded);
    return sql;
}

QVector<TdengineDbaSubtableInfo> parseTdengineDbaTables(const QueryResult &result) {
    QVector<TdengineDbaSubtableInfo> out;
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name"), QStringLiteral("database")});
    const int iTable = findColumnIndex(result, QStringList{QStringLiteral("table_name"), QStringLiteral("name")});
    const int iStable = findColumnIndex(result, QStringList{QStringLiteral("stable_name")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("type")});
    const int iVg = findColumnIndex(result, QStringList{QStringLiteral("vgroup_id")});
    const int iTtl = findColumnIndex(result, QStringList{QStringLiteral("ttl")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iComment = findColumnIndex(result, QStringList{QStringLiteral("table_comment"), QStringLiteral("comment")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaSubtableInfo info;
        info.dbName = stringCell(row, iDb);
        info.tableName = stringCell(row, iTable);
        info.stableName = stringCell(row, iStable);
        info.type = stringCell(row, iType);
        info.vgroupId = int64Cell(row, iVg);
        info.ttl = int64Cell(row, iTtl);
        info.createTime = stringCell(row, iCreate);
        info.comment = stringCell(row, iComment);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaInsDatabasesSql(const QString &nameFilter, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QString sql = QStringLiteral(
        "SELECT name, create_time, ntables, vgroups, replica, strict, duration, keep,\n"
        "       buffer, pagesize, pages, comp, precision, status, cachemodel, cachesize,\n"
        "       wal_level, single_stable\n"
        "FROM INFORMATION_SCHEMA.INS_DATABASES");
    const QString filterTrimmed = nameFilter.trimmed();
    if (!filterTrimmed.isEmpty()) {
        sql += QStringLiteral("\nWHERE name LIKE %1")
                   .arg(quoteTdengineDbaLiteral(filterTrimmed, trText(QStringLiteral("数据库名称"))));
    }
    sql += QStringLiteral("\nLIMIT %1;").arg(bounded);
    return sql;
}

QVector<TdengineDbaDatabaseInfo> parseTdengineDbaDatabases(const QueryResult &result) {
    QVector<TdengineDbaDatabaseInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("name"), QStringLiteral("db_name")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iNtables = findColumnIndex(result, QStringList{QStringLiteral("ntables"), QStringLiteral("tables")});
    const int iVgroups = findColumnIndex(result, QStringList{QStringLiteral("vgroups")});
    const int iReplica = findColumnIndex(result, QStringList{QStringLiteral("replica")});
    const int iStrict = findColumnIndex(result, QStringList{QStringLiteral("strict")});
    const int iDuration = findColumnIndex(result, QStringList{QStringLiteral("duration")});
    const int iKeep = findColumnIndex(result, QStringList{QStringLiteral("keep")});
    const int iBuffer = findColumnIndex(result, QStringList{QStringLiteral("buffer")});
    const int iPagesize = findColumnIndex(result, QStringList{QStringLiteral("pagesize")});
    const int iPages = findColumnIndex(result, QStringList{QStringLiteral("pages")});
    const int iComp = findColumnIndex(result, QStringList{QStringLiteral("comp")});
    const int iPrecision = findColumnIndex(result, QStringList{QStringLiteral("precision")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status")});
    const int iCacheModel = findColumnIndex(result, QStringList{QStringLiteral("cachemodel"), QStringLiteral("cache_model")});
    const int iCacheSize = findColumnIndex(result, QStringList{QStringLiteral("cachesize"), QStringLiteral("cache_size")});
    const int iWal = findColumnIndex(result, QStringList{QStringLiteral("wal_level")});
    const int iSingle = findColumnIndex(result, QStringList{QStringLiteral("single_stable")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaDatabaseInfo info;
        info.name = stringCell(row, iName);
        info.createTime = stringCell(row, iCreate);
        info.ntables = int64Cell(row, iNtables);
        info.vgroups = int64Cell(row, iVgroups);
        info.replica = int64Cell(row, iReplica);
        info.strict = stringCell(row, iStrict);
        info.duration = stringCell(row, iDuration);
        info.keep = stringCell(row, iKeep);
        info.buffer = int64Cell(row, iBuffer);
        info.pagesize = int64Cell(row, iPagesize);
        info.pages = int64Cell(row, iPages);
        info.comp = int64Cell(row, iComp);
        info.precision = stringCell(row, iPrecision);
        info.status = stringCell(row, iStatus);
        info.cachemodel = stringCell(row, iCacheModel);
        info.cachesize = int64Cell(row, iCacheSize);
        info.walLevel = stringCell(row, iWal);
        info.singleStable = stringCell(row, iSingle);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. TTL, Retention Policy & Compression
// ---------------------------------------------------------------------------

QString buildTdengineDbaShowDatabasesSql() {
    return QStringLiteral("SHOW DATABASES;");
}

QString buildTdengineDbaAlterDatabaseSql(const TdengineDbaAlterDatabaseOptions &options) {
    const QString quotedDb = quoteTdengineDbaIdentifier(options.database, trText(QStringLiteral("数据库名称")));
    QStringList clauses;

    const QString keepTrimmed = options.keep.trimmed();
    if (!keepTrimmed.isEmpty()) {
        QString normalizedKeep;
        if (!validateTdengineDbaDurationSpec(keepTrimmed, true, &normalizedKeep)) {
            throw std::runtime_error(
                trText(QStringLiteral("KEEP 参数格式无效，示例：365、365d 或 30d,90d,365d")).toStdString());
        }
        clauses.append(QStringLiteral("KEEP %1").arg(normalizedKeep));
    }

    const QString durTrimmed = options.duration.trimmed();
    if (!durTrimmed.isEmpty()) {
        QString normalizedDur;
        if (!validateTdengineDbaDurationSpec(durTrimmed, false, &normalizedDur)) {
            throw std::runtime_error(
                trText(QStringLiteral("DURATION 参数格式无效，示例：10d、12h 或 30m")).toStdString());
        }
        clauses.append(QStringLiteral("DURATION %1").arg(normalizedDur));
    }

    if (options.comp != -1) {
        if (options.comp < 0 || options.comp > 2) {
            throw std::runtime_error(
                trText(QStringLiteral("COMP 压缩级别必须为 0、1 或 2")).toStdString());
        }
        clauses.append(QStringLiteral("COMP %1").arg(options.comp));
    }

    if (options.buffer != -1) {
        if (options.buffer < 1 || options.buffer > 16384) {
            throw std::runtime_error(
                trText(QStringLiteral("BUFFER 大小必须在 1 到 16384 MB 之间")).toStdString());
        }
        clauses.append(QStringLiteral("BUFFER %1").arg(options.buffer));
    }

    if (options.replica != -1) {
        if (options.replica != 1 && options.replica != 3) {
            throw std::runtime_error(
                trText(QStringLiteral("REPLICA 副本数仅支持 1 或 3")).toStdString());
        }
        clauses.append(QStringLiteral("REPLICA %1").arg(options.replica));
    }

    const QString cacheTrimmed = options.cacheModel.trimmed().toLower();
    if (!cacheTrimmed.isEmpty()) {
        if (cacheTrimmed != QLatin1String("none") &&
            cacheTrimmed != QLatin1String("last_row") &&
            cacheTrimmed != QLatin1String("last_value") &&
            cacheTrimmed != QLatin1String("both")) {
            throw std::runtime_error(
                trText(QStringLiteral("CACHEMODEL 仅支持 none、last_row、last_value 或 both")).toStdString());
        }
        clauses.append(QStringLiteral("CACHEMODEL '%1'").arg(cacheTrimmed));
    }

    if (clauses.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("请至少指定一项 ALTER DATABASE 参数")).toStdString());
    }
    return QStringLiteral("ALTER DATABASE %1 %2;").arg(quotedDb, clauses.join(QLatin1Char(' ')));
}

QString buildTdengineDbaFlushDatabaseSql(const QString &database) {
    const QString quotedDb = quoteTdengineDbaIdentifier(database, trText(QStringLiteral("数据库名称")));
    return QStringLiteral("FLUSH DATABASE %1;").arg(quotedDb);
}

// ---------------------------------------------------------------------------
// 4. Live Queries, Subscriptions, Streams & taosdump CLI
// ---------------------------------------------------------------------------

QString buildTdengineDbaShowQueriesSql() {
    return QStringLiteral("SHOW QUERIES;");
}

QVector<TdengineDbaQueryInfo> parseTdengineDbaQueries(const QueryResult &result) {
    QVector<TdengineDbaQueryInfo> out;
    const int iQid = findColumnIndex(result, QStringList{QStringLiteral("qid"), QStringLiteral("query_id"), QStringLiteral("id")});
    const int iClient = findColumnIndex(result, QStringList{QStringLiteral("client"), QStringLiteral("client_ip")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("user"), QStringLiteral("username")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("sql"), QStringLiteral("query")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("start_time"), QStringLiteral("create_time")});
    const int iCost = findColumnIndex(result, QStringList{QStringLiteral("time_cost"), QStringLiteral("elapsed"), QStringLiteral("duration")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status"), QStringLiteral("state")});
    const int iNode = findColumnIndex(result, QStringList{QStringLiteral("node_id"), QStringLiteral("dnode_id")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaQueryInfo info;
        info.queryId = stringCell(row, iQid);
        info.client = stringCell(row, iClient);
        info.user = stringCell(row, iUser);
        info.sql = stringCell(row, iSql);
        info.startTime = stringCell(row, iStart);
        info.timeCost = stringCell(row, iCost);
        info.status = stringCell(row, iStatus);
        info.nodeId = int64Cell(row, iNode);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaKillQuerySql(const QString &queryId) {
    ensureSingleLineField(queryId, trText(QStringLiteral("查询 ID")), true);
    const QString trimmed = queryId.trimmed();
    static const QRegularExpression qidRe(QStringLiteral("^[A-Za-z0-9_.:-]+$"));
    if (!qidRe.match(trimmed).hasMatch() || int(trimmed.size()) > 128) {
        throw std::runtime_error(
            trText(QStringLiteral("查询 ID 格式无效，仅允许字母、数字及 _.:- 字符")).toStdString());
    }
    return QStringLiteral("KILL QUERY '%1';").arg(trimmed);
}

QString buildTdengineDbaShowTopicsSql() {
    return QStringLiteral("SHOW TOPICS;");
}

QVector<TdengineDbaTopicInfo> parseTdengineDbaTopics(const QueryResult &result) {
    QVector<TdengineDbaTopicInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("topic_name"), QStringLiteral("name")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name"), QStringLiteral("database")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("sql"), QStringLiteral("sub_sql")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});
    const int iVgroups = findColumnIndex(result, QStringList{QStringLiteral("vgroups")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaTopicInfo info;
        info.topicName = stringCell(row, iName);
        info.dbName = stringCell(row, iDb);
        info.sql = stringCell(row, iSql);
        info.createTime = stringCell(row, iCreate);
        info.vgroups = int64Cell(row, iVgroups);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaShowStreamsSql() {
    return QStringLiteral("SHOW STREAMS;");
}

QVector<TdengineDbaStreamInfo> parseTdengineDbaStreams(const QueryResult &result) {
    QVector<TdengineDbaStreamInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("stream_name"), QStringLiteral("name")});
    const int iDb = findColumnIndex(result, QStringList{QStringLiteral("db_name"), QStringLiteral("source_db")});
    const int iTargetDb = findColumnIndex(result, QStringList{QStringLiteral("target_db")});
    const int iTargetTable = findColumnIndex(result, QStringList{QStringLiteral("target_table")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("sql"), QStringLiteral("query")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("status"), QStringLiteral("state")});
    const int iCreate = findColumnIndex(result, QStringList{QStringLiteral("create_time")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TdengineDbaStreamInfo info;
        info.streamName = stringCell(row, iName);
        info.dbName = stringCell(row, iDb);
        info.targetDb = stringCell(row, iTargetDb);
        info.targetTable = stringCell(row, iTargetTable);
        info.sql = stringCell(row, iSql);
        info.status = stringCell(row, iStatus);
        info.createTime = stringCell(row, iCreate);
        out.append(info);
    }
    return out;
}

QString buildTdengineDbaTaosdumpCli(const TdengineDbaDumpCliOptions &options) {
    const QString host = firstNonEmpty(QStringList{options.host.trimmed(), QStringLiteral("127.0.0.1")});
    ensureSingleLineField(host, trText(QStringLiteral("主机地址")), true);

    const int port = options.useRest ? options.restPort : options.port;
    if (port < 1 || port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口号必须在 1 到 65535 之间")).toStdString());
    }

    const QString user = firstNonEmpty(QStringList{options.user.trimmed(), QStringLiteral("root")});
    ensureSingleLineField(user, trText(QStringLiteral("用户名")), true);

    const QString db = options.database.trimmed();
    if (!options.allDatabases && db.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("请指定数据库名称，或勾选导出全部数据库")).toStdString());
    }
    if (!db.isEmpty())
        ensureSingleLineField(db, trText(QStringLiteral("数据库名称")), true);

    const QString dir = options.targetDir.trimmed();
    if (!dir.isEmpty())
        ensureSingleLineField(dir, trText(QStringLiteral("数据目录")), true);

    const QString cfgDir = options.configDir.trimmed();
    if (!cfgDir.isEmpty())
        ensureSingleLineField(cfgDir, trText(QStringLiteral("配置目录")), true);

    QStringList args;
    args.append(QStringLiteral("taosdump"));
    args.append(QStringLiteral("-h"));
    args.append(quoteShellArg(host));
    args.append(QStringLiteral("-P"));
    args.append(QString::number(port));
    args.append(QStringLiteral("-u"));
    args.append(quoteShellArg(user));
    if (options.includePasswordPlaceholder)
        args.append(QStringLiteral("-p'<PASSWORD>'"));
    if (options.useRest)
        args.append(QStringLiteral("-R"));
    if (!cfgDir.isEmpty()) {
        args.append(QStringLiteral("-c"));
        args.append(quoteShellArg(cfgDir));
    }
    if (options.importMode) {
        if (dir.isEmpty()) {
            throw std::runtime_error(
                trText(QStringLiteral("导入模式必须指定输入数据目录")).toStdString());
        }
        args.append(QStringLiteral("-i"));
        args.append(quoteShellArg(dir));
    } else if (!dir.isEmpty()) {
        args.append(QStringLiteral("-o"));
        args.append(quoteShellArg(dir));
    }
    if (options.schemaOnly)
        args.append(QStringLiteral("-g"));
    if (options.threads > 0) {
        const int boundedThreads = clampLimit(options.threads, 1, 64);
        args.append(QStringLiteral("-T"));
        args.append(QString::number(boundedThreads));
    }
    if (options.batchRows > 0) {
        const int boundedBatch = clampLimit(options.batchRows, 1, 1000000);
        args.append(QStringLiteral("-B"));
        args.append(QString::number(boundedBatch));
    }
    const QString startTrimmed = options.startTime.trimmed();
    if (!startTrimmed.isEmpty()) {
        ensureSingleLineField(startTrimmed, trText(QStringLiteral("开始时间")), true);
        args.append(QStringLiteral("-S"));
        args.append(quoteShellArg(startTrimmed));
    }
    const QString endTrimmed = options.endTime.trimmed();
    if (!endTrimmed.isEmpty()) {
        ensureSingleLineField(endTrimmed, trText(QStringLiteral("结束时间")), true);
        args.append(QStringLiteral("-E"));
        args.append(quoteShellArg(endTrimmed));
    }
    if (options.allDatabases) {
        args.append(QStringLiteral("-A"));
    } else {
        args.append(QStringLiteral("-D"));
        args.append(quoteShellArg(db));
        for (int i = 0; i < int(options.tables.size()); ++i) {
            const QString t = options.tables.at(i).trimmed();
            if (t.isEmpty())
                continue;
            ensureSingleLineField(t, trText(QStringLiteral("表名")), true);
            args.append(quoteShellArg(t));
        }
    }
    return redactTdengineDbaCliSecrets(args.join(QLatin1Char(' ')));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult executeTdengineDbaSql(const ConnectionProfile &profile,
                                  const QString &sql,
                                  const Cancellation &cancel,
                                  QueryLimits limits) {
    if (limits.maxRows <= 0)
        limits.maxRows = kDefaultTdengineDbaMaxRows;
    if (limits.maxBytes <= 0)
        limits.maxBytes = kDefaultTdengineDbaMaxBytes;
    if (limits.maxCellBytes <= 0)
        limits.maxCellBytes = kDefaultTdengineDbaMaxCellBytes;

    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 TDengine 数据库会话"));
            return err;
        }
        return db->execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 TDengine DBA 命令时发生未知错误"));
        return err;
    }
}

} // namespace quesail
