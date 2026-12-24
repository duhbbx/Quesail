// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct MariaDbGaleraStatus {
    bool enabled = false;
    QString clusterName;
    int clusterSize = 0;
    QString clusterStatus;
    QString localState;
    QString localStateComment;
    bool ready = false;
    bool connected = false;
    double flowControlPaused = 0.0;
    QString incomingAddresses;
    qint64 certDepsDistance = 0;
    QString providerVersion;
};

struct MariaDbReplicaChannel {
    QString connectionName;
    QString masterHost;
    int masterPort = 0;
    QString slaveIoRunning;
    QString slaveSqlRunning;
    QString secondsBehindMaster;
    QString gtidIoPos;
    QString lastError;
};

struct MariaDbTemporalTableInfo {
    QString schema;
    QString tableName;
    QString engine;
    qint64 tableRows = 0;
    qint64 dataBytes = 0;
    qint64 indexBytes = 0;
    QString createOptions;
};

enum class MariaDbTimeTravelMode {
    AsOf,
    Between,
    FromTo,
    All
};

struct MariaDbEnginePluginInfo {
    QString name;
    QString status;
    QString type;
    QString version;
    QString comment;
};

struct MariaDbStorageEngineReport {
    QString serverVersion;
    QVector<MariaDbEnginePluginInfo> engines;
    QVector<MariaDbEnginePluginInfo> activePlugins;
    qint64 ariaPagecacheReads = 0;
    qint64 ariaPagecacheReadRequests = 0;
    double ariaHitRatio = -1.0;
    qint64 innodbBufferPoolReads = 0;
    qint64 innodbBufferPoolReadRequests = 0;
    double innodbHitRatio = -1.0;
    int threadpoolThreads = 0;
    int threadpoolIdleThreads = 0;
};

enum class MariaDbEitsMaintenanceOp {
    AnalyzePersistentAll,
    AnalyzeTable,
    OptimizeTable,
    CheckTable,
    RepairTable,
    FlushTables
};

struct MariaDbEitsStats {
    QString useStatTables;
    bool tableStatsAccessible = false;
    qint64 tableStatsCount = 0;
    qint64 columnStatsCount = 0;
    qint64 indexStatsCount = 0;
    QString note;
};

struct MariaDbRoleMapping {
    QString host;
    QString user;
    QString role;
    bool adminOption = false;
};

struct MariaDbPackageSummary {
    QString schema;
    QString name;
    QString type;
    QString sqlMode;
};

struct MariaDbSqlModeInfo {
    QString sqlMode;
    bool oracleModeActive = false;
    bool ansiQuotesActive = false;
    bool strictTransTablesActive = false;
    QVector<MariaDbRoleMapping> roleMappings;
    QVector<MariaDbPackageSummary> packages;
    QString note;
};

// Pure helpers (unit-testable offline)
QString mariaDbQuoteIdent(const QString &identifier);
QString mariaDbEscapeStringLiteral(const QString &value);

MariaDbGaleraStatus parseMariaDbGaleraStatus(const QHash<QString, QString> &statusVars);
MariaDbReplicaChannel parseMariaDbReplicaRow(const QStringList &columns,
                                             const QVector<QVariant> &row);

QString buildMariaDbTimeTravelQuerySql(const QString &schema,
                                       const QString &tableName,
                                       MariaDbTimeTravelMode mode,
                                       const QString &tsFrom = {},
                                       const QString &tsTo = {});
QString buildMariaDbEnableSystemVersioningSql(const QString &schema,
                                              const QString &tableName);
QString buildMariaDbDeleteHistorySql(const QString &schema,
                                     const QString &tableName,
                                     const QString &beforeTimestamp = {});
QString buildMariaDbMaintenanceSql(MariaDbEitsMaintenanceOp op,
                                   const QString &schema,
                                   const QString &tableName);
QString buildMariaDbShowExplainSql(qint64 threadId);
QString buildMariaDbReplicationChannelsSql(bool modernReplicaKeyword = false);

// Live operations (must run off GUI thread)
QVector<MariaDbTemporalTableInfo> listMariaDbTemporalTables(
    const ConnectionProfile &profile,
    const QString &schemaFilter,
    const Cancellation &cancel = cancellation());

QString executeMariaDbSqlAction(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel = cancellation());

MariaDbGaleraStatus readMariaDbGaleraStatus(const ConnectionProfile &profile,
                                            const Cancellation &cancel = cancellation());

QVector<MariaDbReplicaChannel> readMariaDbReplicaChannels(
    const ConnectionProfile &profile,
    const Cancellation &cancel = cancellation());

MariaDbStorageEngineReport readMariaDbStorageEngineReport(
    const ConnectionProfile &profile,
    const Cancellation &cancel = cancellation());

MariaDbEitsStats readMariaDbEitsStats(const ConnectionProfile &profile,
                                      const Cancellation &cancel = cancellation());

QString runMariaDbTableMaintenance(const ConnectionProfile &profile,
                                   MariaDbEitsMaintenanceOp op,
                                   const QString &schema,
                                   const QString &tableName,
                                   const Cancellation &cancel = cancellation());

MariaDbSqlModeInfo readMariaDbSqlModeAndRoles(const ConnectionProfile &profile,
                                              const QString &schemaFilter,
                                              const Cancellation &cancel = cancellation());

QString runMariaDbShowExplainForThread(const ConnectionProfile &profile,
                                       qint64 threadId,
                                       const Cancellation &cancel = cancellation());

QString runMariaDbAnalyzeJson(const ConnectionProfile &profile,
                              const QString &database,
                              const QString &sql,
                              const Cancellation &cancel = cancellation());

} // namespace quesail
