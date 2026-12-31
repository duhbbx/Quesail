// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "semantic_graph_workspace_indexer.hpp"

#include "desktop_engine_host.hpp"
#include "editor.hpp"
#include "query_pane.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/local_store.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/semantic_graph.hpp"

#include <QComboBox>
#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QRunnable>
#include <QSet>
#include <QStackedWidget>
#include <QTabWidget>
#include <QThreadPool>
#include <QTimer>

#include <algorithm>

namespace quesail::ui {

namespace {

constexpr int kMaxLibraryFiles = 256;
constexpr qint64 kMaxLibraryFileBytes = 256 * 1024;
constexpr int kMaxTabSqlChars = 256 * 1024;
constexpr int kDebounceMs = 350;

QString readBoundedUtf8(const QString &path, qint64 maxBytes) {
    QFile file(path);
    if (!file.exists() || file.size() <= 0 || file.size() > maxBytes)
        return {};
    if (!file.open(QIODevice::ReadOnly))
        return {};
    const QByteArray raw = file.read(maxBytes);
    return QString::fromUtf8(raw);
}

QString effectivePaneProfileId(const QueryPane *pane) {
    if (!pane || !pane->connection)
        return {};
    return pane->connection->currentData().toString().trimmed();
}

QString effectivePaneDatabase(const QueryPane *pane) {
    if (!pane)
        return {};
    if (!pane->sessionDatabase.trimmed().isEmpty())
        return pane->sessionDatabase.trimmed();
    if (pane->databaseContext)
        return pane->databaseContext->currentText().trimmed();
    return {};
}

} // namespace

SemanticGraphWorkspaceIndexer::SemanticGraphWorkspaceIndexer(quesail::SemanticGraph *graph,
                                                             QTabWidget *tabs,
                                                             QString dataDirectory,
                                                             ProfilesProvider profilesProvider,
                                                             QObject *parent)
    : QObject(parent),
      graph_(graph),
      tabs_(tabs),
      dataDirectory_(std::move(dataDirectory)),
      profilesProvider_(std::move(profilesProvider)),
      debounceTimer_(new QTimer(this)),
      asyncGuard_(std::make_shared<AsyncGraphGuard>()),
      cancelled_(std::make_shared<std::atomic<bool>>(false)) {
    debounceTimer_->setSingleShot(true);
    debounceTimer_->setInterval(kDebounceMs);
    connect(debounceTimer_, &QTimer::timeout, this, &SemanticGraphWorkspaceIndexer::flushPendingPanes);

    if (tabs_) {
        attachTabWidget(tabs_);
        scanOpenTabs();
    }
}

SemanticGraphWorkspaceIndexer::~SemanticGraphWorkspaceIndexer() {
    detachGraph();
}

void SemanticGraphWorkspaceIndexer::detachGraph() {
    cancelled_->store(true);
    if (debounceTimer_)
        debounceTimer_->stop();
    pendingPanes_.clear();
    attachedPanes_.clear();
    indexedBySession_.clear();
    if (asyncGuard_) {
        std::lock_guard<std::mutex> lock(asyncGuard_->mutex);
        asyncGuard_->detached = true;
    }
    graph_ = nullptr;
}

QString SemanticGraphWorkspaceIndexer::paneScriptId(const QueryPane *pane) {
    if (!pane)
        return {};
    const QString path = pane->script.path.trimmed();
    if (!path.isEmpty()) {
        const QString fileName = QFileInfo(path).fileName();
        return QStringLiteral("tab:") + fileName + QLatin1Char('#') + pane->sessionId.left(6);
    }
    return QStringLiteral("tab:") + pane->sessionId;
}

quesail::DatabaseKind SemanticGraphWorkspaceIndexer::driverForProfile(const QString &profileId) const {
    if (!profilesProvider_ || profileId.isEmpty())
        return quesail::DatabaseKind::Unknown;
    const auto &profiles = profilesProvider_();
    for (int i = 0; i < int(profiles.size()); ++i) {
        if (profiles.at(i).id == profileId)
            return profiles.at(i).driver;
    }
    return quesail::DatabaseKind::Unknown;
}

void SemanticGraphWorkspaceIndexer::attachTabWidget(QTabWidget *tabs) {
    connect(tabs, &QTabWidget::currentChanged, this, [this](int) {
        scanOpenTabs();
    });
    if (auto *stack = tabs->findChild<QStackedWidget *>()) {
        connect(stack, &QStackedWidget::widgetRemoved, this, [this](int) {
            pruneClosedTabs();
        });
    }
}

void SemanticGraphWorkspaceIndexer::scanOpenTabs() {
    if (!tabs_)
        return;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *qp = qobject_cast<QueryPane *>(tabs_->widget(i))) {
            if (!attachedPanes_.contains(qp)) {
                attachQueryPane(qp);
                schedulePaneIndex(qp);
            }
        }
    }
    pruneClosedTabs();
}

