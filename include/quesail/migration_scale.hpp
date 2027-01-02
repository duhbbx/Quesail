// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QJsonObject>
#include <QMetaType>
#include <QString>
#include <QtGlobal>

namespace quesail {

enum class MigrationAvailabilityMode {
    OfflineFast = 0,
    ConsistentSnapshot = 1,
    OnlineCdcCutover = 2,
};

enum class MigrationExecutionTopology {
    LocalInProcess = 0,
    RemoteEdgeWorker = 1,
    DistributedCluster = 2,
    ObjectStorageStage = 3,
};

enum class MigrationRowCountStrategy {
    EstimatedFast = 0,
    ExactCount = 1,
};

enum class MigrationWriteTierPolicy {
    AutoFastest = 0,
    BulkOnly = 1,
    PreparedBatch = 2,
    SqlInsert = 3,
};

enum class MigrationVerificationMode {
    None = 0,
    SampledPk = 1,
    ChunkFingerprint = 2,
};

struct SourceLoadGuardOptions {
    int maxSourceLagSeconds = 30;
    int maxSourceCpuPct = 85;
    bool adaptiveBackoff = true;
    int minConcurrentChunks = 1;
    qint64 maxQueryLatencyMs = 5000;
};

struct ObjectStorageStageOptions {
    QString endpoint;
    QString bucket;
    QString prefix = QStringLiteral("quesail-migration");
    QString format = QStringLiteral("csv"); // "csv" / "csv.zst" / "parquet" / "jsonl"
    QString localStagingDir;
    QString accessKeyEnv;
    QString secretKeyEnv;
    bool cleanupAfterLoad = true;
};

struct OnlineCdcOptions {
    QString cdcEngine = QStringLiteral("auto"); // "auto" / "native" / "external" / "watermark"
    QString watermarkColumn;
    int pollIntervalMs = 500;
    int replayParallelism = 4;
    int replayBatchSize = 1000;
    bool autoAdvanceSequences = true;
    bool enableReverseSync = false;
    QString walDir;
    QString externalStreamFile;
};

struct ScaleMigrationOptions {
    bool enableScalePipeline = true;
    MigrationAvailabilityMode availabilityMode = MigrationAvailabilityMode::OfflineFast;
    MigrationExecutionTopology executionTopology = MigrationExecutionTopology::LocalInProcess;
    MigrationRowCountStrategy rowCountStrategy = MigrationRowCountStrategy::EstimatedFast;
    MigrationWriteTierPolicy writeTierPolicy = MigrationWriteTierPolicy::AutoFastest;
    MigrationVerificationMode verificationMode = MigrationVerificationMode::ChunkFingerprint;
    qint64 chunkTargetRows = 500000;
    int maxConcurrentChunks = 8;
    int maxShardsPerTable = 4096;
    int pipelineQueueBuffers = 4;
    int pipelineBufferBytes = 4 * 1024 * 1024;
    bool preferTruncateOverDelete = true;
    bool useSqliteWalCheckpoints = true;
    bool autoSplitSkewedChunks = true;
    QString remoteCoordinatorUrl;
    QString edgeZoneId;
    QString coordinatorTokenEnv;
    SourceLoadGuardOptions sourceGuard;
    ObjectStorageStageOptions objectStage;
    OnlineCdcOptions onlineCdc;
};

inline QString migrationAvailabilityModeKey(MigrationAvailabilityMode mode) {
    if (mode == MigrationAvailabilityMode::ConsistentSnapshot)
        return QStringLiteral("consistent_snapshot");
    if (mode == MigrationAvailabilityMode::OnlineCdcCutover)
        return QStringLiteral("online_cdc_cutover");
    return QStringLiteral("offline_fast");
}

inline MigrationAvailabilityMode migrationAvailabilityModeFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("consistent_snapshot"))
        return MigrationAvailabilityMode::ConsistentSnapshot;
    if (k == QLatin1String("online_cdc_cutover"))
        return MigrationAvailabilityMode::OnlineCdcCutover;
    return MigrationAvailabilityMode::OfflineFast;
}

