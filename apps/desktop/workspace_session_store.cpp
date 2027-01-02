#include "workspace_session_store.hpp"
#include "workspace_pane.hpp"
#include "workspace_tabs.hpp"
#include "query_pane.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMetaObject>
#include <QPointer>
#include <QRunnable>
#include <QSet>
#include <QUuid>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QMainWindow>
#include <QSplitter>
#include <QTabWidget>
#include <QThread>
#include <QThreadPool>
#include <memory>

namespace {
constexpr auto sessionKey = "workspace-session";

QByteArray decodeState(const QJsonObject &data, const char *key, int limit) {
    const auto encoded = data[key].toString();
    return encoded.size() <= limit ? QByteArray::fromBase64(encoded.toLatin1()) : QByteArray{};
}

QThreadPool &workspaceSessionWritePool() {
    static QThreadPool pool;
    pool.setMaxThreadCount(1);
    return pool;
}
} // namespace

QString normalizeRestoredSessionKind(const QJsonObject &entry) {
    const QString kind = entry.value(QLatin1String("kind")).toString();
    if (!kind.isEmpty())
        return kind;
    if (entry.contains(QLatin1String("presetSnapshot")) ||
        entry.contains(QLatin1String("spec"))) {
        return QStringLiteral("dataGenerator");
    }
    if (entry.contains(QLatin1String("sql")) ||
        entry.contains(QLatin1String("externalSql")) ||
        entry.contains(QLatin1String("file"))) {
        return QStringLiteral("query");
    }
    return {};
}

bool isConnectionIndependentSessionKind(const QString &kind) {
    static const QSet<QString> kIndependentKinds{
        QStringLiteral("erModel"),
        QStringLiteral("queryLibrary"),
        QStringLiteral("driverManager"),
        QStringLiteral("taskCenter"),
        QStringLiteral("dataGenerator"),
        QStringLiteral("biDashboard"),
    };
    return kIndependentKinds.contains(kind);
}

bool isRestorableSessionKind(const QString &kind) {
    static const QSet<QString> kRestorableKinds{
        QStringLiteral("redisBrowser"),
        QStringLiteral("redisConsole"),
        QStringLiteral("searchWorkbench"),
        QStringLiteral("mongoWorkbench"),
        QStringLiteral("mqWorkbench"),
        QStringLiteral("graphWorkbench"),
        QStringLiteral("olapTsWorkbench"),
        QStringLiteral("kvBrowser"),
        QStringLiteral("ssh"),
        QStringLiteral("erModel"),
        QStringLiteral("querySnippet"),
        QStringLiteral("driverManager"),
        QStringLiteral("taskCenter"),
        QStringLiteral("queryLibrary"),
        QStringLiteral("databaseSearch"),
        QStringLiteral("databaseConsole"),
        QStringLiteral("serverAccounts"),
        QStringLiteral("mysqlAccounts"),
        QStringLiteral("mysqlEventEditor"),
        QStringLiteral("mysqlEventList"),
        QStringLiteral("scheduledJobs"),
        QStringLiteral("scheduledJobEditor"),
        QStringLiteral("sequenceDesigner"),
        QStringLiteral("sqlServerIndexedView"),
        QStringLiteral("cqlIndex"),
        QStringLiteral("cqlView"),
        QStringLiteral("objects"),
        QStringLiteral("data"),
        QStringLiteral("source"),
        QStringLiteral("packageSplit"),
        QStringLiteral("tableDdl"),
        QStringLiteral("createTable"),
        QStringLiteral("alterTable"),
        QStringLiteral("dataGenerator"),
        QStringLiteral("biDashboard"),
        QStringLiteral("query"),
        QStringLiteral("preview"),
        QStringLiteral("definition"),
    };
    return kRestorableKinds.contains(kind);
}

WorkspaceSessionStore::WorkspaceSessionStore(const QString &dataDirectory)
    : path_(quesail::localStorePath(dataDirectory)),
      legacyPath_(QDir(dataDirectory).filePath("session.json")) {}

