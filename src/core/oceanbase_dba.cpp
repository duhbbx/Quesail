// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/oceanbase_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <stdexcept>

namespace quesail {
namespace {

constexpr QueryLimits kOceanBaseDbaLimits{500, 4 * 1024 * 1024, 32768, false};

bool hasUnsafeControlChar(const QString &value) {
    for (int i = 0; i < int(value.size()); ++i) {
        const ushort code = value.at(i).unicode();
        if (code < 0x20 || code == 0x7f)
            return true;
    }
    return false;
}

bool hasSqlInjectionToken(const QString &value) {
    return hasUnsafeControlChar(value) ||
           value.contains(QLatin1Char(';')) ||
           value.contains(QLatin1Char('\'')) ||
           value.contains(QLatin1Char('"')) ||
           value.contains(QLatin1Char('`')) ||
           value.contains(QStringLiteral("--")) ||
           value.contains(QStringLiteral("/*")) ||
           value.contains(QStringLiteral("*/"));
}

QString validateIdentifier(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不能为空")).arg(label).toStdString());
    }
    if (hasSqlInjectionToken(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法字符")).arg(label).toStdString());
    }
    static const QRegularExpression kIdentRx(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$]*$"));
    if (!kIdentRx.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 格式无效：%2")).arg(label, trimmed).toStdString());
    }
    return trimmed;
}

QString validateOptionalTenantId(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty())
        return {};
    bool ok = false;
    const qint64 id = trimmed.toLongLong(&ok);
    if (!ok || id < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("租户 ID 格式无效：%1")).arg(trimmed).toStdString());
    }
    return QString::number(id);
}

QString quoteSqlString(const QString &raw, OceanBaseMode mode, const QString &label) {
    if (hasUnsafeControlChar(raw)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法控制字符")).arg(label).toStdString());
    }
    QString escaped = raw;
    if (mode == OceanBaseMode::MySql) {
        escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    }
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString applyRowLimit(const QString &selectSql, OceanBaseMode mode, int limit) {
    const int safeLimit = qBound(1, limit, 500);
    if (mode == OceanBaseMode::Oracle) {
        return QStringLiteral("SELECT * FROM (%1) WHERE ROWNUM <= %2")
            .arg(selectSql)
            .arg(safeLimit);
    }
    return QStringLiteral("%1 LIMIT %2").arg(selectSql).arg(safeLimit);
}

QString validateViewName(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty() || hasSqlInjectionToken(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("系统视图名称无效：%1")).arg(raw).toStdString());
    }
    static const QRegularExpression kViewRx(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$]*$"));
    if (!kViewRx.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("系统视图名称格式无效：%1")).arg(trimmed).toStdString());
    }
    return trimmed;
}

QString resolveAuditOrderColumn(const QString &sortBy) {
    const QString key = sortBy.trimmed().toLower();
    if (key == QLatin1String("execute"))
        return QStringLiteral("EXECUTE_TIME");
    if (key == QLatin1String("queue"))
        return QStringLiteral("QUEUE_TIME");
    if (key == QLatin1String("get_plan"))
        return QStringLiteral("GET_PLAN_TIME");
    if (key == QLatin1String("return_rows"))
        return QStringLiteral("RETURN_ROWS");
    return QStringLiteral("ELAPSED_TIME");
}

QString cellText(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return 0;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    return static_cast<qint64>(v.toDouble());
}

int cellInt(const QVector<QVariant> &row, int index) {
    return static_cast<int>(cellInt64(row, index));
}

double cellDouble(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return 0.0;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    return v.toDouble();
}

bool cellBool(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return false;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return false;
    const QString s = v.toString().trimmed().toUpper();
    if (s == QLatin1String("1") || s == QLatin1String("TRUE") || s == QLatin1String("YES"))
        return true;
    if (s == QLatin1String("0") || s == QLatin1String("FALSE") || s == QLatin1String("NO"))
        return false;
    return v.toBool();
}

void ensureNotCancelled(const Cancellation &cancel) {
    if (cancel && cancel->load()) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
}

