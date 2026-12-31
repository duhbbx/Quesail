// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dist_mysql_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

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

bool hasUnquotedSemicolon(const QString &sql) {
    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    const int len = int(sql.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = sql.at(i);
        const QChar next = (i + 1 < len) ? sql.at(i + 1) : QChar();
        if (inSingle) {
            if (ch == QLatin1Char('\\') && i + 1 < len) {
                ++i;
            } else if (ch == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (ch == QLatin1Char('\\') && i + 1 < len) {
                ++i;
            } else if (ch == QLatin1Char('"')) {
                if (next == QLatin1Char('"'))
                    ++i;
                else
                    inDouble = false;
            }
            continue;
        }
        if (inBacktick) {
            if (ch == QLatin1Char('`')) {
                if (next == QLatin1Char('`'))
                    ++i;
                else
                    inBacktick = false;
            }
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            inSingle = true;
        } else if (ch == QLatin1Char('"')) {
            inDouble = true;
        } else if (ch == QLatin1Char('`')) {
            inBacktick = true;
        } else if (ch == QLatin1Char(';')) {
            return true;
        }
    }
    return false;
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

int findColumn(const QStringList &columns, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &cand = candidates.at(c);
        for (int i = 0; i < int(columns.size()); ++i) {
            if (columns.at(i).compare(cand, Qt::CaseInsensitive) == 0)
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

qint64 int64Cell(const QVector<QVariant> &row, int index, qint64 fallback = 0) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return fallback;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return static_cast<qint64>(d);
    return fallback;
}

int intCell(const QVector<QVariant> &row, int index, int fallback = 0) {
    return static_cast<int>(int64Cell(row, index, fallback));
}

double doubleCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return d;
    return 0.0;
}

QString shellQuote(const QString &raw) {
    static const QRegularExpression kSafeToken(QStringLiteral("^[A-Za-z0-9_./:@%+=,-]+$"));
    if (raw.isEmpty())
        return QStringLiteral("''");
    if (kSafeToken.match(raw).hasMatch())
        return raw;
    QString escaped = raw;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

void ensureSafeCliField(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    if (value.contains(QLatin1Char(';')) || value.contains(QLatin1Char('`')) ||
        value.contains(QStringLiteral("$(")) || value.contains(QLatin1Char('|')) ||
        value.contains(QLatin1Char('&'))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含不安全的 Shell 字符")).arg(label).toStdString());
    }
}

void splitHostPort(const QString &endpoint, QString *hostOut, int *portOut) {
    const QString trimmed = endpoint.trimmed();
    if (trimmed.isEmpty())
        return;
    const int colon = trimmed.lastIndexOf(QLatin1Char(':'));
    if (colon > 0 && colon + 1 < int(trimmed.size())) {
        bool ok = false;
        const int p = trimmed.mid(colon + 1).toInt(&ok);
        if (ok && p > 0 && p <= 65535) {
            if (hostOut)
                *hostOut = trimmed.left(colon);
            if (portOut)
                *portOut = p;
            return;
        }
    }
    if (hostOut)
        *hostOut = trimmed;
}

QueryResult runBoundedQuery(const ConnectionProfile &profile,
                            const QString &sql,
                            const Cancellation &cancel,
                            QueryLimits limits,
                            QString *errorOut) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建分布式 MySQL 数据库会话"));
            if (errorOut)
                *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty()) {
            *errorOut = trText(QStringLiteral("操作已取消"));
        } else if (!res.error.isEmpty() && errorOut) {
            *errorOut = res.error;
        }
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        if (errorOut)
            *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行分布式 MySQL DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Selection & Dialect Helpers
// ---------------------------------------------------------------------------

bool DistMysqlDbaIsSupported(DatabaseKind kind) {
    return kind == DatabaseKind::PolarDbX ||
           kind == DatabaseKind::PolarDbXStandard ||
           kind == DatabaseKind::GoldenDb ||
           kind == DatabaseKind::TdSql;
}

DistMysqlDbaEngine DistMysqlDbaEngineFor(DatabaseKind kind) {
    static constexpr struct { DatabaseKind kind; DistMysqlDbaEngine engine; } kTable[] = {
        {DatabaseKind::PolarDbX, DistMysqlDbaEngine::PolarDbX},
        {DatabaseKind::PolarDbXStandard, DistMysqlDbaEngine::PolarDbXStandard},
        {DatabaseKind::GoldenDb, DistMysqlDbaEngine::GoldenDb},
        {DatabaseKind::TdSql, DistMysqlDbaEngine::TdSql},
    };
    for (int i = 0; i < int(sizeof(kTable) / sizeof(kTable[0])); ++i) {
        if (kTable[i].kind == kind)
            return kTable[i].engine;
    }
    return DistMysqlDbaEngine::PolarDbX;
}

QString DistMysqlDbaEngineKey(DistMysqlDbaEngine engine) {
    switch (engine) {
    case DistMysqlDbaEngine::PolarDbX:
        return QStringLiteral("polardbx");
    case DistMysqlDbaEngine::PolarDbXStandard:
        return QStringLiteral("polardbx_standard");
    case DistMysqlDbaEngine::GoldenDb:
        return QStringLiteral("goldendb");
    case DistMysqlDbaEngine::TdSql:
        return QStringLiteral("tdsql");
    }
    return QStringLiteral("polardbx");
}

QString DistMysqlDbaEngineDisplayName(DistMysqlDbaEngine engine) {
    switch (engine) {
    case DistMysqlDbaEngine::PolarDbX:
        return QStringLiteral("PolarDB-X");
    case DistMysqlDbaEngine::PolarDbXStandard:
        return QStringLiteral("PolarDB-X Standard");
    case DistMysqlDbaEngine::GoldenDb:
        return QStringLiteral("GoldenDB");
    case DistMysqlDbaEngine::TdSql:
        return QStringLiteral("TDSQL");
    }
    return QStringLiteral("PolarDB-X");
}

// ---------------------------------------------------------------------------
// Identifier Validation, Escaping & CLI Redaction
// ---------------------------------------------------------------------------

QString DistMysqlDbaQuoteIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(fieldLabel).toStdString());
    }
    if (trimmed.size() > 128) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 128 个字符")).arg(fieldLabel).toStdString());
    }
    if (containsControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(fieldLabel).toStdString());
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + escaped + QLatin1Char('`');
}

