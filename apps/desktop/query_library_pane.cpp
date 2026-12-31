// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings_editor_prefs.hpp"
#include "editor.hpp"
#include "export_paths.hpp"
#include "git_workspace_controller.hpp"
#include "main_window.hpp"
#include "message_dialog.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "query_library_view.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_library_index.hpp"
#include "quesail/query_snippets.hpp"
#include "query_pane.hpp"
#include "query_snippet_controller.hpp"
#include "saved_sql_target_store.hpp"
#include "script_repo_dock.hpp"
#include "script_repo_sidebar.hpp"
#include "search_highlights.hpp"

#include <QButtonGroup>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <stdexcept>
#include <QSet>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QVBoxLayout>
#include <algorithm>
#include <sqlite3.h>

namespace {
using quesail::DatabaseKind;
using quesail::desktop::QueryLibrary;
using quesail::desktop::QueryScopeKey;
using quesail::desktop::QuerySqlPreview;
using quesail::desktop::askQueryName;
using quesail::desktop::createLibraryQuery;
using quesail::desktop::selectedQueryGroup;
using Icon = quesail::ui::QuickActionIcon;

QVector<QueryScopeKey> collectLibraryScopes(const QString &storePath,
                                            const QVector<quesail::ConnectionProfile> &profiles,
                                            const quesail::QuerySnippetLibrary &library,
                                            const MetadataController *metadata,
                                            const QString &filterProfileId) {
    QVector<QueryScopeKey> result;
    QSet<QString> seen;
    auto addScope = [&](const QString &pid, const QString &db, const QString &sc) {
        if (pid.isEmpty())
            return;
        if (!filterProfileId.isEmpty() && pid != filterProfileId)
            return;
        const auto it = std::find_if(profiles.cbegin(), profiles.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        const bool isSqlite = (it != profiles.cend() && it->driver == DatabaseKind::SQLite);
        const QString effDb = isSqlite ? QString() : db;
        const QString effSc = isSqlite ? QString() : sc;
        const QString key = pid + QChar(0x1f) + effDb + QChar(0x1f) + effSc;
        if (seen.contains(key))
            return;
        seen.insert(key);
        result.append({pid, effDb, effSc});
    };

    for (const auto &p : profiles) {
        if (quesail::isNonDatabaseConnection(p.driver))
            continue;
        addScope(p.id, QString(), QString());
        if (!p.database.isEmpty())
            addScope(p.id, p.database, QString());
    }
    for (const auto &f : library.files)
        addScope(f.profileId, f.database, f.schema);
    for (const auto &s : library.snippets)
        addScope(s.profileId, s.database, QString());
    for (const auto &g : library.groups)
        addScope(g.profileId, g.database, QString());
    if (metadata) {
        for (const auto &snap : metadata->cachedSnapshots()) {
            if (snap)
                addScope(snap->profileId, snap->database, snap->schema);
        }
    }

    if (QFileInfo::exists(storePath)) {
        sqlite3 *db = nullptr;
        if (sqlite3_open_v2(storePath.toUtf8().constData(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK && db) {
            sqlite3_stmt *stmt = nullptr;
            const char *sql = "SELECT DISTINCT profile_id, database_name, schema_name FROM scopes WHERE invalidated=0";
            if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) == SQLITE_OK && stmt) {
                while (sqlite3_step(stmt) == SQLITE_ROW) {
                    const auto col = [stmt](int i) {
                        const unsigned char *raw = sqlite3_column_text(stmt, i);
                        return raw ? QString::fromUtf8(reinterpret_cast<const char *>(raw)) : QString();
                    };
                    addScope(col(0), col(1), col(2));
                }
                sqlite3_finalize(stmt);
            }
            sqlite3_close(db);
        }
    }
    return result;
}

} // namespace

void MainWindow::openQueryLibraryFile(const QString &id, const QString &database, const QString &schema,
                                      const QString &file) {
    const QString storePath = quesail::localStorePath(dataDirectory_);
    const QString resolved = quesail::findSavedQueryFilePath(dataDirectory_, storePath, id, database, schema, file);
    const QFileInfo info(resolved);
    if (resolved.isEmpty() || !info.isFile() || info.isSymLink()) {
        status_->setText(quesail::trText(QStringLiteral("查询文件已不可用，请刷新查询库。")));
        return;
    }
    const auto canonical = info.canonicalFilePath();
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = dynamic_cast<QueryPane *>(tabs_->widget(i)); pane && pane->script.path == canonical) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    QString targetId = id, targetDb = database, targetSchema = schema;
    if (targetId.isEmpty() || normalizeSavedSqlOpenTarget(preferences_.savedSqlOpenTarget) == QLatin1String("current")) {
        if (auto *cur = dynamic_cast<WorkspacePane *>(tabs_->currentWidget()); cur && !cur->profileId.isEmpty()) {
            targetId = cur->profileId;
            targetDb = cur->database;
            if (auto *q = dynamic_cast<QueryPane *>(cur))
                targetSchema = q->schema;
        } else if (connection_->currentIndex() >= 0) {
            targetId = connection_->currentData().toString();
            targetDb.clear();
            targetSchema.clear();
        }
    }
    newQuery({}, targetId, targetDb, quesail::WorkspaceTabKind::Query, targetSchema, true);
    currentPane()->openScriptFile(canonical);
}

