// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "types.hpp"

#include <QStringList>
#include <QVariant>
#include <QVector>
#include <QtGlobal>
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

} // namespace quesail
