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
    qint64 rowOrdinal = 0;
};

struct BatchFlushContext {
    Database* db = nullptr;
    DatabaseKind driver = DatabaseKind::Unknown;
    QString insertPrefix;
    QString headerSql;
    QStringList insertColumns;
    bool warehouse = false;
    bool trino = false;
    bool snowflake = false;
    bool emptyInsert = false;
    bool inTransaction = false;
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
QString savepointSql(DatabaseKind driver, const QString& name);
QString rollbackToSavepointSql(DatabaseKind driver, const QString& name);
QString releaseSavepointSql(DatabaseKind driver, const QString& name);

// Executes a batch of generated rows with fast-path multi-row INSERT and
// savepoint-isolated conflict recovery (RegenerateRetry / Skip / AbortRollback).
void flushBatchWithConflictRecovery(const BatchFlushContext& ctx,
                                    QVector<PendingGeneratedRow>& batch);

// Builds a human-readable summary report including retry/skip counts if any occurred.
QString formatGenerationSummaryReport(qint64 insertedRows,
                                      qint64 conflictRetries,
                                      qint64 skippedRows);

} // namespace quesail::generation
