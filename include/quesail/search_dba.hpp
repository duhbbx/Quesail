// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine Selection & Validation
// ---------------------------------------------------------------------------

enum class SearchDbaEngine {
    Elasticsearch,
    OpenSearch,
    Easysearch,
    Solr,
    Meilisearch
};

struct SearchDbaRequestSpec {
    QString method;
    QString path;
    QString body;
    QString description;
    bool writes = false;
    bool supportedLive = true;
};

struct SearchDbaLiveResponse {
    int httpStatus = 0;
    qint64 elapsedMs = 0;
    QByteArray body;
    QString error;
    bool cancelled = false;
};

SearchDbaEngine SearchDbaResolveEngine(DatabaseKind kind);
bool SearchDbaSupportsLiveRest(DatabaseKind kind);
QString SearchDbaEngineLabel(SearchDbaEngine engine);
int SearchDbaDefaultPort(SearchDbaEngine engine);
bool SearchDbaIsOpenSearchLike(SearchDbaEngine engine);

QString SearchDbaValidateIndexName(const QString &name, bool allowWildcard = false);
QString SearchDbaValidateIdentifier(const QString &value, const QString &label, int maxLen = 128);
QString SearchDbaValidateRepoPath(const QString &location);
QString SearchDbaValidateThreshold(const QString &value, const QString &label);
QString SearchDbaValidateDuration(const QString &value, const QString &label);
QString SearchDbaRedactSecrets(const QString &text);

QString SearchDbaBuildBaseUrl(const ConnectionProfile &profile);
QString SearchDbaBuildCurlPreview(const ConnectionProfile &profile,
                                  const SearchDbaRequestSpec &req);

// ---------------------------------------------------------------------------
// 1. Cluster Health & Unassigned Shards
// ---------------------------------------------------------------------------

struct SearchDbaClusterHealth {
    QString clusterName;
    QString status;
    bool timedOut = false;
    int numberOfNodes = 0;
    int numberOfDataNodes = 0;
    int activePrimaryShards = 0;
    int activeShards = 0;
    int relocatingShards = 0;
    int initializingShards = 0;
    int unassignedShards = 0;
    int delayedUnassignedShards = 0;
    int pendingTasks = 0;
    double activeShardsPercent = 0.0;
    QString rawSummary;
};

struct SearchDbaShardInfo {
    QString index;
    QString shard;
    QString prirep;
    QString state;
    QString docs;
    QString store;
    QString ip;
    QString node;
    QString unassignedReason;
};

struct SearchDbaAllocationExplain {
    QString index;
    int shard = 0;
    bool primary = false;
    QString currentState;
    QString unassignedReason;
    QString unassignedDetails;
    QString canAllocate;
    QString allocateExplanation;
    QStringList nodeDecisions;
};

SearchDbaRequestSpec SearchDbaBuildClusterHealthRequest(SearchDbaEngine engine);
SearchDbaRequestSpec SearchDbaBuildShardsRequest(SearchDbaEngine engine,
                                                 const QString &indexFilter = {},
                                                 bool unassignedOnly = false);
SearchDbaRequestSpec SearchDbaBuildAllocationExplainRequest(SearchDbaEngine engine,
                                                            const QString &indexName,
                                                            int shardId,
                                                            bool primary);
SearchDbaRequestSpec SearchDbaBuildReroutePreviewRequest(SearchDbaEngine engine,
                                                         const QString &commandType,
                                                         const QString &indexName,
                                                         int shardId,
                                                         const QString &nodeName,
                                                         bool allowPrimary = false);

SearchDbaClusterHealth SearchDbaParseClusterHealth(
    const QByteArray &json,
    SearchDbaEngine engine = SearchDbaEngine::Elasticsearch);
QVector<SearchDbaShardInfo> SearchDbaParseShards(const QByteArray &json,
                                                 bool unassignedOnly = false);
SearchDbaAllocationExplain SearchDbaParseAllocationExplain(const QByteArray &json);

// ---------------------------------------------------------------------------
// 2. Node Watermarks & JVM Circuit Breakers
// ---------------------------------------------------------------------------

struct SearchDbaNodeInfo {
    QString name;
    QString ip;
    QString role;
    QString master;
    double heapPercent = 0.0;
    double ramPercent = 0.0;
    double cpuPercent = 0.0;
    double load1m = 0.0;
    double diskUsedPercent = 0.0;
    QString diskAvail;
    QString diskTotal;
    QString uptime;
    QString version;
};

struct SearchDbaNodeJvmBreaker {
    QString nodeName;
    QString nodeHost;
    double heapUsedPercent = 0.0;
    qint64 heapUsedBytes = 0;
    qint64 heapMaxBytes = 0;
    qint64 oldGenUsedBytes = 0;
    qint64 youngGcCount = 0;
    qint64 oldGcCount = 0;
    QString breakerName;
    qint64 breakerLimitBytes = 0;
    qint64 breakerEstimatedBytes = 0;
    double breakerOverhead = 0.0;
    qint64 breakerTrippedCount = 0;
};