QString DistMysqlDbaQuoteLiteral(const QString &value, const QString &label, bool allowNewlines) {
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

QString DistMysqlDbaRedactCli(const QString &command) {
    if (command.isEmpty())
        return command;

    static const QRegularExpression kLongSecretEqRe(
        QStringLiteral(R"re((--(?:xtrabackup-)?(?:password|passwd|secret|token|access-key)=)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kLongSecretSpaceRe(
        QStringLiteral(R"re((--(?:xtrabackup-)?(?:password|passwd|secret|token|access-key)\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|[^\s-]+))re"),
        QRegularExpression::CaseInsensitiveOption);
    // Case-sensitive lowercase -p ONLY so MySQL port flag -P 3306 is preserved.
    static const QRegularExpression kShortLowerPRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9-])-p\s*)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"));
    static const QRegularExpression kEnvSecretRe(
        QStringLiteral(R"re((\b(?:MYSQL_PWD|DB_PASSWORD|PASSWORD|PASSWD)=)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re"),
        QRegularExpression::CaseInsensitiveOption);

    QString out = command;
    out.replace(kEnvSecretRe, QStringLiteral("\\1<PASSWORD>"));
    out.replace(kLongSecretEqRe, QStringLiteral("\\1<PASSWORD>"));
    out.replace(kLongSecretSpaceRe, QStringLiteral("\\1<PASSWORD>"));
    out.replace(kShortLowerPRe, QStringLiteral("\\1<PASSWORD>"));
    return out;
}

// ---------------------------------------------------------------------------
// 1. Cluster Nodes, Sharding & Replication Topology
// ---------------------------------------------------------------------------

QString DistMysqlDbaBuildClusterNodesSql(DistMysqlDbaEngine engine) {
    switch (engine) {
    case DistMysqlDbaEngine::PolarDbX:
        return QStringLiteral("SHOW STORAGE;");
    case DistMysqlDbaEngine::PolarDbXStandard:
        return QStringLiteral(
            "SELECT SERVER_ID, CURRENT_TERM, ROLE, MATCH_INDEX, COMMIT_INDEX, VOTED_FOR "
            "FROM information_schema.ALISQL_CLUSTER_LOCAL;");
    case DistMysqlDbaEngine::GoldenDb:
        return QStringLiteral("SHOW DATASOURCE;");
    case DistMysqlDbaEngine::TdSql:
        return QStringLiteral("SHOW PROCESSLIST;");
    }
    return QStringLiteral("SHOW STORAGE;");
}

QString DistMysqlDbaBuildTopologySql(DistMysqlDbaEngine engine, const QString &tableName) {
    const QString trimmed = tableName.trimmed();
    if (engine == DistMysqlDbaEngine::PolarDbX) {
        if (!trimmed.isEmpty())
            return DistMysqlDbaBuildShowTopologySql(trimmed);
        return QStringLiteral("SHOW NODE;");
    }
    if (engine == DistMysqlDbaEngine::PolarDbXStandard) {
        return QStringLiteral(
            "SELECT SERVER_ID, IP_PORT, ROLE, MATCH_INDEX, NEXT_INDEX, LAST_LOG_INDEX "
            "FROM information_schema.ALISQL_CLUSTER_GLOBAL;");
    }
    return QStringLiteral("SHOW SLAVE STATUS;");
}

QString DistMysqlDbaBuildPolarDbXMppSql() {
    return QStringLiteral("SHOW MPP;");
}

QString DistMysqlDbaBuildShowTopologySql(const QString &tableName) {
    return QStringLiteral("SHOW TOPOLOGY FROM %1;")
        .arg(DistMysqlDbaQuoteIdentifier(tableName, trText(QStringLiteral("表名"))));
}

QString DistMysqlDbaBuildReplicationStatusSql(DistMysqlDbaEngine engine) {
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return QStringLiteral("SHOW NODE;");
    return QStringLiteral("SHOW SLAVE STATUS;");
}

QString DistMysqlDbaBuildTdSqlStrongSyncSql() {
    return QStringLiteral("SHOW GLOBAL STATUS LIKE 'Rpl_semi_sync%';");
}

QVector<DistMysqlDbaNodeEntry> DistMysqlDbaParseClusterNodes(const QueryResult &result,
                                                             DistMysqlDbaEngine engine) {
    Q_UNUSED(engine);
    const QStringList &cols = result.columns;
    const int cId = findColumn(cols, QStringList{
        QStringLiteral("STORAGE_INST_ID"), QStringLiteral("SERVER_ID"),
        QStringLiteral("ID"), QStringLiteral("NAME"), QStringLiteral("DB_NAME")});
    const int cRole = findColumn(cols, QStringList{
        QStringLiteral("INST_KIND"), QStringLiteral("ROLE"),
        QStringLiteral("USER"), QStringLiteral("COMMAND")});
    const int cHost = findColumn(cols, QStringList{
        QStringLiteral("LEADER_NODE"), QStringLiteral("HOST"),
        QStringLiteral("IP_PORT"), QStringLiteral("VOTED_FOR")});
    const int cPort = findColumn(cols, QStringList{QStringLiteral("PORT")});
    const int cStatus = findColumn(cols, QStringList{
        QStringLiteral("STATUS"), QStringLiteral("STATE"), QStringLiteral("CURRENT_TERM")});
    const int cHealth = findColumn(cols, QStringList{
        QStringLiteral("IS_HEALTHY"), QStringLiteral("HEALTH"),
        QStringLiteral("DELETABLE"), QStringLiteral("DB")});
    const int cDetail = findColumn(cols, QStringList{
        QStringLiteral("DB_COUNT"), QStringLiteral("INFO"),
        QStringLiteral("COMMIT_INDEX"), QStringLiteral("EXT")});

    QVector<DistMysqlDbaNodeEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaNodeEntry entry;
        entry.id = stringCell(row, cId);
        entry.role = stringCell(row, cRole);
        entry.host = stringCell(row, cHost);
        entry.port = intCell(row, cPort, 0);
        if (entry.port == 0 && entry.host.contains(QLatin1Char(':')))
            splitHostPort(entry.host, &entry.host, &entry.port);
        entry.status = stringCell(row, cStatus);
        entry.health = stringCell(row, cHealth);
        entry.detail = stringCell(row, cDetail);
        out.append(entry);
    }
    return out;
}

