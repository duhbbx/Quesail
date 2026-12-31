// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/worker_protocol.hpp"
#include "quesail/quesail_engine.hpp"
#include "quesail/rpc_contract_adapters.hpp"
#include "quesail/worker_migration_hooks.hpp"
#include "worker_web_sync_rpc.hpp"
#include "worker_protocol_ext.hpp"
#include "worker_sql_outline.hpp"
#include "worker_sql_rpc_handlers.hpp"
#include "worker_table_child_batch_rpc.hpp"
#include "worker_diagnose_unused.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/health_inspection.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/object_management.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_context.hpp"
#include "quesail/result_export.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/server_tools.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/cst/formatter.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"
#include "quesail/table_ddl_comments.hpp"
#include "quesail/version.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMetaObject>
#include <QPointer>
#include <QSet>
#include <QTimer>
#include <QtEndian>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <condition_variable>
#include <deque>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif


namespace quesail {

constexpr int kMaxQueryRowsLimit = QueryLimits::kMaxRows;
constexpr qint64 kMaxQueryBytesLimit = 16 * 1024 * 1024;
constexpr int kMaxQueryCellBytesLimit = QueryLimits::kMaxCellBytes;
constexpr int kMaxScriptStatements = 200;
constexpr int kMaxSchemaNamespaces = 50;
constexpr int kMaxSchemaTables = 200;
constexpr int kMaxSlowSqlLimit = 500;
constexpr int kMaxConcurrentClients = 128;
constexpr int kMaxMetadataCacheEntries = 128;
constexpr int kMaxCatalogCacheEntries = 256;
constexpr int kMaxWarmTablesPayload = 400;

QJsonObject makeRpcErrorObject(const QJsonValue &id, int code, const QString &message, const QJsonValue &data = QJsonValue());
QJsonObject makeRpcSuccessObject(const QJsonValue &id, const QJsonValue &result);
QString inspectionCategoryKey(InspectionCategory category);
QString inspectionSeverityKey(InspectionSeverity severity);
QJsonObject serializeBlockingNode(const DbBlockingNode &node);
CatalogNode catalogNodeFromJson(const QJsonObject &obj, const QString &defaultKind = QStringLiteral("connection"));
QJsonObject catalogNodeToJson(const CatalogNode &n);
QJsonArray tablePartitionsToJson(const QVector<TablePartitionInfo> &partitions);
TableDefinition parseWorkerTableDefinition(const QJsonObject &obj, const ConnectionProfile &profile, const QJsonObject &fallbackParams, bool isBefore);
QPair<QStringList, QString> formatSqlStatementsAndPreview(const QStringList &rawStatements);
QJsonValue cellToJson(const QVariant &value);
void serializeQueryRowsAndTypes(const QueryResult &res, QStringList &alignedTypesOut, QJsonArray &jsonRowsOut);
bool parseDataFilterOp(const QString &raw, DataFilter &out);
int resolveTableColumnIndex(const TableDefinition &def, const QString &name);
QStringList buildDataCommitPreviewStatements(const ConnectionProfile &profile, const TableDefinition &tableDef, const QVector<DataRowChange> &changes);
QByteArray computeProfileFingerprint(const ConnectionProfile &profile);
bool parseWorkerConnectionProfile(const QJsonObject &obj, const QString &databaseOverride, ConnectionProfile &profileOut, QString *error);
QString scrubWorkerSecret(const QString &text, const QString &password);

struct SessionPoolKey {
    QString tenantUserId;
    QString connectionId;
    QString database;
    bool readOnly = false;
    QString schema;

    bool operator==(const SessionPoolKey &other) const {
        return tenantUserId == other.tenantUserId &&
               connectionId == other.connectionId &&
               database == other.database &&
               readOnly == other.readOnly &&
               schema == other.schema;
    }
};

struct PooledSessionEntry {
    SessionPoolKey key;
    QByteArray fingerprint;
    std::unique_ptr<Database> db;
    qint64 lastUsedMs = 0;
    bool inUse = false;
};

class DatabaseSessionPool {
public:
    DatabaseSessionPool(int maxConnections, qint64 idleTimeoutMs)
        : maxConnections_(std::max(1, maxConnections)),
          idleTimeoutMs_(std::max<qint64>(1000, idleTimeoutMs)) {}

    ~DatabaseSessionPool() {
        clear();
    }

    class Lease {
    public:
        Lease() = default;
        Lease(DatabaseSessionPool *pool, std::shared_ptr<PooledSessionEntry> entry)
            : pool_(pool), entry_(std::move(entry)) {}
        explicit Lease(std::unique_ptr<Database> transient)
            : transient_(std::move(transient)) {}