void SemanticGraphWorkspaceIndexer::attachQueryPane(QueryPane *pane) {
    if (!pane || attachedPanes_.contains(pane))
        return;

    IndexedTabState state;
    state.sessionId = pane->sessionId;
    state.scriptId = paneScriptId(pane);
    attachedPanes_.insert(pane, state);

    connect(pane, &QueryPane::documentChanged, this, [this, pane]() {
        schedulePaneIndex(pane);
    });
    connect(pane, &QueryPane::scriptLoaded, this, [this, pane]() {
        schedulePaneIndex(pane);
    });
    connect(pane, &QueryPane::contextChangeRequested, this, [this, pane](QueryContextPart) {
        schedulePaneIndex(pane);
    });
    if (pane->connection) {
        connect(pane->connection, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                [this, pane](int) {
                    schedulePaneIndex(pane);
                });
    }
    connect(pane, &QObject::destroyed, this, [this, pane]() {
        const auto it = attachedPanes_.find(pane);
        if (it != attachedPanes_.end()) {
            const IndexedTabState prev = it.value();
            attachedPanes_.erase(it);
            indexedBySession_.remove(prev.sessionId);
            if (graph_ && !prev.profileId.isEmpty() && !prev.scriptId.isEmpty())
                graph_->removeSqlScript(prev.profileId, prev.scriptId);
        }
    });
}

void SemanticGraphWorkspaceIndexer::schedulePaneIndex(QueryPane *pane) {
    if (!pane)
        return;
    for (int i = 0; i < int(pendingPanes_.size()); ++i) {
        if (pendingPanes_.at(i).data() == pane)
            break;
        if (i == int(pendingPanes_.size()) - 1)
            pendingPanes_.append(pane);
    }
    if (pendingPanes_.isEmpty())
        pendingPanes_.append(pane);
    if (debounceTimer_)
        debounceTimer_->start();
}

void SemanticGraphWorkspaceIndexer::flushPendingPanes() {
    const QVector<QPointer<QueryPane>> batch = std::move(pendingPanes_);
    pendingPanes_.clear();
    for (int i = 0; i < int(batch.size()); ++i) {
        if (QueryPane *qp = batch.at(i).data())
            indexOpenQueryPane(qp);
    }
}

void SemanticGraphWorkspaceIndexer::pruneClosedTabs() {
    if (!tabs_)
        return;
    QSet<QWidget *> live;
    for (int i = 0; i < tabs_->count(); ++i)
        live.insert(tabs_->widget(i));

    for (auto it = attachedPanes_.begin(); it != attachedPanes_.end();) {
        if (!live.contains(it.key())) {
            const IndexedTabState prev = it.value();
            it = attachedPanes_.erase(it);
            indexedBySession_.remove(prev.sessionId);
            if (graph_ && !prev.profileId.isEmpty() && !prev.scriptId.isEmpty())
                graph_->removeSqlScript(prev.profileId, prev.scriptId);
        } else {
            ++it;
        }
    }
}