QueryResult runBoundedOceanBaseQuery(const ConnectionProfile &profile,
                                     const QString &sql,
                                     const Cancellation &cancel) {
    ensureNotCancelled(cancel);
    auto db = connectDatabase(profile);
    if (!db) {
        throw std::runtime_error(trText(QStringLiteral("无法建立 OceanBase 数据库连接")).toStdString());
    }
    const Cancellation token = cancel ? cancel : cancellation();
    ensureNotCancelled(token);
    QueryResult res = db->execute(sql, kOceanBaseDbaLimits, token);
    if (res.cancelled) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
    if (!res.error.isEmpty()) {
        throw std::runtime_error(res.error.toStdString());
    }
    return res;
}

} // namespace

// ---------------------------------------------------------------------------
// Mode & View Qualification Helpers
// ---------------------------------------------------------------------------

OceanBaseMode oceanBaseModeFor(DatabaseKind kind) {
    return kind == DatabaseKind::OceanBaseOracle ? OceanBaseMode::Oracle : OceanBaseMode::MySql;
}

QString oceanBaseModeDisplayName(OceanBaseMode mode) {
    return mode == OceanBaseMode::Oracle
               ? trText(QStringLiteral("Oracle 模式"))
               : trText(QStringLiteral("MySQL 模式"));
}

QString oceanBaseViewPrefix(OceanBaseMode mode) {
    return mode == OceanBaseMode::Oracle ? QStringLiteral("SYS") : QStringLiteral("oceanbase");
}

QString qualifyOceanBaseView(const QString &viewName, OceanBaseMode mode) {
    return QStringLiteral("%1.%2").arg(oceanBaseViewPrefix(mode), validateViewName(viewName));
}

// ---------------------------------------------------------------------------
// 1. Tenants & Resource Units SQL Builders
// ---------------------------------------------------------------------------

QString buildOceanBaseTenantsSql(OceanBaseMode mode) {
    return QStringLiteral(
               "SELECT TENANT_ID, TENANT_NAME, TENANT_TYPE, COMPATIBILITY_MODE, "
               "STATUS, PRIMARY_ZONE, LOCALITY "
               "FROM %1 ORDER BY TENANT_ID")
        .arg(qualifyOceanBaseView(QStringLiteral("DBA_OB_TENANTS"), mode));
}

QString buildOceanBaseResourcePoolsSql(OceanBaseMode mode) {
    return QStringLiteral(
               "SELECT RESOURCE_POOL_ID, NAME, UNIT_CONFIG_ID, UNIT_COUNT, "
               "ZONE_LIST, TENANT_ID, REPLICA_TYPE "
               "FROM %1 ORDER BY RESOURCE_POOL_ID")
        .arg(qualifyOceanBaseView(QStringLiteral("DBA_OB_RESOURCE_POOLS"), mode));
}

QString buildOceanBaseUnitConfigsSql(OceanBaseMode mode) {
    return QStringLiteral(
               "SELECT UNIT_CONFIG_ID, NAME, MAX_CPU, MIN_CPU, "
               "MEMORY_SIZE, LOG_DISK_SIZE, MAX_IOPS, MIN_IOPS "
               "FROM %1 ORDER BY UNIT_CONFIG_ID")
        .arg(qualifyOceanBaseView(QStringLiteral("DBA_OB_UNIT_CONFIGS"), mode));
}

QString buildOceanBaseUnitsSql(OceanBaseMode mode) {
    return QStringLiteral(
               "SELECT UNIT_ID, RESOURCE_POOL_ID, ZONE, SVR_IP, SVR_PORT, "
               "STATUS, MIGRATE_FROM_SVR_IP, MANUAL_MIGRATION_FLAG "
               "FROM %1 ORDER BY RESOURCE_POOL_ID, UNIT_ID")
        .arg(qualifyOceanBaseView(QStringLiteral("DBA_OB_UNITS"), mode));
}

// ---------------------------------------------------------------------------
// 2. Major Compaction & Minor Freeze SQL Builders
// ---------------------------------------------------------------------------

QString buildOceanBaseMajorCompactionSql(OceanBaseMode mode) {
    return QStringLiteral(
               "SELECT FROZEN_SCN, GLOBAL_BROADCAST_SCN, STATUS, "
               "START_TIME, LAST_FINISH_TIME, ERROR "
               "FROM %1")
        .arg(qualifyOceanBaseView(QStringLiteral("DBA_OB_MAJOR_COMPACTION"), mode));
}

