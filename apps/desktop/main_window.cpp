#include "bi_dashboard_dialogs.hpp"
#include "bi_dashboard_pane.hpp"
#include "catalog_node_context.hpp"
#include "catalog_surface_spec.hpp"
#include "scope_catalog_service.hpp"
#include "fulltext_data_search_pane.hpp"
#include "navigation_project_actions.hpp"
#include "project_scope_controller.hpp"
#include "tool_pane_project_scope.hpp"
#include "main_window_internal.hpp"
#include "main_window_app_lock.hpp"
#include "app_lock_controller.hpp"
#include "workspace_split_controller.hpp"
#include "navigation_partition_actions.hpp"
#include "navigation_locate.hpp"
#include "search_highlights.hpp"
#include "editor_workspace_sync.hpp"
#include "semantic_graph_workspace_indexer.hpp"
#include "sql_workspace_usages_dialog.hpp"
#include "quesail/workspace_index_store.hpp"
#include <QStandardPaths>
#include "mongo_workbench_pane.hpp"
#include "mq_workbench_pane.hpp"
#include "graph_workbench_pane.hpp"
#include "olap_ts_workbench_pane.hpp"
#include "extended_panes_launcher.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/extended_objects.hpp"
using quesail::desktop::main_window_detail::button;
using quesail::desktop::main_window_detail::connectionsDigest;
using quesail::desktop::main_window_detail::isInInactiveTabPage;