QVector<DistMysqlDbaTopologyEntry> DistMysqlDbaParseTopology(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cGroup = findColumn(cols, QStringList{
        QStringLiteral("GROUP_NAME"), QStringLiteral("NAME"), QStringLiteral("SERVER_ID")});
    const int cTable = findColumn(cols, QStringList{QStringLiteral("TABLE_NAME")});
    const int cPart = findColumn(cols, QStringList{QStringLiteral("PARTITION_NAME")});
    const int cSubPart = findColumn(cols, QStringList{QStringLiteral("SUBPARTITION_NAME")});
    const int cEndpoint = findColumn(cols, QStringList{
        QStringLiteral("IP_PORT"), QStringLiteral("MASTER_HOST"), QStringLiteral("HOST")});
    const int cPort = findColumn(cols, QStringList{
        QStringLiteral("MASTER_PORT"), QStringLiteral("PORT")});
    const int cRole = findColumn(cols, QStringList{
        QStringLiteral("ROLE"), QStringLiteral("TYPE")});
    const int cStatus = findColumn(cols, QStringList{
        QStringLiteral("STATUS"), QStringLiteral("MATCH_INDEX"), QStringLiteral("STATE")});

    QVector<DistMysqlDbaTopologyEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaTopologyEntry entry;
        entry.groupName = stringCell(row, cGroup);
        entry.tableName = stringCell(row, cTable);
        entry.partitionName = stringCell(row, cPart);
        entry.subpartitionName = stringCell(row, cSubPart);
        entry.endpoint = stringCell(row, cEndpoint);
        const int port = intCell(row, cPort, 0);
        if (port > 0 && !entry.endpoint.isEmpty() && !entry.endpoint.contains(QLatin1Char(':')))
            entry.endpoint = QStringLiteral("%1:%2").arg(entry.endpoint).arg(port);
        entry.role = stringCell(row, cRole);
        entry.status = stringCell(row, cStatus);
        out.append(entry);
    }
    return out;
}

QVector<DistMysqlDbaReplStatusEntry> DistMysqlDbaParseReplicationStatus(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cHost = findColumn(cols, QStringList{
        QStringLiteral("Master_Host"), QStringLiteral("Source_Host"), QStringLiteral("HOST")});
    const int cPort = findColumn(cols, QStringList{
        QStringLiteral("Master_Port"), QStringLiteral("Source_Port"), QStringLiteral("PORT")});
    const int cIo = findColumn(cols, QStringList{
        QStringLiteral("Slave_IO_Running"), QStringLiteral("Replica_IO_Running")});
    const int cSql = findColumn(cols, QStringList{
        QStringLiteral("Slave_SQL_Running"), QStringLiteral("Replica_SQL_Running")});
    const int cLag = findColumn(cols, QStringList{
        QStringLiteral("Seconds_Behind_Master"), QStringLiteral("Seconds_Behind_Source")});
    const int cGtid = findColumn(cols, QStringList{QStringLiteral("Executed_Gtid_Set")});
    const int cErrSql = findColumn(cols, QStringList{QStringLiteral("Last_SQL_Error")});
    const int cErrIo = findColumn(cols, QStringList{QStringLiteral("Last_IO_Error")});
    const int cVarName = findColumn(cols, QStringList{
        QStringLiteral("Variable_name"), QStringLiteral("NAME")});
    const int cVarValue = findColumn(cols, QStringList{
        QStringLiteral("Value"), QStringLiteral("STATUS")});

    QVector<DistMysqlDbaReplStatusEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaReplStatusEntry entry;
        entry.sourceHost = stringCell(row, cHost);
        entry.sourcePort = intCell(row, cPort, 0);
        entry.ioRunning = stringCell(row, cIo);
        entry.sqlRunning = stringCell(row, cSql);
        entry.secondsBehind = int64Cell(row, cLag, -1);
        entry.executedGtidSet = stringCell(row, cGtid);
        const QString errSql = stringCell(row, cErrSql);
        const QString errIo = stringCell(row, cErrIo);
        entry.lastError = !errSql.isEmpty() ? errSql : errIo;
        entry.extraName = stringCell(row, cVarName);
        entry.extraValue = stringCell(row, cVarValue);
        out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Distributed Tables, Table Groups, Partitions & Skew Diagnosis
// ---------------------------------------------------------------------------

QString DistMysqlDbaBuildTableRulesSql(DistMysqlDbaEngine engine, const QString &tableName) {
    const QString trimmed = tableName.trimmed();
    if (engine == DistMysqlDbaEngine::PolarDbX) {
        if (trimmed.isEmpty())
            return QStringLiteral("SHOW RULE;");
        return QStringLiteral("SHOW RULE FROM %1;")
            .arg(DistMysqlDbaQuoteIdentifier(trimmed, trText(QStringLiteral("表名"))));
    }
    return DistMysqlDbaBuildTableStatusSql(trimmed, 100);
}

QString DistMysqlDbaBuildTableGroupSql(DistMysqlDbaEngine engine) {
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return QStringLiteral("SHOW TABLEGROUP;");
    return QStringLiteral(
        "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_ROWS, DATA_LENGTH, INDEX_LENGTH "
        "FROM information_schema.TABLES "
        "WHERE TABLE_SCHEMA = DATABASE() "
        "ORDER BY (COALESCE(DATA_LENGTH, 0) + COALESCE(INDEX_LENGTH, 0)) DESC "
        "LIMIT 100;");
}

QString DistMysqlDbaBuildPartitionsSql(DistMysqlDbaEngine engine,
                                       const QString &tableName,
                                       const QString &schemaName) {
    const QString trimmedTable = tableName.trimmed();
    if (engine == DistMysqlDbaEngine::PolarDbX) {
        return QStringLiteral("SHOW PARTITIONS FROM %1;")
            .arg(DistMysqlDbaQuoteIdentifier(trimmedTable, trText(QStringLiteral("表名"))));
    }
    if (trimmedTable.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("表名不能为空")).toStdString());
    }
    const QString tableLit = DistMysqlDbaQuoteLiteral(trimmedTable, trText(QStringLiteral("表名")));
    QString where = QStringLiteral("WHERE TABLE_NAME = %1 AND PARTITION_NAME IS NOT NULL").arg(tableLit);
    if (!schemaName.trimmed().isEmpty()) {
        where += QStringLiteral(" AND TABLE_SCHEMA = %1")
                     .arg(DistMysqlDbaQuoteLiteral(schemaName.trimmed(), trText(QStringLiteral("数据库名"))));
    }
    return QStringLiteral(
               "SELECT TABLE_SCHEMA, TABLE_NAME, PARTITION_NAME, SUBPARTITION_NAME, "
               "PARTITION_METHOD, PARTITION_EXPRESSION, TABLE_ROWS, DATA_LENGTH "
               "FROM information_schema.PARTITIONS %1 "
               "ORDER BY TABLE_ROWS DESC LIMIT 200;")
        .arg(where);
}

QString DistMysqlDbaBuildGlobalIndexSql(const QString &tableName) {
    return QStringLiteral("SHOW GLOBAL INDEX FROM %1;")
        .arg(DistMysqlDbaQuoteIdentifier(tableName, trText(QStringLiteral("表名"))));
}