void SemanticGraphWorkspaceIndexer::indexOpenQueryPane(QueryPane *pane) {
    if (!graph_ || !pane)
        return;
    if (!attachedPanes_.contains(pane))
        attachQueryPane(pane);

    IndexedTabState &state = attachedPanes_[pane];
    const QString prevProfile = state.profileId;
    const QString prevScriptId = state.scriptId;

    const QString profileId = effectivePaneProfileId(pane);
    const QString scriptId = paneScriptId(pane);
    QString sql = pane->editor ? pane->editor->toPlainText() : QString{};
    if (int(sql.size()) > kMaxTabSqlChars)
        sql.truncate(kMaxTabSqlChars);

    if (profileId.isEmpty() || sql.trimmed().isEmpty()) {
        if (!prevProfile.isEmpty() && !prevScriptId.isEmpty())
            graph_->removeSqlScript(prevProfile, prevScriptId);
        state.profileId.clear();
        state.scriptId = scriptId;
        indexedBySession_.remove(state.sessionId);
        return;
    }

    if (!prevProfile.isEmpty() && !prevScriptId.isEmpty() &&
        (prevProfile != profileId || prevScriptId != scriptId)) {
        graph_->removeSqlScript(prevProfile, prevScriptId);
    }

    const QString db = effectivePaneDatabase(pane);
    const QString sc = pane->schema.trimmed();
    graph_->ingestSqlScript(profileId, driverForProfile(profileId), db, sc, scriptId, sql);
    state.profileId = profileId;
    state.scriptId = scriptId;
    state.sessionId = pane->sessionId;
    indexedBySession_.insert(state.sessionId, state);
}

void SemanticGraphWorkspaceIndexer::removeOpenQueryPane(const QString &sessionId) {
    if (!graph_ || sessionId.isEmpty())
        return;
    const auto it = indexedBySession_.find(sessionId);
    if (it == indexedBySession_.end())
        return;
    const IndexedTabState prev = it.value();
    indexedBySession_.erase(it);
    if (!prev.profileId.isEmpty() && !prev.scriptId.isEmpty())
        graph_->removeSqlScript(prev.profileId, prev.scriptId);
}

int SemanticGraphWorkspaceIndexer::restorePersistedStorageSync() {
    if (!graph_ || dataDirectory_.trimmed().isEmpty())
        return 0;
    const QString storePath = quesail::localStorePath(dataDirectory_);
    const QVector<quesail::DatabaseStorageSnapshot> snapshots =
        quesail::loadLatestStorageSnapshots(storePath);
    for (int i = 0; i < int(snapshots.size()); ++i)
        graph_->attachStorageSnapshot(snapshots.at(i));
    storageRestored_.store(true);
    return int(snapshots.size());
}

int SemanticGraphWorkspaceIndexer::restorePersistedGovernanceSync() {
    if (!graph_ || dataDirectory_.trimmed().isEmpty())
        return 0;
    const QString storePath = quesail::localStorePath(dataDirectory_);
    const auto reports = quesail::loadLatestComplianceReports(storePath);
    for (int i = 0; i < int(reports.size()); ++i)
        graph_->attachComplianceReport(reports.at(i).first, reports.at(i).second);
    governanceRestored_.store(true);
    return int(reports.size());
}