MainWindow::MainWindow(const QString &dataDirectory, QWidget *parent,
                       StartupTiming *startup, bool autoConnectOnStartup,
                       bool primaryInstance,
                       std::optional<ApplicationSettings> preloadedSettings,
                       const QString &preloadedSettingsWarning)
    : QMainWindow(parent), store_(quesail::localStorePath(dataDirectory)),
      service_(this), dataDirectory_(dataDirectory), startupTiming_(startup),
      autoConnectOnStartup_(autoConnectOnStartup), primaryInstance_(primaryInstance) {

    // 记录启动的时候时间消耗
    const auto mark = [startup](const char *stage) { if (startup) startup->mark(stage); };

    mark("window_and_workers");

    // 获取本地的首选项
    QString preferencesWarning = preloadedSettingsWarning;
    if (preloadedSettings.has_value()) preferences_ = std::move(*preloadedSettings);
    else try { preferences_ = loadApplicationSettings(quesail::localStorePath(dataDirectory_)); }
    catch (const std::exception &e) { preferencesWarning = QString::fromUtf8(e.what()); }

    quesail::ui::setExportDirectory(*this, preferences_.exportDirectory); applyDriverIsolationSetting(preferences_.isolateHighRiskNativeDrivers);
    {
        const QString piiPath = QDir(dataDirectory_).filePath(QStringLiteral("pii-masking.json"));
        quesail::PiiMaskingConfig loadedPii;
        if (QFile::exists(piiPath) && quesail::loadPiiMaskingConfig(piiPath, loadedPii))
            piiMaskingConfig_ = std::make_unique<quesail::PiiMaskingConfig>(std::move(loadedPii));
        else
            piiMaskingConfig_ = std::make_unique<quesail::PiiMaskingConfig>(quesail::defaultPiiMaskingConfig());
    }
    setSqlTextAppearance(*this, preferences_.editorFontFamily,
        preferences_.editorFontSize, preferences_.editorIndentWidth);
    setSqlPreviewFormattingPath(*this, quesail::localStorePath(dataDirectory_));
    mark("application_settings");

    // 设置界面的宽高
    setMinimumSize(980, 680);
    resize(1380, 900);

    // 加载外部主题包与多语言包，并应用当前主题与语言
    if (!preferences_.uiFontFamily.trimmed().isEmpty() || !preferences_.editorFontFamily.trimmed().isEmpty()) quesail::ui::registerBundledAndCustomUiFonts(dataDirectory_);
    else QTimer::singleShot(1500, this, [dir = dataDirectory_] { quesail::ui::registerBundledAndCustomUiFonts(dir); });
    quesail::loadExternalThemesFromDirectory(QDir(dataDirectory_).filePath(QStringLiteral("themes")));
    const QString externalI18nDir = QDir(dataDirectory_).filePath(QStringLiteral("i18n"));
    quesail::setExternalTranslationsDirectory(externalI18nDir);
    quesail::loadExternalTranslationsFromDirectory(externalI18nDir);
    preferences_.themeMode = quesail::normalizeThemeSetting(preferences_.themeMode);
    quesail::ui::setCurrentThemeId(quesail::ui::resolveThemeId(preferences_.themeMode));
    quesail::ui::setActiveUiFont(preferences_.uiFontFamily, preferences_.uiFontSize);
    applyProductionWatermarkSettings(preferences_.productionWatermark);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (auto *hints = QGuiApplication::styleHints()) {
        if (preferences_.themeMode != QLatin1String("system")) {
            hints->setColorScheme(quesail::activeThemeSpec().isDark ? Qt::ColorScheme::Dark
                                                                   : Qt::ColorScheme::Light);
        }
    }
#endif
    setProperty("quesailMinimalQuoting", preferences_.minimalSqlIdentifierQuoting);
    quesail::setCurrentUiLanguage(quesail::uiLanguageFromKey(preferences_.uiLanguage));
    updateWindowTitle();
    keymapProfile_ = quesail::builtinKeymapProfile(quesail::keymapPresetFromKey(preferences_.keymapPreset));
    quesail::ui::applyTheme(this);
    auto *root = new QWidget;
    auto *rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);
    quickEntries_ = new quesail::ui::QuickEntryBar(root);
    rootLayout->addWidget(quickEntries_);

    aiWorkspaceSplitter_ = new QSplitter(Qt::Horizontal, root);
    aiWorkspaceSplitter_->setObjectName("aiWorkspaceSplitter");
    aiWorkspaceSplitter_->setChildrenCollapsible(false);
    aiWorkspaceSplitter_->setHandleWidth(1);

    auto *split = new QSplitter(Qt::Horizontal, aiWorkspaceSplitter_);
    split->setObjectName("workspaceSplitter");
    split->setChildrenCollapsible(false);
    split->setHandleWidth(1);
    navigation_ = new NavigationPane(
        service_, profiles_, store_, quesail::localStorePath(dataDirectory_),
        tableSettings_,
        [this](const QJsonObject &settings) {
            return saveTableSettings(settings);
        },
        [this](quesail::ConnectionProfile &profile) {
            return promptPassword(profile);
        },
        split);
    navigation_->setObjectNavigationSettings(preferences_.objectNavigation);
    navigation_->setCatalogObjectLimit(preferences_.objectNavigation.catalogObjectLimit);
    split->addWidget(navigation_);
    removeConnectionButton_ = button("删除", "removeConnection"); removeConnectionButton_->setParent(navigation_); removeConnectionButton_->setEnabled(false); removeConnectionButton_->hide();

    // 工作区域
    auto *workspace = new QWidget;
    auto *work = new QVBoxLayout(workspace);
    work->setContentsMargins(0, 0, 0, 0);
    work->setSpacing(0);
    // Profile registry is not a shared toolbar: each query tab owns its context
    // controls.
    connection_ = new quesail::ui::Select(this);
    connection_->setObjectName("profileRegistry");
    connection_->hide();
    tabs_ = new quesail::ui::WorkspaceTabs;
    tabs_->setObjectName("queryTabs");
    tabs_->setProperty("_quesailLazyRetranslateTabs", true);
    tabs_->setConnectionNameResolver([this](const QWidget *widget) -> QString {
        const auto *pane = dynamic_cast<const WorkspacePane *>(widget);
        if (!pane || pane->profileId.isEmpty())
            return {};
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
            return profile.id == pane->profileId;
        });
        return it == profiles_.cend()
            ? QString{}
            : quesail::ui::WorkspaceTabs::formatConnectionPrefixLabel(
                  it->name, it->user, preferences_.workspaceTabs.showUserInConnectionPrefix);
    });
    tabs_->applyPreferences(preferences_.workspaceTabs);
    connect(tabs_, &quesail::ui::WorkspaceTabs::newQueryRequested, this, [this] { newQuery(); });
    auto *findTab = new QShortcut(QKeySequence("Ctrl+P"), this);
    connect(findTab, &QShortcut::activated, tabs_, [this] { tabs_->showTabPicker(); });
    metadata_ = std::make_unique<MetadataController>(
        service_, *tabs_, profiles_, quesail::localStorePath(dataDirectory_),
        preferences_.autoMetadata);
    work->addWidget(tabs_); quesail::ui::WorkspaceSplitController::attach(workspace, tabs_);
    using HoverDetails = quesail::ui::HoverDetails;
    auto* tabBar = tabs_->tabBar();
    auto* tabDetails = new HoverDetails(*tabBar, HoverDetails::Placement::Below,
        [this, tabBar](const QPoint& point) -> HoverDetails::Content {
            const int index = tabBar->tabAt(point);
            const auto* pane = dynamic_cast<WorkspacePane*>(tabs_->widget(index));
            if (!pane) return {};

            HoverDetails::Content content{tabBar->tabRect(index), tabBar->tabIcon(index),
                                          tabs_->tabText(index), {}};
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [pane](const auto& entry) { return entry.id == pane->profileId; });
            auto& rows = content.rows;
            if (profile != profiles_.cend()) rows.push_back({"连接", profile->name, quesail::ui::databaseIcon(profile->driver)});
            if (!pane->database.isEmpty()) rows.push_back({"数据库", pane->database});
            if (const auto* query = dynamic_cast<const QueryPane*>(pane)) {
                if (!query->schema.isEmpty()) rows.push_back({"Schema", query->schema});
                if (!query->script.path.isEmpty()) rows.push_back({"文件", query->script.path});
            }
            return content;
        });
    connect(tabs_, &QTabWidget::currentChanged, tabDetails, &QWidget::hide);
    connect(tabBar, &QTabBar::tabMoved, tabDetails, &QWidget::hide);
    tabBar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabBar, &QTabBar::customContextMenuRequested, this, [this, tabBar, tabDetails](const QPoint &point) {
        const int index = tabBar->tabAt(point);
        QPointer<WorkspacePane> target(dynamic_cast<WorkspacePane*>(tabs_->widget(index)));
        if (!target)
            return;
        tabDetails->hide();
        using Icon = quesail::ui::QuickActionIcon;
        QMenu menu(tabBar);
        if (QPointer<SshPane> pane(dynamic_cast<SshPane*>(target.data())); pane) {
            menu.setObjectName("sshWorkspaceTabMenu");
            if (pane->viewMode() != SshViewMode::SftpOnly) {
                quesail::ui::addIconAction(menu, Icon::Copy, "复制会话", this, [this, id = pane->profileId] {
                    openSshWorkspace(id);
                })->setObjectName("sshDuplicateSession");
            }
            auto* reconnect = quesail::ui::addIconAction(menu, Icon::Refresh, "重连", this, [pane] {
                if (pane) pane->reconnectHost();
            });
            reconnect->setEnabled(!pane->active());
            auto* disconnect = quesail::ui::addIconAction(menu, Icon::Disconnect, "断开连接", this, [pane] {
                if (pane) pane->disconnectHost();
            });
            disconnect->setObjectName("sshDisconnectSession");
            const auto sessions = pane->sessions();
            disconnect->setEnabled(std::any_of(sessions.cbegin(), sessions.cend(), [](const auto* session) {
                return session->active();
            }));
            menu.addSeparator();
        } else {
            menu.setObjectName("workspaceTabMenu");
        }
        const bool pinned = tabs_->isPinned(index);
        quesail::ui::addIconAction(menu, Icon::Protection, pinned ? "取消固定" : "固定标签页", this,
            [this, target, pinned] {
                if (target) tabs_->setPinned(tabs_->indexOf(target), !pinned);
            })->setObjectName("pinWorkspaceTab");
        menu.addSeparator();
        auto* close = quesail::ui::addIconAction(menu, Icon::Close, "关闭标签页", this, [this, target] {
            if (target) requestCloseWorkspaceTab(target);
        });
        close->setObjectName(dynamic_cast<SshPane*>(target.data()) ? "sshCloseSessionTab" : "closeCurrentWorkspaceTab");
        close->setEnabled(!pinned);
        QVector<QPointer<WorkspacePane>> others, toRight, all;
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* pane = dynamic_cast<WorkspacePane*>(tabs_->widget(i));
            if (!pane || tabs_->isPinned(i))
                continue;
            all.append(pane);
            if (i != index) others.append(pane);
            if (i > index) toRight.append(pane);
        }
        const auto addBatch = [this, &menu](const QString& label, const char* name,
                                          const QVector<QPointer<WorkspacePane>>& panes) {
            auto* action = quesail::ui::addIconAction(menu, Icon::Close, label, this, [this, panes] {
                closeWorkspacePanes(panes);
            });
            action->setObjectName(name);
            action->setEnabled(!panes.isEmpty());
        };
        addBatch("关闭其他标签页", "closeOtherWorkspaceTabs", others);
        addBatch("关闭右侧标签页", "closeRightWorkspaceTabs", toRight);
        addBatch("关闭全部未固定标签页", "closeAllWorkspaceTabs", all); if (auto* sc = quesail::ui::WorkspaceSplitController::forTabs(tabs_)) sc->appendTabContextMenuActions(menu, target, false);
        menu.exec(tabBar->mapToGlobal(point));
    });

    // 添加到工作区域
    split->addWidget(workspace);
    split->setSizes({260, 1120});
    aiWorkspaceSplitter_->addWidget(split);
    rootLayout->addWidget(aiWorkspaceSplitter_, 1);
    setCentralWidget(root);
    status_ = new quesail::ui::SingleLineStatusLabel("就绪");
    statusBar()->addWidget(status_, 1);
    appLock_ = quesail::ui::installMainWindowAppLock(this); quesail::ui::installDatabaseStorageMonitor(this);
    auto* connectionsStatus = new QWidget; connectionsStatus->setObjectName(QStringLiteral("statusConnections"));
    auto* connectionsLayout = new QHBoxLayout(connectionsStatus); connectionsLayout->setContentsMargins(0, 0, 0, 0); connectionsLayout->setSpacing(5);
    auto* connectionsIcon = new QLabel;
    quesail::ui::bindThemeRefresh(connectionsIcon, [connectionsIcon] {
        connectionsIcon->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Plug, false, QColor(quesail::activeThemeSpec().colors.textSecondary)).pixmap(QSize(15, 15)));
    });
    connectionsLayout->addWidget(connectionsIcon);
    connectionCount_ = new QLabel;
    connectionsLayout->addWidget(connectionCount_);
    statusBar()->addPermanentWidget(connectionsStatus);
    tasks_ = new quesail::BackgroundTasks(this, quesail::backgroundTaskStorePath(dataDirectory_));
    taskCenter_ = new quesail::ui::TaskCenter(*tasks_, *statusBar(), *this); registerTaskOriginRestorers();
    updatesController_ = quesail::ui::createMainWindowUpdatesController(this, statusBar(), [this] { return dirtyWorkspaceTabCount(); }, [this] { return tasks_ ? tasks_->activeCount() : 0; }, [this] { return saveWorkspace(); }, [this] { openDriverManager(); });
    statusBar()->setContentsMargins(6, 0, 6, 0);
    statusBar()->setSizeGripEnabled(false);
    connectionController_ = new ConnectionController(
        service_, store_, profiles_, quesail::localStorePath(dataDirectory_),
        {[this] { return navigation_->connectionGroups(); },
         [this] { return workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty() || !pendingEditAfterClose_.isEmpty(); },
         [this](const QString &id) { return confirmConnectionTabClosure(id); },
         [this](quesail::DatabaseKind driver, std::function<void(QString)> resume, bool autoDownload) { openDriverManager(driver, std::move(resume), -1, autoDownload); },
         [this] { auto *pc = ProjectScopeController::findOn(this); return pc ? pc->projects() : QVector<quesail::ConnectionProject>{}; },
         [this] { return ProjectScopeController::activeProjectIdFor(this); }},
        this);
    connectionController_->setSshDefaults(preferences_.sshDefaults); connectionController_->attachMetadataController(*metadata_); service_.setIdleSessionTimeoutMinutes(preferences_.idleSessionTimeoutMinutes); navigation_->setManuallyDisconnectedChecker([this](const QString &id) { return metadata_ && metadata_->isManuallyDisconnected(id); });
    connect(connectionController_, &ConnectionController::connectionSaved, this, &MainWindow::handleConnectionSaved);
    connect(connectionController_, &ConnectionController::credentialsPersisted, this, [this](const QString &) { lastConnectionsDigest_ = connectionsDigest(dataDirectory_); syncConnections(); });
    connect(connectionController_, &ConnectionController::connectionsImported, this,
            [this](QVector<quesail::ConnectionGroup> groups) {
                navigation_->setConnectionGroups(std::move(groups));
                const auto current = connection_->currentData();
                if (auto *pc = ProjectScopeController::findOn(this)) pc->populateConnectionCombo(connection_, current.toString(), true, false);
                else { const QSignalBlocker blocker(connection_); connection_->clear(); for (const auto& profile : std::as_const(profiles_)) if (!quesail::isNonDatabaseConnection(profile.driver)) connection_->addItem(profile.name, profile.id); connection_->setCurrentIndex(connection_->findData(current)); }
                syncConnections();
                lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
                navigation_->rebuild();
            });
    connect(connectionController_, &ConnectionController::statusChanged, status_, &QLabel::setText);
    editorSqlTools_ = std::make_unique<EditorSqlTools>(
        profiles_, *metadata_, preferences_, quesail::localStorePath(dataDirectory_));
    snippets_ = new QuerySnippetController(quesail::localStorePath(dataDirectory_),*navigation_,this);
    connect(navigation_, &NavigationPane::queryLibraryRefreshRequested, this, [this] {
        try {
            snippets_->reload();
        } catch (const std::exception &error) {
            showError("刷新查询库失败", QString::fromUtf8(error.what()));
        }
    });
    connect(snippets_,&QuerySnippetController::queryRequested,this,[this](const QString &sql,const QString &profile,const QString &db){newQuery(sql,profile,db);});
    connect(snippets_,&QuerySnippetController::errorOccurred,this,&MainWindow::showError);
    connect(snippets_, &QuerySnippetController::paneRequested, this, [this](QuerySnippetPane *pane) {
        if (tabs_->indexOf(pane) < 0) {
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [pane](const auto &profile) { return profile.id == pane->profileId; });
            if (profile != profiles_.cend() && quesail::isMySqlFamily(profile->driver))
                pane->sqlEditor()->setDatabaseContext(*profile, pane->database);
            pane->setSqlTools(*editorSqlTools_);
            addWorkspaceTab(pane, pane->tabTitle(), quesail::ui::objectIcon("querySnippet"));
            metadata_->updateContext(*pane);
            connect(pane, &QuerySnippetPane::formatRequested, this, &MainWindow::formatCurrent);
            connect(pane, &QuerySnippetPane::changed, this, [this, pane] {
                const auto index = tabs_->indexOf(pane);
                if (index >= 0) tabs_->setTabText(index, pane->tabTitle());
            });
        }
        tabs_->setCurrentWidget(pane);
        pane->focusEditor();
    });
    querySessions_ = new QuerySessionController(
        service_, *connectionController_, profiles_, *tabs_,
        {[this] { return workspaceCloseFlow_; },
         [this](QueryPane &pane) {
             const QPointer<QueryPane> guarded(&pane);
             if (pane.databaseContext->property("databaseSelectable").toBool() &&
                 !changeQueryContext(&pane, QueryContextPart::Database))
                 return false;
             return guarded &&
                    (!pane.schemaContext->property("schemaSelectable").toBool() ||
                     changeQueryContext(&pane, QueryContextPart::Schema));
         },
         [this](const quesail::ConnectionProfile &profile, const QueryPane &pane) {
             if (pane.hasActiveTransaction() || pane.sessionContextChanged)
                 return quesail::MetadataSnapshotPtr{};
             return metadata_->snapshot(profile, pane.database, pane.schema);
         },
         [path = quesail::localStorePath(dataDirectory_)](const QString &profile,const QString &database,const QString &sql) { return expandStoredQuerySnippets(path,profile,database,sql); },
         [this] { return activeScriptSearchRoots(); }, [this] { return preferences_.sqlParamSubstitution; }, [this](const QString &id) { return metadata_ && metadata_->isManuallyDisconnected(id); }},
        preferences_.querySafety, preferences_.queryStatementLimit,
        preferences_.allowExplicitColumnQueryEditing, this);
    connect(querySessions_, &QuerySessionController::activityChanged,
            this, &MainWindow::refreshWorkspaceActivity);
    connect(querySessions_, &QuerySessionController::operationFinished,
            this, &MainWindow::queryFinished);
    connect(querySessions_, &QuerySessionController::operationFinished, this, [this] {
        auto *pane = currentPane();
        if (!pane || !pane->model || !pane->dataSource().has_value())
            return;
        const auto &ds = *pane->dataSource();
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [pane](const auto &p) {
            return p.id == pane->profileId;
        });
        if (profile == profiles_.cend())
            return;
        const auto snap = metadata_->snapshot(*profile, ds.database, ds.schema);
        if (!snap)
            return;
        const auto obj = std::find_if(snap->objects.cbegin(), snap->objects.cend(), [&ds](const auto &candidate) {
            return candidate.name.compare(ds.object, Qt::CaseInsensitive) == 0 &&
                   (candidate.kind == QLatin1String("table") || candidate.kind == QLatin1String("view") ||
                    candidate.kind == QLatin1String("materializedView"));
        });
        if (obj == snap->objects.cend())
            return;
        QHash<QString, QString> commentMap;
        for (const auto &col : obj->columns) {
            const QString trimmed = col.comments.trimmed();
            if (!trimmed.isEmpty())
                commentMap.insert(col.name.toLower(), trimmed);
        }
        if (commentMap.isEmpty())
            return;
        const auto &resultCols = pane->model->result().columns;
        QStringList comments;
        comments.reserve(resultCols.size());
        bool any = false;
        for (const auto &colName : resultCols) {
            const QString c = commentMap.value(colName.toLower());
            any = any || !c.isEmpty();
            comments.append(c);
        }
        if (any)
            pane->model->setColumnComments(std::move(comments));
    });
    connect(querySessions_, &QuerySessionController::statusChanged, status_, &QLabel::setText);
    connect(querySessions_, &QuerySessionController::errorOccurred, this, &MainWindow::showError);
    connect(querySessions_, &QuerySessionController::queryErrorOccurred, this, &MainWindow::showErrorWithJumps);
    connect(querySessions_, &QuerySessionController::serverInfoReceived, this, &MainWindow::updateServerInfo);
    connect(querySessions_, &QuerySessionController::catalogChanged, navigation_,
            &NavigationPane::queueRefresh);
    connect(querySessions_, &QuerySessionController::queryExecuted, this,
            [this](const quesail::QueryHistoryEntry &entry) {
                if (!preferences_.recordQueryHistory)
                    return;
                const auto dbPath = quesail::queryHistoryPath(dataDirectory_);
                QPointer<MainWindow> guarded(this);
                auto *worker = QThread::create([dbPath, entry, guarded] {
                    try {
                        quesail::QueryHistoryStore store(dbPath);
                        store.record(entry);
                    } catch (...) {
                    }
                    if (guarded) {
                        QMetaObject::invokeMethod(guarded, [guarded] {
                            if (!guarded)
                                return;
                            for (int i = 0; i < guarded->tabs_->count(); ++i)
                                if (auto *pane = qobject_cast<QueryHistoryPane *>(guarded->tabs_->widget(i)))
                                    pane->reload();
                        }, Qt::QueuedConnection);
                    }
                });
                connect(worker, &QThread::finished, worker, &QObject::deleteLater);
                worker->start();
            });
    mark("window_widgets_and_theme");

    auto *projectCtrl = ProjectScopeController::install({this, dataDirectory_, &store_, &profiles_, [this] { return navigation_->connectionGroups(); }, [this](QVector<quesail::ConnectionGroup> g) { navigation_->setConnectionGroups(std::move(g)); }, [this] { return preferences_.switchProjectSessions; }, [this] { return preferences_.disconnectPrivateConnectionsOnProjectSwitch; }, [this](const QString &pid) { for (const auto &p : std::as_const(profiles_)) if ((pid.isEmpty() || (p.scope == quesail::ConnectionScope::Project && p.projectId == pid)) && querySessions_ && querySessions_->hasActiveTransaction(p.id)) return true; return false; }, [this](const QString &pid) { if (primaryInstance_) try { WorkspaceSessionStore(dataDirectory_).save(*this, *tabs_, !navigation_->isHidden(), false, navigation_->captureNavigationState(), false, pid); } catch (...) {} }, [this] { tabs_->setRestoring(true); const auto g = qScopeGuard([this] { tabs_->setRestoring(false); }); while (tabs_->count() > 0) { if (auto *w = tabs_->widget(0)) { if (auto *wp = dynamic_cast<WorkspacePane *>(w)) disposeWorkspacePane(wp); else { tabs_->removeTab(0); w->deleteLater(); } } } }, [this](const QString &) { restoreSession(); }, [this](const QString &pid) { for (const auto &p : std::as_const(profiles_)) if (p.scope == quesail::ConnectionScope::Project && p.projectId == pid) service_.disconnectProfile(p.id); }, [this](const QStringList &ids) { for (const auto &id : ids) eraseConnection(id); }, [this] { if (auto *pc = ProjectScopeController::findOn(this)) { NavigationProjectAccess::setProjectsAndActive(*navigation_, pc->projects(), pc->activeProjectId()); pc->populateConnectionCombo(connection_, connection_->currentData().toString(), true, false); } syncConnections(); navigation_->rebuild(); }, [this](const QString &m) { status_->setText(m); }, [this](const QString &t, const QString &d) { showError(t, d); }});
    // 加载之前的工作空间
    try {
        auto workspace = store_.loadWorkspace();
        profiles_ = workspace.connections;
        navigation_->setConnectionGroups(std::move(workspace.groups));
        projectCtrl->initializeFromWorkspace(workspace);
        NavigationProjectAccess::setProjectsAndActive(*navigation_, projectCtrl->projects(), projectCtrl->activeProjectId());
        NavigationProjectAccess::setCallbacks(*navigation_, {[projectCtrl](const QString &pid) { projectCtrl->switchToProject(pid); }, [projectCtrl] { projectCtrl->quickCreateProject(); }, [projectCtrl] { projectCtrl->openProjectManager(); }, [projectCtrl](const QStringList &ids, quesail::ConnectionScope sc, const QString &pid, bool copy, bool prompt) { projectCtrl->transferConnectionsToScope(ids, sc, pid, copy, prompt); }, [projectCtrl](const QString &pid) { projectCtrl->openProjectInNewWindow(pid); }, [this](const QString &m) { status_->setText(m); }});
        bool migrated = false;
        for (auto &p : profiles_) if (p.credentialSource == quesail::CredentialSource::LocalDocker) { p.credentialSource = quesail::CredentialSource::Prompt; p.credentialContainer.clear(); p.credentialVariable.clear(); migrated = true; }
        for (auto &p : profiles_) migrated = quesail::useSessionCredentialsOnly(p) || migrated;
        if (migrated) store_.saveWorkspace({profiles_, navigation_->connectionGroups(), projectCtrl->projects(), projectCtrl->activeProjectId(), true});
        lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
    } catch (const std::exception &e) { status_->setText(QString::fromUtf8(e.what())); }

    mark("profiles_and_groups");
    try {
        auto bytes = quesail::localDocument(
            quesail::localStorePath(dataDirectory_), "table-views",
            QDir(dataDirectory_).filePath("table-settings.json"));
        if (bytes) {
            auto doc = QJsonDocument::fromJson(*bytes);
            if (!doc.isObject())
                throw std::runtime_error("表视图设置格式无效");
            tableSettings_ = doc.object();
        }
    } catch (const std::exception &e) {
        tableSettingsWritable_ = false;
        status_->setText(QString::fromUtf8(e.what()));
    }
    mark("table_view_settings");
    if (auto *pc = ProjectScopeController::findOn(this)) pc->populateConnectionCombo(connection_, {}, true, false);
    else { for (const auto &p : profiles_) if (!quesail::isNonDatabaseConnection(p.driver)) connection_->addItem(p.name, p.id); }
    connect(navigation_, &NavigationPane::selectionChanged, this,
            &MainWindow::updateNodeActions);
    connect(navigation_, &NavigationPane::sshRequested, this, &MainWindow::openSshWorkspace);
    connect(navigation_, &NavigationPane::infraNodeRequested, this, &MainWindow::openInfraNode);
    connect(navigation_, &NavigationPane::treeRebuilt, this,
            &MainWindow::refreshConnectionStates);
    connect(navigation_, &NavigationPane::connectionLayoutSaved, this, [this] {
        lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
    });
    connect(navigation_, &NavigationPane::connectionRenamed, this,
            [this](const QString &id, const QString &name) {
                const auto index = connection_->findData(id);
                if (index >= 0)
                    connection_->setItemText(index, name);
                syncConnections();
            });
    connect(navigation_, &NavigationPane::objectsRequested, this,
            [this](QTreeWidgetItem *item) { openObjects(item); });
    connect(navigation_, &NavigationPane::previewRequested, this,
            [this](QTreeWidgetItem *item) { openObject(item, false); });
    connect(navigation_, &NavigationPane::tableChildRequested, this,
            [this](QTreeWidgetItem *item) {
                const auto id = item->data(0, Qt::UserRole).toString();
                const auto node = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&](const auto &entry) { return entry.id == id; });
                if (profile == profiles_.cend()) return;
                const bool duckDbChild = profile->driver == quesail::DatabaseKind::DuckDb &&
                    (node.kind == "column" || node.kind == "index");
                const bool designerChild = (quesail::usesGaussJdbc(profile->driver) ||
                    profile->driver == quesail::DatabaseKind::Firebird || quesail::isDistributedPostgres(profile->driver)) &&
                    QStringList{"column","index","primaryKey","foreignKey","check"}.contains(node.kind);
                if (duckDbChild || designerChild) {
                    editTableChild(item);
                } else if (quesail::usesExtendedCatalog(profile->driver) ||
                           quesail::usesGaussJdbc(profile->driver) ||
                           quesail::isMongoFamily(profile->driver)) {
                    if (node.kind != "column") openObject(item, true);
                } else {
                    editTableChild(item);
                }
            });
    connect(navigation_, &NavigationPane::sourceRequested, this,
            [this](QTreeWidgetItem *item) { openObject(item, true); });
    connect(navigation_, &NavigationPane::populateContextMenu, this,
            &MainWindow::populateNavigationMenu);
    connect(navigation_, &NavigationPane::populateBatchContextMenu, this,
            &MainWindow::populateBatchObjectMenu);
    connect(navigation_, &NavigationPane::catalogActivityChanged, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(navigation_, &NavigationPane::catalogLoaded, this,
            &MainWindow::handleNavigationCatalog);
    connect(navigation_, &NavigationPane::databaseOpened, this,
            &MainWindow::openQueryForOpenedNamespace);
    connect(navigation_, &NavigationPane::serverInfoReceived, this,
            &MainWindow::updateServerInfo);
    connect(navigation_, &NavigationPane::statusChanged, status_,
            &QLabel::setText);
    connect(navigation_, &NavigationPane::errorOccurred, this,
            &MainWindow::showError);
    connect(navigation_, &NavigationPane::missingDriverDetected, this,
            [this](const QString &profileId, quesail::DatabaseKind driver,
                   bool managedDownload, const QString &message) {
                quesail::ui::MessageDialog prompt(
                    QMessageBox::Question,
                    quesail::trText(QStringLiteral("缺少数据库驱动或运行时")),
                    message,
                    QMessageBox::NoButton,
                    this);
                auto *goBtn = prompt.addButton(
                    managedDownload
                        ? quesail::trText(QStringLiteral("前往下载并安装"))
                        : quesail::trText(QStringLiteral("前往驱动管理")),
                    QMessageBox::AcceptRole);
                prompt.addButton(quesail::trText(QStringLiteral("取消")), QMessageBox::RejectRole);
                prompt.setDefaultButton(goBtn);
                prompt.exec();
                if (prompt.clickedButton() != goBtn) return;

                openDriverManager(
                    driver,
                    [this, profileId](QString jar) {
                        auto it = std::find_if(profiles_.begin(), profiles_.end(),
                            [&](const auto &entry) { return entry.id == profileId; });
                        if (it == profiles_.end()) return;
                        if (!jar.isEmpty() && it->jdbcDriverJar != jar) {
                            it->jdbcDriverJar = jar;
                            saveProfileMetadataAsync(store_, profileId, [jar](quesail::ConnectionProfile &entry) { if (entry.jdbcDriverJar == jar) return false; entry.jdbcDriverJar = jar; return true; }, this, [this](const QString &err) {
                                if (!err.isEmpty()) showError(quesail::trText(QStringLiteral("无法保存连接配置")), err);
                                else lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
                            });
                        }
                        if (quesail::checkMissingDriverForConnection(*it).reason ==
                            quesail::MissingDriverReason::None) {
                            if (auto *item = navigation_->connectionItem(profileId))
                                navigation_->openConnection(item);
                        }
                    },
                    -1,
                    managedDownload);
            });
    connect(
        &service_, &quesail::QueryService::catalogCompleted, this,
        [this](const QString &request, const quesail::CatalogResult &result) {
            if (queryCatalogRequests_.contains(request)) {
                refreshWorkspaceActivity();
                handleQueryCatalog(request, result);
            }
        });
    navigation_->rebuild();
    mark("connection_tree");
    using QuickEntryBar = quesail::ui::QuickEntryBar;
    connect(quickEntries_, &QuickEntryBar::newConnectionRequested, this, &MainWindow::addConnection);
    connect(navigation_, &NavigationPane::newLocalDatabaseRequested, this, &MainWindow::addLocalDatabase); installNavigationConnectionCloseWiring(); installTableCopyWiring();
    connect(quickEntries_, &QuickEntryBar::newQueryRequested, this,
            [this] { newQuery(); });
    connect(quickEntries_, &QuickEntryBar::browseFolderRequested, navigation_,
            &NavigationPane::navigateFolder);
    connect(quickEntries_, &QuickEntryBar::serverObjectsRequested, this,
            &MainWindow::browseServerObjects);
    connect(quickEntries_, &QuickEntryBar::queryLibraryRequested, this,
            [this] { openQueryLibrary(); });
    connect(navigation_, &NavigationPane::queryLibraryRequested, this, &MainWindow::openQueryLibrary);
    connect(navigation_, &NavigationPane::queryLibraryFileRequested, this, &MainWindow::openQueryLibraryFile);
    connect(quickEntries_, &QuickEntryBar::backupRequested, this,
            &MainWindow::showQuickBackup);
    connect(quickEntries_, &QuickEntryBar::automationRequested, this,
            &MainWindow::showQuickAutomation);
    connect(quickEntries_, &QuickEntryBar::dataGeneratorRequested, this,
            [this] { openDataGenerator(); });
    connect(quickEntries_, &QuickEntryBar::aiRequested, this, &MainWindow::toggleAiAssistant);
    connect(quickEntries_, &QuickEntryBar::biRequested, this,
            &MainWindow::showQuickBi);
    connect(navigation_, &NavigationPane::serverAccountsRequested, this, [this](const QString& id) { openServerAccounts(id); });
    connect(navigation_, &NavigationPane::scheduledJobsRequested, this, [this](const QString& id) { openScheduledJobs(id, {}, true); });
    connect(navigation_, &NavigationPane::tablespaceRequested, this, [this](const QString& id, const quesail::CatalogNode& node) { openTablespacePane(id, node); });
    connect(navigation_, &NavigationPane::eventRequested, this, [this](const QString& id, const quesail::CatalogNode& node) { openMysqlEventList(id, node, true); });
    connect(removeConnectionButton_, &QToolButton::clicked, this,
            &MainWindow::removeConnection);
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        navigation_->cancelFolderNavigation();
        QWidget *currentWidget = tabs_->currentWidget();
        if (auto *pane =
                dynamic_cast<WorkspacePane *>(currentWidget)) {
            const QSignalBlocker blocker(connection_);
            connection_->setCurrentIndex(
                connection_->findData(pane->profileId));
        }
        syncActiveTabAppearance(currentWidget);
        updateWorkspaceActions();
    });
    connect(tabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (tabs_->isPinned(index))
            return;
        QPointer<WorkspacePane> pane =
            dynamic_cast<WorkspacePane *>(tabs_->widget(index));
        QTimer::singleShot(0, this, [this, pane] {
            if (pane)
                requestCloseWorkspaceTab(pane);
        });
    });
    connect(this, &MainWindow::queryFinished, this, [this] {
        if (!pendingCloseTabs_.isEmpty())
            QTimer::singleShot(0, this,
                               &MainWindow::finishPendingWorkspaceClose);
    });
    connect(&service_, &quesail::QueryService::sessionCountChanged, this,
            [this](int count) {
                connectionCount_->setText(quesail::trText(QString("%1 个连接 · %2 个会话"))
                                              .arg(profiles_.size())
                                              .arg(count));
            });
    connect(&service_, &quesail::QueryService::connectionStatesChanged, this, [this] {
                quesail::ui::ScopeCatalogService::instance().syncConnectedProfiles(profiles_, [this](const QString &id) { return service_.isConnected(id); });
                refreshConnectionStates();
                refreshWorkspaceActivity();
                startPendingNamespaceDrop();
                if (!closingConnectionStatusId_.isEmpty() &&
                    !service_.isConnected(closingConnectionStatusId_)) {
                    closingConnectionStatusId_.clear();
                    if (status_->text() == quesail::trText(QStringLiteral("正在断开会话…")))
                        status_->setText(quesail::trText(QStringLiteral("会话已断开")));
                }
            });
    connect(&service_, &quesail::QueryService::namespaceOptionsCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(&service_, &quesail::QueryService::namespaceCompleted, this,
            [this](const QString &id, const quesail::NamespaceResult &result) {
                refreshWorkspaceActivity();
                if (!namespaceDeletion_ || namespaceDeletion_->request != id)
                    return;
                const auto operation = std::move(*namespaceDeletion_);
                namespaceDeletion_.reset();
                refreshWorkspaceActivity();
                if (operation.dialog) operation.dialog->finish(result);
                if (result.applied) {
                    navigation_->queueRefresh(operation.profile.id);
                    status_->setText(quesail::trText(QString("已删除 %1")).arg(operation.name));
                } else if (result.partial && operation.profile.driver == quesail::DatabaseKind::Firebird) {
                    navigation_->queueRefresh(operation.profile.id);
                    status_->setText("请核对 Firebird 文件状态");
                    if (!operation.dialog) showError("Firebird 删除时遇到文件错误", result.error);
                } else if (result.cancelled)
                    status_->setText("删除已停止，请刷新目录核对结果");
                else {
                    status_->setText("删除失败");
                    if (!operation.dialog) showError("删除数据库对象失败", result.error);
                }
            });
    connect(&service_, &quesail::QueryService::objectDetailsCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(&service_, &quesail::QueryService::objectChangeCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(&service_, &quesail::QueryService::tableTaskCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    navigation_->setSilentCredentialLoader([this](quesail::ConnectionProfile &profile) {
        return connectionController_->prepareSilentCredentials(profile);
    });
    const QStringList startupIds = ProjectScopeController::findOn(this) ? ProjectScopeController::findOn(this)->startupAutoConnectIds(autoConnectOnStartup_) : QStringList{};
    if (!startupIds.isEmpty())
        navigation_->startStartupAutoConnect(startupIds);
    setupMenus();
    setupRightScriptRepoAndUtilityBar(findChild<QSplitter *>(QStringLiteral("workspaceSplitter")));
    updateWorkspaceActions();
    connect(
        &service_, &quesail::QueryService::sourceDesignCompleted, this,
        [this](const QString &id, const quesail::SourceDesignResult &result) {
            auto *pane = sourcePane_.data();
            if (!pane || pane->requestId != id) {
                refreshWorkspaceActivity();
                return;
            }
            const bool saved = pane->saving;
            pane->loading = pane->saving = false;
            sourcePane_.clear();
            refreshWorkspaceActivity();
            if (!result.error.isEmpty() || result.cancelled) {
                pane->setPendingDebugAfterSave(false);
                // New packages are submitted as CREATE. Retrying cannot replace
                // an object even when the first outcome was uncertain.
                pane->needsReload |= result.partial &&
                    (pane->baseline.exists || !quesail::isPackageObject(pane->node.kind));
                if(saved && result.partial && !pane->baseline.exists)
                    pane->markPackageCreationUncertain();
                auto message =
                    result.cancelled ? quesail::trText(QStringLiteral("定义操作已停止")) : quesail::ui::translateErrorText(result.error);
                if (result.rolledBack)
                    message += quesail::trText(QStringLiteral("\n本次修改已回滚。"));
                if (result.restored)
                    message += quesail::trText(pane->node.kind=="trigger"?QStringLiteral("\n原触发器定义及执行顺序已恢复。"):QStringLiteral("\n原例程及授权已恢复。"));
                if (result.partial)
                    message += quesail::trText(QStringLiteral("\n对象可能已改变，请重新读取核对后再操作。"));
                if (!result.warning.isEmpty())
                    message += "\n" + quesail::ui::translateErrorText(result.warning);
                pane->message->setText(message);
                pane->setBusy(false);
                if (!result.compileErrors.isEmpty())
                    pane->showCompileErrors(result.compileErrors);
                if (saved && !result.cancelled)
                    showError("对象操作失败", message);
                else
                    status_->setText(result.cancelled
                                         ? "定义操作已停止"
                                         : "读取定义失败，可在标签内重试");
            } else if (result.deleted) {
                auto index = tabs_->indexOf(pane);
                if (index >= 0)
                    tabs_->removeTab(index);
                pane->deleteLater();
                status_->setText("对象已删除");
            } else {
                pane->acceptDefinition(result.definition); if (metadata_) metadata_->updateContext(*pane);
                if (auto *split = dynamic_cast<PackageSplitPane *>(sourceWorkspace(pane));
                    split && pane == split->spec && saved && result.applied && !split->body->baseline.exists) {
                    const auto synced = result.definition.node.object;
                    split->body->node.object = split->body->node.name = synced;
                    split->body->baseline.node.object = split->body->baseline.node.name = synced;
                    {
                        const QSignalBlocker block(split->body->name);
                        split->body->name->setText(synced);
                    }
                    split->body->setPackageBodyNameEditable(false);
                }
                pane->needsReload = !result.refreshError.isEmpty();
                quesail::ui::setStatusLabelText(pane->message,
                    !result.refreshError.isEmpty()
                        ? quesail::trText(QStringLiteral("定义已提交，但刷新失败：%1")).arg(result.refreshError)
                    : !result.warning.isEmpty()
                        ? quesail::trText(QStringLiteral("定义已保存，操作提示：\n%1")).arg(result.warning)
                    : result.definition.creationContext.value("sourceFormat").toString().startsWith("iris-")
                        ? (saved ? quesail::trText(QStringLiteral("当前成员源码已保存，并已编译所属类。"))
                                 : quesail::trText(QStringLiteral("已读取当前类成员的源码体；参数与成员属性由所属类维护。")))
                    : saved ? quesail::trText(QStringLiteral("对象定义已保存"))
                            : quesail::trText(QStringLiteral("完整定义已读取")), saved && result.refreshError.isEmpty() && result.warning.isEmpty() ? quesail::ui::StatusTone::Success : (!result.refreshError.isEmpty() || !result.warning.isEmpty() ? quesail::ui::StatusTone::Warning : quesail::ui::StatusTone::Normal));
                if(!saved && pane->profile.driver==quesail::DatabaseKind::MariaDB &&
                   quesail::isPackageObject(pane->node.kind) && pane->node.kind!="packageBody")
                    pane->message->setText(quesail::trText(QStringLiteral("%1\nMariaDB 替换包头会删除包体。保存前会完整读取并保留包体草稿，保存包头后需要重新保存包体。")).arg(pane->message->text()));
                else if(!saved && quesail::isPackageObject(pane->node.kind) && pane->node.kind!="packageBody")
                    pane->message->setText(quesail::trText(QStringLiteral("%1\n保存包头前会完整备份包体；若服务器移除包体，将恢复为草稿以便重新创建。")).arg(pane->message->text()));
                if(!saved && pane->profile.driver==quesail::DatabaseKind::GBase8s && quesail::isPackageObject(pane->node.kind))
                    pane->message->setText(quesail::trText(QStringLiteral("%1\nGBase 8s 包 DDL 需要以所属用户连接，JDBC URL 需启用 DELIMIDENT=y。")).arg(pane->message->text()));
                if(result.definition.creationContext["wrapped"].toBool())
                    pane->message->setText(quesail::trText(QStringLiteral("%1\n这是 Oracle WRAPPED 编码定义，可复制或导出；修改逻辑时请使用原始未包装源码替换完整定义。")).arg(pane->message->text()));
                if(result.definition.creationContext["readOnlyDefinition"].toBool() && !result.definition.creationContext["readOnlyReason"].toString().isEmpty())pane->message->setText(result.definition.creationContext["readOnlyReason"].toString());
                if (!result.compileErrors.isEmpty())
                    pane->showCompileErrors(result.compileErrors);
                pane->setBusy(false);
                status_->setText(saved ? "对象已保存" : "定义已读取");
            }
            if(saved && (result.applied || result.partial) && !result.dependentDrafts.isEmpty())
                recoverPackageBodyDrafts(pane,result.dependentDrafts);
            if(saved && result.applied && quesail::isSourceRelation(result.definition.node.kind)) {
                for(int i=0;i<tabs_->count();++i)
                    if(auto* data=qobject_cast<DataPane*>(tabs_->widget(i));data && data->matchesTable(pane->profileId,result.definition.node))
                        data->invalidateTable();
            }
            if (saved && result.applied) {
                auto profileId = pane->profileId;
                auto node = result.definition.node;
                QTimer::singleShot(0, this, [this, profileId, node] {
                    if (node.kind=="view" || !service_.busy())
                        navigation_->refreshFolder(profileId, node,
                                                   quesail::isPackageObject(node.kind)?QString("packages"):node.kind + "s");
                });
            }
            if (tabs_->count() == 0)
                newQuery();
            emit queryFinished();
        });
    // A cancelled read can finish after its data tab has closed.
    connect(&service_, &quesail::QueryService::dataPageCompleted, this,
            &MainWindow::refreshWorkspaceActivity, Qt::QueuedConnection);
    auto *runShortcut = new QShortcut(QKeySequence("Ctrl+Return"), this);
    connect(runShortcut, &QShortcut::activated, this, &MainWindow::runCurrent);
    auto *runF5 = new QShortcut(QKeySequence(Qt::Key_F5), this);
    connect(runF5, &QShortcut::activated, this, &MainWindow::runCurrent);
    mark("menus_and_actions");
    if (primaryInstance_)
        restoreSession();
    mark("restore_workspace");
    if (!restoredSession_) {
        newQuery({}, connection_->currentData().toString(), {},
                 quesail::WorkspaceTabKind::Query, {}, true, false);
        mark("initial_query_tab");
    }
    if (!preferencesWarning.isEmpty())
        status_->setText(preferencesWarning);
    QTimer::singleShot(0, this, &MainWindow::loadQuickAutomation);
    auto *newShortcut = new QShortcut(QKeySequence::AddTab, this);
    connect(newShortcut, &QShortcut::activated, this, [this] { newQuery(); });
}
MainWindow::~MainWindow() {
    if (auto *indexer = findChild<quesail::ui::SemanticGraphWorkspaceIndexer *>(QStringLiteral("semanticGraphWorkspaceIndexer"))) indexer->detachGraph();
    if (aiAssistant_) aiAssistant_->setSemanticGraph(nullptr);
    quesail::sharedSshSessionPool().clear();
}

void MainWindow::paintEvent(QPaintEvent *event) {
    QMainWindow::paintEvent(event);
    if (auto *startup = std::exchange(startupTiming_, nullptr)) {
        // The queued callback follows the paint pass for the window and its children.
        QTimer::singleShot(0, this, [this, startup] { startup->mark("first_paint_processed"); startup->write(dataDirectory_); });
    }
}
QueryPane *MainWindow::currentPane() const {
    return dynamic_cast<QueryPane *>(tabs_->currentWidget());
}
int MainWindow::addWorkspaceTab(WorkspacePane *pane, const QString &title, const QIcon &icon) {
    for (auto *editor : pane->findChildren<SqlEditor *>()) {
        editor->setQuerySafetyPolicy(preferences_.querySafety);
        editor->applyPreferences(preferences_);
    }
    using Icon = quesail::ui::QuickActionIcon;
    using Kind = quesail::WorkspaceTabKind;
    const auto defaultIcon = [pane] {
        switch (pane->kind) {
        case Kind::Preview:
        case Kind::TableData: return Icon::Tables;
        case Kind::Definition: return Icon::Document;
        case Kind::CreateTable: return Icon::NewTable;
        case Kind::AlterTable: return Icon::EditTable;
        case Kind::ErModel: return Icon::Model;
        case Kind::DriverManager: return Icon::Plug;
        case Kind::Ssh: return Icon::Terminal;
        case Kind::RedisConsole: return Icon::Terminal;
        case Kind::RedisBrowser: return Icon::Key;
        case Kind::Query: return Icon::Query;
        }
        return Icon::Document;
    };
    const auto index = tabs_->insertWorkspace(pane, icon.isNull() ? quesail::ui::quickActionIcon(defaultIcon(), false) : icon,
                                     title);
    refreshSqlTextAppearances(*pane);
    return index;
}
int MainWindow::addTranslatedWorkspaceTab(WorkspacePane *pane, const QString &titleKey, const QIcon &icon) {
    if (pane)
        pane->setProperty("_qI18nTabKey", titleKey);
    return addWorkspaceTab(pane, quesail::trText(titleKey), icon);
}

void MainWindow::newQuery(const QString &sql, const QString &explicitProfile,
                          const QString &explicitDatabase,
                          quesail::WorkspaceTabKind kind,
                          const QString &explicitSchema, bool forceSqlEditor,
                          bool useSelectedConnection) {
    auto id = useSelectedConnection && explicitProfile.isEmpty() ? connection_->currentData().toString()
                                        : explicitProfile;
    QString database = explicitDatabase, schema = explicitSchema;
    if (useSelectedConnection && explicitProfile.isEmpty() && sql.isEmpty()) {
        auto *item = navigation_->currentItem();
        if (item && !item->data(0, Qt::UserRole).toString().isEmpty()) {
            id = item->data(0, Qt::UserRole).toString();
            for (auto *ancestor = item; ancestor;
                 ancestor = ancestor->parent()) {
                auto n = ancestor->data(0, Qt::UserRole + 2)
                             .value<quesail::CatalogNode>();
                if (database.isEmpty())
                    database = !n.database.isEmpty() ? n.database : (n.kind == QLatin1String("database") ? n.name : QString{});
                if (schema.isEmpty())
                    schema = !n.schema.isEmpty() ? n.schema : (n.kind == QLatin1String("schema") ? n.name : QString{});
            }
        } else if (auto *pane = currentPane()) {
            id = pane->profileId;
            database = pane->database;
            schema = pane->schema;
        }
    }
    if (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
        return p.id == id && p.driver == quesail::DatabaseKind::Ssh;
    })) {
        id = connection_->currentData().toString();
        database.clear();
        schema.clear();
    }
    if (!forceSqlEditor && kind == quesail::WorkspaceTabKind::Query && sql.isEmpty() && tryOpenDedicatedWorkbenchOnNewQuery(id, database)) return;
    auto *pane = new QueryPane(profiles_, kind);
    pane->setPiiMaskingConfig(*piiMaskingConfig_, preferences_.piiMaskingEnabled);
    applyGridPreferences(pane);
    pane->editor->setHoverDdlPreviewEnabled(preferences_.hoverDdlPreview);
    pane->editor->setEmacsKeybindingsEnabled(keymapProfile_.preset == quesail::KeymapPreset::Emacs);
    if (kind == quesail::WorkspaceTabKind::Query) {
        pane->editor->setProperty("aiSelectionAction", true);
        connect(pane->editor, &SqlEditor::aiSelectionRequested, this, [this] {
            openAiAssistant();
            aiAssistant_->includeEditorSelection();
        });
        pane->messages->hasAiError = [pane] { return pane->hasCurrentAiError(); };
        pane->messages->fixWithAi = [this, pane] {
            if (pane == currentPane() && pane->hasCurrentAiError()) {
                openAiAssistant();
                aiAssistant_->includeEditorSelection(true);
            }
        };
    }
    pane->setSqlTools(*editorSqlTools_);
    pane->limit->setCurrentIndex(
        pane->limit->findData(preferences_.queryRowLimit));
    pane->setResultsLayout(preferences_.resultsBeside);
    pane->setContinueOnError(preferences_.queryContinueOnError);
    pane->profileId = id;
    pane->database = database;
    if (auto *pc = ProjectScopeController::findOn(this)) pc->populateConnectionCombo(pane->connection, id, true, true);
    else pane->connection->setCurrentIndex(pane->connection->findData(id));
    pane->connection->setEnabled(kind == quesail::WorkspaceTabKind::Query);
    pane->schema = schema;
    configureQueryContext(pane);
    connect(pane, &QueryPane::namespaceListRequested, this,
            [this, pane](bool schemaList) { requestQueryCatalog(pane, schemaList); });
    connect(pane, &QueryPane::contextChangeRequested, this,
            [this, pane](QueryContextPart part) { changeQueryContext(pane, part); });

    querySessions_->bind(*pane);
    snippets_->bind(*pane);
    quesail::ui::bindChartViewBiWorkflow(
        this, pane->chartView, dataDirectory_,
        [pane](const quesail::ChartSpec &sp, const quesail::QueryResult &res) {
            const QString sel = pane->editor ? pane->editor->textCursor().selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n')).trimmed() : QString();
            const QString sql = !sel.isEmpty() ? sel : (pane->editor ? pane->editor->toPlainText().trimmed() : QString());
            return quesail::ui::PinToBiRequest{{}, pane->profileId, !pane->database.isEmpty() ? pane->database : pane->resultExportContext.database,
                !pane->schema.isEmpty() ? pane->schema : pane->resultExportContext.schema, sql, pane->property("queryBaseTitle").toString(), sp, res};
        },
        [this](const QString &id, bool open) {
            if (open) openBiDashboard();
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto *d = qobject_cast<BiDashboardPane *>(tabs_->widget(i))) { d->reloadFromDiskAndSelect(id); if (open) tabs_->setCurrentIndex(i); return; }
            if (!open) status_->setText(QStringLiteral("已固定到 BI 看板"));
        });
    connect(pane, &QueryPane::formatRequested, this, &MainWindow::formatCurrent);
    connect(pane, &QueryPane::exportRequested, this, &MainWindow::exportCurrent);
    connect(pane, &QueryPane::searchWorkbenchRequested, this, [this](const QString &targetId) {
        if (!targetId.isEmpty()) openSearchWorkbench(targetId);
    });
    connect(pane, &QueryPane::mongoWorkbenchRequested, this, [this](const QString &targetId, const QString &db) {
        if (!targetId.isEmpty()) openMongoWorkbench(targetId, {}, db);
    });
    connect(pane, &QueryPane::mqWorkbenchRequested, this, [this](const QString &targetId) {
        if (!targetId.isEmpty()) openMqWorkbench(targetId);
    });
    connect(pane, &QueryPane::graphWorkbenchRequested, this, [this](const QString &targetId, const QString &db) {
        if (!targetId.isEmpty()) openGraphWorkbench(targetId, db);
    });
    connect(pane, &QueryPane::olapTsWorkbenchRequested, this, [this](const QString &targetId, const QString &db) {
        if (!targetId.isEmpty()) openOlapTsWorkbench(targetId, {}, db);
    });
    connect(pane, &QueryPane::kvBrowserRequested, this, [this](const QString &targetId, const QString &prefix) { if (!targetId.isEmpty()) openKvBrowser(targetId, prefix); });
    { const auto profileIt = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &cand) { return cand.id == pane->profileId; }); pane->updateWorkbenchActions(profileIt == profiles_.cend() ? quesail::DatabaseKind::Unknown : profileIt->driver); }
    pane->editor->setLocateInNavigationEnabled(!pane->profileId.isEmpty());
    connect(pane->editor, &SqlEditor::locateInNavigationRequested, this, [this, pane](const quesail::CachedObjectName &t) { quesail::ui::openAndLocateObjectInNavigation(this, pane->profileId, t); });
    connect(pane->editor, &SqlEditor::objectNavigationRequested, this,
            [this, pane](const QString &navSchema, const QString &navObject, bool openDesign, const QString &kind) {
                quesail::ui::navigateFromSqlEditor(this, pane->profileId, pane->database, pane->schema, navSchema, navObject, openDesign, kind);
            });
    connect(pane->editor, &SqlEditor::objectImportRequested, this,
            [this, pane](const QString &navSchema, const QString &navObject) {
                if (pane->profileId.isEmpty() || navObject.trimmed().isEmpty())
                    return;
                quesail::CatalogNode node;
                node.kind = QStringLiteral("table");
                node.database = pane->database;
                node.schema = navSchema.isEmpty() ? pane->schema : navSchema;
                node.name = node.object = navObject.trimmed();
                openImportWizardFor(pane->profileId, node);
            });
    pane->editor->setWorkspaceDocumentProvider([this] { return collectWorkspaceSqlDocuments(); });
    if (!workspaceCoordinator_) workspaceCoordinator_ = new quesail::desktop::SqlWorkspaceCoordinator(this);
    workspaceCoordinator_->registerEditor(pane->editor, QStringLiteral("query://%1").arg(reinterpret_cast<quintptr>(pane->editor), 0, 16), quesail::sql::compiler::WorkspaceDocKind::QueryTab);
    connect(pane->editor, &SqlEditor::workspaceUsagesRequested, this, [this](const QString &objName, const QString &colName) { openWorkspaceUsagesDialog(objName, colName); });
    connect(pane,&QueryPane::editResultRecordRequested,this,[this,pane](const quesail::CatalogNode& node,const QString& operation) {
        const auto refresh=[guard=QPointer<QueryPane>(pane)] {
            if (guard) guard->invalidateResultEditing();
        };
        if (node.kind=="milvusRecord") openMilvusRecordEditor(pane->profileId,node,operation=="delete",refresh);
        else if (node.kind=="chromaRecord" || node.kind=="weaviateRecord" || node.kind=="qdrantRecord")
            openVectorRecordEditor(pane->profileId,node,operation,refresh);
        else if (node.kind=="zooNode") openZooKeeperEditor(pane->profileId,node,operation,refresh);
        else if (node.kind=="nacosConfig" || node.kind=="nacosNamespace") openNacosEditor(pane->profileId,node,operation,refresh);
        else openEtcdKeyEditor(pane->profileId,node,operation,refresh);
    });
    connect(pane,&QueryPane::openNacosHistoryVersionRequested,this,
        [this,pane](const quesail::CatalogNode& node,const QString& version) {
            const QJsonObject command{{"operation","historyVersion"},{"namespaceId",node.database},
                {"groupName",node.schema},{"dataId",node.object},{"historyId",version}};
            newQuery(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)),pane->profileId,node.database);
            runCurrent();
        });
    const auto openEditableResult = [this, pane](const quesail::QueryDataSource &source, bool focusGrid, QWidget *targetPage) {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto& p) { return p.id == pane->profileId; });
        if (profile == profiles_.cend() || profile->readOnly ||
            (!quesail::supportsDataEditing(profile->driver) && profile->driver != quesail::DatabaseKind::QuestDb &&
             profile->driver != quesail::DatabaseKind::Tdengine && profile->driver!=quesail::DatabaseKind::IoTDb && profile->driver!=quesail::DatabaseKind::CnosDb) ||
            service_.operationBusy())
            return;
        if (source.editableSnapshot) {
            if (!quesail::supportsCachedQueryEditing(profile->driver)) return;
            const auto resolve = [this, pane, id = profile->id, session = pane->sessionId,
                                  identity = quesail::agentProfileIdentity(*profile),
                                  node = source.editableSnapshot->table.node]() -> std::optional<quesail::ConnectionProfile> {
                const auto current = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&id](const auto& entry) { return entry.id == id; });
                if (current == profiles_.cend() || current->readOnly ||
                    quesail::agentProfileIdentity(*current) != identity || pane->sessionId != session)
                    return std::nullopt;
                auto authenticated = connectionController_->authenticatedProfile(id);
                if (!authenticated || authenticated->readOnly || pane->sessionId != session)
                    return std::nullopt;
                return quesail::scopeDatabase(std::move(*authenticated), node);
            };
            pane->editResultRows(service_, *profile, *source.editableSnapshot, resolve, focusGrid, targetPage);
            return;
        }
        quesail::CatalogNode node;
        node.kind = "table";
        node.database = source.database;
        node.schema = source.schema;
        node.name = node.object = source.object;
        createDataPane(*profile, node)->openSavedView({{"filterExpression", source.filter}});
    };
    connect(pane, &QueryPane::editSourceTableRequested, this,
            [openEditableResult](const quesail::QueryDataSource &source) { openEditableResult(source, true, nullptr); });
    connect(pane, &QueryPane::openSourceDataPaneRequested, this,
            [this, pane](const quesail::QueryDataSource &source) {
                const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&](const auto& p) { return p.id == pane->profileId; });
                if (profile == profiles_.cend() || service_.operationBusy())
                    return;
                quesail::CatalogNode node;
                node.kind = "table";
                node.database = source.database;
                node.schema = source.schema;
                node.name = node.object = source.object;
                createDataPane(*profile, node)->openSavedView({{"filterExpression", source.filter}});
            });
    connect(pane, &QueryPane::autoEditResultRequested, this,
            [openEditableResult](const quesail::QueryDataSource &source, QWidget *targetPage) { openEditableResult(source, false, targetPage); });
    connect(pane, &QueryPane::refreshResultPageRequested, this,
            [this, pane](QWidget *targetPage, const QString &sourceSql, const quesail::DataCommitResult &commitResult) {
                auto authenticated = connectionController_->authenticatedProfile(pane->profileId);
                if (!authenticated || authenticated->readOnly || sourceSql.trimmed().isEmpty()) {
                    pane->finishResultPageRefresh(targetPage, std::nullopt, std::nullopt, commitResult);
                    return;
                }
                quesail::ConnectionProfile target = *authenticated;
                if (target.driver != quesail::DatabaseKind::Kyuubi &&
                    target.driver != quesail::DatabaseKind::BigQuery &&
                    !pane->database.isEmpty() && !quesail::isFileDatabase(target.driver) &&
                    !quesail::usesOracleSql(target.driver)) {
                    target.database = pane->database;
                } else if (target.driver == quesail::DatabaseKind::BigQuery && !pane->database.isEmpty()) {
                    target.database = pane->database;
                }
                const QString schemaName = pane->schema;
                quesail::QueryLimits limits;
                if (pane->limit)
                    limits.maxRows = pane->limit->currentData().toInt();
                const quint64 generation = pane->resultPageGeneration(targetPage);
                const bool allowExplicitColumns = preferences_.allowExplicitColumnQueryEditing;
                QPointer<QueryPane> paneGuard(pane);
                QPointer<QWidget> pageGuard(targetPage);
                struct RefreshedPageData {
                    quesail::QueryResult result;
                    std::optional<quesail::QueryDataSource> source;
                };
                runDatabaseJob(pane,
                    [target = std::move(target), schemaName, sourceSql, limits, allowExplicitColumns]() -> RefreshedPageData {
                        const auto cancel = quesail::cancellation();
                        auto db = quesail::connectDatabase(target);
                        if (!schemaName.isEmpty())
                            quesail::applyQuerySchema(*db, target, schemaName, cancel);
                        RefreshedPageData payload;
                        payload.result = db->execute(sourceSql, limits, cancel);
                        if (payload.result.error.isEmpty() && !payload.result.cancelled && !payload.result.columns.isEmpty()) {
                            auto sourceProfile = target;
                            if (target.driver == quesail::DatabaseKind::BigQuery && !schemaName.isEmpty())
                                sourceProfile.database = target.database.section('.', 0, 0) + QLatin1Char('.') + schemaName;
                            payload.source = quesail::queryDataSource(*db, sourceProfile, sourceSql, cancel, &payload.result,
                                                                      allowExplicitColumns);
                            if (payload.source)
                                payload.source->sourceSql = sourceSql;
                        }
                        return payload;
                    },
                    [paneGuard, pageGuard, generation, commitResult](std::optional<RefreshedPageData> payload, const QString &error) {
                        if (!paneGuard || !pageGuard || paneGuard->resultPageGeneration(pageGuard) != generation)
                            return;
                        if (payload) {
                            paneGuard->finishResultPageRefresh(pageGuard, std::move(payload->result),
                                                               std::move(payload->source), commitResult, error);
                        } else {
                            paneGuard->finishResultPageRefresh(pageGuard, std::nullopt, std::nullopt, commitResult, error);
                        }
                    });
            });
    connect(pane, &QueryPane::resultEditActivityChanged, this, &MainWindow::refreshWorkspaceActivity);
    auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
    pane->editor->setPlainText(sql);
    const auto namespaceName =
        profile != profiles_.end() ? quesail::queryTabNamespaceName(*profile, database, pane->schema)
                                   : (!pane->schema.isEmpty() && !database.isEmpty() ? database + QStringLiteral(".") + pane->schema : (!pane->schema.isEmpty() ? pane->schema : database));
    const int autoQueryTabIndex = namespaceName.isEmpty() ? (tabs_->count() + 1) : 0;
    auto label = namespaceName.isEmpty() ? quesail::trText(QString("查询 %1")).arg(autoQueryTabIndex)
                                        : namespaceName + QStringLiteral(" · ") + quesail::trText(QStringLiteral("查询"));
    if (profile != profiles_.end() && quesail::isRedisFamily(profile->driver)) {
        const auto selected = database.isEmpty() ? profile->database : database;
        label = quesail::trText(QString("db%1 · 查询")).arg(selected.isEmpty() ? QStringLiteral("0") : selected);
    }
    auto index = addWorkspaceTab(pane, label);
    pane->setProperty("queryBaseTitle", label);
    if (autoQueryTabIndex > 0)
        pane->setProperty("_autoQueryTabIndex", autoQueryTabIndex);
    connect(pane, &QueryPane::openSqlRequested, this, &MainWindow::openSqlFile);
    connect(pane, &QueryPane::scriptLoaded, this, [this, pane] {
        if (metadata_)
            metadata_->updateContext(*pane);
    });
    connect(pane, &QueryPane::statusRequested, status_, &QLabel::setText);
    connect(pane, &QueryPane::errorRequested, this, &MainWindow::showError);
    connect(pane, &QueryPane::documentChanged, this, [this, pane] {
        auto index = tabs_->indexOf(pane);
        if (index < 0)
            return;
        const QString customTitle = pane->property("workspaceCustomTitle").toString().trimmed();
        auto title = !customTitle.isEmpty()
                         ? customTitle
                         : (pane->script.path.isEmpty()
                                ? pane->property("queryBaseTitle").toString()
                                : QFileInfo(pane->script.path).fileName());
        const QString nextTabText = title + (pane->dirty() ? " *" : "");
        if (tabs_->tabText(index) != nextTabText)
            tabs_->setTabText(index, nextTabText);
        if (!pane->script.path.isEmpty() && tabs_->tabToolTip(index) != pane->script.path)
            tabs_->setTabToolTip(index, pane->script.path);
    });
    tabs_->setCurrentIndex(index);
    pane->editor->setFocus();
    refreshWorkspaceActivity();
    connect(pane, &QueryPane::saveInLibraryRequested, this,
            [this, pane] { saveQueryInLibrary(pane); });
}
void MainWindow::refreshWorkspaceActivity() {
    navigation_->scheduleRefresh();
    const WorkspacePane::Activity activity{service_.busy(), service_.operationBusy()};
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i)))
            pane->updateWorkspaceActivity(activity);
    updateNodeActions();
    updateWorkspaceActions();
}
void MainWindow::analyzeCurrent() {
    if (auto *pane = currentPane())
        querySessions_->analyzeEditor(*pane);
}