        Lease(const Lease &) = delete;
        Lease &operator=(const Lease &) = delete;
        Lease(Lease &&other) noexcept
            : pool_(other.pool_),
              entry_(std::move(other.entry_)),
              transient_(std::move(other.transient_)),
              invalidated_(other.invalidated_) {
            other.pool_ = nullptr;
        }
        Lease &operator=(Lease &&other) noexcept {
            if (this != &other) {
                release();
                pool_ = other.pool_;
                entry_ = std::move(other.entry_);
                transient_ = std::move(other.transient_);
                invalidated_ = other.invalidated_;
                other.pool_ = nullptr;
            }
            return *this;
        }

        ~Lease() {
            release();
        }

        Database *get() const {
            if (transient_)
                return transient_.get();
            return entry_ ? entry_->db.get() : nullptr;
        }

        Database *operator->() const { return get(); }
        Database &operator*() const { return *get(); }

        void invalidate() { invalidated_ = true; }

        void release() {
            if (transient_) {
                transient_.reset();
                return;
            }
            if (pool_ && entry_) {
                pool_->releaseEntry(entry_, invalidated_);
                entry_.reset();
                pool_ = nullptr;
            }
        }

    private:
        DatabaseSessionPool *pool_ = nullptr;
        std::shared_ptr<PooledSessionEntry> entry_;
        std::unique_ptr<Database> transient_;
        bool invalidated_ = false;
    };

    Lease acquire(const SessionPoolKey &key,
                  const ConnectionProfile &profile,
                  bool ticketExec) {
        if (ticketExec) {
            return Lease(connectDatabase(profile));
        }

        const QByteArray fingerprint = computeProfileFingerprint(profile);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

        std::vector<std::shared_ptr<PooledSessionEntry>> evicted;
        std::shared_ptr<PooledSessionEntry> candidate;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            evictExpiredLocked(nowMs, idleTimeoutMs_, evicted);

            for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                const auto &entry = *it;
                if (!entry->inUse && entry->key == key) {
                    if (entry->fingerprint == fingerprint && entry->db && entry->db->healthy()) {
                        entry->inUse = true;
                        entry->lastUsedMs = nowMs;
                        candidate = entry;
                        break;
                    }
                    evicted.push_back(entry);
                    entries_.erase(it);
                    break;
                }
            }
        }
        evicted.clear();

        if (candidate)
            return Lease(this, std::move(candidate));

        // Connect outside the pool mutex so slow network handshakes do not stall other tenants.
        auto db = connectDatabase(profile);

        std::vector<std::shared_ptr<PooledSessionEntry>> displaced;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return Lease(std::move(db));

            if (static_cast<int>(entries_.size()) >= maxConnections_) {
                int oldestIdx = -1;
                qint64 oldestMs = std::numeric_limits<qint64>::max();
                for (int i = 0; i < static_cast<int>(entries_.size()); ++i) {
                    if (!entries_[static_cast<std::size_t>(i)]->inUse &&
                        entries_[static_cast<std::size_t>(i)]->lastUsedMs < oldestMs) {
                        oldestMs = entries_[static_cast<std::size_t>(i)]->lastUsedMs;
                        oldestIdx = i;
                    }
                }
                if (oldestIdx >= 0) {
                    displaced.push_back(entries_[static_cast<std::size_t>(oldestIdx)]);
                    entries_.erase(entries_.begin() + oldestIdx);
                } else {
                    // All pool slots are actively in use; fall back to a short-lived lease.
                    return Lease(std::move(db));
                }
            }

            auto entry = std::make_shared<PooledSessionEntry>();
            entry->key = key;
            entry->fingerprint = fingerprint;
            entry->db = std::move(db);
            entry->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            entry->inUse = true;
            entries_.push_back(entry);
            return Lease(this, std::move(entry));
        }
    }

    int count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return static_cast<int>(entries_.size());
    }

    int evictIdle(qint64 overrideMaxIdleMs = -1) {
        const qint64 maxIdle = overrideMaxIdleMs >= 0 ? overrideMaxIdleMs : idleTimeoutMs_;
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        std::vector<std::shared_ptr<PooledSessionEntry>> evicted;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            evictExpiredLocked(nowMs, maxIdle, evicted);
        }
        const int removed = static_cast<int>(evicted.size());
        evicted.clear();
        return removed;
    }

    void clear() {
        std::vector<std::shared_ptr<PooledSessionEntry>> all;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping_ = true;
            all.swap(entries_);
        }
        all.clear();
    }

