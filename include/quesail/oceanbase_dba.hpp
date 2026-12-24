// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QMap>
#include <QString>
#include <QVector>

namespace quesail {

enum class OceanBaseMode {
    MySql,
    Oracle
};

enum class OceanBaseFreezeAction {
    MajorFreeze,
    MinorFreeze,
    ClearRootTables,
    MajorFreezeTenant,
    MinorFreezeTenant
};

// ---------------------------------------------------------------------------
// 1. Tenants & Resource Units
// ---------------------------------------------------------------------------

struct OceanBaseTenantEntry {
    qint64 tenantId = 0;
    QString tenantName;
    QString tenantType;
    QString compatibilityMode;
    QString status;
    QString primaryZone;
    QString locality;
};

struct OceanBaseResourcePoolEntry {
    qint64 resourcePoolId = 0;
    QString name;
    qint64 unitConfigId = 0;
    int unitCount = 0;
    QString zoneList;
    qint64 tenantId = 0;
    QString replicaType;
};

struct OceanBaseUnitConfigEntry {
    qint64 unitConfigId = 0;
    QString name;
    double maxCpu = 0.0;
    double minCpu = 0.0;
    qint64 memorySizeBytes = 0;
    qint64 logDiskSizeBytes = 0;
    qint64 maxIops = 0;
    qint64 minIops = 0;
};

struct OceanBaseUnitEntry {
    qint64 unitId = 0;
    qint64 resourcePoolId = 0;
    QString zone;
    QString svrIp;
    int svrPort = 0;
    QString status;
    QString migrateFromSvrIp;
    QString manualMigrationFlag;
};

// ---------------------------------------------------------------------------
// 2. Major Compaction & Minor Freeze
// ---------------------------------------------------------------------------

struct OceanBaseCompactionEntry {
    QString frozenScn;
    QString globalBroadcastScn;
    QString status;
    QString startTime;
    QString lastFinishTime;
    QString error;
};

struct OceanBaseCompactionProgressEntry {
    QString svrIp;
    int svrPort = 0;
    qint64 tenantId = 0;
    qint64 lsId = 0;
    QString type;
    QString compactionScn;
    QString status;
    qint64 totalTabletCount = 0;
    qint64 unfinishedTabletCount = 0;
    QString progress;
    QString startTime;
};

// ---------------------------------------------------------------------------
// 3. Partitions & Leader Distribution
// ---------------------------------------------------------------------------

struct OceanBaseTableLocationEntry {
    QString databaseName;
    QString tableName;
    QString tableType;
    QString partitionName;
    QString role;
    QString svrIp;
    int svrPort = 0;
    QString zone;
    qint64 lsId = 0;
    qint64 dataSizeBytes = 0;
    qint64 requiredSizeBytes = 0;
};

struct OceanBaseLocationSummary {
    int totalReplicas = 0;
    int leaderCount = 0;
    int followerCount = 0;
    qint64 totalDataBytes = 0;
    qint64 totalRequiredBytes = 0;
    QMap<QString, int> leadersByZone;
    QMap<QString, int> leadersByServer;
};

// ---------------------------------------------------------------------------
// 4. SQL Audit & Slow Queries
// ---------------------------------------------------------------------------

struct OceanBaseSqlAuditFilter {
    int limit = 50;
    QString sortBy = QStringLiteral("elapsed");
    double minElapsedMs = 0.0;
    bool excludeInnerSql = true;
    bool onlyErrors = false;
    QString userFilter;
    QString dbFilter;
};

struct OceanBaseSqlAuditEntry {
    qint64 tenantId = 0;
    QString userName;
    QString dbName;
    QString querySql;
    double elapsedMs = 0.0;
    double executeMs = 0.0;
    double queueMs = 0.0;
    double getPlanMs = 0.0;
    qint64 affectedRows = 0;
    qint64 returnRows = 0;
    int retCode = 0;
    bool isInnerSql = false;
    QString traceId;
    QString svrIp;
    int svrPort = 0;
};

// ---------------------------------------------------------------------------
// Mode & View Qualification Helpers
// ---------------------------------------------------------------------------

OceanBaseMode oceanBaseModeFor(DatabaseKind kind);
QString oceanBaseModeDisplayName(OceanBaseMode mode);
QString oceanBaseViewPrefix(OceanBaseMode mode);
QString qualifyOceanBaseView(const QString &viewName, OceanBaseMode mode);

// ---------------------------------------------------------------------------
// SQL Builders (Pure, validated, password-free)
// ---------------------------------------------------------------------------

QString buildOceanBaseTenantsSql(OceanBaseMode mode);
QString buildOceanBaseResourcePoolsSql(OceanBaseMode mode);
QString buildOceanBaseUnitConfigsSql(OceanBaseMode mode);
QString buildOceanBaseUnitsSql(OceanBaseMode mode);

QString buildOceanBaseMajorCompactionSql(OceanBaseMode mode);
QString buildOceanBaseCompactionProgressSql(OceanBaseMode mode,
                                            const QString &tenantId = {},
                                            int limit = 100);
QString buildOceanBaseFreezeSql(OceanBaseFreezeAction action,
                                const QString &tenantName = {});

QString buildOceanBaseTableLocationsSql(OceanBaseMode mode,
                                        const QString &databaseName = {},
                                        const QString &tableName = {},
                                        int limit = 200);

QString buildOceanBaseSqlAuditSql(OceanBaseMode mode,
                                  const OceanBaseSqlAuditFilter &filter = {});
QString buildOceanBasePlanCacheStatSql(OceanBaseMode mode,
                                       int limit = 50,
                                       const QString &tenantId = {});

// ---------------------------------------------------------------------------
// Result Parsers & Summaries
// ---------------------------------------------------------------------------

QVector<OceanBaseTenantEntry> parseOceanBaseTenants(const QueryResult &result);
QVector<OceanBaseResourcePoolEntry> parseOceanBaseResourcePools(const QueryResult &result);
QVector<OceanBaseUnitConfigEntry> parseOceanBaseUnitConfigs(const QueryResult &result);
QVector<OceanBaseUnitEntry> parseOceanBaseUnits(const QueryResult &result);

QVector<OceanBaseCompactionEntry> parseOceanBaseCompaction(const QueryResult &result);
QVector<OceanBaseCompactionProgressEntry> parseOceanBaseCompactionProgress(const QueryResult &result);

QVector<OceanBaseTableLocationEntry> parseOceanBaseTableLocations(const QueryResult &result);
OceanBaseLocationSummary summarizeOceanBaseTableLocations(
    const QVector<OceanBaseTableLocationEntry> &entries);

QVector<OceanBaseSqlAuditEntry> parseOceanBaseSqlAudit(const QueryResult &result);

// ---------------------------------------------------------------------------
// Bounded Live Fetch Helpers
// ---------------------------------------------------------------------------

QVector<OceanBaseTenantEntry> fetchOceanBaseTenants(const ConnectionProfile &profile,
                                                    const Cancellation &cancel = {});
QVector<OceanBaseResourcePoolEntry> fetchOceanBaseResourcePools(const ConnectionProfile &profile,
                                                                const Cancellation &cancel = {});
QVector<OceanBaseUnitConfigEntry> fetchOceanBaseUnitConfigs(const ConnectionProfile &profile,
                                                            const Cancellation &cancel = {});
QVector<OceanBaseUnitEntry> fetchOceanBaseUnits(const ConnectionProfile &profile,
                                                const Cancellation &cancel = {});

QVector<OceanBaseCompactionEntry> fetchOceanBaseCompaction(const ConnectionProfile &profile,
                                                           const Cancellation &cancel = {});
QVector<OceanBaseCompactionProgressEntry> fetchOceanBaseCompactionProgress(
    const ConnectionProfile &profile,
    const QString &tenantId = {},
    int limit = 100,
    const Cancellation &cancel = {});

QVector<OceanBaseTableLocationEntry> fetchOceanBaseTableLocations(
    const ConnectionProfile &profile,
    const QString &databaseName = {},
    const QString &tableName = {},
    int limit = 200,
    const Cancellation &cancel = {});

QVector<OceanBaseSqlAuditEntry> fetchOceanBaseSqlAudit(
    const ConnectionProfile &profile,
    const OceanBaseSqlAuditFilter &filter = {},
    const Cancellation &cancel = {});

QueryResult executeOceanBaseDbaSql(const ConnectionProfile &profile,
                                   const QString &sql,
                                   const Cancellation &cancel = {});

} // namespace quesail
