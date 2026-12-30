// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/cluster_broadcast.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

enum class ClusterMonitorFamily {
    PostgresReplication,
    MySqlMgrGalera,
    OracleRacDg,
    DamengDwDsc,
    SqlServerAg,
    OceanBaseCluster,
    TidbCluster,
    DorisCluster,
    ClickHouseCluster,
    NewSqlCluster,
    YashanCluster,
    Db2Hadr,
    SapHanaReplication,
    TdengineCluster,
    TrinoCluster,
    RisingWaveCluster,
    RedisCluster,
};

struct ClusterMonitorKpi {
    QString title;
    QString value;
    QString subtext;
};

struct ClusterMonitorDetailTab {
    QString title;
    QStringList columns;
    QVector<QStringList> rows;
};

struct ClusterMonitorSnapshot {
    QString nodeRole;
    QString roleBadgeKind; // "success", "warning", "info", "default"
    QString clusterMode;
    QVector<ClusterMonitorKpi> kpis;
    QStringList topologyColumns;
    QVector<QStringList> topologyRows;
    QVector<ClusterMonitorDetailTab> detailTabs;
    QVector<ClusterMemberEndpoint> discoveredEndpoints;
    QStringList warnings;
    QString fatalError;
    bool cancelled = false;
};

std::optional<ClusterMonitorFamily> clusterMonitorFamilyFor(DatabaseKind kind);
QString buildClusterMonitorPreviewSql(ClusterMonitorFamily family, DatabaseKind kind);
QString buildClusterNodeOpsPreviewSql(ClusterMonitorFamily family, DatabaseKind kind, const QString &nodeEndpoint);

// Pure result parsers (unit-testable without live database).
ClusterMonitorSnapshot parsePostgresClusterSnapshot(const QueryResult &roleRes,
                                                    const QueryResult &replRes,
                                                    const QueryResult &walRecvRes = {},
                                                    const QueryResult &storageRes = {});
ClusterMonitorSnapshot parseMySqlClusterSnapshot(const QueryResult &identityRes,
                                                 const QueryResult &mgrMembersRes,
                                                 const QueryResult &mgrStatsRes,
                                                 const QueryResult &galeraRes,
                                                 const QueryResult &replicaRes);
ClusterMonitorSnapshot parseOracleClusterSnapshot(const QueryResult &instRes,
                                                  const QueryResult &dgStatsRes,
                                                  const QueryResult &osStatRes,
                                                  const QueryResult &archRes = {});
ClusterMonitorSnapshot parseDamengClusterSnapshot(const QueryResult &instRes,
                                                  const QueryResult &malRes,
                                                  const QueryResult &archRes,
                                                  const QueryResult &rlogRes = {});
ClusterMonitorSnapshot parseSqlServerAgSnapshot(const QueryResult &instRes,
                                                const QueryResult &replicasRes,
                                                const QueryResult &dbStatesRes,
                                                const QueryResult &listenersRes = {});
ClusterMonitorSnapshot parseRedisClusterNodesSnapshot(const QueryResult &infoReplRes,
                                                       const QueryResult &clusterNodesRes,
                                                       const QueryResult &infoMemRes = {});
ClusterMonitorSnapshot parseGenericTableClusterSnapshot(const QString &clusterMode,
                                                        const QString &defaultRole,
                                                        const QString &roleBadgeKind,
                                                        const QString &topoTitle,
                                                        const QueryResult &topoRes,
                                                        const QVector<QPair<QString, QueryResult>> &extras = {});

// Live fetcher (call off GUI thread).
ClusterMonitorSnapshot fetchClusterMonitorSnapshot(const ConnectionProfile &profile,
                                                   ClusterMonitorFamily family,
                                                   const Cancellation &cancel = cancellation());

} // namespace quesail
