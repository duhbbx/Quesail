// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_checkpoint_store.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QMutexLocker>

namespace quesail {
namespace {

struct StmtGuard {
    sqlite3_stmt *stmt = nullptr;
    explicit StmtGuard(sqlite3_stmt *s) : stmt(s) {}
    ~StmtGuard() {
        if (stmt) sqlite3_finalize(stmt);
    }
    StmtGuard(const StmtGuard &) = delete;
    StmtGuard &operator=(const StmtGuard &) = delete;
};

void bindText(sqlite3_stmt *s, int idx, const QString &val) {
    const QByteArray utf8 = val.toUtf8();
    sqlite3_bind_text(s, idx, utf8.constData(), int(utf8.size()), SQLITE_TRANSIENT);
}

QString colText(sqlite3_stmt *s, int col) {
    const unsigned char *p = sqlite3_column_text(s, col);
    if (!p) return {};
    return QString::fromUtf8(reinterpret_cast<const char *>(p), sqlite3_column_bytes(s, col));
}

QString nowIso() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

qint64 effectiveNowMs(qint64 nowMs) {
    return nowMs > 0 ? nowMs : QDateTime::currentMSecsSinceEpoch();
}

} // namespace

MigrationCheckpointStore::MigrationCheckpointStore() = default;

MigrationCheckpointStore::~MigrationCheckpointStore() {
    close();
}

bool MigrationCheckpointStore::execSimpleLocked(const char *sql, QString *errorOut) const {
    if (!db_) return false;
    char *err = nullptr;
    const int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &err);
    if (rc != SQLITE_OK) {
        if (errorOut) *errorOut = err ? QString::fromUtf8(err) : QString::fromUtf8(sqlite3_errmsg(db_));
        if (err) sqlite3_free(err);
        return false;
    }
    return true;
}

