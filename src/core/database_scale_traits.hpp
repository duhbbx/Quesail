// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/driver_traits.hpp"

#include <QByteArray>
#include <QDate>
#include <QDateTime>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QTime>
#include <QVariant>
#include <QVector>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <sqlite3.h>
#ifdef QUESAIL_HAS_POSTGRES
#include <libpq-fe.h>
#endif
#ifdef QUESAIL_HAS_MYSQL
#include <mysql.h>
#endif

namespace quesail::detail {

inline StreamReadResult sqliteStreamQuery(sqlite3 *db,
                                          const QString &sql,
                                          int batchRows,
                                          const StreamBatchConsumer &consumer,
                                          const Cancellation &cancel) {
    StreamReadResult out;
    out.engineLabel = QStringLiteral("SQLite Streaming Cursor");
    if (!db || sql.trimmed().isEmpty() || !consumer) {
        out.supported = false;
        return out;
    }
    const QByteArray utf8 = sql.toUtf8();
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db, utf8.constData(), int(utf8.size()), &raw, nullptr) != SQLITE_OK || !raw) {
        out.supported = true;
        out.error = db ? QString::fromUtf8(sqlite3_errmsg(db)) : QString();
        return out;
    }
    struct Guard {
        sqlite3_stmt *s = nullptr;
        ~Guard() { if (s) sqlite3_finalize(s); }
    } guard{raw};

    out.supported = true;
    const int cols = sqlite3_column_count(raw);
    const int limit = qBound(1, batchRows, 10000);
    QVector<QVector<QVariant>> batch;
    batch.reserve(limit);

    while (true) {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            return out;
        }
        const int rc = sqlite3_step(raw);
        if (rc == SQLITE_DONE)
            break;
        if (rc != SQLITE_ROW) {
            out.error = QString::fromUtf8(sqlite3_errmsg(db));
            return out;
        }
        QVector<QVariant> row;
        row.reserve(cols);
        for (int c = 0; c < cols; ++c) {
            const int ct = sqlite3_column_type(raw, c);
            if (ct == SQLITE_NULL) {
                row.push_back(QVariant{});
            } else if (ct == SQLITE_INTEGER) {
                row.push_back(QVariant::fromValue<qint64>(sqlite3_column_int64(raw, c)));
            } else if (ct == SQLITE_FLOAT) {
                row.push_back(QVariant(sqlite3_column_double(raw, c)));
            } else if (ct == SQLITE_BLOB) {
                const void *ptr = sqlite3_column_blob(raw, c);
                const int n = sqlite3_column_bytes(raw, c);
                row.push_back(QVariant(QByteArray(static_cast<const char *>(ptr), n)));
            } else {
                const unsigned char *txt = sqlite3_column_text(raw, c);
                const int n = sqlite3_column_bytes(raw, c);
                row.push_back(QVariant(QString::fromUtf8(reinterpret_cast<const char *>(txt), n)));
            }
        }
        batch.push_back(std::move(row));
        ++out.rowsRead;
        if (int(batch.size()) >= limit) {
            const bool cont = consumer(batch);
            batch.clear();
            if (!cont) {
                out.cancelled = cancel && cancel->load();
                return out;
            }
        }
    }
    if (!batch.isEmpty()) {
        if (!consumer(batch) && cancel && cancel->load())
            out.cancelled = true;
    }
    return out;
}

inline std::uint64_t scaleCanonicalRowHash64(const QVector<QVariant> &row) {
    std::uint64_t h = 14695981039346656037ULL;
    constexpr std::uint64_t kPrime = 1099511628211ULL;
    auto feed = [&](const char *data, int len) {
        for (int i = 0; i < len; ++i) {
            h ^= static_cast<unsigned char>(data[i]);
            h *= kPrime;
        }
    };
    const char sep = '\x1f';
    for (int c = 0; c < int(row.size()); ++c) {
        if (c > 0) feed(&sep, 1);
        const QVariant &v = row.at(c);
        QByteArray bytes;
        if (!v.isValid() || v.isNull()) bytes = QByteArrayLiteral("\x01NULL\x01");
        else if (v.userType() == QMetaType::Bool) bytes = v.toBool() ? QByteArrayLiteral("1") : QByteArrayLiteral("0");
        else if (v.userType() == QMetaType::QByteArray) bytes = v.toByteArray().toHex();
        else if (v.userType() == QMetaType::QDateTime) bytes = v.toDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")).toUtf8();
        else if (v.userType() == QMetaType::QDate) bytes = v.toDate().toString(Qt::ISODate).toUtf8();
        else if (v.userType() == QMetaType::QTime) bytes = v.toTime().toString(QStringLiteral("HH:mm:ss")).toUtf8();
        else bytes = v.toString().toUtf8();
        feed(bytes.constData(), int(bytes.size()));
    }
    return h;
}