void MainWindow::runCurrent() {
    if (auto *pane = currentPane())
        querySessions_->runEditor(*pane);
    else if (auto *console = dynamic_cast<RedisConsolePane *>(tabs_->currentWidget()))
        console->runCommand();
    else if (auto *dataPane = dynamic_cast<DataPane *>(tabs_->currentWidget()))
        dataPane->requestRefresh();
    else if (auto *redisPane = dynamic_cast<RedisBrowserPane *>(tabs_->currentWidget()))
        redisPane->startScan();
    else if (auto *objectsPane = dynamic_cast<ObjectsPane *>(tabs_->currentWidget()))
        objectsPane->requestRefresh();
}

void MainWindow::refreshConnectionStates() {
    const auto opened = navigation_->refreshConnectionStates(
        namespaceDeletion_ ? namespaceDeletion_->profile.id : QString{});
    connectionCount_->setText(quesail::trText(QString("%1 个连接 · %2 活跃 · %3 个会话"))
                                  .arg(profiles_.size())
                                  .arg(opened)
                                  .arg(service_.sessionCount()));
    updateNodeActions();
}

void MainWindow::closeConnection(QTreeWidgetItem *item) {
    if (!item || navigation_->dialogOpen() ||
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    bool ssh = false;
    for (auto *pane : sshPanes()) {
        if (pane->profileId == id) {
            pane->disconnectSession();
            ssh = true;
        }
    }
    if (ssh) return;
    if (service_.busy()) return;
    const QPersistentModelIndex index(navigation_->indexFor(item));
    navigation_->setDialogOpen(true);
    const auto dialogClosed =
        qScopeGuard([this] { navigation_->setDialogOpen(false); });
    if (service_.isConnected(id) &&
        quesail::ui::MessageDialog::question(this, quesail::trText(QStringLiteral("断开会话")),
                              quesail::trText(QStringLiteral("断开此连接的所有活跃会话？未提交的 SQL 事务会回滚，查询文本、目录缓存和本地编辑草稿会保留。")),
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    if (!index.isValid())
        return;
    if (service_.busy()) {
        status_->setText(quesail::trText(QStringLiteral("当前有数据库操作正在执行，请稍后断开会话")));
        return;
    }
    for (int tab = 0; tab < tabs_->count(); ++tab)
        if (auto* data = dynamic_cast<DataPane*>(tabs_->widget(tab)); data && data->profileId == id)
            data->stopAutomaticRefresh();
    const bool wasConnected = service_.isConnected(id); querySessions_->disconnectProfile(id); if (metadata_) metadata_->markManuallyDisconnected(id);
    navigation_->collapseConnectionKeepingCache(navigation_->itemFor(index)); refreshConnectionStates();
    refreshObjectsPanes();
    navigation_->focusTree();
    closingConnectionStatusId_ = wasConnected ? id : QString{};
    status_->setText(quesail::trText(wasConnected ? QStringLiteral("正在断开会话…") : QStringLiteral("会话已断开")));
    refreshWorkspaceActivity();
}

QVector<WorkspaceSqlDocument> MainWindow::collectWorkspaceSqlDocuments() const {
    QVector<WorkspaceSqlDocument> docs;
    if (!tabs_)
        return docs;
    for (int i = 0; i < tabs_->count(); ++i) {
        QWidget *w = tabs_->widget(i);
        if (auto *qp = dynamic_cast<QueryPane *>(w); qp && qp->editor) {
            const auto [dialect, lang] = qp->editor->sqlCompilerContext();
            WorkspaceSqlDocument doc;
            doc.uri = !qp->script.path.isEmpty()
                ? qp->script.path
                : QStringLiteral("tab://query/%1").arg(i);
            doc.title = tabs_->tabText(i);
            doc.kind = quesail::sql::compiler::WorkspaceDocKind::QueryTab;
            doc.dialect = dialect;
            doc.language = lang;
            doc.sql = qp->editor->textSnapshot();
            doc.editor = qp->editor;
            docs.push_back(std::move(doc));
        } else if (auto *sp = dynamic_cast<SourcePane *>(w); sp && sp->editor) {
            const auto [dialect, lang] = sp->editor->sqlCompilerContext();
            WorkspaceSqlDocument doc;
            doc.uri = QStringLiteral("db://%1/%2/%3")
                .arg(sp->profileId, sp->node.schema, sp->node.name);
            doc.title = tabs_->tabText(i);
            doc.kind = (sp->node.kind == QLatin1String("view") ||
                        sp->node.kind == QLatin1String("materializedView"))
                ? quesail::sql::compiler::WorkspaceDocKind::DatabaseView
                : quesail::sql::compiler::WorkspaceDocKind::DatabaseRoutine;
            doc.dialect = dialect;
            doc.language = lang;
            doc.sql = sp->editor->textSnapshot();
            doc.editor = sp->editor;
            docs.push_back(std::move(doc));
        }
    }
    return docs;
}

void MainWindow::openWorkspaceUsagesDialog(const QString &objectName,
                                           const QString &columnName) {
    if (objectName.trimmed().isEmpty()) return;
    const auto docs = collectWorkspaceSqlDocuments();
    QString pId, db, schema;
    quesail::MetadataSnapshotPtr meta;
    if (tabs_) {
        if (auto *qp = qobject_cast<QueryPane *>(tabs_->currentWidget())) {
            pId = qp->profileId; db = qp->database; schema = qp->schema;
            if (qp->editor) meta = qp->editor->compilerMetadataSnapshot();
        } else if (auto *sp = qobject_cast<SourcePane *>(tabs_->currentWidget())) {
            pId = sp->profileId; db = sp->node.database; schema = sp->node.schema;
            if (sp->editor) meta = sp->editor->compilerMetadataSnapshot();
        }
    }
    if (docs.isEmpty() && !meta) return;
    SqlWorkspaceUsagesDialog dialog(objectName, columnName, docs, this);
    const QString cacheDir = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (!cacheDir.isEmpty()) dialog.setIndexStorePath(quesail::WorkspaceIndexSqliteStore::defaultPath(cacheDir, pId + QLatin1Char('|') + db));
    if (meta) dialog.setCatalogMetadata(meta, db, schema, pId);
    connect(&dialog, &SqlWorkspaceUsagesDialog::openMigrationDdlRequested, this,
            [this, &dialog, pId, db, schema](const QString &ddl) {
              newQuery(ddl, pId, db, quesail::WorkspaceTabKind::Query, schema, /*forceSqlEditor=*/true);
              dialog.accept();
            });
    connect(&dialog, &SqlWorkspaceUsagesDialog::navigateToHit, this,
            [this, docs](const QString &uri, int begin16, int end16) {
              for (const auto &d : docs) {
                  if (d.uri != uri || !d.editor)
                      continue;
                  for (int i = 0; i < tabs_->count(); ++i) {
                      if (tabs_->widget(i)->isAncestorOf(d.editor)) {
                          tabs_->setCurrentIndex(i);
                          break;
                      }
                  }
                  QTextCursor tc(d.editor->document());
                  const int maxPos = qMax(0, d.editor->document()->characterCount() - 1);
                  tc.setPosition(qBound(0, begin16, maxPos));
                  if (end16 > begin16)
                      tc.setPosition(qBound(0, end16, maxPos), QTextCursor::KeepAnchor);
                  d.editor->setTextCursor(tc);
                  d.editor->setFocus();
                  d.editor->ensureCursorVisible();
                  break;
              }
            });
    dialog.exec();
}
void MainWindow::openObject(QTreeWidgetItem *item, bool definition) {
    auto node = quesail::ui::resolveCatalogNodeFromTreeItem(item); auto id = quesail::ui::resolveProfileIdFromTreeItem(item);
    for (const auto &p : profiles_)
        if (p.id == id) {
            if (node.kind=="redisKey" && quesail::isRedisFamily(p.driver)) {
                openRedisKey(id,node);
                return;
            }
            if (p.driver == quesail::DatabaseKind::TimescaleDb && node.kind == "timescaleHypertable") {
                node.kind="table";
                node.tableProperties["timescaleHypertable"]=true;
            } else if (p.driver == quesail::DatabaseKind::TimescaleDb && node.kind == "timescaleAggregate") {
                node.kind="materializedView";
                node.tableProperties["timescaleContinuous"]=true;
            }
            if(quesail::isPackageObject(node.kind)){openSource(item,true);return;}
            if(((p.driver==quesail::DatabaseKind::SQLite || p.driver==quesail::DatabaseKind::PrestoSql) && node.kind=="builtin") || (quesail::isRoutineObject(node.kind) && !quesail::supportsSourceDesign(p.driver,node) && quesail::supportsObjectProperties(p.driver,node.kind))) {
                showObjectProperties(id,node);return;
            }
            if (node.kind == "tablespace") { showObjectProperties(id, node); return; }
            if (quesail::ui::isPartitionCatalogObjectKind(node.kind)) { if (definition) { quesail::ui::openPartitionOpsDialog(this, p, node, quesail::PartitionOpKind::Add, {}, [this, id] { auto f = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &e) { return e.id == id; }); return f == profiles_.cend() ? std::optional<quesail::ConnectionProfile>{} : std::optional<quesail::ConnectionProfile>{*f}; }, [this, id, node] { handleTableStructureSaved(id, node); }); return; } if (node.kind == "partitionFunction" || node.kind == "partitionScheme") { showObjectProperties(id, node); return; } node = quesail::ui::buildPartitionPreviewTableNode(p.driver, node); }
            if (p.driver==quesail::DatabaseKind::Materialize && (node.kind=="streamSource" || node.kind=="streamSink")) {
                if (node.kind=="streamSink" || definition) openSource(item,true);
                else if (!service_.operationBusy()) createDataPane(p,node)->requestRefresh();
                return;
            }
            if (p.driver==quesail::DatabaseKind::RisingWave && node.kind=="streamSource") {
                if (definition) openSource(item,true);
                else showObjectProperties(id,node);
                return;
            }
            if (p.driver==quesail::DatabaseKind::RisingWave && node.kind=="streamSink") {
                showObjectProperties(id,node);
                return;
            }
            if(node.kind=="sequence") {
                if(definition)openTableDdl(id,node);
                else openSequencePane(id,node,true);
                return;
            }
            if (!definition && quesail::isSearchService(p.driver)) {
                if (node.kind == "httpServiceInfo") {
                    openSearchWorkbench(id, QStringLiteral("overview"));
                    return;
                }
                if (node.kind == "searchIndex" || node.kind == "searchAlias") {
                    openSearchWorkbench(id, QStringLiteral("documents"), node.object);
                    return;
                }
                if (node.kind == "searchTemplate") {
                    openSearchWorkbench(id, QStringLiteral("templates"));
                    return;
                }
            }
            const bool sparkObjects = p.driver != quesail::DatabaseKind::Kyuubi ||
                node.tableProperties.value("kyuubiSparkCatalog").toBool();
            const bool opensData = !definition && sparkObjects &&
                (node.kind == "table" || node.kind == "view" || node.kind == "materializedView" ||
                 (p.driver==quesail::DatabaseKind::IoTDb && node.kind=="iotdbDevice") ||
                 (p.driver==quesail::DatabaseKind::CnosDb && node.kind=="cnosStream")) &&
                quesail::supportsDataBrowsing(p.driver);
            if (opensData ? service_.operationBusy() : service_.busy()) {
                status_->setText("请等待当前操作完成");
                return;
            }
            if (definition && sparkObjects && (node.kind == "table" || quesail::isExtendedObjectKind(node.kind)) &&
                quesail::supportsObjectProperties(p.driver, node.kind)) {
                openTableDdl(id, node);
                return;
            }
            if ((definition || node.kind=="accessSavedQuery") &&
                (quesail::isGenericJdbc(p.driver) || p.driver==quesail::DatabaseKind::Access ||
                 p.driver==quesail::DatabaseKind::Kylin || quesail::usesRemoteSqliteDialect(p.driver)) &&
                quesail::supportsObjectProperties(p.driver,node.kind)) {
                showObjectProperties(id,node);
                return;
            }
            const bool specialView=p.driver==quesail::DatabaseKind::ClickHouse && node.kind=="view" && !node.detail.isEmpty() && node.detail!="View";
            if (definition && sparkObjects && !specialView && quesail::supportsSourceDesign(p.driver, node.kind)) {
                openSource(item, true);
                return;
            }
            if (definition && node.kind == "materializedView" && quesail::definitionSql(p, node).trimmed().isEmpty()) {
                showObjectProperties(id, node);
                return;
            }
            if (opensData) {
                createDataPane(p, node)->requestRefresh();
                return;
            }
            newQuery(definition ? quesail::definitionSql(p, node)
                                : quesail::previewSql(p, node),
                     id, node.database,
                     definition ? quesail::WorkspaceTabKind::Definition
                                : quesail::WorkspaceTabKind::Preview, node.schema);
            if (quesail::isRedisFamily(p.driver))
                currentPane()->setProperty("redisPreviewKey", node.key);
            const QString tabSuffix =
                (quesail::isHttpMetadataService(p.driver) && !quesail::supportsVectorService(p.driver) &&
                 (node.kind=="httpServiceInfo" || (!quesail::usesRemoteSqliteDialect(p.driver) &&
                     p.driver!=quesail::DatabaseKind::Pulsar)))
                    ? QStringLiteral("连接")
                    : p.driver == quesail::DatabaseKind::RabbitMq
                        ? QStringLiteral("管理指标")
                        : definition ? QStringLiteral("定义") : QStringLiteral("数据");
            tabs_->setTabText(tabs_->currentIndex(),
                              node.name + QStringLiteral(" · ") + quesail::trText(tabSuffix));
            tabs_->setTabToolTip(tabs_->currentIndex(),
                                 p.name + " · " + node.database + " · " +
                                     node.schema);
            runCurrent();
            break;
        }
}
QString MainWindow::dataPaneViewKey(const QString &profileId, const quesail::CatalogNode &node) {
    return profileId + QChar('\x1f') + node.kind + QChar('\x1f') + node.database + QChar('\x1f') +
           node.schema + QChar('\x1f') + node.object;
}

DataPane *MainWindow::createDataPane(const quesail::ConnectionProfile &p,
                                     const quesail::CatalogNode &node) {
    auto *pane = new DataPane(p, node, service_, [this, id = p.id] {
        return connectionController_->authenticatedProfile(id);
    });
    pane->setDefaultPkSortDescending(preferences_.defaultTablePkSortDescending);
    applyGridPreferences(pane);
    if (const auto saved = lastDataPaneViews_.value(dataPaneViewKey(p.id, node)); !saved.isEmpty())
        pane->restoreState(saved);
    const auto index = addWorkspaceTab(pane, pane->tabTitle());
    tabs_->setTabToolTip(index,
                         p.name + " / " + node.database + " / " + node.schema);
    tabs_->setCurrentIndex(index);
    connect(pane, &DataPane::activityChanged, this, &MainWindow::refreshWorkspaceActivity);
    connect(pane, &DataPane::operationFinished, this, &MainWindow::queryFinished);
    connect(pane, &DataPane::statusChanged, status_, &QLabel::setText);
    connect(pane, &DataPane::errorOccurred, this, &MainWindow::showError);
    connect(pane, &DataPane::tableDesignRequested, this, [this, pane] {
        openTableDesigner(pane->profileId, pane->tableNode(), true);
    });
    connect(pane, &DataPane::cqlTableEditRequested, this,
            [this, pane](const quesail::CatalogNode& table, quesail::CqlTableAction action) {
                cqlTableDialog(pane->profileId, table, action);
            });
    connect(pane, &DataPane::tablePropertiesRequested, this, [this, pane] {
        showObjectProperties(pane->profileId, pane->tableNode());
    });
    connect(pane, &DataPane::tableTaskRequested, this, [this, pane](quesail::TableAction task) {
        if (task == quesail::TableAction::GenerateData) openDataGenerator(pane->profileId, pane->tableNode()); else tableTaskDialog(pane->profileId, pane->tableNode(), task);
    });
    connect(pane, &DataPane::newTableQueryRequested, this, [this, pane](const QString &sql) {
        newQuery(sql, pane->profileId, pane->database, quesail::WorkspaceTabKind::Query,
                 pane->tableNode().schema, true, false);
    });
    connect(pane, &DataPane::foreignKeyJumpRequested, this,
            [this, pane](const quesail::FkJumpTarget &target, const QVariant &value) {
                const auto prof = connectionController_->authenticatedProfile(pane->profileId);
                if (!prof)
                    return;
                quesail::CatalogNode dest = pane->tableNode();
                dest.kind = QStringLiteral("table");
                dest.schema = target.targetSchema.isEmpty() ? pane->tableNode().schema : target.targetSchema;
                dest.name = target.targetTable;
                dest.object = target.targetTable;
                dest.key = target.targetTable;
                auto *targetPane = createDataPane(*prof, dest);
                targetPane->applyInitialFilter(target.targetColumn, quesail::DataFilter::Equal, value);
                if (!service_.operationBusy())
                    targetPane->requestRefresh();
            });
    connect(pane, &DataPane::tabTitleChanged, this, [this, pane](const QString &title) {
        if (const auto index = tabs_->indexOf(pane); index >= 0)
            tabs_->setTabText(index, title);
    });
    return pane;
}
bool MainWindow::promptPassword(quesail::ConnectionProfile &profile) {
    return connectionController_->promptPassword(profile);
}
void MainWindow::showError(const QString &title, const QString &detail) {
    showErrorWithJumps(title, detail, {});
}

void MainWindow::syncConnections() {
    queryDatabases_.clear(); querySchemas_.clear();
    refreshWorkspaceToolPanesForProjectScope(tabs_, profiles_, ProjectScopeController::findOn(this), aiAssistant_);
    refreshObjectsPanes();
}
TablePane *MainWindow::createTablePane(const quesail::ConnectionProfile &profile,
                                       const quesail::CatalogNode &node,
                                       bool existing) {
    auto *pane = new TablePane(profile, node, existing);
    pane->setDamengVarcharUnit(preferences_.damengVarcharUnit);
    if (profile.driver==quesail::DatabaseKind::Dameng && !existing) {
        QStringList schemas;
        for (const auto &scope : navigation_->namespaces(profile.id))
            if (scope.kind == "schema") schemas << scope.schema;
        pane->setSchemaChoices(schemas);
    }
    auto *controller = new TableDesignController(
        *pane, service_,
        [this, pane] { return databaseToolProfile(pane->profileId, pane->tableNode()); },
        [this](const QString &id, const quesail::CatalogNode &table) {
            return hasTableDataDraft(id, table);
        }, [this] { return preferences_.checkExternalDepsOnTableSave; });
    connect(controller, &TableDesignController::activityChanged, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(controller, &TableDesignController::statusChanged, status_, &QLabel::setText);
    connect(controller, &TableDesignController::errorOccurred, this, &MainWindow::showError);
    connect(controller, &TableDesignController::operationFinished, this, &MainWindow::queryFinished);
    connect(controller, &TableDesignController::tableRenamed, this, &MainWindow::handleTableDesignRenamed);
    connect(controller, &TableDesignController::structureSaved, this, &MainWindow::handleTableStructureSaved);
    connect(pane, &TablePane::draftChanged, this, [this, pane] {
        if (const auto index = tabs_->indexOf(pane); index >= 0)
            tabs_->setTabText(index, pane->tabTitle());
    });

    const auto index = addWorkspaceTab(pane, existing ? pane->tabTitle() : quesail::trText(QStringLiteral("新建表")));
    tabs_->setCurrentIndex(index);
    pane->updateWorkspaceActivity({service_.busy(), service_.operationBusy()});
    metadata_->updateContext(*pane);
    return pane;
}

bool MainWindow::hasTableDataDraft(const QString &id, const quesail::CatalogNode &node) const {
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
            pane && pane->matchesTable(id, node) && pane->dirty())
            return true;
    return false;
}

void MainWindow::handleTableStructureSaved(const QString &id, const quesail::CatalogNode &node) {
    auto target = node;
    if (target.kind == "partition" || target.kind == "subpartition" || target.kind == "subpartitions") {
        target.object = target.tableProperties.value(QStringLiteral("parentTable"), target.object).toString();
        target.kind = QStringLiteral("table");
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i)); pane && pane->matchesTable(id, target))
            pane->preventEditingAfterSchemaChange();
    navigation_->invalidateTable(id, target, true);
}

