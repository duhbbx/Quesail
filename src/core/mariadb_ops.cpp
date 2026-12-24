// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_ops.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QJsonDocument>
#include <QtGlobal>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

QueryLimits opsLimits(int maxRows = 2000) {
    return QueryLimits{maxRows, 8LL * 1024 * 1024, 1024 * 1024};
}

void throwIfCancelled(const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
}

int columnIndexCI(const QStringList &columns, const QString &name) {
    for (int i = 0; i < int(columns.size()); ++i) {
        if (columns.at(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

QString lookupCI(const QHash<QString, QString> &map, const QString &key) {
    auto exact = map.constFind(key);
    if (exact != map.constEnd())
        return exact.value();
    for (auto it = map.constBegin(); it != map.constEnd(); ++it) {
        if (it.key().compare(key, Qt::CaseInsensitive) == 0)
            return it.value();
    }
    return {};
}

qint64 parseLongLongOrZero(const QString &raw) {
    bool ok = false;
    const qint64 v = raw.trimmed().toLongLong(&ok);
    return ok ? v : 0;
}

double parseDoubleOrZero(const QString &raw) {
    bool ok = false;
    const double v = raw.trimmed().toDouble(&ok);
    return (ok && std::isfinite(v)) ? v : 0.0;
}

QString qualifyMariaDbTable(const QString &schema, const QString &tableName) {
    const QString t = tableName.trimmed();
    if (t.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("请指定 MariaDB 表名")).toStdString());
    const QString s = schema.trimmed();
    if (s.isEmpty())
        return mariaDbQuoteIdent(t);
    return mariaDbQuoteIdent(s) + QLatin1Char('.') + mariaDbQuoteIdent(t);
}

QString formatQueryResultTable(const QueryResult &res) {
    if (res.columns.isEmpty() && res.rows.isEmpty())
        return quesail::trText(QStringLiteral("（无返回行）"));
    QStringList lines;
    lines << res.columns.join(QStringLiteral(" | "));
    for (const auto &row : res.rows) {
        QStringList cells;
        for (int i = 0; i < int(row.size()); ++i)
            cells << (row.at(i).isNull() ? QStringLiteral("NULL") : row.at(i).toString());
        lines << cells.join(QStringLiteral(" | "));
    }
    return lines.join(QLatin1Char('\n'));
}

bool containsModeToken(const QString &sqlMode, const QString &token) {
    const QStringList parts = sqlMode.split(QLatin1Char(','), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (part.trimmed().compare(token, Qt::CaseInsensitive) == 0)
            return true;
    }
    return false;
}

} // namespace

QString mariaDbQuoteIdent(const QString &identifier) {
    QString out = identifier.trimmed();
    out.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QLatin1Char('`') + out + QLatin1Char('`');
}

QString mariaDbEscapeStringLiteral(const QString &value) {
    QString out;
    out.reserve(int(value.size()) + 8);
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar ch = value.at(i);
        if (ch == QChar::Null)
            continue;
        if (ch == QLatin1Char('\\'))
            out += QStringLiteral("\\\\");
        else if (ch == QLatin1Char('\''))
            out += QStringLiteral("''");
        else
            out += ch;
    }
    return out;
}

MariaDbGaleraStatus parseMariaDbGaleraStatus(const QHash<QString, QString> &statusVars) {
    MariaDbGaleraStatus out;
    const QString wsrepOn = lookupCI(statusVars, QStringLiteral("wsrep_on")).trimmed().toUpper();
    out.clusterName = lookupCI(statusVars, QStringLiteral("wsrep_cluster_name")).trimmed();
    out.clusterSize = int(parseLongLongOrZero(lookupCI(statusVars, QStringLiteral("wsrep_cluster_size"))));
    out.clusterStatus = lookupCI(statusVars, QStringLiteral("wsrep_cluster_status")).trimmed();
    out.localState = lookupCI(statusVars, QStringLiteral("wsrep_local_state")).trimmed();
    out.localStateComment = lookupCI(statusVars, QStringLiteral("wsrep_local_state_comment")).trimmed();
    out.ready = lookupCI(statusVars, QStringLiteral("wsrep_ready")).trimmed().compare(QLatin1String("ON"), Qt::CaseInsensitive) == 0;
    out.connected = lookupCI(statusVars, QStringLiteral("wsrep_connected")).trimmed().compare(QLatin1String("ON"), Qt::CaseInsensitive) == 0;
    out.flowControlPaused = parseDoubleOrZero(lookupCI(statusVars, QStringLiteral("wsrep_flow_control_paused")));
    out.incomingAddresses = lookupCI(statusVars, QStringLiteral("wsrep_incoming_addresses")).trimmed();
    out.certDepsDistance = parseLongLongOrZero(lookupCI(statusVars, QStringLiteral("wsrep_cert_deps_distance")));
    out.providerVersion = lookupCI(statusVars, QStringLiteral("wsrep_provider_version")).trimmed();
    out.enabled = (wsrepOn == QLatin1String("ON")) || out.clusterSize > 0 || !out.clusterName.isEmpty();
    return out;
}

MariaDbReplicaChannel parseMariaDbReplicaRow(const QStringList &columns,
                                             const QVector<QVariant> &row) {
    auto cell = [&](const QStringList &candidates) -> QString {
        for (const QString &name : candidates) {
            const int idx = columnIndexCI(columns, name);
            if (idx >= 0 && idx < int(row.size()) && !row.at(idx).isNull())
                return row.at(idx).toString().trimmed();
        }
        return {};
    };
    MariaDbReplicaChannel ch;
    ch.connectionName = cell(QStringList{QStringLiteral("Connection_name")});
    ch.masterHost = cell(QStringList{QStringLiteral("Master_Host"), QStringLiteral("Source_Host")});
    ch.masterPort = int(parseLongLongOrZero(cell(QStringList{QStringLiteral("Master_Port"), QStringLiteral("Source_Port")})));
    ch.slaveIoRunning = cell(QStringList{QStringLiteral("Slave_IO_Running"), QStringLiteral("Replica_IO_Running")});
    ch.slaveSqlRunning = cell(QStringList{QStringLiteral("Slave_SQL_Running"), QStringLiteral("Replica_SQL_Running")});
    ch.secondsBehindMaster = cell(QStringList{QStringLiteral("Seconds_Behind_Master"), QStringLiteral("Seconds_Behind_Source")});
    ch.gtidIoPos = cell(QStringList{QStringLiteral("Gtid_IO_Pos"), QStringLiteral("Executed_Gtid_Set")});
    const QString ioErr = cell(QStringList{QStringLiteral("Last_IO_Error")});
    const QString sqlErr = cell(QStringList{QStringLiteral("Last_SQL_Error")});
    const QString lastErr = cell(QStringList{QStringLiteral("Last_Error")});
    QStringList errs;
    if (!ioErr.isEmpty()) errs << (QStringLiteral("IO: ") + ioErr);
    if (!sqlErr.isEmpty()) errs << (QStringLiteral("SQL: ") + sqlErr);
    if (errs.isEmpty() && !lastErr.isEmpty()) errs << lastErr;
    ch.lastError = errs.join(QStringLiteral(" | "));
    return ch;
}

QString buildMariaDbTimeTravelQuerySql(const QString &schema,
                                       const QString &tableName,
                                       MariaDbTimeTravelMode mode,
                                       const QString &tsFrom,
                                       const QString &tsTo) {
    const QString qTable = qualifyMariaDbTable(schema, tableName);
    switch (mode) {
    case MariaDbTimeTravelMode::AsOf: {
        const QString from = mariaDbEscapeStringLiteral(tsFrom.trimmed());
        if (from.isEmpty())
            throw std::invalid_argument(quesail::trText(QStringLiteral("AS OF 时间旅行查询需要填写时间戳")).toStdString());
        return QStringLiteral("SELECT * FROM %1 FOR SYSTEM_TIME AS OF TIMESTAMP '%2';").arg(qTable, from);
    }
    case MariaDbTimeTravelMode::Between: {
        const QString from = mariaDbEscapeStringLiteral(tsFrom.trimmed());
        const QString to = mariaDbEscapeStringLiteral(tsTo.trimmed());
        if (from.isEmpty() || to.isEmpty())
            throw std::invalid_argument(quesail::trText(QStringLiteral("BETWEEN 时间旅行查询需要填写起止时间戳")).toStdString());
        return QStringLiteral("SELECT * FROM %1 FOR SYSTEM_TIME BETWEEN TIMESTAMP '%2' AND TIMESTAMP '%3';")
            .arg(qTable, from, to);
    }
    case MariaDbTimeTravelMode::FromTo: {
        const QString from = mariaDbEscapeStringLiteral(tsFrom.trimmed());
        const QString to = mariaDbEscapeStringLiteral(tsTo.trimmed());
        if (from.isEmpty() || to.isEmpty())
            throw std::invalid_argument(quesail::trText(QStringLiteral("FROM ... TO 时间旅行查询需要填写起止时间戳")).toStdString());
        return QStringLiteral("SELECT * FROM %1 FOR SYSTEM_TIME FROM TIMESTAMP '%2' TO TIMESTAMP '%3';")
            .arg(qTable, from, to);
    }
    case MariaDbTimeTravelMode::All:
        return QStringLiteral("SELECT * FROM %1 FOR SYSTEM_TIME ALL;").arg(qTable);
    }
    return {};
}

QString buildMariaDbEnableSystemVersioningSql(const QString &schema,
                                              const QString &tableName) {
    return QStringLiteral("ALTER TABLE %1 ADD SYSTEM VERSIONING;")
        .arg(qualifyMariaDbTable(schema, tableName));
}

QString buildMariaDbDeleteHistorySql(const QString &schema,
                                     const QString &tableName,
                                     const QString &beforeTimestamp) {
    const QString qTable = qualifyMariaDbTable(schema, tableName);
    const QString ts = mariaDbEscapeStringLiteral(beforeTimestamp.trimmed());
    if (ts.isEmpty())
        return QStringLiteral("DELETE HISTORY FROM %1;").arg(qTable);
    return QStringLiteral("DELETE HISTORY FROM %1 BEFORE SYSTEM_TIME TIMESTAMP '%2';").arg(qTable, ts);
}

QString buildMariaDbMaintenanceSql(MariaDbEitsMaintenanceOp op,
                                   const QString &schema,
                                   const QString &tableName) {
    if (op == MariaDbEitsMaintenanceOp::FlushTables)
        return QStringLiteral("FLUSH TABLES;");
    const QString qTable = qualifyMariaDbTable(schema, tableName);
    switch (op) {
    case MariaDbEitsMaintenanceOp::AnalyzePersistentAll:
        return QStringLiteral("ANALYZE TABLE %1 PERSISTENT FOR ALL;").arg(qTable);
    case MariaDbEitsMaintenanceOp::AnalyzeTable:
        return QStringLiteral("ANALYZE TABLE %1;").arg(qTable);
    case MariaDbEitsMaintenanceOp::OptimizeTable:
        return QStringLiteral("OPTIMIZE TABLE %1;").arg(qTable);
    case MariaDbEitsMaintenanceOp::CheckTable:
        return QStringLiteral("CHECK TABLE %1;").arg(qTable);
    case MariaDbEitsMaintenanceOp::RepairTable:
        return QStringLiteral("REPAIR TABLE %1;").arg(qTable);
    case MariaDbEitsMaintenanceOp::FlushTables:
        return QStringLiteral("FLUSH TABLES;");
    }
    return {};
}

QString buildMariaDbShowExplainSql(qint64 threadId) {
    if (threadId <= 0)
        throw std::invalid_argument(quesail::trText(QStringLiteral("线程 ID 必须为正整数")).toStdString());
    return QStringLiteral("SHOW EXPLAIN FOR %1;").arg(threadId);
}

QString buildMariaDbReplicationChannelsSql(bool modernReplicaKeyword) {
    return modernReplicaKeyword
        ? QStringLiteral("SHOW ALL REPLICAS STATUS")
        : QStringLiteral("SHOW ALL SLAVES STATUS");
}

QVector<MariaDbTemporalTableInfo> listMariaDbTemporalTables(
    const ConnectionProfile &profile,
    const QString &schemaFilter,
    const Cancellation &cancel) {
    throwIfCancelled(cancel);
    auto db = connectDatabase(profile);
    QString sql = QStringLiteral(
        "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_ROWS, DATA_LENGTH, INDEX_LENGTH, CREATE_OPTIONS "
        "FROM information_schema.TABLES WHERE TABLE_TYPE = 'SYSTEM VERSIONED'");
    const QString cleanSchema = schemaFilter.trimmed();
    if (!cleanSchema.isEmpty()) {
        sql += QStringLiteral(" AND TABLE_SCHEMA = '%1'").arg(mariaDbEscapeStringLiteral(cleanSchema));
    } else {
        sql += QStringLiteral(" AND TABLE_SCHEMA NOT IN ('information_schema', 'mysql', 'performance_schema', 'sys')");
    }
    sql += QStringLiteral(" ORDER BY TABLE_SCHEMA, TABLE_NAME");
    const QueryResult res = db->execute(sql, opsLimits(5000), cancel);
    if (res.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());

    QVector<MariaDbTemporalTableInfo> out;
    out.reserve(int(res.rows.size()));
    for (const auto &row : res.rows) {
        MariaDbTemporalTableInfo info;
        info.schema = row.value(0).toString();
        info.tableName = row.value(1).toString();
        info.engine = row.value(2).toString();
        info.tableRows = parseLongLongOrZero(row.value(3).toString());
        info.dataBytes = parseLongLongOrZero(row.value(4).toString());
        info.indexBytes = parseLongLongOrZero(row.value(5).toString());
        info.createOptions = row.value(6).toString();
        out.append(info);
    }
    return out;
}

QString executeMariaDbSqlAction(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel) {
    throwIfCancelled(cancel);
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("SQL 语句不能为空")).toStdString());
    auto db = connectDatabase(profile);
    const QueryResult res = db->execute(trimmed, opsLimits(2000), cancel);
    if (res.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    return formatQueryResultTable(res);
}

