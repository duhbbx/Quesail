#include "main_window.hpp"
#include "metadata_controller.hpp"
#include "lazy_workspace_pane.hpp"
#include "quesail/i18n.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "theme_style.hpp"
#include <QListWidget>
#include "query_session_controller.hpp"
#include "navigation_pane.hpp"
#include "query_snippet_controller.hpp"
#include "connection_controller.hpp"
#include "query_pane.hpp"
#include "data_pane.hpp"
#include "table_pane.hpp"
#include "source_pane.hpp"
#include "debug_pane.hpp"
#include "ssh_pane.hpp"
#include "redis_browser_pane.hpp"
#include "redis_workspace_tools.hpp"
#include "search_workbench_pane.hpp"
#include "mongo_workbench_pane.hpp"
#include "mq_workbench_pane.hpp"
#include "graph_workbench_pane.hpp"
#include "olap_ts_workbench_pane.hpp"
#include "er_pane.hpp"
#include "event_workspace.hpp"
#include "object_design_pane.hpp"
#include "database_action_form.hpp"
#include "quesail/driver_packages.hpp"
#include <QAbstractButton>
#include <QApplication>
#include "message_dialog.hpp"
#include "components.hpp"
#include "expired_password_dialog.hpp"
#include "quick_action_icons.hpp"
#include <QPushButton>
#include <QScopeGuard>
#include <QTabWidget>
#include <QThreadPool>
#include <QTimer>
#include <atomic>
#include <memory>

namespace {
void setDialogButtonText(QAbstractButton *button, const QString &key) {
    if (!button)
        return;
    const QString text = quesail::trText(key);
    button->setProperty("_qI18nKey", key);
    button->setProperty("_qI18nOut", text);
    button->setProperty("_qI18nTouched", true);
    button->setText(text);
}

QMessageBox::StandardButton promptSaveBeforeClose(
    QWidget *parent,
    const QString &objectName,
    const QString &title,
    const QString &text,
    bool saveEnabled = true) {
    quesail::ui::MessageDialog box(
        QMessageBox::Question, title, text,
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, parent);
    box.setObjectName(objectName);
    setDialogButtonText(box.button(QMessageBox::Discard), QStringLiteral("不保存并关闭"));
    if (auto *save = box.button(QMessageBox::Save))
        save->setEnabled(saveEnabled);
    box.setDefaultButton(QMessageBox::Cancel);
    return static_cast<QMessageBox::StandardButton>(box.exec());
}

bool discardChanges(QWidget* parent,const QString& title,const QString& text) {
    quesail::ui::MessageDialog box(QMessageBox::Question,title,text,QMessageBox::Discard|QMessageBox::Cancel,parent);
    box.setObjectName("workspaceDiscardChanges");
    setDialogButtonText(box.button(QMessageBox::Discard), QStringLiteral("放弃修改并关闭"));
    setDialogButtonText(box.button(QMessageBox::Cancel), QStringLiteral("返回自行处理"));
    box.setDefaultButton(QMessageBox::Cancel);
    return box.exec()==QMessageBox::Discard;
}
bool transactionOpen(const QueryPane* pane) {
    return pane->transactionState==quesail::TransactionState::Active ||
        pane->transactionState==quesail::TransactionState::Failed ||
        pane->transactionState==quesail::TransactionState::Unknown;
}
}