static QString sessionDocumentKey(const QString &projectId) {
    QString sanitized = projectId.trimmed();
    if (sanitized.isEmpty())
        return QString::fromLatin1(sessionKey);
    sanitized.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_-]")), QStringLiteral("_"));
    return QStringLiteral("session-project-") + sanitized.left(64);
}

std::optional<WorkspaceSession> WorkspaceSessionStore::load(const QString &projectId) const {
    const QString docKey = sessionDocumentKey(projectId);
    const auto bytes = projectId.trimmed().isEmpty()
        ? quesail::localDocument(path_, docKey, legacyPath_)
        : (QFileInfo::exists(path_) ? quesail::LocalStore(path_).document(docKey) : std::nullopt);
    if (!bytes)
        return {};
    const auto data = QJsonDocument::fromJson(*bytes).object();
    WorkspaceSession session;
    if (data["queries"].isArray())
        session.tabs = data["queries"].toArray();
    session.activeTab = data["active"].toInt(0);
    session.geometry = decodeState(data, "windowGeometry", 8192);
    session.splitterState = decodeState(data, "workspaceSplitter", 4096);
    session.sidebarVisible = data["sidebarVisible"].toBool(true);
    if (data["navigationState"].isObject())
        session.navigationState = data["navigationState"].toObject();
    return session;
}

QString WorkspaceSessionStore::sqlDraftPath(const QString &id) const {
    const QUuid uuid(id);
    if (uuid.isNull() || uuid.toString(QUuid::WithoutBraces) != id)
        return {};
    return QDir(QFileInfo(path_).absolutePath()).filePath("workspace-sql-drafts/" + id + ".sql");
}

PreparedWorkspaceSession WorkspaceSessionStore::prepareSave(const QMainWindow &window,
                                                              const QTabWidget &tabs,
                                                              bool sidebarVisible,
                                                              bool pruneOrphanDrafts,
                                                              const QJsonObject &navigationState,
                                                              bool dropUnsavedSqlDrafts,
                                                              const QString &projectId) const {
    PreparedWorkspaceSession prepared;
    prepared.storePath = path_;
    prepared.legacyPath = legacyPath_;
    prepared.draftDirectory = QDir(QFileInfo(path_).absolutePath()).filePath(QStringLiteral("workspace-sql-drafts"));
    prepared.documentKey = sessionDocumentKey(projectId);
    prepared.pruneOrphanDrafts = projectId.trimmed().isEmpty() && pruneOrphanDrafts;

    QJsonArray saved;
    int active = 0;
    const auto *workspaceTabs = qobject_cast<const quesail::ui::WorkspaceTabs *>(&tabs);
    for (int i = 0; i < tabs.count(); ++i) {
        const auto *pane = dynamic_cast<const WorkspacePane *>(tabs.widget(i));
        if (!pane)
            continue;
        auto state = pane->sessionState();
        if (state.isEmpty())
            continue;
        if (dropUnsavedSqlDrafts) {
            if (const auto *query = dynamic_cast<const QueryPane *>(pane);
                query && query->kind == quesail::WorkspaceTabKind::Query && query->dirty()) {
                if (query->script.path.isEmpty())
                    continue;
                state.remove(QStringLiteral("sql"));
                state.remove(QStringLiteral("draft"));
                state.remove(QStringLiteral("scriptDirty"));
            }
        }
        const auto savedDraft = state["draft"].toString();
        if (auto *query = dynamic_cast<const QueryPane *>(pane);
            query && query->needsExternalDraft() &&
            (savedDraft.isEmpty() || !QFileInfo(sqlDraftPath(savedDraft)).isFile())) {
            const auto id = QUuid::createUuid().toString(QUuid::WithoutBraces);
            prepared.newDrafts.insert(sqlDraftPath(id), query->editor->toPlainText());
            state["draft"] = id;
        }
        const auto draft = state["draft"].toString();
        if (!draft.isEmpty())
            prepared.retainedDrafts.insert(draft);
        state["title"] = workspaceTabs ? workspaceTabs->tabText(i) : tabs.tabText(i);
        if (workspaceTabs) {
            state["tabPinned"] = workspaceTabs->isPinned(i);
            state["tabLastUsed"] = QString::number(workspaceTabs->lastUsed(i));
            const QString customTitle = workspaceTabs->customTabTitle(i);
            if (!customTitle.isEmpty())
                state["customTitle"] = customTitle;
        }
        if (i == tabs.currentIndex())
            active = saved.size();
        saved.append(state);
    }
    prepared.document = QJsonObject{
        {"version", 4},
        {"queries", saved},
        {"active", active},
        {"windowGeometry", QString::fromLatin1(window.saveGeometry().toBase64())},
        {"sidebarVisible", sidebarVisible}};
    if (auto *splitter = window.findChild<QSplitter *>("workspaceSplitter"))
        prepared.document["workspaceSplitter"] = QString::fromLatin1(splitter->saveState().toBase64());
    if (!navigationState.isEmpty())
        prepared.document["navigationState"] = navigationState;
    return prepared;
}