struct SearchDbaWatermarkConfig {
    QString lowThreshold = QStringLiteral("85%");
    QString highThreshold = QStringLiteral("90%");
    QString floodStageThreshold = QStringLiteral("95%");
    bool persistent = true;
    QString enableRebalance = QStringLiteral("all");
};

SearchDbaRequestSpec SearchDbaBuildNodesRequest(SearchDbaEngine engine);
SearchDbaRequestSpec SearchDbaBuildNodesStatsRequest(SearchDbaEngine engine);
SearchDbaRequestSpec SearchDbaBuildWatermarkSettingsRequest(SearchDbaEngine engine,
                                                            const SearchDbaWatermarkConfig &cfg);

QVector<SearchDbaNodeInfo> SearchDbaParseNodes(const QByteArray &json);
QVector<SearchDbaNodeJvmBreaker> SearchDbaParseNodeJvmBreakers(const QByteArray &json);

// ---------------------------------------------------------------------------
// 3. Index Lifecycle (ILM/ISM) & Segment Maintenance
// ---------------------------------------------------------------------------

struct SearchDbaLifecyclePolicy {
    QString name;
    QString engineKind;
    QString version;
    QString modifiedDate;
    QString phaseSummary;
    QString rawJson;
};

struct SearchDbaSlowlogConfig {
    QString index;
    QString searchQueryWarn = QStringLiteral("10s");
    QString searchQueryInfo = QStringLiteral("5s");
    QString searchFetchWarn = QStringLiteral("1s");
    QString indexingWarn = QStringLiteral("10s");
    QString indexingInfo = QStringLiteral("5s");
};

SearchDbaRequestSpec SearchDbaBuildListLifecyclePoliciesRequest(SearchDbaEngine engine);
SearchDbaRequestSpec SearchDbaBuildPutLifecyclePolicyRequest(SearchDbaEngine engine,
                                                            const QString &policyName,
                                                            int rolloverMaxAgeDays,
                                                            int rolloverMaxSizeGb,
                                                            int deleteAfterDays);
SearchDbaRequestSpec SearchDbaBuildForceMergeRequest(SearchDbaEngine engine,
                                                     const QString &indexName,
                                                     int maxNumSegments,
                                                     bool onlyExpungeDeletes = false);
SearchDbaRequestSpec SearchDbaBuildRefreshRequest(SearchDbaEngine engine,
                                                  const QString &indexName);
SearchDbaRequestSpec SearchDbaBuildSlowlogSettingsRequest(SearchDbaEngine engine,
                                                          const SearchDbaSlowlogConfig &cfg);

QVector<SearchDbaLifecyclePolicy> SearchDbaParseLifecyclePolicies(const QByteArray &json,
                                                                  SearchDbaEngine engine);

// ---------------------------------------------------------------------------
// 4. Snapshot Repository Wizard
// ---------------------------------------------------------------------------

struct SearchDbaSnapshotRepo {
    QString name;
    QString type;
    QString location;
    bool compress = true;
    QString rawJson;
};

struct SearchDbaSnapshotInfo {
    QString name;
    QString repository;
    QString state;
    QString startTime;
    QString endTime;
    qint64 durationInMillis = 0;
    int indicesCount = 0;
    int shardsTotal = 0;
    int shardsSuccessful = 0;
    int shardsFailed = 0;
    QString version;
};

struct SearchDbaSnapshotConfig {
    QString repoName;
    QString repoType = QStringLiteral("fs");
    QString location;
    bool compress = true;
    QString snapshotName;
    QString indices;
    bool ignoreUnavailable = true;
    bool includeGlobalState = false;
    bool waitForCompletion = false;
    QString renamePattern;
    QString renameReplacement;
    QString maxRestoreBytesPerSec;
};

SearchDbaRequestSpec SearchDbaBuildListSnapshotReposRequest(SearchDbaEngine engine);
SearchDbaRequestSpec SearchDbaBuildRegisterSnapshotRepoRequest(SearchDbaEngine engine,
                                                               const SearchDbaSnapshotConfig &cfg);
SearchDbaRequestSpec SearchDbaBuildListSnapshotsRequest(SearchDbaEngine engine,
                                                        const QString &repoName);
SearchDbaRequestSpec SearchDbaBuildCreateSnapshotRequest(SearchDbaEngine engine,
                                                         const SearchDbaSnapshotConfig &cfg);
SearchDbaRequestSpec SearchDbaBuildRestoreSnapshotRequest(SearchDbaEngine engine,
                                                          const SearchDbaSnapshotConfig &cfg);

QVector<SearchDbaSnapshotRepo> SearchDbaParseSnapshotRepos(const QByteArray &json);
QVector<SearchDbaSnapshotInfo> SearchDbaParseSnapshots(const QByteArray &json,
                                                       const QString &repoName = {});

// ---------------------------------------------------------------------------
// 5. Bounded Live Execution Helpers
// ---------------------------------------------------------------------------

SearchDbaLiveResponse SearchDbaExecuteRequest(
    const ConnectionProfile &profile,
    const SearchDbaRequestSpec &req,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 512 * 1024});

QueryResult SearchDbaProbeConnectionInfo(
    const ConnectionProfile &profile,
    const Cancellation &cancel = {});

} // namespace quesail