bool MigrationCheckpointStore::open(const QString &dbPath, QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
    if (dbPath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("检查点数据库路径不能为空。");
        return false;
    }
    const QFileInfo fi(dbPath);
    if (!fi.dir().exists() && !QDir().mkpath(fi.dir().absolutePath())) {
        if (errorOut) *errorOut = QStringLiteral("无法创建检查点数据库目录。");
        return false;
    }
    const QByteArray pathUtf8 = dbPath.toUtf8();
    if (sqlite3_open_v2(pathUtf8.constData(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = db_ ? QString::fromUtf8(sqlite3_errmsg(db_)) : QStringLiteral("无法打开 SQLite 检查点数据库。");
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return false;
    }
    dbPath_ = dbPath;
    sqlite3_busy_timeout(db_, 5000);
    if (!execSimpleLocked("PRAGMA journal_mode=WAL;", errorOut) ||
        !execSimpleLocked("PRAGMA synchronous=NORMAL;", errorOut) ||
        !ensureSchema(errorOut)) {
        sqlite3_close(db_);
        db_ = nullptr;
        return false;
    }
    return true;
}

void MigrationCheckpointStore::close() {
    QMutexLocker lock(&mutex_);
    if (db_) {
        sqlite3_close(db_);
        db_ = nullptr;
    }
}

bool MigrationCheckpointStore::isOpen() const {
    QMutexLocker lock(&mutex_);
    return db_ != nullptr;
}

bool MigrationCheckpointStore::ensureSchema(QString *errorOut) {
    const char *ddl =
        "CREATE TABLE IF NOT EXISTS migration_tasks ("
        "  task_id TEXT PRIMARY KEY,"
        "  source_profile_id TEXT,"
        "  target_profile_id TEXT,"
        "  snapshot_token TEXT,"
        "  cdc_cursor TEXT,"
        "  availability_mode TEXT,"
        "  status TEXT,"
        "  updated_at TEXT"
        ");"
        "CREATE TABLE IF NOT EXISTS migration_chunks ("
        "  task_id TEXT NOT NULL,"
        "  chunk_id TEXT NOT NULL,"
        "  table_key TEXT NOT NULL,"
        "  shard_index INTEGER NOT NULL DEFAULT 0,"
        "  predicate_sql TEXT,"
        "  split_column TEXT,"
        "  range_lo TEXT,"
        "  range_hi TEXT,"
        "  cursor_pk_json TEXT,"
        "  state TEXT NOT NULL DEFAULT 'pending',"
        "  migrated_rows INTEGER NOT NULL DEFAULT 0,"
        "  has_src_digest INTEGER NOT NULL DEFAULT 0,"
        "  src_digest INTEGER NOT NULL DEFAULT 0,"
        "  src_digest_rows INTEGER NOT NULL DEFAULT 0,"
        "  has_dst_digest INTEGER NOT NULL DEFAULT 0,"
        "  dst_digest INTEGER NOT NULL DEFAULT 0,"
        "  dst_digest_rows INTEGER NOT NULL DEFAULT 0,"
        "  worker_id TEXT,"
        "  lease_until_ms INTEGER NOT NULL DEFAULT 0,"
        "  retries INTEGER NOT NULL DEFAULT 0,"
        "  error_msg TEXT,"
        "  updated_at TEXT,"
        "  PRIMARY KEY (task_id, chunk_id)"
        ");"
        "CREATE INDEX IF NOT EXISTS idx_migration_chunks_claim "
        "ON migration_chunks (task_id, state, lease_until_ms, shard_index);";
    return execSimpleLocked(ddl, errorOut);
}

bool MigrationCheckpointStore::upsertTask(const MigrationCheckpointTaskRow &task, QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql =
        "INSERT INTO migration_tasks (task_id, source_profile_id, target_profile_id, "
        "snapshot_token, cdc_cursor, availability_mode, status, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(task_id) DO UPDATE SET "
        "source_profile_id=excluded.source_profile_id, "
        "target_profile_id=excluded.target_profile_id, "
        "snapshot_token=excluded.snapshot_token, "
        "cdc_cursor=excluded.cdc_cursor, "
        "availability_mode=excluded.availability_mode, "
        "status=excluded.status, "
        "updated_at=excluded.updated_at";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    bindText(raw, 1, task.taskId);
    bindText(raw, 2, task.sourceProfileId);
    bindText(raw, 3, task.targetProfileId);
    bindText(raw, 4, task.snapshotToken);
    bindText(raw, 5, task.cdcCursor);
    bindText(raw, 6, task.availabilityMode);
    bindText(raw, 7, task.status);
    bindText(raw, 8, task.updatedAt.isEmpty() ? nowIso() : task.updatedAt);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return true;
}

std::optional<MigrationCheckpointTaskRow> MigrationCheckpointStore::loadTask(const QString &taskId) const {
    QMutexLocker lock(&mutex_);
    if (!db_) return std::nullopt;
    const char *sql =
        "SELECT task_id, source_profile_id, target_profile_id, snapshot_token, "
        "cdc_cursor, availability_mode, status, updated_at "
        "FROM migration_tasks WHERE task_id = ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK)
        return std::nullopt;
    StmtGuard g(raw);
    bindText(raw, 1, taskId);
    if (sqlite3_step(raw) != SQLITE_ROW)
        return std::nullopt;
    MigrationCheckpointTaskRow row;
    row.taskId = colText(raw, 0);
    row.sourceProfileId = colText(raw, 1);
    row.targetProfileId = colText(raw, 2);
    row.snapshotToken = colText(raw, 3);
    row.cdcCursor = colText(raw, 4);
    row.availabilityMode = colText(raw, 5);
    row.status = colText(raw, 6);
    row.updatedAt = colText(raw, 7);
    return row;
}

bool MigrationCheckpointStore::updateTaskCursor(const QString &taskId,
                                                const QString &snapshotToken,
                                                const QString &cdcCursor,
                                                const QString &status,
                                                QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql =
        "UPDATE migration_tasks SET snapshot_token = ?, cdc_cursor = ?, status = ?, updated_at = ? "
        "WHERE task_id = ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    bindText(raw, 1, snapshotToken);
    bindText(raw, 2, cdcCursor);
    bindText(raw, 3, status);
    bindText(raw, 4, nowIso());
    bindText(raw, 5, taskId);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return true;
}

bool MigrationCheckpointStore::saveShards(const QString &taskId,
                                          const QVector<MigrationShard> &shards,
                                          bool skipExisting,
                                          QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    if (!execSimpleLocked("BEGIN IMMEDIATE", errorOut))
        return false;
    const char *sql = skipExisting
                          ? "INSERT OR IGNORE INTO migration_chunks "
                            "(task_id, chunk_id, table_key, shard_index, predicate_sql, split_column, "
                            "range_lo, range_hi, state, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'pending', ?)"
                          : "INSERT INTO migration_chunks "
                            "(task_id, chunk_id, table_key, shard_index, predicate_sql, split_column, "
                            "range_lo, range_hi, state, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'pending', ?) "
                            "ON CONFLICT(task_id, chunk_id) DO UPDATE SET "
                            "predicate_sql=excluded.predicate_sql, split_column=excluded.split_column, "
                            "range_lo=excluded.range_lo, range_hi=excluded.range_hi, updated_at=excluded.updated_at";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        execSimpleLocked("ROLLBACK", nullptr);
        return false;
    }
    StmtGuard g(raw);
    const QString ts = nowIso();
    for (int i = 0; i < int(shards.size()); ++i) {
        const auto &sh = shards.at(i);
        sqlite3_reset(raw);
        sqlite3_clear_bindings(raw);
        bindText(raw, 1, taskId);
        bindText(raw, 2, sh.chunkId);
        bindText(raw, 3, sh.tableKey);
        sqlite3_bind_int(raw, 4, sh.shardIndex);
        bindText(raw, 5, sh.predicateSql);
        bindText(raw, 6, sh.splitColumn);
        bindText(raw, 7, sh.rangeLo);
        bindText(raw, 8, sh.rangeHi);
        bindText(raw, 9, ts);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
            execSimpleLocked("ROLLBACK", nullptr);
            return false;
        }
    }
    return execSimpleLocked("COMMIT", errorOut);
}