QString DistMysqlDbaBuildCheckTableSql(const QString &tableName) {
    return QStringLiteral("CHECK TABLE %1;")
        .arg(DistMysqlDbaQuoteIdentifier(tableName, trText(QStringLiteral("表名"))));
}

QString DistMysqlDbaBuildTableStatusSql(const QString &tablePattern, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    const QString trimmed = tablePattern.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral(
                   "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_ROWS, DATA_LENGTH, INDEX_LENGTH, TABLE_COMMENT "
                   "FROM information_schema.TABLES "
                   "WHERE TABLE_SCHEMA = DATABASE() "
                   "ORDER BY (COALESCE(DATA_LENGTH, 0) + COALESCE(INDEX_LENGTH, 0)) DESC "
                   "LIMIT %1;")
            .arg(bounded);
    }
    QString pattern = trimmed;
    if (!pattern.contains(QLatin1Char('%')) && !pattern.contains(QLatin1Char('_')))
        pattern = QLatin1Char('%') + pattern + QLatin1Char('%');
    return QStringLiteral(
               "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_ROWS, DATA_LENGTH, INDEX_LENGTH, TABLE_COMMENT "
               "FROM information_schema.TABLES "
               "WHERE TABLE_SCHEMA = DATABASE() AND TABLE_NAME LIKE %1 "
               "ORDER BY (COALESCE(DATA_LENGTH, 0) + COALESCE(INDEX_LENGTH, 0)) DESC "
               "LIMIT %2;")
        .arg(DistMysqlDbaQuoteLiteral(pattern, trText(QStringLiteral("表名匹配"))))
        .arg(bounded);
}

QVector<DistMysqlDbaShardEntry> DistMysqlDbaParseShards(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cTable = findColumn(cols, QStringList{
        QStringLiteral("TABLE_NAME"), QStringLiteral("Name"), QStringLiteral("INDEX_NAME")});
    const int cGroup = findColumn(cols, QStringList{
        QStringLiteral("PARTITION_NAME"), QStringLiteral("TABLE_GROUP_NAME"),
        QStringLiteral("TG_NAME"), QStringLiteral("GROUP_NAME"), QStringLiteral("DB_PARTITION_TB")});
    const int cKey = findColumn(cols, QStringList{
        QStringLiteral("DB_PARTITION_KEY"), QStringLiteral("PARTITION_EXPRESSION"),
        QStringLiteral("COVERING_COLUMNS"), QStringLiteral("SHARD_KEY")});
    const int cRule = findColumn(cols, QStringList{
        QStringLiteral("DB_PARTITION_POLICY"), QStringLiteral("PARTITION_METHOD"),
        QStringLiteral("INDEX_TYPE"), QStringLiteral("TB_PARTITION_POLICY"),
        QStringLiteral("LOCALITY"), QStringLiteral("ENGINE")});
    const int cRows = findColumn(cols, QStringList{
        QStringLiteral("TABLE_ROWS"), QStringLiteral("ROWS"), QStringLiteral("PARTITION_COUNT")});
    const int cBytes = findColumn(cols, QStringList{
        QStringLiteral("DATA_LENGTH"), QStringLiteral("SIZE_BYTES")});
    const int cDetail = findColumn(cols, QStringList{
        QStringLiteral("TB_PARTITION_KEY"), QStringLiteral("SUBPARTITION_NAME"),
        QStringLiteral("PARTITION_DESCRIPTION"), QStringLiteral("STATUS"),
        QStringLiteral("TABLE_COUNT"), QStringLiteral("TABLE_COMMENT")});

    QVector<DistMysqlDbaShardEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaShardEntry entry;
        entry.tableName = stringCell(row, cTable);
        entry.groupOrPartition = stringCell(row, cGroup);
        entry.shardKey = stringCell(row, cKey);
        entry.ruleOrMethod = stringCell(row, cRule);
        entry.rowCount = int64Cell(row, cRows, 0);
        entry.dataBytes = int64Cell(row, cBytes, 0);
        entry.detail = stringCell(row, cDetail);
        out.append(entry);
    }
    return out;
}

QVector<DistMysqlDbaTableStatusEntry> DistMysqlDbaParseTableStatus(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cSchema = findColumn(cols, QStringList{QStringLiteral("TABLE_SCHEMA")});
    const int cName = findColumn(cols, QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("Name")});
    const int cEngine = findColumn(cols, QStringList{QStringLiteral("ENGINE"), QStringLiteral("Engine")});
    const int cRows = findColumn(cols, QStringList{QStringLiteral("TABLE_ROWS"), QStringLiteral("Rows")});
    const int cData = findColumn(cols, QStringList{QStringLiteral("DATA_LENGTH"), QStringLiteral("Data_length")});
    const int cIdx = findColumn(cols, QStringList{QStringLiteral("INDEX_LENGTH"), QStringLiteral("Index_length")});
    const int cComment = findColumn(cols, QStringList{QStringLiteral("TABLE_COMMENT"), QStringLiteral("Comment")});

    QVector<DistMysqlDbaTableStatusEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaTableStatusEntry entry;
        entry.schemaName = stringCell(row, cSchema);
        entry.tableName = stringCell(row, cName);
        entry.engine = stringCell(row, cEngine);
        entry.rowCount = int64Cell(row, cRows, 0);
        entry.dataBytes = int64Cell(row, cData, 0);
        entry.indexBytes = int64Cell(row, cIdx, 0);
        entry.comment = stringCell(row, cComment);
        out.append(entry);
    }
    return out;
}

