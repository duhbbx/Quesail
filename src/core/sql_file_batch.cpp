// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_file_task.hpp"
#include "quesail/database.hpp"
#include "quesail/i18n.hpp"
#include "quesail/sql.hpp"

#include <QElapsedTimer>
#include <QScopeGuard>

#include <algorithm>
#include <cctype>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxBatchCount = 256;
constexpr std::size_t kMaxBatchBytes = 512 * 1024;
constexpr int kCommitEveryStatements = 512;

bool asciiEqualsIgnoreCase(std::string_view a, std::string_view b) {
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) != std::tolower(static_cast<unsigned char>(b[i])))
            return false;
    }
    return true;
}

void checkOutcome(const QueryResult& result) {
    if (result.cancelled)
        throw std::runtime_error("操作已停止");
    if (!result.error.isEmpty())
        throw std::runtime_error(result.error.toStdString());
}

} // namespace

bool isBatchableSqlFileDml(std::string_view statement, sql::Dialect dialect) {
    if (statement.empty() || statement.size() > 65536)
        return false;
    const auto lexed = sql::lex(statement, dialect);
    bool seenFirst = false;
    for (const auto& tok : lexed.tokens) {
        if (tok.kind == sql::TokenKind::Comment)
            continue;
        const std::string_view word = statement.substr(tok.begin, tok.end - tok.begin);
        if (!seenFirst) {
            if (tok.kind != sql::TokenKind::Word)
                return false;
            if (!asciiEqualsIgnoreCase(word, "INSERT") &&
                !asciiEqualsIgnoreCase(word, "UPDATE") &&
                !asciiEqualsIgnoreCase(word, "DELETE") &&
                !asciiEqualsIgnoreCase(word, "UPSERT") &&
                !asciiEqualsIgnoreCase(word, "MERGE")) {
                return false;
            }
            seenFirst = true;
            continue;
        }
        if (tok.kind == sql::TokenKind::Word &&
            (asciiEqualsIgnoreCase(word, "RETURNING") || asciiEqualsIgnoreCase(word, "OUTPUT"))) {
            return false;
        }
    }
    return seenFirst;
}

bool supportsSqlFileBatchCommit(const ConnectionProfile& profile) {
    if (profile.http.enabled || profile.readOnly)
        return false;
    const auto d = profile.driver;
    return d == DatabaseKind::Dameng || d == DatabaseKind::Oracle || d == DatabaseKind::YashanDb ||
           d == DatabaseKind::Db2 || d == DatabaseKind::SQLite || d == DatabaseKind::DuckDb ||
           isMySqlFamily(d) || usesPostgresCompatibleSql(d) || d == DatabaseKind::SQLServer ||
           usesGaussCatalog(d);
}

