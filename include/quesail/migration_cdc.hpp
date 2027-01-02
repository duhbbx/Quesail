// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "driver_traits.hpp"
#include "migration_engine.hpp"
#include "migration_scale.hpp"

#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <cstdint>
#include <functional>

namespace quesail {

/**
 * Append-only segmented binary-framed disk WAL with per-record CRC32 integrity
 * checks. Buffers CDC events captured during multi-hour full loads without
 * exhausting memory or losing events across restarts.
 */
class CdcWalLog {
public:
    explicit CdcWalLog(const QString &dirPath,
                       qint64 maxSegmentBytes = 16 * 1024 * 1024);

    bool open(QString *errorOut = nullptr);
    bool append(const CdcRawEvent &event, QString *errorOut = nullptr);
    bool appendBatch(const QVector<CdcRawEvent> &events, QString *errorOut = nullptr);
    QVector<CdcRawEvent> readFrom(qint64 afterSequence, int maxEvents,
                                  int *corruptedSkippedOut = nullptr,
                                  QString *errorOut = nullptr) const;
    int compactBefore(qint64 minKeepSequence, QString *errorOut = nullptr);
    qint64 lastSequence() const;
    QString directory() const { return dirPath_; }

private:
    bool ensureCurrentSegmentLocked(QString *errorOut);
    QString segmentFilePath(int segmentIndex) const;
    QVector<int> listSegmentIndicesLocked() const;
    static std::uint32_t crc32(const QByteArray &data);

    const QString dirPath_;
    const qint64 maxSegmentBytes_;
    mutable QMutex mutex_;
    int currentSegment_ = 0;
    qint64 nextSequence_ = 1;
    qint64 currentSegmentBytes_ = 0;
};

/**
 * Universal watermark CDC source working across every SQL database.
 * Tracks monotonic watermark column + optional PK tie-breaker.
 * Explicitly reports supportsDeletes = false.
 */
class WatermarkCdcSource final : public ICdcSource {
public:
    WatermarkCdcSource(Database &db,
                       const ConnectionProfile &profile,
                       const CatalogNode &tableNode,
                       const QStringList &quotedColumns,
                       const QStringList &rawColumns,
                       const QString &watermarkColumn,
                       const QStringList &pkColumns = {});

    CdcCapabilities probeCapabilities(const Cancellation &cancel) override;
    CdcBatchResult readEvents(const CdcCursor &from, int maxEvents,
                              const Cancellation &cancel) override;

private:
    Database &db_;
    ConnectionProfile profile_;
    CatalogNode tableNode_;
    QStringList quotedColumns_;
    QStringList rawColumns_;
    QString watermarkColumn_;
    QStringList pkColumns_;
};

/**
 * External CDC adapter for Debezium / SeaTunnel / Kafka NDJSON event streams.
 * Parses structured change records into Quesail's unified replay & cutover pipeline.
 */
class ExternalCdcAdapter {
public:
    static bool parseJsonLine(const QByteArray &line, CdcRawEvent &out,
                              QString *errorOut = nullptr);
    static QVector<CdcRawEvent> readFromNdjsonFile(const QString &filePath,
                                                   qint64 afterSequence,
                                                   int maxEvents,
                                                   QString *errorOut = nullptr);
};

/**
 * Builds dialect-appropriate native CDC capture queries for major engines
 * (PostgreSQL logical slot, SQL Server Change Tracking/CDC, MySQL binlog/GTID,
 * Oracle LogMiner).
 */
struct NativeCdcQuerySpec {
    bool supported = false;
    QString engineLabel;
    QString probeSql;
    QString readSql;
    QString remediationSql;
    QString notes;
};

NativeCdcQuerySpec buildNativeCdcQuerySpec(DatabaseKind kind,
                                           const QString &schema,
                                           const QString &table,
                                           const CdcCursor &from,
                                           int maxEvents);

struct CdcReplayStats {
    qint64 eventsApplied = 0;
    qint64 insertsApplied = 0;
    qint64 updatesApplied = 0;
    qint64 deletesApplied = 0;
    qint64 ddlApplied = 0;
    qint64 skippedDuplicate = 0;
    qint64 failedEvents = 0;
    QString error;
};

/**
 * Hash-partitioned ordered CDC replay engine.
 * Routes events by hash(tableKey, primaryKey) % parallelism so per-key
 * causal order (INSERT -> UPDATE -> DELETE) is strictly preserved while
 * replaying micro-batches idempotently.
 */
class CdcReplayEngine {
public:
    static int partitionBucketForEvent(const CdcRawEvent &event, int parallelism);