QString buildOceanBaseCompactionProgressSql(OceanBaseMode mode,
                                            const QString &tenantId,
                                            int limit) {
    QString sql = QStringLiteral(
                      "SELECT SVR_IP, SVR_PORT, TENANT_ID, LS_ID, TYPE, COMPACTION_SCN, "
                      "STATUS, TOTAL_TABLET_COUNT, UNFINISHED_TABLET_COUNT, PROGRESS, START_TIME "
                      "FROM %1")
                      .arg(qualifyOceanBaseView(QStringLiteral("GV$OB_TABLET_COMPACTION_PROGRESS"), mode));
    const QString safeTenantId = validateOptionalTenantId(tenantId);
    if (!safeTenantId.isEmpty()) {
        sql += QStringLiteral(" WHERE TENANT_ID = %1").arg(safeTenantId);
    }
    sql += QStringLiteral(" ORDER BY TENANT_ID, SVR_IP, SVR_PORT, LS_ID");
    return applyRowLimit(sql, mode, limit);
}

QString buildOceanBaseFreezeSql(OceanBaseFreezeAction action, const QString &tenantName) {
    switch (action) {
    case OceanBaseFreezeAction::MajorFreeze:
        return QStringLiteral("ALTER SYSTEM MAJOR FREEZE");
    case OceanBaseFreezeAction::MinorFreeze:
        return QStringLiteral("ALTER SYSTEM MINOR FREEZE");
    case OceanBaseFreezeAction::ClearRootTables:
        return QStringLiteral("ALTER SYSTEM CLEAR ROOTTABLES");
    case OceanBaseFreezeAction::MajorFreezeTenant: {
        const QString safeTenant = validateIdentifier(tenantName, trText(QStringLiteral("租户名称")));
        return QStringLiteral("ALTER SYSTEM MAJOR FREEZE TENANT = %1").arg(safeTenant);
    }
    case OceanBaseFreezeAction::MinorFreezeTenant: {
        const QString safeTenant = validateIdentifier(tenantName, trText(QStringLiteral("租户名称")));
        return QStringLiteral("ALTER SYSTEM MINOR FREEZE TENANT = %1").arg(safeTenant);
    }
    }
    throw std::runtime_error(trText(QStringLiteral("不支持的合并或转储操作")).toStdString());
}

// ---------------------------------------------------------------------------
// 3. Partitions & Leader Distribution SQL Builders
// ---------------------------------------------------------------------------

QString buildOceanBaseTableLocationsSql(OceanBaseMode mode,
                                        const QString &databaseName,
                                        const QString &tableName,
                                        int limit) {
    QString sql = QStringLiteral(
                      "SELECT DATABASE_NAME, TABLE_NAME, TABLE_TYPE, PARTITION_NAME, "
                      "ROLE, SVR_IP, SVR_PORT, ZONE, LS_ID, DATA_SIZE, REQUIRED_SIZE "
                      "FROM %1")
                      .arg(qualifyOceanBaseView(QStringLiteral("DBA_OB_TABLE_LOCATIONS"), mode));
    QStringList clauses;
    const QString db = databaseName.trimmed();
    if (!db.isEmpty()) {
        const QString safeDb = validateIdentifier(db, trText(QStringLiteral("数据库/Schema 名称")));
        clauses.append(QStringLiteral("DATABASE_NAME = %1")
                           .arg(quoteSqlString(safeDb, mode, trText(QStringLiteral("数据库/Schema 名称")))));
    }
    const QString tbl = tableName.trimmed();
    if (!tbl.isEmpty()) {
        const QString safeTbl = validateIdentifier(tbl, trText(QStringLiteral("表名称")));
        clauses.append(QStringLiteral("TABLE_NAME = %1")
                           .arg(quoteSqlString(safeTbl, mode, trText(QStringLiteral("表名称")))));
    }
    if (!clauses.isEmpty()) {
        sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
    }
    sql += QStringLiteral(" ORDER BY DATABASE_NAME, TABLE_NAME, PARTITION_NAME, ROLE");
    return applyRowLimit(sql, mode, limit);
}