void MainWindow::openTableDesigner(QTreeWidgetItem *item, bool existing) {
    if (!item) return;
    openTableDesigner(quesail::ui::resolveProfileIdFromTreeItem(item), quesail::ui::resolveCatalogNodeFromTreeItem(item), existing);
}
void MainWindow::openTableDesigner(const QString &id, quesail::CatalogNode n, bool existing) {
    if (existing ? n.kind != "table"
                 : (n.kind != "schema" && n.kind != "database" &&
                    n.kind != "tables" && n.kind != "tableGroup" &&
                    n.kind != "table" && n.kind != "timescaleHypertables" && n.kind!="tdStables"))
        return;
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](auto p) { return p.id == id; });
    if (it == profiles_.end() || quesail::isCommandDatabase(it->driver) || (it->driver==quesail::DatabaseKind::IoTDb && !it->iotdbTable)) return;
    if (quesail::hasOlapNativeTableDesigner(it->driver)) { openOlapTableDesignPane(*it, n, existing); return; } else if (quesail::usesExtendedCatalog(it->driver) && !quesail::hasExtendedTableDesigner(it->driver)) return;
    if (quesail::isGenericJdbc(it->driver) &&
        (!existing || it->readOnly || it->http.enabled ||
         quesail::genericJdbcTableDesignDialect(n)==quesail::DatabaseKind::Unknown))
        return;
    if (existing && it->driver==quesail::DatabaseKind::Tdengine &&
        n.tableProperties.value("tdengineTableKind")=="CHILD_TABLE") {
        n.object=n.name=n.tableProperties.value("tdengineStable").toString();
        n.tableProperties["tdengineTableKind"]="SUPER_TABLE";
        n.key.clear();
    }
    if (existing)
        for (int i = 0; i < tabs_->count(); ++i)
            if (auto *p = dynamic_cast<TablePane *>(tabs_->widget(i));
                p && p->originalDefinition().exists && p->matchesTable(id, n)) {
                tabs_->setCurrentIndex(i);
                return;
            }
    if (!existing) {
        if (n.kind == "timescaleHypertables") n.tableProperties["timescaleHypertableDraft"] = true;
        if (it->driver==quesail::DatabaseKind::Tdengine)
            n.tableProperties["tdengineTableKind"] = n.kind=="tdStables" ? "SUPER_TABLE" : "NORMAL_TABLE";
        n.kind = "table";
        n.object.clear();
        n.name.clear();
        if (it->driver==quesail::DatabaseKind::Ignite3) n.key.clear();
        if ((quesail::usesUpstreamPostgres(it->driver) || it->driver==quesail::DatabaseKind::KwDb ||
             quesail::isStreamingSql(it->driver)) && n.schema.isEmpty())
            n.schema = "public";
        if (it->driver == quesail::DatabaseKind::SQLServer &&
            n.schema.isEmpty())
            n.schema = "dbo";
    }
    auto *pane = createTablePane(*it, n, existing);
    if (existing)
        pane->requestReload();
    else
        pane->focusName();
}
void MainWindow::editTableChild(QTreeWidgetItem *item, int operation) {
    if (!item)
        return;
    auto child = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    auto *table = item;
    while (
        table &&
        table->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "table")
        table = table->parent();
    if (!table)
        return;
    openTableDesigner(table, true);
    auto *pane = dynamic_cast<TablePane *>(tabs_->currentWidget());
    if (pane && pane->tableNode().object == child.object &&
        pane->profileId == item->data(0, Qt::UserRole).toString())
        pane->focusObject(child.kind, child.name, operation);
}
void MainWindow::addConnection() {
    for (int i = 0; i < tabs_->count(); ++i)
        if (returnFromDriverManager(dynamic_cast<WorkspacePane*>(tabs_->widget(i))))
            return;
    connectionController_->create(navigation_->selectedConnectionGroup());
}
void MainWindow::addLocalDatabase() {
    connectionController_->createLocalDatabase(navigation_->selectedConnectionGroup());
}
RedisBrowserPane *MainWindow::openRedisBrowser(const QString &id, const QString &database, bool scan) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::isRedisFamily(profile.driver);
    });
    if (entry == profiles_.cend()) return nullptr;
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production) profile.readOnly = true;
    if (!database.isEmpty()) profile.database = database;
    const auto db = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    auto *pane = new RedisBrowserPane(profile, service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id, db](QVector<QByteArray> keys) {
            if (auto *console = openRedisConsole(id, db)) console->setKeys(std::move(keys));
        }, tabs_);
    const auto index = addWorkspaceTab(pane, quesail::trText(QString("%1 · db%2 键")).arg(entry->name, db),
                                        quesail::ui::databaseIcon(entry->driver));
    if (scan) {
        tabs_->setCurrentIndex(index);
        pane->startScan();
    }
    return pane;
}