bool MainWindow::prepareWorkspaceClose(WorkspacePane* pane,bool transactionConfirmed) {
    if (auto *lazy = dynamic_cast<LazyWorkspacePane *>(pane); lazy && !lazy->mayHaveUnsavedChanges())
        return true;
    const auto title=tabs_->tabText(tabs_->indexOf(pane));
    if (auto *editor = dynamic_cast<EventEditorPane *>(pane)) {
        if (editor->isSaving()) {
            status_->setText("请等待事件保存完成再关闭标签");
            return false;
        }
        if (editor->hasDraftChanges()) {
            tabs_->setCurrentWidget(pane);
            return discardChanges(this, "关闭事件设计", quesail::trText(QString("放弃“%1”尚未保存的事件修改？")).arg(title));
        }
    }
    if (auto *designer = dynamic_cast<ObjectDesignPane *>(pane)) {
        if (designer->isOperationInProgress()) {
            status_->setText("请等待对象操作完成后再关闭标签");
            return false;
        }
        if (designer->hasDraftChanges()) {
            tabs_->setCurrentWidget(pane);
            return discardChanges(this, designer->closeConfirmTitle(),
                                  designer->closeConfirmMessage(title));
        }
    }
    if (!transactionConfirmed && databaseConsoleHasTransaction(pane)) {
        tabs_->setCurrentWidget(pane);
        return quesail::ui::MessageDialog::question(this, "未提交事务", "关闭命令列会回滚未提交事务。继续关闭？",
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes;
    }
    if(auto* query=dynamic_cast<QueryPane*>(pane)) {
        query->finishResultCellEditing();
        if (query->hasResultEdits()) {
            tabs_->setCurrentWidget(pane);
            if (!discardChanges(this, "关闭查询结果", quesail::trText(QString("“%1”中有尚未提交的数据修改。放弃修改并关闭？")).arg(title)))
                return false;
        }
        if(preferences_.confirmCloseUnsavedQueryTab && query->kind==quesail::WorkspaceTabKind::Query && query->dirty()) {
            tabs_->setCurrentWidget(pane);
            const auto choice = promptSaveBeforeClose(
                this, QStringLiteral("workspaceSaveSql"),
                quesail::trText(QStringLiteral("保存 SQL 草稿")),
                quesail::trText(QStringLiteral("“%1”的 SQL 有未保存修改。关闭前是否保存到文件？")).arg(title),
                true);
            if(choice!=QMessageBox::Save && choice!=QMessageBox::Discard)return false;
            if(choice==QMessageBox::Save && !query->saveSqlFile())return false;
        }
        if(!transactionConfirmed && transactionOpen(query)) {
            tabs_->setCurrentWidget(pane);
            quesail::ui::MessageDialog box(QMessageBox::Warning,"未提交事务",quesail::trText(QString("关闭“%1”将关闭查询会话并回滚未提交事务。继续关闭？")).arg(title),QMessageBox::Yes|QMessageBox::Cancel,this);
            box.setObjectName("workspaceCloseTransaction");
            if (auto *yes = box.button(QMessageBox::Yes)) {
                const QString yesText = quesail::trText(QStringLiteral("回滚并关闭"));
                yes->setProperty("_qI18nKey", QStringLiteral("回滚并关闭"));
                yes->setProperty("_qI18nOut", yesText);
                yes->setProperty("_qI18nTouched", true);
                yes->setText(yesText);
            }
            box.setDefaultButton(QMessageBox::Cancel);
            if(box.exec()!=QMessageBox::Yes)return false;
        }
    } else if (auto *snippet = qobject_cast<QuerySnippetPane *>(pane); snippet && snippet->dirty()) {
        tabs_->setCurrentWidget(pane);
        return discardChanges(this, "关闭查询片段", quesail::trText(QString("放弃“%1”尚未保存的片段修改并关闭？")).arg(title));
    } else if(auto* data=dynamic_cast<DataPane*>(pane)) {
        data->finishCellEditing();
        if(data->dirty()) {
            tabs_->setCurrentWidget(pane);
            if(!discardChanges(this,"关闭数据页",quesail::trText(QString("“%1”仍有尚未提交的数据修改。关闭将放弃这些本地修改，不会自动提交到数据库。")).arg(title)))return false;
        }
    } else if(auto* table=dynamic_cast<TablePane*>(pane)) {
        table->commitEditor();
        if(table->dirty()) {
            tabs_->setCurrentWidget(pane);
            if(!discardChanges(this,"关闭表设计",quesail::trText(QString("放弃“%1”尚未保存的表结构修改并关闭？")).arg(title)))return false;
        }
    } else if(auto* diagram=dynamic_cast<ErPane*>(pane)) {
        tabs_->setCurrentWidget(pane);
        return diagram->prepareClose();
    } else if(auto* source=dynamic_cast<SourcePane*>(pane);source && source->debugging()) {
        tabs_->setCurrentWidget(pane);source->debugger->stop();
        quesail::ui::MessageDialog::information(this,"正在停止调试","正在终止调试并释放目标会话。待调试状态显示已停止后可关闭标签；普通查询结果会保留。");return false;
    } else if (auto *split = dynamic_cast<PackageSplitPane *>(pane); split && split->dirty()) {
        tabs_->setCurrentWidget(pane);
        const auto parts = split->spec->dirty() && split->body->dirty() ? "包头和包体" :
            split->spec->dirty() ? "包头" : "包体";
        return discardChanges(this, "关闭并排编辑",
            quesail::trText(QString("放弃“%1”尚未保存的%2修改并关闭？")).arg(split->spec->node.object, parts));
    } else if(auto* source=dynamic_cast<SourcePane*>(pane);source && source->dirty()) {
        tabs_->setCurrentWidget(pane);
        const bool canSave = source->loaded && !source->needsReload && !service_.busy() &&
                             source->save && source->save->isEnabled();
        const auto choice = promptSaveBeforeClose(
            this, QStringLiteral("workspaceDiscardChanges"),
            quesail::trText(QStringLiteral("保存对象定义")),
            quesail::trText(QStringLiteral("“%1”的对象定义有未保存修改。关闭前是否保存？")).arg(title),
            canSave);
        if (choice == QMessageBox::Discard)
            return true;
        if (choice != QMessageBox::Save)
            return false;
        source->setProperty("_quesailCloseAfterSave", true);
        QTimer::singleShot(0, this, [this, guarded = QPointer<SourcePane>(source)] {
            if (!guarded || tabs_->indexOf(sourceWorkspace(guarded)) < 0)
                return;
            auto conn = std::make_shared<QMetaObject::Connection>();
            *conn = connect(
                &service_, &quesail::QueryService::sourceDesignCompleted, this,
                [this, guarded, conn](const QString &id, const quesail::SourceDesignResult &result) {
                    if (!guarded || id != guarded->requestId)
                        return;
                    QObject::disconnect(*conn);
                    if (!guarded->property("_quesailCloseAfterSave").toBool())
                        return;
                    guarded->setProperty("_quesailCloseAfterSave", false);
                    if (result.error.isEmpty() && !result.cancelled && !result.deleted &&
                        result.refreshError.isEmpty() && !guarded->dirty()) {
                        const QPointer<WorkspacePane> target(sourceWorkspace(guarded));
                        QTimer::singleShot(0, this, [this, target] {
                            if (target && tabs_->indexOf(target) >= 0)
                                requestCloseWorkspaceTab(target);
                        });
                    }
                });
            saveSource(guarded);
            if (!guarded || !guarded->saving) {
                QObject::disconnect(*conn);
                if (guarded)
                    guarded->setProperty("_quesailCloseAfterSave", false);
            }
        });
        return false;
    }
    return true;
}

void MainWindow::disposeWorkspacePane(WorkspacePane* pane) {
    const auto index=tabs_->indexOf(pane);if(index<0)return;
    if(auto* diagram=dynamic_cast<ErPane*>(pane))diagram->forgetDraft();
    if(auto* query=dynamic_cast<QueryPane*>(pane))querySessions_->release(*query,false);
    if(auto* data=dynamic_cast<DataPane*>(pane)) {
        if (!data->profileId.isEmpty() && !data->tableNode().object.isEmpty()) {
            if (lastDataPaneViews_.size() >= 200)
                lastDataPaneViews_.clear();
            lastDataPaneViews_.insert(dataPaneViewKey(data->profileId, data->tableNode()), data->viewSettings());
        }
        data->cancelLoad();
    }
    if(auto* ssh=dynamic_cast<SshPane*>(pane))ssh->disconnectHost();
    if(auto* redis=dynamic_cast<RedisBrowserPane*>(pane))redis->disconnect();
    if(auto* console=dynamic_cast<RedisConsolePane*>(pane))console->disconnect();
    if(auto* search=dynamic_cast<SearchWorkbenchPane*>(pane))search->disconnect();
    if(auto* mongo=dynamic_cast<MongoWorkbenchPane*>(pane))mongo->disconnect();
    if(auto* mq=dynamic_cast<MqWorkbenchPane*>(pane))mq->disconnect();
    if(auto* graph=dynamic_cast<GraphWorkbenchPane*>(pane))graph->disconnect();
    if(auto* olap=dynamic_cast<OlapTsWorkbenchPane*>(pane))olap->disconnect();
    if (sourcePane_ && sourceWorkspace(sourcePane_) == pane && sourcePane_->loading) {
        sourcePane_.clear();
        service_.cancel();
    }
    tabs_->removeTab(index);
    pane->deleteLater();
    auto *trimTimer = findChild<QTimer *>(QStringLiteral("quesailTrimResourcesTimer"), Qt::FindDirectChildrenOnly);
    if (!trimTimer) {
        trimTimer = new QTimer(this);
        trimTimer->setObjectName(QStringLiteral("quesailTrimResourcesTimer"));
        trimTimer->setSingleShot(true);
        trimTimer->setInterval(2500);
        connect(trimTimer, &QTimer::timeout, this, [] {
            quesail::ui::trimMacHiddenWindowResources();
            static std::atomic_bool heapTrimInFlight{false};
            if (!heapTrimInFlight.exchange(true)) {
                QThreadPool::globalInstance()->start([] {
                    const auto reset = qScopeGuard([] { heapTrimInFlight.store(false); });
                    quesail::releaseUnusedProcessMemory();
                });
            }
        });
    }
    trimTimer->start();
    returnFromDriverManager(pane);
}

void MainWindow::requestCloseWorkspaceTab(WorkspacePane* pane) {
    if(!pane || tabs_->indexOf(pane)<0)return;
    closeWorkspacePanes({QPointer<WorkspacePane>(pane)});
}

void MainWindow::closeWorkspacePanes(const QVector<QPointer<WorkspacePane>>& targets,const QString& editAfter,bool transactionConfirmed) {
    if(workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty()) {status_->setText("正在处理标签关闭，请稍候");return;}
    workspaceCloseFlow_=true;
    const auto restoreControls=qScopeGuard([this]{workspaceCloseFlow_=false;refreshWorkspaceActivity();});
    QVector<QPointer<WorkspacePane>> resolvedTargets = targets;
    for(const auto& ptr:resolvedTargets)if(ptr && tabs_->indexOf(ptr)>=0) {
        if (auto* query = qobject_cast<QueryPane*>(ptr.data()); query && query->committingResultEdits()) {
            tabs_->setCurrentWidget(ptr);
            status_->setText("请等待查询结果的提交完成，或先停止提交。");
            return;
        }
        if (auto *query = qobject_cast<QueryPane *>(ptr.data()); query && query->savingScript()) {
            status_->setText("请等待 SQL 文件保存完成再关闭标签");
            return;
        }
        const auto* data=dynamic_cast<DataPane*>(ptr.data());
        const bool dataWrite=data && data->isCommitting();
        const auto* table=dynamic_cast<TablePane*>(ptr.data());
        const bool tableOperation=table && table->designInProgress();
        const bool sourceWrite = sourcePane_ && sourceWorkspace(sourcePane_) == ptr && sourcePane_->saving;
        const auto *designer = dynamic_cast<ObjectDesignPane *>(ptr.data());
        const bool designerOperation = designer && designer->isOperationInProgress();
        if(service_.busy() && (tableOperation || dataWrite || sourceWrite || designerOperation)) {
            tabs_->setCurrentWidget(ptr);
            quesail::ui::MessageDialog::information(this,"标签正在处理数据","此标签正在读取或保存数据库对象。请等待操作完成，或先使用该页的停止按钮，再关闭标签。");return;
        }
        if(auto* query=dynamic_cast<QueryPane*>(ptr.data());query && query->executing && !transactionConfirmed) {
            quesail::ui::MessageDialog box(QMessageBox::Warning,"停止查询并关闭","此查询仍在执行。停止并关闭会话可能回滚未提交事务，已经提交的修改不会撤销。是否停止并关闭？",QMessageBox::Yes|QMessageBox::Cancel,this);
            box.setObjectName("workspaceStopAndClose");box.button(QMessageBox::Yes)->setText("停止并关闭");box.setDefaultButton(QMessageBox::Cancel);
            if(box.exec()!=QMessageBox::Yes)return;
            transactionConfirmed=true;
        }
    }
    // Confirm every draft first. Cancelling a later prompt leaves every tab and
    // transaction in this batch in place; saving a chosen SQL file is retained.
    for(auto& ptr:resolvedTargets)if(ptr && tabs_->indexOf(ptr)>=0) {
        if (auto *lazy = dynamic_cast<LazyWorkspacePane *>(ptr.data()); lazy && lazy->mayHaveUnsavedChanges()) {
            const int idx = tabs_->indexOf(lazy);
            const QString kindKey = lazy->sessionEntry().value(QStringLiteral("kind")).toString(QStringLiteral("query"));
            if (kindKey == QLatin1String("query")) {
                const QString title = tabs_->tabText(idx);
                const auto choice = promptSaveBeforeClose(
                    this, QStringLiteral("workspaceSaveSql"),
                    quesail::trText(QStringLiteral("保存 SQL 草稿")),
                    quesail::trText(QStringLiteral("“%1”的 SQL 有未保存修改。关闭前是否保存到文件？")).arg(title),
                    true);
                if (choice == QMessageBox::Discard)
                    continue;
                if (choice != QMessageBox::Save) {
                    status_->setText("已取消关闭，相关标签和未提交事务已保留");
                    return;
                }
                ptr = materializeLazyTab(idx);
                if (auto *query = qobject_cast<QueryPane *>(ptr.data()); !query || !query->saveSqlFile()) {
                    status_->setText("已取消关闭，相关标签和未提交事务已保留");
                    return;
                }
                continue;
            }
            ptr = materializeLazyTab(idx);
        }
        if (ptr && tabs_->indexOf(ptr)>=0 && !prepareWorkspaceClose(ptr,transactionConfirmed)) {
            if (ptr && ptr->property("_quesailCloseAfterSave").toBool())
                status_->setText(quesail::trText(QStringLiteral("正在保存对象定义，保存成功后将自动关闭标签")));
            else
                status_->setText("已取消关闭，相关标签和未提交事务已保留");
            return;
        }
    }
    pendingCloseEdit_=editAfter;
    for(const auto& ptr:resolvedTargets)if(ptr && tabs_->indexOf(ptr)>=0) {
        if(auto* query=dynamic_cast<QueryPane*>(ptr.data()))query->astView->prepareForClose();
        ptr->setProperty("closingWorkspace",true);ptr->setEnabled(false);if(auto* query=dynamic_cast<QueryPane*>(ptr.data()))query->editor->setReadOnly(true);pendingCloseTabs_<<ptr;
    }
    for(const auto& ptr:pendingCloseTabs_)if(auto* query=dynamic_cast<QueryPane*>(ptr.data());query && query->executing)
        querySessions_->cancel(*query);
    refreshWorkspaceActivity();
    status_->setText("正在关闭相关标签…");
    QTimer::singleShot(0,this,&MainWindow::finishPendingWorkspaceClose);
}

void MainWindow::finishPendingWorkspaceClose() {
    if(workspaceCloseFlow_ || pendingCloseTabs_.isEmpty())return;
    for(const auto& ptr:pendingCloseTabs_)if(auto* query=dynamic_cast<QueryPane*>(ptr.data());query && query->executing)return;
    const auto targets=pendingCloseTabs_;const auto editing=pendingCloseEdit_;
    pendingCloseTabs_.clear();pendingCloseEdit_.clear();
    for(const auto& ptr:targets)if(ptr) {
        ptr->setProperty("closingWorkspace",false);ptr->setEnabled(true);disposeWorkspacePane(ptr);
    }
    refreshWorkspaceActivity();status_->setText("标签已关闭");
    if(!editing.isEmpty()) {pendingEditAfterClose_=editing;QTimer::singleShot(0,this,&MainWindow::resumeConnectionEdit);}
}

void MainWindow::resumeConnectionEdit() {
    if(pendingEditAfterClose_.isEmpty())return;
    if(workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty() || service_.operationBusy() || service_.catalogBusy() || QApplication::activeModalWidget()) {
        QTimer::singleShot(100,this,&MainWindow::resumeConnectionEdit);return;
    }
    const auto id=pendingEditAfterClose_;pendingEditAfterClose_.clear();connectionController_->edit(id);
}

bool MainWindow::confirmConnectionTabClosure(const QString& id) {
    QVector<QPointer<WorkspacePane>> targets;
    auto* list = new QListWidget;
    bool running = false;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto* pane = dynamic_cast<WorkspacePane*>(tabs_->widget(i));
        if (!pane || pane->profileId != id) continue;
        targets << pane;
        auto title = tabs_->tabText(i);
        auto* row = new QListWidgetItem(tabs_->tabIcon(i), title, list);
        row->setToolTip(title.endsWith(" *") ? "有未保存修改" : title);
        if (auto* query = dynamic_cast<QueryPane*>(pane); query && query->executing) running = true;
    }
    if (targets.isEmpty()) {
        delete list;
        return true;
    }
    const auto summary = quesail::trText(QString("此连接还有 %1 个打开的标签。关闭时会确认未保存修改，未提交的查询事务会回滚。%2"))
        .arg(targets.size()).arg(running ? "正在运行的查询会先停止。" : "");
    quesail::ui::Dialog dialog(this);
    dialog.setObjectName("connectionCloseTabsPrompt");
    dialog.setWindowTitle("编辑连接前关闭标签");
    dialog.resize(620, 390);
    auto* layout = quesail::ui::databaseActionForm::layout(dialog, "编辑连接前关闭标签", summary, "database");
    auto* panel = quesail::ui::databaseActionForm::panel(layout, "databaseActionPanel", 1);
    list->setObjectName("connectionCloseTabsList");
    list->setSelectionMode(QAbstractItemView::NoSelection);
    list->setMinimumHeight(120);
    panel->addWidget(list, 1);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
    auto* close = buttons->addButton("关闭相关标签并编辑", QDialogButtonBox::AcceptRole);
    close->setObjectName("closeConnectionTabsAndEdit");
    close->setProperty("primary", true);
    auto* cancel = buttons->button(QDialogButtonBox::Cancel);
    cancel->setText("取消");
    cancel->setDefault(true);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() == QDialog::Accepted)
        closeWorkspacePanes(targets, id, true);
    return false;
}

