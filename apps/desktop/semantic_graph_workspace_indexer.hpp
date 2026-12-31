// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QVector>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>

class QTabWidget;
class QTimer;
class QWidget;
class QueryPane;

namespace quesail {
class SemanticGraph;
}

namespace quesail::ui {

/**
 * Keeps Layer 4 (workspace SQL scripts) of a shared SemanticGraph synchronized
 * with open QueryPane tabs (debounced on edit/context/load/close) and saved
 * QueryLibrary scripts (bounded background file scan).
 */
class SemanticGraphWorkspaceIndexer final : public QObject {
    Q_OBJECT

public:
    using ProfilesProvider = std::function<const QVector<quesail::ConnectionProfile> &()>;

    SemanticGraphWorkspaceIndexer(quesail::SemanticGraph *graph,
                                  QTabWidget *tabs,
                                  QString dataDirectory,
                                  ProfilesProvider profilesProvider,
                                  QObject *parent = nullptr);
    ~SemanticGraphWorkspaceIndexer() override;

    quesail::SemanticGraph *semanticGraph() const { return graph_; }
    const QString &dataDirectory() const { return dataDirectory_; }
    void detachGraph();

    void scanOpenTabs();
    void indexOpenQueryPane(QueryPane *pane);
    void removeOpenQueryPane(const QString &sessionId);

    void refreshQueryLibraryAsync();
    int indexQueryLibrarySync();
    int restorePersistedStorageSync();
    int restorePersistedGovernanceSync();

private:
    struct IndexedTabState {
        QString profileId;
        QString scriptId;
        QString sessionId;
    };

    struct LibraryFileStamp {
        qint64 mtimeMs = 0;
        qint64 size = 0;
        QString profileId;
        QString scriptId;
        QString database;
        QString schema;
    };

    void attachTabWidget(QTabWidget *tabs);
    void attachQueryPane(QueryPane *pane);
    void schedulePaneIndex(QueryPane *pane);
    void flushPendingPanes();
    void pruneClosedTabs();
    quesail::DatabaseKind driverForProfile(const QString &profileId) const;
    static QString paneScriptId(const QueryPane *pane);

    struct AsyncGraphGuard {
        std::mutex mutex;
        bool detached = false;
    };

    quesail::SemanticGraph *graph_ = nullptr;
    QPointer<QTabWidget> tabs_;
    QString dataDirectory_;
    ProfilesProvider profilesProvider_;
    QTimer *debounceTimer_ = nullptr;

    QHash<QWidget *, IndexedTabState> attachedPanes_;
    QHash<QString, IndexedTabState> indexedBySession_;
    QVector<QPointer<QueryPane>> pendingPanes_;
    QHash<QString, LibraryFileStamp> libraryStamps_;
    std::shared_ptr<AsyncGraphGuard> asyncGuard_;
    std::shared_ptr<std::atomic<bool>> cancelled_;
    std::atomic<bool> libraryScanRunning_{false};
    std::atomic<bool> storageRestored_{false};
    std::atomic<bool> governanceRestored_{false};
};

// Returns the SemanticGraph owned by the window's SemanticGraphWorkspaceIndexer, if present.
const quesail::SemanticGraph *workspaceSemanticGraphForWindow(const QWidget *widget);
quesail::SemanticGraph *workspaceSemanticGraphMutableForWindow(const QWidget *widget);

} // namespace quesail::ui
