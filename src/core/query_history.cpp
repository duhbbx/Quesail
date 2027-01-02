#include "quesail/query_history.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <chrono>
#include <memory>
#include <sqlite3.h>
#include <stdexcept>
#include <thread>

namespace quesail {
namespace {

constexpr int kMaxHistorySqlBytes = 65536;
constexpr int kMaxErrorSummaryChars = 1024;
constexpr int kBusyTimeoutMs = 5000;

struct BusyError final : std::runtime_error {
    using std::runtime_error::runtime_error;
};

void checkSqlite(int rc, sqlite3 *db) {
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED)
        throw BusyError(db ? sqlite3_errmsg(db) : "SQLite busy");
    if (rc != SQLITE_OK && rc != SQLITE_ROW && rc != SQLITE_DONE)
        throw std::runtime_error(db ? sqlite3_errmsg(db) : "SQLite error");
}

template <typename Fn>
auto retryBusy(Fn &&fn) {
    for (int attempt = 0;; ++attempt) {
        try {
            return fn();
        } catch (const BusyError &) {
            if (attempt >= 8)
                throw;
            std::this_thread::sleep_for(std::chrono::milliseconds(15 * (attempt + 1)));
        }
    }
}

using SqliteHandle = std::unique_ptr<sqlite3, decltype(&sqlite3_close)>;

void execSql(sqlite3 *db, const char *sql) {
    char *error = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &error);
    std::string message = error ? error : "";
    sqlite3_free(error);
    if (rc == SQLITE_BUSY || rc == SQLITE_LOCKED)
        throw BusyError(message.empty() ? sqlite3_errmsg(db) : message);
    if (rc != SQLITE_OK)
        throw std::runtime_error(message.empty() ? sqlite3_errmsg(db) : message);
}

struct Statement {
    sqlite3 *db = nullptr;
    sqlite3_stmt *stmt = nullptr;

    Statement(sqlite3 *database, const char *sql) : db(database) {
        checkSqlite(sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr), db);
    }
    ~Statement() { sqlite3_finalize(stmt); }

    Statement(const Statement &) = delete;
    Statement &operator=(const Statement &) = delete;

    void bindText(int index, const QString &value) {
        const QByteArray utf8 = value.toUtf8();
        checkSqlite(sqlite3_bind_text(stmt, index, utf8.constData(), utf8.size(), SQLITE_TRANSIENT), db);
    }

    void bindInt(int index, int value) {
        checkSqlite(sqlite3_bind_int(stmt, index, value), db);
    }

    void bindInt64(int index, qint64 value) {
        checkSqlite(sqlite3_bind_int64(stmt, index, static_cast<sqlite3_int64>(value)), db);
    }

    bool stepRow() {
        const int rc = sqlite3_step(stmt);
        checkSqlite(rc, db);
        return rc == SQLITE_ROW;
    }

    QString columnText(int col) const {
        const unsigned char *ptr = sqlite3_column_text(stmt, col);
        const int bytes = sqlite3_column_bytes(stmt, col);
        if (!ptr || bytes <= 0)
            return {};
        return QString::fromUtf8(reinterpret_cast<const char *>(ptr), bytes);
    }

    qint64 columnInt64(int col) const {
        return static_cast<qint64>(sqlite3_column_int64(stmt, col));
    }

    int columnInt(int col) const {
        return sqlite3_column_int(stmt, col);
    }
};

template <typename Fn>
auto withWriteTransaction(sqlite3 *db, Fn &&fn) {
    return retryBusy([&] {
        execSql(db, "BEGIN IMMEDIATE");
        try {
            if constexpr (std::is_void_v<decltype(fn())>) {
                fn();
                execSql(db, "COMMIT");
            } else {
                auto result = fn();
                execSql(db, "COMMIT");
                return result;
            }
        } catch (...) {
            try {
                if (!sqlite3_get_autocommit(db))
                    execSql(db, "ROLLBACK");
            } catch (...) {
            }
            throw;
        }
    });
}