int MainWindow::disconnectProfilesUsingDriverPackage(quesail::DriverPackage package) {
    int disconnected = 0;
    for (int i = 0; i < int(profiles_.size()); ++i) {
        const auto &profile = profiles_.at(i);
        if (quesail::managedPackageForDriver(profile.driver) != package)
            continue;
        bool touched = service_.isConnected(profile.id);
        for (int tab = 0; tab < tabs_->count(); ++tab) {
            auto *w = tabs_->widget(tab);
            if (auto *data = dynamic_cast<DataPane *>(w); data && data->profileId == profile.id) {
                data->stopAutomaticRefresh();
                data->cancelLoad();
                touched = true;
            }
            if (auto *mongo = dynamic_cast<MongoWorkbenchPane *>(w); mongo && mongo->profileId == profile.id) {
                mongo->disconnect();
                touched = true;
            }
            if (auto *mq = dynamic_cast<MqWorkbenchPane *>(w); mq && mq->profileId == profile.id) {
                mq->disconnect();
                touched = true;
            }
            if (auto *graph = dynamic_cast<GraphWorkbenchPane *>(w); graph && graph->profileId == profile.id) {
                graph->disconnect();
                touched = true;
            }
            if (auto *olap = dynamic_cast<OlapTsWorkbenchPane *>(w); olap && olap->profileId == profile.id) {
                olap->disconnect();
                touched = true;
            }
        }
        if (!touched)
            continue;
        querySessions_->disconnectProfile(profile.id);
        if (auto *item = navigation_->connectionItem(profile.id))
            navigation_->clearConnectionCatalog(item);
        ++disconnected;
    }
    if (disconnected > 0) {
        refreshObjectsPanes();
        refreshWorkspaceActivity();
    }
    return disconnected;
}

