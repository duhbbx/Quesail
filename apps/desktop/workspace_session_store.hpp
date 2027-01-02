#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QSet>
#include <QString>
#include <optional>
#include <functional>

class QMainWindow;
class QObject;
class QTabWidget;

struct WorkspaceSession {
    std::optional<QJsonArray> tabs;
    int activeTab = 0;
    QByteArray geometry, splitterState;
    bool sidebarVisible = true;
    QJsonObject navigationState;
};

struct PreparedWorkspaceSession {
    QString storePath;
    QString legacyPath;
    QString draftDirectory;
    QString documentKey;
    QJsonObject document;
    QHash<QString, QString> newDrafts;
    QSet<QString> retainedDrafts;
    bool pruneOrphanDrafts = true;
};

QString normalizeRestoredSessionKind(const QJsonObject &entry);
bool isConnectionIndependentSessionKind(const QString &kind);
bool isRestorableSessionKind(const QString &kind);

class WorkspaceSessionStore final {
public:
    explicit WorkspaceSessionStore(const QString &dataDirectory);
    std::optional<WorkspaceSession> load(const QString &projectId = {}) const;
    QString sqlDraftPath(const QString &id) const;
    PreparedWorkspaceSession prepareSave(const QMainWindow &, const QTabWidget &,
                                         bool sidebarVisible, bool pruneOrphanDrafts = true,
                                         const QJsonObject &navigationState = {},
                                         bool dropUnsavedSqlDrafts = false,
                                         const QString &projectId = {}) const;
    static void commitPreparedSave(const PreparedWorkspaceSession &prepared);
    void save(const QMainWindow &, const QTabWidget &, bool sidebarVisible,
              bool pruneOrphanDrafts = true, const QJsonObject &navigationState = {},
              bool dropUnsavedSqlDrafts = false,
              const QString &projectId = {}) const;
    void saveAsync(PreparedWorkspaceSession prepared, QObject *receiver = nullptr,
                   std::function<void(QString)> done = {}) const;
    void removeProjectSession(const QString &projectId) const;

private:
    QString path_, legacyPath_;
};

namespace quesail {
class ProfileStore;
struct ConnectionProfile;
struct WorkspaceProfiles;
} // namespace quesail

// Runs disk work on a dedicated worker thread without spinning a nested QEventLoop.
void runWorkspaceDiskWrite(const std::function<void()> &write);
void saveProfileWorkspaceAsync(const quesail::ProfileStore &store, quesail::WorkspaceProfiles workspace,
                               QObject *receiver = nullptr, std::function<void(QString)> onFinished = {});
void saveProfileMetadataAsync(const quesail::ProfileStore &store, QString profileId,
                              std::function<bool(quesail::ConnectionProfile &)> mutate,
                              QObject *receiver = nullptr, std::function<void(QString)> onFinished = {});
void flushWorkspaceWrites();