// ---------------------------------------------------------------------------
// 4. SQL Audit & Plan Cache SQL Builders
// ---------------------------------------------------------------------------

QString buildOceanBaseSqlAuditSql(OceanBaseMode mode, const OceanBaseSqlAuditFilter &filter) {
    const int safeLimit = qBound(1, filter.limit, 200);
    const QString orderCol = resolveAuditOrderColumn(filter.sortBy);

    QString sql = QStringLiteral(
                      "SELECT TENANT_ID, USER_NAME, DB_NAME, QUERY_SQL, "
                      "ELAPSED_TIME, EXECUTE_TIME, QUEUE_TIME, GET_PLAN_TIME, "
                      "AFFECTED_ROWS, RETURN_ROWS, RET_CODE, IS_INNER_SQL, "
                      "TRACE_ID, SVR_IP, SVR_PORT "
                      "FROM %1")
                      .arg(qualifyOceanBaseView(QStringLiteral("GV$OB_SQL_AUDIT"), mode));

    QStringList clauses;
    if (filter.excludeInnerSql) {
        clauses.append(QStringLiteral("IS_INNER_SQL = 0"));
    }
    if (filter.onlyErrors) {
        clauses.append(QStringLiteral("RET_CODE != 0"));
    }
    if (filter.minElapsedMs > 0.0) {
        const qint64 minMicros = static_cast<qint64>(filter.minElapsedMs * 1000.0);
        clauses.append(QStringLiteral("ELAPSED_TIME >= %1").arg(minMicros));
    }
    const QString user = filter.userFilter.trimmed();
    if (!user.isEmpty()) {
        const QString safeUser = validateIdentifier(user, trText(QStringLiteral("审计用户名")));
        clauses.append(QStringLiteral("USER_NAME = %1")
                           .arg(quoteSqlString(safeUser, mode, trText(QStringLiteral("审计用户名")))));
    }
    const QString db = filter.dbFilter.trimmed();
    if (!db.isEmpty()) {
        const QString safeDb = validateIdentifier(db, trText(QStringLiteral("审计数据库名")));
        clauses.append(QStringLiteral("DB_NAME = %1")
                           .arg(quoteSqlString(safeDb, mode, trText(QStringLiteral("审计数据库名")))));
    }

    if (!clauses.isEmpty()) {
        sql += QStringLiteral(" WHERE ") + clauses.join(QStringLiteral(" AND "));
    }
    sql += QStringLiteral(" ORDER BY %1 DESC").arg(orderCol);
    return applyRowLimit(sql, mode, safeLimit);
}

QString buildOceanBasePlanCacheStatSql(OceanBaseMode mode,
                                       int limit,
                                       const QString &tenantId) {
    QString sql = QStringLiteral("SELECT * FROM %1")
                      .arg(qualifyOceanBaseView(QStringLiteral("GV$OB_PLAN_CACHE_PLAN_STAT"), mode));
    const QString safeTenantId = validateOptionalTenantId(tenantId);
    if (!safeTenantId.isEmpty()) {
        sql += QStringLiteral(" WHERE TENANT_ID = %1").arg(safeTenantId);
    }
    return applyRowLimit(sql, mode, qBound(1, limit, 200));
}

// ---------------------------------------------------------------------------
// Result Parsers & Summaries
// ---------------------------------------------------------------------------

QVector<OceanBaseTenantEntry> parseOceanBaseTenants(const QueryResult &result) {
    QVector<OceanBaseTenantEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseTenantEntry e;
        e.tenantId = cellInt64(r, 0);
        e.tenantName = cellText(r, 1);
        e.tenantType = cellText(r, 2);
        e.compatibilityMode = cellText(r, 3);
        e.status = cellText(r, 4);
        e.primaryZone = cellText(r, 5);
        e.locality = cellText(r, 6);
        out.append(e);
    }
    return out;
}

QVector<OceanBaseResourcePoolEntry> parseOceanBaseResourcePools(const QueryResult &result) {
    QVector<OceanBaseResourcePoolEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseResourcePoolEntry e;
        e.resourcePoolId = cellInt64(r, 0);
        e.name = cellText(r, 1);
        e.unitConfigId = cellInt64(r, 2);
        e.unitCount = cellInt(r, 3);
        e.zoneList = cellText(r, 4);
        e.tenantId = cellInt64(r, 5);
        e.replicaType = cellText(r, 6);
        out.append(e);
    }
    return out;
}

