// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog_tree_cache.hpp"

#include <QByteArray>
#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRunnable>
#include <QThreadPool>
#include <condition_variable>
#include <deque>
#include <exception>
#include <functional>
#include <mutex>
#include <sqlite3.h>
#include <stdexcept>

namespace quesail {
namespace {

constexpr qint64 kLightweightElapsedMs = 1500;
constexpr qint64 kLargeElapsedMs = 4000;
constexpr qint64 kSlowCountThresholdMs = 1000;
constexpr qint64 kRecoveryElapsedMs = 500;
constexpr qint64 kTruncatedLargeMinElapsedMs = 500;
constexpr int kTruncatedLargeMinNodeCount = 1000;
constexpr int kLightweightNodeCount = 2000;
constexpr int kLargeNodeCount = 10000;
constexpr int kRecoveryNodeCount = 1000;

constexpr int kMemMaxScopes = 64;
constexpr qint64 kMemMaxBytes = 16LL * 1024LL * 1024LL;
const char kCompressedMagic[4] = {'Q', 'Z', '1', '\0'};

bool isHeavyTruncation(const CatalogScopePerf &perf) {
    return perf.lastTruncated &&
           (perf.lastElapsedMs >= kTruncatedLargeMinElapsedMs ||
            perf.lastNodeCount >= kTruncatedLargeMinNodeCount);
}

struct StmtGuard {
    sqlite3_stmt *stmt = nullptr;
    ~StmtGuard() {
        if (stmt)
            sqlite3_finalize(stmt);
    }
};

void bindText(sqlite3_stmt *stmt, int index, const QString &text) {
    const QByteArray bytes = text.toUtf8();
    sqlite3_bind_text(stmt, index, bytes.constData(), int(bytes.size()), SQLITE_TRANSIENT);
}

QString readText(sqlite3_stmt *stmt, int col) {
    const unsigned char *ptr = sqlite3_column_text(stmt, col);
    if (!ptr)
        return {};
    return QString::fromUtf8(reinterpret_cast<const char *>(ptr), sqlite3_column_bytes(stmt, col));
}

QJsonObject nodeToJson(const CatalogNode &node) {
    QJsonObject obj;
    obj.insert(QStringLiteral("k"), node.kind);
    obj.insert(QStringLiteral("n"), node.name);
    if (!node.database.isEmpty()) obj.insert(QStringLiteral("d"), node.database);
    if (!node.schema.isEmpty()) obj.insert(QStringLiteral("s"), node.schema);
    if (!node.object.isEmpty()) obj.insert(QStringLiteral("o"), node.object);
    if (!node.key.isEmpty()) obj.insert(QStringLiteral("y"), node.key);
    if (!node.detail.isEmpty()) obj.insert(QStringLiteral("t"), node.detail);
    if (!node.comment.isEmpty()) obj.insert(QStringLiteral("c"), node.comment);
    if (!node.expandable) obj.insert(QStringLiteral("e"), false);
    if (!node.tableProperties.isEmpty())
        obj.insert(QStringLiteral("p"), QJsonObject::fromVariantMap(node.tableProperties));
    return obj;
}

CatalogNode nodeFromJson(const QJsonObject &obj) {
    CatalogNode node;
    node.kind = obj.value(QStringLiteral("k")).toString();
    node.name = obj.value(QStringLiteral("n")).toString();
    node.database = obj.value(QStringLiteral("d")).toString();
    node.schema = obj.value(QStringLiteral("s")).toString();
    node.object = obj.value(QStringLiteral("o")).toString();
    node.key = obj.value(QStringLiteral("y")).toString();
    node.detail = obj.value(QStringLiteral("t")).toString();
    node.comment = obj.value(QStringLiteral("c")).toString();
    node.expandable = obj.value(QStringLiteral("e")).toBool(true);
    if (obj.contains(QStringLiteral("p")))
        node.tableProperties = obj.value(QStringLiteral("p")).toObject().toVariantMap();
    return node;
}

QByteArray encodeFolderPayload(const QVector<CatalogNode> &nodes) {
    QJsonArray arr;
    for (int i = 0; i < int(nodes.size()); ++i)
        arr.append(nodeToJson(nodes.at(i)));
    const QByteArray compact = QJsonDocument(arr).toJson(QJsonDocument::Compact);
    const QByteArray compressed = qCompress(compact, 1);
    QByteArray out;
    out.reserve(4 + int(compressed.size()));
    out.append(kCompressedMagic, 4);
    out.append(compressed);
    return out;
}

QByteArray decodeFolderPayload(const void *blob, int blobLen) {
    if (!blob || blobLen <= 0)
        return {};
    const char *ptr = static_cast<const char *>(blob);
    if (blobLen > 4 &&
        ptr[0] == kCompressedMagic[0] &&
        ptr[1] == kCompressedMagic[1] &&
        ptr[2] == kCompressedMagic[2] &&
        ptr[3] == kCompressedMagic[3]) {
        return qUncompress(reinterpret_cast<const uchar *>(ptr + 4), blobLen - 4);
    }
    return QByteArray(ptr, blobLen);
}

qint64 estimateFolderBytes(const CachedCatalogFolder &folder) {
    qint64 bytes = 128 + qint64(folder.nextCursor.size()) * 2;
    for (int i = 0; i < int(folder.nodes.size()); ++i) {
        const auto &n = folder.nodes.at(i);
        bytes += 64 + qint64(n.kind.size() + n.name.size() + n.database.size() +
                             n.schema.size() + n.object.size() + n.key.size() +
                             n.detail.size() + n.comment.size()) * 2;
        if (!n.tableProperties.isEmpty())
            bytes += 64 * qint64(n.tableProperties.size());
    }
    return bytes;
}

QString compositeKey(const QString &profileId, const QString &subKey) {
    return profileId + QChar(0x1f) + subKey;
}

void splitScopeDatabaseSchema(const QString &scopeKey, QString *database, QString *schema) {
    const QStringList parts = scopeKey.split(QChar(0x1f));
    if (database)
        *database = int(parts.size()) > 1 ? parts.at(1) : QString{};
    if (schema)
        *schema = int(parts.size()) > 2 ? parts.at(2) : QString{};
}

QString escapeSqlLikePrefix(const QString &prefix) {
    QString out;
    out.reserve(int(prefix.size()) * 2);
    for (int i = 0; i < int(prefix.size()); ++i) {
        const QChar ch = prefix.at(i);
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('%') || ch == QLatin1Char('_'))
            out.append(QLatin1Char('\\'));
        out.append(ch);
    }
    return out;
}

void pruneLru(sqlite3 *db, int maxScopes, qint64 maxBytes) {
    struct Row {
        QString profileId;
        QString scopeKey;
        qint64 bytes = 0;
    };
    QVector<Row> rows;
    qint64 totalBytes = 0;
    {
        StmtGuard st;
        if (sqlite3_prepare_v2(
                db,
                "SELECT profile_id, scope_key, payload_bytes "
                "FROM catalog_tree_cache "
                "ORDER BY updated_ms DESC, rowid DESC",
                -1, &st.stmt, nullptr) != SQLITE_OK) {
            return;
        }
        while (sqlite3_step(st.stmt) == SQLITE_ROW) {
            Row r;
            r.profileId = readText(st.stmt, 0);
            r.scopeKey = readText(st.stmt, 1);
            r.bytes = sqlite3_column_int64(st.stmt, 2);
            totalBytes += r.bytes;
            rows.append(r);
        }
    }
    const int keepCap = qMax(1, maxScopes);
    const qint64 byteCap = qMax<qint64>(1024, maxBytes);
    if (int(rows.size()) <= keepCap && totalBytes <= byteCap)
        return;

    StmtGuard del;
    if (sqlite3_prepare_v2(
            db,
            "DELETE FROM catalog_tree_cache WHERE profile_id = ?1 AND scope_key = ?2",
            -1, &del.stmt, nullptr) != SQLITE_OK) {
        return;
    }
    int remainingCount = int(rows.size());
    qint64 remainingBytes = totalBytes;
    for (int i = int(rows.size()) - 1; i >= 0; --i) {
        if (remainingCount <= keepCap && remainingBytes <= byteCap)
            break;
        sqlite3_reset(del.stmt);
        sqlite3_clear_bindings(del.stmt);
        bindText(del.stmt, 1, rows.at(i).profileId);
        bindText(del.stmt, 2, rows.at(i).scopeKey);
        if (sqlite3_step(del.stmt) == SQLITE_DONE) {
            --remainingCount;
            remainingBytes -= rows.at(i).bytes;
        }
    }
}

struct MemFolderEntry {
    CachedCatalogFolder folder;
    qint64 estBytes = 0;
    quint64 accessTick = 0;
};

} // namespace