    static QVector<QVector<CdcRawEvent>> partitionEventsByKey(
        const QVector<CdcRawEvent> &events, int parallelism);

    static CdcReplayStats replayBucket(Database &dstDb,
                                       const ConnectionProfile &target,
                                       const QString &targetSchema,
                                       const QVector<CdcRawEvent> &events,
                                       const Cancellation &cancel = cancellation());

    static CdcReplayStats replayParallel(const ConnectionProfile &target,
                                         const QString &targetSchema,
                                         const QVector<CdcRawEvent> &events,
                                         int parallelism,
                                         const Cancellation &cancel = cancellation());
};

enum class CutoverState {
    FullLoad = 0,
    CatchingUp = 1,
    ReadyForCutover = 2,
    Quiescing = 3,
    DrainingFinalEvents = 4,
    AdvancingSequences = 5,
    Verified = 6,
    CutoverComplete = 7,
    Failed = 8,
};

QString cutoverStateLabel(CutoverState state);

struct SequenceCalibrationPlan {
    QString tableName;
    QString columnName;
    qint64 targetNextValue = 1;
    QString sql;
};

/**
 * Builds dialect-specific SQL to advance target sequences / auto-increment /
 * identity high-water marks after draining final CDC events.
 */
QVector<SequenceCalibrationPlan> buildSequenceCalibrationSql(
    Database &dstDb,
    const ConnectionProfile &target,
    const QString &targetSchema,
    const QVector<MigrationObjectPlan> &tables,
    const Cancellation &cancel = cancellation());

/**
 * Explicit cutover state machine governing online zero-downtime transitions,
 * lag gating, final drain, sequence calibration, and optional reverse-sync prep.
 */
class MigrationCutoverController {
public:
    explicit MigrationCutoverController(qint64 readyLagThresholdMs = 2000);

    CutoverState state() const { return state_; }
    qint64 currentLagMs() const { return lagMs_; }
    qint64 eventsPerSecond() const { return eventsPerSec_; }
    QString lastMessage() const { return lastMessage_; }
    QStringList transitionLog() const { return log_; }

    void onFullLoadCompleted();
    void updateLagMetrics(qint64 lagMs, qint64 eventsPerSecond);
    bool beginCutover(QString *errorOut = nullptr);
    void advanceDrainCompleted();
    void advanceSequencesCompleted(int calibratedCount);
    void advanceVerified(bool ok, const QString &detail = {});
    void markFailed(const QString &reason);

private:
    void transitionTo(CutoverState next, const QString &message);

    const qint64 readyLagThresholdMs_;
    CutoverState state_ = CutoverState::FullLoad;
    qint64 lagMs_ = 0;
    qint64 eventsPerSec_ = 0;
    QString lastMessage_;
    QStringList log_;
};

/**
 * Evaluates source readiness for ConsistentSnapshot / OnlineCdcCutover modes
 * and returns actionable PreCheckItem diagnostics plus remediation SQL.
 */
QVector<PreCheckItem> assessScaleAndOnlineReadiness(
    Database *srcDb,
    const ConnectionProfile &source,
    const MigrationTaskPlan &plan,
    const ScaleMigrationOptions &scaleOpts,
    const Cancellation &cancel = cancellation());

} // namespace quesail