inline ChunkDigestResult sqliteComputeChunkDigest(sqlite3 *db,
                                                  const ChunkDigestRequest &req,
                                                  const Cancellation &cancel) {
    ChunkDigestResult out;
    out.engineLabel = QStringLiteral("FNV-1a 64-bit XOR");
    if (!db || req.qualifiedTable.trimmed().isEmpty() || req.quotedColumns.isEmpty()) {
        out.supported = false;
        return out;
    }
    QString sql = QStringLiteral("SELECT %1 FROM %2")
                      .arg(req.quotedColumns.join(QStringLiteral(", ")), req.qualifiedTable);
    if (!req.wherePredicate.trimmed().isEmpty())
        sql += QStringLiteral(" WHERE ") + req.wherePredicate;
    std::uint64_t digest = 0;
    qint64 count = 0;
    const StreamReadResult sr = sqliteStreamQuery(
        db, sql, 2000,
        [&](const QVector<QVector<QVariant>> &rows) -> bool {
            for (int r = 0; r < int(rows.size()); ++r) {
                digest ^= scaleCanonicalRowHash64(rows.at(r));
                ++count;
            }
            return !(cancel && cancel->load());
        },
        cancel);
    out.supported = sr.supported;
    out.cancelled = sr.cancelled;
    out.error = sr.error;
    out.rowCount = count;
    out.digest = digest;
    return out;
}

#ifdef QUESAIL_HAS_POSTGRES
inline StreamReadResult postgresStreamQuery(PGconn *conn,
                                            const QString &sql,
                                            int batchRows,
                                            const StreamBatchConsumer &consumer,
                                            const Cancellation &cancel) {
    StreamReadResult out;
    out.engineLabel = QStringLiteral("PostgreSQL Single-Row Mode");
    if (!conn || sql.trimmed().isEmpty() || !consumer) {
        out.supported = false;
        return out;
    }
    const QByteArray utf8 = sql.toUtf8();
    if (!PQsendQuery(conn, utf8.constData())) {
        out.supported = true;
        out.error = QString::fromUtf8(PQerrorMessage(conn));
        return out;
    }
    if (!PQsetSingleRowMode(conn)) {
        out.supported = false;
        while (PGresult *r = PQgetResult(conn)) PQclear(r);
        return out;
    }
    out.supported = true;
    const int limit = qBound(1, batchRows, 10000);
    QVector<QVector<QVariant>> batch;
    batch.reserve(limit);
    bool aborted = false;

    while (PGresult *res = PQgetResult(conn)) {
        const ExecStatusType st = PQresultStatus(res);
        if (st == PGRES_SINGLE_TUPLE) {
            if (!aborted) {
                if (cancel && cancel->load()) {
                    out.cancelled = true;
                    aborted = true;
                } else {
                    const int cols = PQnfields(res);
                    QVector<QVariant> row;
                    row.reserve(cols);
                    for (int c = 0; c < cols; ++c) {
                        if (PQgetisnull(res, 0, c))
                            row.push_back(QVariant{});
                        else
                            row.push_back(QVariant(QString::fromUtf8(PQgetvalue(res, 0, c), PQgetlength(res, 0, c))));
                    }
                    batch.push_back(std::move(row));
                    ++out.rowsRead;
                    if (int(batch.size()) >= limit) {
                        if (!consumer(batch))
                            aborted = true;
                        batch.clear();
                    }
                }
            }
        } else if (st == PGRES_FATAL_ERROR) {
            if (out.error.isEmpty())
                out.error = QString::fromUtf8(PQresultErrorMessage(res));
        }
        PQclear(res);
    }
    if (!aborted && !batch.isEmpty())
        consumer(batch);
    return out;
}

inline SnapshotToken postgresAcquireSnapshot(PGconn *conn, const Cancellation &cancel) {
    SnapshotToken tok;
    tok.engineLabel = QStringLiteral("PostgreSQL Exported Snapshot");
    if (!conn || (cancel && cancel->load()))
        return tok;
    PGresult *r1 = PQexec(conn, "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY");
    if (!r1 || PQresultStatus(r1) != PGRES_COMMAND_OK) {
        tok.supported = true;
        tok.error = r1 ? QString::fromUtf8(PQresultErrorMessage(r1)) : QString::fromUtf8(PQerrorMessage(conn));
        if (r1) PQclear(r1);
        return tok;
    }
    PQclear(r1);
    PGresult *r2 = PQexec(conn, "SELECT pg_export_snapshot(), pg_current_wal_lsn()::text");
    if (!r2 || PQresultStatus(r2) != PGRES_TUPLES_OK || PQntuples(r2) == 0) {
        tok.supported = true;
        tok.error = r2 ? QString::fromUtf8(PQresultErrorMessage(r2)) : QString::fromUtf8(PQerrorMessage(conn));
        if (r2) PQclear(r2);
        return tok;
    }
    tok.supported = true;
    tok.valid = true;
    tok.token = QString::fromUtf8(PQgetvalue(r2, 0, 0));
    if (PQnfields(r2) > 1 && !PQgetisnull(r2, 0, 1))
        tok.cdcPosition = QString::fromUtf8(PQgetvalue(r2, 0, 1));
    PQclear(r2);
    return tok;
}