void MainWindow::openRedisKey(const QString& id,const quesail::CatalogNode& node) {
    const auto decoded=QByteArray::fromBase64Encoding(node.key.toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) return;
    if (auto* pane=openRedisBrowser(id,node.database,false)) {
        tabs_->setCurrentWidget(pane);
        pane->openKey(decoded.decoded);
    }
}

RedisConsolePane *MainWindow::openRedisConsole(const QString &id, const QString &database, const QString &draft) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::isRedisFamily(profile.driver);
    });
    if (entry == profiles_.cend()) return nullptr;
    auto profile = *entry;
    if (!database.isEmpty()) profile.database = database;
    if (connectionController_->sshEnvironment(profile) == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new RedisConsolePane(profile, service_,
        [this, id] { return connectionController_->authenticatedProfile(id); }, tabs_);
    pane->setDraft(draft);
    tabs_->setCurrentIndex(addWorkspaceTab(pane, quesail::trText(QString("db%1 · 命令行")).arg(pane->database)));
    pane->focusCommand();
    return pane;
}

SearchWorkbenchPane *MainWindow::openSearchWorkbench(const QString &id, const QString &section,
                                                     const QString &selectedIndex) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::isSearchService(profile.driver);
    });
    if (entry == profiles_.cend()) return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = dynamic_cast<SearchWorkbenchPane *>(tabs_->widget(i))) {
            if (existing->profileId == id) {
                tabs_->setCurrentIndex(i);
                if (!section.isEmpty() || !selectedIndex.isEmpty())
                    existing->openSection(section, selectedIndex);
                return existing;
            }
        }
    }
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new SearchWorkbenchPane(
        profile,
        service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id](const QString &draft) { newQuery(draft, id, {}, quesail::WorkspaceTabKind::Query, {}, true, false); },
        [this, id] {
            if (navigation_) navigation_->queueRefresh(id);
        },
        tabs_);
    connect(pane, &SearchWorkbenchPane::generateDataRequested, this,
            [this, id](const QString &indexName) {
                quesail::CatalogNode node;
                node.kind = QStringLiteral("searchIndex");
                node.object = indexName;
                openDataGenerator(id, node);
            });
    const int tabIndex = addWorkspaceTab(pane, quesail::trText(QString("%1 · 搜索工作台")).arg(entry->name),
                                         quesail::ui::databaseIcon(entry->driver));
    tabs_->setCurrentIndex(tabIndex);
    pane->openSection(section.isEmpty() ? QStringLiteral("overview") : section, selectedIndex);
    return pane;
}

