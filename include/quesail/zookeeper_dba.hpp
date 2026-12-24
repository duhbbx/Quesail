// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Path & Shell Validation Helpers
// ---------------------------------------------------------------------------

QString normalizeZkPath(const QString &path);
QString joinZkPath(const QString &parent, const QString &child);
bool validateZkHost(const QString &host);
QString zkShellQuoteArg(const QString &value);

// ---------------------------------------------------------------------------
// 2. ZNode ACL, Subtree JSON Snapshot & Path Diff
// ---------------------------------------------------------------------------

enum ZkAclPerm : int {
    ZkPermRead = 1,
    ZkPermWrite = 2,
    ZkPermCreate = 4,
    ZkPermDelete = 8,
    ZkPermAdmin = 16,
    ZkPermAll = 31
};

struct ZkAclEntry {
    QString scheme;
    QString id;
    int perms = 0;
};

struct ZkNodeSnapshot {
    QString path;
    QByteArray data;
    bool isNullData = false;
    qint64 ephemeralOwner = 0;
    int version = 0;
    int aversion = 0;
    int cversion = 0;
    qint64 czxid = 0;
    qint64 mzxid = 0;
    int dataLength = 0;
    int numChildren = 0;
    QVector<ZkAclEntry> acl;
};

struct ZkSubtreeSnapshot {
    QString rootPath;
    QString exportedAt;
    QVector<ZkNodeSnapshot> nodes;
};

enum class ZkDiffKind : quint8 {
    Added,
    Removed,
    ModifiedData,
    ModifiedAcl,
    ModifiedBoth
};

struct ZkDiffEntry {
    ZkDiffKind kind = ZkDiffKind::Added;
    QString path;
    QByteArray oldData;
    QByteArray newData;
    bool oldNullData = false;
    bool newNullData = false;
    QVector<ZkAclEntry> oldAcl;
    QVector<ZkAclEntry> newAcl;
    QString summary;
};

struct ZkSubtreeDiffResult {
    QString leftRoot;
    QString rightRoot;
    int addedCount = 0;
    int removedCount = 0;
    int modifiedCount = 0;
    QVector<ZkDiffEntry> entries;
};

QString exportZkSubtreeJson(const ZkSubtreeSnapshot &snapshot, bool pretty = true);
ZkSubtreeSnapshot parseZkSubtreeJson(const QString &jsonText, QString *errorOut = nullptr);
ZkSubtreeDiffResult diffZkSubtrees(const ZkSubtreeSnapshot &left,
                                   const ZkSubtreeSnapshot &right);

// ---------------------------------------------------------------------------
// 3. Ephemeral Node & Distributed Lock Inspector
// ---------------------------------------------------------------------------

struct ZkEphemeralNodeInfo {
    QString path;
    qint64 ephemeralOwner = 0;
    QString sessionHex;
    bool isSequential = false;
    QString lockPrefix;
    qint64 sequenceNumber = -1;
    int dataLength = 0;
    QString previewData;
};

struct ZkLockParticipant {
    QString path;
    QString nodeName;
    qint64 sequenceNumber = -1;
    qint64 ephemeralOwner = 0;
    QString sessionHex;
    bool isHolder = false;
    int queuePosition = 0;
    QString previewData;
};

struct ZkLockQueueInfo {
    QString parentPath;
    QString lockPrefix;
    QString holderPath;
    QString holderSessionHex;
    int totalParticipants = 0;
    int waiterCount = 0;
    QVector<ZkLockParticipant> participants;
};

struct ZkEphemeralLockReport {
    int totalScanned = 0;
    int ephemeralCount = 0;
    int distinctSessionCount = 0;
    int lockQueueCount = 0;
    QVector<ZkEphemeralNodeInfo> ephemeralNodes;
    QVector<ZkLockQueueInfo> lockQueues;
};

bool extractZkSequenceSuffix(const QString &nodeName,
                             QString *prefixOut = nullptr,
                             qint64 *seqOut = nullptr);
ZkEphemeralLockReport analyzeZkEphemeralAndLocks(const QVector<ZkNodeSnapshot> &nodes);