void MainWindow::installNavigationConnectionCloseWiring() {
    connect(navigation_, &NavigationPane::closeConnectionRequested, this, [this](const QString &profileId) {
        QTimer::singleShot(0, this, [this, profileId] {
            if (auto *item = navigation_->connectionItem(profileId))
                closeConnection(item);
        });
    });
    connect(navigation_, &NavigationPane::connectionExpanded, this, [this](const QString &profileId) {
        if (metadata_ && metadata_->isManuallyDisconnected(profileId)) {
            metadata_->clearManuallyDisconnected(profileId);
            refreshConnectionStates();
        }
    });
    connect(navigation_, &NavigationPane::closeGroupConnectionsRequested, this, [this](const QString &groupId) {
        QTimer::singleShot(0, this, [this, groupId] { closeGroupConnections(groupId); });
    });
    connect(navigation_, &NavigationPane::closeAllConnectionsRequested, this, [this] {
        QTimer::singleShot(0, this, [this] { closeAllConnections(); });
    });
    connect(navigation_, &NavigationPane::passwordExpiredDetected, this,
            [this](const QString &profileId, const QString &errorMessage) {
                QTimer::singleShot(0, this, [this, profileId, errorMessage] {
                    handleExpiredPasswordError(profileId, errorMessage, true);
                });
            });
    connect(querySessions_, &QuerySessionController::passwordExpiredDetected, this,
            [this](const QString &profileId, const QString &errorMessage) {
                QTimer::singleShot(0, this, [this, profileId, errorMessage] {
                    handleExpiredPasswordError(profileId, errorMessage, false);
                });
            });
}