MariaDbGaleraStatus readMariaDbGaleraStatus(const ConnectionProfile &profile,
                                            const Cancellation &cancel) {
    throwIfCancelled(cancel);
    auto db = connectDatabase(profile);
    const QueryResult res = db->execute(QStringLiteral("SHOW GLOBAL STATUS LIKE 'wsrep_%'"), opsLimits(512), cancel);
    if (res.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    QHash<QString, QString> vars;
    for (const auto &row : res.rows) {
        if (int(row.size()) >= 2)
            vars.insert(row.at(0).toString(), row.at(1).toString());
    }
    return parseMariaDbGaleraStatus(vars);
}

QVector<MariaDbReplicaChannel> readMariaDbReplicaChannels(
    const ConnectionProfile &profile,
    const Cancellation &cancel) {
    throwIfCancelled(cancel);
    auto db = connectDatabase(profile);
    const QStringList candidates = QStringList{
        buildMariaDbReplicationChannelsSql(true),
        buildMariaDbReplicationChannelsSql(false),
        QStringLiteral("SHOW REPLICA STATUS"),
        QStringLiteral("SHOW SLAVE STATUS")
    };
    QString lastErr;
    for (const QString &sql : candidates) {
        throwIfCancelled(cancel);
        const QueryResult res = db->execute(sql, opsLimits(256), cancel);
        if (res.cancelled)
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
        if (res.error.isEmpty()) {
            QVector<MariaDbReplicaChannel> channels;
            for (const auto &row : res.rows)
                channels.append(parseMariaDbReplicaRow(res.columns, row));
            return channels;
        }
        lastErr = res.error;
    }
    throw std::runtime_error(lastErr.toStdString());
}

MariaDbStorageEngineReport readMariaDbStorageEngineReport(
    const ConnectionProfile &profile,
    const Cancellation &cancel) {
    throwIfCancelled(cancel);
    auto db = connectDatabase(profile);
    MariaDbStorageEngineReport report;
    report.serverVersion = db->serverVersion();

    const QueryResult engRes = db->execute(QStringLiteral("SHOW ENGINES"), opsLimits(256), cancel);
    if (engRes.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (engRes.error.isEmpty()) {
        for (const auto &row : engRes.rows) {
            MariaDbEnginePluginInfo info;
            info.name = row.value(0).toString();
            info.status = row.value(1).toString();
            info.comment = row.value(2).toString();
            report.engines.append(info);
        }
    }

    const QueryResult plugRes = db->execute(
        QStringLiteral("SELECT PLUGIN_NAME, PLUGIN_STATUS, PLUGIN_TYPE, PLUGIN_VERSION, PLUGIN_DESCRIPTION "
                       "FROM information_schema.PLUGINS WHERE PLUGIN_STATUS = 'ACTIVE' ORDER BY PLUGIN_TYPE, PLUGIN_NAME"),
        opsLimits(512), cancel);
    if (!plugRes.cancelled && plugRes.error.isEmpty()) {
        for (const auto &row : plugRes.rows) {
            MariaDbEnginePluginInfo info;
            info.name = row.value(0).toString();
            info.status = row.value(1).toString();
            info.type = row.value(2).toString();
            info.version = row.value(3).toString();
            info.comment = row.value(4).toString();
            report.activePlugins.append(info);
        }
    }

    const QueryResult statRes = db->execute(
        QStringLiteral("SHOW GLOBAL STATUS WHERE Variable_name IN ("
                       "'Aria_pagecache_reads','Aria_pagecache_read_requests',"
                       "'Innodb_buffer_pool_reads','Innodb_buffer_pool_read_requests',"
                       "'Threadpool_threads','Threadpool_idle_threads')"),
        opsLimits(64), cancel);
    if (!statRes.cancelled && statRes.error.isEmpty()) {
        QHash<QString, QString> vars;
        for (const auto &row : statRes.rows) {
            if (int(row.size()) >= 2)
                vars.insert(row.at(0).toString(), row.at(1).toString());
        }
        report.ariaPagecacheReads = parseLongLongOrZero(lookupCI(vars, QStringLiteral("Aria_pagecache_reads")));
        report.ariaPagecacheReadRequests = parseLongLongOrZero(lookupCI(vars, QStringLiteral("Aria_pagecache_read_requests")));
        if (report.ariaPagecacheReadRequests > 0) {
            report.ariaHitRatio = qBound(0.0,
                (1.0 - static_cast<double>(report.ariaPagecacheReads) / static_cast<double>(report.ariaPagecacheReadRequests)) * 100.0,
                100.0);
        }
        report.innodbBufferPoolReads = parseLongLongOrZero(lookupCI(vars, QStringLiteral("Innodb_buffer_pool_reads")));
        report.innodbBufferPoolReadRequests = parseLongLongOrZero(lookupCI(vars, QStringLiteral("Innodb_buffer_pool_read_requests")));
        if (report.innodbBufferPoolReadRequests > 0) {
            report.innodbHitRatio = qBound(0.0,
                (1.0 - static_cast<double>(report.innodbBufferPoolReads) / static_cast<double>(report.innodbBufferPoolReadRequests)) * 100.0,
                100.0);
        }
        report.threadpoolThreads = int(parseLongLongOrZero(lookupCI(vars, QStringLiteral("Threadpool_threads"))));
        report.threadpoolIdleThreads = int(parseLongLongOrZero(lookupCI(vars, QStringLiteral("Threadpool_idle_threads"))));
    }
    return report;
}

MariaDbEitsStats readMariaDbEitsStats(const ConnectionProfile &profile,
                                      const Cancellation &cancel) {
    throwIfCancelled(cancel);
    auto db = connectDatabase(profile);
    MariaDbEitsStats stats;
    const QueryResult modeRes = db->execute(QStringLiteral("SELECT @@GLOBAL.use_stat_tables"), opsLimits(4), cancel);
    if (!modeRes.cancelled && modeRes.error.isEmpty() && !modeRes.rows.isEmpty())
        stats.useStatTables = modeRes.rows.at(0).value(0).toString();
    const QueryResult cntRes = db->execute(
        QStringLiteral("SELECT "
                       "(SELECT COUNT(*) FROM mysql.table_stats), "
                       "(SELECT COUNT(*) FROM mysql.column_stats), "
                       "(SELECT COUNT(*) FROM mysql.index_stats)"),
        opsLimits(4), cancel);
    if (!cntRes.cancelled && cntRes.error.isEmpty() && !cntRes.rows.isEmpty() && int(cntRes.rows.at(0).size()) >= 3) {
        stats.tableStatsAccessible = true;
        stats.tableStatsCount = parseLongLongOrZero(cntRes.rows.at(0).value(0).toString());
        stats.columnStatsCount = parseLongLongOrZero(cntRes.rows.at(0).value(1).toString());
        stats.indexStatsCount = parseLongLongOrZero(cntRes.rows.at(0).value(2).toString());
    } else if (!cntRes.error.isEmpty()) {
        stats.note = cntRes.error;
    }
    return stats;
}

QString runMariaDbTableMaintenance(const ConnectionProfile &profile,
                                   MariaDbEitsMaintenanceOp op,
                                   const QString &schema,
                                   const QString &tableName,
                                   const Cancellation &cancel) {
    const QString sql = buildMariaDbMaintenanceSql(op, schema, tableName);
    return executeMariaDbSqlAction(profile, sql, cancel);
}

MariaDbSqlModeInfo readMariaDbSqlModeAndRoles(const ConnectionProfile &profile,
                                              const QString &schemaFilter,
                                              const Cancellation &cancel) {
    throwIfCancelled(cancel);
    auto db = connectDatabase(profile);
    MariaDbSqlModeInfo info;
    const QueryResult modeRes = db->execute(QStringLiteral("SELECT @@SESSION.sql_mode"), opsLimits(4), cancel);
    if (modeRes.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (!modeRes.error.isEmpty())
        throw std::runtime_error(modeRes.error.toStdString());
    if (!modeRes.rows.isEmpty()) {
        info.sqlMode = modeRes.rows.at(0).value(0).toString();
        info.oracleModeActive = containsModeToken(info.sqlMode, QStringLiteral("ORACLE"));
        info.ansiQuotesActive = containsModeToken(info.sqlMode, QStringLiteral("ANSI_QUOTES"));
        info.strictTransTablesActive = containsModeToken(info.sqlMode, QStringLiteral("STRICT_TRANS_TABLES"));
    }

    QStringList notes;
    const QueryResult roleRes = db->execute(
        QStringLiteral("SELECT Host, User, Role, Admin_option FROM mysql.roles_mapping ORDER BY Role, User"),
        opsLimits(512), cancel);
    if (!roleRes.cancelled && roleRes.error.isEmpty()) {
        for (const auto &row : roleRes.rows) {
            MariaDbRoleMapping rm;
            rm.host = row.value(0).toString();
            rm.user = row.value(1).toString();
            rm.role = row.value(2).toString();
            rm.adminOption = row.value(3).toString().compare(QLatin1String("Y"), Qt::CaseInsensitive) == 0;
            info.roleMappings.append(rm);
        }
    } else {
        const QueryResult appRes = db->execute(
            QStringLiteral("SELECT GRANTEE, ROLE_NAME, IS_GRANTABLE FROM information_schema.APPLICABLE_ROLES"),
            opsLimits(512), cancel);
        if (!appRes.cancelled && appRes.error.isEmpty()) {
            for (const auto &row : appRes.rows) {
                MariaDbRoleMapping rm;
                rm.user = row.value(0).toString();
                rm.role = row.value(1).toString();
                rm.adminOption = row.value(2).toString().compare(QLatin1String("YES"), Qt::CaseInsensitive) == 0;
                info.roleMappings.append(rm);
            }
        } else if (!roleRes.error.isEmpty()) {
            notes << quesail::trText(QStringLiteral("角色映射查询受限：%1")).arg(roleRes.error);
        }
    }

    QString pkgSql = QStringLiteral(
        "SELECT ROUTINE_SCHEMA, ROUTINE_NAME, ROUTINE_TYPE, SQL_MODE "
        "FROM information_schema.ROUTINES WHERE ROUTINE_TYPE IN ('PACKAGE', 'PACKAGE BODY')");
    const QString cleanSchema = schemaFilter.trimmed();
    if (!cleanSchema.isEmpty())
        pkgSql += QStringLiteral(" AND ROUTINE_SCHEMA = '%1'").arg(mariaDbEscapeStringLiteral(cleanSchema));
    pkgSql += QStringLiteral(" ORDER BY ROUTINE_SCHEMA, ROUTINE_NAME, ROUTINE_TYPE");
    const QueryResult pkgRes = db->execute(pkgSql, opsLimits(512), cancel);
    if (!pkgRes.cancelled && pkgRes.error.isEmpty()) {
        for (const auto &row : pkgRes.rows) {
            MariaDbPackageSummary pkg;
            pkg.schema = row.value(0).toString();
            pkg.name = row.value(1).toString();
            pkg.type = row.value(2).toString();
            pkg.sqlMode = row.value(3).toString();
            info.packages.append(pkg);
        }
    } else if (!pkgRes.error.isEmpty()) {
        notes << quesail::trText(QStringLiteral("程序包查询受限：%1")).arg(pkgRes.error);
    }

    info.note = notes.join(QStringLiteral("\n"));
    return info;
}

QString runMariaDbShowExplainForThread(const ConnectionProfile &profile,
                                       qint64 threadId,
                                       const Cancellation &cancel) {
    return executeMariaDbSqlAction(profile, buildMariaDbShowExplainSql(threadId), cancel);
}

QString runMariaDbAnalyzeJson(const ConnectionProfile &profile,
                              const QString &database,
                              const QString &sql,
                              const Cancellation &cancel) {
    throwIfCancelled(cancel);
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("请输入要分析的单条 SQL 语句")).toStdString());
    const QByteArray utf8 = trimmed.toUtf8();
    const auto spans = sql::splitStatements(
        std::string_view(utf8.constData(), std::size_t(utf8.size())), sql::Dialect::MySQL);
    if (spans.size() != 1 || spans.front().compound)
        throw std::invalid_argument(quesail::trText(QStringLiteral("ANALYZE FORMAT=JSON 仅支持单条语句")).toStdString());

    ConnectionProfile workProfile = profile;
    if (!database.trimmed().isEmpty())
        workProfile.database = database.trimmed();
    auto db = connectDatabase(workProfile);
    struct RollbackGuard {
        Database *conn = nullptr;
        ~RollbackGuard() {
            if (conn) {
                try {
                    conn->transaction(TransactionAction::Rollback, cancellation());
                } catch (...) {
                }
            }
        }
    } guard;
    db->setAutoCommit(false);
    guard.conn = db.get();
    const QString cmd = QStringLiteral("ANALYZE FORMAT=JSON ") + trimmed;
    const QueryResult res = db->execute(cmd, opsLimits(16), cancel);
    if (res.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
    if (res.rows.isEmpty() || res.rows.at(0).isEmpty())
        return quesail::trText(QStringLiteral("（ANALYZE FORMAT=JSON 返回为空）"));
    const QByteArray raw = res.rows.at(0).value(0).toString().toUtf8();
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error == QJsonParseError::NoError && !doc.isNull())
        return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
    return QString::fromUtf8(raw);
}

} // namespace quesail