std::optional<MigrationCheckpointChunkRow> MigrationCheckpointStore::claimNextPendingChunk(
    const QString &taskId,
    const QString &workerId,
    qint64 leaseMs,
    qint64 nowMs,
    QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return std::nullopt;
    const qint64 now = effectiveNowMs(nowMs);
    const qint64 leaseUntil = now + qMax<qint64>(1000, leaseMs);
    if (!execSimpleLocked("BEGIN IMMEDIATE", errorOut))
        return std::nullopt;

    const char *pickSql =
        "SELECT chunk_id, table_key, shard_index, predicate_sql, split_column, range_lo, range_hi, "
        "cursor_pk_json, migrated_rows, retries "
        "FROM migration_chunks "
        "WHERE task_id = ? AND (state = 'pending' OR (state = 'claimed' AND lease_until_ms < ?)) "
        "ORDER BY shard_index ASC, chunk_id ASC LIMIT 1";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, pickSql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        execSimpleLocked("ROLLBACK", nullptr);
        return std::nullopt;
    }
    StmtGuard gPick(raw);
    bindText(raw, 1, taskId);
    sqlite3_bind_int64(raw, 2, now);
    if (sqlite3_step(raw) != SQLITE_ROW) {
        execSimpleLocked("COMMIT", nullptr);
        return std::nullopt;
    }

    MigrationCheckpointChunkRow row;
    row.taskId = taskId;
    row.chunkId = colText(raw, 0);
    row.tableKey = colText(raw, 1);
    row.shardIndex = sqlite3_column_int(raw, 2);
    row.predicateSql = colText(raw, 3);
    row.splitColumn = colText(raw, 4);
    row.rangeLo = colText(raw, 5);
    row.rangeHi = colText(raw, 6);
    row.cursorPkJson = colText(raw, 7);
    row.migratedRows = sqlite3_column_int64(raw, 8);
    row.retries = sqlite3_column_int(raw, 9);
    row.state = QStringLiteral("claimed");
    row.workerId = workerId;
    row.leaseUntilMs = leaseUntil;
    row.updatedAt = nowIso();

    const char *updSql =
        "UPDATE migration_chunks SET state = 'claimed', worker_id = ?, lease_until_ms = ?, updated_at = ? "
        "WHERE task_id = ? AND chunk_id = ?";
    sqlite3_stmt *rawUpd = nullptr;
    if (sqlite3_prepare_v2(db_, updSql, -1, &rawUpd, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        execSimpleLocked("ROLLBACK", nullptr);
        return std::nullopt;
    }
    StmtGuard gUpd(rawUpd);
    bindText(rawUpd, 1, workerId);
    sqlite3_bind_int64(rawUpd, 2, leaseUntil);
    bindText(rawUpd, 3, row.updatedAt);
    bindText(rawUpd, 4, taskId);
    bindText(rawUpd, 5, row.chunkId);
    if (sqlite3_step(rawUpd) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        execSimpleLocked("ROLLBACK", nullptr);
        return std::nullopt;
    }
    if (!execSimpleLocked("COMMIT", errorOut))
        return std::nullopt;
    return row;
}

