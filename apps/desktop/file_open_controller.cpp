#include "main_window_internal.hpp"
#include "quesail/file_open_routing.hpp"

#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileInfo>
#include <QMimeData>
#include <QUrl>
#include <QUuid>
#include <algorithm>

namespace {

constexpr int kMaxExternalOpenFiles = 20;

QString canonicalOrAbsoluteFilePath(const QString &path) {
    const QFileInfo info(path);
    const QString canonical = info.canonicalFilePath();
    if (!canonical.isEmpty())
        return QDir::cleanPath(canonical);
    return QDir::cleanPath(info.absoluteFilePath());
}

} // namespace

FileAnalyticsPane *MainWindow::openFileAnalyticsPane() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<FileAnalyticsPane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return existing;
        }
    }
    auto *pane = new FileAnalyticsPane;
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("本地文件分析"));
    tabs_->setCurrentIndex(index);
    return pane;
}

bool MainWindow::openExternalFiles(const QStringList &paths) {
    if (paths.isEmpty())
        return false;

    QStringList normalizedQueue;
    normalizedQueue.reserve(qMin(paths.size(), kMaxExternalOpenFiles));
    for (const QString &raw : paths) {
        const auto route = quesail::classifyOpenFilePath(raw);
        if (route.action == quesail::OpenFileAction::Unsupported)
            continue;
        const QFileInfo info(route.normalizedPath);
        if (!info.exists() || !info.isFile())
            continue;
        if (!normalizedQueue.contains(route.normalizedPath))
            normalizedQueue.append(route.normalizedPath);
        if (normalizedQueue.size() >= kMaxExternalOpenFiles)
            break;
    }
    if (normalizedQueue.isEmpty())
        return false;

    QString sqlProfileId = connection_->currentData().toString();
    QString sqlDatabase;
    QString sqlSchema;
    if (auto *current = dynamic_cast<WorkspacePane *>(tabs_->currentWidget())) {
        sqlProfileId = current->profileId;
        sqlDatabase = current->database;
        if (auto *query = dynamic_cast<QueryPane *>(current))
            sqlSchema = query->schema;
    }

    QStringList tabularPaths;
    bool openedAny = false;

    for (const QString &path : normalizedQueue) {
        const auto route = quesail::classifyOpenFilePath(path);
        switch (route.action) {
        case quesail::OpenFileAction::SqlScript: {
            newQuery({}, sqlProfileId, sqlDatabase, quesail::WorkspaceTabKind::Query, sqlSchema, true);
            if (auto *pane = currentPane()) {
                pane->openScriptFile(route.normalizedPath);
                openedAny = true;
            }
            break;
        }
        case quesail::OpenFileAction::ErModel: {
            if (auto *pane = createErPane()) {
                pane->openFile(route.normalizedPath);
                openedAny = true;
            }
            break;
        }
        case quesail::OpenFileAction::FileDatabase: {
            const QString targetPath = canonicalOrAbsoluteFilePath(route.normalizedPath);
            QString profileId;
            for (const auto &entry : std::as_const(profiles_)) {
                if (entry.driver != route.databaseKind || entry.http.enabled || entry.ssh.enabled)
                    continue;
                if (canonicalOrAbsoluteFilePath(entry.database) == targetPath) {
                    profileId = entry.id;
                    break;
                }
            }
            if (profileId.isEmpty()) {
                QStringList existingNames;
                existingNames.reserve(profiles_.size());
                for (const auto &entry : std::as_const(profiles_))
                    existingNames.append(entry.name);

                quesail::ConnectionProfile created;
                created.id = QUuid::createUuid().toString(QUuid::Id128);
                created.driver = route.databaseKind;
                created.database = targetPath;
                created.credentialSource = quesail::CredentialSource::Passwordless;
                created.name = quesail::suggestFileDatabaseConnectionName(targetPath, existingNames);
                auto updated = profiles_;
                updated.append(created);
                store_.save(updated);
                profiles_ = std::move(updated);
                profileId = created.id;
                handleConnectionSaved(profileId, false, false);
            } else if (auto *item = navigation_->connectionItem(profileId)) {
                navigation_->selectItem(item, true);
            }

            if (auto *item = navigation_->connectionItem(profileId))
                navigation_->openConnection(item);
            newQuery({}, profileId, QString{}, quesail::WorkspaceTabKind::Query, QString{}, true, false);
            openedAny = true;
            break;
        }
        case quesail::OpenFileAction::TabularSqlFile:
            tabularPaths.append(route.normalizedPath);
            break;
        case quesail::OpenFileAction::Unsupported:
            break;
        }
    }

    if (!tabularPaths.isEmpty()) {
        if (auto *analytics = openFileAnalyticsPane()) {
            analytics->addFiles(tabularPaths, true);
            openedAny = true;
        }
    }

    if (openedAny) {
        if (isMinimized())
            showNormal();
        raise();
        activateWindow();
    }
    return openedAny;
}

void MainWindow::dragEnterEvent(QDragEnterEvent *event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        const auto urls = event->mimeData()->urls();
        const bool hasSupported = std::any_of(urls.cbegin(), urls.cend(), [](const QUrl &url) {
            if (!url.isLocalFile())
                return false;
            const QString local = url.toLocalFile();
            const QFileInfo info(local);
            return info.exists() && info.isFile() &&
                   quesail::classifyOpenFilePath(local).action != quesail::OpenFileAction::Unsupported;
        });
        if (hasSupported) {
            event->acceptProposedAction();
            return;
        }
    }
    QMainWindow::dragEnterEvent(event);
}

void MainWindow::dropEvent(QDropEvent *event) {
    if (event->mimeData() && event->mimeData()->hasUrls()) {
        QStringList localPaths;
        for (const QUrl &url : event->mimeData()->urls()) {
            if (url.isLocalFile())
                localPaths.append(url.toLocalFile());
        }
        if (openExternalFiles(localPaths)) {
            event->acceptProposedAction();
            return;
        }
    }
    QMainWindow::dropEvent(event);
}