MongoWorkbenchPane *MainWindow::openMongoWorkbench(const QString &id,
                                                   const QString &section,
                                                   const QString &database,
                                                   const QString &collection) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::isMongoFamily(profile.driver);
    });
    if (entry == profiles_.cend())
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = dynamic_cast<MongoWorkbenchPane *>(tabs_->widget(i))) {
            if (existing->profileId == id) {
                tabs_->setCurrentIndex(i);
                if (!section.isEmpty() || !database.isEmpty() || !collection.isEmpty())
                    existing->openSection(section, database, collection);
                return existing;
            }
        }
    }
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new MongoWorkbenchPane(
        profile,
        service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id](const QString &draft, const QString &db) {
            newQuery(draft, id, db, quesail::WorkspaceTabKind::Query, {}, true, false);
        },
        [this, id] {
            if (navigation_) navigation_->queueRefresh(id);
        },
        tabs_);
    connect(pane, &MongoWorkbenchPane::generateDataRequested, this,
            [this, id](const QString &db, const QString &coll) {
                quesail::CatalogNode node;
                node.kind = QStringLiteral("mongoCollection");
                node.database = db;
                node.object = coll;
                node.name = coll;
                openDataGenerator(id, node);
            });
    const int tabIndex = addWorkspaceTab(pane, quesail::trText(QStringLiteral("%1 · MongoDB 工作台")).arg(entry->name),
                                         quesail::ui::databaseIcon(entry->driver));
    tabs_->setCurrentIndex(tabIndex);
    pane->openSection(section.isEmpty() ? QStringLiteral("collections") : section, database, collection);
    return pane;
}

MqWorkbenchPane *MainWindow::openMqWorkbench(const QString &id,
                                             const QString &section,
                                             const QString &target) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::supportsMqWorkbench(profile.driver);
    });
    if (entry == profiles_.cend())
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = dynamic_cast<MqWorkbenchPane *>(tabs_->widget(i))) {
            if (existing->profileId == id) {
                tabs_->setCurrentIndex(i);
                if (!section.isEmpty() || !target.isEmpty())
                    existing->openSection(section, target);
                return existing;
            }
        }
    }
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new MqWorkbenchPane(
        profile,
        service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id](const QString &draft) {
            newQuery(draft, id, {}, quesail::WorkspaceTabKind::Query, {}, true, false);
        },
        [this, id] {
            if (navigation_) navigation_->queueRefresh(id);
        },
        tabs_);
    connect(pane, &MqWorkbenchPane::generateDataRequested, this,
            [pane](const QString &targetName) {
                pane->openSection(QStringLiteral("publish"), targetName);
            });
    const int tabIndex = addWorkspaceTab(pane, quesail::trText(QStringLiteral("%1 · 消息队列工作台")).arg(entry->name),
                                         quesail::ui::databaseIcon(entry->driver));
    tabs_->setCurrentIndex(tabIndex);
    pane->openSection(section.isEmpty() ? QStringLiteral("overview") : section, target);
    return pane;
}

GraphWorkbenchPane *MainWindow::openGraphWorkbench(const QString &id,
                                                   const QString &database,
                                                   const QString &initialQuery) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::supportsGraphWorkbench(profile.driver);
    });
    if (entry == profiles_.cend())
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = dynamic_cast<GraphWorkbenchPane *>(tabs_->widget(i))) {
            if (existing->profileId == id) {
                tabs_->setCurrentIndex(i);
                if (!initialQuery.isEmpty())
                    existing->setInitialQuery(initialQuery, database, false);
                else if (!database.isEmpty())
                    existing->openDatabase(database, true);
                return existing;
            }
        }
    }
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new GraphWorkbenchPane(
        profile,
        service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id](const QString &draft) {
            newQuery(draft, id, {}, quesail::WorkspaceTabKind::Query, {}, true, false);
        },
        tabs_);
    const int tabIndex = addWorkspaceTab(pane, quesail::trText(QStringLiteral("%1 · 图谱工作台")).arg(entry->name),
                                         quesail::ui::databaseIcon(entry->driver));
    tabs_->setCurrentIndex(tabIndex);
    if (!initialQuery.isEmpty())
        pane->setInitialQuery(initialQuery, database, false);
    else
        pane->openDatabase(database, true);
    return pane;
}

OlapTsWorkbenchPane *MainWindow::openOlapTsWorkbench(const QString &id,
                                                     const QString &section,
                                                     const QString &database,
                                                     const QString &table) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::supportsOlapTsWorkbench(profile.driver);
    });
    if (entry == profiles_.cend())
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = dynamic_cast<OlapTsWorkbenchPane *>(tabs_->widget(i))) {
            if (existing->profileId == id) {
                tabs_->setCurrentIndex(i);
                if (!section.isEmpty() || !database.isEmpty() || !table.isEmpty())
                    existing->openSection(section, database, table);
                return existing;
            }
        }
    }
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new OlapTsWorkbenchPane(
        profile,
        service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id](const QString &db, const QString &sql) {
            newQuery(sql, id, db, quesail::WorkspaceTabKind::Query, {}, true, false);
        },
        tabs_);
    const QString titleKey = quesail::olapTsWorkbenchMode(entry->driver) == quesail::OlapTsWorkbenchMode::TimeSeries
        ? QStringLiteral("%1 · 时序工作台")
        : QStringLiteral("%1 · OLAP 工作台");
    const int tabIndex = addWorkspaceTab(pane, quesail::trText(titleKey).arg(entry->name),
                                         quesail::ui::databaseIcon(entry->driver));
    tabs_->setCurrentIndex(tabIndex);
    pane->openSection(section, database, table);
    return pane;
}

