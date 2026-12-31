// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "scope_catalog_service.hpp"

#include "background_job.hpp"
#include "catalog_surface_spec.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/schema_data_compare.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QScopeGuard>
#include <QThread>
#include <algorithm>

namespace quesail::ui {

namespace {

QString listCacheKey(bool isSchemas, const QString &profileId, const QString &database) {
    return (isSchemas ? QStringLiteral("S|") : QStringLiteral("D|")) +
           profileId + QLatin1Char('|') + database.trimmed();
}

QString tableCacheKey(const QString &profileId, const QString &database, const QString &schema) {
    return QStringLiteral("T|") + profileId + QLatin1Char('|') +
           database.trimmed() + QLatin1Char('|') + schema.trimmed();
}

void sortUniqueInsensitive(QStringList &items) {
    std::sort(items.begin(), items.end(), [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
}

template <typename MapType>
void evictOldestIfFull(MapType &map, int maxEntries) {
    while (int(map.size()) >= maxEntries && !map.isEmpty()) {
        auto oldest = map.begin();
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (it.value().expiresAtMs < oldest.value().expiresAtMs)
                oldest = it;
        }
        map.erase(oldest);
    }
}

template <typename ListenerVec>
bool allListenersCancelled(const ListenerVec &listeners) {
    for (int i = 0; i < int(listeners.size()); ++i) {
        const auto &l = listeners.at(i);
        if (l.context && (!l.cancel || !l.cancel->load()))
            return false;
    }
    return true;
}

} // namespace

ScopeCatalogService &ScopeCatalogService::instance() {
    static ScopeCatalogService sInstance;
    return sInstance;
}

ScopeCatalogService::ScopeCatalogService(QObject *parent) : QObject(parent) {
    if (auto *app = QCoreApplication::instance()) {
        connect(app, &QCoreApplication::aboutToQuit, this, &ScopeCatalogService::shutdown);
    }
}

ScopeCatalogService::~ScopeCatalogService() {
    shutdown();
}

QStringList ScopeCatalogService::extractDatabaseNames(const QVector<CatalogNode> &nodes) {
    QStringList out;
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto &n = nodes.at(i);
        const bool isDb = (n.kind == QLatin1String("database") ||
                           n.kind == QLatin1String("redisDatabase") ||
                           n.kind == QLatin1String("vectorDatabase") ||
                           n.kind == QLatin1String("nacosNamespace"));
        const QString val = n.database.trimmed().isEmpty() ? n.name.trimmed() : n.database.trimmed();
        if (isDb && !val.isEmpty() && !out.contains(val))
            out.append(val);
    }
    sortUniqueInsensitive(out);
    return out;
}

QStringList ScopeCatalogService::extractSchemaNames(const QVector<CatalogNode> &nodes,
                                                    const QString &databaseFilter) {
    QStringList out;
    const QString dbTrim = databaseFilter.trimmed();
    for (int i = 0; i < int(nodes.size()); ++i) {
        const auto &n = nodes.at(i);
        if (n.kind != QLatin1String("schema"))
            continue;
        if (!dbTrim.isEmpty() && !n.database.isEmpty() &&
            n.database.compare(dbTrim, Qt::CaseInsensitive) != 0)
            continue;
        const QString val = n.schema.trimmed().isEmpty() ? n.name.trimmed() : n.schema.trimmed();
        if (!val.isEmpty() && !out.contains(val))
            out.append(val);
    }
    sortUniqueInsensitive(out);
    return out;
}

void ScopeCatalogService::pruneExpiredCaches(qint64 nowMs) const {
    for (auto it = listCache_.begin(); it != listCache_.end();) {
        if (it.value().expiresAtMs <= nowMs)
            it = listCache_.erase(it);
        else
            ++it;
    }
    for (auto it = tableCache_.begin(); it != tableCache_.end();) {
        if (it.value().expiresAtMs <= nowMs)
            it = tableCache_.erase(it);
        else
            ++it;
    }
}

QStringList ScopeCatalogService::cachedDatabases(const QString &profileId,
                                                 const QVector<CatalogNode> &navFallback) const {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    pruneExpiredCaches(nowMs);
    if (!profileId.isEmpty()) {
        const auto it = listCache_.constFind(listCacheKey(false, profileId, {}));
        if (it != listCache_.constEnd() && it.value().expiresAtMs > nowMs && !it.value().items.isEmpty())
            return it.value().items;
    }
    return extractDatabaseNames(navFallback);
}

QStringList ScopeCatalogService::cachedSchemas(const QString &profileId,
                                               const QString &database,
                                               const QVector<CatalogNode> &navFallback) const {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    pruneExpiredCaches(nowMs);
    if (!profileId.isEmpty()) {
        const auto it = listCache_.constFind(listCacheKey(true, profileId, database));
        if (it != listCache_.constEnd() && it.value().expiresAtMs > nowMs && !it.value().items.isEmpty())
            return it.value().items;
    }
    return extractSchemaNames(navFallback, database);
}

QVector<CatalogNode> ScopeCatalogService::cachedTables(const QString &profileId,
                                                       const QString &database,
                                                       const QString &schema) const {
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    pruneExpiredCaches(nowMs);
    if (!profileId.isEmpty()) {
        const auto it = tableCache_.constFind(tableCacheKey(profileId, database, schema));
        if (it != tableCache_.constEnd() && it.value().expiresAtMs > nowMs)
            return it.value().tables;
    }
    return {};
}

void ScopeCatalogService::invalidateProfile(const QString &profileId) {
    if (profileId.isEmpty())
        return;
    for (auto it = listCache_.begin(); it != listCache_.end();) {
        if (it.value().profileId == profileId)
            it = listCache_.erase(it);
        else
            ++it;
    }
    for (auto it = tableCache_.begin(); it != tableCache_.end();) {
        if (it.value().profileId == profileId)
            it = tableCache_.erase(it);
        else
            ++it;
    }
}

void ScopeCatalogService::notifyProfileAuthenticated(const QString &profileId) {
    if (profileId.isEmpty() || shuttingDown_ || activeAuthNotifications_.contains(profileId))
        return;
    activeAuthNotifications_.insert(profileId);
    const auto guard = qScopeGuard([this, profileId] {
        activeAuthNotifications_.remove(profileId);
    });
    emit profileAuthenticated(profileId);
}

void ScopeCatalogService::syncConnectedProfiles(const QVector<ConnectionProfile> &profiles,
                                                const std::function<bool(const QString &)> &isConnected) {
    if (shuttingDown_ || !isConnected)
        return;
    QSet<QString> nowConnected;
    QStringList newlyConnected;
    for (int i = 0; i < int(profiles.size()); ++i) {
        const QString &pid = profiles.at(i).id;
        if (isConnected(pid)) {
            nowConnected.insert(pid);
            if (!lastConnectedProfiles_.contains(pid))
                newlyConnected.append(pid);
        }
    }
    lastConnectedProfiles_ = nowConnected;
    for (int i = 0; i < int(newlyConnected.size()); ++i)
        notifyProfileAuthenticated(newlyConnected.at(i));
}

void ScopeCatalogService::trackThread(QThread *thread, const Cancellation &cancel) {
    activeThreads_.append(thread);
    if (cancel)
        activeCancels_.append(cancel);
}

void ScopeCatalogService::untrackThread(QThread *thread, const Cancellation &cancel) {
    for (int i = int(activeThreads_.size()) - 1; i >= 0; --i) {
        if (!activeThreads_.at(i) || activeThreads_.at(i) == thread)
            activeThreads_.removeAt(i);
    }
    if (cancel) {
        for (int i = int(activeCancels_.size()) - 1; i >= 0; --i) {
            if (activeCancels_.at(i) == cancel)
                activeCancels_.removeAt(i);
        }
    }
}

void ScopeCatalogService::shutdown() {
    shuttingDown_ = true;
    for (int i = 0; i < int(activeCancels_.size()); ++i) {
        if (activeCancels_.at(i))
            activeCancels_.at(i)->store(true);
    }
    for (auto it = inFlightLists_.begin(); it != inFlightLists_.end(); ++it) {
        if (it.value() && it.value()->cancel)
            it.value()->cancel->store(true);
    }
    for (auto it = inFlightTables_.begin(); it != inFlightTables_.end(); ++it) {
        if (it.value() && it.value()->cancel)
            it.value()->cancel->store(true);
    }
    inFlightLists_.clear();
    inFlightTables_.clear();

    const QVector<QPointer<QThread>> threads = activeThreads_;
    activeThreads_.clear();
    activeCancels_.clear();
    for (int i = 0; i < int(threads.size()); ++i) {
        QThread *t = threads.at(i).data();
        if (t && t != QThread::currentThread()) {
            t->disconnect(this);
            t->wait();
        }
    }
}

void ScopeCatalogService::fetchDatabases(const ConnectionProfile &profile,
                                         bool silent,
                                         const QObject *context,
                                         std::function<void(const ScopeListResult &)> onDone,
                                         Cancellation cancel) {
    startListFetch(false, profile, {}, silent, context, std::move(onDone), std::move(cancel));
}

void ScopeCatalogService::fetchSchemas(const ConnectionProfile &profile,
                                       const QString &database,
                                       bool silent,
                                       const QObject *context,
                                       std::function<void(const ScopeListResult &)> onDone,
                                       Cancellation cancel) {
    startListFetch(true, profile, database, silent, context, std::move(onDone), std::move(cancel));
}

void ScopeCatalogService::startListFetch(bool isSchemas,
                                         const ConnectionProfile &profile,
                                         const QString &database,
                                         bool silent,
                                         const QObject *context,
                                         std::function<void(const ScopeListResult &)> onDone,
                                         Cancellation cancel) {
    if (!onDone || shuttingDown_)
        return;

    ConnectionProfile work = profile;
    if (silent && !tryPrepareSilentCredentials(work)) {
        ScopeListResult r;
        r.needsCredentials = true;
        onDone(r);
        return;
    }

    const QString dbTrim = database.trimmed();
    const QString key = listCacheKey(isSchemas, work.id, dbTrim);

    ListListener listener;
    listener.context = context;
    listener.callback = std::move(onDone);
    listener.cancel = cancel;

    auto existingIt = inFlightLists_.find(key);
    if (existingIt != inFlightLists_.end() && existingIt.value() &&
        existingIt.value()->cancel && !existingIt.value()->cancel->load()) {
        existingIt.value()->listeners.append(listener);
        return;
    }

    const auto spec = scopeNamespaceSpec(work);
    const auto sharedCancel = cancellation();
    auto state = std::make_shared<InFlightList>();
    state->cancel = sharedCancel;
    state->listeners.append(listener);
    inFlightLists_.insert(key, state);

    struct Outcome {
        QStringList items;
        QString error;
        bool cancelled = false;
    };
    auto outcome = std::make_shared<Outcome>();
    const QString profileId = work.id;
    QPointer<ScopeCatalogService> self(this);

    QThread *thread = createGuardedThread(
        isSchemas ? "scope-schemas" : "scope-databases",
        [work, spec, isSchemas, dbTrim, sharedCancel, outcome]() mutable {
            work.advanced.initialSql.clear();
            if (isFileDatabase(work.driver))
                work.readOnly = true;
            if (isSchemas && !spec.schemaAtRoot && !dbTrim.isEmpty())
                work.database = dbTrim;
            if (sharedCancel && sharedCancel->load()) {
                outcome->cancelled = true;
                return;
            }
            auto db = connectDatabase(work);
            if (!db || (sharedCancel && sharedCancel->load())) {
                outcome->cancelled = true;
                return;
            }
            CatalogNode parent;
            if (isSchemas && !spec.schemaAtRoot && !dbTrim.isEmpty()) {
                parent.kind = QStringLiteral("database");
                parent.name = dbTrim;
                parent.database = dbTrim;
            } else {
                parent.kind = QStringLiteral("connection");
                parent.name = work.name;
            }
            parent.expandable = true;
            const auto cat = loadCatalog(*db, work, parent, sharedCancel);
            outcome->cancelled = cat.cancelled || (sharedCancel && sharedCancel->load());
            outcome->error = cat.error;
            if (!outcome->cancelled && outcome->error.isEmpty()) {
                outcome->items = isSchemas
                    ? ScopeCatalogService::extractSchemaNames(cat.nodes, spec.schemaAtRoot ? QString{} : dbTrim)
                    : ScopeCatalogService::extractDatabaseNames(cat.nodes);
            }
        },
        [outcome](const QString &err) { outcome->error = err; });

    state->thread = thread;
    trackThread(thread, sharedCancel);

    connect(thread, &QThread::finished, this, [self, thread, key, profileId, state, sharedCancel, outcome]() {
        if (!self)
            return;
        self->untrackThread(thread, sharedCancel);
        auto it = self->inFlightLists_.find(key);
        if (it != self->inFlightLists_.end() && it.value() == state)
            self->inFlightLists_.erase(it);

        ScopeListResult result;
        result.cancelled = outcome->cancelled;
        result.error = outcome->error;
        result.items = outcome->items;
        if (!result.cancelled && result.error.isEmpty() && !profileId.isEmpty()) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            self->pruneExpiredCaches(nowMs);
            evictOldestIfFull(self->listCache_, kMaxCacheEntries);
            ListCacheEntry entry;
            entry.profileId = profileId;
            entry.items = result.items;
            entry.expiresAtMs = nowMs + kCacheTtlMs;
            self->listCache_.insert(key, entry);
        }

        const bool allCancelled = allListenersCancelled(state->listeners);
        for (int i = 0; i < int(state->listeners.size()); ++i) {
            const auto &l = state->listeners.at(i);
            if (!l.context || !l.callback)
                continue;
            if (l.cancel && l.cancel->load())
                continue;
            if (allCancelled)
                break;
            l.callback(result);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

void ScopeCatalogService::fetchTables(const ConnectionProfile &profile,
                                      const QString &database,
                                      const QString &schema,
                                      bool silent,
                                      const QObject *context,
                                      std::function<void(const ScopeTableResult &)> onDone,
                                      Cancellation cancel) {
    if (!onDone || shuttingDown_)
        return;

    ConnectionProfile work = profile;
    if (silent && !tryPrepareSilentCredentials(work)) {
        ScopeTableResult r;
        r.needsCredentials = true;
        onDone(r);
        return;
    }

    const QString dbTrim = database.trimmed();
    const QString schTrim = schema.trimmed();
    const QString key = tableCacheKey(work.id, dbTrim, schTrim);

    TableListener listener;
    listener.context = context;
    listener.callback = std::move(onDone);
    listener.cancel = cancel;

    auto existingIt = inFlightTables_.find(key);
    if (existingIt != inFlightTables_.end() && existingIt.value() &&
        existingIt.value()->cancel && !existingIt.value()->cancel->load()) {
        existingIt.value()->listeners.append(listener);
        return;
    }

    const auto sharedCancel = cancellation();
    auto state = std::make_shared<InFlightTable>();
    state->cancel = sharedCancel;
    state->listeners.append(listener);
    inFlightTables_.insert(key, state);

    struct Outcome {
        QVector<CatalogNode> tables;
        QString error;
        bool cancelled = false;
    };
    auto outcome = std::make_shared<Outcome>();
    const QString profileId = work.id;
    QPointer<ScopeCatalogService> self(this);

    QThread *thread = createGuardedThread(
        "scope-tables",
        [work, dbTrim, schTrim, sharedCancel, outcome]() mutable {
            work.advanced.initialSql.clear();
            if (isFileDatabase(work.driver))
                work.readOnly = true;
            CatalogNode scopeNode;
            if (!schTrim.isEmpty()) {
                scopeNode.kind = QStringLiteral("schema");
                scopeNode.name = schTrim;
                scopeNode.database = dbTrim;
                scopeNode.schema = schTrim;
            } else if (!dbTrim.isEmpty()) {
                scopeNode.kind = QStringLiteral("database");
                scopeNode.name = dbTrim;
                scopeNode.database = dbTrim;
            } else {
                scopeNode.kind = QStringLiteral("connection");
                scopeNode.name = work.name;
            }
            const auto scoped = scopeDatabase(work, scopeNode);
            auto db = connectDatabase(scoped);
            if (!db || (sharedCancel && sharedCancel->load())) {
                outcome->cancelled = true;
                return;
            }
            outcome->tables = collectScopeTables(*db, scoped, scopeNode, sharedCancel);
            if (sharedCancel && sharedCancel->load())
                outcome->cancelled = true;
        },
        [outcome](const QString &err) { outcome->error = err; });

    state->thread = thread;
    trackThread(thread, sharedCancel);

    connect(thread, &QThread::finished, this, [self, thread, key, profileId, state, sharedCancel, outcome]() {
        if (!self)
            return;
        self->untrackThread(thread, sharedCancel);
        auto it = self->inFlightTables_.find(key);
        if (it != self->inFlightTables_.end() && it.value() == state)
            self->inFlightTables_.erase(it);

        ScopeTableResult result;
        result.cancelled = outcome->cancelled;
        result.error = outcome->error;
        result.tables = outcome->tables;
        if (!result.cancelled && result.error.isEmpty() && !profileId.isEmpty()) {
            const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
            self->pruneExpiredCaches(nowMs);
            evictOldestIfFull(self->tableCache_, kMaxCacheEntries);
            TableCacheEntry entry;
            entry.profileId = profileId;
            entry.tables = result.tables;
            entry.expiresAtMs = nowMs + kCacheTtlMs;
            self->tableCache_.insert(key, entry);
        }

        const bool allCancelled = allListenersCancelled(state->listeners);
        for (int i = 0; i < int(state->listeners.size()); ++i) {
            const auto &l = state->listeners.at(i);
            if (!l.context || !l.callback)
                continue;
            if (l.cancel && l.cancel->load())
                continue;
            if (allCancelled)
                break;
            l.callback(result);
        }
    });
    connect(thread, &QThread::finished, thread, &QObject::deleteLater);
    thread->start();
}

} // namespace quesail::ui