void MainWindow::attachCloseAllConnectionsMenuAction(QMenu *connectionsMenu) {
    if (!connectionsMenu)
        return;
    disconnectAllAction_ = quesail::ui::addIconAction(
        *connectionsMenu, quesail::ui::QuickActionIcon::Disconnect,
        QStringLiteral("断开全部会话"), this, &MainWindow::closeAllConnections);
    disconnectAllAction_->setObjectName(QStringLiteral("menuCloseAllConnections"));
    disconnectAllAction_->setEnabled(false);
}

void MainWindow::updateCloseAllConnectionsMenuAction() {
    if (!disconnectAllAction_ || !navigation_)
        return;
    const QStringList openIds = navigation_->openConnectionIds();
    bool hasNonSsh = false;
    for (const QString &id : openIds) {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == id; });
        if (it == profiles_.cend() || it->driver != quesail::DatabaseKind::Ssh) {
            hasNonSsh = true;
            break;
        }
    }
    disconnectAllAction_->setEnabled(!openIds.isEmpty() && (!service_.busy() || !hasNonSsh));
}

int MainWindow::closeConnections(const QStringList &profileIds,
                                 const QString &scopeLabel,
                                 bool confirm) {
    if (!navigation_ || navigation_->dialogOpen())
        return 0;
    QStringList targets;
    int dbCount = 0;
    for (const QString &rawId : profileIds) {
        const QString id = rawId.trimmed();
        if (id.isEmpty() || targets.contains(id))
            continue;
        bool openSsh = false;
        for (auto *pane : sshPanes()) {
            if (pane->profileId == id) {
                openSsh = true;
                break;
            }
        }
        bool openWorkbench = false;
        if (tabs_) {
            for (int tab = 0; tab < tabs_->count(); ++tab) {
                auto *w = tabs_->widget(tab);
                if (auto *mongo = dynamic_cast<MongoWorkbenchPane *>(w); mongo && mongo->profileId == id) openWorkbench = true;
                else if (auto *mq = dynamic_cast<MqWorkbenchPane *>(w); mq && mq->profileId == id) openWorkbench = true;
                else if (auto *graph = dynamic_cast<GraphWorkbenchPane *>(w); graph && graph->profileId == id) openWorkbench = true;
                else if (auto *olap = dynamic_cast<OlapTsWorkbenchPane *>(w); olap && olap->profileId == id) openWorkbench = true;
            }
        }
        const bool openDb = service_.isConnected(id) || navigation_->connectionOpen(id) || openWorkbench;
        if (!openDb && !openSsh)
            continue;
        targets.push_back(id);
        if (service_.isConnected(id) || openWorkbench || (!openSsh && navigation_->connectionOpen(id)))
            ++dbCount;
    }
    if (targets.isEmpty())
        return 0;
    if (dbCount > 0 && service_.busy()) {
        status_->setText(quesail::trText(QStringLiteral("当前有数据库操作正在执行，请稍后断开会话")));
        return 0;
    }
    if (confirm && dbCount > 0) {
        navigation_->setDialogOpen(true);
        const auto dialogClosed = qScopeGuard([this] { navigation_->setDialogOpen(false); });
        const QString promptText = scopeLabel.trimmed().isEmpty()
            ? quesail::trText(QStringLiteral("断开全部 %1 个活跃连接会话？未提交的 SQL 事务会回滚，查询文本、目录缓存和本地编辑草稿会保留。"))
                  .arg(int(targets.size()))
            : quesail::trText(QStringLiteral("断开分组「%1」中的 %2 个活跃连接会话？未提交的 SQL 事务会回滚，查询文本、目录缓存和本地编辑草稿会保留。"))
                  .arg(scopeLabel)
                  .arg(int(targets.size()));
        if (quesail::ui::MessageDialog::question(
                this, quesail::trText(QStringLiteral("断开会话")), promptText,
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
            return 0;
        }
        if (service_.busy()) {
            status_->setText(quesail::trText(QStringLiteral("当前有数据库操作正在执行，请稍后断开会话")));
            return 0;
        }
    }

    int closedCount = 0;
    for (const QString &id : targets) {
        bool touched = false;
        for (auto *pane : sshPanes()) {
            if (pane->profileId == id) {
                pane->disconnectSession();
                touched = true;
            }
        }
        if (tabs_) {
            for (int tab = 0; tab < tabs_->count(); ++tab) {
                auto *w = tabs_->widget(tab);
                if (auto *data = dynamic_cast<DataPane *>(w); data && data->profileId == id) {
                    data->stopAutomaticRefresh();
                    data->cancelLoad();
                } else if (auto *mongo = dynamic_cast<MongoWorkbenchPane *>(w); mongo && mongo->profileId == id) {
                    mongo->disconnect();
                    touched = true;
                } else if (auto *mq = dynamic_cast<MqWorkbenchPane *>(w); mq && mq->profileId == id) {
                    mq->disconnect();
                    touched = true;
                } else if (auto *graph = dynamic_cast<GraphWorkbenchPane *>(w); graph && graph->profileId == id) {
                    graph->disconnect();
                    touched = true;
                } else if (auto *olap = dynamic_cast<OlapTsWorkbenchPane *>(w); olap && olap->profileId == id) {
                    olap->disconnect();
                    touched = true;
                }
            }
        }
        const bool isSshProfile = std::any_of(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &p) { return p.id == id && p.driver == quesail::DatabaseKind::Ssh; });
        if (service_.isConnected(id)) {
            querySessions_->disconnectProfile(id);
            touched = true;
        }
        if (!isSshProfile && metadata_)
            metadata_->markManuallyDisconnected(id);
        if (auto *item = navigation_->connectionItem(id)) {
            navigation_->collapseConnectionKeepingCache(item);
            touched = true;
        }
        if (touched)
            ++closedCount;
    }
    if (closedCount > 0) {
        refreshObjectsPanes();
        navigation_->refreshGroupConnectionCounts();
        refreshWorkspaceActivity();
        status_->setText(quesail::trText(QStringLiteral("已断开 %1 个连接会话")).arg(closedCount));
    }
    return closedCount;
}