DistMysqlDbaSkewReport DistMysqlDbaAnalyzeSkew(const QVector<DistMysqlDbaShardEntry> &shards,
                                               double warnRatioThreshold,
                                               double criticalRatioThreshold) {
    DistMysqlDbaSkewReport report;
    report.shardCount = int(shards.size());
    report.severity = QStringLiteral("ok");
    if (shards.isEmpty()) {
        report.summary = trText(QStringLiteral("暂无分片数据"));
        return report;
    }

    const double safeWarn = (std::isfinite(warnRatioThreshold) && warnRatioThreshold > 1.0)
                                ? warnRatioThreshold
                                : 1.5;
    const double safeCrit = (std::isfinite(criticalRatioThreshold) && criticalRatioThreshold >= safeWarn)
                                ? criticalRatioThreshold
                                : std::max(safeWarn, 3.0);

    report.minRows = shards.at(0).rowCount;
    report.maxRows = shards.at(0).rowCount;
    for (int i = 0; i < int(shards.size()); ++i) {
        const auto &s = shards.at(i);
        const qint64 rows = std::max<qint64>(0, s.rowCount);
        report.totalRows += rows;
        report.totalDataBytes += std::max<qint64>(0, s.dataBytes);
        if (rows < report.minRows)
            report.minRows = rows;
        if (rows >= report.maxRows) {
            report.maxRows = rows;
            report.hottestShard = s.groupOrPartition.isEmpty() ? s.tableName : s.groupOrPartition;
        }
    }
    report.avgRows = double(report.totalRows) / double(report.shardCount);
    report.skewRatio = (report.avgRows > 0.0) ? (double(report.maxRows) / report.avgRows) : 1.0;

    if (report.shardCount >= 2 && report.totalRows > 0) {
        if (report.skewRatio >= safeCrit)
            report.severity = QStringLiteral("critical");
        else if (report.skewRatio >= safeWarn)
            report.severity = QStringLiteral("warning");
    }

    report.summary = trText(QStringLiteral("共 %1 个分片，总行数 %2，均值 %3，最大/均值倾斜比 %4（热点：%5）"))
                         .arg(report.shardCount)
                         .arg(report.totalRows)
                         .arg(QString::number(report.avgRows, 'f', 1))
                         .arg(QString::number(report.skewRatio, 'f', 2))
                         .arg(report.hottestShard.isEmpty() ? QStringLiteral("-") : report.hottestShard);
    return report;
}

// ---------------------------------------------------------------------------
// 3. Distributed Transactions, Session Locks & Slow SQL
// ---------------------------------------------------------------------------

QString DistMysqlDbaBuildSessionsSql(DistMysqlDbaEngine engine, bool full) {
    Q_UNUSED(engine);
    return full ? QStringLiteral("SHOW FULL PROCESSLIST;") : QStringLiteral("SHOW PROCESSLIST;");
}

QString DistMysqlDbaBuildTransactionsSql(DistMysqlDbaEngine engine, int limit) {
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return QStringLiteral("SHOW TRANS;");
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT trx_id, trx_state, trx_started, trx_wait_started, "
               "trx_mysql_thread_id, trx_rows_locked, trx_rows_modified, trx_query "
               "FROM information_schema.INNODB_TRX "
               "ORDER BY trx_started ASC LIMIT %1;")
        .arg(bounded);
}

QString DistMysqlDbaBuildLockWaitsSql(DistMysqlDbaEngine engine, int limit) {
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return QStringLiteral("SHOW TRANS;");
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT r.trx_id AS waiting_trx_id, r.trx_mysql_thread_id AS waiting_thread, "
               "r.trx_wait_started AS wait_started, r.trx_query AS waiting_query, "
               "b.trx_id AS blocking_trx_id, b.trx_mysql_thread_id AS blocking_thread, "
               "b.trx_query AS blocking_query "
               "FROM information_schema.INNODB_TRX r "
               "JOIN information_schema.INNODB_TRX b ON b.trx_id <> r.trx_id "
               "WHERE r.trx_state = 'LOCK WAIT' "
               "LIMIT %1;")
        .arg(bounded);
}

QString DistMysqlDbaBuildSlowSqlSql(DistMysqlDbaEngine engine, bool physical, int limit) {
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return physical ? QStringLiteral("SHOW PHYSICAL_SLOW;") : QStringLiteral("SHOW SLOW;");
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
               "SELECT id, user, host, db, command, time, state, info "
               "FROM information_schema.PROCESSLIST "
               "WHERE command <> 'Sleep' "
               "ORDER BY time DESC LIMIT %1;")
        .arg(bounded);
}

QString DistMysqlDbaBuildDdlJobsSql(DistMysqlDbaEngine engine, int limit) {
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return QStringLiteral("SHOW DDL;");
    const int bounded = clampLimit(limit, 1, 200);
    return QStringLiteral(
               "SELECT id, user, db, state, time, info "
               "FROM information_schema.PROCESSLIST "
               "WHERE info LIKE 'ALTER%' OR info LIKE 'CREATE%' OR info LIKE 'DROP%' "
               "ORDER BY time DESC LIMIT %1;")
        .arg(bounded);
}

QString DistMysqlDbaBuildKillSessionSql(qint64 sessionId, bool queryOnly) {
    if (sessionId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 ID 必须为正整数")).toStdString());
    }
    return queryOnly ? QStringLiteral("KILL QUERY %1;").arg(sessionId)
                     : QStringLiteral("KILL %1;").arg(sessionId);
}

QString DistMysqlDbaBuildCancelDdlSql(DistMysqlDbaEngine engine, qint64 jobId) {
    if (jobId <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("DDL 作业 ID 必须为正整数")).toStdString());
    }
    if (engine == DistMysqlDbaEngine::PolarDbX)
        return QStringLiteral("CANCEL DDL %1;").arg(jobId);
    return QStringLiteral("KILL QUERY %1;").arg(jobId);
}

QVector<DistMysqlDbaSessionEntry> DistMysqlDbaParseSessions(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cId = findColumn(cols, QStringList{QStringLiteral("ID"), QStringLiteral("Id")});
    const int cUser = findColumn(cols, QStringList{QStringLiteral("USER"), QStringLiteral("User")});
    const int cHost = findColumn(cols, QStringList{QStringLiteral("HOST"), QStringLiteral("Host")});
    const int cDb = findColumn(cols, QStringList{QStringLiteral("DB"), QStringLiteral("db")});
    const int cCmd = findColumn(cols, QStringList{QStringLiteral("COMMAND"), QStringLiteral("Command")});
    const int cTime = findColumn(cols, QStringList{QStringLiteral("TIME"), QStringLiteral("Time")});
    const int cState = findColumn(cols, QStringList{QStringLiteral("STATE"), QStringLiteral("State")});
    const int cInfo = findColumn(cols, QStringList{QStringLiteral("INFO"), QStringLiteral("Info")});

    QVector<DistMysqlDbaSessionEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaSessionEntry entry;
        entry.id = int64Cell(row, cId, 0);
        entry.user = stringCell(row, cUser);
        entry.host = stringCell(row, cHost);
        entry.db = stringCell(row, cDb);
        entry.command = stringCell(row, cCmd);
        entry.timeSec = int64Cell(row, cTime, 0);
        entry.state = stringCell(row, cState);
        entry.info = stringCell(row, cInfo);
        out.append(entry);
    }
    return out;
}