int SemanticGraphWorkspaceIndexer::indexQueryLibrarySync() {
    if (!graph_ || dataDirectory_.trimmed().isEmpty())
        return 0;
    if (!storageRestored_.exchange(true))
        restorePersistedStorageSync();
    if (!governanceRestored_.exchange(true))
        restorePersistedGovernanceSync();

    const QString storePath = quesail::localStorePath(dataDirectory_);
    const quesail::QueryLibraryIndex idx = quesail::loadQueryLibraryIndex(storePath);

    QSet<QString> seenKeys;
    int indexedCount = 0;
    const int limit = std::min(int(idx.entries.size()), kMaxLibraryFiles);
    for (int i = 0; i < limit; ++i) {
        if (cancelled_->load())
            break;
        const quesail::QueryLibraryEntry &entry = idx.entries.at(i);
        const QString profileId = entry.profileId.trimmed();
        if (profileId.isEmpty() || entry.relativePath.trimmed().isEmpty())
            continue;
        const QString absPath = quesail::resolveQueryLibraryFilePath(dataDirectory_, entry.relativePath);
        if (absPath.isEmpty())
            continue;
        const QFileInfo fi(absPath);
        if (!fi.exists() || !fi.isFile() || fi.size() <= 0 || fi.size() > kMaxLibraryFileBytes)
            continue;

        const QString scriptId = QStringLiteral("library:") + entry.relativePath;
        const QString stampKey = profileId + QChar(0x1f) + scriptId;
        seenKeys.insert(stampKey);

        const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
        const qint64 fsize = fi.size();
        const auto oldIt = libraryStamps_.constFind(stampKey);
        if (oldIt != libraryStamps_.constEnd() &&
            oldIt->mtimeMs == mtimeMs &&
            oldIt->size == fsize &&
            oldIt->database == entry.database &&
            oldIt->schema == entry.schema) {
            continue;
        }

        const QString sql = readBoundedUtf8(absPath, kMaxLibraryFileBytes);
        if (sql.trimmed().isEmpty())
            continue;

        graph_->ingestSqlScript(profileId, driverForProfile(profileId),
                                entry.database, entry.schema, scriptId, sql);
        LibraryFileStamp stamp;
        stamp.mtimeMs = mtimeMs;
        stamp.size = fsize;
        stamp.profileId = profileId;
        stamp.scriptId = scriptId;
        stamp.database = entry.database;
        stamp.schema = entry.schema;
        libraryStamps_.insert(stampKey, stamp);
        ++indexedCount;
    }

    for (auto it = libraryStamps_.begin(); it != libraryStamps_.end();) {
        if (!seenKeys.contains(it.key())) {
            graph_->removeSqlScript(it->profileId, it->scriptId);
            it = libraryStamps_.erase(it);
        } else {
            ++it;
        }
    }
    return indexedCount;
}