bool MigrationCheckpointStore::renewLease(const QString &taskId,
                                          const QString &chunkId,
                                          const QString &workerId,
                                          qint64 leaseMs,
                                          qint64 nowMs,
                                          QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql =
        "UPDATE migration_chunks SET lease_until_ms = ?, updated_at = ? "
        "WHERE task_id = ? AND chunk_id = ? AND worker_id = ? AND state = 'claimed'";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    sqlite3_bind_int64(raw, 1, effectiveNowMs(nowMs) + qMax<qint64>(1000, leaseMs));
    bindText(raw, 2, nowIso());
    bindText(raw, 3, taskId);
    bindText(raw, 4, chunkId);
    bindText(raw, 5, workerId);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return sqlite3_changes(db_) > 0;
}

bool MigrationCheckpointStore::updateChunkProgress(const QString &taskId,
                                                   const QString &chunkId,
                                                   qint64 migratedRows,
                                                   const QString &cursorPkJson,
                                                   QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql =
        "UPDATE migration_chunks SET migrated_rows = ?, cursor_pk_json = ?, updated_at = ? "
        "WHERE task_id = ? AND chunk_id = ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    sqlite3_bind_int64(raw, 1, migratedRows);
    bindText(raw, 2, cursorPkJson);
    bindText(raw, 3, nowIso());
    bindText(raw, 4, taskId);
    bindText(raw, 5, chunkId);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return true;
}

bool MigrationCheckpointStore::markChunkCompleted(const QString &taskId,
                                                  const QString &chunkId,
                                                  qint64 migratedRows,
                                                  QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql =
        "UPDATE migration_chunks SET state = 'completed', migrated_rows = ?, error_msg = '', "
        "lease_until_ms = 0, updated_at = ? WHERE task_id = ? AND chunk_id = ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    sqlite3_bind_int64(raw, 1, migratedRows);
    bindText(raw, 2, nowIso());
    bindText(raw, 3, taskId);
    bindText(raw, 4, chunkId);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return true;
}

bool MigrationCheckpointStore::markChunkFailed(const QString &taskId,
                                               const QString &chunkId,
                                               const QString &errorMsg,
                                               bool requeue,
                                               QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql = requeue
                          ? "UPDATE migration_chunks SET state = 'pending', retries = retries + 1, "
                            "worker_id = '', lease_until_ms = 0, error_msg = ?, updated_at = ? "
                            "WHERE task_id = ? AND chunk_id = ?"
                          : "UPDATE migration_chunks SET state = 'failed', retries = retries + 1, "
                            "lease_until_ms = 0, error_msg = ?, updated_at = ? "
                            "WHERE task_id = ? AND chunk_id = ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    bindText(raw, 1, errorMsg);
    bindText(raw, 2, nowIso());
    bindText(raw, 3, taskId);
    bindText(raw, 4, chunkId);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return true;
}

