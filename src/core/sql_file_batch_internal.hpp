// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/sql_file_task.hpp"

#include <QElapsedTimer>

#include <cstddef>
#include <vector>

namespace quesail {

inline constexpr int kSqlFileMaxBatchCount = 500;
inline constexpr std::size_t kSqlFileMaxBatchBytes = 1024 * 1024;
inline constexpr int kSqlFileCoalesceMaxRows = 100;
inline constexpr int kSqlFileCoalesceMaxBytes = 64 * 1024;

struct SqlFilePendingDml {
    QString sql;
    int statementLine = 1;
    int spanStartLine = 1;
    std::size_t beginOffset = 0;
};

struct SqlFileCoalescedChunk {
    QString sql;
    int startIndex = 0;
    int count = 0;
};

QVector<SqlFileCoalescedChunk> coalesceSingleRowInsertsWithRanges(const QStringList& statements,
                                                                  sql::Dialect dialect,
                                                                  int maxRowsPerStmt,
                                                                  int maxBytesPerStmt);

class SqlFileBatchExecutor {
public:
    SqlFileBatchExecutor(Database& db,
                         const ConnectionProfile& profile,
                         sql::Dialect dialect,
                         const QueryLimits& resultLimits,
                         bool inOuterTransaction,
                         bool continueOnError,
                         int totalStatements,
                         const Cancellation& cancel,
                         const SqlFileStatementFailureCallback& onFailure,
                         const SqlFileStatementProgressCallback& onProgress);
    ~SqlFileBatchExecutor();

    SqlFileBatchExecutor(const SqlFileBatchExecutor&) = delete;
    SqlFileBatchExecutor& operator=(const SqlFileBatchExecutor&) = delete;

    void executeDmlBatch(const std::vector<SqlFilePendingDml>& pending,
                         const QVector<PreparedInsertBatchGroup>* prebuiltPrepared,
                         const QVector<SqlFileCoalescedChunk>* prebuiltCoalesced,
                         bool endOfDmlRun);
    void executeNonDmlStatement(const SqlFilePendingDml& item, bool compound);
    void finish();

    const SqlFileBatchRunSummary& summary() const { return summary_; }
    bool stopped() const { return summary_.cancelled || summary_.stoppedOnError; }

private:
    void reportProgress(std::size_t byteOffset, bool force);
    void beginBatchTxIfNeeded();
    void commitBatchTx(bool keepOpen, bool rollback);
    bool runSingle(const SqlFilePendingDml& item, bool compound);

    Database& db_;
    sql::Dialect dialect_;
    QueryLimits resultLimits_;
    bool inOuterTransaction_ = false;
    bool continueOnError_ = false;
    bool allowBatchCommit_ = false;
    bool useAutoCommitTx_ = false;
    int totalStatements_ = 0;
    Cancellation cancel_;
    SqlFileStatementFailureCallback onFailure_;
    SqlFileStatementProgressCallback onProgress_;

    SqlFileBatchRunSummary summary_;
    bool batchTxOpen_ = false;
    int uncommittedInBatchTx_ = 0;
    bool driverSupportsBatch_ = true;
    bool driverSupportsPreparedBatch_ = false;
    bool allowCoalesce_ = false;
    QElapsedTimer progressTimer_;
    bool firstProgress_ = true;
};

} // namespace quesail