struct CatalogTreeCache::Detail : public std::enable_shared_from_this<CatalogTreeCache::Detail> {
    QString dbPath;

    // Lock order: NEVER hold memMutex while locking dbMutex.
    std::mutex memMutex;
    bool perfLoaded = false;
    QHash<QString, CatalogScopePerf> perfMap;
    QHash<QString, MemFolderEntry> folderMap;
    qint64 memFolderBytes = 0;
    quint64 memTick = 0;
    QHash<QString, quint64> profileInvalidGen;
    quint64 globalGen = 0;

    std::mutex dbMutex;
    sqlite3 *db = nullptr;
    bool dbWritable = false;
    bool schemaReady = false;

    std::mutex queueMutex;
    std::condition_variable flushCv;
    std::deque<std::function<void()>> writeQueue;
    bool draining = false;
    int pendingWrites = 0;

    explicit Detail(QString path) : dbPath(std::move(path)) {}

    ~Detail() {
        std::lock_guard<std::mutex> lock(dbMutex);
        if (db) {
            sqlite3_close(db);
            db = nullptr;
        }
    }

    bool isWriteStillValid(const QString &profileId, quint64 capturedGen) {
        std::lock_guard<std::mutex> lock(memMutex);
        if (capturedGen < profileInvalidGen.value(profileId, 0))
            return false;
        return true;
    }