int statusToInt(QueryHistoryStatus status) {
    switch (status) {
    case QueryHistoryStatus::Succeeded: return 0;
    case QueryHistoryStatus::Failed: return 1;
    case QueryHistoryStatus::Cancelled: return 2;
    }
    return 0;
}

QueryHistoryStatus statusFromInt(int value) {
    switch (value) {
    case 1: return QueryHistoryStatus::Failed;
    case 2: return QueryHistoryStatus::Cancelled;
    default: return QueryHistoryStatus::Succeeded;
    }
}

QString truncateErrorSummary(QString summary) {
    if (summary.size() <= kMaxErrorSummaryChars)
        return summary;
    int cut = kMaxErrorSummaryChars;
    if (cut > 0 && summary.at(cut - 1).isHighSurrogate())
        --cut;
    summary.truncate(cut);
    return summary;
}

const QVector<QRegularExpression> &redactionPatterns() {
    static const QVector<QRegularExpression> patterns = [] {
        QVector<QRegularExpression> list;
        const auto add = [&list](const QString &pattern) {
            QRegularExpression re(pattern, QRegularExpression::CaseInsensitiveOption);
            re.optimize();
            list.append(re);
        };
        // Match single-quoted SQL literals ('...' with '' or \' escapes) after credential keywords.
        add(QStringLiteral(R"((\bIDENTIFIED\s+(?:WITH\s+[A-Za-z0-9_]+\s+)?BY\s+)'(?:''|\\.|[^'\\])*')"));
        add(QStringLiteral(R"((\bSET\s+PASSWORD(?:\s+FOR\s+\S+)?\s*=\s*)'(?:''|\\.|[^'\\])*')"));
        add(QStringLiteral(R"((\b(?:WITH\s+)?PASSWORD(?:\s*=\s*|\s+))'(?:''|\\.|[^'\\])*')"));
        add(QStringLiteral(R"((\b(?:(?:ACCESS|SECRET|API)_)?SECRET(?:\s*=\s*|\s+))'(?:''|\\.|[^'\\])*')"));
        add(QStringLiteral(R"((\b(?:PRIVATE_KEY_)?PASSPHRASE(?:\s*=\s*|\s+))'(?:''|\\.|[^'\\])*')"));
        return list;
    }();
    return patterns;
}

SqliteHandle openHistoryDb(const QString &dbPath, bool createAndInit) {
    if (dbPath.trimmed().isEmpty())
        throw std::runtime_error("执行历史数据库路径不能为空");
    if (QFileInfo(dbPath).isSymLink())
        throw std::runtime_error("执行历史数据库不能是符号链接");
    if (createAndInit) {
        if (!QDir().mkpath(QFileInfo(dbPath).absolutePath()))
            throw std::runtime_error("无法创建执行历史目录");
    }

    const int flags = (createAndInit ? (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE) : SQLITE_OPEN_READONLY) |
                      SQLITE_OPEN_NOMUTEX;
    sqlite3 *raw = nullptr;
    const QByteArray encoded = QFile::encodeName(dbPath);
    const int rc = sqlite3_open_v2(encoded.constData(), &raw, flags, nullptr);
    SqliteHandle handle(raw, &sqlite3_close);
    checkSqlite(rc, raw);
    sqlite3_busy_timeout(raw, kBusyTimeoutMs);

    if (createAndInit) {
        execSql(raw, "PRAGMA synchronous=NORMAL; PRAGMA secure_delete=ON;");

        QString journalMode;
        {
            Statement s(raw, "PRAGMA journal_mode");
            if (s.stepRow())
                journalMode = s.columnText(0).toLower();
        }
        bool schemaMissing = false;
        {
            Statement s(raw,
                        "SELECT count(*) FROM sqlite_master WHERE type='table' AND name='query_history'");
            if (s.stepRow())
                schemaMissing = s.columnInt(0) < 1;
        }
        if (journalMode != QLatin1String("wal") || schemaMissing) {
            QFile::setPermissions(dbPath, QFileDevice::ReadOwner | QFileDevice::WriteOwner);
            retryBusy([&] {
                if (journalMode != QLatin1String("wal")) {
                    execSql(raw, "PRAGMA journal_mode=WAL;");
                    journalMode = QStringLiteral("wal");
                }
                if (schemaMissing) {
                    withWriteTransaction(raw, [&] {
                        execSql(raw,
                                "CREATE TABLE IF NOT EXISTS query_history ("
                                "id INTEGER PRIMARY KEY AUTOINCREMENT,"
                                "executed_at_ms INTEGER NOT NULL,"
                                "profile_id TEXT NOT NULL,"
                                "connection_name TEXT NOT NULL,"
                                "environment TEXT NOT NULL DEFAULT '',"
                                "driver TEXT NOT NULL DEFAULT '',"
                                "database_name TEXT NOT NULL DEFAULT '',"
                                "schema_name TEXT NOT NULL DEFAULT '',"
                                "sql_text TEXT NOT NULL,"
                                "duration_ms INTEGER NOT NULL DEFAULT 0,"
                                "affected_rows INTEGER NOT NULL DEFAULT 0,"
                                "returned_rows INTEGER NOT NULL DEFAULT 0,"
                                "status INTEGER NOT NULL DEFAULT 0,"
                                "error_summary TEXT NOT NULL DEFAULT '',"
                                "truncated INTEGER NOT NULL DEFAULT 0"
                                ");"
                                "CREATE INDEX IF NOT EXISTS idx_query_history_executed_at "
                                "ON query_history(executed_at_ms DESC, id DESC);"
                                "CREATE INDEX IF NOT EXISTS idx_query_history_profile_id "
                                "ON query_history(profile_id, executed_at_ms DESC);");
                    });
                    schemaMissing = false;
                }
            });
        }
    }
    return handle;
}

} // namespace

