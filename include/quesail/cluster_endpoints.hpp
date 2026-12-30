// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

namespace quesail {

class Database;
struct ConnectionProfile;

struct ClusterEndpoint {
    QString host;
    int port = 0;
};

struct PostgresLibpqMultiHost {
    QString hostsCsv;
    QString portsCsv;
    bool isMultiHost = false;
};

struct SqlServerHaOptions {
    bool multiSubnetFailover = false;
    QString applicationIntent; // "ReadOnly", "ReadWrite", or empty
};

enum class ClusterRoutingMode {
    Auto,
    PrimaryOnly,
    PreferReplica,
    ReplicaOnly,
};

struct MongoClusterOptions {
    QString replicaSet;
    QString readPreference;
};

// Default TCP/HTTP port for well-known engines when a cluster endpoint omits ":port".
int defaultClusterPortFor(DatabaseKind kind);

// Parses single or comma-separated endpoints ("h1,h2:5433,[::1]:5432") with validation and deduplication.
QVector<ClusterEndpoint> parseClusterEndpoints(const QString &rawHost, int defaultPort);

// Formats endpoints as normalized comma-separated "h1:p1,h2:p2" (IPv6 bracketed).
QString formatClusterEndpointsCsv(const QString &rawHost, int defaultPort);

// PostgreSQL / libpq multi-host decomposition ("host=h1,h2", "port=p1,p2").
PostgresLibpqMultiHost resolvePostgresLibpqMultiHost(const ConnectionProfile &p);
QStringList postgresClusterExtraOptionKeys();

// Dameng DM8 single- or multi-host JDBC URL builder ("jdbc:dm://h1:5236,h2:5236").
QString buildDamengJdbcUrl(const ConnectionProfile &p);

// Oracle RAC / Data Guard connect descriptor builder (backward-compatible for single host).
QString buildOracleClusterConnectDescriptor(const ConnectionProfile &p);

// SQL Server Always On AG HA options helpers.
SqlServerHaOptions parseSqlServerHaOptions(const QString &extraOptions);
QString buildSqlServerOdbcHaSuffix(const ConnectionProfile &p);
void applySqlServerHaJdbcProperties(QMap<QString, QString> &props, const ConnectionProfile &p);

// MySQL / MariaDB / Distributed SQL / ClickHouse routing & seed expansion.
ClusterRoutingMode parseClusterRoutingMode(const QString &extraOptions);
bool isClientSideClusterExtraOptionKey(const QString &key);
QString stripClientSideClusterOptions(const QString &extraOptions);
QVector<ConnectionProfile> expandSeedProfiles(const ConnectionProfile &p, int defaultPort);

// Detects primary-to-standby demotion / read-only failover errors across PG, MySQL, Oracle, Dameng, and SQL Server.
bool isClusterReadOnlyDemotionError(const QString &errorMessage);

// Opens a connection across comma-separated seed endpoints with optional read/write role filtering.
std::unique_ptr<Database> openWithClusterSeedFailover(
    const ConnectionProfile &base,
    int defaultPort,
    bool checkMySqlReadOnlyRole,
    const std::function<std::unique_ptr<Database>(const ConnectionProfile &)> &opener);

// MongoDB / DocumentDB multi-host URI builder with replicaSet & readPreference.
MongoClusterOptions parseMongoClusterOptions(const QString &extraOptions);
QString buildMongoClusterUriString(const ConnectionProfile &p);

} // namespace quesail
