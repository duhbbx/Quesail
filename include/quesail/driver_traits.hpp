// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QStringList>
#include <QVariant>
#include <QVector>
#include <QtGlobal>
#include <cstdint>
#include <functional>

namespace quesail {

struct CatalogNode;
struct CatalogResult;
struct DatabaseStorageSnapshot;

enum class DriverTraitId : quint16 {
    StorageInspector = 1,
    CatalogProvider = 2,
    TableDesigner = 3,
    RoutineDebugger = 4,
    SessionDiagnostics = 5,
    BulkIngest = 6,
    StreamReader = 7,
    SnapshotCoordinator = 8,
    ChunkDigest = 9,
    CdcSource = 10,
};

struct StorageInspectionRequest {
    ConnectionProfile profile;
    QString databaseScope;
    QString schemaScope;
    bool summaryOnly = false;
};

class IStorageInspector {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::StorageInspector;
    virtual ~IStorageInspector() = default;
    virtual bool inspectStorageUsage(const StorageInspectionRequest &request,
                                     const Cancellation &cancel,
                                     DatabaseStorageSnapshot &outSnapshot) = 0;
};

class ICatalogProvider {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::CatalogProvider;
    virtual ~ICatalogProvider() = default;
    virtual CatalogResult loadCatalogNode(const ConnectionProfile &profile,
                                          const CatalogNode &node,
                                          const Cancellation &cancel) = 0;
};

class ITableDesigner {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::TableDesigner;
    virtual ~ITableDesigner() = default;
    virtual bool supportsTransactionalDdl() const = 0;
    virtual QString quoteIdentifier(const QString &name) const = 0;
};

enum class BulkIngestFormat : quint8 {
    Csv = 0,
    TabSeparated = 1,
    TypedRows = 2,
};

struct BulkIngestRequest {
    QString qualifiedTable;
    QString schema;
    QString table;
    QStringList columns;
    QStringList quotedColumns;
    BulkIngestFormat format = BulkIngestFormat::Csv;
    QString nullMarker = QStringLiteral("\\N");
    qint64 expectedRows = 0;
    int tableColumnCount = 0;
    bool fastLoadSession = false;
};

struct BulkIngestResult {
    bool supported = false;
    bool cancelled = false;
    qint64 rowsInserted = 0;
    QString engineLabel;
    QString error;
};

using BulkChunkProducer = std::function<QByteArray()>;
using BulkRowProducer = std::function<bool(QVector<QVector<QVariant>> &outRows, int maxBatch)>;

class IBulkIngest {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::BulkIngest;
    virtual ~IBulkIngest() = default;
    virtual BulkIngestFormat preferredBulkIngestFormat() const = 0;
    virtual BulkIngestResult ingestCsvStream(const BulkIngestRequest &request,
                                             const BulkChunkProducer &producer,
                                             const Cancellation &cancel) {
        Q_UNUSED(request);
        Q_UNUSED(producer);
        Q_UNUSED(cancel);
        BulkIngestResult r;
        r.supported = false;
        return r;
    }
    virtual BulkIngestResult ingestRowBatches(const BulkIngestRequest &request,
                                              const BulkRowProducer &producer,
                                              const Cancellation &cancel) {
        Q_UNUSED(request);
        Q_UNUSED(producer);
        Q_UNUSED(cancel);
        BulkIngestResult r;
        r.supported = false;
        return r;
    }
};

struct StreamReadResult {
    bool supported = false;
    bool cancelled = false;
    qint64 rowsRead = 0;
    QString engineLabel;
    QString error;
};

using StreamBatchConsumer = std::function<bool(const QVector<QVector<QVariant>> &rows)>;

class IStreamReader {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::StreamReader;
    virtual ~IStreamReader() = default;
    virtual StreamReadResult streamQuery(const QString &sql,
                                         int batchRows,
                                         const StreamBatchConsumer &consumer,
                                         const Cancellation &cancel) = 0;
};

struct SnapshotToken {
    bool valid = false;
    bool supported = false;
    QString token;       // PG exported snapshot id, Oracle SCN, MySQL GTID/binlog JSON
    QString cdcPosition; // Optional paired CDC start cursor
    QString engineLabel;
    QString error;
};

class ISnapshotCoordinator {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::SnapshotCoordinator;
    virtual ~ISnapshotCoordinator() = default;
    virtual SnapshotToken acquireSnapshot(const Cancellation &cancel) = 0;
    virtual bool attachSnapshot(const SnapshotToken &token,
                                const Cancellation &cancel,
                                QString *errorOut = nullptr) = 0;
    virtual void releaseSnapshot(const SnapshotToken &token) = 0;
};

struct ChunkDigestRequest {
    QString qualifiedTable;
    QStringList quotedColumns;
    QString wherePredicate;
};

struct ChunkDigestResult {
    bool supported = false;
    bool cancelled = false;
    qint64 rowCount = 0;
    std::uint64_t digest = 0;
    QString engineLabel;
    QString error;
};

class IChunkDigest {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::ChunkDigest;
    virtual ~IChunkDigest() = default;
    virtual ChunkDigestResult computeChunkDigest(const ChunkDigestRequest &request,
                                                 const Cancellation &cancel) = 0;
};

struct CdcCapabilities {
    bool supported = false;
    bool supportsDeletes = false;
    bool supportsDdl = false;
    QString engineLabel;
    QString startPosition;
    QString diagnostic;
};

enum class CdcOpKind : quint8 {
    Insert = 0,
    Update = 1,
    Delete = 2,
    Ddl = 3,
    Heartbeat = 4,
    Commit = 5,
};

struct CdcCursor {
    QString engine;
    QString position; // GTID/binlog-pos, PG LSN, Oracle SCN, SQL Server version, or watermark
    QString tieBreakerPk;
    qint64 sequence = 0;
};

struct CdcRawEvent {
    CdcOpKind op = CdcOpKind::Insert;
    QString schema;
    QString table;
    QStringList columns;
    QVariantList beforeValues;
    QVariantList afterValues;
    QStringList pkColumns;
    QString ddlSql;
    qint64 commitTimeMs = 0;
    CdcCursor cursor;
};

struct CdcBatchResult {
    bool supported = false;
    bool cancelled = false;
    QVector<CdcRawEvent> events;
    CdcCursor nextCursor;
    QString error;
};

class ICdcSource {
public:
    static constexpr DriverTraitId kTraitId = DriverTraitId::CdcSource;
    virtual ~ICdcSource() = default;
    virtual CdcCapabilities probeCapabilities(const Cancellation &cancel) = 0;
    virtual CdcBatchResult readEvents(const CdcCursor &from,
                                      int maxEvents,
                                      const Cancellation &cancel) = 0;
};

} // namespace quesail