    quint64 currentProfileGen(const QString &profileId) {
        std::lock_guard<std::mutex> lock(memMutex);
        return profileInvalidGen.value(profileId, 0);
    }

    quint64 bumpProfileGenLocked(const QString &profileId) {
        const quint64 next = ++globalGen;
        profileInvalidGen.insert(profileId, next);
        return next;
    }

    void putFolderMemoryLocked(const QString &key, const CachedCatalogFolder &folder,
                               int maxScopes = kMemMaxScopes, qint64 maxBytes = kMemMaxBytes) {
        const int scopeCap = qMax(1, qMin(kMemMaxScopes, maxScopes));
        const qint64 byteCap = qMax<qint64>(1024, qMin(kMemMaxBytes, maxBytes));
        const qint64 est = estimateFolderBytes(folder);
        auto existing = folderMap.find(key);
        if (existing != folderMap.end()) {
            memFolderBytes -= existing->estBytes;
            existing->folder = folder;
            existing->estBytes = est;
            existing->accessTick = ++memTick;
            memFolderBytes += est;
        } else if (est <= byteCap) {
            MemFolderEntry entry;
            entry.folder = folder;
            entry.estBytes = est;
            entry.accessTick = ++memTick;
            folderMap.insert(key, std::move(entry));
            memFolderBytes += est;
        } else {
            return;
        }
        while (int(folderMap.size()) > scopeCap || memFolderBytes > byteCap) {
            auto oldestIt = folderMap.end();
            for (auto it = folderMap.begin(); it != folderMap.end(); ++it) {
                if (oldestIt == folderMap.end() || it->accessTick < oldestIt->accessTick)
                    oldestIt = it;
            }
            if (oldestIt == folderMap.end())
                break;
            memFolderBytes -= oldestIt->estBytes;
            folderMap.erase(oldestIt);
        }
    }

    sqlite3 *ensureDbLocked(bool writable) {
        if (dbPath.trimmed().isEmpty())
            return nullptr;
        const QFileInfo fi(dbPath);
        if (db && !fi.exists()) {
            sqlite3_close(db);
            db = nullptr;
            dbWritable = false;
            schemaReady = false;
        }
        if (db && (!writable || (dbWritable && schemaReady)))
            return db;
        if (!writable && !fi.exists())
            return nullptr;
        if (db) {
            sqlite3_close(db);
            db = nullptr;
            dbWritable = false;
            schemaReady = false;
        }
        if (writable) {
            const QDir dir = fi.dir();
            if (!dir.exists() && !dir.mkpath(QStringLiteral(".")))
                return nullptr;
        }
        sqlite3 *raw = nullptr;
        const int flags = writable ? (SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE) : SQLITE_OPEN_READONLY;
        const QByteArray pathUtf8 = dbPath.toUtf8();
        if (sqlite3_open_v2(pathUtf8.constData(), &raw, flags, nullptr) != SQLITE_OK) {
            if (raw)
                sqlite3_close(raw);
            return nullptr;
        }
        sqlite3_busy_timeout(raw, 3000);
        if (writable) {
            char *err = nullptr;
            const char *schemaSql =
                "PRAGMA journal_mode=WAL;"
                "PRAGMA synchronous=NORMAL;"
                "CREATE TABLE IF NOT EXISTS catalog_tree_cache ("
                "  profile_id TEXT NOT NULL,"
                "  scope_key TEXT NOT NULL,"
                "  database_name TEXT NOT NULL DEFAULT '',"
                "  schema_name TEXT NOT NULL DEFAULT '',"
                "  payload_json BLOB NOT NULL,"
                "  payload_bytes INTEGER NOT NULL DEFAULT 0,"
                "  truncated INTEGER NOT NULL DEFAULT 0,"
                "  next_cursor TEXT NOT NULL DEFAULT '',"
                "  elapsed_ms INTEGER NOT NULL DEFAULT 0,"
                "  updated_ms INTEGER NOT NULL DEFAULT 0,"
                "  PRIMARY KEY (profile_id, scope_key)"
                ");"
                "CREATE INDEX IF NOT EXISTS idx_catalog_tree_cache_updated "
                "  ON catalog_tree_cache (updated_ms);"
                "CREATE TABLE IF NOT EXISTS catalog_perf_profile ("
                "  profile_id TEXT NOT NULL,"
                "  perf_key TEXT NOT NULL,"
                "  last_elapsed_ms INTEGER NOT NULL DEFAULT 0,"
                "  last_node_count INTEGER NOT NULL DEFAULT 0,"
                "  last_truncated INTEGER NOT NULL DEFAULT 0,"
                "  consecutive_slow INTEGER NOT NULL DEFAULT 0,"
                "  updated_ms INTEGER NOT NULL DEFAULT 0,"
                "  PRIMARY KEY (profile_id, perf_key)"
                ");";
            const int rc = sqlite3_exec(raw, schemaSql, nullptr, nullptr, &err);
            if (err)
                sqlite3_free(err);
            if (rc != SQLITE_OK) {
                sqlite3_close(raw);
                return nullptr;
            }
            schemaReady = true;
            dbWritable = true;
        } else {
            dbWritable = false;
            schemaReady = false;
        }
        db = raw;
        return db;
    }

