// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/driver_traits.hpp"

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sqlite3.h>
#ifdef QUESAIL_HAS_POSTGRES
#include <libpq-fe.h>
#endif
#ifdef QUESAIL_HAS_MYSQL
#include <mysql.h>
#endif

namespace quesail::detail {

inline QString escapeSqlSingleQuoted(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return out;
}

inline BulkIngestResult sqliteTightRowIngest(sqlite3 *db,
                                             const BulkIngestRequest &req,
                                             const BulkRowProducer &producer,
                                             const Cancellation &cancel) {
    BulkIngestResult result;
    result.engineLabel = QStringLiteral("SQLite Native Prepared Loop");
    if (!db || req.qualifiedTable.trimmed().isEmpty() || req.quotedColumns.isEmpty() || !producer) {
        result.supported = false;
        return result;
    }
    const int colCount = int(req.quotedColumns.size());
    QStringList placeholders;
    placeholders.reserve(colCount);
    for (int i = 0; i < colCount; ++i)
        placeholders.append(QStringLiteral("?"));
    const QString sql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                            .arg(req.qualifiedTable,
                                 req.quotedColumns.join(QStringLiteral(", ")),
                                 placeholders.join(QStringLiteral(", ")));
    const QByteArray sqlUtf8 = sql.toUtf8();
    sqlite3_stmt *rawStmt = nullptr;
    if (sqlite3_prepare_v2(db, sqlUtf8.constData(), int(sqlUtf8.size()), &rawStmt, nullptr) != SQLITE_OK || !rawStmt) {
        result.supported = false;
        result.error = db ? QString::fromUtf8(sqlite3_errmsg(db)) : QString();
        return result;
    }
    struct StmtGuard {
        sqlite3_stmt *s = nullptr;
        ~StmtGuard() { if (s) sqlite3_finalize(s); }
    } stmtGuard{rawStmt};

    const bool ownsTx = sqlite3_get_autocommit(db) != 0;
    const auto execSimple = [db](const char *stmt) -> bool {
        char *err = nullptr;
        const int rc = sqlite3_exec(db, stmt, nullptr, nullptr, &err);
        if (err) sqlite3_free(err);
        return rc == SQLITE_OK;
    };

    if (cancel) {
        sqlite3_progress_handler(db, 1000, [](void *ptr) -> int {
            return static_cast<std::atomic_bool *>(ptr)->load() ? 1 : 0;
        }, cancel.get());
    }
    struct ProgressGuard {
        sqlite3 *handle = nullptr;
        ~ProgressGuard() { if (handle) sqlite3_progress_handler(handle, 0, nullptr, nullptr); }
    } progressGuard{cancel ? db : nullptr};

    result.supported = true;
    constexpr int kMaxBatchRows = 4096;
    constexpr int kRowsPerTx = 50000;
    qint64 rowsInTx = 0;
    bool txOpen = false;
    auto commitTx = [&]() -> bool {
        if (!ownsTx || !txOpen) return true;
        if (!execSimple("COMMIT")) {
            result.error = QString::fromUtf8(sqlite3_errmsg(db));
            execSimple("ROLLBACK");
            txOpen = false;
            return false;
        }
        txOpen = false;
        rowsInTx = 0;
        return true;
    };
    auto rollbackTx = [&]() {
        if (ownsTx && txOpen) {
            execSimple("ROLLBACK");
            txOpen = false;
        }
    };

    QVector<QVector<QVariant>> batch;
    batch.reserve(kMaxBatchRows);
    while (true) {
        if (cancel && cancel->load()) {
            rollbackTx();
            result.cancelled = true;
            return result;
        }
        batch.clear();
        if (!producer(batch, kMaxBatchRows) || batch.isEmpty())
            break;
        if (ownsTx && !txOpen) {
            if (!execSimple("BEGIN IMMEDIATE")) {
                result.error = QString::fromUtf8(sqlite3_errmsg(db));
                return result;
            }
            txOpen = true;
        }
        for (int r = 0; r < int(batch.size()); ++r) {
            if (cancel && cancel->load()) {
                rollbackTx();
                result.cancelled = true;
                return result;
            }
            const auto &row = batch.at(r);
            if (int(row.size()) != colCount) {
                rollbackTx();
                result.error = QStringLiteral("批量写入列数与目标表不一致。");
                return result;
            }
            sqlite3_reset(rawStmt);
            sqlite3_clear_bindings(rawStmt);
            for (int c = 0; c < colCount; ++c) {
                const QVariant &v = row.at(c);
                int rc = SQLITE_OK;
                const int bindIdx = c + 1;
                if (!v.isValid() || v.isNull()) {
                    rc = sqlite3_bind_null(rawStmt, bindIdx);
                } else {
                    const int t = v.userType();
                    if (t == QMetaType::QByteArray) {
                        const QByteArray b = v.toByteArray();
                        rc = sqlite3_bind_blob(rawStmt, bindIdx, b.constData(), int(b.size()), SQLITE_TRANSIENT);
                    } else if (t == QMetaType::Double || t == QMetaType::Float) {
                        rc = sqlite3_bind_double(rawStmt, bindIdx, v.toDouble());
                    } else if (t == QMetaType::Int || t == QMetaType::UInt ||
                               t == QMetaType::LongLong || t == QMetaType::Bool ||
                               (t == QMetaType::ULongLong && v.toULongLong() <= quint64(std::numeric_limits<qint64>::max()))) {
                        rc = sqlite3_bind_int64(rawStmt, bindIdx, v.toLongLong());
                    } else {
                        const QByteArray utf8 = v.toString().toUtf8();
                        rc = sqlite3_bind_text(rawStmt, bindIdx, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
                    }
                }
                if (rc != SQLITE_OK) {
                    rollbackTx();
                    result.error = QString::fromUtf8(sqlite3_errmsg(db));
                    return result;
                }
            }
            const int stepRc = sqlite3_step(rawStmt);
            if (stepRc != SQLITE_DONE) {
                rollbackTx();
                if ((cancel && cancel->load()) || stepRc == SQLITE_INTERRUPT) {
                    result.cancelled = true;
                } else {
                    result.error = QString::fromUtf8(sqlite3_errmsg(db));
                }
                return result;
            }
            ++result.rowsInserted;
            ++rowsInTx;
        }
        if (ownsTx && rowsInTx >= kRowsPerTx) {
            if (!commitTx()) return result;
        }
    }
    commitTx();
    return result;
}

#ifdef QUESAIL_HAS_POSTGRES
inline BulkIngestResult postgresCopyIn(PGconn *conn,
                                       const BulkIngestRequest &req,
                                       const BulkChunkProducer &producer,
                                       const Cancellation &cancel) {
    BulkIngestResult result;
    result.engineLabel = QStringLiteral("COPY FROM STDIN");
    if (!conn || req.qualifiedTable.trimmed().isEmpty() || req.quotedColumns.isEmpty() || !producer) {
        result.supported = false;
        return result;
    }
    const QString nullLit = escapeSqlSingleQuoted(req.nullMarker.isEmpty() ? QStringLiteral("\\N") : req.nullMarker);
    const QString copySql = QStringLiteral("COPY %1 (%2) FROM STDIN WITH (FORMAT csv, NULL '%3')")
                                .arg(req.qualifiedTable,
                                     req.quotedColumns.join(QStringLiteral(", ")),
                                     nullLit);
    const QByteArray copyUtf8 = copySql.toUtf8();
    PGresult *startRes = PQexec(conn, copyUtf8.constData());
    if (!startRes) {
        result.supported = true;
        result.error = QString::fromUtf8(PQerrorMessage(conn));
        return result;
    }
    const ExecStatusType startStatus = PQresultStatus(startRes);
    if (startStatus != PGRES_COPY_IN) {
        const QString err = QString::fromUtf8(PQresultErrorMessage(startRes));
        PQclear(startRes);
        if (err.contains(QStringLiteral("syntax error"), Qt::CaseInsensitive) ||
            err.contains(QStringLiteral("not supported"), Qt::CaseInsensitive)) {
            result.supported = false;
        } else {
            result.supported = true;
            result.error = err;
        }
        return result;
    }
    PQclear(startRes);
    result.supported = true;

    auto drainResults = [conn]() {
        while (PGresult *extra = PQgetResult(conn))
            PQclear(extra);
    };

    while (true) {
        if (cancel && cancel->load()) {
            PQputCopyEnd(conn, "cancelled");
            drainResults();
            result.cancelled = true;
            return result;
        }
        const QByteArray chunk = producer();
        if (chunk.isEmpty())
            break;
        int offset = 0;
        const int total = int(chunk.size());
        while (offset < total) {
            if (cancel && cancel->load()) {
                PQputCopyEnd(conn, "cancelled");
                drainResults();
                result.cancelled = true;
                return result;
            }
            const int slice = std::min(total - offset, 1024 * 1024);
            const int rc = PQputCopyData(conn, chunk.constData() + offset, slice);
            if (rc < 0) {
                result.error = QString::fromUtf8(PQerrorMessage(conn));
                PQputCopyEnd(conn, "client error");
                drainResults();
                return result;
            }
            offset += slice;
        }
    }

    if (PQputCopyEnd(conn, nullptr) < 0) {
        result.error = QString::fromUtf8(PQerrorMessage(conn));
        drainResults();
        return result;
    }
    PGresult *endRes = PQgetResult(conn);
    if (endRes) {
        const ExecStatusType endStatus = PQresultStatus(endRes);
        if (endStatus != PGRES_COMMAND_OK) {
            result.error = QString::fromUtf8(PQresultErrorMessage(endRes));
        } else {
            const char *tuples = PQcmdTuples(endRes);
            if (tuples && *tuples) {
                bool ok = false;
                const qint64 n = QByteArray(tuples).toLongLong(&ok);
                if (ok) result.rowsInserted = n;
            }
        }
        PQclear(endRes);
    }
    drainResults();
    return result;
}
#endif

#ifdef QUESAIL_HAS_MYSQL
struct MysqlLocalStreamState {
    BulkChunkProducer producer;
    Cancellation cancel;
    QByteArray buffer;
    int offset = 0;
    bool eof = false;
    bool cancelled = false;
    bool failed = false;
    QString error;
};

inline int mysqlLocalInfileInit(void **ptr, const char *filename, void *userdata) {
    // Reject any path other than our virtual in-memory stream token.
    if (!filename || std::strcmp(filename, "quesail_bulk_stream") != 0 || !userdata)
        return 1;
    *ptr = userdata;
    return 0;
}

inline int mysqlLocalInfileRead(void *ptr, char *buf, unsigned int bufLen) {
    auto *state = static_cast<MysqlLocalStreamState *>(ptr);
    if (!state || !buf || bufLen == 0)
        return -1;
    if (state->cancel && state->cancel->load()) {
        state->cancelled = true;
        return -1;
    }
    while (state->offset >= int(state->buffer.size())) {
        if (state->eof)
            return 0;
        if (state->cancel && state->cancel->load()) {
            state->cancelled = true;
            return -1;
        }
        state->buffer = state->producer ? state->producer() : QByteArray();
        state->offset = 0;
        if (state->buffer.isEmpty()) {
            state->eof = true;
            return 0;
        }
    }
    const int avail = int(state->buffer.size()) - state->offset;
    const int take = std::min<int>(avail, int(bufLen));
    std::memcpy(buf, state->buffer.constData() + state->offset, std::size_t(take));
    state->offset += take;
    return take;
}

inline void mysqlLocalInfileEnd(void *ptr) {
    Q_UNUSED(ptr);
}

inline int mysqlLocalInfileError(void *ptr, char *errorMsg, unsigned int errorMsgLen) {
    auto *state = static_cast<MysqlLocalStreamState *>(ptr);
    if (errorMsg && errorMsgLen > 0) {
        const QByteArray msg = (state && state->cancelled)
                                   ? QByteArrayLiteral("cancelled")
                                   : QByteArrayLiteral("stream read failed");
        const int n = std::min<int>(int(msg.size()), int(errorMsgLen) - 1);
        std::memcpy(errorMsg, msg.constData(), std::size_t(n));
        errorMsg[n] = '\0';
    }
    return state ? 1 : 0;
}

inline BulkIngestResult mysqlLoadDataLocal(MYSQL *conn,
                                           const BulkIngestRequest &req,
                                           const BulkChunkProducer &producer,
                                           const Cancellation &cancel) {
    BulkIngestResult result;
    result.engineLabel = QStringLiteral("LOAD DATA LOCAL INFILE");
    if (!conn || req.qualifiedTable.trimmed().isEmpty() || req.quotedColumns.isEmpty() || !producer) {
        result.supported = false;
        return result;
    }
    MysqlLocalStreamState state;
    state.producer = producer;
    state.cancel = cancel;
    mysql_set_local_infile_handler(conn,
                                   &mysqlLocalInfileInit,
                                   &mysqlLocalInfileRead,
                                   &mysqlLocalInfileEnd,
                                   &mysqlLocalInfileError,
                                   &state);
    struct RestoreGuard {
        MYSQL *handle = nullptr;
        ~RestoreGuard() { if (handle) mysql_set_local_infile_default(handle); }
    } restoreGuard{conn};

    const QString sql = QStringLiteral(
        "LOAD DATA LOCAL INFILE 'quesail_bulk_stream' INTO TABLE %1 "
        "CHARACTER SET utf8mb4 FIELDS TERMINATED BY ',' OPTIONALLY ENCLOSED BY '\"' "
        "ESCAPED BY '\\\\' LINES TERMINATED BY '\\n' (%2)")
        .arg(req.qualifiedTable, req.quotedColumns.join(QStringLiteral(", ")));
    const QByteArray utf8 = sql.toUtf8();
    const int rc = mysql_real_query(conn, utf8.constData(), static_cast<unsigned long>(utf8.size()));
    if (state.cancelled) {
        result.supported = true;
        result.cancelled = true;
        return result;
    }
    if (rc != 0) {
        const unsigned int code = mysql_errno(conn);
        const QString err = QString::fromUtf8(mysql_error(conn));
        const bool disabled = code == 3948 || code == 1148 || code == 2068 ||
                              err.contains(QStringLiteral("local data is disabled"), Qt::CaseInsensitive) ||
                              err.contains(QStringLiteral("not allowed with this"), Qt::CaseInsensitive) ||
                              err.contains(QStringLiteral("LOCAL INFILE"), Qt::CaseInsensitive);
        if (disabled) {
            result.supported = false;
            return result;
        }
        result.supported = true;
        result.error = err;
        return result;
    }
    result.supported = true;
    const my_ulonglong affected = mysql_affected_rows(conn);
    if (affected != static_cast<my_ulonglong>(-1))
        result.rowsInserted = static_cast<qint64>(affected);
    return result;
}
#endif

} // namespace quesail::detail
