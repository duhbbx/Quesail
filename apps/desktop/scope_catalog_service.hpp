// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/catalog.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QStringList>
#include <QVector>
#include <functional>
#include <memory>

class QThread;

namespace quesail::ui {

struct ScopeListResult {
    QStringList items;
    QString error;
    bool needsCredentials = false;
    bool cancelled = false;
};

struct ScopeTableResult {
    QVector<CatalogNode> tables;
    QString error;
    bool needsCredentials = false;
    bool cancelled = false;
};

class ScopeCatalogService final : public QObject {
    Q_OBJECT

public:
    static ScopeCatalogService &instance();

    explicit ScopeCatalogService(QObject *parent = nullptr);
    ~ScopeCatalogService() override;

    static QStringList extractDatabaseNames(const QVector<CatalogNode> &nodes);
    static QStringList extractSchemaNames(const QVector<CatalogNode> &nodes,
                                          const QString &databaseFilter = {});

    QStringList cachedDatabases(const QString &profileId,
                                const QVector<CatalogNode> &navFallback = {}) const;
    QStringList cachedSchemas(const QString &profileId,
                              const QString &database = {},
                              const QVector<CatalogNode> &navFallback = {}) const;
    QVector<CatalogNode> cachedTables(const QString &profileId,
                                      const QString &database = {},
                                      const QString &schema = {}) const;

    void invalidateProfile(const QString &profileId);
    void notifyProfileAuthenticated(const QString &profileId);
    void syncConnectedProfiles(const QVector<ConnectionProfile> &profiles,
                               const std::function<bool(const QString &)> &isConnected);
    void shutdown();

    void fetchDatabases(const ConnectionProfile &profile,
                        bool silent,
                        const QObject *context,
                        std::function<void(const ScopeListResult &)> onDone,
                        Cancellation cancel = {});

    void fetchSchemas(const ConnectionProfile &profile,
                      const QString &database,
                      bool silent,
                      const QObject *context,
                      std::function<void(const ScopeListResult &)> onDone,
                      Cancellation cancel = {});

    void fetchTables(const ConnectionProfile &profile,
                     const QString &database,
                     const QString &schema,
                     bool silent,
                     const QObject *context,
                     std::function<void(const ScopeTableResult &)> onDone,
                     Cancellation cancel = {});

signals:
    void profileAuthenticated(const QString &profileId);

private:
    struct ListCacheEntry {
        QString profileId;
        QStringList items;
        qint64 expiresAtMs = 0;
    };

    struct TableCacheEntry {
        QString profileId;
        QVector<CatalogNode> tables;
        qint64 expiresAtMs = 0;
    };

    struct ListListener {
        QPointer<const QObject> context;
        std::function<void(const ScopeListResult &)> callback;
        Cancellation cancel;
    };

    struct TableListener {
        QPointer<const QObject> context;
        std::function<void(const ScopeTableResult &)> callback;
        Cancellation cancel;
    };

    struct InFlightList {
        Cancellation cancel;
        QVector<ListListener> listeners;
        QPointer<QThread> thread;
    };

    struct InFlightTable {
        Cancellation cancel;
        QVector<TableListener> listeners;
        QPointer<QThread> thread;
    };

    void startListFetch(bool isSchemas,
                        const ConnectionProfile &profile,
                        const QString &database,
                        bool silent,
                        const QObject *context,
                        std::function<void(const ScopeListResult &)> onDone,
                        Cancellation cancel);

    void pruneExpiredCaches(qint64 nowMs) const;
    void trackThread(QThread *thread, const Cancellation &cancel);
    void untrackThread(QThread *thread, const Cancellation &cancel);

    static constexpr qint64 kCacheTtlMs = 60000;
    static constexpr int kMaxCacheEntries = 256;

    mutable QHash<QString, ListCacheEntry> listCache_;
    mutable QHash<QString, TableCacheEntry> tableCache_;
    QHash<QString, std::shared_ptr<InFlightList>> inFlightLists_;
    QHash<QString, std::shared_ptr<InFlightTable>> inFlightTables_;
    QVector<QPointer<QThread>> activeThreads_;
    QVector<Cancellation> activeCancels_;
    QSet<QString> lastConnectedProfiles_;
    QSet<QString> activeAuthNotifications_;
    bool shuttingDown_ = false;
};

} // namespace quesail::ui
