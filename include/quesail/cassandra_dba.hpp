// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "database.hpp"
#include "database_types.hpp"
#include "types.hpp"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>

namespace quesail {

struct CassandraNodeTopologyEntry {
    QString address;
    QString dataCenter;
    QString rack;
    QString releaseVersion;
    QString schemaVersion;
    QString role; // "local" or "peer"
    int tokenCount = 0;
    QString sampleToken;
};

struct CassandraTopologyReport {
    QString clusterName;
    bool schemaConsistent = true;
    int distinctSchemaVersions = 0;
    QVector<CassandraNodeTopologyEntry> nodes;
    QStringList warnings;
    bool cancelled = false;
};

struct CassandraDiskUsageEntry {
    QString keyspace;
    QString table;
    QString mebibytes;
};

struct CassandraSstableTaskEntry {
    QString taskId;
    QString keyspace;
    QString table;
    QString kind;
    QString progress;
    QString total;
    QString unit;
};

struct CassandraThreadPoolEntry {
    QString name;
    qint64 active = 0;
    qint64 pending = 0;
    qint64 blocked = 0;
    qint64 completed = 0;
};

struct CassandraDiagnosticsReport {
    QVector<CassandraDiskUsageEntry> diskUsage;
    QVector<CassandraSstableTaskEntry> sstableTasks;
    QVector<CassandraThreadPoolEntry> threadPools;
    qint64 clientCount = 0;
    double readLatencyP99Ms = -1.0;
    double writeLatencyP99Ms = -1.0;
    qint64 tombstoneCount = 0;
    qint64 tombstoneMax = 0;
    QStringList warnings;
    bool cancelled = false;
};

struct CassandraRoleEntry {
    QString name;
    bool canLogin = false;
    bool isSuperuser = false;
    QStringList memberOf;
};

struct CassandraPermissionEntry {
    QString role;
    QString username;
    QString resource;
    QString permission;
};

struct CassandraUdtField {
    QString name;
    QString type;
};

struct CassandraUdtInfo {
    QString keyspace;
    QString name;
    QVector<CassandraUdtField> fields;
};

struct CassandraCellMetaEntry {
    QString column;
    QString ttlSeconds; // empty if null/no expiration
    QString writeTimeUs;
    QString writeTimeUtc;
};

// Pure validated SQL builders (never persist or embed plaintext passwords)
QString buildCassandraCreateRoleSql(const QString &role, bool canLogin, bool isSuperuser);
QString buildCassandraDropRoleSql(const QString &role);
QString buildCassandraGrantRevokeSql(bool grant, const QString &permission,
                                     const QString &scope, const QString &keyspace,
                                     const QString &table, const QString &role);
QString buildCassandraCreateTypeSql(const QString &keyspace, const QString &typeName,
                                    const QVector<CassandraUdtField> &fields);
QString buildCassandraAlterTypeAddFieldSql(const QString &keyspace, const QString &typeName,
                                           const QString &fieldName, const QString &fieldType);
QString buildCassandraAlterTypeRenameFieldSql(const QString &keyspace, const QString &typeName,
                                              const QString &oldField, const QString &newField);
QString buildCassandraDropTypeSql(const QString &keyspace, const QString &typeName);
QString buildCassandraDropObjectSql(const QString &kind, const QString &keyspace,
                                    const QString &name, const QString &tableName = {},
                                    const QStringList &argTypes = {});
QString buildCassandraCellMetadataSql(const QString &keyspace, const QString &table,
                                      const QStringList &pkColumns, const QVector<QVariant> &pkValues,
                                      const QStringList &targetColumns);
QVector<QPair<QString, QString>> orderCqlExportEntries(const QVector<QPair<QString, QString>> &typeAndSql);

// Live collectors with graceful degradation for older Cassandra / ScyllaDB
CassandraTopologyReport readCassandraTopology(Database &db, const Cancellation &cancel);
CassandraDiagnosticsReport readCassandraDiagnostics(Database &db, const Cancellation &cancel);
void readCassandraRolesAndPermissions(Database &db, const Cancellation &cancel,
                                      QVector<CassandraRoleEntry> &roles,
                                      QVector<CassandraPermissionEntry> &permissions,
                                      QStringList &warnings);
QVector<CassandraUdtInfo> readCassandraUdts(Database &db, const QString &keyspace,
                                            const Cancellation &cancel, QStringList &warnings);
QVector<CassandraCellMetaEntry> readCassandraRowCellMeta(Database &db,
                                                         const QString &keyspace,
                                                         const QString &table,
                                                         const QStringList &pkColumns,
                                                         const QVector<QVariant> &pkValues,
                                                         const QStringList &targetColumns,
                                                         const Cancellation &cancel,
                                                         QString &errorOut);
QString executeCassandraDbaSql(const ConnectionProfile &profile, const QString &sql,
                               const Cancellation &cancel);

} // namespace quesail
