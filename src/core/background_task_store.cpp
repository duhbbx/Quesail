// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "background_task_store_internal.hpp"
#include "quesail/app_logger.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <chrono>
#include <memory>
#include <sqlite3.h>
#include <stdexcept>
#include <thread>

namespace quesail {
namespace {
constexpr int kBusyTimeoutMs = 5000;

struct BusyError final : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void checkSqlite(int rc, sqlite3* db) {
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED)
        throw BusyError(db ? sqlite3_errmsg(db) : "SQLite busy");
    if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)
        throw std::runtime_error(db ? sqlite3_errmsg(db) : "SQLite error");
}

template <typename Fn>
auto retryBusy(Fn&& fn) {
    for (int attempt = 0;; ++attempt) {
        try {
            return fn();
        } catch (const BusyError&) {
            if (attempt >= 6) throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(15 * (attempt + 1)));
        }
    }
}

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

void execSql(sqlite3* db, const char* sql) {
    char* error = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    if (error) sqlite3_free(error);
    checkSqlite(rc, db);
}

struct Statement {
    sqlite3* db;
    sqlite3_stmt* s = nullptr;
    Statement(sqlite3* db, const char* sql) : db(db) {
        checkSqlite(sqlite3_prepare_v2(db, sql, -1, &s, nullptr), db);
    }
    ~Statement() { sqlite3_finalize(s); }
    void text(int n, const QString& value) {
        const QByteArray bytes = value.toUtf8();
        checkSqlite(sqlite3_bind_text(s, n, bytes.constData(), bytes.size(), SQLITE_TRANSIENT), db);
    }
    void int64(int n, qint64 value) {
        checkSqlite(sqlite3_bind_int64(s, n, value), db);
    }
    void integer(int n, int value) {
        checkSqlite(sqlite3_bind_int(s, n, value), db);
    }
    bool stepRow() {
        const int rc = sqlite3_step(s);
        checkSqlite(rc, db);
        return rc == SQLITE_ROW;
    }
    void stepDone() {
        const int rc = sqlite3_step(s);
        checkSqlite(rc, db);
    }
    QString colText(int n) const {
        const unsigned char* raw = sqlite3_column_text(s, n);
        const int len = sqlite3_column_bytes(s, n);
        return raw && len > 0 ? QString::fromUtf8(reinterpret_cast<const char*>(raw), len) : QString{};
    }
    qint64 colInt64(int n) const { return sqlite3_column_int64(s, n); }
    int colInt(int n) const { return sqlite3_column_int(s, n); }
};

template <typename Fn>
void withWriteTx(sqlite3* db, Fn&& fn) {
    execSql(db, "BEGIN IMMEDIATE");
    try {
        fn();
        execSql(db, "COMMIT");
    } catch (...) {
        try {
            if (!sqlite3_get_autocommit(db)) execSql(db, "ROLLBACK");
        } catch (...) {
        }
        throw;
    }
}