private:
    void releaseEntry(const std::shared_ptr<PooledSessionEntry> &entry, bool invalidated) {
        std::shared_ptr<PooledSessionEntry> toDestroy;
        const bool keep = !invalidated && entry->db && entry->db->healthy();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || !keep) {
                for (auto it = entries_.begin(); it != entries_.end(); ++it) {
                    if (*it == entry) {
                        toDestroy = *it;
                        entries_.erase(it);
                        break;
                    }
                }
                entry->inUse = false;
            } else {
                entry->inUse = false;
                entry->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
            }
        }
        toDestroy.reset();
    }

    void evictExpiredLocked(qint64 nowMs,
                            qint64 maxIdleMs,
                            std::vector<std::shared_ptr<PooledSessionEntry>> &evictedOut) {
        for (auto it = entries_.begin(); it != entries_.end();) {
            const auto &entry = *it;
            if (!entry->inUse && (nowMs - entry->lastUsedMs) >= maxIdleMs) {
                evictedOut.push_back(entry);
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
    }

    int maxConnections_ = 64;
    qint64 idleTimeoutMs_ = 300000;
    mutable std::mutex mutex_;
    std::vector<std::shared_ptr<PooledSessionEntry>> entries_;
    bool stopping_ = false;
};

class LanePool {
public:
    LanePool(int threadCount, int maxQueueDepth)
        : maxQueueDepth_(std::max(1, maxQueueDepth)) {
        const int count = std::max(1, threadCount);
        workers_.reserve(static_cast<std::size_t>(count));
        for (int i = 0; i < count; ++i)
            workers_.emplace_back([this] { workerLoop(); });
    }

    ~LanePool() {
        stop();
    }

    bool tryEnqueue(std::function<void()> task) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_ || static_cast<int>(queue_.size()) >= maxQueueDepth_)
                return false;
            queue_.push_back(std::move(task));
        }
        cv_.notify_one();
        return true;
    }

    void stop() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (stopping_)
                return;
            stopping_ = true;
        }
        cv_.notify_all();
        for (auto &t : workers_) {
            if (t.joinable())
                t.join();
        }
        workers_.clear();
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
    }

private:
    void workerLoop() {
        for (;;) {
            std::function<void()> task;
            {
                std::unique_lock<std::mutex> lock(mutex_);
                cv_.wait(lock, [this] { return stopping_ || !queue_.empty(); });
                if (stopping_ && queue_.empty())
                    return;
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            if (task)
                task();
        }
    }

    int maxQueueDepth_ = 64;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::function<void()>> queue_;
    std::vector<std::thread> workers_;
    bool stopping_ = false;
};

struct ClientConnectionState {
    QByteArray buffer;
    bool failed = false;
    std::mutex cancelMutex;
    QVector<Cancellation> activeCancellations;

    void addCancellation(const Cancellation &token) {
        if (!token)
            return;
        std::lock_guard<std::mutex> lock(cancelMutex);
        activeCancellations.append(token);
    }

    void removeCancellation(const Cancellation &token) {
        std::lock_guard<std::mutex> lock(cancelMutex);
        for (int i = activeCancellations.size() - 1; i >= 0; --i) {
            if (activeCancellations.at(i) == token)
                activeCancellations.removeAt(i);
        }
    }

    void cancelAll() {
        std::lock_guard<std::mutex> lock(cancelMutex);
        for (const auto &token : std::as_const(activeCancellations)) {
            if (token)
                token->store(true);
        }
    }
};

struct CachedMetadataEntry {
    QString tenantUserId;
    QString connectionId;
    QString database;
    QString schema;
    MetadataSnapshotPtr snapshot;
    qint64 storedMs = 0;
};

struct CachedJsonEntry {
    QString tenantUserId;
    QString connectionId;
    QString database;
    QJsonObject payload;
    qint64 storedMs = 0;
};

template <typename MapT>
void trimOldestCacheEntry(MapT &cache, int maxEntries) {
    while (cache.size() >= maxEntries && !cache.isEmpty()) {
        auto oldestIt = cache.begin();
        for (auto it = cache.begin(); it != cache.end(); ++it) {
            if (it.value().storedMs < oldestIt.value().storedMs)
                oldestIt = it;
        }
        cache.erase(oldestIt);
    }
}

struct WorkerRpcServer::Impl {
    WorkerRpcServer *owner = nullptr;
    WorkerServerConfig config;
    QLocalServer *localServer = nullptr;
    QTimer *evictionTimer = nullptr;
    std::unique_ptr<LanePool> fastPool;
    std::unique_ptr<LanePool> queryPool;
    std::unique_ptr<DatabaseSessionPool> sessionPool;
    QuesailEngine engine_{EngineConfig{EngineDeploymentMode::InProcess, true, 64}};