bool MigrationCheckpointStore::recordChunkDigests(const QString &taskId,
                                                  const QString &chunkId,
                                                  qint64 srcRows,
                                                  std::uint64_t srcDigest,
                                                  qint64 dstRows,
                                                  std::uint64_t dstDigest,
                                                  QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    const char *sql =
        "UPDATE migration_chunks SET has_src_digest = 1, src_digest = ?, src_digest_rows = ?, "
        "has_dst_digest = 1, dst_digest = ?, dst_digest_rows = ?, updated_at = ? "
        "WHERE task_id = ? AND chunk_id = ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    StmtGuard g(raw);
    sqlite3_bind_int64(raw, 1, static_cast<qint64>(srcDigest));
    sqlite3_bind_int64(raw, 2, srcRows);
    sqlite3_bind_int64(raw, 3, static_cast<qint64>(dstDigest));
    sqlite3_bind_int64(raw, 4, dstRows);
    bindText(raw, 5, nowIso());
    bindText(raw, 6, taskId);
    bindText(raw, 7, chunkId);
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return false;
    }
    return true;
}

bool MigrationCheckpointStore::splitChunkIntoTwo(const QString &taskId,
                                                 const QString &parentChunkId,
                                                 const MigrationShard &leftChild,
                                                 const MigrationShard &rightChild,
                                                 QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return false;
    if (!execSimpleLocked("BEGIN IMMEDIATE", errorOut))
        return false;
    const QString ts = nowIso();
    {
        const char *updParent =
            "UPDATE migration_chunks SET state = 'split', lease_until_ms = 0, updated_at = ? "
            "WHERE task_id = ? AND chunk_id = ?";
        sqlite3_stmt *raw = nullptr;
        if (sqlite3_prepare_v2(db_, updParent, -1, &raw, nullptr) != SQLITE_OK) {
            if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
            execSimpleLocked("ROLLBACK", nullptr);
            return false;
        }
        StmtGuard g(raw);
        bindText(raw, 1, ts);
        bindText(raw, 2, taskId);
        bindText(raw, 3, parentChunkId);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
            execSimpleLocked("ROLLBACK", nullptr);
            return false;
        }
    }
    const char *ins =
        "INSERT INTO migration_chunks "
        "(task_id, chunk_id, table_key, shard_index, predicate_sql, split_column, "
        "range_lo, range_hi, state, updated_at) VALUES (?, ?, ?, ?, ?, ?, ?, ?, 'pending', ?)";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, ins, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        execSimpleLocked("ROLLBACK", nullptr);
        return false;
    }
    StmtGuard gIns(raw);
    const QVector<MigrationShard> children{leftChild, rightChild};
    for (int i = 0; i < int(children.size()); ++i) {
        const auto &ch = children.at(i);
        sqlite3_reset(raw);
        sqlite3_clear_bindings(raw);
        bindText(raw, 1, taskId);
        bindText(raw, 2, ch.chunkId);
        bindText(raw, 3, ch.tableKey);
        sqlite3_bind_int(raw, 4, ch.shardIndex);
        bindText(raw, 5, ch.predicateSql);
        bindText(raw, 6, ch.splitColumn);
        bindText(raw, 7, ch.rangeLo);
        bindText(raw, 8, ch.rangeHi);
        bindText(raw, 9, ts);
        if (sqlite3_step(raw) != SQLITE_DONE) {
            if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
            execSimpleLocked("ROLLBACK", nullptr);
            return false;
        }
    }
    return execSimpleLocked("COMMIT", errorOut);
}