void SemanticGraphWorkspaceIndexer::refreshQueryLibraryAsync() {
    if (!graph_ || dataDirectory_.trimmed().isEmpty())
        return;
    bool expected = false;
    if (!libraryScanRunning_.compare_exchange_strong(expected, true))
        return;

    const QString dataDir = dataDirectory_;
    const QString storePath = quesail::localStorePath(dataDir);
    const auto oldStamps = libraryStamps_;
    QHash<QString, quesail::DatabaseKind> driverMap;
    if (profilesProvider_) {
        const auto &profiles = profilesProvider_();
        for (int i = 0; i < int(profiles.size()); ++i)
            driverMap.insert(profiles.at(i).id, profiles.at(i).driver);
    }

    auto *graphPtr = graph_;
    auto guard = asyncGuard_;
    auto cancelToken = cancelled_;
    const bool restoreStorage = !storageRestored_.exchange(true);
    const bool restoreGovernance = !governanceRestored_.exchange(true);
    QPointer<SemanticGraphWorkspaceIndexer> self(this);

    QThreadPool::globalInstance()->start(QRunnable::create(
        [self, graphPtr, guard, cancelToken, restoreStorage, restoreGovernance, dataDir, storePath, oldStamps, driverMap]() {
            const auto finish = [self, guard](bool updateStamps, QHash<QString, LibraryFileStamp> newStamps) {
                std::lock_guard<std::mutex> lock(guard->mutex);
                if (guard->detached || !self)
                    return;
                QMetaObject::invokeMethod(self.data(), [self, updateStamps, newStamps = std::move(newStamps)]() {
                    if (!self)
                        return;
                    if (updateStamps && self->graph_)
                        self->libraryStamps_ = newStamps;
                    self->libraryScanRunning_.store(false);
                }, Qt::QueuedConnection);
            };
            if (cancelToken->load()) {
                finish(false, {});
                return;
            }
            if (restoreStorage) {
                const QVector<quesail::DatabaseStorageSnapshot> snaps =
                    quesail::loadLatestStorageSnapshots(storePath);
                for (int s = 0; s < int(snaps.size()) && !cancelToken->load(); ++s) {
                    std::lock_guard<std::mutex> lock(guard->mutex);
                    if (guard->detached || cancelToken->load())
                        return;
                    graphPtr->attachStorageSnapshot(snaps.at(s));
                }
            }
            if (restoreGovernance) {
                const auto reports = quesail::loadLatestComplianceReports(storePath);
                for (int r = 0; r < int(reports.size()) && !cancelToken->load(); ++r) {
                    std::lock_guard<std::mutex> lock(guard->mutex);
                    if (guard->detached || cancelToken->load())
                        return;
                    graphPtr->attachComplianceReport(reports.at(r).first, reports.at(r).second);
                }
            }
            const quesail::QueryLibraryIndex idx = quesail::loadQueryLibraryIndex(storePath);
            QHash<QString, LibraryFileStamp> newStamps;
            QSet<QString> seenKeys;
            const int limit = std::min(int(idx.entries.size()), kMaxLibraryFiles);
            for (int i = 0; i < limit; ++i) {
                if (cancelToken->load())
                    break;
                const quesail::QueryLibraryEntry &entry = idx.entries.at(i);
                const QString profileId = entry.profileId.trimmed();
                if (profileId.isEmpty() || entry.relativePath.trimmed().isEmpty())
                    continue;
                const QString absPath = quesail::resolveQueryLibraryFilePath(dataDir, entry.relativePath);
                if (absPath.isEmpty())
                    continue;
                const QFileInfo fi(absPath);
                if (!fi.exists() || !fi.isFile() || fi.size() <= 0 || fi.size() > kMaxLibraryFileBytes)
                    continue;

                const QString scriptId = QStringLiteral("library:") + entry.relativePath;
                const QString stampKey = profileId + QChar(0x1f) + scriptId;
                seenKeys.insert(stampKey);
                const qint64 mtimeMs = fi.lastModified().toMSecsSinceEpoch();
                const qint64 fsize = fi.size();
                const auto oldIt = oldStamps.constFind(stampKey);
                if (oldIt != oldStamps.constEnd() &&
                    oldIt->mtimeMs == mtimeMs &&
                    oldIt->size == fsize &&
                    oldIt->database == entry.database &&
                    oldIt->schema == entry.schema) {
                    newStamps.insert(stampKey, oldIt.value());
                    continue;
                }
                const QString sql = readBoundedUtf8(absPath, kMaxLibraryFileBytes);
                if (sql.trimmed().isEmpty())
                    continue;
                {
                    std::lock_guard<std::mutex> lock(guard->mutex);
                    if (guard->detached || cancelToken->load())
                        return;
                    graphPtr->ingestSqlScript(profileId,
                                              driverMap.value(profileId, quesail::DatabaseKind::Unknown),
                                              entry.database, entry.schema, scriptId, sql);
                }
                LibraryFileStamp stamp;
                stamp.mtimeMs = mtimeMs;
                stamp.size = fsize;
                stamp.profileId = profileId;
                stamp.scriptId = scriptId;
                stamp.database = entry.database;
                stamp.schema = entry.schema;
                newStamps.insert(stampKey, stamp);
            }

            if (!cancelToken->load()) {
                for (auto it = oldStamps.constBegin(); it != oldStamps.constEnd(); ++it) {
                    if (!seenKeys.contains(it.key())) {
                        std::lock_guard<std::mutex> lock(guard->mutex);
                        if (guard->detached || cancelToken->load())
                            return;
                        graphPtr->removeSqlScript(it->profileId, it->scriptId);
                    }
                }
            }

            finish(!cancelToken->load(), std::move(newStamps));
        }));
}

quesail::SemanticGraph *workspaceSemanticGraphMutableForWindow(const QWidget *widget) {
    if (!widget)
        return nullptr;
    const QWidget *cur = widget;
    for (int depth = 0; cur && depth < 8; ++depth) {
        QWidget *top = cur->window();
        if (!top)
            break;
        if (auto *indexer = top->findChild<SemanticGraphWorkspaceIndexer *>(
                QStringLiteral("semanticGraphWorkspaceIndexer"))) {
            return indexer->semanticGraph();
        }
        if (auto *engine = DesktopEngineHost::engineForWindow(top)) {
            return &engine->semanticGraph();
        }
        cur = top->parentWidget();
    }
    return nullptr;
}

const quesail::SemanticGraph *workspaceSemanticGraphForWindow(const QWidget *widget) {
    return workspaceSemanticGraphMutableForWindow(widget);
}

} // namespace quesail::ui
