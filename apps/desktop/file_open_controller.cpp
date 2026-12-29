#include "main_window_internal.hpp"
#include "connection_dialog.hpp"
#include "export_paths.hpp"
#include "navigation_file_drop.hpp"
#include "quesail/file_open_routing.hpp"
#include "quesail/local_store.hpp"
#include "task_origin_snapshots.hpp"

#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeySequence>
#include <QMenu>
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

void MainWindow::appendLocalFileOpenActions(QMenu &fileMenu) {
    if (navigation_ && !navigation_->property("_sqlDropConnected").toBool()) {
        navigation_->setProperty("_sqlDropConnected", true);
        connect(navigation_, &NavigationPane::sqlFilesDropped, this,
                [this](const QString &profileId, const quesail::CatalogNode &node, const QStringList &files) {
                    quesail::ui::SqlFileTaskSnapshot snap;
                    snap.profileId = profileId;
                    snap.database = node.database;
                    snap.schema = node.schema;
                    snap.files = files;
                    runDatabaseSqlFileWithSnapshot(profileId, node, &snap);
                });
    }
    using Icon = quesail::ui::QuickActionIcon;
    using quesail::ui::addIconAction;
    auto *openSql =
        addIconAction(fileMenu, Icon::Open, QStringLiteral("打开 SQL 文件"), this, &MainWindow::openSqlFile);
    openSql->setObjectName(QStringLiteral("menuOpenSql"));
    openSql->setShortcut(QKeySequence::Open);

    auto *openDbOrData = addIconAction(
        fileMenu, Icon::Database, QStringLiteral("打开数据库或数据文件"), this, &MainWindow::openLocalDatabaseOrDataFile);
    openDbOrData->setObjectName(QStringLiteral("menuOpenLocalDatabaseFile"));
    openDbOrData->setShortcut(QKeySequence(QStringLiteral("Ctrl+Shift+O")));
}

void MainWindow::openLocalDatabaseOrDataFile() {
    const QString filter = QStringLiteral(
        "支持的数据库与数据文件 (*.sqlite *.sqlite3 *.db *.db3 *.s3db *.sl3 *.duckdb *.ddb *.mv.db *.mdb *.accdb *.fdb *.gdb *.csv *.tsv *.parquet *.json *.jsonl *.ndjson *.xlsx);;"
        "SQLite 数据库 (*.sqlite *.sqlite3 *.db *.db3 *.s3db *.sl3);;"
        "DuckDB 数据库 (*.duckdb *.ddb);;"
        "H2 本地数据库 (*.mv.db);;"
        "Access 数据库 (*.mdb *.accdb);;"
        "Firebird 数据库 (*.fdb *.gdb);;"
        "数据文件 (*.csv *.tsv *.parquet *.json *.jsonl *.ndjson *.xlsx);;"
        "所有文件 (*)");
    const QStringList paths = QFileDialog::getOpenFileNames(
        this, quesail::trText(QStringLiteral("打开数据库或数据文件")), quesail::ui::defaultOpenDirectory(this), filter);
    if (paths.isEmpty())
        return;
    if (!openExternalFiles(paths))
        status_->setText(quesail::trText(QStringLiteral("未识别所选文件类型，请确认文件格式受支持")));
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
                if (route.databaseKind == quesail::DatabaseKind::H2 && !entry.h2File)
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
                created.name = quesail::suggestFileDatabaseConnectionName(targetPath, existingNames);
                if (route.databaseKind == quesail::DatabaseKind::Firebird) {
                    created.host = QStringLiteral("127.0.0.1");
                    created.port = 3050;
                    created.user = QStringLiteral("SYSDBA");
                    created.tls = false;
                    created.credentialSource = quesail::CredentialSource::Prompt;
                    ConnectionDialog dialog(created, false, navigation_->connectionGroups(), service_, this);
                    if (dialog.exec() != QDialog::Accepted)
                        break;
                    created = dialog.profile();
                    auto updated = profiles_;
                    updated.append(created);
                    store_.save(updated);
                    profiles_ = std::move(updated);
                    profileId = created.id;
                    handleConnectionSaved(profileId, false, false);
                } else if (route.databaseKind == quesail::DatabaseKind::SQLite && [&]() {
                    QFile f(targetPath);
                    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return false;
                    return quesail::looksLikeEncryptedSqliteHeader(f.read(64), f.size());
                }()) {
                    created.sqlite.sqlCipherEnabled = true;
                    created.credentialSource = quesail::CredentialSource::Prompt;
                    ConnectionDialog dialog(created, false, navigation_->connectionGroups(), service_, this);
                    if (dialog.exec() != QDialog::Accepted)
                        break;
                    created = dialog.profile();
                    auto updated = profiles_;
                    updated.append(created);
                    store_.save(updated);
                    profiles_ = std::move(updated);
                    profileId = created.id;
                    handleConnectionSaved(profileId, false, false);
                } else {
                    if (route.databaseKind == quesail::DatabaseKind::H2) {
                        created.h2File = true;
                        created.user = QStringLiteral("sa");
                    }
                    created.credentialSource = quesail::CredentialSource::Passwordless;
                    auto updated = profiles_;
                    updated.append(created);
                    store_.save(updated);
                    profiles_ = std::move(updated);
                    profileId = created.id;
                    handleConnectionSaved(profileId, false, false);
                }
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
    const QStringList localFiles = quesail::ui::extractDroppedLocalFiles(event->mimeData());
    const bool hasSupported = std::any_of(localFiles.cbegin(), localFiles.cend(), [](const QString &local) {
        return quesail::classifyOpenFilePath(local).action != quesail::OpenFileAction::Unsupported;
    });
    if (hasSupported) {
        event->acceptProposedAction();
        return;
    }
    QMainWindow::dragEnterEvent(event);
}

void MainWindow::dropEvent(QDropEvent *event) {
    const QStringList localPaths = quesail::ui::extractDroppedLocalFiles(event->mimeData());
    if (!localPaths.isEmpty() && openExternalFiles(localPaths)) {
        event->acceptProposedAction();
        return;
    }
    QMainWindow::dropEvent(event);
}