int MigrationCheckpointStore::reclaimExpiredLeases(const QString &taskId,
                                                   qint64 nowMs,
                                                   QString *errorOut) {
    QMutexLocker lock(&mutex_);
    if (!db_) return 0;
    const char *sql =
        "UPDATE migration_chunks SET state = 'pending', worker_id = '', lease_until_ms = 0, "
        "retries = retries + 1, updated_at = ? "
        "WHERE task_id = ? AND state = 'claimed' AND lease_until_ms > 0 AND lease_until_ms < ?";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return 0;
    }
    StmtGuard g(raw);
    bindText(raw, 1, nowIso());
    bindText(raw, 2, taskId);
    sqlite3_bind_int64(raw, 3, effectiveNowMs(nowMs));
    if (sqlite3_step(raw) != SQLITE_DONE) {
        if (errorOut) *errorOut = QString::fromUtf8(sqlite3_errmsg(db_));
        return 0;
    }
    return sqlite3_changes(db_);
}

QVector<MigrationCheckpointChunkRow> MigrationCheckpointStore::listChunks(const QString &taskId,
                                                                          const QString &tableKey) const {
    QMutexLocker lock(&mutex_);
    QVector<MigrationCheckpointChunkRow> out;
    if (!db_) return out;
    const bool filterTable = !tableKey.trimmed().isEmpty();
    const char *sql = filterTable
                          ? "SELECT chunk_id, table_key, shard_index, predicate_sql, split_column, "
                            "range_lo, range_hi, cursor_pk_json, state, migrated_rows, has_src_digest, "
                            "src_digest, src_digest_rows, has_dst_digest, dst_digest, dst_digest_rows, "
                            "worker_id, lease_until_ms, retries, error_msg, updated_at "
                            "FROM migration_chunks WHERE task_id = ? AND table_key = ? "
                            "ORDER BY shard_index ASC, chunk_id ASC"
                          : "SELECT chunk_id, table_key, shard_index, predicate_sql, split_column, "
                            "range_lo, range_hi, cursor_pk_json, state, migrated_rows, has_src_digest, "
                            "src_digest, src_digest_rows, has_dst_digest, dst_digest, dst_digest_rows, "
                            "worker_id, lease_until_ms, retries, error_msg, updated_at "
                            "FROM migration_chunks WHERE task_id = ? "
                            "ORDER BY table_key ASC, shard_index ASC, chunk_id ASC";
    sqlite3_stmt *raw = nullptr;
    if (sqlite3_prepare_v2(db_, sql, -1, &raw, nullptr) != SQLITE_OK)
        return out;
    StmtGuard g(raw);
    bindText(raw, 1, taskId);
    if (filterTable)
        bindText(raw, 2, tableKey);
    while (sqlite3_step(raw) == SQLITE_ROW) {
        MigrationCheckpointChunkRow r;
        r.taskId = taskId;
        r.chunkId = colText(raw, 0);
        r.tableKey = colText(raw, 1);
        r.shardIndex = sqlite3_column_int(raw, 2);
        r.predicateSql = colText(raw, 3);
        r.splitColumn = colText(raw, 4);
        r.rangeLo = colText(raw, 5);
        r.rangeHi = colText(raw, 6);
        r.cursorPkJson = colText(raw, 7);
        r.state = colText(raw, 8);
        r.migratedRows = sqlite3_column_int64(raw, 9);
        r.hasSrcDigest = sqlite3_column_int(raw, 10) != 0;
        r.srcDigest = static_cast<std::uint64_t>(sqlite3_column_int64(raw, 11));
        r.srcDigestRows = sqlite3_column_int64(raw, 12);
        r.hasDstDigest = sqlite3_column_int(raw, 13) != 0;
        r.dstDigest = static_cast<std::uint64_t>(sqlite3_column_int64(raw, 14));
        r.dstDigestRows = sqlite3_column_int64(raw, 15);
        r.workerId = colText(raw, 16);
        r.leaseUntilMs = sqlite3_column_int64(raw, 17);
        r.retries = sqlite3_column_int(raw, 18);
        r.errorMsg = colText(raw, 19);
        r.updatedAt = colText(raw, 20);
        out.push_back(std::move(r));
    }
    return out;
}

} // namespace quesail