QVector<DistMysqlDbaTransEntry> DistMysqlDbaParseTransactions(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cTrxId = findColumn(cols, QStringList{
        QStringLiteral("trx_id"), QStringLiteral("TRANS_ID"), QStringLiteral("waiting_trx_id")});
    const int cState = findColumn(cols, QStringList{
        QStringLiteral("trx_state"), QStringLiteral("STATE"), QStringLiteral("TYPE")});
    const int cStarted = findColumn(cols, QStringList{
        QStringLiteral("trx_started"), QStringLiteral("START_TIME"), QStringLiteral("wait_started")});
    const int cWait = findColumn(cols, QStringList{
        QStringLiteral("trx_wait_started"), QStringLiteral("blocking_trx_id"), QStringLiteral("DURATION_MS")});
    const int cThread = findColumn(cols, QStringList{
        QStringLiteral("trx_mysql_thread_id"), QStringLiteral("PROCESS_ID"), QStringLiteral("waiting_thread")});
    const int cLocked = findColumn(cols, QStringList{
        QStringLiteral("trx_rows_locked"), QStringLiteral("BLOCKING_THREAD")});
    const int cMod = findColumn(cols, QStringList{
        QStringLiteral("trx_rows_modified"), QStringLiteral("ROWS_MODIFIED")});
    const int cQuery = findColumn(cols, QStringList{
        QStringLiteral("trx_query"), QStringLiteral("SQL"), QStringLiteral("waiting_query")});

    QVector<DistMysqlDbaTransEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaTransEntry entry;
        entry.trxId = stringCell(row, cTrxId);
        entry.state = stringCell(row, cState);
        entry.started = stringCell(row, cStarted);
        entry.waitingOn = stringCell(row, cWait);
        entry.threadId = int64Cell(row, cThread, 0);
        entry.rowsLocked = int64Cell(row, cLocked, 0);
        entry.rowsModified = int64Cell(row, cMod, 0);
        entry.query = stringCell(row, cQuery);
        out.append(entry);
    }
    return out;
}

QVector<DistMysqlDbaSlowSqlEntry> DistMysqlDbaParseSlowSql(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cId = findColumn(cols, QStringList{
        QStringLiteral("TRACE_ID"), QStringLiteral("JOB_ID"), QStringLiteral("ID"), QStringLiteral("id")});
    const int cUser = findColumn(cols, QStringList{
        QStringLiteral("USER"), QStringLiteral("HOST"), QStringLiteral("user")});
    const int cDb = findColumn(cols, QStringList{
        QStringLiteral("DB"), QStringLiteral("SCHEMA"), QStringLiteral("db"), QStringLiteral("OBJECT_SCHEMA")});
    const int cElapsedMs = findColumn(cols, QStringList{
        QStringLiteral("RESPONSE_TIME"), QStringLiteral("EXECUTE_TIME"), QStringLiteral("DURATION_MS")});
    const int cElapsedSec = findColumn(cols, QStringList{QStringLiteral("TIME"), QStringLiteral("time")});
    const int cRows = findColumn(cols, QStringList{
        QStringLiteral("AFFECT_ROW"), QStringLiteral("ROWS"), QStringLiteral("PROGRESS")});
    const int cStart = findColumn(cols, QStringList{
        QStringLiteral("START_TIME"), QStringLiteral("STATE"), QStringLiteral("state")});
    const int cSql = findColumn(cols, QStringList{
        QStringLiteral("SQL"), QStringLiteral("INFO"), QStringLiteral("info"), QStringLiteral("DDL_STMT")});

    QVector<DistMysqlDbaSlowSqlEntry> out;
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        DistMysqlDbaSlowSqlEntry entry;
        entry.id = stringCell(row, cId);
        entry.user = stringCell(row, cUser);
        entry.db = stringCell(row, cDb);
        if (cElapsedMs >= 0)
            entry.elapsedMs = doubleCell(row, cElapsedMs);
        else if (cElapsedSec >= 0)
            entry.elapsedMs = doubleCell(row, cElapsedSec) * 1000.0;
        entry.rowsOrAffected = int64Cell(row, cRows, 0);
        entry.startTime = stringCell(row, cStart);
        entry.sqlText = stringCell(row, cSql);
        out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. DDL Governance, Parameters & Redacted Backup Wizard
// ---------------------------------------------------------------------------

QString DistMysqlDbaBuildRebalanceSql(DistMysqlDbaEngine engine,
                                      const QString &target,
                                      bool isTable) {
    if (engine != DistMysqlDbaEngine::PolarDbX) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不支持 REBALANCE 语句，仅 PolarDB-X 支持"))
                .arg(DistMysqlDbaEngineDisplayName(engine))
                .toStdString());
    }
    const QString quoted = DistMysqlDbaQuoteIdentifier(
        target, isTable ? trText(QStringLiteral("表名")) : trText(QStringLiteral("数据库名")));
    return isTable ? QStringLiteral("REBALANCE TABLE %1;").arg(quoted)
                   : QStringLiteral("REBALANCE DATABASE %1;").arg(quoted);
}

QString DistMysqlDbaBuildMoveDatabaseSql(const QString &dbName,
                                         const QString &storageInstId) {
    const QString quotedDb = DistMysqlDbaQuoteIdentifier(dbName, trText(QStringLiteral("数据库名")));
    const QString trimmedInst = storageInstId.trimmed();
    if (trimmedInst.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("目标存储节点 ID 不能为空")).toStdString());
    }
    const QString quotedInst = DistMysqlDbaQuoteLiteral(trimmedInst, trText(QStringLiteral("目标存储节点 ID")));
    return QStringLiteral("MOVE DATABASE %1 TO %2;").arg(quotedDb, quotedInst);
}

QString DistMysqlDbaBuildSplitPartitionSql(const QString &tableName,
                                           const QString &partitionName,
                                           const QString &splitSpec) {
    const QString quotedTbl = DistMysqlDbaQuoteIdentifier(tableName, trText(QStringLiteral("表名")));
    const QString quotedPart = DistMysqlDbaQuoteIdentifier(partitionName, trText(QStringLiteral("分区名")));
    const QString trimmedSpec = splitSpec.trimmed();
    if (trimmedSpec.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("拆分定义不能为空")).toStdString());
    }
    if (containsControlChars(trimmedSpec, false) || hasUnquotedSemicolon(trimmedSpec)) {
        throw std::runtime_error(
            trText(QStringLiteral("拆分定义包含非法字符或多余分号")).toStdString());
    }
    return QStringLiteral("ALTER TABLE %1 SPLIT PARTITION %2 INTO (%3);")
        .arg(quotedTbl, quotedPart, trimmedSpec);
}

