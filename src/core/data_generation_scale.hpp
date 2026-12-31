// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "generation_rules.hpp"
#include "quesail/data_generation_turbo.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/table_actions.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <functional>

namespace quesail::generation {

// Builds an RFC-4180 CSV row UTF-8 representation using \N for NULL values.
// Set escapeBackslash=true only for readers that interpret backslash escapes (e.g. MySQL LOAD DATA).
// Set pgByteaHexPrefix=true for PostgreSQL-family COPY CSV so BYTEA hex values use \x prefix.
void appendCsvRowUtf8(QByteArray &out, const QVector<QVariant> &row, const char *nullMarker = "\\N",
                      bool escapeBackslash = false, bool pgByteaHexPrefix = false);
// Builds a TSV row UTF-8 representation (for ClickHouse/Doris TabSeparated) using \N for NULL.
void appendTsvRowUtf8(QByteArray &out, const QVector<QVariant> &row);

// Quotes a table/column identifier for bulk ingest dialects without adding a DatabaseKind switch.
QString quoteBulkIdentifier(const QString &name, DatabaseKind driver);
QString quoteBulkQualifiedTable(const TableDefinition &table, DatabaseKind driver);

// Returns true for embedded single-writer databases where parallel connections lock out each other.
bool isEmbeddedSingleWriterEngine(DatabaseKind driver);

// RAII guard applying opt-in fast-load session settings (only when enabled == true)
// and restoring defaults on destruction.
class FastLoadSessionGuard {
public:
    FastLoadSessionGuard(Database &db, DatabaseKind driver, bool enabled, const Cancellation &cancel,
                         bool inTransaction = false);
    ~FastLoadSessionGuard();
    FastLoadSessionGuard(const FastLoadSessionGuard &) = delete;
    FastLoadSessionGuard &operator=(const FastLoadSessionGuard &) = delete;

private:
    bool tryExecSafe(const QString &sql, const Cancellation &cancel) const;

    Database *db_ = nullptr;
    DatabaseKind driver_ = DatabaseKind::Unknown;
    bool applied_ = false;
    bool inTransaction_ = false;
    Cancellation cancel_;
};

using TurboRowGenerator = std::function<QVector<QVariant>(qint64 ordinal, Random &rng)>;

struct TurboGenerationContext {
    Database *db = nullptr;
    const ConnectionProfile *profile = nullptr;
    const TableDefinition *table = nullptr;
    const QJsonObject *rules = nullptr;
    DatabaseKind driver = DatabaseKind::Unknown;
    qint64 totalRows = 0;
    quint64 seed = 1;
    QStringList insertColumns;
    QVector<int> insertIndices;
    QVector<Family> columnFamilies;
    GenerationEngineMode engineMode = GenerationEngineMode::Auto;
    int parallelWorkers = 1;
    bool fastLoadSessionOptions = false;
    bool inTransaction = false;
    bool singleTransaction = false;
    bool hasSelfReference = false;
    bool hasForeignRule = false;
    bool hasDynamicSequenceRule = false;
    const Cancellation *cancel = nullptr;
    const GenerationProgress *progress = nullptr;
    TurboRowGenerator generateRow;
    std::function<void()> beginWrite;
};

struct TurboGenerationResult {
    bool handled = false;
    qint64 rowsInserted = 0;
    QString engineLabel;
    QString report;
};

// Returns true when falling back from a failed turbo tier would duplicate partial writes
// or continue inside an aborted/unsafe transaction instead of surfacing the root error.
bool shouldAbortTurboFallbackOnError(GenerationEngineMode mode,
                                     GenerationEngineMode explicitTargetMode,
                                     bool savepointArmed,
                                     qint64 partialRows,
                                     bool abortsTxOnError,
                                     bool txAlreadyFailed,
                                     const QString &error);

// Dispatches Phase 3A (ServerPushdown) -> Phase 2 (IBulkIngest / ClickHouse TSV)
// -> Phase 1 (Parallel multi-connection sharded writes). Returns handled=false when
// the caller should run the standard single-connection batch path.
TurboGenerationResult tryRunTurboGeneration(const TurboGenerationContext &ctx,
                                            const std::function<void(const ConnectionProfile &,
                                                                     const TableDefinition &,
                                                                     qint64 startOrdinal,
                                                                     qint64 shardCount,
                                                                     quint64 seed,
                                                                     bool fastLoad,
                                                                     const Cancellation &,
                                                                     std::atomic<qint64> &sharedDone,
                                                                     qint64 &outInserted)> &runShardFallback);

} // namespace quesail::generation