    bool writeFolderToDisk(const QString &profileId,
                           const QString &scopeKey,
                           const CachedCatalogFolder &folder,
                           int maxScopes,
                           qint64 maxBytes) {
        const QByteArray payload = encodeFolderPayload(folder.nodes);
        if (payload.size() > maxBytes)
            return false;

        std::lock_guard<std::mutex> lock(dbMutex);
        sqlite3 *handle = ensureDbLocked(true);
        if (!handle)
            return false;

        QString databaseName;
        QString schemaName;
        splitScopeDatabaseSchema(scopeKey, &databaseName, &schemaName);

        StmtGuard st;
        if (sqlite3_prepare_v2(
                handle,
                "INSERT INTO catalog_tree_cache ("
                "  profile_id, scope_key, database_name, schema_name, payload_json, "
                "  payload_bytes, truncated, next_cursor, elapsed_ms, updated_ms"
                ") VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10) "
                "ON CONFLICT(profile_id, scope_key) DO UPDATE SET "
                "  database_name = excluded.database_name,"
                "  schema_name = excluded.schema_name,"
                "  payload_json = excluded.payload_json,"
                "  payload_bytes = excluded.payload_bytes,"
                "  truncated = excluded.truncated,"
                "  next_cursor = excluded.next_cursor,"
                "  elapsed_ms = excluded.elapsed_ms,"
                "  updated_ms = excluded.updated_ms",
                -1, &st.stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        bindText(st.stmt, 1, profileId);
        bindText(st.stmt, 2, scopeKey);
        bindText(st.stmt, 3, databaseName);
        bindText(st.stmt, 4, schemaName);
        sqlite3_bind_blob(st.stmt, 5, payload.constData(), int(payload.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(st.stmt, 6, qint64(payload.size()));
        sqlite3_bind_int(st.stmt, 7, folder.truncated ? 1 : 0);
        bindText(st.stmt, 8, folder.nextCursor);
        sqlite3_bind_int64(st.stmt, 9, folder.elapsedMs);
        sqlite3_bind_int64(st.stmt, 10, folder.updatedMs);

        const bool ok = sqlite3_step(st.stmt) == SQLITE_DONE;
        if (ok)
            pruneLru(handle, maxScopes, maxBytes);
        return ok;
    }

    bool writePerfToDisk(const QString &profileId,
                         const QString &perfKey,
                         const CatalogScopePerf &perf) {
        std::lock_guard<std::mutex> lock(dbMutex);
        sqlite3 *handle = ensureDbLocked(true);
        if (!handle)
            return false;
        StmtGuard st;
        if (sqlite3_prepare_v2(
                handle,
                "INSERT INTO catalog_perf_profile ("
                "  profile_id, perf_key, last_elapsed_ms, last_node_count, "
                "  last_truncated, consecutive_slow, updated_ms"
                ") VALUES (?1, ?2, ?3, ?4, ?5, ?6, ?7) "
                "ON CONFLICT(profile_id, perf_key) DO UPDATE SET "
                "  last_elapsed_ms = excluded.last_elapsed_ms,"
                "  last_node_count = excluded.last_node_count,"
                "  last_truncated = excluded.last_truncated,"
                "  consecutive_slow = excluded.consecutive_slow,"
                "  updated_ms = excluded.updated_ms",
                -1, &st.stmt, nullptr) != SQLITE_OK) {
            return false;
        }
        bindText(st.stmt, 1, profileId);
        bindText(st.stmt, 2, perfKey);
        sqlite3_bind_int64(st.stmt, 3, perf.lastElapsedMs);
        sqlite3_bind_int64(st.stmt, 4, perf.lastNodeCount);
        sqlite3_bind_int(st.stmt, 5, perf.lastTruncated ? 1 : 0);
        sqlite3_bind_int64(st.stmt, 6, perf.consecutiveSlowCount);
        sqlite3_bind_int64(st.stmt, 7, perf.updatedMs);
        return sqlite3_step(st.stmt) == SQLITE_DONE;
    }

    void ensurePerfLoaded() {
        {
            std::lock_guard<std::mutex> lock(memMutex);
            if (perfLoaded)
                return;
        }
        QHash<QString, CatalogScopePerf> loaded;
        {
            std::lock_guard<std::mutex> lock(dbMutex);
            sqlite3 *handle = ensureDbLocked(false);
            if (handle) {
                StmtGuard st;
                if (sqlite3_prepare_v2(
                        handle,
                        "SELECT profile_id, perf_key, last_elapsed_ms, last_node_count, "
                        "       last_truncated, consecutive_slow, updated_ms "
                        "FROM catalog_perf_profile",
                        -1, &st.stmt, nullptr) == SQLITE_OK) {
                    while (sqlite3_step(st.stmt) == SQLITE_ROW) {
                        const QString pid = readText(st.stmt, 0);
                        const QString pkey = readText(st.stmt, 1);
                        CatalogScopePerf perf;
                        perf.lastElapsedMs = sqlite3_column_int64(st.stmt, 2);
                        perf.lastNodeCount = sqlite3_column_int(st.stmt, 3);
                        perf.lastTruncated = sqlite3_column_int(st.stmt, 4) != 0;
                        perf.consecutiveSlowCount = sqlite3_column_int(st.stmt, 5);
                        perf.updatedMs = sqlite3_column_int64(st.stmt, 6);
                        loaded.insert(compositeKey(pid, pkey), perf);
                    }
                }
            }
        }
        std::lock_guard<std::mutex> lock(memMutex);
        if (!perfLoaded) {
            for (auto it = loaded.cbegin(); it != loaded.cend(); ++it) {
                if (!perfMap.contains(it.key()))
                    perfMap.insert(it.key(), it.value());
            }
            perfLoaded = true;
        }
    }

    void enqueueWrite(std::function<void()> task) {
        std::shared_ptr<Detail> self;
        bool needSpawn = false;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            writeQueue.push_back(std::move(task));
            ++pendingWrites;
            if (!draining) {
                draining = true;
                needSpawn = true;
                self = shared_from_this();
            }
        }
        if (needSpawn && self) {
            QRunnable *runnable = QRunnable::create([self] {
                for (;;) {
                    std::function<void()> next;
                    {
                        std::lock_guard<std::mutex> lock(self->queueMutex);
                        if (self->writeQueue.empty()) {
                            self->draining = false;
                            if (self->pendingWrites == 0)
                                self->flushCv.notify_all();
                            return;
                        }
                        next = std::move(self->writeQueue.front());
                        self->writeQueue.pop_front();
                    }
                    try {
                        next();
                    } catch (const std::exception &) {
                    } catch (...) {
                    }
                    {
                        std::lock_guard<std::mutex> lock(self->queueMutex);
                        --self->pendingWrites;
                        if (self->pendingWrites == 0 && self->writeQueue.empty()) {
                            self->draining = false;
                            self->flushCv.notify_all();
                            return;
                        }
                    }
                }
            });
            runnable->setAutoDelete(true);
            QThreadPool::globalInstance()->start(runnable);
        }
    }

    void flush() {
        std::unique_lock<std::mutex> lock(queueMutex);
        flushCv.wait(lock, [this] { return pendingWrites == 0 && !draining; });
    }
};

namespace {

std::shared_ptr<CatalogTreeCache::Detail> acquireDetail(const QString &dbPath) {
    static std::mutex sRegistryMutex;
    static QHash<QString, std::weak_ptr<CatalogTreeCache::Detail>> sRegistry;
    const QString key = dbPath.trimmed().isEmpty()
        ? QString{}
        : QFileInfo(dbPath).absoluteFilePath();
    std::lock_guard<std::mutex> lock(sRegistryMutex);
    auto it = sRegistry.find(key);
    if (it != sRegistry.end()) {
        if (auto existing = it.value().lock())
            return existing;
    }
    auto created = std::make_shared<CatalogTreeCache::Detail>(dbPath);
    if (!key.isEmpty())
        sRegistry.insert(key, created);
    return created;
}

} // namespace

CatalogAdaptiveTier evaluateCatalogAdaptiveTier(CatalogLoadMode mode,
                                                const CatalogScopePerf &perf) {
    if (mode == CatalogLoadMode::Standard)
        return CatalogAdaptiveTier::Standard;
    if (mode == CatalogLoadMode::Large)
        return CatalogAdaptiveTier::Large;
    if (perf.lastElapsedMs >= kLargeElapsedMs ||
        perf.lastNodeCount >= kLargeNodeCount ||
        isHeavyTruncation(perf)) {
        return CatalogAdaptiveTier::Large;
    }
    if (perf.lastElapsedMs >= kLightweightElapsedMs ||
        perf.consecutiveSlowCount >= 2 ||
        perf.lastNodeCount >= kLightweightNodeCount) {
        return CatalogAdaptiveTier::Lightweight;
    }
    return CatalogAdaptiveTier::Standard;
}

void updateCatalogScopePerf(CatalogScopePerf &perf,
                            qint64 elapsedMs,
                            int nodeCount,
                            bool truncated,
                            qint64 nowMs) {
    perf.lastElapsedMs = qMax<qint64>(0, elapsedMs);
    perf.lastNodeCount = qMax(0, nodeCount);
    perf.lastTruncated = truncated;
    perf.updatedMs = nowMs;
    if (perf.lastElapsedMs < kRecoveryElapsedMs &&
        perf.lastNodeCount < kRecoveryNodeCount &&
        !isHeavyTruncation(perf)) {
        perf.consecutiveSlowCount = 0;
    } else if (perf.lastElapsedMs >= kSlowCountThresholdMs) {
        ++perf.consecutiveSlowCount;
    }
}

QString catalogTreeScopeKey(const CatalogNode &parent, const QString &filterSignature) {
    QString base = parent.kind + QChar(0x1f) + parent.database + QChar(0x1f) +
                   parent.schema + QChar(0x1f) + parent.object + QChar(0x1f) + parent.key;
    if (!filterSignature.isEmpty()) {
        const QByteArray digest = QCryptographicHash::hash(filterSignature.toUtf8(), QCryptographicHash::Sha1).toHex();
        base += QChar(0x1f) + QString::fromLatin1(digest);
    }
    return base;
}

QString catalogPerfScopeKey(const CatalogNode &parent) {
    return parent.database + QChar(0x1f) + parent.schema + QChar(0x1f) + parent.kind;
}

CatalogTreeCache::CatalogTreeCache(QString dbPath, int maxScopes, qint64 maxBytes)
    : dbPath_(std::move(dbPath)),
      maxScopes_(maxScopes),
      maxBytes_(maxBytes),
      detail_(acquireDetail(dbPath_)) {}

std::optional<CachedCatalogFolder> CatalogTreeCache::loadFolder(const QString &profileId,
                                                                const QString &scopeKey) const {
    if (profileId.isEmpty() || scopeKey.isEmpty() || !detail_)
        return std::nullopt;
    const QString memKey = compositeKey(profileId, scopeKey);
    {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        auto it = detail_->folderMap.find(memKey);
        if (it != detail_->folderMap.end()) {
            it->accessTick = ++detail_->memTick;
            return it->folder;
        }
    }

    std::optional<CachedCatalogFolder> loaded;
    {
        std::lock_guard<std::mutex> lock(detail_->dbMutex);
        sqlite3 *handle = detail_->ensureDbLocked(false);
        if (!handle)
            return std::nullopt;
        StmtGuard st;
        if (sqlite3_prepare_v2(
                handle,
                "SELECT payload_json, truncated, next_cursor, elapsed_ms, updated_ms "
                "FROM catalog_tree_cache WHERE profile_id = ?1 AND scope_key = ?2",
                -1, &st.stmt, nullptr) != SQLITE_OK) {
            return std::nullopt;
        }
        bindText(st.stmt, 1, profileId);
        bindText(st.stmt, 2, scopeKey);
        if (sqlite3_step(st.stmt) != SQLITE_ROW)
            return std::nullopt;

        const void *blob = sqlite3_column_blob(st.stmt, 0);
        const int blobLen = sqlite3_column_bytes(st.stmt, 0);
        const QByteArray rawJson = decodeFolderPayload(blob, blobLen);
        if (rawJson.isEmpty())
            return std::nullopt;
        const QJsonDocument doc = QJsonDocument::fromJson(rawJson);
        if (!doc.isArray())
            return std::nullopt;

        CachedCatalogFolder folder;
        const QJsonArray arr = doc.array();
        folder.nodes.reserve(int(arr.size()));
        for (int i = 0; i < int(arr.size()); ++i)
            folder.nodes.append(nodeFromJson(arr.at(i).toObject()));
        folder.truncated = sqlite3_column_int(st.stmt, 1) != 0;
        folder.nextCursor = readText(st.stmt, 2);
        folder.elapsedMs = sqlite3_column_int64(st.stmt, 3);
        folder.updatedMs = sqlite3_column_int64(st.stmt, 4);
        loaded = std::move(folder);
    }

    if (loaded) {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        detail_->putFolderMemoryLocked(memKey, *loaded, maxScopes_, maxBytes_);
    }
    return loaded;
}

bool CatalogTreeCache::saveFolder(const QString &profileId,
                                  const QString &scopeKey,
                                  const CachedCatalogFolder &folder) {
    if (profileId.isEmpty() || scopeKey.isEmpty() || !detail_)
        return false;
    {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        detail_->putFolderMemoryLocked(compositeKey(profileId, scopeKey), folder, maxScopes_, maxBytes_);
    }
    return detail_->writeFolderToDisk(profileId, scopeKey, folder, maxScopes_, maxBytes_);
}

void CatalogTreeCache::saveFolderAsync(const QString &profileId,
                                       const QString &scopeKey,
                                       const CachedCatalogFolder &folder) {
    if (profileId.isEmpty() || scopeKey.isEmpty() || !detail_)
        return;
    quint64 capturedGen = 0;
    {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        detail_->putFolderMemoryLocked(compositeKey(profileId, scopeKey), folder, maxScopes_, maxBytes_);
        capturedGen = detail_->profileInvalidGen.value(profileId, 0);
    }
    const std::shared_ptr<Detail> d = detail_;
    const int capScopes = maxScopes_;
    const qint64 capBytes = maxBytes_;
    d->enqueueWrite([d, profileId, scopeKey, folder, capScopes, capBytes, capturedGen] {
        if (!d->isWriteStillValid(profileId, capturedGen))
            return;
        d->writeFolderToDisk(profileId, scopeKey, folder, capScopes, capBytes);
    });
}

CatalogScopePerf CatalogTreeCache::loadPerf(const QString &profileId,
                                            const QString &perfKey) const {
    CatalogScopePerf perf;
    if (profileId.isEmpty() || !detail_)
        return perf;
    detail_->ensurePerfLoaded();
    std::lock_guard<std::mutex> lock(detail_->memMutex);
    return detail_->perfMap.value(compositeKey(profileId, perfKey));
}

bool CatalogTreeCache::savePerf(const QString &profileId,
                                const QString &perfKey,
                                const CatalogScopePerf &perf) {
    if (profileId.isEmpty() || !detail_)
        return false;
    {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        detail_->perfMap.insert(compositeKey(profileId, perfKey), perf);
    }
    return detail_->writePerfToDisk(profileId, perfKey, perf);
}

void CatalogTreeCache::savePerfAsync(const QString &profileId,
                                     const QString &perfKey,
                                     const CatalogScopePerf &perf) {
    if (profileId.isEmpty() || !detail_)
        return;
    quint64 capturedGen = 0;
    {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        detail_->perfMap.insert(compositeKey(profileId, perfKey), perf);
        capturedGen = detail_->profileInvalidGen.value(profileId, 0);
    }
    const std::shared_ptr<Detail> d = detail_;
    d->enqueueWrite([d, profileId, perfKey, perf, capturedGen] {
        if (!d->isWriteStillValid(profileId, capturedGen))
            return;
        d->writePerfToDisk(profileId, perfKey, perf);
    });
}

void CatalogTreeCache::invalidateScope(const QString &profileId,
                                       const QString &database,
                                       const QString &schema,
                                       bool clearPerf) {
    if (profileId.isEmpty() || !detail_)
        return;
    {
        std::lock_guard<std::mutex> lock(detail_->memMutex);
        detail_->bumpProfileGenLocked(profileId);
        const QString pidPrefix = profileId + QChar(0x1f);
        for (auto it = detail_->folderMap.begin(); it != detail_->folderMap.end();) {
            if (!it.key().startsWith(pidPrefix)) {
                ++it;
                continue;
            }
            const QString scopeKey = it.key().mid(int(pidPrefix.size()));
            QString dbName;
            QString scName;
            splitScopeDatabaseSchema(scopeKey, &dbName, &scName);
            const bool match = (database.isEmpty() && schema.isEmpty()) ||
                               (schema.isEmpty() && dbName == database) ||
                               (!schema.isEmpty() && dbName == database && scName == schema);
            if (match) {
                detail_->memFolderBytes -= it->estBytes;
                it = detail_->folderMap.erase(it);
            } else {
                ++it;
            }
        }
        if (clearPerf) {
            const QString perfPrefix = (database.isEmpty() && schema.isEmpty())
                ? pidPrefix
                : (schema.isEmpty()
                    ? (pidPrefix + database + QChar(0x1f))
                    : (pidPrefix + database + QChar(0x1f) + schema + QChar(0x1f)));
            for (auto it = detail_->perfMap.begin(); it != detail_->perfMap.end();) {
                if (it.key().startsWith(perfPrefix))
                    it = detail_->perfMap.erase(it);
                else
                    ++it;
            }
        }
    }

    if (!QFileInfo::exists(dbPath_))
        return;
    std::lock_guard<std::mutex> lock(detail_->dbMutex);
    sqlite3 *handle = detail_->ensureDbLocked(true);
    if (!handle)
        return;
    {
        StmtGuard st;
        if (database.isEmpty() && schema.isEmpty()) {
            if (sqlite3_prepare_v2(handle, "DELETE FROM catalog_tree_cache WHERE profile_id = ?1",
                                   -1, &st.stmt, nullptr) == SQLITE_OK) {
                bindText(st.stmt, 1, profileId);
                sqlite3_step(st.stmt);
            }
        } else if (schema.isEmpty()) {
            if (sqlite3_prepare_v2(
                    handle,
                    "DELETE FROM catalog_tree_cache WHERE profile_id = ?1 AND database_name = ?2",
                    -1, &st.stmt, nullptr) == SQLITE_OK) {
                bindText(st.stmt, 1, profileId);
                bindText(st.stmt, 2, database);
                sqlite3_step(st.stmt);
            }
        } else {
            if (sqlite3_prepare_v2(
                    handle,
                    "DELETE FROM catalog_tree_cache "
                    "WHERE profile_id = ?1 AND database_name = ?2 AND schema_name = ?3",
                    -1, &st.stmt, nullptr) == SQLITE_OK) {
                bindText(st.stmt, 1, profileId);
                bindText(st.stmt, 2, database);
                bindText(st.stmt, 3, schema);
                sqlite3_step(st.stmt);
            }
        }
    }
    if (clearPerf) {
        StmtGuard st;
        if (database.isEmpty() && schema.isEmpty()) {
            if (sqlite3_prepare_v2(handle, "DELETE FROM catalog_perf_profile WHERE profile_id = ?1",
                                   -1, &st.stmt, nullptr) == SQLITE_OK) {
                bindText(st.stmt, 1, profileId);
                sqlite3_step(st.stmt);
            }
        } else {
            const QString rawPrefix = schema.isEmpty()
                ? (database + QChar(0x1f))
                : (database + QChar(0x1f) + schema + QChar(0x1f));
            const QString likePattern = escapeSqlLikePrefix(rawPrefix) + QLatin1Char('%');
            if (sqlite3_prepare_v2(
                    handle,
                    "DELETE FROM catalog_perf_profile "
                    "WHERE profile_id = ?1 AND perf_key LIKE ?2 ESCAPE '\\'",
                    -1, &st.stmt, nullptr) == SQLITE_OK) {
                bindText(st.stmt, 1, profileId);
                bindText(st.stmt, 2, likePattern);
                sqlite3_step(st.stmt);
            }
        }
    }
}

void CatalogTreeCache::invalidateProfile(const QString &profileId) {
    if (profileId.isEmpty() || !detail_)
        return;
    invalidateScope(profileId, {}, {}, true);
}

void CatalogTreeCache::flush() const {
    if (detail_)
        detail_->flush();
}

void CatalogTreeCache::clearMemoryCache() const {
    if (!detail_)
        return;
    std::lock_guard<std::mutex> lock(detail_->memMutex);
    detail_->folderMap.clear();
    detail_->memFolderBytes = 0;
    detail_->perfMap.clear();
    detail_->perfLoaded = false;
}

} // namespace quesail