QString sanitizeHistorySql(const QString &sql, bool *truncated) {
    QString sanitized = sql;
    const QString replacement = QStringLiteral("\\1'***'");
    for (const auto &pattern : redactionPatterns())
        sanitized.replace(pattern, replacement);

    const QByteArray utf8 = sanitized.toUtf8();
    if (utf8.size() <= kMaxHistorySqlBytes) {
        if (truncated)
            *truncated = false;
        return sanitized;
    }

    if (truncated)
        *truncated = true;
    int len = kMaxHistorySqlBytes;
    while (len > 0 && (static_cast<unsigned char>(utf8.at(len)) & 0xC0) == 0x80)
        --len;
    return QString::fromUtf8(utf8.constData(), len);
}

QString queryHistoryPath(const QString &dataDirectory) {
    return QDir(dataDirectory).filePath(QStringLiteral("query-history.sqlite"));
}

QueryHistoryStore::QueryHistoryStore(const QString &dbPath) : dbPath_(dbPath) {
    (void)openHistoryDb(dbPath_, true);
}

qint64 QueryHistoryStore::record(QueryHistoryEntry entry, int maxEntries, int maxDays) {
    bool sqlTruncated = false;
    entry.sql = sanitizeHistorySql(entry.sql, &sqlTruncated);
    entry.truncated = entry.truncated || sqlTruncated;
    entry.errorSummary = truncateErrorSummary(std::move(entry.errorSummary));
    if (entry.executedAtUtcMs <= 0)
        entry.executedAtUtcMs = QDateTime::currentMSecsSinceEpoch();

    auto handle = openHistoryDb(dbPath_, true);
    sqlite3 *db = handle.get();

    return withWriteTransaction(db, [&]() -> qint64 {
        {
            Statement s(db,
                        "INSERT INTO query_history("
                        "executed_at_ms, profile_id, connection_name, environment, driver,"
                        "database_name, schema_name, sql_text, duration_ms,"
                        "affected_rows, returned_rows, status, error_summary, truncated"
                        ") VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?)");
            s.bindInt64(1, entry.executedAtUtcMs);
            s.bindText(2, entry.profileId);
            s.bindText(3, entry.connectionName);
            s.bindText(4, connectionEnvironmentKey(entry.environment));
            s.bindText(5, databaseKindKey(entry.driver));
            s.bindText(6, entry.database);
            s.bindText(7, entry.schema);
            s.bindText(8, entry.sql);
            s.bindInt64(9, entry.durationMs);
            s.bindInt64(10, entry.affectedRows);
            s.bindInt64(11, entry.returnedRows);
            s.bindInt(12, statusToInt(entry.status));
            s.bindText(13, entry.errorSummary);
            s.bindInt(14, entry.truncated ? 1 : 0);
            s.stepRow();
        }
        const qint64 insertedId = static_cast<qint64>(sqlite3_last_insert_rowid(db));

        if (maxDays > 0) {
            const qint64 cutoffMs =
                QDateTime::currentMSecsSinceEpoch() - static_cast<qint64>(maxDays) * 86400LL * 1000LL;
            Statement pruneDays(db, "DELETE FROM query_history WHERE executed_at_ms < ?");
            pruneDays.bindInt64(1, cutoffMs);
            pruneDays.stepRow();
        }
        if (maxEntries > 0) {
            Statement pruneCount(db,
                                 "DELETE FROM query_history WHERE id NOT IN ("
                                 "SELECT id FROM query_history ORDER BY executed_at_ms DESC, id DESC LIMIT ?)");
            pruneCount.bindInt(1, maxEntries);
            pruneCount.stepRow();
        }
        return insertedId;
    });
}