QVector<OceanBaseUnitConfigEntry> parseOceanBaseUnitConfigs(const QueryResult &result) {
    QVector<OceanBaseUnitConfigEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseUnitConfigEntry e;
        e.unitConfigId = cellInt64(r, 0);
        e.name = cellText(r, 1);
        e.maxCpu = cellDouble(r, 2);
        e.minCpu = cellDouble(r, 3);
        e.memorySizeBytes = cellInt64(r, 4);
        e.logDiskSizeBytes = cellInt64(r, 5);
        e.maxIops = cellInt64(r, 6);
        e.minIops = cellInt64(r, 7);
        out.append(e);
    }
    return out;
}

QVector<OceanBaseUnitEntry> parseOceanBaseUnits(const QueryResult &result) {
    QVector<OceanBaseUnitEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseUnitEntry e;
        e.unitId = cellInt64(r, 0);
        e.resourcePoolId = cellInt64(r, 1);
        e.zone = cellText(r, 2);
        e.svrIp = cellText(r, 3);
        e.svrPort = cellInt(r, 4);
        e.status = cellText(r, 5);
        e.migrateFromSvrIp = cellText(r, 6);
        e.manualMigrationFlag = cellText(r, 7);
        out.append(e);
    }
    return out;
}

QVector<OceanBaseCompactionEntry> parseOceanBaseCompaction(const QueryResult &result) {
    QVector<OceanBaseCompactionEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseCompactionEntry e;
        e.frozenScn = cellText(r, 0);
        e.globalBroadcastScn = cellText(r, 1);
        e.status = cellText(r, 2);
        e.startTime = cellText(r, 3);
        e.lastFinishTime = cellText(r, 4);
        e.error = cellText(r, 5);
        out.append(e);
    }
    return out;
}

QVector<OceanBaseCompactionProgressEntry> parseOceanBaseCompactionProgress(
    const QueryResult &result) {
    QVector<OceanBaseCompactionProgressEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseCompactionProgressEntry e;
        e.svrIp = cellText(r, 0);
        e.svrPort = cellInt(r, 1);
        e.tenantId = cellInt64(r, 2);
        e.lsId = cellInt64(r, 3);
        e.type = cellText(r, 4);
        e.compactionScn = cellText(r, 5);
        e.status = cellText(r, 6);
        e.totalTabletCount = cellInt64(r, 7);
        e.unfinishedTabletCount = cellInt64(r, 8);
        e.progress = cellText(r, 9);
        e.startTime = cellText(r, 10);
        out.append(e);
    }
    return out;
}

QVector<OceanBaseTableLocationEntry> parseOceanBaseTableLocations(const QueryResult &result) {
    QVector<OceanBaseTableLocationEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseTableLocationEntry e;
        e.databaseName = cellText(r, 0);
        e.tableName = cellText(r, 1);
        e.tableType = cellText(r, 2);
        e.partitionName = cellText(r, 3);
        e.role = cellText(r, 4);
        e.svrIp = cellText(r, 5);
        e.svrPort = cellInt(r, 6);
        e.zone = cellText(r, 7);
        e.lsId = cellInt64(r, 8);
        e.dataSizeBytes = cellInt64(r, 9);
        e.requiredSizeBytes = cellInt64(r, 10);
        out.append(e);
    }
    return out;
}

OceanBaseLocationSummary summarizeOceanBaseTableLocations(
    const QVector<OceanBaseTableLocationEntry> &entries) {
    OceanBaseLocationSummary summary;
    summary.totalReplicas = int(entries.size());
    for (int i = 0; i < int(entries.size()); ++i) {
        const auto &e = entries.at(i);
        summary.totalDataBytes += e.dataSizeBytes;
        summary.totalRequiredBytes += e.requiredSizeBytes;
        if (e.role.compare(QStringLiteral("LEADER"), Qt::CaseInsensitive) == 0) {
            ++summary.leaderCount;
            if (!e.zone.isEmpty()) {
                summary.leadersByZone[e.zone] += 1;
            }
            if (!e.svrIp.isEmpty()) {
                const QString endpoint = e.svrPort > 0
                                             ? QStringLiteral("%1:%2").arg(e.svrIp).arg(e.svrPort)
                                             : e.svrIp;
                summary.leadersByServer[endpoint] += 1;
            }
        } else {
            ++summary.followerCount;
        }
    }
    return summary;
}