SqliteHandle openTaskDb(const QString& dbPath) {
    if (dbPath.trimmed().isEmpty())
        throw std::runtime_error("Background task store path is empty");
    if (QFileInfo(dbPath).isSymLink())
        throw std::runtime_error("Background task store cannot be a symlink");
    if (!QDir().mkpath(QFileInfo(dbPath).absolutePath()))
        throw std::runtime_error("Failed to create background task store directory");

    sqlite3* raw = nullptr;
    const QByteArray encoded = QFile::encodeName(dbPath);
    const int rc = sqlite3_open_v2(encoded.constData(), &raw,
                                   SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX,
                                   nullptr);
    SqliteHandle handle(raw, &sqlite3_close);
    checkSqlite(rc, raw);
    sqlite3_busy_timeout(raw, kBusyTimeoutMs);
    execSql(raw, "PRAGMA synchronous=NORMAL; PRAGMA secure_delete=ON;");

    QString journalMode;
    {
        Statement s(raw, "PRAGMA journal_mode");
        if (s.stepRow()) journalMode = s.colText(0).toLower();
    }
    bool schemaMissing = false;
    bool hasOriginKindCol = false;
    bool hasOriginPayloadCol = false;
    {
        Statement s(raw, "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='background_tasks'");
        if (s.stepRow()) schemaMissing = s.colInt(0) < 1;
    }
    if (!schemaMissing) {
        Statement s(raw, "PRAGMA table_info(background_tasks)");
        while (s.stepRow()) {
            const QString col = s.colText(1).toLower();
            if (col == QLatin1String("origin_kind")) hasOriginKindCol = true;
            else if (col == QLatin1String("origin_payload_json")) hasOriginPayloadCol = true;
        }
    }
    const bool needsMigration = !schemaMissing && (!hasOriginKindCol || !hasOriginPayloadCol);
    if (journalMode != QLatin1String("wal") || schemaMissing || needsMigration) {
        QFile::setPermissions(dbPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        retryBusy([&] {
            if (journalMode != QLatin1String("wal")) {
                execSql(raw, "PRAGMA journal_mode=WAL;");
                journalMode = QStringLiteral("wal");
            }
            if (schemaMissing) {
                withWriteTx(raw, [&] {
                    execSql(raw,
                            "CREATE TABLE IF NOT EXISTS background_tasks ("
                            "id TEXT PRIMARY KEY,"
                            "title TEXT NOT NULL,"
                            "scope TEXT NOT NULL DEFAULT '',"
                            "resource TEXT NOT NULL DEFAULT '',"
                            "output_path TEXT NOT NULL DEFAULT '',"
                            "state INTEGER NOT NULL DEFAULT 0,"
                            "progress_done INTEGER NOT NULL DEFAULT 0,"
                            "progress_total INTEGER NOT NULL DEFAULT 0,"
                            "progress_unit INTEGER NOT NULL DEFAULT 0,"
                            "progress_phase TEXT NOT NULL DEFAULT '',"
                            "detail TEXT NOT NULL DEFAULT '',"
                            "error TEXT NOT NULL DEFAULT '',"
                            "artifacts_json TEXT NOT NULL DEFAULT '[]',"
                            "submitted_at_ms INTEGER NOT NULL,"
                            "finished_at_ms INTEGER NOT NULL DEFAULT 0,"
                            "origin_kind TEXT NOT NULL DEFAULT '',"
                            "origin_payload_json TEXT NOT NULL DEFAULT ''"
                            ");"
                            "CREATE INDEX IF NOT EXISTS idx_background_tasks_submitted "
                            "ON background_tasks(submitted_at_ms DESC, id DESC);");
                });
                schemaMissing = false;
            } else if (!hasOriginKindCol || !hasOriginPayloadCol) {
                withWriteTx(raw, [&] {
                    if (!hasOriginKindCol) {
                        execSql(raw, "ALTER TABLE background_tasks ADD COLUMN origin_kind TEXT NOT NULL DEFAULT '';");
                        hasOriginKindCol = true;
                    }
                    if (!hasOriginPayloadCol) {
                        execSql(raw, "ALTER TABLE background_tasks ADD COLUMN origin_payload_json TEXT NOT NULL DEFAULT '';");
                        hasOriginPayloadCol = true;
                    }
                });
            }
        });
    }
    return handle;
}

QString encodeArtifacts(const QStringList& artifacts) {
    QJsonArray arr;
    for (const auto& path : artifacts)
        if (!path.isEmpty()) arr.append(path);
    return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact));
}

QStringList decodeArtifacts(const QString& json) {
    QStringList out;
    const auto doc = QJsonDocument::fromJson(json.toUtf8());
    if (!doc.isArray()) return out;
    for (const auto& v : doc.array()) {
        const QString s = v.toString();
        if (!s.isEmpty()) out << s;
    }
    return out;
}

bool isFinishedState(int state) {
    return state == int(TaskState::Succeeded) ||
           state == int(TaskState::Failed) ||
           state == int(TaskState::Cancelled);
}

TaskState clampState(int raw) {
    if (raw >= int(TaskState::Queued) && raw <= int(TaskState::Cancelled))
        return static_cast<TaskState>(raw);
    return TaskState::Cancelled;
}

TaskUnit clampUnit(int raw) {
    if (raw >= int(TaskUnit::Items) && raw <= int(TaskUnit::Files))
        return static_cast<TaskUnit>(raw);
    return TaskUnit::Items;
}

