// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "data_generation_unique.hpp"
#include "quesail/table_actions.hpp"

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <functional>

namespace quesail::generation {

struct PendingGeneratedRow {
    QVector<QVariant> rawValues;
    QString tupleSql;
    QVector<QVariant> boundArgs;
    QVector<QVariant> preparedArgs;
    qint64 rowOrdinal = 0;
};

struct BatchFlushContext {
    Database* db = nullptr;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString insertPrefix;
    QString headerSql;
    QString preparedBatchSql;
    QStringList insertColumns;
    bool warehouse = false;
    bool trino = false;
    bool snowflake = false;
    bool emptyInsert = false;
    bool inTransaction = false;
    bool singleRowFallbackOnly = false;
    bool* preparedBatchSupported = nullptr;
    GenerationConflictPolicy conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
    int maxRowRetries = 5;
    CompositeUniqueTracker* uniqueTracker = nullptr;
    TableTaskResult* outcome = nullptr;
    const Cancellation* cancel = nullptr;
    std::function<void()> beginWrite;
    std::function<PendingGeneratedRow(qint64 retryOrdinal)> buildRetryRow;
    std::function<PendingGeneratedRow(const QVector<QVariant>& rawValues, qint64 rowOrdinal)> formatSingleRow;
    qint64* nextRetryOrdinal = nullptr;
};

bool supportsSavepointForGeneration(DatabaseKind driver);
bool requiresSavepointOnStatementError(DatabaseKind driver);
bool supportsPreparedBatchGeneration(DatabaseKind driver, int insertColumnCount,
                                     bool warehouse, bool trino, bool phoenix);
int generationBatchSize(DatabaseKind driver, int insertColumnCount,
                        bool warehouse, bool trino, bool snowflake, bool phoenix);
QString buildPreparedBatchInsertSql(DatabaseKind driver, const QString& prefix,
                                    const QStringList& insertColumns,
                                    const QStringList& preparedMarkers);
QString preparedBatchMarker(DatabaseKind driver, bool isDate, bool isDateTime, bool hasTimeZone,
                            const QString& pgFallbackMarker);
bool appendPreparedBatchArg(DatabaseKind driver, bool typedBind, bool isDateOrDateTime, bool isDecimal,
                            const QVariant& val, const TableColumn& column,
                            QVector<QVariant>& preparedArgs);
QString savepointSql(DatabaseKind driver, const QString& name);
QString rollbackToSavepointSql(DatabaseKind driver, const QString& name);
QString releaseSavepointSql(DatabaseKind driver, const QString& name);

// RAII savepoint guard isolating speculative or fallback work inside an open transaction.
class ScopedGenerationSavepoint {
public:
    ScopedGenerationSavepoint(Database& db, DatabaseKind driver, const QString& name,
                              bool active, const Cancellation& cancel,
                              bool allowProbedStandard = false);
    ~ScopedGenerationSavepoint();
    ScopedGenerationSavepoint(const ScopedGenerationSavepoint&) = delete;
    ScopedGenerationSavepoint& operator=(const ScopedGenerationSavepoint&) = delete;

    void release();
    void rollback();
    bool isArmed() const { return armed_; }

private:
    Database* db_ = nullptr;
    DatabaseKind driver_ = DatabaseKind::Unknown;
    QString name_;
    Cancellation cancel_;
    bool armed_ = false;
    bool probedStandard_ = false;
};

// Executes a batch of generated rows using prepared-batch fast path (when supported),
// multi-row INSERT fallback, and savepoint-isolated conflict recovery.
void flushBatchWithConflictRecovery(const BatchFlushContext& ctx,
                                    QVector<PendingGeneratedRow>& batch);

// Builds a human-readable summary report including retry/skip counts if any occurred.
QString formatGenerationSummaryReport(qint64 insertedRows,
                                      qint64 conflictRetries,
                                      qint64 skippedRows);

} // namespace quesail::generation
