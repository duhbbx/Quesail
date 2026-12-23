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

constexpr int kMaxBatchCount = 500;
constexpr std::size_t kMaxBatchBytes = 1024 * 1024;
constexpr int kCommitEveryStatements = 1000;
constexpr int kCoalesceMaxRows = 100;
constexpr int kCoalesceMaxBytes = 64 * 1024;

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

bool supportsMultiRowValuesInsert(DatabaseKind kind) {
    return kind == DatabaseKind::Dameng || isMySqlFamily(kind) || usesPostgresCompatibleSql(kind) ||
           kind == DatabaseKind::SQLServer || kind == DatabaseKind::SQLite ||
           kind == DatabaseKind::DuckDb || kind == DatabaseKind::ClickHouse;
}

namespace {
bool trySplitSimpleSingleRowInsert(const QByteArray& utf8Sql,
                                   sql::Dialect dialect,
                                   QByteArray* prefixOut,
                                   QByteArray* tupleOut) {
    const std::string_view src(utf8Sql.constData(), std::size_t(utf8Sql.size()));
    const auto lexed = sql::lex(src, dialect);
    std::vector<sql::Token> toks;
    toks.reserve(lexed.tokens.size());
    for (const auto& t : lexed.tokens) {
        if (t.kind != sql::TokenKind::Comment)
            toks.push_back(t);
    }
    if (toks.size() < 6)
        return false;
    auto tokText = [&](const sql::Token& t) {
        return src.substr(t.begin, t.end - t.begin);
    };
    if (toks[0].kind != sql::TokenKind::Word || !asciiEqualsIgnoreCase(tokText(toks[0]), "INSERT"))
        return false;
    if (toks[1].kind != sql::TokenKind::Word || !asciiEqualsIgnoreCase(tokText(toks[1]), "INTO"))
        return false;

    int parenDepth = 0;
    std::size_t valuesIdx = toks.size();
    for (std::size_t i = 2; i < toks.size(); ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") ++parenDepth;
            else if (sym == ")" && parenDepth > 0) --parenDepth;
            continue;
        }
        if (parenDepth == 0 && t.kind == sql::TokenKind::Word &&
            asciiEqualsIgnoreCase(tokText(t), "VALUES")) {
            valuesIdx = i;
            break;
        }
    }
    if (valuesIdx + 2 >= toks.size())
        return false;
    const auto& openTok = toks[valuesIdx + 1];
    if (openTok.kind != sql::TokenKind::Symbol || tokText(openTok) != "(")
        return false;

    parenDepth = 1;
    std::size_t closeIdx = toks.size();
    for (std::size_t i = valuesIdx + 2; i < toks.size(); ++i) {
        const auto& t = toks[i];
        if (t.kind == sql::TokenKind::Symbol) {
            const auto sym = tokText(t);
            if (sym == "(") {
                ++parenDepth;
            } else if (sym == ")") {
                --parenDepth;
                if (parenDepth == 0) {
                    closeIdx = i;
                    break;
                }
            }
        }
    }
    if (closeIdx >= toks.size())
        return false;
    for (std::size_t i = closeIdx + 1; i < toks.size(); ++i) {
        if (i + 1 == toks.size() && toks[i].kind == sql::TokenKind::Symbol && tokText(toks[i]) == ";")
            continue;
        return false;
    }
    const auto& closeTok = toks[closeIdx];
    *prefixOut = utf8Sql.left(int(openTok.begin)).trimmed();
    *tupleOut = utf8Sql.mid(int(openTok.begin), int(closeTok.end - openTok.begin));
    return !prefixOut->isEmpty() && !tupleOut->isEmpty();
}
} // namespace

QStringList coalesceSingleRowInserts(const QStringList& statements,
                                     sql::Dialect dialect,
                                     int maxRowsPerStmt,
                                     int maxBytesPerStmt) {
    if (statements.size() < 2 || maxRowsPerStmt <= 1)
        return statements;
    const int rowCap = qMax(1, maxRowsPerStmt);
    const int byteCap = qMax(256, maxBytesPerStmt);

    QStringList out;
    out.reserve(statements.size());

    QByteArray groupPrefix;
    QStringList groupOriginals;
    QVector<QByteArray> groupTuples;
    int groupBytes = 0;

    const auto flushGroup = [&] {
        if (groupTuples.isEmpty())
            return;
        if (groupTuples.size() == 1) {
            out.append(groupOriginals.front());
        } else {
            QByteArray merged;
            merged.reserve(groupBytes + 16);
            merged += groupPrefix;
            merged += '\n';
            for (int i = 0; i < groupTuples.size(); ++i) {
                merged += groupTuples.at(i);
                if (i + 1 < groupTuples.size())
                    merged += ",\n";
            }
            out.append(QString::fromUtf8(merged));
        }
        groupPrefix.clear();
        groupOriginals.clear();
        groupTuples.clear();
        groupBytes = 0;
    };

    for (const QString& stmt : statements) {
        const QByteArray utf8 = stmt.toUtf8();
        QByteArray prefix, tuple;
        if (trySplitSimpleSingleRowInsert(utf8, dialect, &prefix, &tuple)) {
            if (!groupTuples.isEmpty() &&
                (prefix != groupPrefix || groupTuples.size() >= rowCap ||
                 groupBytes + tuple.size() + 2 > byteCap)) {
                flushGroup();
            }
            if (groupTuples.isEmpty()) {
                groupPrefix = prefix;
                groupBytes = prefix.size() + 1;
            }
            groupOriginals.append(stmt);
            groupTuples.append(tuple);
            groupBytes += tuple.size() + 2;
        } else {
            flushGroup();
            out.append(stmt);
        }
    }
    flushGroup();
    return out;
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
    bool allowCoalesce = supportsMultiRowValuesInsert(profile.driver);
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
            const QStringList coalesced = (allowCoalesce && batchSqls.size() >= 2)
                ? coalesceSingleRowInserts(batchSqls, dialect, kCoalesceMaxRows, kCoalesceMaxBytes)
                : batchSqls;
            const bool usedCoalesce = coalesced.size() < batchSqls.size();
            const QStringList& toSend = usedCoalesce ? coalesced : batchSqls;
            const auto res = db.executeBatch(toSend, cancel);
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
                    int replayFailures = 0;
                    for (const auto& item : pending) {
                        if (summary.cancelled || summary.stoppedOnError)
                            break;
                        const bool ok = runSingle(item, false);
                        if (!ok && !summary.cancelled)
                            ++replayFailures;
                        if (batchTxOpen && uncommittedInBatchTx >= kCommitEveryStatements)
                            commitBatchTx(true, false);
                    }
                    // Self-heal: if target rejected multi-row VALUES syntax while every single row succeeded, disable coalescing.
                    if (usedCoalesce && !summary.cancelled && replayFailures == 0)
                        allowCoalesce = false;
                    if (batchTxOpen && (endOfDmlRun || uncommittedInBatchTx > 0 || summary.stoppedOnError))
                        commitBatchTx(!endOfDmlRun && !summary.stoppedOnError, summary.cancelled);
                } else {
                    const int total = int(pending.size());
                    const int idx = usedCoalesce ? 0 : qBound(0, res.failedIndex >= 0 ? res.failedIndex : 0, total - 1);
                    const int okBefore = usedCoalesce ? 0 : qBound(0, res.succeeded, idx);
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