void logStoreError(const QString& op, const QString& err) {
    logMessage(LogLevel::Warn, QStringLiteral("task-store"),
               QStringLiteral("Background task store %1 failed: %2").arg(op, err));
}
} // namespace

QVector<TaskInfo> loadPersistedTasks(const QString& dbPath, int limit) {
    if (dbPath.trimmed().isEmpty()) return {};
    QVector<TaskInfo> loaded;
    try {
        auto db = openTaskDb(dbPath);
        QStringList recoveredIds;
        {
            Statement s(db.get(),
                        "SELECT id,title,scope,resource,output_path,state,progress_done,progress_total,"
                        "progress_unit,progress_phase,detail,error,artifacts_json,submitted_at_ms,finished_at_ms,"
                        "origin_kind,origin_payload_json "
                        "FROM background_tasks ORDER BY submitted_at_ms DESC, id DESC LIMIT ?");
            s.integer(1, qMax(1, limit));
            while (s.stepRow()) {
                TaskInfo info;
                info.id = s.colText(0);
                info.spec.title = s.colText(1);
                info.spec.scope = s.colText(2);
                info.spec.resource = s.colText(3);
                info.spec.output = s.colText(4);
                const int rawState = s.colInt(5);
                info.state = clampState(rawState);
                info.progress.done = s.colInt64(6);
                info.progress.total = s.colInt64(7);
                info.progress.unit = clampUnit(s.colInt(8));
                info.progress.phase = s.colText(9);
                info.detail = s.colText(10);
                info.error = s.colText(11);
                info.artifacts = decodeArtifacts(s.colText(12));
                const qint64 submittedMs = s.colInt64(13);
                const qint64 finishedMs = s.colInt64(14);
                info.spec.originKind = s.colText(15);
                info.spec.originPayloadJson = s.colText(16);
                if (submittedMs > 0) info.submittedAt = QDateTime::fromMSecsSinceEpoch(submittedMs);
                if (finishedMs > 0) info.finishedAt = QDateTime::fromMSecsSinceEpoch(finishedMs);
                if (!isFinishedState(rawState)) {
                    info.state = TaskState::Cancelled;
                    if (info.detail.trimmed().isEmpty())
                        info.detail = QStringLiteral("上次应用退出时未完成");
                    if (!info.finishedAt.isValid())
                        info.finishedAt = info.submittedAt;
                    recoveredIds << info.id;
                }
                loaded << std::move(info);
            }
        }
        if (!recoveredIds.isEmpty()) {
            retryBusy([&] {
                withWriteTx(db.get(), [&] {
                    Statement u(db.get(),
                                "UPDATE background_tasks SET state=?, "
                                "detail=CASE WHEN trim(detail)='' THEN ? ELSE detail END, "
                                "finished_at_ms=CASE WHEN finished_at_ms<=0 THEN submitted_at_ms ELSE finished_at_ms END "
                                "WHERE id=?");
                    for (const auto& id : recoveredIds) {
                        sqlite3_reset(u.s);
                        u.integer(1, int(TaskState::Cancelled));
                        u.text(2, QStringLiteral("上次应用退出时未完成"));
                        u.text(3, id);
                        u.stepDone();
                    }
                });
            });
        }
        // Reverse so order_ stays oldest-to-newest and history() returns newest-first.
        std::reverse(loaded.begin(), loaded.end());
    } catch (const std::exception& e) {
        logStoreError(QStringLiteral("load"), QString::fromUtf8(e.what()));
    } catch (...) {
        logStoreError(QStringLiteral("load"), QStringLiteral("unknown error"));
    }
    return loaded;
}