QVector<QueryHistoryEntry> QueryHistoryStore::query(const QueryHistoryFilter &filter) const {
    if (!QFileInfo::exists(dbPath_))
        return {};
    auto handle = openHistoryDb(dbPath_, false);
    sqlite3 *db = handle.get();

    QByteArray sql =
        "SELECT id, executed_at_ms, profile_id, connection_name, environment, driver, "
        "database_name, schema_name, sql_text, duration_ms, affected_rows, returned_rows, "
        "status, error_summary, truncated FROM query_history";

    QVector<QByteArray> clauses;
    if (!filter.profileId.isEmpty()) {
        clauses.append("profile_id = ?");
    } else if (filter.filterByProfileIds) {
        if (filter.profileIds.isEmpty())
            return {};
        const int count = qMin(int(filter.profileIds.size()), 500);
        QByteArray inClause("profile_id IN (");
        for (int i = 0; i < count; ++i) {
            if (i > 0)
                inClause += ',';
            inClause += '?';
        }
        inClause += ')';
        clauses.append(inClause);
    }
    if (filter.status.has_value())
        clauses.append("status = ?");
    if (filter.sinceUtcMs > 0)
        clauses.append("executed_at_ms >= ?");

    const QString search = filter.searchText.trimmed().toLower();
    if (!search.isEmpty()) {
        clauses.append("(instr(lower(sql_text), ?) > 0 OR "
                       "instr(lower(connection_name), ?) > 0 OR "
                       "instr(lower(database_name), ?) > 0 OR "
                       "instr(lower(schema_name), ?) > 0 OR "
                       "instr(lower(error_summary), ?) > 0)");
    }

    if (!clauses.isEmpty()) {
        sql += " WHERE ";
        for (int i = 0; i < clauses.size(); ++i) {
            if (i > 0)
                sql += " AND ";
            sql += clauses.at(i);
        }
    }
    sql += " ORDER BY executed_at_ms DESC, id DESC LIMIT ? OFFSET ?";

    Statement s(db, sql.constData());
    int param = 1;
    if (!filter.profileId.isEmpty()) {
        s.bindText(param++, filter.profileId);
    } else if (filter.filterByProfileIds) {
        const int count = qMin(int(filter.profileIds.size()), 500);
        for (int i = 0; i < count; ++i)
            s.bindText(param++, filter.profileIds.at(i));
    }
    if (filter.status.has_value())
        s.bindInt(param++, statusToInt(*filter.status));
    if (filter.sinceUtcMs > 0)
        s.bindInt64(param++, filter.sinceUtcMs);
    if (!search.isEmpty()) {
        for (int i = 0; i < 5; ++i)
            s.bindText(param++, search);
    }

    const int limit = filter.limit > 0 ? qMin(filter.limit, 5000) : 500;
    const int offset = qMax(0, filter.offset);
    s.bindInt(param++, limit);
    s.bindInt(param++, offset);

    QVector<QueryHistoryEntry> entries;
    while (s.stepRow()) {
        QueryHistoryEntry entry;
        entry.id = s.columnInt64(0);
        entry.executedAtUtcMs = s.columnInt64(1);
        entry.profileId = s.columnText(2);
        entry.connectionName = s.columnText(3);
        entry.environment = connectionEnvironmentFromKey(s.columnText(4));
        entry.driver = databaseKindFromKey(s.columnText(5));
        entry.database = s.columnText(6);
        entry.schema = s.columnText(7);
        entry.sql = s.columnText(8);
        entry.durationMs = s.columnInt64(9);
        entry.affectedRows = s.columnInt64(10);
        entry.returnedRows = s.columnInt64(11);
        entry.status = statusFromInt(s.columnInt(12));
        entry.errorSummary = s.columnText(13);
        entry.truncated = s.columnInt(14) != 0;
        entries.append(std::move(entry));
    }
    return entries;
}

