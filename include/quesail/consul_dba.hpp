// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Validation & Safe Formatting Helpers
// ---------------------------------------------------------------------------

QString consulDbaValidateKeyOrPrefix(const QString &path, bool allowEmpty = true);
QString consulDbaValidateIdentifier(const QString &name, const QString &fieldLabel);
QString consulDbaValidateHost(const QString &host);
QString consulDbaValidateUuid(const QString &uuid, const QString &fieldLabel);
QString consulDbaShellQuote(const QString &value);
QString consulDbaBaseUrl(const ConnectionProfile &profile);
QString consulDbaCurlScopeQuery(const QString &dc = {},
                                const QString &ns = {},
                                const QString &partition = {});

// ---------------------------------------------------------------------------
// 1. KV Prefix Scanner (aligned with src/core/consul_commands.cpp)
// ---------------------------------------------------------------------------

QJsonObject buildConsulKvKeysCommand(const QString &prefix = {},
                                     const QString &dc = {},
                                     const QString &ns = {},
                                     const QString &partition = {});
QJsonObject buildConsulKvScanKeysCommand(const QString &prefix = {},
                                         const QString &dc = {},
                                         const QString &ns = {},
                                         const QString &partition = {});
QJsonObject buildConsulKvListCommand(const QString &prefix = {},
                                     const QString &dc = {},
                                     const QString &ns = {},
                                     const QString &partition = {});
QJsonObject buildConsulKvGetCommand(const QString &key,
                                    const QString &dc = {},
                                    const QString &ns = {},
                                    const QString &partition = {});
QJsonObject buildConsulKvPutCommand(const QString &key,
                                    const QString &value,
                                    bool isCreate,
                                    quint64 modifyIndex = 0,
                                    quint64 flags = 0,
                                    const QString &dc = {},
                                    const QString &ns = {},
                                    const QString &partition = {});
QJsonObject buildConsulKvDeleteCommand(const QString &key,
                                       quint64 modifyIndex,
                                       const QString &confirm,
                                       const QString &dc = {},
                                       const QString &ns = {},
                                       const QString &partition = {});

QString buildConsulKvPutCurl(const ConnectionProfile &profile,
                             const QString &key,
                             const QString &value,
                             quint64 flags = 0,
                             bool useCas = false,
                             quint64 casIndex = 0,
                             const QString &dc = {});
QString buildConsulKvDeleteCurl(const ConnectionProfile &profile,
                                const QString &key,
                                bool recurse = false,
                                const QString &dc = {});

// ---------------------------------------------------------------------------
// 2. KV Snapshot Export / Import & Diff
// ---------------------------------------------------------------------------

struct ConsulKvSnapshotEntry {
    QString key;
    QString value;
    QString valueBase64;
    bool isBinary = false;
    quint64 flags = 0;
    quint64 createIndex = 0;
    quint64 modifyIndex = 0;
    quint64 lockIndex = 0;
    QString session;
};

struct ConsulKvSnapshot {
    QString prefix;
    QString datacenter;
    QString exportedAt;
    QVector<ConsulKvSnapshotEntry> entries;
};

ConsulKvSnapshot parseConsulKvSnapshotFromQueryResult(const QueryResult &result,
                                                      const QString &prefix = {},
                                                      const QString &dc = {});
QString exportConsulKvSnapshotJson(const ConsulKvSnapshot &snapshot);
QString exportConsulKvSnapshotYaml(const ConsulKvSnapshot &snapshot);
ConsulKvSnapshot parseConsulKvSnapshotJson(const QString &jsonText);

enum class ConsulKvDiffKind {
    Added,
    Removed,
    Modified,
    Unchanged
};

struct ConsulKvDiffLine {
    QChar marker; // '+', '-', ' '
    QString text;
};

struct ConsulKvDiffEntry {
    ConsulKvDiffKind kind = ConsulKvDiffKind::Unchanged;
    QString key;
    QString oldValue;
    QString newValue;
    quint64 oldFlags = 0;
    quint64 newFlags = 0;
    bool flagsChanged = false;
    bool isBinary = false;
    QVector<ConsulKvDiffLine> lineDiff;
};

struct ConsulKvDiffReport {
    int added = 0;
    int removed = 0;
    int modified = 0;
    int unchanged = 0;
    QVector<ConsulKvDiffEntry> entries;
};

ConsulKvDiffReport diffConsulKvSnapshots(const ConsulKvSnapshot &baseline,
                                         const ConsulKvSnapshot &target,
                                         bool includeUnchanged = false);
QString formatConsulKvDiffSummary(const ConsulKvDiffReport &report);

// ---------------------------------------------------------------------------
// 3. Atomic KV Transaction (/v1/txn)
// ---------------------------------------------------------------------------