void MainWindow::openSshWorkspace(const QString &id) {
    auto *pane = createSshPane(id, false, true, SshViewMode::TerminalOnly);
    if (!pane) return;
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    const int index = addWorkspaceTab(pane, pane->tabTitle(entry->name));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openInfraNode(const QString &id, const quesail::CatalogNode &node) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &p) { return p.id == id; });
    if (entry == profiles_.cend()) return;
    const auto driver = entry->driver;

    if (driver == quesail::DatabaseKind::Ssh) {
        if (node.kind == QLatin1String("ssh_sftp")) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto *existing = dynamic_cast<SshPane *>(tabs_->widget(i));
                    existing && existing->profileId == id && existing->viewMode() == SshViewMode::SftpOnly) {
                    existing->showTab(1);
                    tabs_->setCurrentIndex(i);
                    return;
                }
            }
            if (auto *pane = createSshPane(id, false, true, SshViewMode::SftpOnly)) {
                pane->showTab(1);
                tabs_->setCurrentIndex(addWorkspaceTab(pane, pane->tabTitle(entry->name)));
            }
            return;
        }
        if (node.kind == QLatin1String("ssh_forwards")) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto *existing = dynamic_cast<SshPortForwardPane *>(tabs_->widget(i)); existing && existing->profileId == id) {
                    tabs_->setCurrentIndex(i);
                    return;
                }
            }
            const auto auth = connectionController_->authenticatedProfile(id);
            if (!auth) return;
            auto saveRules = [this](const QString &targetId, const QVector<quesail::SshPortForwardRule> &rules) {
                for (auto &p : profiles_) {
                    if (p.id == targetId) {
                        p.ssh.portForwards = rules;
                        break;
                    }
                }
                try {
                    store_.saveWorkspace({profiles_, navigation_->connectionGroups()});
                    lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
                } catch (const std::exception &e) {
                    status_->setText(QString::fromUtf8(e.what()));
                }
            };
            auto *pane = new SshPortForwardPane(*auth, std::move(saveRules), tabs_);
            const int index = addWorkspaceTab(pane, quesail::trText(QStringLiteral("%1 · 端口转发")).arg(entry->name));
            tabs_->setCurrentIndex(index);
            return;
        }
        auto resolveServerOpsSection = [](const QString &kind) -> std::optional<ServerOpsPane::FocusSection> {
            if (kind == QLatin1String("ssh_processes") || kind == QLatin1String("ssh_monitor"))
                return ServerOpsPane::FocusSection::Processes;
            if (kind == QLatin1String("ssh_systemd"))
                return ServerOpsPane::FocusSection::Systemd;
            if (kind == QLatin1String("ssh_nginx"))
                return ServerOpsPane::FocusSection::Nginx;
            if (kind == QLatin1String("ssh_docker"))
                return ServerOpsPane::FocusSection::Docker;
            if (kind == QLatin1String("ssh_frp"))
                return ServerOpsPane::FocusSection::Frp;
            if (kind == QLatin1String("ssh_dns"))
                return ServerOpsPane::FocusSection::Dns;
            if (kind == QLatin1String("ssh_firewall"))
                return ServerOpsPane::FocusSection::Firewall;
            if (kind == QLatin1String("ssh_python"))
                return ServerOpsPane::FocusSection::Python;
            if (kind == QLatin1String("ssh_updates"))
                return ServerOpsPane::FocusSection::Updates;
            if (kind == QLatin1String("ssh_file_search"))
                return ServerOpsPane::FocusSection::FileSearch;
            return std::nullopt;
        };
        if (const auto section = resolveServerOpsSection(node.kind)) {
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto *existing = qobject_cast<ServerOpsPane *>(tabs_->widget(i));
                    existing && existing->profileId == id && existing->focusSection() == *section) {
                    existing->openForSection(*section);
                    tabs_->setCurrentIndex(i);
                    return;
                }
            }
            auto *pane = new ServerOpsPane(
                *entry,
                [this](const QString &targetId) { return connectionController_->authenticatedProfile(targetId); },
                {},
                *section,
                tabs_);
            const int index = addWorkspaceTab(pane, QStringLiteral("%1 · %2").arg(entry->name, quesail::trText(node.name)));
            tabs_->setCurrentIndex(index);
            return;
        }
        openSshWorkspace(id);
        return;
    }

    if (quesail::isObjectStorage(driver)) {
        const QString bucket = (node.kind == QLatin1String("storage_bucket") && !node.name.isEmpty())
            ? node.name
            : entry->objectStorage.bucket.trimmed();
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *existing = qobject_cast<ObjectStoragePane *>(tabs_->widget(i));
                existing && existing->profileId == id && existing->database == bucket) {
                tabs_->setCurrentIndex(i);
                return;
            }
        }
        const auto auth = connectionController_->authenticatedProfile(id);
        if (!auth) return;
        if (quesail::ui::tryOpenExtendedClientPane(*auth, tabs_, [this](WorkspacePane *w, const QString &t) { return addWorkspaceTab(w, t); })) return;
        auto *pane = new ObjectStoragePane(*auth, bucket, tabs_);
        const QString title = bucket.isEmpty() ? entry->name : QStringLiteral("%1 · %2").arg(entry->name, bucket);
        const int index = addWorkspaceTab(pane, title);
        tabs_->setCurrentIndex(index);
        return;
    }

    if (quesail::isCommProtocol(driver)) {
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *existing = qobject_cast<CommPane *>(tabs_->widget(i)); existing && existing->profileId == id) {
                tabs_->setCurrentIndex(i);
                return;
            }
        }
        auto *pane = new CommPane(*entry, tabs_);
        const int index = addWorkspaceTab(pane, entry->name);
        tabs_->setCurrentIndex(index);
        return;
    }

    if (quesail::ui::hasDedicatedExtendedWorkbench(driver, true) && quesail::ui::extendedWorkbenchRequiresAuth(driver)) {
        const auto auth = connectionController_->authenticatedProfile(id);
        if (!auth) return;
        if (quesail::ui::tryOpenExtendedClientPane(*auth, tabs_, [this](WorkspacePane *w, const QString &t) { return addWorkspaceTab(w, t); })) return;
    }
    if (quesail::ui::tryOpenExtendedClientPane(*entry, tabs_, [this](WorkspacePane *w, const QString &t) { return addWorkspaceTab(w, t); }, [this](const quesail::ConnectionProfile &d) { connectionController_->createFromDraft(d); })) return;
    if (driver == quesail::DatabaseKind::Kubernetes) {
        const QString ns = (node.kind == QLatin1String("k8s_namespace"))
            ? node.name
            : (node.kind == QLatin1String("k8s_resource_kind") ? node.database : entry->kubernetes.defaultNamespace);
        const QString resKind = (node.kind == QLatin1String("k8s_resource_kind")) ? node.name : QString{};
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *existing = qobject_cast<InfraBrowserPane *>(tabs_->widget(i));
                existing && existing->profileId == id && existing->database == ns && resKind.isEmpty()) {
                tabs_->setCurrentIndex(i);
                return;
            }
        }
        const auto auth = connectionController_->authenticatedProfile(id);
        if (!auth) return;
        auto *pane = new InfraBrowserPane(*auth, ns, resKind, tabs_);
        const QString suffix = !resKind.isEmpty() ? resKind : ns;
        const QString title = suffix.isEmpty() ? entry->name : QStringLiteral("%1 · %2").arg(entry->name, suffix);
        const int index = addWorkspaceTab(pane, title);
        tabs_->setCurrentIndex(index);
        return;
    }

    if (driver == quesail::DatabaseKind::Ldap) {
        const QString scopeDn = (node.kind == QLatin1String("ldap_entry") && !node.key.isEmpty())
            ? node.key
            : entry->ldap.baseDn;
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *existing = qobject_cast<InfraBrowserPane *>(tabs_->widget(i));
                existing && existing->profileId == id && existing->database == scopeDn) {
                tabs_->setCurrentIndex(i);
                return;
            }
        }
        const auto auth = connectionController_->authenticatedProfile(id);
        if (!auth) return;
        auto *pane = new InfraBrowserPane(*auth, scopeDn, {}, tabs_);
        const int index = addWorkspaceTab(pane, entry->name);
        tabs_->setCurrentIndex(index);
        return;
    }
}


QList<SshPane*> MainWindow::sshPanes() const {
    QList<SshPane*> result;
    for (int index = 0; index < tabs_->count(); ++index)
        if (auto *root = dynamic_cast<SshPane*>(tabs_->widget(index))) result += root->sessions();
    return result;
}

namespace {
QString sshSettingsPrefix(const QString &directory) {
    return "ssh/" + QString::fromLatin1(QCryptographicHash::hash(directory.toUtf8(), QCryptographicHash::Sha256).toHex());
}
}

SshPane *MainWindow::createSshPane(const QString &id, bool split, bool connectNow, SshViewMode viewMode) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &p) { return p.id == id; });
    if (entry == profiles_.cend() || entry->driver != quesail::DatabaseKind::Ssh) return nullptr;
    if (!quesail::sshAvailable()) {
        if (connectNow) showError("无法打开 SSH 连接", "此构建未包含 SSH 支持。");
        return nullptr;
    }
    auto profile = connectNow ? connectionController_->authenticatedProfile(id) : std::optional{*entry};
    if (!profile) return nullptr;
    if (!connectNow) profile->ssh.environment = connectionController_->sshEnvironment(*profile);
    if (connectNow && viewMode != SshViewMode::SftpOnly &&
        profile->ssh.runStartupCommand && !profile->ssh.startupCommand.trimmed().isEmpty() &&
        profile->ssh.environment == quesail::SshEnvironment::Production) {
        QMessageBox confirm(QMessageBox::Warning, "生产环境登录命令",
            quesail::trText(QString("在 %1@%2:%3 执行以下登录命令？\n\n%4"))
                .arg(profile->ssh.user, profile->ssh.host).arg(profile->ssh.port).arg(profile->ssh.startupCommand),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, this);
        confirm.setTextFormat(Qt::PlainText);
        confirm.button(QMessageBox::Yes)->setText("执行并打开");
        confirm.button(QMessageBox::No)->setText("仅打开终端");
        confirm.setDefaultButton(QMessageBox::No);
        const auto decision = confirm.exec();
        if (decision != QMessageBox::Yes && decision != QMessageBox::No) return nullptr;
        profile->ssh.runStartupCommand = decision == QMessageBox::Yes;
    }
    int session = 1;
    if (viewMode != SshViewMode::SftpOnly) {
        QSet<int> usedNumbers;
        for (auto *pane : sshPanes())
            if (pane->profileId == id && pane->viewMode() != SshViewMode::SftpOnly)
                usedNumbers.insert(pane->sessionNumber());
        while (usedNumbers.contains(session)) ++session;
    }
    auto* pane = new SshPane(*profile, session, [this](const QString &hostId, const QString &key) {
        auto found = std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) { return p.id == hostId; });
        if (found == profiles_.end()) return false;
        const auto previous = found->ssh.hostKey;
        found->ssh.hostKey = key;
        if (saveWorkspace()) return true;
        found->ssh.hostKey = previous;
        return false;
    }, [this, id] {
        bool connected = false;
        for (const auto *pane : sshPanes()) {
            if (pane->profileId == id && pane->connected()) {
                connected = true;
                break;
            }
        }
        navigation_->setSshConnected(id, connected);
        refreshConnectionStates();
    }, [this](SshPane *root, Qt::Orientation orientation) {
        QPointer<SshPane> anchor(root);
        if (root->sessions().size() >= 4) {
            status_->setText("每个 SSH 标签最多打开 4 个分屏。");
            return;
        }
        const auto selected = chooseSshConnection(root->profileId);
        if (!anchor || selected.isEmpty()) return;
        if (auto *child = createSshPane(selected, true, true, SshViewMode::TerminalOnly)) {
            if (anchor) anchor->addSplit(child, orientation);
            else child->deleteLater();
        }
    }, split, nullptr, connectNow, [this, id] { return connectionController_->authenticatedProfile(id); }, viewMode);
    pane->setCursorAppearance(preferences_.sshCursorStyle, preferences_.sshCursorBlink);
    if (!connectNow) return pane;
    QSettings settings;
    const auto key = sshSettingsPrefix(dataDirectory_) + "/recent";
    auto recent = settings.value(key).toStringList();
    recent.removeAll(id);
    recent.prepend(id);
    while (recent.size() > 16) recent.removeLast();
    settings.setValue(key, recent);
    return pane;
}

QString MainWindow::chooseSshConnection(const QString &current) {
    using namespace quesail::ui;
    const auto favoritesKey = sshSettingsPrefix(dataDirectory_) + "/favorites";
    QSettings settings;
    auto favorites = settings.value(favoritesKey).toStringList();
    const auto recent = settings.value(sshSettingsPrefix(dataDirectory_) + "/recent").toStringList();
    Dialog dialog(this);
    dialog.setObjectName("sshHostPicker");
    dialog.setWindowTitle(current.isEmpty() ? "快速连接 SSH" : "选择分屏连接");
    dialog.resize(690, 450);
    auto *layout = new QVBoxLayout(&dialog);
    auto *search = new TextInput(&dialog);
    search->setObjectName("sshHostSearch");
    search->setPlaceholderText("搜索名称、主机、用户名、分组或环境");
    layout->addWidget(search);
    auto *list = new QTreeWidget(&dialog);
    list->setObjectName("sshHostResults");
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->setHeaderLabels({"连接", "主机", "环境", "分组"});
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(list, 1);
    bindViewSearchHighlight(list, search);
    auto *actions = new QHBoxLayout;
    auto *favorite = new Button("收藏", "sshFavorite", QuickActionIcon::Save);
    actions->addWidget(favorite);
    actions->addStretch();
    auto *buttons = new FormButtons(&dialog);
    auto *open = buttons->button(QDialogButtonBox::Save);
    open->setText(quesail::trText(current.isEmpty() ? QStringLiteral("打开连接") : QStringLiteral("打开分屏")));
    actions->addWidget(buttons);
    layout->addLayout(actions);
    QString selected;
    auto updateActions = [&] {
        const auto *item = list->currentItem();
        selected = item ? item->data(0, Qt::UserRole).toString() : QString{};
        favorite->setEnabled(!selected.isEmpty());
        favorite->setText(quesail::trText(favorites.contains(selected) ? QStringLiteral("取消收藏") : QStringLiteral("收藏")));
        open->setEnabled(!selected.isEmpty());
    };
    auto rebuild = [&](const QString &preferred) {
        QHash<QString, QString> groups;
        for (const auto &group : navigation_->connectionGroups()) groups.insert(group.id, group.name);
        QVector<const quesail::ConnectionProfile*> entries;
        for (const auto &profile : std::as_const(profiles_))
            if (profile.driver == quesail::DatabaseKind::Ssh) entries.append(&profile);
        auto rank = [&](const QString &id) {
            if (favorites.contains(id)) return 0;
            const auto index = recent.indexOf(id);
            return index >= 0 ? int(index) + 1 : 100;
        };
        std::sort(entries.begin(), entries.end(), [&](const auto *left, const auto *right) {
            const int a = rank(left->id), b = rank(right->id);
            return a == b ? left->name.localeAwareCompare(right->name) < 0 : a < b;
        });
        list->clear();
        const auto tokens = search->text().split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        QTreeWidgetItem *preferredItem = nullptr;
        for (const auto *profile : entries) {
            const auto group = groups.value(profile->groupId);
            const auto environment = quesail::sshEnvironmentLabel(connectionController_->sshEnvironment(*profile));
            const auto host = QString("%1@%2:%3").arg(profile->ssh.user, profile->ssh.host).arg(profile->ssh.port);
            const auto label = QStringList{profile->name, host, group, environment}.join(' ');
            if (!std::all_of(tokens.cbegin(), tokens.cend(), [&](const auto &word) { return label.contains(word, Qt::CaseInsensitive); })) continue;
            auto *item = new QTreeWidgetItem(list, {favorites.contains(profile->id) ? "★ " + profile->name : profile->name,
                                                   host, environment, group});
            item->setData(0, Qt::UserRole, profile->id);
            if (profile->id == preferred) preferredItem = item;
        }
        list->setCurrentItem(preferredItem ? preferredItem : list->topLevelItem(0));
        search->setToolTip(entries.isEmpty() ? "请先新建 SSH 连接，或在连接菜单导入 OpenSSH 配置。" : QString{});
        updateActions();
    };
    connect(search, &QLineEdit::textChanged, &dialog, [&] { rebuild({}); });
    connect(list, &QTreeWidget::currentItemChanged, &dialog, updateActions);
    connect(favorite, &QToolButton::clicked, &dialog, [&] {
        const auto id = selected;
        if (id.isEmpty()) return;
        if (!favorites.removeOne(id)) favorites.prepend(id);
        settings.setValue(favoritesKey, favorites);
        rebuild(id);
    });
    auto accept = [&] { if (!selected.isEmpty()) dialog.accept(); };
    connect(search, &QLineEdit::returnPressed, &dialog, accept);
    for (const auto direction : {Qt::Key_Up, Qt::Key_Down}) {
        auto *step = new QShortcut(QKeySequence(direction), search);
        step->setContext(Qt::WidgetShortcut);
        connect(step, &QShortcut::activated, &dialog, [list, direction] {
            const auto row = list->indexOfTopLevelItem(list->currentItem()) + (direction == Qt::Key_Down ? 1 : -1);
            if (auto *item = list->topLevelItem(row)) { list->setCurrentItem(item); list->scrollToItem(item); }
        });
    }
    connect(list, &QTreeWidget::itemActivated, &dialog, accept);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    rebuild(current);
    search->setFocus();
    return dialog.exec() == QDialog::Accepted ? selected : QString{};
}
void MainWindow::formatCurrent() { formatWorkspaceEditor(activeSourceEditor(tabs_->currentWidget())); }
void MainWindow::formatWorkspaceEditor(SourcePane *source) {
    if (!source) if (auto *ev = dynamic_cast<EventEditorPane *>(tabs_->currentWidget()); ev && ev->canFormatSql()) { ev->formatSql(quesail::localStorePath(dataDirectory_)); return; }
    auto *query = source ? nullptr : currentPane();
    auto *snippet = source ? nullptr : qobject_cast<QuerySnippetPane *>(tabs_->currentWidget());
    auto *workspace = source ? sourceWorkspace(source) : dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
    if (!workspace || workspace->property("closingWorkspace").toBool() || (!source && !snippet && (!query || query->kind != quesail::WorkspaceTabKind::Query))) return;
    auto *editor = snippet ? snippet->sqlEditor() : source ? source->editor : query->editor;
    if (query && !query->allowSqlAction()) return;
    if (source && (source->loading || source->saving || !source->loaded)) return;
    if(source && !source->sqlToolsAvailable())return;
    const auto id = workspace->profileId;
    auto p = std::find_if(profiles_.begin(), profiles_.end(),
                          [&](const auto &p) { return p.id == id; });
    const auto driver = snippet ? editor->databaseKind()
        : p == profiles_.end() ? quesail::DatabaseKind::SQLite : p->driver;
    if (quesail::supportsSearchIndexManagement(driver) || quesail::isMongoFamily(driver) ||
        quesail::supportsVectorService(driver)) {
        QJsonParseError jsonError{};
        const auto doc = QJsonDocument::fromJson(editor->toPlainText().toUtf8(), &jsonError);
        if (jsonError.error != QJsonParseError::NoError || doc.isNull()) {
            status_->setText(quesail::trText(QStringLiteral("JSON 格式错误：%1")).arg(jsonError.errorString()));
            return;
        }
        const auto formatted = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
        if (formatted != editor->toPlainText()) {
            QTextCursor cursor(editor->document());
            cursor.beginEditBlock();
            cursor.select(QTextCursor::Document);
            cursor.insertText(formatted);
            cursor.endEditBlock();
        }
        status_->setText("已格式化 JSON");
        return;
    }
    const auto dialect = quesail::compilerDialectFor(driver)
            .value_or(quesail::sql::compiler::Dialect::SQLite);
    if (p != profiles_.end() && quesail::isCommandDatabase(p->driver) &&
        p->driver != quesail::DatabaseKind::InfluxDb3)
        return;
    const auto db = query ? query->sessionDatabase : workspace->database,
               schema = query ? query->schema : source ? source->node.schema : QString{};
    QPointer<MainWindow> self(this);
    QPointer<WorkspacePane> guarded(source ? source : workspace);
    formatEditorAsync(
        editor, dialect, quesail::localStorePath(dataDirectory_), {},
        [guarded, id, db, schema] {
            if (!guarded || guarded->property("closingWorkspace").toBool() ||
                guarded->profileId != id)
                return false;
            if (auto *q = dynamic_cast<QueryPane *>(guarded.data()))
                return q->sessionDatabase == db && q->schema == schema;
            if (auto *snippet = qobject_cast<QuerySnippetPane *>(guarded.data()))
                return snippet->database == db;
            auto *s = dynamic_cast<SourcePane *>(guarded.data());
            return s && s->database == db && s->node.schema == schema &&
                   !sourceWorkspace(s)->property("closingWorkspace").toBool() &&
                   !s->loading && !s->saving;
        },
        [self](const QString &message) {
            if (self)
                self->status_->setText(message);
        });
}