void WorkspaceSessionStore::commitPreparedSave(const PreparedWorkspaceSession &prepared) {
    const auto draftPathForId = [&prepared](const QString &id) -> QString {
        const QUuid uuid(id);
        if (uuid.isNull() || uuid.toString(QUuid::WithoutBraces) != id)
            return {};
        return QDir(prepared.draftDirectory).filePath(id + QStringLiteral(".sql"));
    };

    const QString docKey = prepared.documentKey.isEmpty() ? QString::fromLatin1(sessionKey) : prepared.documentKey;
    QStringList created;
    try {
        std::optional<QJsonArray> previousTabs;
        bool hasProjectSessions = false;
        if (prepared.pruneOrphanDrafts && QFileInfo::exists(prepared.storePath)) {
            quesail::LocalStore check(prepared.storePath);
            if (const auto projDoc = check.document(QStringLiteral("connection_projects"))) {
                const auto projArr = QJsonDocument::fromJson(*projDoc).object().value(QStringLiteral("projects")).toArray();
                hasProjectSessions = !projArr.isEmpty();
            }
        }
        const bool effectivePrune = prepared.pruneOrphanDrafts && !hasProjectSessions;
        if (effectivePrune) {
            if (const auto bytes = quesail::localDocument(prepared.storePath, docKey, prepared.legacyPath)) {
                const auto prevObj = QJsonDocument::fromJson(*bytes).object();
                if (prevObj["queries"].isArray())
                    previousTabs = prevObj["queries"].toArray();
            }
        }
        for (auto draft = prepared.newDrafts.cbegin(); draft != prepared.newDrafts.cend(); ++draft) {
            if (!QDir().mkpath(QFileInfo(draft.key()).absolutePath()))
                throw std::runtime_error("无法创建 SQL 草稿目录");
            quesail::writeScriptDocument({}, draft.key(), draft.value(), false,
                                         quesail::editableScriptBytes * 2);
            created.append(draft.key());
        }
        quesail::LocalStore store(prepared.storePath);
        store.putDocument(docKey, QJsonDocument(prepared.document).toJson(QJsonDocument::Compact));
        if (effectivePrune && previousTabs) {
            for (const auto &tab : *previousTabs) {
                const auto id = tab.toObject()["draft"].toString();
                if (!id.isEmpty() && !prepared.retainedDrafts.contains(id)) {
                    const QString target = draftPathForId(id);
                    if (!target.isEmpty())
                        QFile::remove(target);
                }
            }
        }
    } catch (...) {
        for (const auto &path : created)
            QFile::remove(path);
        throw;
    }
}

void WorkspaceSessionStore::save(const QMainWindow &window, const QTabWidget &tabs,
                                  bool sidebarVisible, bool pruneOrphanDrafts,
                                  const QJsonObject &navigationState,
                                  bool dropUnsavedSqlDrafts,
                                  const QString &projectId) const {
    const auto prepared = prepareSave(window, tabs, sidebarVisible, pruneOrphanDrafts,
                                      navigationState, dropUnsavedSqlDrafts, projectId);
    runWorkspaceDiskWrite([&prepared] { commitPreparedSave(prepared); });
}

