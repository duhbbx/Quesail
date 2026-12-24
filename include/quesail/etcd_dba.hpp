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
// Validation & Formatting Helpers
// ---------------------------------------------------------------------------

bool etcdDbaIsV2(const ConnectionProfile &profile);
QString etcdDbaShellQuoteArg(const QString &value);
QString etcdDbaValidatePrefix(const QString &prefix);
QString etcdDbaValidateKey(const QString &key);
QString etcdDbaValidatePrincipal(const QString &name);
QString etcdDbaValidateSnapshotPath(const QString &path);
QString etcdDbaFormatEndpoint(const ConnectionProfile &profile);
QString etcdDbaEndpointArg(const ConnectionProfile &profile);
QString etcdDbaBuildCliPrefix(const ConnectionProfile &profile);

// ---------------------------------------------------------------------------
// Everyday Data Models
// ---------------------------------------------------------------------------

struct EtcdKvEntry {
    QString key;
    QString value;
    qint64 createRevision = 0;
    qint64 modRevision = 0;
    qint64 version = 0;
    qint64 leaseId = 0;
    bool isBase64Key = false;
    bool isBase64Value = false;
};

struct EtcdDiffEntry {
    enum class Kind { Added, Removed, Modified };
    Kind kind = Kind::Added;
    QString key;
    QString baselineValue;
    QString targetValue;
    qint64 baselineModRev = 0;
    qint64 targetModRev = 0;
};

struct EtcdSnapshotDiff {
    QVector<EtcdDiffEntry> entries;
    int addedCount = 0;
    int removedCount = 0;
    int modifiedCount = 0;
    int unchangedCount = 0;
    QString unifiedDiff;
};

struct EtcdLeaseRequest {
    qint64 leaseId = 0;
    qint64 ttlSeconds = 60;
    QString key;
    QString value;
};

struct EtcdWatchOptions {
    QString target;
    bool prefix = true;
    qint64 startRevision = 0;
    bool prevKv = false;
    bool progressNotify = true;
    bool interactive = false;
};

// ---------------------------------------------------------------------------
// Everyday Command & Script Builders (aligned with src/core/etcd_commands.cpp)
// ---------------------------------------------------------------------------

QString etcdDbaBuildStatusCommand();
QString etcdDbaBuildMemberStatusCommand();
QString etcdDbaBuildHealthCommand();

QString etcdDbaBuildRangeCommand(const QString &prefix,
                                 bool keysOnly = false,
                                 qint64 revision = 0,
                                 const QString &afterB64 = {});
QString etcdDbaBuildGetCommand(const QString &key, qint64 revision = 0);
QString etcdDbaBuildPutCommand(const QString &key,
                               const QString &value,
                               qint64 expectedModRevision = 0,
                               qint64 leaseId = 0);
QString etcdDbaBuildDeleteCommand(const QString &key, qint64 expectedModRevision);
QString etcdDbaBuildWatchCommand(const QString &target,
                                 bool prefix = true,
                                 qint64 startRevision = 0);
QString etcdDbaBuildRollbackPutCommand(const QString &key,
                                       const QString &valueAtRevision,
                                       qint64 currentModRevision);

QString etcdDbaBuildScanCli(const ConnectionProfile &profile,
                            const QString &prefix,
                            bool keysOnly = false,
                            qint64 revision = 0);
QString etcdDbaBuildHistoryInspectScript(const ConnectionProfile &profile,
                                         const QString &key,
                                         qint64 startRevision,
                                         qint64 endRevision);
QString etcdDbaBuildRollbackScript(const ConnectionProfile &profile,
                                   const QString &key,
                                   const QString &valueAtRevision,
                                   qint64 targetRevision);
QString etcdDbaBuildWatchCli(const ConnectionProfile &profile,
                             const EtcdWatchOptions &options);

QString etcdDbaBuildLeaseListCli(const ConnectionProfile &profile);
QString etcdDbaBuildLeaseCreateCli(const ConnectionProfile &profile, qint64 ttlSeconds);
QString etcdDbaBuildLeaseKeepAliveCli(const ConnectionProfile &profile,
                                      qint64 leaseId,
                                      bool once = false);
QString etcdDbaBuildLeaseRevokeCli(const ConnectionProfile &profile, qint64 leaseId);
QString etcdDbaBuildLeasePutCli(const ConnectionProfile &profile, const EtcdLeaseRequest &request);
QString etcdDbaBuildLeaseTimeToLiveCli(const ConnectionProfile &profile,
                                        qint64 leaseId,
                                        bool listKeys = true);

// ---------------------------------------------------------------------------
// Snapshot Parse, Export (JSON/YAML) & Diff
// ---------------------------------------------------------------------------