void upsertPersistedTask(const QString& dbPath, const TaskInfo& info, int historyLimit) {
    if (dbPath.trimmed().isEmpty() || info.id.isEmpty()) return;
    try {
        auto db = openTaskDb(dbPath);
        retryBusy([&] {
            withWriteTx(db.get(), [&] {
                Statement s(db.get(),
                            "INSERT INTO background_tasks("
                            "id,title,scope,resource,output_path,state,progress_done,progress_total,"
                            "progress_unit,progress_phase,detail,error,artifacts_json,submitted_at_ms,finished_at_ms,"
                            "origin_kind,origin_payload_json"
                            ") VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?) "
                            "ON CONFLICT(id) DO UPDATE SET "
                            "title=excluded.title, scope=excluded.scope, resource=excluded.resource, "
                            "output_path=excluded.output_path, state=excluded.state, "
                            "progress_done=excluded.progress_done, progress_total=excluded.progress_total, "
                            "progress_unit=excluded.progress_unit, progress_phase=excluded.progress_phase, "
                            "detail=excluded.detail, error=excluded.error, "
                            "artifacts_json=excluded.artifacts_json, finished_at_ms=excluded.finished_at_ms, "
                            "origin_kind=excluded.origin_kind, origin_payload_json=excluded.origin_payload_json");
                s.text(1, info.id);
                s.text(2, info.spec.title);
                s.text(3, info.spec.scope);
                s.text(4, info.spec.resource);
                s.text(5, info.spec.output);
                s.integer(6, int(info.state));
                s.int64(7, info.progress.done);
                s.int64(8, info.progress.total);
                s.integer(9, int(info.progress.unit));
                s.text(10, info.progress.phase.left(512));
                s.text(11, info.detail.left(4096));
                s.text(12, info.error.left(8192));
                s.text(13, encodeArtifacts(info.artifacts));
                s.int64(14, info.submittedAt.isValid() ? info.submittedAt.toMSecsSinceEpoch()
                                                       : QDateTime::currentMSecsSinceEpoch());
                s.int64(15, info.finishedAt.isValid() ? info.finishedAt.toMSecsSinceEpoch() : 0);
                s.text(16, info.spec.originKind.left(64));
                s.text(17, info.spec.originPayloadJson.left(256 * 1024));
                s.stepDone();

                if (historyLimit > 0) {
                    Statement trim(db.get(),
                                   "DELETE FROM background_tasks WHERE state IN (?,?,?) AND id NOT IN ("
                                   "SELECT id FROM background_tasks ORDER BY submitted_at_ms DESC, id DESC LIMIT ?)");
                    trim.integer(1, int(TaskState::Succeeded));
                    trim.integer(2, int(TaskState::Failed));
                    trim.integer(3, int(TaskState::Cancelled));
                    trim.integer(4, historyLimit);
                    trim.stepDone();
                }
            });
        });
    } catch (const std::exception& e) {
        logStoreError(QStringLiteral("upsert"), QString::fromUtf8(e.what()));
    } catch (...) {
        logStoreError(QStringLiteral("upsert"), QStringLiteral("unknown error"));
    }
}

void removePersistedTasks(const QString& dbPath, const QStringList& ids) {
    if (dbPath.trimmed().isEmpty() || ids.isEmpty()) return;
    try {
        auto db = openTaskDb(dbPath);
        retryBusy([&] {
            withWriteTx(db.get(), [&] {
                Statement s(db.get(), "DELETE FROM background_tasks WHERE id=?");
                for (const auto& id : ids) {
                    sqlite3_reset(s.s);
                    s.text(1, id);
                    s.stepDone();
                }
            });
        });
    } catch (const std::exception& e) {
        logStoreError(QStringLiteral("remove"), QString::fromUtf8(e.what()));
    } catch (...) {
        logStoreError(QStringLiteral("remove"), QStringLiteral("unknown error"));
    }
}

void clearFinishedPersistedTasks(const QString& dbPath) {
    if (dbPath.trimmed().isEmpty()) return;
    try {
        auto db = openTaskDb(dbPath);
        retryBusy([&] {
            withWriteTx(db.get(), [&] {
                Statement s(db.get(), "DELETE FROM background_tasks WHERE state IN (?,?,?)");
                s.integer(1, int(TaskState::Succeeded));
                s.integer(2, int(TaskState::Failed));
                s.integer(3, int(TaskState::Cancelled));
                s.stepDone();
            });
        });
    } catch (const std::exception& e) {
        logStoreError(QStringLiteral("clear"), QString::fromUtf8(e.what()));
    } catch (...) {
        logStoreError(QStringLiteral("clear"), QStringLiteral("unknown error"));
    }
}

} // namespace quesail