    std::mutex metadataCacheMutex;
    QHash<QString, CachedMetadataEntry> metadataCache;
    QHash<QString, CachedJsonEntry> schemaResultCache;
    QHash<QString, CachedJsonEntry> catalogResultCache;

    MetadataSnapshotPtr lookupCachedMetadata(const QString &tenantUserId, const QString &connectionId,
                                             const QString &database, const QString &schema = {}) {
        const QString connId = connectionId.trimmed(), reqSch = schema.trimmed();
        if (connId.isEmpty()) return {};
        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        const auto coversSchema = [&](const MetadataSnapshotPtr &snap) {
            if (!snap) return false;
            if (reqSch.isEmpty() || snap->schema.compare(reqSch, Qt::CaseInsensitive) == 0) return true;
            const bool multi = usesNativePostgres(snap->driver) || isMySqlFamily(snap->driver) ||
                snap->driver == DatabaseKind::SQLServer || snap->driver == DatabaseKind::SQLite ||
                usesRemoteSqliteDialect(snap->driver);
            if (multi && snap->schema.isEmpty()) return true;
            return snap->searchPath.size() == 1 && snap->searchPath.first().compare(reqSch, Qt::CaseInsensitive) == 0;
        };
        const auto makeKey = [&](const QString &db, const QString &sch) {
            return tenantUserId.trimmed() + QLatin1Char('\n') + connId + QLatin1Char('\n') + db + QLatin1Char('\n') + sch;
        };
        const auto tryKey = [&](const QString &key) -> MetadataSnapshotPtr {
            const auto it = metadataCache.find(key);
            if (it == metadataCache.end()) return {};
            if (it->snapshot && it->snapshot->usable(now)) return it->snapshot;
            metadataCache.erase(it);
            return {};
        };
        if (auto exact = tryKey(makeKey(database, reqSch))) return exact;
        if (!reqSch.isEmpty()) {
            if (auto dbWide = tryKey(makeKey(database, QString())); coversSchema(dbWide)) return dbWide;
        }
        // Handle file databases where callers might pass "" or "main" instead of file path.
        MetadataSnapshotPtr bestFallback;
        for (auto it = metadataCache.begin(); it != metadataCache.end();) {
            if (!it->snapshot || !it->snapshot->usable(now)) { it = metadataCache.erase(it); continue; }
            const bool sameConn = it->tenantUserId == tenantUserId.trimmed() && it->connectionId == connId;
            if (sameConn && coversSchema(it->snapshot) &&
                (database.isEmpty() || (database == QLatin1String("main") && isFileDatabase(it->snapshot->driver)) || it->database == database)) {
                if (!bestFallback || it->snapshot->refreshedMs > bestFallback->refreshedMs) bestFallback = it->snapshot;
            }
            ++it;
        }
        return bestFallback;
    }

    MetadataSnapshotPtr ensureMetadataSnapshot(const QString &tenantUserId,
                                               const ConnectionProfile &profileIn,
                                               const QString &schema,
                                               const Cancellation &cancel,
                                               bool forceRefresh,
                                               bool *fromCacheOut,
                                               QString *errorOut,
                                               bool *connectionErrOut) {
        if (fromCacheOut)
            *fromCacheOut = false;
        if (errorOut)
            errorOut->clear();
        if (connectionErrOut)
            *connectionErrOut = false;

        ConnectionProfile profile = profileIn;
        const QString canonicalDb = metadataDatabase(profile, profile.database);
        profile.database = canonicalDb;

        if (!forceRefresh) {
            if (auto cached = lookupCachedMetadata(tenantUserId, profile.id, canonicalDb, schema)) {
                if (fromCacheOut)
                    *fromCacheOut = true;
                return cached;
            }
        }

        if (cancel && cancel->load()) {
            if (errorOut)
                *errorOut = QStringLiteral("request cancelled");
            return {};
        }

        const QString trimmedTenant = tenantUserId.trimmed();
        const SessionPoolKey poolKey{
            trimmedTenant,
            profile.id,
            profile.database,
            profile.readOnly,
        };

        DatabaseSessionPool::Lease lease;
        try {
            lease = sessionPool->acquire(poolKey, profile, false);
        } catch (const std::exception &ex) {
            if (connectionErrOut)
                *connectionErrOut = true;
            if (errorOut)
                *errorOut = scrubWorkerSecret(QString::fromUtf8(ex.what()), profile.password);
            return {};
        }

        try {
            MetadataSnapshot collected = collectMetadata(*lease, profile, schema, cancel);
            if (cancel && cancel->load()) {
                lease.invalidate();
                if (errorOut)
                    *errorOut = QStringLiteral("request cancelled");
                return {};
            }
            if (collected.refreshedMs <= 0)
                collected.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            if (!collected.invalidated)
                collected.verified = true;
            collected.profileId = profile.id;
            if (collected.database.isEmpty())
                collected.database = canonicalDb;

            auto snapshotPtr = std::make_shared<const MetadataSnapshot>(std::move(collected));
            if (!profile.id.trimmed().isEmpty()) {
                const QString cacheKey = trimmedTenant + QLatin1Char('\n') + profile.id.trimmed() +
                                         QLatin1Char('\n') + snapshotPtr->database +
                                         QLatin1Char('\n') + schema.trimmed();
                std::lock_guard<std::mutex> lock(metadataCacheMutex);
                trimOldestCacheEntry(metadataCache, kMaxMetadataCacheEntries);
                metadataCache.insert(cacheKey, CachedMetadataEntry{
                    trimmedTenant,
                    profile.id.trimmed(),
                    snapshotPtr->database,
                    schema.trimmed(),
                    snapshotPtr,
                    QDateTime::currentMSecsSinceEpoch(),
                });
            }
            return snapshotPtr;
        } catch (const std::exception &ex) {
            const QString msg = QString::fromUtf8(ex.what());
            if (isTransientDisconnectError(msg) || requiresSessionReconnectBeforeRetry(msg))
                lease.invalidate();
            if (errorOut)
                *errorOut = scrubWorkerSecret(msg, profile.password);
            return {};
        }
    }