QVector<EtcdKvEntry> etcdDbaParseRangeResult(const QueryResult &result);
QString exportEtcdSnapshotJson(const QVector<EtcdKvEntry> &entries,
                               const QString &prefix = {},
                               qint64 readRevision = 0);
QString exportEtcdSnapshotYaml(const QVector<EtcdKvEntry> &entries,
                               const QString &prefix = {},
                               qint64 readRevision = 0);
QVector<EtcdKvEntry> parseEtcdSnapshotJson(const QString &jsonText,
                                           QString *errorOut = nullptr,
                                           QString *prefixOut = nullptr,
                                           qint64 *revisionOut = nullptr);
EtcdSnapshotDiff diffEtcdSnapshots(const QVector<EtcdKvEntry> &baseline,
                                   const QVector<EtcdKvEntry> &target);

// ---------------------------------------------------------------------------
// DBA / Cluster Models & Health Advisor
// ---------------------------------------------------------------------------

struct EtcdMemberHealth {
    QString endpoint;
    QString memberId;
    QString version;
    qint64 dbSizeBytes = 0;
    qint64 dbSizeInUseBytes = 0;
    qint64 quotaBytes = 0;
    qint64 raftTerm = 0;
    qint64 raftIndex = 0;
    qint64 raftAppliedIndex = 0;
    QString leaderId;
    bool isLeader = false;
    bool isLearner = false;
    QStringList errors;
};

struct EtcdAlarmEntry {
    QString memberId;
    QString alarmType;
};

struct EtcdClusterHealthReport {
    enum class Severity { Ok, Warning, Critical };
    Severity severity = Severity::Ok;
    bool hasLeader = false;
    qint64 totalMembers = 0;
    qint64 leaderCount = 0;
    qint64 maxDbSizeBytes = 0;
    qint64 maxQuotaBytes = 0;
    double maxQuotaUsagePercent = 0.0;
    qint64 maxRaftTermSpread = 0;
    qint64 maxRaftIndexLag = 0;
    int alarmCount = 0;
    QStringList warnings;
    QStringList recommendations;
};

struct EtcdBackupOptions {
    QString snapshotPath;
    QString dataDir;
    QString memberName;
    QString initialCluster;
    QString initialClusterToken;
    QString initialAdvertisePeerUrls;
    bool skipHashCheck = false;
};

struct EtcdRbacOptions {
    QString userName;
    QString roleName;
    QString keyOrPrefix;
    bool isPrefix = true;
    QString permission = QStringLiteral("readwrite");
    bool grant = true;
};

EtcdMemberHealth etcdDbaParseMemberStatusResult(const QueryResult &result,
                                                const QString &endpoint = {});
QVector<EtcdMemberHealth> etcdDbaParseEndpointStatusJson(const QString &jsonText,
                                                         QString *errorOut = nullptr);
QVector<EtcdAlarmEntry> etcdDbaParseAlarmsJson(const QString &jsonText,
                                               QString *errorOut = nullptr);
EtcdClusterHealthReport analyzeEtcdClusterHealth(
    const QVector<EtcdMemberHealth> &members,
    const QVector<EtcdAlarmEntry> &alarms = {},
    qint64 defaultQuotaBytes = 2LL * 1024 * 1024 * 1024);

// ---------------------------------------------------------------------------
// DBA Maintenance, Alarm, Backup & RBAC Script Builders
// ---------------------------------------------------------------------------

QString etcdDbaBuildMemberListCli(const ConnectionProfile &profile);
QString etcdDbaBuildEndpointStatusCli(const ConnectionProfile &profile, bool clusterWide = true);
QString etcdDbaBuildCompactCli(const ConnectionProfile &profile,
                               qint64 revision,
                               bool physical = false);
QString etcdDbaBuildDefragCli(const ConnectionProfile &profile, bool clusterWide = true);
QString etcdDbaBuildAlarmListCli(const ConnectionProfile &profile);
QString etcdDbaBuildAlarmDisarmCli(const ConnectionProfile &profile);
QString etcdDbaBuildSnapshotSaveCli(const ConnectionProfile &profile,
                                    const QString &snapshotPath);
QString etcdDbaBuildSnapshotStatusCli(const QString &snapshotPath);
QString etcdDbaBuildSnapshotRestoreCli(const EtcdBackupOptions &options);
QString etcdDbaBuildRbacUserScript(const ConnectionProfile &profile,
                                   const EtcdRbacOptions &options);
QString etcdDbaBuildRbacRoleScript(const ConnectionProfile &profile,
                                   const EtcdRbacOptions &options);
QString etcdDbaBuildMaintenanceRunbook(const ConnectionProfile &profile,
                                       qint64 compactRevision,
                                       const QString &snapshotPath);

// ---------------------------------------------------------------------------
// Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult etcdDbaExecuteCommand(
    const ConnectionProfile &profile,
    const QString &commandJson,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
