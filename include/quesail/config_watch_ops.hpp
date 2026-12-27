// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"

#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Line-level diff & unified diff rendering
// ---------------------------------------------------------------------------

struct ConfigDiffLine {
    enum class Kind { Equal, Added, Removed };

    Kind kind = Kind::Equal;
    int oldLine = 0; // 1-based line number in old text, 0 if Added
    int newLine = 0; // 1-based line number in new text, 0 if Removed
    QString text;
};

QVector<ConfigDiffLine> computeConfigLineDiff(const QString &oldText,
                                              const QString &newText,
                                              int maxLines = 2000);

QString formatUnifiedConfigDiff(const QString &oldTitle,
                                const QString &oldText,
                                const QString &newTitle,
                                const QString &newText,
                                int contextLines = 3);

// ---------------------------------------------------------------------------
// Live Watch events
// ---------------------------------------------------------------------------

enum class ConfigWatchEventKind {
    Put,
    Delete,
    Expire,
    NodeCreated,
    NodeDataChanged,
    HealthChanged
};

QString configWatchEventKindKey(ConfigWatchEventKind kind);
QString configWatchEventKindLabel(ConfigWatchEventKind kind);

struct ConfigWatchEvent {
    QString timestamp;
    QString key;
    ConfigWatchEventKind eventKind = ConfigWatchEventKind::Put;
    QString oldValue;
    QString newValue;
    qint64 revision = 0;
    QString summary;
};

QVector<ConfigWatchEvent> parseConfigWatchEvents(DatabaseKind kind,
                                                 const QString &jsonOrText);

QString buildConfigWatchCommand(DatabaseKind kind,
                                const QString &prefixOrKey,
                                qint64 startRevision = 0,
                                const QString &namespaceId = {});

// ---------------------------------------------------------------------------
// Nacos / Apollo revision history & rollback
// ---------------------------------------------------------------------------

struct ConfigRevisionEntry {
    QString versionId;
    QString author;
    QString timestamp;
    QString summary;
    QString content;
};

QVector<ConfigRevisionEntry> parseConfigRevisionHistory(DatabaseKind kind,
                                                        const QString &jsonOrText);

QString buildRollbackCommand(DatabaseKind kind,
                             const QString &key,
                             const QString &group,
                             const ConfigRevisionEntry &rev,
                             const QString &namespaceId = {});

// ---------------------------------------------------------------------------
// Service instance governance (Nacos / Consul)
// ---------------------------------------------------------------------------

struct ServiceInstanceEntry {
    QString id;
    QString service;
    QString host;
    int port = 0;
    double weight = 1.0;
    bool healthy = true;
    bool enabled = true;
    bool ephemeral = true;
    QMap<QString, QString> metadata;
};

QVector<ServiceInstanceEntry> parseServiceInstances(DatabaseKind kind,
                                                    const QString &jsonOrText);

QString buildServiceInstanceUpdateCommand(DatabaseKind kind,
                                          const ServiceInstanceEntry &instance,
                                          const QString &group = {},
                                          const QString &namespaceId = {});

// ---------------------------------------------------------------------------
// etcd Lease / TTL & Snapshot
// ---------------------------------------------------------------------------

struct EtcdLeaseInfo {
    QString leaseId;
    qint64 ttlSeconds = 0;
    qint64 grantedTtlSeconds = 0;
    QStringList attachedKeys;
};

QVector<EtcdLeaseInfo> parseEtcdLeases(const QString &jsonOrText);

QString buildEtcdLeaseCommand(const QString &action,
                              const QString &leaseId,
                              qint64 ttlSeconds = 60);

QString buildEtcdSnapshotCommand(const QString &outputPath,
                                 const QString &endpoints = {});

// ---------------------------------------------------------------------------
// ZooKeeper ephemeral / sequential / ACL
// ---------------------------------------------------------------------------

constexpr int kZkPermRead = 1;
constexpr int kZkPermWrite = 2;
constexpr int kZkPermCreate = 4;
constexpr int kZkPermDelete = 8;
constexpr int kZkPermAdmin = 16;
constexpr int kZkPermAll = kZkPermRead | kZkPermWrite | kZkPermCreate |
                           kZkPermDelete | kZkPermAdmin;

struct ConfigZkAclEntry {
    QString scheme;
    QString id;
    int perms = 0;
    QString permString() const;
};

struct ZkNodeMeta {
    bool ephemeral = false;
    bool sequential = false;
    int version = 0;
    int cversion = 0;
    int aversion = 0;
    qint64 ephemeralOwner = 0;
    QString path;
    QVector<ConfigZkAclEntry> aclList;
};

QString zkPermsToString(int perms);
int zkPermsFromString(const QString &permStr);

QVector<ConfigZkAclEntry> parseZkAclText(const QString &textOrJson);
ZkNodeMeta parseZkNodeMeta(const QString &jsonOrText);

QString buildZkSetAclCommand(const QString &path,
                             const QVector<ConfigZkAclEntry> &aclList,
                             int version = -1);

// ---------------------------------------------------------------------------
// Shared formatting helpers
// ---------------------------------------------------------------------------

QString formatTtlCountdown(qint64 seconds);

} // namespace quesail