void MainWindow::updateServerInfo(const QString &id, const QString &raw,
                                  quesail::DatabaseVersion detected) {
    if (raw.isEmpty())
        return;
    for (auto &p : profiles_)
        if (p.id == id) {
            if (p.serverVersion != raw || p.detectedVersion != detected) {
                const bool languageChanged =
                    quesail::compilerServerVersions(p.driver, p.version, p.detectedVersion, p.serverVersion) !=
                    quesail::compilerServerVersions(p.driver, p.version, detected, raw);
                p.serverVersion = raw;
                p.detectedVersion = detected;
                saveProfileMetadataAsync(store_, id, [raw, detected](quesail::ConnectionProfile &entry) { if (entry.serverVersion == raw && entry.detectedVersion == detected) return false; entry.serverVersion = raw; entry.detectedVersion = detected; return true; }, this, [this](const QString &err) {
                    if (!err.isEmpty()) status_->setText(err);
                    else lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
                });
                if (languageChanged) {
                    for (int i = 0; i < tabs_->count(); ++i) {
                        auto *workspace = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
                        if (!workspace || workspace->profileId != id)
                            continue;
                        if (auto *pane = qobject_cast<QueryPane *>(workspace))
                            pane->updateEditorContext(p);
                        else if (auto *snippet = qobject_cast<QuerySnippetPane *>(workspace);
                                 snippet && quesail::isMySqlFamily(p.driver))
                            snippet->sqlEditor()->setDatabaseContext(p, snippet->database);
                    }
                }
            }
            navigation_->updateConnectionTooltip(p);
            break;
        }
}
void MainWindow::editFocused(int operation) {
    for (auto *target = QApplication::focusWidget(); target && target != this;
         target = target->parentWidget()) {
        if (auto *text = qobject_cast<QPlainTextEdit *>(target)) {
            if (operation == 0)
                text->undo();
            else if (operation == 1)
                text->redo();
            else if (operation == 2)
                text->cut();
            else if (operation == 3)
                text->copy();
            else if (operation == 4)
                text->paste();
            return;
        }
        if (auto *text = qobject_cast<QLineEdit *>(target)) {
            if (operation == 0)
                text->undo();
            else if (operation == 1)
                text->redo();
            else if (operation == 2)
                text->cut();
            else if (operation == 3)
                text->copy();
            else if (operation == 4)
                text->paste();
            return;
        }
        if (auto *grid = qobject_cast<QTableView *>(target)) {
            if (operation == 3)
                try {
                    const auto role =
                        dynamic_cast<DataGridModel *>(grid->model())
                            ? Qt::EditRole
                        : dynamic_cast<ResultModel *>(grid->model())
                            ? Qt::UserRole
                            : Qt::DisplayRole;
                    auto text =
                        quesail::ui::resultSelectionText(grid, false, role);
                    if (!text.isNull())
                        QApplication::clipboard()->setText(text);
                } catch (const std::exception &e) {
                    showError("复制失败", QString::fromUtf8(e.what()));
                }
            return;
        }
        if (auto *problems = qobject_cast<SqlProblemsPane *>(target)) {
            if (operation == 3) problems->copySelectedDiagnostics();
            return;
        }
        if (auto *msgs = qobject_cast<QueryMessages *>(target)) {
            if (operation == 3) msgs->copySelectedMessages();
            return;
        }
    }
}

void MainWindow::refreshPaneTheme(QWidget *pane) {
    if (!pane)
        return;
    for (auto *editor : pane->findChildren<SqlEditor *>())
        editor->refreshTheme();
    for (auto *view : pane->findChildren<SqlReadOnlyView *>())
        view->refreshTheme();
    for (auto *itemView : pane->findChildren<QAbstractItemView *>()) {
        if (itemView && itemView->viewport())
            itemView->viewport()->update();
    }
    if (auto *canvas = pane->findChild<QWidget *>(QStringLiteral("erCanvas")))
        canvas->update();
}

void MainWindow::syncActiveTabAppearance(QWidget *pane) {
    if (!pane)
        return;
    const bool needTheme = (themeGeneration_ > 0 &&
                            pane->property("_quesailThemeGen").toULongLong() != themeGeneration_);
    const quint64 i18nGen = quesail::ui::currentI18nGeneration();
    const bool needI18n = (i18nGen > 0 &&
                           pane->property("_quesailI18nGen").toULongLong() != i18nGen);
    if (!needTheme && !needI18n)
        return;
    const bool freezeUpdates = pane->isVisible() && pane->updatesEnabled();
    if (freezeUpdates)
        pane->setUpdatesEnabled(false);
    const auto restoreUpdates = qScopeGuard([pane, freezeUpdates] {
        if (freezeUpdates && pane)
            pane->setUpdatesEnabled(true);
    });
    if (needTheme) {
        refreshPaneTheme(pane);
        pane->setProperty("_quesailThemeGen", themeGeneration_);
    }
    if (needI18n) {
        quesail::ui::retranslateWidgetTree(pane, false);
        pane->setProperty("_quesailI18nGen", i18nGen);
    }
}

void MainWindow::applyActiveTheme(const QString &themeSetting, bool persist) {
    const QString normalized = quesail::normalizeThemeSetting(themeSetting);
    preferences_.themeMode = normalized;
    const bool freezeMain = isVisible() && updatesEnabled();
    if (freezeMain)
        setUpdatesEnabled(false);
    const auto restoreMain = qScopeGuard([this, freezeMain] {
        if (freezeMain)
            setUpdatesEnabled(true);
    });
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (auto *hints = QGuiApplication::styleHints()) {
        if (normalized == QLatin1String("system"))
            hints->unsetColorScheme();
    }
#endif
    const QString resolved = quesail::ui::resolveThemeId(normalized);
    quesail::ui::setCurrentThemeId(resolved);
#if QT_VERSION >= QT_VERSION_CHECK(6, 8, 0)
    if (auto *hints = QGuiApplication::styleHints()) {
        if (normalized != QLatin1String("system")) {
            hints->setColorScheme(quesail::activeThemeSpec().isDark ? Qt::ColorScheme::Dark
                                                                   : Qt::ColorScheme::Light);
        }
    }
#endif
    quesail::ui::applyTheme(this);
    ++themeGeneration_;

    for (auto *editor : findChildren<SqlEditor *>()) {
        if (!isInInactiveTabPage(editor, tabs_))
            editor->refreshTheme();
    }
    for (auto *view : findChildren<SqlReadOnlyView *>()) {
        if (!isInInactiveTabPage(view, tabs_))
            view->refreshTheme();
    }
    for (auto *itemView : findChildren<QAbstractItemView *>()) {
        if (itemView && itemView->viewport() && !isInInactiveTabPage(itemView, tabs_))
            itemView->viewport()->update();
    }
    if (QWidget *activePage = tabs_ ? tabs_->currentWidget() : nullptr)
        activePage->setProperty("_quesailThemeGen", themeGeneration_);
    quesail::ui::notifyThemeRefreshes();
    for (QWidget *top : QApplication::topLevelWidgets()) {
        if (auto *dlg = qobject_cast<QDialog *>(top);
            dlg && dlg->objectName() == QLatin1String("applicationSettings")) {
            const bool freezeDlg = dlg->isVisible() && dlg->updatesEnabled();
            if (freezeDlg)
                dlg->setUpdatesEnabled(false);
            quesail::ui::applyPreferencesTheme(*dlg);
            if (freezeDlg)
                dlg->setUpdatesEnabled(true);
        }
    }

    const bool followSystem = (normalized == QLatin1String("system"));
    if (followSystemThemeAction_) {
        QSignalBlocker blocker(followSystemThemeAction_);
        followSystemThemeAction_->setChecked(followSystem);
    }
    for (auto *act : themeChoiceActions_) {
        if (!act)
            continue;
        QSignalBlocker blocker(act);
        act->setChecked(!followSystem && act->property("themeId").toString() == resolved);
    }

    if (persist) {
        try {
            saveApplicationSettings(quesail::localStorePath(dataDirectory_), preferences_);
        } catch (const std::exception &e) {
            status_->setText(QString::fromUtf8(e.what()));
        }
    }
}

void MainWindow::applyActiveUiFont(const QString &family, int sizePx) {
    preferences_.uiFontFamily = family.trimmed();
    preferences_.uiFontSize = qBound(10, sizePx, 20);
    quesail::ui::setActiveUiFont(preferences_.uiFontFamily, preferences_.uiFontSize);
    const bool freezeMain = isVisible() && updatesEnabled();
    if (freezeMain)
        setUpdatesEnabled(false);
    const auto restoreMain = qScopeGuard([this, freezeMain] {
        if (freezeMain)
            setUpdatesEnabled(true);
    });
    quesail::ui::applyTheme(this);
    quesail::ui::notifyThemeRefreshes();
    for (QWidget *top : QApplication::topLevelWidgets()) {
        if (auto *dlg = qobject_cast<QDialog *>(top);
            dlg && dlg->objectName() == QLatin1String("applicationSettings")) {
            const bool freezeDlg = dlg->isVisible() && dlg->updatesEnabled();
            if (freezeDlg)
                dlg->setUpdatesEnabled(false);
            quesail::ui::applyPreferencesTheme(*dlg);
            if (freezeDlg)
                dlg->setUpdatesEnabled(true);
        }
    }
}

void MainWindow::applyActiveLanguage(quesail::UiLanguage lang, bool persist) {
    quesail::setCurrentUiLanguage(lang);
    preferences_.uiLanguage = quesail::uiLanguageKey(lang);

    for (auto it = languageChoiceActions_.cbegin(); it != languageChoiceActions_.cend(); ++it) {
        if (it.value()) {
            QSignalBlocker blocker(it.value());
            it.value()->setChecked(it.key() == lang);
        }
    }

    retranslateUi();
    quesail::evictInactiveUiLanguages(lang);

    if (persist) {
        try {
            saveApplicationSettings(quesail::localStorePath(dataDirectory_), preferences_);
        } catch (const std::exception &e) {
            status_->setText(QString::fromUtf8(e.what()));
        }
        status_->setText(quesail::trText(QStringLiteral("语言偏好已保存：%1")).arg(quesail::uiLanguageLabel(lang)));
    }
}

void MainWindow::updateWindowTitle() {
    if (appLock_ && appLock_->isLocked()) { setWindowTitle(quesail::trText(QStringLiteral("Quesail — 已锁定"))); return; }
    QString version = QCoreApplication::applicationVersion().trimmed();
    if (version.isEmpty()) version = quesail::versionString();
    const QString title = version.isEmpty()
        ? quesail::trText(primaryInstance_ ? QStringLiteral("Quesail — 数据库工作台") : QStringLiteral("Quesail — 数据库工作台（新实例）"))
        : quesail::trText(primaryInstance_ ? QStringLiteral("Quesail v%1 — 数据库工作台") : QStringLiteral("Quesail v%1 — 数据库工作台（新实例）")).arg(version);
    setProperty("_qI18nTitleKey", QVariant()); setProperty("_qI18nTitleOut", QVariant()); setWindowTitle(title);
}

void MainWindow::refreshDynamicLanguageLabels() {
    updateWindowTitle();
    refreshConnectionStates();
    if (navigation_) {
        for (auto *view : navigation_->findChildren<QAbstractItemView *>()) {
            if (view && view->viewport())
                view->viewport()->update();
        }
    }
    if (taskCenter_)
        taskCenter_->retranslate();
    for (int i = 0; i < tabs_->count(); ++i) {
        QWidget *page = tabs_->widget(i);
        if (page && !page->property("workspaceCustomTitle").toString().trimmed().isEmpty())
            continue;
        if (auto *pane = qobject_cast<QueryPane *>(page)) {
            const int autoIdx = pane->property("_autoQueryTabIndex").toInt();
            if (autoIdx > 0 && pane->script.path.isEmpty()) {
                const QString nextBase = quesail::trText(QStringLiteral("查询 %1")).arg(autoIdx);
                pane->setProperty("queryBaseTitle", nextBase);
                tabs_->setTabText(i, nextBase + (pane->dirty() ? QStringLiteral(" *") : QString()));
            }
        } else if (auto *dataPane = qobject_cast<DataPane *>(page)) {
            tabs_->setTabText(i, dataPane->tabTitle());
        } else if (qobject_cast<ObjectsPane *>(page)) {
            tabs_->setTabText(i, quesail::trText(QStringLiteral("对象")));
        } else if (auto *tablePane = qobject_cast<TablePane *>(page)) {
            tabs_->setTabText(i, tablePane->tabTitle());
        } else if (const QString staticKey = page ? page->property("_qI18nTabKey").toString() : QString{};
                   !staticKey.isEmpty()) {
            tabs_->setTabText(i, quesail::trText(staticKey));
        }
    }
}

void MainWindow::retranslateUi() {
    quesail::ui::bumpI18nGeneration();
    quesail::ui::retranslateAllTopLevelWidgets(true);
    refreshDynamicLanguageLabels();
}

void MainWindow::changeEvent(QEvent *event) {
    QMainWindow::changeEvent(event);
    if (event && event->type() == QEvent::LanguageChange)
        refreshDynamicLanguageLabels();
}


bool MainWindow::event(QEvent *e) {
    if (e && e->type() == QEvent::WindowActivate)
        reloadSharedConnectionsIfChanged();
    return QMainWindow::event(e);
}

void MainWindow::prepareDocumentationScreenshot() {
    resize(1440, 900);
    auto *active = dynamic_cast<WorkspacePane *>(tabs_ ? tabs_->currentWidget() : nullptr);
    if (active && !active->profileId.isEmpty() && navigation_) {
        const QString profileId = active->profileId;
        if (auto *item = navigation_->connectionItem(profileId)) {
            navigation_->openConnection(item);
            QTimer::singleShot(450, this, [this, profileId] {
                if (!navigation_)
                    return;
                auto *root = navigation_->connectionItem(profileId);
                if (!root)
                    return;
                root->setExpanded(true);
                for (int i = 0; i < root->childCount() && i < 2; ++i) {
                    if (auto *child = root->child(i))
                        child->setExpanded(true);
                }
            });
        }
    }
    QTimer::singleShot(250, this, [this] {
        auto *widget = tabs_ ? tabs_->currentWidget() : nullptr;
        if (qobject_cast<QueryPane *>(widget))
            runCurrent();
        else if (auto *data = qobject_cast<DataPane *>(widget))
            data->requestRefresh();
    });
}