void MainWindow::openQueryLibrary(const QString &requestedId, const QString &requestedDb,
                                  const QString &requestedSchema, const QString &requestedGroup) {
    auto id = requestedId;
    auto db = requestedDb;
    auto schema = requestedSchema;
    if (id.isEmpty()) {
        if (auto *selected = navigation_->currentItem()) {
            QString treeProfileId = selected->data(0, Qt::UserRole).toString();
            quesail::CatalogNode ctx = selected->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            for (auto *item = selected->parent(); item; item = item->parent()) {
                if (treeProfileId.isEmpty())
                    treeProfileId = item->data(0, Qt::UserRole).toString();
                const auto parent = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                if (ctx.database.isEmpty())
                    ctx.database = parent.database;
                if (ctx.schema.isEmpty())
                    ctx.schema = parent.schema;
            }
            const auto treeProfile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
                return p.id == treeProfileId && !quesail::isNonDatabaseConnection(p.driver);
            });
            if (treeProfile != profiles_.cend()) {
                id = treeProfile->id;
                db = ctx.database;
                schema = ctx.schema;
                if (treeProfile->driver != DatabaseKind::SQLite && db.isEmpty())
                    db = treeProfile->database;
            }
        }
    }

    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&id](const auto &entry) { return entry.id == id; });
    if (!id.isEmpty() && profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite) {
        db.clear();
        schema.clear();
    }

    const auto selectGroup = [&requestedGroup](QueryLibrary *pane) {
        if (!requestedGroup.isNull())
            pane->groups->setCurrentIndex(qMax(0, pane->groups->findData(requestedGroup)));
    };
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = dynamic_cast<QueryLibrary *>(tabs_->widget(i));
            pane && pane->profileId == id && pane->database == db && pane->schema == schema) {
            selectGroup(pane);
            pane->refresh();
            tabs_->setCurrentIndex(i);
            return;
        }
    }

    const bool allMode = id.isEmpty();
    const bool supportsSnippets = allMode ||
                                  (profile != profiles_.cend() && quesail::isMySqlFamily(profile->driver) && !db.isEmpty());
    const auto storePath = quesail::localStorePath(dataDirectory_);
    auto scopeCollector = [this, storePath](const QString &filterPid) {
        return collectLibraryScopes(storePath, profiles_, snippets_->library(), metadata_.get(), filterPid);
    };
    auto profileNameResolver = [this](const QString &pid) -> QString {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        return it != profiles_.cend() ? it->name : QString();
    };
    auto profileDriverResolver = [this](const QString &pid) -> DatabaseKind {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == pid; });
        return it != profiles_.cend() ? it->driver : DatabaseKind::PostgreSQL;
    };

    auto *pane = new QueryLibrary(
        id, db, schema,
        allMode ? QDir(QDir(dataDirectory_).filePath(QStringLiteral("queries")))
                : QDir(quesail::queryLibraryDirectory(dataDirectory_, id, db, schema)),
        *snippets_, supportsSnippets, allMode,
        scopeCollector, profileNameResolver, profileDriverResolver);
    pane->workspaceDir = dataDirectory_;
    pane->storePath = storePath;

    auto *layout = new QVBoxLayout(pane);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    // Compact action toolbar strip matching ObjectsPane / QueryHistoryPane chrome.
    auto *actionBar = new QWidget(pane);
    actionBar->setObjectName(QStringLiteral("queryToolbar"));
    auto *actionBarLayout = new QHBoxLayout(actionBar);
    actionBarLayout->setContentsMargins(6, 2, 6, 2);
    actionBarLayout->setSpacing(0);
    auto *tools = new quesail::ui::OverflowStrip(actionBar);
    auto *row = tools->row();
    quesail::ui::compactToolbarRow(row, 0, 0, 0);
    auto *open = new quesail::ui::Button(quesail::trText(QStringLiteral("打开")), QStringLiteral("openSavedQuery"), Icon::Open);
    auto *create = new quesail::ui::Button(quesail::trText(QStringLiteral("新建查询语句")), QStringLiteral("newLibraryQuery"), Icon::NewQuery);
    auto *createSnippet = new quesail::ui::Button(quesail::trText(QStringLiteral("新建片段")), QStringLiteral("newLibrarySnippet"), Icon::Outline);
    auto *import = new quesail::ui::Button(quesail::trText(QStringLiteral("导入 SQL")), QStringLiteral("importSavedQuery"), Icon::Import);
    auto *rename = new quesail::ui::Button(quesail::trText(QStringLiteral("重命名")), QStringLiteral("renameSavedQuery"), Icon::Edit);
    auto *move = new quesail::ui::Button(quesail::trText(QStringLiteral("移动到分组")), QStringLiteral("moveSavedQuery"), Icon::Folder);
    auto *rebind = new quesail::ui::Button(quesail::trText(QStringLiteral("修改绑定")), QStringLiteral("rebindSavedQuery"), Icon::ConnectionLink);
    auto *remove = new quesail::ui::Button(quesail::trText(QStringLiteral("移到废纸篓")), QStringLiteral("removeSavedQuery"), Icon::Remove);
    auto *createGroup = new quesail::ui::Button(quesail::trText(QStringLiteral("新建分组")), QStringLiteral("newLibraryGroup"), Icon::NewFolder);
    auto *renameGroup = new quesail::ui::Button(quesail::trText(QStringLiteral("重命名分组")), QStringLiteral("renameLibraryGroup"), Icon::Edit);
    auto *removeGroup = new quesail::ui::Button(quesail::trText(QStringLiteral("删除空分组")), QStringLiteral("removeLibraryGroup"), Icon::Remove);
    auto *archived = new quesail::ui::Button(quesail::trText(QStringLiteral("已归档片段")), QStringLiteral("archivedLibrarySnippets"), Icon::Backup);
    auto *gitManage = new quesail::ui::Button(quesail::trText(QStringLiteral("Git 托管")), QStringLiteral("queryLibraryGitInit"), Icon::Folder);
    connect(gitManage, &QToolButton::clicked, this, [this] {
        QString r;
        if (initAndMountQueryLibraryGit(this, dataDirectory_, &r) && ensureScriptRepoDock()) {
            scriptRepoDock_->scriptRepos()->mountAndActivateRepo(r, quesail::trText(QStringLiteral("查询库")));
            setScriptRepoDockVisible(true);
        }
    });
    for (auto *snippetAction : {createSnippet, archived})
        snippetAction->setProperty("overflowExcluded", !supportsSnippets || allMode);
    const QList<QToolButton *> actions{open, create, createSnippet, import, rename, move, rebind, remove, createGroup, renameGroup, removeGroup, archived, gitManage};
    for (auto *button : actions)
        row->addWidget(button);
    row->addStretch();
    tools->complete(actions);
    actionBarLayout->addWidget(tools, 1);
    layout->addWidget(actionBar);

    // Compact filter bar with connection dropdown (with icons), search, type, group, and view mode toggle.
    auto *filterBar = new QWidget(pane);
    filterBar->setObjectName(QStringLiteral("queryViewToolbar"));
    auto *filters = new QHBoxLayout(filterBar);
    filters->setContentsMargins(6, 4, 6, 4);
    filters->setSpacing(6);

    pane->connections = new quesail::ui::Select(filterBar);
    pane->connections->setObjectName(QStringLiteral("queryLibraryConnection"));
    pane->connections->setProperty("elideCurrentText", true);
    pane->connections->setMinimumWidth(140);
    pane->connections->setMaximumWidth(240);
    pane->connections->addItem(quesail::ui::quickActionIcon(Icon::Connection, false),
                               quesail::trText(QStringLiteral("全部连接")), QString());
    for (const auto &p : std::as_const(profiles_)) {
        if (!quesail::isNonDatabaseConnection(p.driver))
            pane->connections->addItem(quesail::ui::databaseIcon(p.driver), p.name, p.id);
    }
    pane->connections->setCurrentIndex(qMax(0, pane->connections->findData(id)));
    filters->addWidget(pane->connections);

    pane->filter = new quesail::ui::TextInput(filterBar);
    pane->filter->setObjectName(QStringLiteral("queryLibrarySearch"));
    pane->filter->setClearButtonEnabled(true);
    pane->filter->setPlaceholderText(supportsSnippets
                                         ? quesail::trText(QStringLiteral("搜索查询名称或片段描述"))
                                         : quesail::trText(QStringLiteral("搜索查询名称")));
    pane->filter->addAction(quesail::ui::quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
    filters->addWidget(pane->filter, 1);

    pane->types = new quesail::ui::Select(filterBar);
    pane->types->setObjectName(QStringLiteral("queryLibraryType"));
    pane->types->addItem(quesail::trText(QStringLiteral("全部类型")), static_cast<int>(QueryLibrary::EntryKind::All));
    pane->types->addItem(quesail::trText(QStringLiteral("SQL 文件")), static_cast<int>(QueryLibrary::EntryKind::File));
    if (supportsSnippets)
        pane->types->addItem(quesail::trText(QStringLiteral("查询片段")), static_cast<int>(QueryLibrary::EntryKind::Snippet));
    filters->addWidget(pane->types);

    pane->groups = new quesail::ui::ContextSelect(filterBar, quesail::ui::ContextSelect::View::Tree);
    pane->groups->setObjectName(QStringLiteral("queryLibraryGroup"));
    pane->groups->setSearchPlaceholder(quesail::trText(QStringLiteral("搜索查询分组…")));
    pane->groups->setMinimumWidth(120);
    pane->groups->setMaximumWidth(260);
    pane->populateGroups(*pane->groups, true);
    selectGroup(pane);
    filters->addWidget(pane->groups);

    auto *viewGroup = new QButtonGroup(filterBar);
    viewGroup->setExclusive(true);
    auto *listViewBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("表格")),
                                                QStringLiteral("queryLibraryListView"), Icon::Tables, filterBar);
    listViewBtn->setToolTip(quesail::trText(QStringLiteral("表格视图")));
    listViewBtn->setCheckable(true);
    listViewBtn->setChecked(true);
    auto *treeViewBtn = new quesail::ui::Button(quesail::trText(QStringLiteral("树形")),
                                                QStringLiteral("queryLibraryTreeView"), Icon::Outline, filterBar);
    treeViewBtn->setToolTip(quesail::trText(QStringLiteral("树形视图")));
    treeViewBtn->setCheckable(true);
    viewGroup->addButton(listViewBtn, 0);
    viewGroup->addButton(treeViewBtn, 1);
    filters->addWidget(listViewBtn);
    filters->addWidget(treeViewBtn);
    layout->addWidget(filterBar);
    pane->types->setVisible(supportsSnippets);

    // Stacked List (table) and Tree views filling edge-to-edge.
    pane->viewStack = new QStackedWidget(pane);
    pane->viewStack->setObjectName(QStringLiteral("queryLibraryViewStack"));

    pane->grid = new quesail::ui::ObjectGrid(pane->viewStack);
    pane->grid->setObjectName(QStringLiteral("savedQueriesGrid"));
    pane->grid->setFrameShape(QFrame::NoFrame);
    pane->grid->setAlternatingRowColors(true);
    pane->grid->setShowGrid(false);
    pane->grid->setWordWrap(false);
    pane->grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    pane->grid->setSelectionMode(QAbstractItemView::SingleSelection);
    pane->grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    pane->grid->verticalHeader()->hide();
    pane->grid->verticalHeader()->setDefaultSectionSize(26);
    pane->model = new QStandardItemModel(pane->grid);
    pane->model->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("分组")),
        quesail::trText(QStringLiteral("修改时间")),
        quesail::trText(QStringLiteral("连接")),
        QStringLiteral("SQL")});
    pane->grid->setModel(pane->model);
    quesail::ui::bindViewSearchHighlight(pane->grid, pane->filter);
    pane->grid->horizontalHeader()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    pane->grid->horizontalHeader()->setSectionResizeMode(QHeaderView::Interactive);
    pane->grid->horizontalHeader()->setStretchLastSection(false);
    pane->viewStack->addWidget(pane->grid);

    pane->tree = new quesail::desktop::QueryTreeView(pane->viewStack);
    pane->tree->setObjectName(QStringLiteral("savedQueriesTree"));
    pane->tree->setFrameShape(QFrame::NoFrame);
    pane->tree->setAlternatingRowColors(false);
    pane->tree->setUniformRowHeights(true);
    pane->tree->setIndentation(16);
    pane->tree->setIconSize(QSize(15, 15));
    pane->tree->setSelectionBehavior(QAbstractItemView::SelectRows);
    pane->tree->setSelectionMode(QAbstractItemView::SingleSelection);
    pane->tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
    pane->tree->setItemDelegate(new quesail::ui::SearchHighlightDelegate(pane->tree));
    pane->treeModel = new QStandardItemModel(pane->tree);
    pane->treeModel->setHorizontalHeaderLabels(QStringList{
        quesail::trText(QStringLiteral("名称")),
        quesail::trText(QStringLiteral("类型")),
        quesail::trText(QStringLiteral("修改时间")),
        QStringLiteral("SQL")});
    pane->tree->setModel(pane->treeModel);
    quesail::ui::bindViewSearchHighlight(pane->tree, pane->filter);
    pane->tree->header()->setHighlightSections(false);
    pane->tree->header()->setDefaultAlignment(Qt::AlignLeft | Qt::AlignVCenter);
    pane->tree->header()->setSectionResizeMode(QHeaderView::Interactive);
    pane->tree->header()->setStretchLastSection(false);
    pane->viewStack->addWidget(pane->tree);

    pane->installViewportHooks();
    layout->addWidget(pane->viewStack, 1);

    new QuerySqlPreview(*pane);

    auto *footer = new QWidget(pane);
    footer->setObjectName(QStringLiteral("queryResultStatusStrip"));
    auto *footerLayout = new QHBoxLayout(footer);
    footerLayout->setContentsMargins(8, 3, 8, 4);
    footerLayout->setSpacing(6);
    pane->hint = new QLabel(footer);
    pane->hint->setObjectName(QStringLiteral("muted"));
    footerLayout->addWidget(pane->hint, 1);
    layout->addWidget(footer);

    const auto openSelected = [this, pane] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty())
            return;
        if (selected.kind == QueryLibrary::EntryKind::Snippet) {
            snippets_->edit(selected.profileId, selected.database, {}, {}, selected.key);
            return;
        }
        if (!selected.absPath.isEmpty()) {
            const QFileInfo info(selected.absPath);
            if (!info.isFile() || info.isSymLink()) {
                status_->setText(quesail::trText(QStringLiteral("查询文件已不可用，请刷新查询库。")));
                return;
            }
            const auto canonical = info.canonicalFilePath();
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto *qp = dynamic_cast<QueryPane *>(tabs_->widget(i)); qp && qp->script.path == canonical) {
                    tabs_->setCurrentIndex(i);
                    return;
                }
            }
            QString targetId = selected.profileId, targetDb = selected.database, targetSchema = selected.schema;
            if (targetId.isEmpty() || normalizeSavedSqlOpenTarget(preferences_.savedSqlOpenTarget) == QLatin1String("current")) {
                if (auto *cur = dynamic_cast<WorkspacePane *>(tabs_->currentWidget()); cur && !cur->profileId.isEmpty()) {
                    targetId = cur->profileId;
                    targetDb = cur->database;
                    if (auto *q = dynamic_cast<QueryPane *>(cur))
                        targetSchema = q->schema;
                } else if (connection_->currentIndex() >= 0) {
                    targetId = connection_->currentData().toString();
                    targetDb.clear();
                    targetSchema.clear();
                }
            }
            newQuery({}, targetId, targetDb, quesail::WorkspaceTabKind::Query, targetSchema, true);
            currentPane()->openScriptFile(canonical);
            return;
        }
        openQueryLibraryFile(selected.profileId, selected.database, selected.schema, selected.key);
    };
    const auto editableSelection = [this, pane] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty() || selected.kind != QueryLibrary::EntryKind::File)
            return QueryLibrary::Selection{};
        const auto path = QFileInfo(!selected.absPath.isEmpty() ? selected.absPath
                                                                : pane->folder.filePath(selected.key))
                              .canonicalFilePath();
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i));
                query && !path.isEmpty() && query->script.path == path) {
                status_->setText(quesail::trText(QStringLiteral("请先关闭正在编辑该查询的标签页")));
                return QueryLibrary::Selection{};
            }
        }
        return selected;
    };
    struct WriteTarget {
        const quesail::ConnectionProfile *profile = nullptr;
        QueryScopeKey scope;
        QDir folder;
    };
    const auto resolveWriteTarget = [this, pane]() -> WriteTarget {
        auto findDbProfile = [this](const QString &pid) -> const quesail::ConnectionProfile * {
            if (pid.isEmpty())
                return nullptr;
            const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
                return p.id == pid && !quesail::isNonDatabaseConnection(p.driver);
            });
            return it == profiles_.cend() ? nullptr : &*it;
        };
        if (!pane->isAllConnections()) {
            const auto *p = findDbProfile(pane->profileId);
            return {p, {pane->profileId, pane->database, pane->schema}, pane->folder};
        }
        const quesail::ConnectionProfile *p = nullptr;
        QString db, sc;
        const auto sel = pane->selection();
        if ((p = findDbProfile(sel.profileId)) != nullptr) {
            db = sel.database;
            sc = sel.schema;
        } else if ((p = findDbProfile(connection_->currentData().toString())) != nullptr) {
            db = (p->driver == DatabaseKind::SQLite) ? QString() : p->database;
        } else {
            for (const auto &candidate : std::as_const(profiles_)) {
                if (!quesail::isNonDatabaseConnection(candidate.driver)) {
                    p = &candidate;
                    db = (p->driver == DatabaseKind::SQLite) ? QString() : p->database;
                    break;
                }
            }
        }
        if (!p)
            return {};
        if (p->driver == DatabaseKind::SQLite) {
            db.clear();
            sc.clear();
        }
        QueryScopeKey scope{p->id, db, sc};
        return {p, scope, QDir(quesail::queryLibraryDirectory(dataDirectory_, scope.profileId, scope.database, scope.schema))};
    };
    const auto updateActions = [this, pane, open, create, import, createGroup, rename, move, rebind, remove, renameGroup, removeGroup] {
        const auto selected = pane->selection();
        const bool hasEntry = !selected.key.isEmpty();
        const bool snippet = selected.kind == QueryLibrary::EntryKind::Snippet;
        const bool singleConn = !pane->isAllConnections();
        const bool hasDbProfile = std::any_of(profiles_.cbegin(), profiles_.cend(), [](const auto &p) {
            return !quesail::isNonDatabaseConnection(p.driver);
        });
        const bool treeContainerSelected =
            pane->viewMode == QueryLibrary::ViewMode::Tree && !hasEntry && pane->selectedIndex().isValid();
        open->setEnabled(hasEntry);
        create->setEnabled(singleConn || hasDbProfile);
        import->setEnabled(singleConn || hasDbProfile);
        createGroup->setEnabled(singleConn);
        rename->setEnabled(hasEntry && !snippet);
        move->setEnabled(hasEntry && pane->groups->count() > 2);
        rebind->setEnabled(hasDbProfile && ((hasEntry && !snippet) || treeContainerSelected));
        remove->setEnabled(hasEntry);
        remove->setText(quesail::trText(snippet ? QStringLiteral("归档片段") : QStringLiteral("移到废纸篓")));
        remove->setIcon(quesail::ui::quickActionIcon(snippet ? Icon::Backup : Icon::Remove, false));
        const bool hasGroup = !pane->groups->currentData().toString().isEmpty();
        renameGroup->setEnabled(hasGroup);
        removeGroup->setEnabled(hasGroup);
    };

    connect(listViewBtn, &QToolButton::clicked, pane, [pane, updateActions] {
        pane->setViewMode(QueryLibrary::ViewMode::List);
        updateActions();
    });
    connect(treeViewBtn, &QToolButton::clicked, pane, [pane, updateActions] {
        pane->setViewMode(QueryLibrary::ViewMode::Tree);
        updateActions();
    });
    connect(pane->grid->selectionModel(), &QItemSelectionModel::currentChanged, pane, updateActions);
    connect(pane->tree->selectionModel(), &QItemSelectionModel::currentChanged, pane, updateActions);
    connect(open, &QToolButton::clicked, pane, openSelected);
    connect(pane->grid, &QTableView::doubleClicked, pane, [pane, openSelected](const QModelIndex &index) {
        if (index.column() == QueryLibrary::previewColumn)
            return;
        pane->grid->afterDoubleClick(index, [openSelected](const QModelIndex &) { openSelected(); });
    });
    connect(pane->tree, &QTreeView::doubleClicked, pane, [pane, openSelected](const QModelIndex &index) {
        if (index.column() == QueryLibrary::treePreviewColumn)
            return;
        if (pane->entryAt(index).key.isEmpty())
            return;
        pane->tree->afterDoubleClick(index, [openSelected](const QModelIndex &) { openSelected(); });
    });
    connect(create, &QToolButton::clicked, pane, [this, pane, storePath, resolveWriteTarget] {
        const auto target = resolveWriteTarget();
        if (target.scope.profileId.isEmpty())
            return;
        auto metadata = target.profile ? metadata_->snapshot(*target.profile, target.scope.database, target.scope.schema)
                                       : quesail::MetadataSnapshotPtr{};
        createLibraryQuery(*pane, preferences_, target.profile, target.scope, target.folder,
                           std::move(metadata), storePath);
    });
    connect(createSnippet, &QToolButton::clicked, pane, [this, pane] {
        snippets_->edit(pane->profileId, pane->database, pane->groups->currentData().toString());
    });
    connect(createGroup, &QToolButton::clicked, pane, [this, pane] {
        if (pane->isAllConnections())
            return;
        const auto group = snippets_->createGroup(pane->profileId, pane->database, pane->groups->currentData().toString());
        if (!group.isEmpty())
            pane->groups->setCurrentIndex(pane->groups->findData(group));
    });
    connect(renameGroup, &QToolButton::clicked, pane, [this, pane] {
        snippets_->renameGroup(pane->groups->currentData().toString());
    });
    connect(removeGroup, &QToolButton::clicked, pane, [this, pane] {
        snippets_->removeGroup(pane->groups->currentData().toString());
    });
    connect(archived, &QToolButton::clicked, pane, [this, pane] {
        snippets_->archived(pane->profileId, pane->database);
    });

    const auto refresh = [pane, updateActions] {
        pane->refresh();
        updateActions();
    };
    const auto formatTabTitle = [this, pane] {
        if (pane->isAllConnections())
            return quesail::trText(QStringLiteral("查询库")) + QStringLiteral(" · ") +
                   quesail::trText(QStringLiteral("全部连接"));
        QStringList scope{connection_->itemText(connection_->findData(pane->profileId))};
        if (!pane->database.isEmpty())
            scope << pane->database;
        if (!pane->schema.isEmpty() && pane->schema != pane->database)
            scope << pane->schema;
        return quesail::trText(QStringLiteral("查询库")) + QStringLiteral(" · ") + scope.join(QStringLiteral(" / "));
    };
    connect(pane->connections, QOverload<int>::of(&QComboBox::currentIndexChanged), pane,
            [this, pane, tools, createSnippet, archived, refresh, formatTabTitle](int idx) {
                const QString nextPid = pane->connections->itemData(idx).toString();
                pane->profileId = nextPid;
                pane->database.clear();
                pane->schema.clear();
                pane->scanAllScopesForConnection = true;
                if (nextPid.isEmpty()) {
                    pane->folder = QDir(QDir(dataDirectory_).filePath(QStringLiteral("queries")));
                    pane->canUseSnippets = true;
                } else {
                    const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                                 [&](const auto &p) { return p.id == nextPid; });
                    if (it != profiles_.cend() && it->driver != DatabaseKind::SQLite)
                        pane->database = it->database;
                    pane->folder = QDir(quesail::queryLibraryDirectory(dataDirectory_, pane->profileId, pane->database, pane->schema));
                    pane->canUseSnippets = (it != profiles_.cend() && quesail::isMySqlFamily(it->driver));
                }
                {
                    const QSignalBlocker b(pane->types);
                    const int prevType = pane->types->currentData().toInt();
                    pane->types->clear();
                    pane->types->addItem(quesail::trText(QStringLiteral("全部类型")), static_cast<int>(QueryLibrary::EntryKind::All));
                    pane->types->addItem(quesail::trText(QStringLiteral("SQL 文件")), static_cast<int>(QueryLibrary::EntryKind::File));
                    if (pane->canUseSnippets)
                        pane->types->addItem(quesail::trText(QStringLiteral("查询片段")), static_cast<int>(QueryLibrary::EntryKind::Snippet));
                    pane->types->setCurrentIndex(qMax(0, pane->types->findData(prevType)));
                    pane->types->setVisible(pane->canUseSnippets);
                }
                for (auto *snippetAction : {createSnippet, archived})
                    tools->setButtonExcluded(snippetAction, !pane->canUseSnippets || pane->isAllConnections());
                pane->filter->setPlaceholderText(pane->canUseSnippets
                                                     ? quesail::trText(QStringLiteral("搜索查询名称或片段描述"))
                                                     : quesail::trText(QStringLiteral("搜索查询名称")));
                pane->refreshGroups();
                refresh();
                const int tabIdx = tabs_->indexOf(pane);
                if (tabIdx >= 0)
                    tabs_->setTabText(tabIdx, formatTabTitle());
            });
    connect(pane->filter, &QLineEdit::textChanged, pane, refresh);
    connect(pane->groups, QOverload<int>::of(&QComboBox::currentIndexChanged), pane, refresh);
    connect(pane->types, QOverload<int>::of(&QComboBox::currentIndexChanged), pane, refresh);
    connect(snippets_, &QuerySnippetController::libraryChanged, pane, [pane, refresh] {
        pane->refreshGroups();
        refresh();
    });
    connect(move, &QToolButton::clicked, pane, [this, pane, storePath] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty())
            return;
        const auto target = selectedQueryGroup(*pane, *pane);
        if (target.isNull())
            return;
        try {
            if (selected.kind == QueryLibrary::EntryKind::File && !selected.entryId.isEmpty()) {
                quesail::updateQueryLibraryIndex(storePath, [&](auto &index) {
                    for (auto &entry : index.entries) {
                        if (entry.id == selected.entryId)
                            entry.groupId = target;
                    }
                });
            }
            quesail::updateQuerySnippets(storePath, [&](auto &library) {
                if (selected.kind == QueryLibrary::EntryKind::Snippet) {
                    const auto item = std::find_if(library.snippets.begin(), library.snippets.end(),
                                                   [&](const auto &entry) { return entry.id == selected.key && !entry.archived; });
                    if (item == library.snippets.end())
                        throw std::runtime_error("查询片段已不可用");
                    item->groupId = target;
                } else {
                    const QueryScopeKey rowScope{selected.profileId, selected.database, selected.schema};
                    const QString path = !selected.absPath.isEmpty() ? selected.absPath
                                                                     : pane->folder.filePath(selected.key);
                    const QFileInfo file(path);
                    if (!file.isFile() || file.isSymLink())
                        throw std::runtime_error("查询文件已不可用");
                    if (!rowScope.profileId.isEmpty())
                        pane->assignFileGroup(selected.key, target, library, rowScope);
                }
            });
            snippets_->reload();
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("移动查询失败")), QString::fromUtf8(e.what()));
        }
    });
    connect(rebind, &QToolButton::clicked, pane, [this, pane, storePath] {
        const auto sel = pane->selection();
        QStringList targetIds;
        QString initialPid = sel.profileId;
        QString initialDb = sel.database;
        QString initialSchema = sel.schema;

        if (!sel.key.isEmpty()) {
            if (sel.kind != QueryLibrary::EntryKind::File || sel.entryId.isEmpty())
                return;
            targetIds.append(sel.entryId);
        } else if (pane->viewMode == QueryLibrary::ViewMode::Tree && pane->selectedIndex().isValid()) {
            const auto idx = quesail::loadQueryLibraryIndex(storePath);
            for (const auto &entry : idx.entries) {
                const bool matchPid = (entry.profileId == initialPid);
                const bool matchDb = initialDb.isEmpty() || entry.database == initialDb;
                const bool matchSc = initialSchema.isEmpty() || entry.schema == initialSchema;
                if (matchPid && matchDb && matchSc)
                    targetIds.append(entry.id);
            }
        }
        if (targetIds.isEmpty())
            return;

        quesail::ui::Dialog dialog(pane);
        dialog.setObjectName(QStringLiteral("rebindQueryDialog"));
        dialog.setWindowTitle(quesail::trText(QStringLiteral("修改查询绑定")));
        auto *dlgLayout = new QVBoxLayout(&dialog);
        if (int(targetIds.size()) > 1) {
            auto *summary = new QLabel(
                quesail::trText(QStringLiteral("批量修改 %1 条查询的连接绑定")).arg(int(targetIds.size())),
                &dialog);
            summary->setObjectName(QStringLiteral("muted"));
            dlgLayout->addWidget(summary);
        }
        auto *form = new QFormLayout;
        auto *connBox = new quesail::ui::Select(&dialog);
        connBox->setObjectName(QStringLiteral("rebindQueryConnection"));
        for (const auto &p : std::as_const(profiles_)) {
            if (!quesail::isNonDatabaseConnection(p.driver))
                connBox->addItem(quesail::ui::databaseIcon(p.driver), p.name, p.id);
        }
        if (connBox->count() == 0)
            return;
        const int initIdx = connBox->findData(initialPid);
        connBox->setCurrentIndex(initIdx >= 0 ? initIdx : 0);

        auto *dbBox = new quesail::ui::Select(&dialog);
        dbBox->setObjectName(QStringLiteral("rebindQueryDatabase"));
        dbBox->setEditable(true);
        if (dbBox->lineEdit())
            dbBox->lineEdit()->setPlaceholderText(quesail::trText(QStringLiteral("数据库名（可选）")));

        auto *schemaBox = new quesail::ui::Select(&dialog);
        schemaBox->setObjectName(QStringLiteral("rebindQuerySchema"));
        schemaBox->setEditable(true);
        if (schemaBox->lineEdit())
            schemaBox->lineEdit()->setPlaceholderText(quesail::trText(QStringLiteral("Schema（可选）")));

        auto findProfile = [this](const QString &pid) -> const quesail::ConnectionProfile * {
            const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                         [&](const auto &p) { return p.id == pid; });
            return it == profiles_.cend() ? nullptr : &*it;
        };
        auto populateSchemas = [this, connBox, dbBox, schemaBox, findProfile](const QString &preferred) {
            const QString pid = connBox->currentData().toString();
            const QString db = dbBox->currentText().trimmed();
            const auto *p = findProfile(pid);
            const bool allowSchema = p && p->driver != DatabaseKind::SQLite && !quesail::isMySqlFamily(p->driver);
            schemaBox->setEnabled(allowSchema);
            const QSignalBlocker b(schemaBox);
            schemaBox->clear();
            if (!allowSchema)
                return;
            QSet<QString> seen;
            if (metadata_) {
                for (const auto &snap : metadata_->cachedSnapshots()) {
                    if (snap && snap->profileId == pid && (db.isEmpty() || snap->database == db) &&
                        !snap->schema.isEmpty() && !seen.contains(snap->schema)) {
                        seen.insert(snap->schema);
                        schemaBox->addItem(snap->schema);
                    }
                }
            }
            schemaBox->setEditText(preferred);
        };
        auto populateDbs = [this, connBox, dbBox, populateSchemas, findProfile](const QString &preferredDb,
                                                                                 const QString &preferredSc) {
            const QString pid = connBox->currentData().toString();
            const auto *p = findProfile(pid);
            const bool allowDb = p && p->driver != DatabaseKind::SQLite;
            dbBox->setEnabled(allowDb);
            const QSignalBlocker b(dbBox);
            dbBox->clear();
            if (allowDb) {
                QSet<QString> seen;
                if (!p->database.isEmpty()) {
                    seen.insert(p->database);
                    dbBox->addItem(p->database);
                }
                if (metadata_) {
                    for (const auto &snap : metadata_->cachedSnapshots()) {
                        if (snap && snap->profileId == pid && !snap->database.isEmpty() &&
                            !seen.contains(snap->database)) {
                            seen.insert(snap->database);
                            dbBox->addItem(snap->database);
                        }
                    }
                }
                dbBox->setEditText(preferredDb.isEmpty() ? p->database : preferredDb);
            }
            populateSchemas(preferredSc);
        };
        populateDbs(initialDb, initialSchema);
        QObject::connect(connBox, QOverload<int>::of(&QComboBox::currentIndexChanged), &dialog,
                         [populateDbs](int) { populateDbs(QString(), QString()); });
        QObject::connect(dbBox, &QComboBox::currentTextChanged, &dialog,
                         [populateSchemas](const QString &) { populateSchemas(QString()); });

        form->addRow(quesail::trText(QStringLiteral("连接")), connBox);
        form->addRow(quesail::trText(QStringLiteral("数据库")), dbBox);
        form->addRow(QStringLiteral("Schema"), schemaBox);
        dlgLayout->addLayout(form);

        auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
        buttons->button(QDialogButtonBox::Ok)->setText(quesail::trText(QStringLiteral("确定")));
        buttons->button(QDialogButtonBox::Cancel)->setText(quesail::trText(QStringLiteral("取消")));
        dlgLayout->addWidget(buttons);
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        if (dialog.exec() != QDialog::Accepted)
            return;

        const QString nextPid = connBox->currentData().toString();
        const auto *nextProfile = findProfile(nextPid);
        const bool isSqlite = nextProfile && nextProfile->driver == DatabaseKind::SQLite;
        const bool isMysql = nextProfile && quesail::isMySqlFamily(nextProfile->driver);
        const QString nextDb = isSqlite ? QString() : dbBox->currentText().trimmed();
        const QString nextSc = (isSqlite || isMysql) ? QString() : schemaBox->currentText().trimmed();
        const QSet<QString> idSet(targetIds.cbegin(), targetIds.cend());
        const auto snippetGroups = snippets_->library().groups;

        struct RebindFileMove {
            QueryScopeKey oldScope;
            QString fileName;
            QString groupId;
        };
        QVector<RebindFileMove> fileMoves;
        try {
            quesail::updateQueryLibraryIndex(storePath, [&](auto &index) {
                for (auto &entry : index.entries) {
                    if (!idSet.contains(entry.id))
                        continue;
                    const QueryScopeKey oldScope{entry.profileId, entry.database, entry.schema};
                    const QString fileName = QFileInfo(entry.relativePath).fileName();
                    bool keepGroup = false;
                    if (!entry.groupId.isEmpty()) {
                        for (const auto &g : snippetGroups) {
                            if (g.id == entry.groupId && g.profileId == nextPid && g.database == nextDb) {
                                keepGroup = true;
                                break;
                            }
                        }
                    }
                    entry.profileId = nextPid;
                    entry.database = nextDb;
                    entry.schema = nextSc;
                    if (!keepGroup)
                        entry.groupId.clear();
                    fileMoves.append({oldScope, fileName, keepGroup ? entry.groupId : QString()});
                }
            });
            quesail::updateQuerySnippets(storePath, [&](auto &library) {
                for (const auto &mv : fileMoves) {
                    pane->assignFileGroup(mv.fileName, {}, library, mv.oldScope);
                    if (!mv.groupId.isEmpty())
                        pane->assignFileGroup(mv.fileName, mv.groupId, library, {nextPid, nextDb, nextSc});
                }
            });
            snippets_->reload();
            navigation_->refreshQueryLibraryTree();
            pane->refresh();
            status_->setText(quesail::trText(QStringLiteral("绑定已更新")));
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("修改绑定失败")), QString::fromUtf8(e.what()));
        }
    });
    connect(import, &QToolButton::clicked, pane, [this, pane, storePath, resolveWriteTarget] {
        const auto target = resolveWriteTarget();
        if (target.scope.profileId.isEmpty())
            return;
        const auto path = QFileDialog::getOpenFileName(
            this, quesail::trText(QStringLiteral("导入 SQL 到查询库")),
            quesail::ui::defaultOpenDirectory(this),
            quesail::trText(QStringLiteral("SQL 文件 (*.sql)")));
        if (path.isEmpty())
            return;
        const auto name = askQueryName(this, QFileInfo(path).completeBaseName());
        if (name.isEmpty())
            return;
        try {
            const auto existingIdx = quesail::loadQueryLibraryIndex(storePath);
            if (existingIdx.findByScopeAndName(target.scope.profileId, target.scope.database,
                                               target.scope.schema, name)) {
                throw std::runtime_error("查询库中已有同名文件");
            }
            const auto document = quesail::readScriptDocument(path);
            const QString relPath = quesail::allocateQueryLibraryFilePath(dataDirectory_, name);
            const QString targetPath = quesail::resolveQueryLibraryFilePath(dataDirectory_, relPath);
            quesail::writeScriptDocument(document, targetPath, document.text, false);
            const auto entry = quesail::registerQueryLibraryFile(
                dataDirectory_, storePath, QFileInfo(name).completeBaseName(), relPath,
                {target.scope.profileId, target.scope.database, target.scope.schema}, {});
            navigation_->refreshQueryLibraryTree();
            pane->showFilePath(QFileInfo(targetPath).fileName(), target.scope, targetPath, entry.id);
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("导入查询失败")), QString::fromUtf8(e.what()));
        }
    });
    connect(rename, &QToolButton::clicked, pane, [this, pane, editableSelection, storePath] {
        const auto sel = editableSelection();
        const auto old = sel.key;
        if (old.isEmpty())
            return;
        const auto name = askQueryName(this, QFileInfo(old).completeBaseName());
        if (name.isEmpty() || name == old)
            return;
        const QueryScopeKey rowScope{sel.profileId, sel.database, sel.schema};
        const QString oldAbs = !sel.absPath.isEmpty()
                                   ? sel.absPath
                                   : quesail::findSavedQueryFilePath(dataDirectory_, storePath,
                                                                     rowScope.profileId, rowScope.database,
                                                                     rowScope.schema, old);
        if (oldAbs.isEmpty()) {
            showError(quesail::trText(QStringLiteral("重命名失败")),
                      quesail::trText(QStringLiteral("查询文件已不可用，请刷新查询库。")));
            return;
        }
        QDir rowDir = QFileInfo(oldAbs).dir();
        if (!rowDir.rename(QFileInfo(oldAbs).fileName(), name)) {
            showError(quesail::trText(QStringLiteral("重命名失败")),
                      quesail::trText(QStringLiteral("同名查询已存在或查询库不可写。")));
            return;
        }
        const QString newAbs = rowDir.filePath(name);
        const QString queriesRoot = QDir(dataDirectory_).filePath(QStringLiteral("queries"));
        const QString newRel = QDir::fromNativeSeparators(QDir(queriesRoot).relativeFilePath(newAbs));
        try {
            if (!sel.entryId.isEmpty()) {
                quesail::updateQueryLibraryIndex(storePath, [&](auto &index) {
                    for (auto &entry : index.entries) {
                        if (entry.id == sel.entryId) {
                            entry.name = QFileInfo(name).completeBaseName();
                            entry.relativePath = newRel;
                        }
                    }
                });
            }
            if (std::any_of(snippets_->library().files.cbegin(), snippets_->library().files.cend(),
                            [&](const auto &file) {
                                return QueryLibrary::scopedTo(file, rowScope) &&
                                       (file.fileName == old || file.fileName == name);
                            })) {
                quesail::updateQuerySnippets(storePath, [&](auto &library) {
                    library.files.erase(std::remove_if(library.files.begin(), library.files.end(),
                                                       [&](const auto &file) {
                                                           return QueryLibrary::scopedTo(file, rowScope) &&
                                                                  file.fileName == name;
                                                       }),
                                        library.files.end());
                    for (auto &file : library.files) {
                        if (QueryLibrary::scopedTo(file, rowScope) && file.fileName == old)
                            file.fileName = name;
                    }
                });
            }
        } catch (const std::exception &e) {
            const bool restored = rowDir.rename(name, QFileInfo(oldAbs).fileName());
            showError(quesail::trText(QStringLiteral("重命名失败")),
                      QString::fromUtf8(e.what()) +
                          (restored ? QString{} : quesail::trText(QStringLiteral("\n文件现名为 %1，请在查询库中重新设置分组。")).arg(name)));
            pane->refresh();
            return;
        }
        try {
            snippets_->reload();
        } catch (const std::exception &e) {
            showError(quesail::trText(QStringLiteral("刷新查询库失败")), QString::fromUtf8(e.what()));
        }
        pane->refresh();
    });
    connect(remove, &QToolButton::clicked, pane, [this, pane, editableSelection, storePath] {
        const auto selected = pane->selection();
        if (selected.key.isEmpty())
            return;
        if (selected.kind == QueryLibrary::EntryKind::Snippet) {
            snippets_->archive(selected.key, true);
            return;
        }
        const auto sel = editableSelection();
        const auto name = sel.key;
        if (name.isEmpty())
            return;
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
        if (quesail::ui::MessageDialog::question(
                this, quesail::trText(QStringLiteral("移除查询")),
                quesail::trText(QStringLiteral("将 %1 移到废纸篓？")).arg(name),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        const QueryScopeKey rowScope{sel.profileId, sel.database, sel.schema};
        const QString original = !sel.absPath.isEmpty()
                                     ? sel.absPath
                                     : quesail::findSavedQueryFilePath(dataDirectory_, storePath,
                                                                       rowScope.profileId, rowScope.database,
                                                                       rowScope.schema, name);
        QString trashedPath;
        if (original.isEmpty() || !QFile::moveToTrash(original, &trashedPath)) {
            showError(quesail::trText(QStringLiteral("移除失败")),
                      quesail::trText(QStringLiteral("无法把查询文件移到废纸篓。")));
            return;
        }
        try {
            if (!sel.entryId.isEmpty()) {
                quesail::updateQueryLibraryIndex(storePath, [&](auto &index) {
                    index.entries.erase(std::remove_if(index.entries.begin(), index.entries.end(),
                                                       [&](const auto &e) { return e.id == sel.entryId; }),
                                        index.entries.end());
                });
            }
            if (std::any_of(snippets_->library().files.cbegin(), snippets_->library().files.cend(),
                            [&](const auto &entry) {
                                return QueryLibrary::scopedTo(entry, rowScope) && entry.fileName == name;
                            })) {
                quesail::updateQuerySnippets(storePath, [&](auto &library) {
                    pane->assignFileGroup(name, {}, library, rowScope);
                });
                snippets_->reload();
            }
        } catch (const std::exception &e) {
            const bool restored = !trashedPath.isEmpty() && QFile::rename(trashedPath, original);
            showError(quesail::trText(QStringLiteral("清理查询分组失败")),
                      QString::fromUtf8(e.what()) +
                          (restored ? QString{} : quesail::trText(QStringLiteral("\n查询文件已移到废纸篓。"))));
        }
#endif
        navigation_->refreshQueryLibraryTree();
        pane->refresh();
    });

    tabs_->setCurrentIndex(addWorkspaceTab(pane, formatTabTitle(), quesail::ui::objectIcon(QStringLiteral("querySnippets"))));
    refresh();
}

void MainWindow::saveQueryInLibrary(QueryPane *query) {
    if (!query || query->kind != quesail::WorkspaceTabKind::Query || query->profileId.isEmpty()) {
        status_->setText(quesail::trText(QStringLiteral("请先打开带数据库连接的查询编辑器")));
        return;
    }
    if (!query->scriptReady() || query->editor->largeDocument()) {
        status_->setText(quesail::trText(QStringLiteral("请使用保存 SQL 将大文件写入磁盘")));
        return;
    }
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [query](const auto &p) { return p.id == query->profileId; });
    const bool sqlite = profile != profiles_.cend() && profile->driver == DatabaseKind::SQLite;
    const auto database = sqlite ? QString{} : query->database;
    const auto schema = sqlite ? QString{} : query->schema;
    const QString storePath = quesail::localStorePath(dataDirectory_);
    const auto name = askQueryName(this, QFileInfo(query->script.path).completeBaseName());
    if (name.isEmpty())
        return;
    try {
        const auto existingIdx = quesail::loadQueryLibraryIndex(storePath);
        if (existingIdx.findByScopeAndName(query->profileId, database, schema, name))
            throw std::runtime_error("查询库中已有同名文件");
        const QString relPath = quesail::allocateQueryLibraryFilePath(dataDirectory_, name);
        const QString path = quesail::resolveQueryLibraryFilePath(dataDirectory_, relPath);
        notifyQueryPaneBeforeSave(query, path);
        const auto document = quesail::writeScriptDocument(query->script, path, query->editor->toPlainText(), false);
        query->script = document;
        quesail::registerQueryLibraryFile(dataDirectory_, storePath, QFileInfo(name).completeBaseName(),
                                          relPath, {query->profileId, database, schema}, {});
        notifyQueryPaneAfterSave(query, path);
        query->editor->document()->setModified(false);
        emit query->documentChanged();
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *library = dynamic_cast<QueryLibrary *>(tabs_->widget(i));
                library && (library->isAllConnections() ||
                            (library->profileId == query->profileId &&
                             (library->scanAllScopesForConnection ||
                              (library->database == database && library->schema == schema))))) {
                library->refresh();
            }
        }
        navigation_->refreshQueryLibraryTree();
        status_->setText(quesail::trText(QStringLiteral("已保存到查询库")));
    } catch (const std::exception &e) {
        showError(quesail::trText(QStringLiteral("保存到查询库失败")), QString::fromUtf8(e.what()));
    }
}