struct ConsulTxnKvOp {
    QString verb; // set, cas, delete, delete-tree, delete-cas, check-index, check-not-exists, get, get-tree, lock, unlock
    QString key;
    QString value;
    quint64 flags = 0;
    quint64 index = 0;
};

QString buildConsulTxnPayload(const QVector<ConsulTxnKvOp> &ops);
QString buildConsulTxnCurl(const ConnectionProfile &profile,
                           const QVector<ConsulTxnKvOp> &ops,
                           const QString &dc = {});

// ---------------------------------------------------------------------------
// 4. Service Catalog & Health Checks
// ---------------------------------------------------------------------------

struct ConsulHealthCheck {
    QString node;
    QString checkId;
    QString name;
    QString status; // passing, warning, critical, maintenance
    QString serviceId;
    QString serviceName;
    QString output;
    QString notes;
    QString type;
};

struct ConsulServiceHealthSummary {
    QString serviceName;
    int totalChecks = 0;
    int passing = 0;
    int warning = 0;
    int critical = 0;
    QStringList nodes;
    QVector<ConsulHealthCheck> failingChecks;
};

struct ConsulClusterHealthReport {
    int totalChecks = 0;
    int passing = 0;
    int warning = 0;
    int critical = 0;
    int healthyServices = 0;
    int degradedServices = 0;
    int criticalServices = 0;
    QVector<ConsulHealthCheck> checks;
    QVector<ConsulHealthCheck> failingChecks;
    QVector<ConsulServiceHealthSummary> services;
};

QVector<ConsulHealthCheck> parseConsulHealthChecks(const QString &jsonText);
ConsulClusterHealthReport analyzeConsulServiceHealth(const QVector<ConsulHealthCheck> &checks);
QString buildConsulHealthChecksCurl(const ConnectionProfile &profile,
                                    const QString &serviceFilter = {},
                                    const QString &stateFilter = {},
                                    const QString &dc = {});
QString buildConsulCatalogServicesCurl(const ConnectionProfile &profile,
                                       const QString &dc = {});

// ---------------------------------------------------------------------------
// 5. Session & Distributed Lock
// ---------------------------------------------------------------------------

struct ConsulSessionInfo {
    QString id;
    QString name;
    QString node;
    QString behavior;
    QString ttl;
    double lockDelaySec = 0.0;
    quint64 createIndex = 0;
    quint64 modifyIndex = 0;
    QStringList nodeChecks;
    QStringList serviceChecks;
};

QVector<ConsulSessionInfo> parseConsulSessions(const QString &jsonText);
QString buildConsulSessionListCurl(const ConnectionProfile &profile,
                                   const QString &dc = {});
QString buildConsulSessionDestroyCurl(const ConnectionProfile &profile,
                                      const QString &sessionId,
                                      const QString &dc = {});
QString buildConsulSessionCreateCurl(const ConnectionProfile &profile,
                                     const QString &name,
                                     const QString &node,
                                     const QString &ttl,
                                     const QString &behavior = QStringLiteral("release"),
                                     int lockDelaySec = 15,
                                     const QString &dc = {});
QString buildConsulLockAcquireCurl(const ConnectionProfile &profile,
                                   const QString &key,
                                   const QString &sessionId,
                                   const QString &value = {},
                                   const QString &dc = {});
QString buildConsulLockReleaseCurl(const ConnectionProfile &profile,
                                   const QString &key,
                                   const QString &sessionId,
                                   const QString &dc = {});

// ---------------------------------------------------------------------------
// 6. Intentions, ACL Quick Audit, Cluster Health & Snapshot CLI Scripts
// ---------------------------------------------------------------------------

QString buildConsulIntentionsAuditScript(const ConnectionProfile &profile,
                                         const QString &dc = {});
QString buildConsulAclAuditScript(const ConnectionProfile &profile,
                                  const QString &dc = {});
QString buildConsulClusterHealthScript(const ConnectionProfile &profile,
                                       const QString &dc = {});

struct ConsulSnapshotCliOptions {
    QString snapshotPath;
    QString datacenter;
    bool stale = false;
    QString caFile;
    bool verifyTls = true;
};

QString buildConsulSnapshotSaveCli(const ConnectionProfile &profile,
                                   const ConsulSnapshotCliOptions &options);
QString buildConsulSnapshotRestoreCli(const ConnectionProfile &profile,
                                      const ConsulSnapshotCliOptions &options);
QString buildConsulSnapshotInspectCli(const QString &snapshotPath);

// ---------------------------------------------------------------------------
// 7. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult consulDbaExecuteCommand(const ConnectionProfile &profile,
                                    const QJsonObject &command,
                                    const Cancellation &cancel,
                                    QueryLimits limits = {2000, 4 * 1024 * 1024, 65536});

} // namespace quesail