void MainWindow::closeGroupConnections(const QString &groupId) {
    if (!navigation_ || groupId.isEmpty())
        return;
    closeConnections(navigation_->openConnectionIdsInGroup(groupId),
                     navigation_->connectionGroupName(groupId));
}

void MainWindow::closeAllConnections() {
    if (!navigation_)
        return;
    closeConnections(navigation_->openConnectionIds(), {});
}

void MainWindow::handleExpiredPasswordError(const QString &profileId,
                                            const QString &errorMessage,
                                            bool retryOpenConnection) {
    if (!navigation_ || navigation_->dialogOpen())
        return;
    const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                 [&](const auto &p) { return p.id == profileId; });
    if (it == profiles_.cend())
        return;
    const auto support = quesail::detectExpiredPasswordSupport(*it, errorMessage);
    if (!support.supported) {
        const QString detail = support.reason.isEmpty()
            ? errorMessage
            : (errorMessage + QLatin1Char('\n') + support.reason);
        showError(quesail::trText(QStringLiteral("密码已过期")), detail);
        return;
    }

    navigation_->setDialogOpen(true);
    const auto dialogClosed = qScopeGuard([this] { navigation_->setDialogOpen(false); });
    quesail::ui::ExpiredPasswordDialog dialog(*it, it->password, errorMessage, this);
    if (dialog.exec() != QDialog::Accepted)
        return;

    bool externalNotice = false;
    connectionController_->updateSavedDatabasePassword(profileId, dialog.updatedPassword(), &externalNotice);
    querySessions_->disconnectProfile(profileId);
    if (externalNotice) {
        status_->setText(quesail::trText(QStringLiteral("数据库密码已修改，请同步更新外部凭据源中的密码")));
    } else {
        status_->setText(quesail::trText(QStringLiteral("密码已修改，正在重新连接")));
    }
    if (retryOpenConnection) {
        QTimer::singleShot(0, this, [this, profileId] {
            if (auto *item = navigation_->connectionItem(profileId))
                navigation_->openConnection(item);
        });
    }
}