bool QueryHistoryStore::remove(qint64 id) {
    if (!QFileInfo::exists(dbPath_))
        return false;
    auto handle = openHistoryDb(dbPath_, true);
    sqlite3 *db = handle.get();
    return withWriteTransaction(db, [&]() -> bool {
        Statement s(db, "DELETE FROM query_history WHERE id = ?");
        s.bindInt64(1, id);
        s.stepRow();
        return sqlite3_changes(db) > 0;
    });
}

int QueryHistoryStore::clearProfile(const QString &profileId) {
    if (!QFileInfo::exists(dbPath_))
        return 0;
    auto handle = openHistoryDb(dbPath_, true);
    sqlite3 *db = handle.get();
    return withWriteTransaction(db, [&]() -> int {
        Statement s(db, "DELETE FROM query_history WHERE profile_id = ?");
        s.bindText(1, profileId);
        s.stepRow();
        return sqlite3_changes(db);
    });
}

bool QueryHistoryStore::clearAll() {
    if (!QFileInfo::exists(dbPath_))
        return true;
    auto handle = openHistoryDb(dbPath_, true);
    sqlite3 *db = handle.get();
    withWriteTransaction(db, [&] {
        execSql(db, "DELETE FROM query_history");
    });
    return true;
}

int QueryHistoryStore::count() const {
    if (!QFileInfo::exists(dbPath_))
        return 0;
    auto handle = openHistoryDb(dbPath_, false);
    Statement s(handle.get(), "SELECT COUNT(*) FROM query_history");
    return s.stepRow() ? s.columnInt(0) : 0;
}

namespace {
QString historyStatusKey(QueryHistoryStatus status) {
    switch (status) {
    case QueryHistoryStatus::Succeeded: return QStringLiteral("succeeded");
    case QueryHistoryStatus::Failed: return QStringLiteral("failed");
    case QueryHistoryStatus::Cancelled: return QStringLiteral("cancelled");
    }
    return QStringLiteral("succeeded");
}
} // namespace

QString exportQueryHistorySql(const QVector<QueryHistoryEntry> &entries) {
    QStringList blocks;
    blocks.reserve(entries.size());
    for (const auto &entry : entries) {
        const QString utcIso = entry.executedAtUtcMs > 0
            ? QDateTime::fromMSecsSinceEpoch(entry.executedAtUtcMs, Qt::UTC).toString(Qt::ISODate)
            : QStringLiteral("unknown-time");
        QString target = entry.connectionName.trimmed();
        if (!entry.database.trimmed().isEmpty())
            target += (target.isEmpty() ? QString() : QStringLiteral(" / ")) + entry.database.trimmed();
        if (target.isEmpty())
            target = QStringLiteral("default");
        QString sql = sanitizeHistorySql(entry.sql).trimmed();
        if (sql.isEmpty())
            continue;
        if (!sql.endsWith(QLatin1Char(';')))
            sql += QLatin1Char(';');
        blocks << QStringLiteral("-- [%1] %2 (%3, %4 ms)\n%5")
                      .arg(utcIso, target, historyStatusKey(entry.status))
                      .arg(entry.durationMs)
                      .arg(sql);
    }
    return blocks.join(QStringLiteral("\n\n")) + (blocks.isEmpty() ? QString() : QStringLiteral("\n"));
}