inline QString migrationTopologyKey(MigrationExecutionTopology topo) {
    if (topo == MigrationExecutionTopology::RemoteEdgeWorker)
        return QStringLiteral("remote_edge_worker");
    if (topo == MigrationExecutionTopology::DistributedCluster)
        return QStringLiteral("distributed_cluster");
    if (topo == MigrationExecutionTopology::ObjectStorageStage)
        return QStringLiteral("object_storage_stage");
    return QStringLiteral("local_in_process");
}

inline MigrationExecutionTopology migrationTopologyFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("remote_edge_worker"))
        return MigrationExecutionTopology::RemoteEdgeWorker;
    if (k == QLatin1String("distributed_cluster"))
        return MigrationExecutionTopology::DistributedCluster;
    if (k == QLatin1String("object_storage_stage"))
        return MigrationExecutionTopology::ObjectStorageStage;
    return MigrationExecutionTopology::LocalInProcess;
}

inline QString migrationWriteTierPolicyKey(MigrationWriteTierPolicy p) {
    if (p == MigrationWriteTierPolicy::BulkOnly)
        return QStringLiteral("bulk_only");
    if (p == MigrationWriteTierPolicy::PreparedBatch)
        return QStringLiteral("prepared_batch");
    if (p == MigrationWriteTierPolicy::SqlInsert)
        return QStringLiteral("sql_insert");
    return QStringLiteral("auto_fastest");
}

inline MigrationWriteTierPolicy migrationWriteTierPolicyFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("bulk_only"))
        return MigrationWriteTierPolicy::BulkOnly;
    if (k == QLatin1String("prepared_batch"))
        return MigrationWriteTierPolicy::PreparedBatch;
    if (k == QLatin1String("sql_insert"))
        return MigrationWriteTierPolicy::SqlInsert;
    return MigrationWriteTierPolicy::AutoFastest;
}

inline QString migrationVerificationModeKey(MigrationVerificationMode m) {
    if (m == MigrationVerificationMode::None)
        return QStringLiteral("none");
    if (m == MigrationVerificationMode::SampledPk)
        return QStringLiteral("sampled_pk");
    return QStringLiteral("chunk_fingerprint");
}

inline MigrationVerificationMode migrationVerificationModeFromKey(const QString &key) {
    const QString k = key.trimmed().toLower();
    if (k == QLatin1String("none"))
        return MigrationVerificationMode::None;
    if (k == QLatin1String("sampled_pk"))
        return MigrationVerificationMode::SampledPk;
    return MigrationVerificationMode::ChunkFingerprint;
}

inline QString migrationRowCountStrategyKey(MigrationRowCountStrategy s) {
    return (s == MigrationRowCountStrategy::ExactCount)
               ? QStringLiteral("exact_count")
               : QStringLiteral("estimated_fast");
}

inline MigrationRowCountStrategy migrationRowCountStrategyFromKey(const QString &key) {
    return (key.trimmed().toLower() == QLatin1String("exact_count"))
               ? MigrationRowCountStrategy::ExactCount
               : MigrationRowCountStrategy::EstimatedFast;
}

QJsonObject scaleMigrationOptionsToJson(const ScaleMigrationOptions &opts);
ScaleMigrationOptions scaleMigrationOptionsFromJson(const QJsonObject &obj);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MigrationAvailabilityMode)
Q_DECLARE_METATYPE(quesail::MigrationExecutionTopology)
Q_DECLARE_METATYPE(quesail::MigrationRowCountStrategy)
Q_DECLARE_METATYPE(quesail::MigrationWriteTierPolicy)
Q_DECLARE_METATYPE(quesail::MigrationVerificationMode)
Q_DECLARE_METATYPE(quesail::ScaleMigrationOptions)