QString DistMysqlDbaBuildGtidCheckSql(DistMysqlDbaEngine engine) {
    if (engine == DistMysqlDbaEngine::PolarDbX) {
        return QStringLiteral(
            "SHOW GLOBAL VARIABLES WHERE Variable_name IN "
            "('gtid_mode', 'enforce_gtid_consistency', 'log_bin', 'binlog_format');");
    }
    return QStringLiteral(
        "SELECT @@global.gtid_mode AS gtid_mode, "
        "@@global.enforce_gtid_consistency AS enforce_gtid_consistency, "
        "@@global.gtid_executed AS gtid_executed, "
        "@@global.gtid_purged AS gtid_purged, "
        "@@global.read_only AS read_only;");
}

QString DistMysqlDbaBuildParametersSql(DistMysqlDbaEngine engine, const QString &pattern) {
    const QString trimmed = pattern.trimmed();
    if (!trimmed.isEmpty()) {
        QString likePat = trimmed;
        if (!likePat.contains(QLatin1Char('%')) && !likePat.contains(QLatin1Char('_')))
            likePat = QLatin1Char('%') + likePat + QLatin1Char('%');
        return QStringLiteral("SHOW GLOBAL VARIABLES LIKE %1;")
            .arg(DistMysqlDbaQuoteLiteral(likePat, trText(QStringLiteral("参数匹配"))));
    }
    if (engine == DistMysqlDbaEngine::PolarDbX) {
        return QStringLiteral(
            "SHOW GLOBAL VARIABLES WHERE Variable_name IN ("
            "'ENABLE_AUTO_SAVEPOINT', 'PURE_ASYNC_DDL_MODE', 'MAX_ALLOWED_PACKET', "
            "'INNODB_LOCK_WAIT_TIMEOUT', 'LONG_QUERY_TIME', 'SLOW_QUERY_LOG', "
            "'GTID_MODE', 'ENFORCE_GTID_CONSISTENCY');");
    }
    return QStringLiteral(
        "SHOW GLOBAL VARIABLES WHERE Variable_name IN ("
        "'innodb_lock_wait_timeout', 'long_query_time', 'slow_query_log', "
        "'max_connections', 'gtid_mode', 'enforce_gtid_consistency', "
        "'rpl_semi_sync_master_enabled', 'rpl_semi_sync_master_timeout', "
        "'read_only', 'super_read_only');");
}

QString DistMysqlDbaBuildSetParameterSql(const QString &paramName,
                                         const QString &paramValue,
                                         bool isGlobal) {
    static const QRegularExpression kParamNameRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    const QString name = paramName.trimmed();
    if (!kParamNameRe.match(name).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("参数名格式非法：%1")).arg(name).toStdString());
    }
    const QString val = paramValue.trimmed();
    if (val.isEmpty() || containsControlChars(val, false) || hasUnquotedSemicolon(val)) {
        throw std::runtime_error(
            trText(QStringLiteral("参数值不能为空或包含非法字符")).toStdString());
    }
    static const QRegularExpression kBareScalarRe(QStringLiteral("^(?:-?\\d+(?:\\.\\d+)?|ON|OFF|TRUE|FALSE)$"),
                                                  QRegularExpression::CaseInsensitiveOption);
    const QString formattedVal = kBareScalarRe.match(val).hasMatch()
                                     ? val
                                     : DistMysqlDbaQuoteLiteral(val, trText(QStringLiteral("参数值")));
    return isGlobal ? QStringLiteral("SET GLOBAL %1 = %2;").arg(name, formattedVal)
                    : QStringLiteral("SET SESSION %1 = %2;").arg(name, formattedVal);
}

QString DistMysqlDbaBuildBackupCommand(const DistMysqlDbaBackupOptions &options) {
    const QString host = options.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : options.host.trimmed();
    const QString user = options.user.trimmed().isEmpty() ? QStringLiteral("dba_backup") : options.user.trimmed();
    const int port = (options.port > 0 && options.port <= 65535) ? options.port : 3306;
    const int threads = clampLimit(options.threads, 1, 64);

    ensureSafeCliField(host, trText(QStringLiteral("主机地址")), true);
    ensureSafeCliField(user, trText(QStringLiteral("用户名")), true);
    if (!options.database.trimmed().isEmpty())
        ensureSafeCliField(options.database.trimmed(), trText(QStringLiteral("数据库名")), false);
    if (!options.outputPath.trimmed().isEmpty())
        ensureSafeCliField(options.outputPath.trimmed(), trText(QStringLiteral("输出路径")), false);

    QStringList parts;
    switch (options.tool) {
    case DistMysqlDbaBackupTool::Mysqldump: {
        parts.append(QStringLiteral("mysqldump"));
        parts.append(QStringLiteral("-h %1").arg(shellQuote(host)));
        parts.append(QStringLiteral("-P %1").arg(port));
        parts.append(QStringLiteral("-u %1").arg(shellQuote(user)));
        if (!options.passwordless)
            parts.append(QStringLiteral("--password=<PASSWORD>"));
        if (options.singleTransaction)
            parts.append(QStringLiteral("--single-transaction"));
        if (options.gtidPurgedOff)
            parts.append(QStringLiteral("--set-gtid-purged=OFF"));
        parts.append(QStringLiteral("--routines --triggers --events"));
        if (!options.database.trimmed().isEmpty())
            parts.append(QStringLiteral("--databases %1").arg(shellQuote(options.database.trimmed())));
        else
            parts.append(QStringLiteral("--all-databases"));
        const QString outFile = options.outputPath.trimmed().isEmpty()
                                    ? QStringLiteral("backup.sql")
                                    : options.outputPath.trimmed();
        parts.append(options.compress ? QStringLiteral("--compress") : QString());
        parts.append(QStringLiteral("--result-file=%1").arg(shellQuote(outFile)));
        break;
    }
    case DistMysqlDbaBackupTool::Mydumper: {
        parts.append(QStringLiteral("mydumper"));
        parts.append(QStringLiteral("-h %1").arg(shellQuote(host)));
        parts.append(QStringLiteral("-P %1").arg(port));
        parts.append(QStringLiteral("-u %1").arg(shellQuote(user)));
        if (!options.passwordless)
            parts.append(QStringLiteral("--password=<PASSWORD>"));
        parts.append(QStringLiteral("-t %1").arg(threads));
        if (!options.database.trimmed().isEmpty())
            parts.append(QStringLiteral("-B %1").arg(shellQuote(options.database.trimmed())));
        if (options.compress)
            parts.append(QStringLiteral("--compress"));
        const QString outDir = options.outputPath.trimmed().isEmpty()
                                   ? QStringLiteral("./mydumper_out")
                                   : options.outputPath.trimmed();
        parts.append(QStringLiteral("-o %1").arg(shellQuote(outDir)));
        break;
    }
    case DistMysqlDbaBackupTool::Xtrabackup: {
        parts.append(QStringLiteral("xtrabackup --backup"));
        parts.append(QStringLiteral("--host=%1").arg(shellQuote(host)));
        parts.append(QStringLiteral("--port=%1").arg(port));
        parts.append(QStringLiteral("--user=%1").arg(shellQuote(user)));
        if (!options.passwordless)
            parts.append(QStringLiteral("--password=<PASSWORD>"));
        parts.append(QStringLiteral("--parallel=%1").arg(threads));
        if (options.compress)
            parts.append(QStringLiteral("--compress"));
        const QString outDir = options.outputPath.trimmed().isEmpty()
                                   ? QStringLiteral("./xb_backup")
                                   : options.outputPath.trimmed();
        parts.append(QStringLiteral("--target-dir=%1").arg(shellQuote(outDir)));
        break;
    }
    }

    QStringList nonEmpty;
    for (int i = 0; i < int(parts.size()); ++i) {
        if (!parts.at(i).isEmpty())
            nonEmpty.append(parts.at(i));
    }
    return DistMysqlDbaRedactCli(nonEmpty.join(QLatin1Char(' ')));
}