void WorkspaceSessionStore::removeProjectSession(const QString &projectId) const {
    if (projectId.trimmed().isEmpty() || !QFileInfo::exists(path_))
        return;
    quesail::LocalStore store(path_);
    store.putDocument(sessionDocumentKey(projectId), QByteArrayLiteral("{}"));
}

void WorkspaceSessionStore::saveAsync(PreparedWorkspaceSession prepared, QObject *receiver,
                                      std::function<void(QString)> done) const {
    QPointer<QObject> guard(receiver);
    workspaceSessionWritePool().start(QRunnable::create(
        [prepared = std::move(prepared), guard, done = std::move(done)]() mutable {
            QString errorText;
            try {
                commitPreparedSave(prepared);
            } catch (const std::exception &e) {
                errorText = QString::fromUtf8(e.what());
            } catch (...) {
                errorText = QStringLiteral("保存工作区会话失败");
            }
            if (!done)
                return;
            if (auto *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [guard, receiverPresent = (guard != nullptr), errorText = std::move(errorText),
                     done = std::move(done)]() mutable {
                        if (receiverPresent && !guard)
                            return;
                        done(std::move(errorText));
                    },
                    Qt::QueuedConnection);
            }
        }));
}

void runWorkspaceDiskWrite(const std::function<void()> &write) {
    std::exception_ptr failure;
    std::unique_ptr<QThread> writer(QThread::create([&] {
        try {
            write();
        } catch (...) {
            failure = std::current_exception();
        }
    }));
    writer->start();
    writer->wait();
    if (failure)
        std::rethrow_exception(failure);
}

void saveProfileWorkspaceAsync(const quesail::ProfileStore &store, quesail::WorkspaceProfiles workspace,
                               QObject *receiver, std::function<void(QString)> onFinished) {
    QPointer<QObject> guard(receiver);
    workspaceSessionWritePool().start(QRunnable::create(
        [store, workspace = std::move(workspace), guard, onFinished = std::move(onFinished)]() mutable {
            QString errorText;
            try {
                store.saveWorkspace(workspace);
            } catch (const std::exception &e) {
                errorText = QString::fromUtf8(e.what());
            } catch (...) {
                errorText = QStringLiteral("保存工作区会话失败");
            }
            if (!onFinished)
                return;
            if (auto *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [guard, receiverPresent = (guard != nullptr), errorText = std::move(errorText),
                     onFinished = std::move(onFinished)]() mutable {
                        if (receiverPresent && !guard)
                            return;
                        onFinished(std::move(errorText));
                    },
                    Qt::QueuedConnection);
            }
        }));
}

void saveProfileMetadataAsync(const quesail::ProfileStore &store, QString profileId,
                              std::function<bool(quesail::ConnectionProfile &)> mutate,
                              QObject *receiver, std::function<void(QString)> onFinished) {
    QPointer<QObject> guard(receiver);
    workspaceSessionWritePool().start(QRunnable::create(
        [store, profileId = std::move(profileId), mutate = std::move(mutate), guard,
         onFinished = std::move(onFinished)]() mutable {
            QString errorText;
            try {
                store.updateProfileMetadata(profileId, mutate);
            } catch (const std::exception &e) {
                errorText = QString::fromUtf8(e.what());
            } catch (...) {
                errorText = QStringLiteral("保存连接元数据失败");
            }
            if (!onFinished)
                return;
            if (auto *app = QCoreApplication::instance()) {
                QMetaObject::invokeMethod(
                    app,
                    [guard, receiverPresent = (guard != nullptr), errorText = std::move(errorText),
                     onFinished = std::move(onFinished)]() mutable {
                        if (receiverPresent && !guard)
                            return;
                        onFinished(std::move(errorText));
                    },
                    Qt::QueuedConnection);
            }
        }));
}

void flushWorkspaceWrites() {
    workspaceSessionWritePool().waitForDone();
}