QVector<OceanBaseSqlAuditEntry> parseOceanBaseSqlAudit(const QueryResult &result) {
    QVector<OceanBaseSqlAuditEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        OceanBaseSqlAuditEntry e;
        e.tenantId = cellInt64(r, 0);
        e.userName = cellText(r, 1);
        e.dbName = cellText(r, 2);
        e.querySql = cellText(r, 3);
        e.elapsedMs = cellDouble(r, 4) / 1000.0;
        e.executeMs = cellDouble(r, 5) / 1000.0;
        e.queueMs = cellDouble(r, 6) / 1000.0;
        e.getPlanMs = cellDouble(r, 7) / 1000.0;
        e.affectedRows = cellInt64(r, 8);
        e.returnRows = cellInt64(r, 9);
        e.retCode = cellInt(r, 10);
        e.isInnerSql = cellBool(r, 11);
        e.traceId = cellText(r, 12);
        e.svrIp = cellText(r, 13);
        e.svrPort = cellInt(r, 14);
        out.append(e);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Bounded Live Fetch Helpers
// ---------------------------------------------------------------------------

QVector<OceanBaseTenantEntry> fetchOceanBaseTenants(const ConnectionProfile &profile,
                                                    const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseTenants(
        runBoundedOceanBaseQuery(profile, buildOceanBaseTenantsSql(mode), cancel));
}

QVector<OceanBaseResourcePoolEntry> fetchOceanBaseResourcePools(const ConnectionProfile &profile,
                                                                const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseResourcePools(
        runBoundedOceanBaseQuery(profile, buildOceanBaseResourcePoolsSql(mode), cancel));
}

QVector<OceanBaseUnitConfigEntry> fetchOceanBaseUnitConfigs(const ConnectionProfile &profile,
                                                            const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseUnitConfigs(
        runBoundedOceanBaseQuery(profile, buildOceanBaseUnitConfigsSql(mode), cancel));
}

QVector<OceanBaseUnitEntry> fetchOceanBaseUnits(const ConnectionProfile &profile,
                                                const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseUnits(
        runBoundedOceanBaseQuery(profile, buildOceanBaseUnitsSql(mode), cancel));
}

QVector<OceanBaseCompactionEntry> fetchOceanBaseCompaction(const ConnectionProfile &profile,
                                                           const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseCompaction(
        runBoundedOceanBaseQuery(profile, buildOceanBaseMajorCompactionSql(mode), cancel));
}

QVector<OceanBaseCompactionProgressEntry> fetchOceanBaseCompactionProgress(
    const ConnectionProfile &profile,
    const QString &tenantId,
    int limit,
    const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseCompactionProgress(runBoundedOceanBaseQuery(
        profile, buildOceanBaseCompactionProgressSql(mode, tenantId, limit), cancel));
}

QVector<OceanBaseTableLocationEntry> fetchOceanBaseTableLocations(
    const ConnectionProfile &profile,
    const QString &databaseName,
    const QString &tableName,
    int limit,
    const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseTableLocations(runBoundedOceanBaseQuery(
        profile, buildOceanBaseTableLocationsSql(mode, databaseName, tableName, limit), cancel));
}

QVector<OceanBaseSqlAuditEntry> fetchOceanBaseSqlAudit(
    const ConnectionProfile &profile,
    const OceanBaseSqlAuditFilter &filter,
    const Cancellation &cancel) {
    const OceanBaseMode mode = oceanBaseModeFor(profile.driver);
    return parseOceanBaseSqlAudit(
        runBoundedOceanBaseQuery(profile, buildOceanBaseSqlAuditSql(mode, filter), cancel));
}

QueryResult executeOceanBaseDbaSql(const ConnectionProfile &profile,
                                   const QString &sql,
                                   const Cancellation &cancel) {
    return runBoundedOceanBaseQuery(profile, sql, cancel);
}

} // namespace quesail
