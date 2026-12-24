// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. External Resources (S3 / HDFS)
// ---------------------------------------------------------------------------

struct DorisResourceInfo {
    QString name;
    QString type;
    QString item;
    QString value;
};

struct DorisS3ResourceSpec {
    QString name;
    QString endpoint;
    QString region;
    QString bucket;
    QString rootPath;
    QString accessKey;
    QString secretKey;
    bool usePathStyle = false;
    int maxConnections = 50;
    int requestTimeoutMs = 3000;
};

QString buildDorisShowResourcesSql();
QVector<DorisResourceInfo> parseDorisResources(const QueryResult &result);

QString buildDorisCreateS3ResourceSql(const DorisS3ResourceSpec &spec,
                                      bool redactSecrets = true);
QString buildDorisDropResourceSql(const QString &name);

// ---------------------------------------------------------------------------
// 2. Cold/Hot Storage Policies
// ---------------------------------------------------------------------------

struct DorisStoragePolicyInfo {
    QString policyName;
    QString id;
    QString version;
    QString type;
    QString storageResource;
    QString cooldownDatetime;
    QString cooldownTtl;
    QString properties;
};

struct DorisStoragePolicySpec {
    QString name;
    QString storageResource;
    qint64 cooldownTtlSec = 0;
    QString cooldownDatetime;
};

QString buildDorisShowStoragePoliciesSql();
QVector<DorisStoragePolicyInfo> parseDorisStoragePolicies(const QueryResult &result);

QString buildDorisCreateStoragePolicySql(const DorisStoragePolicySpec &spec);
QString buildDorisAlterTableStoragePolicySql(const QString &dbName,
                                             const QString &tableName,
                                             const QString &policyName);
QString buildDorisDropStoragePolicySql(const QString &name);

// ---------------------------------------------------------------------------
// 3. Doris 3.0 Storage Vaults
// ---------------------------------------------------------------------------

struct DorisStorageVaultInfo {
    QString name;
    QString id;
    QString properties;
    bool isDefault = false;
};

struct DorisStorageVaultSpec {
    QString name;
    QString type = QStringLiteral("S3");
    QString endpoint;
    QString region;
    QString bucket;
    QString prefix;
    QString accessKey;
    QString secretKey;
    bool usePathStyle = false;
    QString fsName;
    QString hadoopUser;
};

QString buildDorisShowStorageVaultsSql();
QVector<DorisStorageVaultInfo> parseDorisStorageVaults(const QueryResult &result);

QString buildDorisCreateStorageVaultSql(const DorisStorageVaultSpec &spec,
                                        bool redactSecrets = true);
QString buildDorisSetDefaultStorageVaultSql(const QString &name);

// ---------------------------------------------------------------------------
// 4. Compute Groups (Doris 3.0 Decoupled Storage-Compute)
// ---------------------------------------------------------------------------

struct DorisComputeGroupInfo {
    QString name;
    QString type;
    QString backends;
    QString state;
    QString properties;
};

QString buildDorisShowComputeGroupsSql();
QVector<DorisComputeGroupInfo> parseDorisComputeGroups(const QueryResult &result);

} // namespace quesail