QVector<DistMysqlDbaParamEntry> DistMysqlDbaParseParameters(const QueryResult &result) {
    const QStringList &cols = result.columns;
    const int cName = findColumn(cols, QStringList{
        QStringLiteral("Variable_name"), QStringLiteral("NAME"), QStringLiteral("PARAM")});
    const int cVal = findColumn(cols, QStringList{
        QStringLiteral("Value"), QStringLiteral("VALUE")});

    QVector<DistMysqlDbaParamEntry> out;
    if (cName >= 0 && cVal >= 0) {
        out.reserve(int(result.rows.size()));
        for (int r = 0; r < int(result.rows.size()); ++r) {
            const auto &row = result.rows.at(r);
            DistMysqlDbaParamEntry entry;
            entry.name = stringCell(row, cName);
            entry.value = stringCell(row, cVal);
            out.append(entry);
        }
        return out;
    }
    // Pivot single-row SELECT results (e.g. GTID check) into name/value entries.
    if (!result.rows.isEmpty()) {
        const auto &row = result.rows.at(0);
        out.reserve(int(cols.size()));
        for (int c = 0; c < int(cols.size()); ++c) {
            DistMysqlDbaParamEntry entry;
            entry.name = cols.at(c);
            entry.value = stringCell(row, c);
            out.append(entry);
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

QueryResult DistMysqlDbaExecuteSql(const ConnectionProfile &profile,
                                   const QString &sql,
                                   const Cancellation &cancel,
                                   QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

QVector<DistMysqlDbaNodeEntry> DistMysqlDbaFetchClusterNodes(const ConnectionProfile &profile,
                                                             const Cancellation &cancel,
                                                             QString *errorOut) {
    const DistMysqlDbaEngine engine = DistMysqlDbaEngineFor(profile.driver);
    const QueryResult res = runBoundedQuery(
        profile, DistMysqlDbaBuildClusterNodesSql(engine), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseClusterNodes(res, engine);
}

QVector<DistMysqlDbaTopologyEntry> DistMysqlDbaFetchTopology(const ConnectionProfile &profile,
                                                             const QString &tableName,
                                                             const Cancellation &cancel,
                                                             QString *errorOut) {
    QString sql;
    try {
        sql = DistMysqlDbaBuildTopologySql(DistMysqlDbaEngineFor(profile.driver), tableName);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseTopology(res);
}

QVector<DistMysqlDbaReplStatusEntry> DistMysqlDbaFetchReplicationStatus(
    const ConnectionProfile &profile,
    const Cancellation &cancel,
    QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile,
        DistMysqlDbaBuildReplicationStatusSql(DistMysqlDbaEngineFor(profile.driver)),
        cancel,
        defaultDbaLimits(),
        errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseReplicationStatus(res);
}

QVector<DistMysqlDbaShardEntry> DistMysqlDbaFetchShards(const ConnectionProfile &profile,
                                                        const QString &tableName,
                                                        const Cancellation &cancel,
                                                        QString *errorOut) {
    QString sql;
    try {
        sql = DistMysqlDbaBuildTableRulesSql(DistMysqlDbaEngineFor(profile.driver), tableName);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseShards(res);
}

QVector<DistMysqlDbaTableStatusEntry> DistMysqlDbaFetchTableStatus(
    const ConnectionProfile &profile,
    const QString &pattern,
    int limit,
    const Cancellation &cancel,
    QString *errorOut) {
    QString sql;
    try {
        sql = DistMysqlDbaBuildTableStatusSql(pattern, limit);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseTableStatus(res);
}

QVector<DistMysqlDbaSessionEntry> DistMysqlDbaFetchSessions(const ConnectionProfile &profile,
                                                            bool full,
                                                            const Cancellation &cancel,
                                                            QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile,
        DistMysqlDbaBuildSessionsSql(DistMysqlDbaEngineFor(profile.driver), full),
        cancel,
        defaultDbaLimits(),
        errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseSessions(res);
}

QVector<DistMysqlDbaTransEntry> DistMysqlDbaFetchTransactions(const ConnectionProfile &profile,
                                                              int limit,
                                                              const Cancellation &cancel,
                                                              QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile,
        DistMysqlDbaBuildTransactionsSql(DistMysqlDbaEngineFor(profile.driver), limit),
        cancel,
        defaultDbaLimits(),
        errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseTransactions(res);
}

QVector<DistMysqlDbaSlowSqlEntry> DistMysqlDbaFetchSlowSql(const ConnectionProfile &profile,
                                                           bool physical,
                                                           int limit,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile,
        DistMysqlDbaBuildSlowSqlSql(DistMysqlDbaEngineFor(profile.driver), physical, limit),
        cancel,
        defaultDbaLimits(),
        errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseSlowSql(res);
}

QVector<DistMysqlDbaParamEntry> DistMysqlDbaFetchParameters(const ConnectionProfile &profile,
                                                            const QString &pattern,
                                                            const Cancellation &cancel,
                                                            QString *errorOut) {
    QString sql;
    try {
        sql = DistMysqlDbaBuildParametersSql(DistMysqlDbaEngineFor(profile.driver), pattern);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
    const QueryResult res = runBoundedQuery(profile, sql, cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return DistMysqlDbaParseParameters(res);
}

} // namespace quesail