// ---------------------------------------------------------------------------
// 4. ACL Permission Matrix & CLI Script Generators
// ---------------------------------------------------------------------------

int encodeZkAclPerms(bool create, bool del, bool read, bool write, bool admin);
int parseZkAclPermString(const QString &permStr);
QString formatZkAclPermString(int perms);
QString describeZkAclEntry(const ZkAclEntry &entry);
bool validateZkAclEntry(const ZkAclEntry &entry, QString *errorOut = nullptr);

QString buildZkSetAclCliScript(const QString &host,
                               int port,
                               const QString &path,
                               const QVector<ZkAclEntry> &acl,
                               int version = -1,
                               bool recursive = false);
QString buildZkSetAclCommandJson(const QString &path,
                                 const QVector<ZkAclEntry> &acl,
                                 int version,
                                 const QString &confirmPath,
                                 qint64 creationZxid = -1);

// ---------------------------------------------------------------------------
// 5. 4-Letter-Word (mntr / stat / ruok / conf / cons / wchs / srvr) & Cluster Health
// ---------------------------------------------------------------------------

enum class ZkHealthSeverity : quint8 {
    Ok,
    Warning,
    Critical
};

struct ZkHealthAlert {
    ZkHealthSeverity severity = ZkHealthSeverity::Ok;
    QString code;
    QString message;
};

struct ZkMntrMetrics {
    bool valid = false;
    QString version;
    QString serverState;
    qint64 avgLatencyMs = 0;
    qint64 maxLatencyMs = 0;
    qint64 minLatencyMs = 0;
    qint64 packetsReceived = 0;
    qint64 packetsSent = 0;
    qint64 outstandingRequests = 0;
    QString zxid;
    qint64 nodeCount = 0;
    qint64 watchCount = 0;
    qint64 ephemeralsCount = 0;
    qint64 approximateDataSizeBytes = 0;
    qint64 openFdCount = 0;
    qint64 maxFdCount = 0;
    qint64 numAliveConnections = 0;
    qint64 followers = 0;
    qint64 syncedFollowers = 0;
    qint64 pendingSyncs = 0;
    double fdUtilizationPercent = 0.0;
    QMap<QString, QString> rawMetrics;
};

struct ZkClusterHealthReport {
    ZkHealthSeverity overallSeverity = ZkHealthSeverity::Ok;
    QString role;
    QString summary;
    double fdUtilizationPercent = 0.0;
    QVector<ZkHealthAlert> alerts;
};

struct ZkFourLetterSummary {
    QString word;
    bool ok = false;
    QString headline;
    QMap<QString, QString> entries;
    QString rawText;
};

ZkMntrMetrics parseZkMntr(const QString &mntrText);
ZkClusterHealthReport analyzeZkClusterHealth(const ZkMntrMetrics &metrics);
ZkFourLetterSummary parseZkFourLetterOutput(const QString &word, const QString &rawText);

QString buildZkFourLetterProbeScript(const QString &host,
                                     int port,
                                     const QStringList &words = {});
QString buildZkCliConnectScript(const QString &host,
                                int port,
                                const QString &chroot = {},
                                bool useDigestAuth = false);
QString buildZkCleanupScript(const QString &dataDir,
                             const QString &dataLogDir,
                             int retainCount = 5);

// ---------------------------------------------------------------------------
// 6. Bounded Live Driver Execution Helpers
// ---------------------------------------------------------------------------

QString buildZkReadCommandJson(const QString &operation, const QString &path);
QueryResult executeZkCommand(
    const ConnectionProfile &profile,
    const QString &commandJson,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{500, 4 * 1024 * 1024, 65536});
ZkNodeSnapshot parseZkStatAndGet(const QString &path,
                                 const QueryResult &statRes,
                                 const QueryResult &getRes,
                                 const QueryResult &aclRes = {});
ZkSubtreeSnapshot collectZkSubtreeSnapshot(const ConnectionProfile &profile,
                                           const QString &rootPath,
                                           int maxNodes = 250,
                                           int maxDepth = 6,
                                           const Cancellation &cancel = {},
                                           QString *errorOut = nullptr);

} // namespace quesail