SqlFileBatchRunSummary executeSqlFileStatementsBatched(
    Database& db,
    const ConnectionProfile& profile,
    std::string_view source,
    const std::vector<sql::StatementSpan>& statements,
    sql::Dialect dialect,
    const QueryLimits& resultLimits,
    bool inOuterTransaction,
    bool continueOnError,
    const Cancellation& cancel,
    const SqlFileStatementFailureCallback& onFailure,
    const SqlFileStatementProgressCallback& onProgress) {
    SqlFileBatchRunSummary summary;
    const int totalStatements = int(statements.size());
    const bool allowBatchCommit = !inOuterTransaction && supportsSqlFileBatchCommit(profile);

    struct PendingDml {
        QString sql;
        int statementLine = 1;
        int spanStartLine = 1;
        std::size_t beginOffset = 0;
    };
    std::vector<PendingDml> pending;
    pending.reserve(kMaxBatchCount);
    std::size_t pendingBytes = 0;

    bool batchTxOpen = false;
    int uncommittedInBatchTx = 0;
    bool driverSupportsBatch = true;
    QElapsedTimer progressTimer;
    progressTimer.start();
    bool firstProgress = true;

    const auto reportProgress = [&](std::size_t byteOffset, bool force) {
        if (!onProgress)
            return;
        if (force || firstProgress || progressTimer.elapsed() >= 80) {
            onProgress(byteOffset, summary.attempted, totalStatements);
            progressTimer.restart();
            firstProgress = false;
        }
    };

    const auto beginBatchTxIfNeeded = [&] {
        if (!allowBatchCommit || batchTxOpen)
            return;
        db.setAutoCommit(false);
        batchTxOpen = true;
        uncommittedInBatchTx = 0;
    };

    const auto commitBatchTx = [&](bool keepOpen, bool rollback) {
        if (!batchTxOpen)
            return;
        if (uncommittedInBatchTx > 0 || rollback) {
            const auto txRes = db.transaction(
                rollback ? TransactionAction::Rollback : TransactionAction::Commit,
                rollback ? cancellation() : cancel);
            if (!rollback && txRes.cancelled)
                summary.cancelled = true;
            else if (!rollback && !txRes.error.isEmpty() && uncommittedInBatchTx > 0 && onFailure)
                onFailure(0, {}, 0, txRes.error);
        }
        uncommittedInBatchTx = 0;
        if (!keepOpen) {
            try { db.setAutoCommit(true); } catch (...) {}
            batchTxOpen = false;
        }
    };

    const auto closeGuard = qScopeGuard([&] {
        if (batchTxOpen) {
            try { commitBatchTx(false, summary.cancelled); } catch (...) {}
        }
    });

    const auto runSingle = [&](const PendingDml& item, bool compound) {
        if (cancel && cancel->load()) {
            summary.cancelled = true;
            return false;
        }
        ++summary.attempted;
        try {
            const auto outcome = compound
                ? db.executeDefinition(item.sql, resultLimits, cancel)
                : db.execute(item.sql, resultLimits, cancel);
            if (outcome.cancelled || (cancel && cancel->load())) {
                summary.cancelled = true;
                return false;
            }
            checkOutcome(outcome);
            ++summary.succeeded;
            if (batchTxOpen)
                ++uncommittedInBatchTx;
            return true;
        } catch (const std::exception& error) {
            if (cancel && cancel->load()) {
                summary.cancelled = true;
                return false;
            }
            if (onFailure)
                onFailure(item.statementLine, item.sql, item.spanStartLine, QString::fromUtf8(error.what()));
            if (!continueOnError || !db.healthy())
                summary.stoppedOnError = true;
            return false;
        }
    };

    const auto flushPendingBatch = [&](bool endOfDmlRun) {
        if (pending.empty()) {
            if (endOfDmlRun && batchTxOpen)
                commitBatchTx(false, summary.cancelled);
            return;
        }
        const std::size_t lastOffset = pending.back().beginOffset;
        if (pending.size() == 1 && !batchTxOpen) {
            const PendingDml single = std::move(pending.front());
            pending.clear();
            pendingBytes = 0;
            reportProgress(single.beginOffset, false);
            runSingle(single, false);
            return;
        }

        beginBatchTxIfNeeded();
        bool handledByBatch = false;
        if (driverSupportsBatch) {
            QStringList batchSqls;
            batchSqls.reserve(int(pending.size()));
            for (const auto& item : pending)
                batchSqls.append(item.sql);
            const auto res = db.executeBatch(batchSqls, cancel);
            if (res.cancelled || (cancel && cancel->load())) {
                summary.cancelled = true;
                commitBatchTx(false, true);
                pending.clear();
                pendingBytes = 0;
                return;
            }
            if (!res.supported) {
                driverSupportsBatch = false;
            } else {
                handledByBatch = true;
                if (res.failedIndex < 0 && res.error.isEmpty()) {
                    const int n = int(pending.size());
                    summary.attempted += n;
                    summary.succeeded += n;
                    uncommittedInBatchTx += n;
                    if (batchTxOpen && (endOfDmlRun || uncommittedInBatchTx >= kCommitEveryStatements))
                        commitBatchTx(!endOfDmlRun, false);
                } else if (batchTxOpen) {
                    // Roll back the failed batch and replay one-by-one to pinpoint the exact failing line and SQL.
                    commitBatchTx(true, true);
                    for (const auto& item : pending) {
                        if (summary.cancelled || summary.stoppedOnError)
                            break;
                        runSingle(item, false);
                        if (batchTxOpen && uncommittedInBatchTx >= kCommitEveryStatements)
                            commitBatchTx(true, false);
                    }
                    if (batchTxOpen && (endOfDmlRun || uncommittedInBatchTx > 0 || summary.stoppedOnError))
                        commitBatchTx(!endOfDmlRun && !summary.stoppedOnError, summary.cancelled);
                } else {
                    const int total = int(pending.size());
                    const int idx = qBound(0, res.failedIndex >= 0 ? res.failedIndex : 0, total - 1);
                    const int okBefore = qBound(0, res.succeeded, idx);
                    summary.attempted += okBefore + 1;
                    summary.succeeded += okBefore;
                    if (onFailure) {
                        const QString err = res.error.isEmpty() ? QStringLiteral("批量 SQL 执行失败") : res.error;
                        onFailure(pending[std::size_t(idx)].statementLine,
                                  pending[std::size_t(idx)].sql,
                                  pending[std::size_t(idx)].spanStartLine, err);
                    }
                    if (inOuterTransaction || !continueOnError || !db.healthy()) {
                        summary.stoppedOnError = true;
                    } else {
                        for (int i = idx + 1; i < total; ++i) {
                            if (summary.cancelled || summary.stoppedOnError)
                                break;
                            runSingle(pending[std::size_t(i)], false);
                        }
                    }
                }
            }
        }
        if (!handledByBatch) {
            for (const auto& item : pending) {
                if (summary.cancelled || summary.stoppedOnError)
                    break;
                runSingle(item, false);
                if (batchTxOpen && uncommittedInBatchTx >= kCommitEveryStatements)
                    commitBatchTx(true, false);
            }
            if (batchTxOpen && endOfDmlRun)
                commitBatchTx(false, summary.cancelled);
        }
        pending.clear();
        pendingBytes = 0;
        reportProgress(lastOffset, true);
    };

    int line = 1;
    std::size_t previous = 0;
    for (const auto& span : statements) {
        if (cancel && cancel->load()) {
            summary.cancelled = true;
            break;
        }
        if (summary.stoppedOnError)
            break;
        const auto sourceSql = sql::statementSource(source, span, dialect);
        line += int(std::count(source.data() + previous, source.data() + span.begin, '\n'));
        previous = span.begin;
        const auto leading = sourceSql.find_first_not_of(" \t\r\n");
        const auto statementLine = line + int(std::count(sourceSql.begin(), sourceSql.begin() + qMin(leading, sourceSql.size()), '\n'));
        const QString statement = QString::fromUtf8(sourceSql.data(), int(sourceSql.size()));
        if (!span.compound && isBatchableSqlFileDml(sourceSql, dialect)) {
            pending.push_back(PendingDml{statement, statementLine, line, span.begin});
            pendingBytes += sourceSql.size();
            if (int(pending.size()) >= kMaxBatchCount || pendingBytes >= kMaxBatchBytes)
                flushPendingBatch(false);
        } else {
            flushPendingBatch(true);
            if (summary.cancelled || summary.stoppedOnError)
                break;
            reportProgress(span.begin, false);
            runSingle(PendingDml{statement, statementLine, line, span.begin}, span.compound);
        }
    }
    flushPendingBatch(true);
    return summary;
}

} // namespace quesail