inline bool postgresAttachSnapshot(PGconn *conn, const SnapshotToken &tok, QString *errorOut) {
    if (!conn || !tok.valid || tok.token.isEmpty())
        return false;
    QString esc = tok.token;
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString sql = QStringLiteral("BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY; SET TRANSACTION SNAPSHOT '%1'").arg(esc);
    const QByteArray utf8 = sql.toUtf8();
    PGresult *r = PQexec(conn, utf8.constData());
    const bool ok = r && (PQresultStatus(r) == PGRES_COMMAND_OK);
    if (!ok && errorOut)
        *errorOut = r ? QString::fromUtf8(PQresultErrorMessage(r)) : QString::fromUtf8(PQerrorMessage(conn));
    if (r) PQclear(r);
    return ok;
}

inline void postgresReleaseSnapshot(PGconn *conn) {
    if (!conn) return;
    if (PGresult *r = PQexec(conn, "COMMIT"))
        PQclear(r);
}
#endif

#ifdef QUESAIL_HAS_MYSQL
inline StreamReadResult mysqlStreamQuery(MYSQL *conn,
                                         const QString &sql,
                                         int batchRows,
                                         const StreamBatchConsumer &consumer,
                                         const Cancellation &cancel) {
    StreamReadResult out;
    out.engineLabel = QStringLiteral("MySQL mysql_use_result Streaming");
    if (!conn || sql.trimmed().isEmpty() || !consumer) {
        out.supported = false;
        return out;
    }
    const QByteArray utf8 = sql.toUtf8();
    if (mysql_real_query(conn, utf8.constData(), static_cast<unsigned long>(utf8.size())) != 0) {
        out.supported = true;
        out.error = QString::fromUtf8(mysql_error(conn));
        return out;
    }
    MYSQL_RES *res = mysql_use_result(conn);
    if (!res) {
        out.supported = true;
        out.error = QString::fromUtf8(mysql_error(conn));
        return out;
    }
    out.supported = true;
    const unsigned int cols = mysql_num_fields(res);
    const int limit = qBound(1, batchRows, 10000);
    QVector<QVector<QVariant>> batch;
    batch.reserve(limit);
    bool aborted = false;

    while (MYSQL_ROW row = mysql_fetch_row(res)) {
        if (cancel && cancel->load()) {
            out.cancelled = true;
            aborted = true;
            break;
        }
        const unsigned long *lens = mysql_fetch_lengths(res);
        QVector<QVariant> r;
        r.reserve(int(cols));
        for (unsigned int c = 0; c < cols; ++c) {
            if (!row[c])
                r.push_back(QVariant{});
            else
                r.push_back(QVariant(QString::fromUtf8(row[c], lens ? int(lens[c]) : int(std::strlen(row[c])))));
        }
        batch.push_back(std::move(r));
        ++out.rowsRead;
        if (int(batch.size()) >= limit) {
            if (!consumer(batch)) {
                aborted = true;
                break;
            }
            batch.clear();
        }
    }
    if (!aborted && !batch.isEmpty())
        consumer(batch);
    mysql_free_result(res);
    return out;
}

inline SnapshotToken mysqlAcquireSnapshot(MYSQL *conn, const Cancellation &cancel) {
    SnapshotToken tok;
    tok.engineLabel = QStringLiteral("MySQL Consistent Snapshot + GTID");
    if (!conn || (cancel && cancel->load()))
        return tok;
    if (mysql_query(conn, "START TRANSACTION WITH CONSISTENT SNAPSHOT") != 0) {
        tok.supported = true;
        tok.error = QString::fromUtf8(mysql_error(conn));
        return tok;
    }
    tok.supported = true;
    tok.valid = true;
    if (mysql_query(conn, "SELECT @@gtid_executed") == 0) {
        if (MYSQL_RES *res = mysql_store_result(conn)) {
            if (MYSQL_ROW row = mysql_fetch_row(res)) {
                if (row[0]) {
                    tok.cdcPosition = QString::fromUtf8(row[0]);
                    tok.token = tok.cdcPosition;
                }
            }
            mysql_free_result(res);
        }
    }
    if (tok.token.isEmpty())
        tok.token = QStringLiteral("consistent_snapshot");
    return tok;
}

inline void mysqlReleaseSnapshot(MYSQL *conn) {
    if (conn)
        mysql_query(conn, "COMMIT");
}
#endif

} // namespace quesail::detail