QByteArray exportQueryHistoryJson(const QVector<QueryHistoryEntry> &entries) {
    QJsonArray arr;
    for (const auto &entry : entries) {
        QJsonObject obj;
        obj.insert(QStringLiteral("executedAtUtc"),
                   entry.executedAtUtcMs > 0
                       ? QDateTime::fromMSecsSinceEpoch(entry.executedAtUtcMs, Qt::UTC).toString(Qt::ISODate)
                       : QString());
        obj.insert(QStringLiteral("profileId"), entry.profileId);
        obj.insert(QStringLiteral("connectionName"), entry.connectionName);
        obj.insert(QStringLiteral("driver"), databaseKindKey(entry.driver));
        obj.insert(QStringLiteral("database"), entry.database);
        obj.insert(QStringLiteral("schema"), entry.schema);
        obj.insert(QStringLiteral("status"), historyStatusKey(entry.status));
        obj.insert(QStringLiteral("durationMs"), entry.durationMs);
        obj.insert(QStringLiteral("affectedRows"), entry.affectedRows);
        obj.insert(QStringLiteral("returnedRows"), entry.returnedRows);
        obj.insert(QStringLiteral("sql"), sanitizeHistorySql(entry.sql));
        if (!entry.errorSummary.isEmpty())
            obj.insert(QStringLiteral("errorSummary"), entry.errorSummary);
        arr.append(obj);
    }
    QJsonObject root;
    root.insert(QStringLiteral("formatVersion"), 1);
    root.insert(QStringLiteral("entries"), arr);
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

QVector<QueryHistoryEntry> deduplicateRecentHistoryEntries(const QVector<QueryHistoryEntry> &entries,
                                                           int maxResults) {
    QVector<QueryHistoryEntry> sorted = entries;
    std::stable_sort(sorted.begin(), sorted.end(), [](const QueryHistoryEntry &a, const QueryHistoryEntry &b) {
        return a.executedAtUtcMs > b.executedAtUtcMs;
    });

    const int cap = qBound(1, maxResults, 5000);
    QVector<QueryHistoryEntry> out;
    out.reserve(qMin(sorted.size(), cap));
    QSet<QString> seenKeys;

    for (const QueryHistoryEntry &entry : sorted) {
        const QString normSql = entry.sql.simplified();
        if (normSql.isEmpty())
            continue;
        const QString key = entry.profileId.trimmed() + QLatin1Char('\0') +
                            entry.database.trimmed() + QLatin1Char('\0') + normSql;
        if (seenKeys.contains(key))
            continue;
        seenKeys.insert(key);
        out.append(entry);
        if (out.size() >= cap)
            break;
    }
    return out;
}

QueryHistoryRetentionPolicy normalizeQueryHistoryRetentionPolicy(const QueryHistoryRetentionPolicy &raw) {
    QueryHistoryRetentionPolicy p = raw;
    p.maxEntries = qBound(50, raw.maxEntries, 100000);
    p.maxAgeDays = qBound(1, raw.maxAgeDays, 3650);
    return p;
}

QVector<QueryHistoryEntry> sortQueryHistoryByDuration(QVector<QueryHistoryEntry> entries,
                                                      bool descending) {
    std::stable_sort(entries.begin(), entries.end(),
                     [descending](const QueryHistoryEntry &a, const QueryHistoryEntry &b) {
                         if (a.durationMs != b.durationMs)
                             return descending ? (a.durationMs > b.durationMs) : (a.durationMs < b.durationMs);
                         return a.id > b.id;
                     });
    return entries;
}

} // namespace quesail