    int invalidateMetadataCaches(const QString &tenantUserId,
                                 const QString &connectionId,
                                 const QString &database = {}) {
        const QString connId = connectionId.trimmed();
        if (connId.isEmpty())
            return 0;
        const QString trimmedTenant = tenantUserId.trimmed();
        const QString trimmedDb = database.trimmed();
        int removed = 0;

        auto eraseMatching = [&](auto &cache) {
            for (auto it = cache.begin(); it != cache.end();) {
                const bool matchTenant = trimmedTenant.isEmpty() || it->tenantUserId == trimmedTenant;
                const bool matchConn = it->connectionId == connId;
                const bool matchDb = trimmedDb.isEmpty() ||
                                     it->database.isEmpty() ||
                                     it->database == trimmedDb ||
                                     trimmedDb == QLatin1String("main");
                if (matchTenant && matchConn && matchDb) {
                    it = cache.erase(it);
                    ++removed;
                } else {
                    ++it;
                }
            }
        };

        std::lock_guard<std::mutex> lock(metadataCacheMutex);
        eraseMatching(metadataCache);
        eraseMatching(schemaResultCache);
        eraseMatching(catalogResultCache);
        return removed;
    }

    QSet<QLocalSocket *> openSockets;
    std::mutex cancelMapMutex;
    QHash<QString, Cancellation> activeRequests;
    bool stopping = false;

    void onNewConnection();
    void handleReadyRead(QLocalSocket *socket, const std::shared_ptr<ClientConnectionState> &client);
    void dispatchEnvelope(QLocalSocket *socket,
                          const std::shared_ptr<ClientConnectionState> &client,
                          const QByteArray &payload);
    void sendFrameOnSocketThread(const QPointer<QLocalSocket> &socketPtr,
                                 const std::shared_ptr<ClientConnectionState> &client,
                                 const QByteArray &frame,
                                 bool closeAfter = false);

    QString registerCancellation(const QString &requestId, const Cancellation &cancel);
    void unregisterCancellation(const QString &requestId, const Cancellation &cancel);
    bool triggerCancel(const QString &requestId);

    QJsonObject executeMethod(const QString &method,
                              const QJsonValue &id,
                              const QJsonObject &params,
                              const Cancellation &cancel);

    QJsonObject handlePing(const QJsonValue &id);
    QJsonObject handleQuery(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSchema(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleCatalog(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleTableDetail(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleStatementTemplate(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleTableActionSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleTableDdlPreview(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleSchemaCompare(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDataCompare(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleObjectDependencies(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleExportResult(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleObjectSource(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleWarmMetadata(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleInvalidateMetadata(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleTableData(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDataCommit(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleExplain(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handlePolicyCheck(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleRollbackPlan(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleHealthInspect(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleDbMonitor(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleSlowSql(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleKillSession(const QJsonValue &id, const QJsonObject &params, const Cancellation &cancel);
    QJsonObject handleServerOpsParse(const QJsonValue &id, const QJsonObject &params);
    QJsonObject handleCancel(const QJsonValue &id, const QJsonObject &params);
};


} // namespace quesail
