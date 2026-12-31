#include "main_window_internal.hpp"
#include "command_registry.hpp"
#include "compile_error_locator.hpp"
#include "data_generator_multi_table.hpp"
#include "main_window_wave2_tools.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/package_members.hpp"
#include "ui_motion.hpp"
using quesail::desktop::main_window_detail::connectionsDigest;

void MainWindow::openSchemaCompare() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<SchemaComparePane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new SchemaComparePane(
        &profiles_, [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        [this](const QString &id) { return navigation_ ? navigation_->namespaces(id) : QVector<quesail::CatalogNode>{}; });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("结构比对"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openDataCompare() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (qobject_cast<DataComparePane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new DataComparePane(
        &profiles_, [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        [this](const QString &id) { return navigation_ ? navigation_->namespaces(id) : QVector<quesail::CatalogNode>{}; });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("数据比对"));
    tabs_->setCurrentIndex(index);
}

BatchCompilePane *MainWindow::openBatchCompile(const QString &profileId,
                                               const quesail::CatalogNode &context) {
    QString effectiveId = profileId;
    quesail::CatalogNode effectiveContext = context;
    if (effectiveId.isEmpty() && navigation_) {
        if (auto *item = navigation_->currentItem()) {
            effectiveId = item->data(0, Qt::UserRole).toString();
            effectiveContext = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
        }
    }
    if (!effectiveId.isEmpty()) {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == effectiveId; });
        if (it == profiles_.cend() || !quesail::supportsBatchCompile(it->driver)) {
            effectiveId.clear();
            effectiveContext = {};
        }
    }

    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<BatchCompilePane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            if (!effectiveId.isEmpty() || !effectiveContext.kind.isEmpty())
                existing->configureScope(effectiveId, effectiveContext, !effectiveId.isEmpty());
            tabs_->setCurrentIndex(i);
            return existing;
        }
    }

    auto *pane = new BatchCompilePane(
        &profiles_,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        [this](const QString &pid, const QVector<quesail::CatalogNode> &nodes,
               const QPoint &globalPos, const std::function<void()> &refresh) {
            if (nodes.isEmpty())
                return;
            quesail::ui::ContextMenu menu(this);
            menu.setObjectName(QStringLiteral("batchCompileContextMenu"));
            QTreeWidgetItem syntheticItem;
            if (nodes.size() == 1) {
                syntheticItem.setData(0, Qt::UserRole, pid);
                syntheticItem.setData(0, Qt::UserRole + 2, QVariant::fromValue(nodes.front()));
                populateCatalogMenu(&menu, &syntheticItem, refresh);
            } else {
                populateBatchObjectMenu(&menu, pid, nodes);
            }
            if (!menu.isEmpty())
                menu.execAt(globalPos, this);
        },
        [this](const QString &pid, const quesail::CatalogNode &node) {
            if (!pid.isEmpty())
                openSource(pid, node, true);
        },
        [this](const QString &pid, const QString &sql, const QString &db, const QString &schema) {
            newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, schema, true, false);
        },
        [this](const QString &pid, const quesail::CatalogNode &scope) {
            if (!navigation_ || pid.isEmpty())
                return;
            for (const char *fk : {"views", "materializedViews", "functions", "procedures", "triggers", "packages"})
                navigation_->refreshFolder(pid, scope, QString::fromLatin1(fk), true);
        },
        [this](const QString &pid) {
            return navigation_ ? navigation_->namespaces(pid) : QVector<quesail::CatalogNode>{};
        },
        tabs_);
    if (!effectiveId.isEmpty() || !effectiveContext.kind.isEmpty())
        pane->configureScope(effectiveId, effectiveContext, !effectiveId.isEmpty());
    pane->setOpenObjectAtLocation([this](const QString &pid, const quesail::CatalogNode &node, int line, int col, const QString &errCtx) {
        if (pid.isEmpty()) return;
        if (quesail::isPackageObject(node.kind) || quesail::isPackageMember(node)) {
            openPackageSplit(pid, quesail::isPackageMember(node) ? quesail::packageMemberBody(node) : node, [node, line, col, errCtx](PackageSplitPane *s) { quesail::ui::schedulePackageSplitLocationJump(s, node.kind, line, col, errCtx); });
            return;
        }
        openSource(pid, node, true);
        if (auto *sp = findSourceEditor(pid, node, node.kind == QLatin1String("packageBody"))) quesail::ui::scheduleSourcePaneLocationJump(sp, line, col, errCtx);
    });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("批量编译对象"));
    tabs_->setCurrentIndex(index);
    return pane;
}

DataGeneratorPane *MainWindow::openDataGenerator(const QString &profileId, const quesail::CatalogNode &node, bool inferContext) {
    QString effectiveId = profileId;
    quesail::CatalogNode effectiveNode = node;
    if (inferContext && effectiveId.isEmpty() && navigation_) {
        const auto navCtx = quesail::ui::resolveNavigationGeneratorContext(navigation_->currentItem(), profiles_);
        effectiveId = navCtx.profileId;
        effectiveNode = navCtx.node;
    }
    if (inferContext && effectiveId.isEmpty() && tabs_) {
        if (auto *sw = qobject_cast<SearchWorkbenchPane *>(tabs_->currentWidget())) effectiveId = sw->profileId;
        else if (auto *dp = qobject_cast<DataPane *>(tabs_->currentWidget())) { effectiveId = dp->profileId; effectiveNode = dp->tableNode(); }
        else if (auto *tp = qobject_cast<TablePane *>(tabs_->currentWidget())) { effectiveId = tp->profileId; effectiveNode = tp->tableNode(); }
        else if (auto *qp = qobject_cast<QueryPane *>(tabs_->currentWidget())) {
            effectiveId = qp->profileId; effectiveNode.database = qp->database; effectiveNode.schema = qp->schema;
        }
    }
    if (!effectiveId.isEmpty()) {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == effectiveId; });
        if (it == profiles_.cend() || !quesail::supportsUnifiedDataGeneration(it->driver)) { effectiveId.clear(); effectiveNode = {}; }
    }
    auto *pane = new DataGeneratorPane(
        &profiles_, [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        service_, dataDirectory_,
        [this](const QString &pid, const QString &db, const QString &sql) { newQuery(sql, pid, db); },
        [this](const QString &pid, const QString &method, const QString &path, const QString &body) {
            if (auto *wb = openSearchWorkbench(pid, QStringLiteral("console"))) wb->openRestRequest(method, path, body);
        },
        [this](const QString &pid) { if (navigation_) navigation_->queueRefresh(pid); }, tabs_);
    pane->setOpenObjectDefinitionHandler([this](const QString &pid, const quesail::CatalogNode &target, const quesail::CatalogNode &ctx) {
        openObjectDefinitionFromError(pid, target, ctx);
    });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("数据生成"));
    connect(pane, &DataGeneratorPane::tabTitleChanged, this, [this, pane](const QString &title) {
        if (const int idx = tabs_->indexOf(pane); idx >= 0) tabs_->setTabText(idx, title);
    });
    if (!effectiveId.isEmpty() || !effectiveNode.object.isEmpty()) pane->configureTarget(effectiveId, effectiveNode);
    tabs_->setTabText(index, quesail::ui::formatDataGeneratorTabTitle(false, 0, effectiveNode, {}, {}));
    tabs_->setCurrentIndex(index);
    return pane;
}

void MainWindow::openObjectDefinitionFromError(const QString &profileId,
                                               const quesail::CatalogNode &targetNode,
                                               const quesail::CatalogNode &contextTableNode) {
    if (profileId.isEmpty() || targetNode.object.trimmed().isEmpty())
        return;
    const auto profileIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                        [&](const auto &p) { return p.id == profileId; });
    if (profileIt == profiles_.cend())
        return;

    quesail::CatalogNode resolved = targetNode;
    if (metadata_) {
        int bestScore = -1;
        const auto snapshots = metadata_->cachedSnapshots();
        for (const auto &snapshot : snapshots) {
            if (!snapshot || snapshot->profileId != profileId)
                continue;
            for (const auto &obj : snapshot->objects) {
                if (obj.name.compare(targetNode.object, Qt::CaseInsensitive) != 0)
                    continue;
                int score = 0;
                const QString objDb = obj.database.isEmpty() ? snapshot->database : obj.database;
                const QString objSchema = obj.schema.isEmpty() ? snapshot->schema : obj.schema;
                if (!targetNode.database.isEmpty() && objDb.compare(targetNode.database, Qt::CaseInsensitive) == 0)
                    score += 4;
                if (!targetNode.schema.isEmpty() && objSchema.compare(targetNode.schema, Qt::CaseInsensitive) == 0)
                    score += 4;
                if (!targetNode.kind.isEmpty() && obj.kind.compare(targetNode.kind, Qt::CaseInsensitive) == 0)
                    score += 8;
                if (score > bestScore) {
                    bestScore = score;
                    resolved.kind = obj.kind;
                    resolved.name = obj.name;
                    resolved.object = obj.name;
                    resolved.database = objDb;
                    resolved.schema = objSchema;
                    if (!obj.key.isEmpty() && !quesail::isRoutineObject(obj.kind))
                        resolved.key = obj.key;
                }
            }
        }
    }

    if (resolved.kind.isEmpty()) {
        if (!contextTableNode.object.isEmpty() &&
            resolved.object.compare(contextTableNode.object, Qt::CaseInsensitive) == 0) {
            resolved.kind = contextTableNode.kind.isEmpty() ? QStringLiteral("table") : contextTableNode.kind;
        } else {
            const QString lower = resolved.object.trimmed().toLower();
            if (lower.startsWith(QLatin1String("trg_")) || lower.startsWith(QLatin1String("tri_")))
                resolved.kind = QStringLiteral("trigger");
        }
    }
    if (resolved.kind == QLatin1String("trigger") && resolved.key.isEmpty() && !contextTableNode.object.isEmpty())
        resolved.key = contextTableNode.object;

    if (service_.operationBusy()) {
        status_->setText(quesail::trText(QStringLiteral("请等待当前操作完成")));
        return;
    }

    if (resolved.kind == QLatin1String("table")) {
        openTableDesigner(profileId, resolved, true);
    } else if (!resolved.kind.isEmpty() && quesail::supportsSourceDesign(profileIt->driver, resolved)) {
        openSource(profileId, resolved, true);
    } else if (!resolved.kind.isEmpty() && quesail::supportsObjectProperties(profileIt->driver, resolved.kind)) {
        showObjectProperties(profileId, resolved);
    } else if (!contextTableNode.object.isEmpty()) {
        openTableDesigner(profileId, contextTableNode, true);
    }
}

void MainWindow::openQueryHistory() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<QueryHistoryPane *>(tabs_->widget(i))) {
            existing->reload();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new QueryHistoryPane(dataDirectory_, &profiles_, &preferences_.recordQueryHistory);
    connect(pane, &QueryHistoryPane::openSqlRequested, this,
            [this](const QString &profileId, const QString &database, const QString &sql) {
                newQuery(sql, profileId, database);
            });
    connect(pane, &QueryHistoryPane::insertSqlRequested, this, [this](const QString &sql) {
        if (auto *query = currentPane(); query && query->editor && !query->editor->isReadOnly()) {
            query->editor->insertPlainText(sql);
            tabs_->setCurrentWidget(query);
            query->editor->setFocus();
        } else {
            newQuery(sql);
        }
    });
    connect(pane, &QueryHistoryPane::recordingToggled, this, [this](bool enabled) {
        preferences_.recordQueryHistory = enabled;
        try {
            saveApplicationSettings(quesail::localStorePath(dataDirectory_), preferences_);
        } catch (const std::exception &e) {
            status_->setText(QString::fromUtf8(e.what()));
        }
    });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("执行历史"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openImportWizard() {
    QString profileId;
    quesail::CatalogNode node;
    std::optional<quesail::TableDefinition> existingDef;
    if (auto *dataPane = qobject_cast<DataPane *>(tabs_->currentWidget())) {
        profileId = dataPane->profileId;
        node = dataPane->tableNode();
    } else if (auto *tablePane = qobject_cast<TablePane *>(tabs_->currentWidget())) {
        profileId = tablePane->profileId;
        node = tablePane->tableNode();
        if (tablePane->isLoaded() && !tablePane->originalDefinition().columns.isEmpty())
            existingDef = tablePane->originalDefinition();
    } else if (auto *item = navigation_->currentItem()) {
        const auto candidate = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
        if (candidate.kind == QLatin1String("table")) {
            profileId = item->data(0, Qt::UserRole).toString();
            node = candidate;
        }
    }
    if (profileId.isEmpty() || node.object.isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("数据导入向导"),
            QStringLiteral("请先在左侧导航树中选择目标表，或打开目标表的数据/设计页签后再启动导入向导。"));
        return;
    }
    if (existingDef) {
        auto profile = connectionController_->authenticatedProfile(profileId);
        if (!profile)
            return;
        ImportWizardDialog dialog(*profile, node, *existingDef, this);
        connect(&dialog, &ImportWizardDialog::openSqlInNewQueryRequested, this,
                [this, id = profile->id, node](const QString &sql) {
                    newQuery(sql, id, node.database, quesail::WorkspaceTabKind::Query,
                             node.schema, true, false);
                });
        dialog.exec();
        return;
    }
    openImportWizardFor(profileId, node);
}

void MainWindow::openImportWizardFor(const QString &profileId, const quesail::CatalogNode &node) {
    if (profileId.isEmpty() || node.object.isEmpty()) {
        quesail::ui::MessageDialog::information(
            this, QStringLiteral("数据导入向导"),
            QStringLiteral("请先选择有效的目标连接与目标表后再启动导入向导。"));
        return;
    }
    auto profile = connectionController_->authenticatedProfile(profileId);
    if (!profile)
        return;
    status_->setText(QStringLiteral("正在读取目标表结构…"));
    QPointer<MainWindow> guarded(this);
    const auto resolved = *profile;
    auto *worker = QThread::create([resolved, node, guarded]() {
        quesail::TableDefinition def;
        QString error;
        try {
            const auto scoped = quesail::scopeDatabase(resolved, node);
            auto db = quesail::connectDatabase(scoped);
            const auto cancel = quesail::cancellation();
            def = quesail::readTableDefinition(*db, scoped, node, cancel, false);
        } catch (const std::exception &e) {
            error = QString::fromUtf8(e.what());
        } catch (...) {
            error = quesail::trText(QStringLiteral("未知内部异常"));
        }
        if (guarded) {
            QMetaObject::invokeMethod(guarded, [guarded, resolved, node, def = std::move(def), error]() {
                if (!guarded)
                    return;
                guarded->status_->setText(error.isEmpty() ? QStringLiteral("表结构已就绪") : error);
                if (!error.isEmpty()) {
                    guarded->showError(QStringLiteral("无法读取表结构"), error);
                    return;
                }
                ImportWizardDialog dialog(resolved, node, def, guarded);
                connect(&dialog, &ImportWizardDialog::openSqlInNewQueryRequested, guarded,
                        [guarded, id = resolved.id, node](const QString &sql) {
                            if (guarded)
                                guarded->newQuery(sql, id, node.database,
                                                  quesail::WorkspaceTabKind::Query,
                                                  node.schema, true, false);
                        });
                dialog.exec();
            }, Qt::QueuedConnection);
        }
    });
    connect(worker, &QThread::finished, worker, &QObject::deleteLater);
    worker->start();
}

void MainWindow::openDataTransfer() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<DataTransferPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            existing->showTaskList();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new DataTransferPane(
        &profiles_,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
        dataDirectory_);
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("跨库迁移"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openDbMonitor() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<DbMonitorPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new DbMonitorPane(
        &profiles_,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id); });
    connect(pane, &DbMonitorPane::openPlanOptimizeRequested, this,
            [this](const quesail::ConnectionProfile &profile, const QString &sql, const QString &sourceLabel) {
                openLineagePlan();
                for (int i = 0; i < tabs_->count(); ++i) {
                    if (auto *lp = qobject_cast<LineagePlanPane *>(tabs_->widget(i))) {
                        lp->openPlanOptimizationLoop(profile, sql, sourceLabel);
                        tabs_->setCurrentIndex(i);
                        break;
                    }
                }
            });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("数据库监控"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openFileAnalytics() {
    openFileAnalyticsPane();
}

void MainWindow::openLineagePlan() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (qobject_cast<LineagePlanPane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new LineagePlanPane;
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("血缘与计划对比"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openFederatedQuery() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<FederatedQueryPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new FederatedQueryPane(
        &profiles_,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id); });
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("跨库联邦查询"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openVisualQueryBuilder() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<VisualQueryBuilderPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new VisualQueryBuilderPane;
    pane->connectionsProvider = [this] { return profiles_; };
    pane->openInQueryRequested = [this](const QString &connId, const QString &schema, const QString &sql) {
        QString db;
        for (const auto &p : std::as_const(profiles_)) {
            if (p.id == connId) {
                db = p.database;
                break;
            }
        }
        newQuery(sql, connId, db, quesail::WorkspaceTabKind::Query, schema);
    };
    pane->refreshConnections();
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("可视化查询构建"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openBiDashboard() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<BiDashboardPane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    const QString storePath = QDir(dataDirectory_).filePath(QStringLiteral("bi-dashboards.json"));
    auto *pane = new BiDashboardPane(storePath);
    pane->connectionsProvider = [this] { return profiles_; };
    pane->authenticatedProfileProvider = [this](const QString &id) {
        return connectionController_ ? connectionController_->authenticatedProfile(id)
                                     : std::optional<quesail::ConnectionProfile>{};
    };
    auto findProfile = [this](const QString &connId) -> const quesail::ConnectionProfile * {
        const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                     [&](const auto &p) { return p.id == connId; });
        return it == profiles_.cend() ? nullptr : &(*it);
    };
    pane->cachedDatabasesProvider = [this, findProfile](const QString &connId) -> QStringList {
        const auto *p = findProfile(connId);
        if (!p) return {};
        QStringList dbs = queryDatabases_.value(connId);
        if (!quesail::canUseSparkObjectDialect(*p) && !p->database.isEmpty()) dbs << p->database;
        if (navigation_)
            for (const auto &n : navigation_->namespaces(connId))
                if (n.kind == QLatin1String("database") || n.kind == QLatin1String("nebulaSpace") ||
                    n.kind == QLatin1String("nacosNamespace")) dbs << n.database;
        dbs.removeAll(QString{});
        dbs.removeDuplicates();
        dbs.erase(std::remove_if(dbs.begin(), dbs.end(), [&](const QString &name) {
            return !showNamespaceChoice(p->driver, {QStringLiteral("database"), name, name});
        }), dbs.end());
        dbs.sort(Qt::CaseInsensitive);
        return dbs;
    };
    pane->cachedSchemasProvider = [this, findProfile](const QString &connId, const QString &database) -> QStringList {
        const auto *p = findProfile(connId);
        if (!p) return {};
        QStringList schemas = querySchemas_.value(connId + QChar(0x1f) + database);
        if (navigation_)
            for (const auto &n : navigation_->namespaces(connId))
                if (n.kind == QLatin1String("schema") &&
                    (quesail::usesSchemaAtConnection(p->driver) || database.isEmpty() || n.database == database))
                    schemas << n.schema;
        schemas.removeAll(QString{});
        schemas.removeDuplicates();
        schemas.erase(std::remove_if(schemas.begin(), schemas.end(), [&](const QString &name) {
            return !showNamespaceChoice(p->driver, {QStringLiteral("schema"), name, database, name});
        }), schemas.end());
        schemas.sort(Qt::CaseInsensitive);
        return schemas;
    };
    pane->silentProfileProvider = [this, findProfile](const QString &connId) -> std::optional<quesail::ConnectionProfile> {
        const auto *p = findProfile(connId);
        if (!p) return std::nullopt;
        quesail::ConnectionProfile copy = *p;
        if (quesail::isFileDatabase(copy.driver) ||
            (connectionController_ && connectionController_->prepareSilentCredentials(copy)))
            return copy;
        return std::nullopt;
    };
    pane->openSqlInQueryHandler = [this](const QString &connId, const QString &database, const QString &schema,
                                         const QString &sql, const QString &title) {
        newQuery(sql, connId, database, quesail::WorkspaceTabKind::Query, schema, true);
        if (!title.isEmpty() && tabs_->currentIndex() >= 0)
            tabs_->setTabText(tabs_->currentIndex(), title);
    };
    pane->aiPromptHandler = [this](const QString &prompt) {
        openAiAssistant();
        if (aiAssistant_) {
            if (auto *input = aiAssistant_->findChild<QPlainTextEdit *>())
                input->setPlainText(quesail::trText(QStringLiteral("请为 BI 看板生成多卡片 SQL 方案：\n%1")).arg(prompt));
        }
    };
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("BI 看板"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openAutomationPane() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<AutomationPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new AutomationPane;
    pane->connectionsProvider = [this] { return profiles_; };
    pane->refreshConnections();
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("自动化批处理"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openPiiMaskingDialog() {
    PiiMaskingDialog dialog(*piiMaskingConfig_, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    *piiMaskingConfig_ = dialog.config();
    const QString piiPath = QDir(dataDirectory_).filePath(QStringLiteral("pii-masking.json"));
    QString err;
    if (!quesail::savePiiMaskingConfig(piiPath, *piiMaskingConfig_, &err) && !err.isEmpty())
        showError(QStringLiteral("保存脱敏规则失败"), err);
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *qp = qobject_cast<QueryPane *>(tabs_->widget(i)))
            qp->setPiiMaskingConfig(*piiMaskingConfig_);
    }
}

void MainWindow::openTeamSyncDialog() {
    QVector<quesail::TeamSnippetSpec> snippets;
    const auto &lib = snippets_->library();
    snippets.reserve(lib.snippets.size());
    for (const auto &s : lib.snippets) {
        quesail::TeamSnippetSpec item;
        item.id = s.id;
        item.name = s.name;
        item.sql = s.sql;
        item.category = lib.groupPath(s.groupId);
        snippets.push_back(std::move(item));
    }
    TeamSyncDialog dialog(profiles_, snippets, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto merged = dialog.mergedBundle();
    bool changed = false;
    QSet<QString> knownIds;
    for (const auto &p : std::as_const(profiles_))
        knownIds.insert(p.id);
    for (const auto &spec : merged.connections) {
        auto profile = quesail::toLocalConnectionProfile(spec);
        profile.credentialSource = quesail::CredentialSource::Prompt;
        const auto it = std::find_if(profiles_.begin(), profiles_.end(),
                                     [&](const auto &existing) { return existing.id == profile.id; });
        if (it == profiles_.end()) {
            profiles_.push_back(std::move(profile));
            changed = true;
        }
    }
    if (changed) {
        try {
            store_.saveWorkspace({profiles_, navigation_->connectionGroups()});
            lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
            syncConnections();
            navigation_->rebuild();
            status_->setText(QStringLiteral("已导入团队连接配置（凭据需按本地提示输入）"));
        } catch (const std::exception &e) {
            showError(QStringLiteral("保存同步连接失败"), QString::fromUtf8(e.what()));
        }
    }
}

void MainWindow::openGitWorkspace() {
    for (int i = 0; i < tabs_->count(); ++i) if (auto *existing = qobject_cast<GitWorkspacePane *>(tabs_->widget(i))) { existing->refreshStatus(); tabs_->setCurrentIndex(i); return; }
    auto *pane = new GitWorkspacePane; pane->setDataDirectory(dataDirectory_);
    pane->openSqlFileRequested = [this](const QString &filePath) { const QString repo = quesail::findGitRepoRoot(filePath); const QString rel = repo.isEmpty() ? QString() : QDir::fromNativeSeparators(QDir(repo).relativeFilePath(filePath)); const auto t = resolveRepoScriptTarget(dataDirectory_, repo, filePath, rel, profiles_, connection_->currentData().toString(), {}, {}); newQuery({}, t.profileId, t.database, quesail::WorkspaceTabKind::Query, t.schema, true); if (auto *qp = currentPane()) qp->openScriptFile(filePath); };
    pane->openRevisionRequested = [this](const QString &sql, const QString &title) { newQuery(sql, connection_->currentData().toString(), {}, quesail::WorkspaceTabKind::Query, {}, true); status_->setText(quesail::trText(QStringLiteral("已打开历史版本：%1")).arg(title)); };
    pane->repoStateChanged = [this](const QString &) { if (scriptRepoDock_ && scriptRepoDock_->scriptRepos()) scriptRepoDock_->scriptRepos()->refreshCurrentRepo(); };
    tabs_->setCurrentIndex(addTranslatedWorkspaceTab(pane, QStringLiteral("Git SQL 工作区")));
}

void MainWindow::openKeymapDialog() {
    KeymapDialog dialog(keymapProfile_, this);
    if (dialog.exec() != QDialog::Accepted)
        return;
    keymapProfile_ = dialog.profile();
    preferences_.keymapPreset = quesail::keymapPresetKey(keymapProfile_.preset);
    const bool emacsEnabled = keymapProfile_.preset == quesail::KeymapPreset::Emacs;
    for (auto *editor : findChildren<SqlEditor *>())
        editor->setEmacsKeybindingsEnabled(emacsEnabled);
    try {
        saveApplicationSettings(quesail::localStorePath(dataDirectory_), preferences_);
    } catch (const std::exception &e) {
        status_->setText(QString::fromUtf8(e.what()));
    }
    status_->setText(quesail::trText(QStringLiteral("已切换快捷键预设：%1")).arg(quesail::keymapPresetLabel(keymapProfile_.preset)));
}

void MainWindow::openCloudSecretDialog() {
    quesail::CloudAuthSpec authSpec;
    quesail::SecretReference secretRef;
    CloudSecretDialog dialog(authSpec, secretRef, this);
    dialog.exec();
}

void MainWindow::openOlapTableDesignPane(const quesail::ConnectionProfile &profile, const quesail::CatalogNode &node, bool existing) {
    if (existing) for (int i = 0; i < tabs_->count(); ++i)
        if (auto *p = dynamic_cast<OlapTableDesignPane *>(tabs_->widget(i)); p && p->isExisting() && p->matchesTable(profile.id, node)) { tabs_->setCurrentIndex(i); return; }
    auto *pane = new OlapTableDesignPane(profile, node, existing);
    addWorkspaceTab(pane, pane->tabTitle(), quesail::ui::databaseIcon(profile.driver)); if (!existing) pane->focusTableName();
    QPointer<MainWindow> self(this); pane->bindExecution(
        [self](const QString &id) { return self ? self->connectionController_->authenticatedProfile(id) : std::nullopt; },
        [self, id = profile.id, node] { if (self) self->navigation_->refreshFolder(id, node, QStringLiteral("tables")); },
        [self, id = profile.id](const QString &db, const QString &sql) { if (self) self->newQuery(sql, id, db); });
}

void MainWindow::openPluginManager() {
    const QString registryPath = QDir(dataDirectory_).filePath(QStringLiteral("plugins.json"));
    PluginManagerDialog dialog(registryPath, this);
    dialog.exec();
}

void MainWindow::openMqSshTools() {
    MqSshToolsDialog dialog(this);
    dialog.exec();
}

void MainWindow::openHealthRecoveryPane() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<HealthRecoveryPane *>(tabs_->widget(i))) {
            existing->refreshConnections();
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new HealthRecoveryPane(
        &profiles_,
        [this](const QString &id) { return connectionController_->authenticatedProfile(id).value_or(quesail::ConnectionProfile{}); },
        [this](const QString &profileId, const QString &database, const QString &sql) {
            if (!sql.trimmed().isEmpty())
                newQuery(sql, profileId, database);
        },
        [this](const QString &prompt, const QString &) {
            openAiAssistant();
            if (aiAssistant_)
                aiAssistant_->setPromptDraft(prompt);
        },
        tabs_);
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("防呆巡检与恢复"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openModernDbWorkbench() {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (qobject_cast<ModernDbWorkbenchPane *>(tabs_->widget(i))) {
            tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *pane = new ModernDbWorkbenchPane(
        [this](const QString &sql) {
            if (!sql.trimmed().isEmpty())
                newQuery(sql);
        },
        tabs_);
    const int index = addTranslatedWorkspaceTab(pane, QStringLiteral("现代数据库高阶工作区"));
    tabs_->setCurrentIndex(index);
}

void MainWindow::openSshNetworkProfiles() {
    const QString storePath = QDir(dataDirectory_).filePath(QStringLiteral("ssh_network_profiles.json"));
    SshNetworkProfilesDialog dialog(storePath, this);
    dialog.exec();
}

void MainWindow::openCustomJdbcRegistry() {
    const QString registryPath = QDir(dataDirectory_).filePath(QStringLiteral("custom_jdbc_registry.json"));
    CustomJdbcDialog dialog(registryPath, this);
    dialog.exec();
}

int MainWindow::dirtyWorkspaceTabCount() const {
    int n = 0;
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *q = qobject_cast<QueryPane *>(tabs_->widget(i)); q && (q->dirty() || q->hasResultEdits())) ++n;
        else if (auto *e = qobject_cast<ErPane *>(tabs_->widget(i)); e && e->dirty()) ++n;
    return n;
}
void MainWindow::openInAppUpdater() { openUpdateCenter(0); }
void MainWindow::openUpdateCenter(int initialTab) {
    if (updatesController_) { updatesController_->openUpdateCenter(initialTab); return; }
    UpdateDialog dialog(quesail::versionString(), dirtyWorkspaceTabCount(), tasks_ ? tasks_->activeCount() : 0, this);
    dialog.exec();
}

void MainWindow::namespaceDialog(QTreeWidgetItem *item,
                                 quesail::NamespaceKind kind) {
    if (!item || service_.busy())
        return;
    const auto node =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    const auto id = item->data(0, Qt::UserRole).toString();
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](const auto &p) { return p.id == id; });
    if (it == profiles_.end())
        return;
    if (!quesail::supportsNamespace(it->driver, kind) || it->readOnly)
        return;
    if (kind == quesail::NamespaceKind::Schema && node.kind != "database" &&
        node.kind != "schema" &&
        !(node.kind == "connection" && quesail::supportsConnectionLevelNewSchema(it->driver)))
        return;
    if (!promptPassword(*it))
        return;
    auto target = *it;
    if (kind == quesail::NamespaceKind::Schema &&
        target.driver != quesail::DatabaseKind::Oracle && target.driver != quesail::DatabaseKind::DuckDb &&
        !quesail::isSpanner(target.driver) && !node.database.isEmpty())
        target.database = node.database;
    NamespaceDialog dialog(target, kind, service_, this);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    refreshWorkspaceActivity();
    if (!accepted && !dialog.partialResult())
        return;
    const auto draft = dialog.draft();
    const bool firebird = target.driver == quesail::DatabaseKind::Firebird;
    const bool remoteFirebird = firebird && !target.firebirdEmbedded;
    QString createdProfileId;
    if (target.driver == quesail::DatabaseKind::SQLite || firebird) {
        auto created = firebird ? target : quesail::ConnectionProfile{};
        created.id = QUuid::createUuid().toString(QUuid::Id128);
        created.database = remoteFirebird ? draft.name.trimmed() : draft.filePath;
        created.name = remoteFirebird ? created.database.section(QRegularExpression("[/\\\\]"), -1)
                                      : draft.name.trimmed();
        created.groupId = target.groupId;
        if (firebird) {
            created.advanced.initialSql.clear();
            created.advanced.autoConnect = false;
            created.savePassword = false;
            created.ssh.savePassword = false;
            if (created.credentialSource != quesail::CredentialSource::Passwordless)
                created.credentialSource = quesail::CredentialSource::Prompt;
        }
        const auto base = created.name;
        int suffix = 2;
        while (
            std::any_of(profiles_.begin(), profiles_.end(), [&](const auto &p) {
                return p.name.compare(created.name, Qt::CaseInsensitive) == 0;
            }))
            created.name = base + " " + QString::number(suffix++);
        profiles_.push_back(created);
        if (!saveWorkspace()) {
            profiles_.pop_back();
            showError("数据库已创建", quesail::trText(QString("数据库文件已保存到 %1，但连接配置保存失败。可通过新建连接打开该文件。")).arg(created.database));
            return;
        }
        connection_->addItem(created.name, created.id);
        syncConnections();
        navigation_->rebuild();
        navigation_->selectItem(navigation_->connectionItem(created.id), true);
        createdProfileId = created.id;
    } else {
        const bool refreshRoot = kind == quesail::NamespaceKind::Database ||
            quesail::usesSchemaAtConnection(target.driver) || target.driver == quesail::DatabaseKind::DuckDb ||
            (node.kind == "connection" && quesail::supportsConnectionLevelNewSchema(target.driver));
        auto *targetItem = refreshRoot ? navigation_->connectionItem(id)
            : navigation_->findCatalogItem(id, [&](const auto &itemNode) {
                  return itemNode.kind == "database" && itemNode.database == target.database;
              });
        if (!targetItem) targetItem = navigation_->connectionItem(id);
        if (targetItem) {
            navigation_->expandCatalog(targetItem, true, true);
            targetItem->setExpanded(true);
        }
    }
    openQueryForCreatedNamespace(target, node, kind, draft.name, createdProfileId);
    status_->setText(
        dialog.partialResult()
            ? quesail::trText(QStringLiteral("用户已创建，后续授权未完成：%1")).arg(draft.name)
            : (quesail::isCqlFamily(target.driver) ? quesail::trText(QStringLiteral("键空间已创建：%1"))
               : target.driver == quesail::DatabaseKind::Oracle ? quesail::trText(QStringLiteral("用户 / Schema已创建：%1"))
               : kind == quesail::NamespaceKind::Schema       ? quesail::trText(QStringLiteral("Schema已创建：%1"))
                                                              : quesail::trText(QStringLiteral("数据库已创建：%1")))
                  .arg(draft.name));
}
void MainWindow::dropNamespaceDialog(QTreeWidgetItem *item, bool cascade) {
    if (!item || service_.busy() || namespaceDeletion_)
        return;
    const auto node =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    if (node.kind != "database" && node.kind != "schema")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    auto saved = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == id; });
    if (saved == profiles_.end() || saved->readOnly)
        return;
    const bool database = node.kind == "database";
    const auto kind = database ? quesail::NamespaceKind::Database
                               : quesail::NamespaceKind::Schema;
    if (!quesail::supportsNamespaceDrop(saved->driver, kind))
        return;
    const auto name = database ? node.database : node.schema;
    auto profile = *saved;
    if (!database && profile.driver != quesail::DatabaseKind::Oracle &&
        profile.driver != quesail::DatabaseKind::DuckDb && !node.database.isEmpty())
        profile.database = node.database;
    QString sql;
    try {
        sql = quesail::dropNamespaceSql(profile, kind, name, cascade);
    } catch (const std::exception &e) {
        showError("无法生成删除语句", QString::fromUtf8(e.what()));
        return;
    }
    auto depProfile = profile; const bool canCheckDeps = connectionController_->prepareSilentCredentials(depProfile); NamespaceDropDialog dialog(profile.driver, kind, name, sql, this, cascade, preferences_.requireNameConfirmOnDrop, depProfile, canCheckDeps);
    dialog.setSqlBuilder([&](bool useCascade) {
        return quesail::dropNamespaceSql(profile, kind, name, useCascade);
    });
    dialog.setSubmitWithCascade([&, driver = profile.driver](bool useCascade) {
        if (service_.busy() || namespaceDeletion_) return false;
        const auto current = std::find_if(profiles_.begin(), profiles_.end(),
                                          [&](const auto& entry) { return entry.id == id; });
        if (current == profiles_.end() || current->driver != driver || !promptPassword(*current))
            return false;
        auto target = *current;
        if (!database && target.driver != quesail::DatabaseKind::Oracle &&
            target.driver != quesail::DatabaseKind::DuckDb && !node.database.isEmpty())
            target.database = node.database;
        namespaceDeletion_ = NamespaceDeletion{target, kind, name, QUuid::createUuid().toString(),
                                               false, useCascade, node.key, &dialog};
        if (database) querySessions_->disconnectDatabase(id, name);
        startPendingNamespaceDrop();
        return true;
    });
    dialog.exec();
}
void MainWindow::startPendingNamespaceDrop() {
    if (!namespaceDeletion_ || namespaceDeletion_->started || service_.busy())
        return;
    auto &deletion = *namespaceDeletion_;
    if (service_.dropNamespace(deletion.profile, deletion.kind, deletion.name,
                               deletion.request, deletion.cascade, deletion.expectedIdentity)) {
        deletion.started = true;
        refreshWorkspaceActivity();
        status_->setText(quesail::trText(QString("正在删除 %1…")).arg(deletion.name));
    }
}

void MainWindow::tableTaskDialog(QTreeWidgetItem *item,
                                 quesail::TableAction action,
                                 const QString &option, bool withData, bool cascade) {
    if (item)
        tableTaskDialog(item->data(0, Qt::UserRole).toString(),
                        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>(),
                        action, option, withData, cascade);
}
void MainWindow::tableTaskDialog(const QString &id, quesail::CatalogNode node,
                                 quesail::TableAction action,
                                 const QString &option, bool withData, bool cascade) {
    if (service_.busy())
        return;
    auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.end() ||
        !quesail::supportsTableAction(profile->driver, action) ||
        (profile->readOnly && quesail::tableActionWrites(action)))
        return;
    if (quesail::tableActionWrites(action))
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
                pane && pane->matchesTable(id, node, node.object.isEmpty()) &&
                pane->dirty()) {
                quesail::ui::MessageDialog::information(this, "未提交编辑",
                                         "请先处理该表的数据草稿。");
                return;
            }
            if (auto *pane = dynamic_cast<TablePane *>(tabs_->widget(i));
                pane && pane->matchesTable(id, node, node.object.isEmpty()) &&
                pane->dirty()) {
                quesail::ui::MessageDialog::information(this, "未保存结构",
                                         "请先处理该表的结构草稿。");
                return;
            }
        }
    if (!promptPassword(*profile))
        return;
    auto target = quesail::scopeDatabase(*profile, node);
    quesail::TableTask task;
    task.node = node;
    task.action = action;
    task.option = option;
    task.withData = withData;
    task.cascade = cascade;
    if (action == quesail::TableAction::GenerateData)
        task.maxRows = 100;
    if (quesail::tableActionRunsInBackground(action)) {
        auto* dialog = new TableTaskDialog(target, task, service_, this, quesail::localStorePath(dataDirectory_));
        connect(dialog, &QDialog::finished, dialog, &QObject::deleteLater);
        connect(dialog, &TableTaskDialog::backgroundStarted, this, [this, dialog](const QString& job) {
            taskCenter_->rememberDialog(job, *dialog, true);
        });
        connect(dialog, &TableTaskDialog::backgroundCompleted, this,
                [this, id](const quesail::TableTask& request, const quesail::TableTaskResult& outcome) {
            if (!outcome.applied || !quesail::tableActionWrites(request.action)) return;
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto* pane = dynamic_cast<DataPane*>(tabs_->widget(i));
                    pane && pane->matchesTable(id, request.node))
                    pane->invalidateTable();
        });
        dialog->show();
        return;
    }
    TableTaskDialog dialog(target, task, service_, this, {}, preferences_.requireNameConfirmOnDrop);
    dialog.exec();
    refreshWorkspaceActivity();
    if (!dialog.succeeded())
        return;
    task = dialog.task();
    node = task.node;
    using T = quesail::TableAction;
    if (action == T::ReverseModel || action == T::BuildBI) {
        auto *report = new TableReportDialog(task, dialog.outcome(), this,
            quesail::ui::exportContext(target, task.node.database, task.node.schema));
        report->show();
    }
    if (action == T::Rename || action == T::Drop)
        navigation_->updateTableSettingsForObjectChange(
            id, node, action == T::Rename ? task.targetName : QString{});
    if (quesail::tableActionWrites(action)) {
        for (int i = tabs_->count() - 1; i >= 0; --i) {
            auto *data = dynamic_cast<DataPane *>(tabs_->widget(i));
            auto *table = dynamic_cast<TablePane *>(tabs_->widget(i));
            if ((data && data->matchesTable(id, node)) ||
                (table && table->matchesTable(id, node))) {
                if (action == T::Drop) {
                    auto *pane = tabs_->widget(i);
                    tabs_->removeTab(i);
                    pane->deleteLater();
                    continue;
                }
                if (action != T::CopyData && action != T::CopyStructure) {
                    const auto renamedTo = action == T::Rename ? task.targetName : QString{};
                    if (data)
                        data->invalidateTable(renamedTo);
                    if (table)
                        table->invalidateTable(renamedTo);
                }
            }
        }
        if (tabs_->count() == 0)
            newQuery();
        if (task.cascade) navigation_->queueRefresh(id);
        else navigation_->refreshFolder(id, node, "tables");
    }
    status_->setText(dialog.outcome().report);
}
void MainWindow::pasteTable(QTreeWidgetItem *item) {
    if (!item || service_.busy())
        return;
    auto *mime = QApplication::clipboard()->mimeData();
    if (!mime)
        return;
    auto ref =
        QJsonDocument::fromJson(mime->data("application/x-quesail-table"))
            .object();
    auto target = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    const auto id = item->data(0, Qt::UserRole).toString();
    if (ref["profile"].toString() != id ||
        ref["database"].toString() != target.database ||
        ref["schema"].toString() != target.schema)
        return;
    auto source = target;
    source.kind = "table";
    source.name = source.object = ref["table"].toString();
    tableTaskDialog(id, std::move(source), quesail::TableAction::CopyData);
}

void MainWindow::exportCurrent() {
    if (auto *pane = dynamic_cast<DataPane *>(tabs_->currentWidget())) {
        pane->exportData();
        return;
    }
    quesail::QueryResult result;
    quesail::ui::ExportContext context;
    auto kind = quesail::DatabaseKind::SQLite;
    if (auto *pane = currentPane()) {
        if (pane->hasActiveResultEdits() || pane->committingResultEdits()) {
            status_->setText("请先结束查询结果编辑再导出。");
            return;
        }
        if (pane->hasQueryPreview()) {
            status_->setText("请等待查询完成后再导出");
            return;
        }
        auto *model = pane->activeResultSourceModel();
        if (model)
            result = model->displayedResult();
        context = pane->resultExportContext;
        if (model) context.columnComments = model->columnComments();
        kind = pane->resultExportDriver;
    }
    if (result.columns.isEmpty()) {
        status_->setText("请先加载数据再导出");
        return;
    }
    try {
        const auto path = quesail::ui::exportCachedResult(
            this, result, context, "查询结果", kind, "exported_result");
        if (!path.isEmpty())
            status_->setText(quesail::trText(QStringLiteral("已提交导出任务：%1")).arg(path));
    } catch (const std::exception &e) {
        showError("导出失败", QString::fromUtf8(e.what()));
    }
}


void MainWindow::updateNodeActions() {
    auto *item = navigation_->currentItem();
    const auto node =
        item ? item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>()
             : quesail::CatalogNode{};
    const bool group = NavigationPane::isConnectionGroup(item);
    const bool connection = item && !group && node.kind == "connection" &&
                            !item->data(0, Qt::UserRole).toString().isEmpty();
    const bool idle = !service_.busy();
    const bool connected =
        connection &&
        navigation_->connectionOpen(item->data(0, Qt::UserRole).toString());
    const auto p =
        std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
            return item && p.id == item->data(0, Qt::UserRole).toString();
        });
    const bool ssh = p != profiles_.cend() && p->driver == quesail::DatabaseKind::Ssh;
    const bool infra = p != profiles_.cend() &&
        (quesail::isObjectStorage(p->driver) || quesail::isCommProtocol(p->driver) || quesail::isInfraService(p->driver));
    const bool canCreateConnection = !service_.operationBusy() && !service_.catalogBusy();
    quickEntries_->setNewConnectionEnabled(canCreateConnection);
    removeConnectionButton_->setEnabled(idle && connection);
    if (newConnectionAction_) newConnectionAction_->setEnabled(canCreateConnection);
    if (newLocalDbAction_) newLocalDbAction_->setEnabled(idle);
    if (renameAction_)
        renameAction_->setEnabled(idle && (group || connection));
    if (removeAction_)
        removeAction_->setEnabled(idle && connection);
    if (connectAction_) {
        const QString connectKey = ssh ? QStringLiteral("新建 SSH 会话") : QStringLiteral("打开连接");
        connectAction_->setProperty("i18nKey", connectKey);
        connectAction_->setText(quesail::trText(connectKey));
        connectAction_->setVisible(ssh || infra);
        connectAction_->setEnabled(connection && (ssh || infra));
    }
    if (editConnectionAction_)
        editConnectionAction_->setEnabled(
            connection && !service_.operationBusy() &&
            !service_.catalogBusy() && !workspaceCloseFlow_ &&
            pendingCloseTabs_.isEmpty() && pendingEditAfterClose_.isEmpty());
    if (disconnectAction_) {
        const QString disconnectKey = ssh ? QStringLiteral("断开所有 SSH 会话") : QStringLiteral("断开会话");
        disconnectAction_->setProperty("i18nKey", disconnectKey);
        disconnectAction_->setText(quesail::trText(disconnectKey));
        disconnectAction_->setEnabled((idle || ssh) && connection && connected);
    } updateCloseAllConnectionsMenuAction();
    if (refreshAction_)
        refreshAction_->setEnabled(item && (group || (idle && node.expandable)));
    const bool create =
        item && (node.kind == "schema" || node.kind == "tables" ||
                 node.kind == "tableGroup" || node.kind == "table" ||
                 node.kind == "database");
    const bool writable = idle && p != profiles_.cend() && !p->readOnly &&
                          (!quesail::usesExtendedCatalog(p->driver) || quesail::hasExtendedTableDesigner(p->driver));
    if (newTableAction_)
        newTableAction_->setEnabled(create && (writable || (idle && p != profiles_.cend() && !p->readOnly && quesail::hasOlapNativeTableDesigner(p->driver))));
    if (alterTableAction_)
        alterTableAction_->setEnabled(item && node.kind == "table" && writable);
    quickEntries_->setSelectedCategory(navigation_->selectedObjectCategory());
}

void MainWindow::updateWorkspaceActions() {
    auto *active = tabs_->currentWidget();
    auto *query = currentPane();
    const bool editableQuery =
        query && query->kind == quesail::WorkspaceTabKind::Query &&
        !query->property("closingWorkspace").toBool();
    const bool canRun = query && query->canRun(service_.operationBusy());
    const bool source = activeSourceEditor(active) != nullptr;
    const bool snippet = qobject_cast<QuerySnippetPane *>(active) != nullptr;
    if (runAction_)
        runAction_->setEnabled(canRun);
    if (formatAction_) { auto *ev = dynamic_cast<EventEditorPane *>(active); formatAction_->setEnabled(editableQuery || source || snippet || (ev && ev->canFormatSql())); }
    if (exportAction_)
        exportAction_->setEnabled(query || dynamic_cast<DataPane *>(active));
    if (auto *action = findChild<QAction *>("menuSaveSqlAs"))
        action->setEnabled(editableQuery);
    if (auto *action = findChild<QAction *>("menuSaveDocument")) {
        auto *designer = dynamic_cast<ObjectDesignPane *>(active);
        action->setEnabled(
            editableQuery || dynamic_cast<ErPane *>(active) || snippet ||
            (!service_.busy() && (dynamic_cast<TablePane *>(active) || source ||
                                  (designer && designer->canExecute()))));
    }
    auto *snippetEditor = snippetActionEditor();
    if (auto *action = findChild<QAction *>("menuSaveQuerySnippet"))
        action->setEnabled(snippetEditor && snippetEditor->hasBoundedSqlSelection());
    if (auto *action = findChild<QAction *>("menuInsertQuerySnippet"))
        action->setEnabled(snippetEditor);
    if (auto *action = findChild<QAction *>("menuExplainSql"))
        action->setEnabled(editableQuery && canRun);
    if (auto *action = findChild<QAction *>("menuStopCurrentQuery"))
        action->setEnabled(query && query->executing);

}
SqlEditor *MainWindow::snippetActionEditor() const {
    auto *workspace = dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
    if (!workspace || workspace->database.isEmpty() || workspace->property("closingWorkspace").toBool())
        return nullptr;
    auto *query = qobject_cast<QueryPane *>(workspace);
    auto *snippet = qobject_cast<QuerySnippetPane *>(workspace);
    auto *editor = snippet ? snippet->sqlEditor()
        : query && query->kind == quesail::WorkspaceTabKind::Query ? query->editor : nullptr;
    return editor && quesail::isMySqlFamily(editor->databaseKind()) && !editor->isReadOnly() ? editor : nullptr;
}

void MainWindow::setupMenus() {
    using Icon = quesail::ui::QuickActionIcon;
    using quesail::ui::addIconAction;
    using quesail::ui::addIconMenu;
    if (!commandRegistry_) {
        commandRegistry_ = new quesail::ui::CommandRegistry(this);
        commandRegistry_->setObjectName(QStringLiteral("mainWindowCommandRegistry"));
    }
    auto addTopMenu = [&](const QString &title) -> QMenu * {
        auto *m = menuBar()->addMenu(quesail::trText(title));
        m->menuAction()->setProperty("i18nKey", title);
        return m;
    };
    auto *file = addTopMenu("文件");
    appendLocalFileOpenActions(*file);
    auto *saveSql =
        addIconAction(*file, Icon::Save, "保存", this, [this] { saveCurrentDocument(); });
    saveSql->setObjectName("menuSaveDocument");
    saveSql->setShortcut(QKeySequence::Save);
    auto *saveAs = addIconAction(*file, Icon::SaveAs, "SQL 另存为", this,
                                   [this] { saveCurrentDocument(true); });
    saveAs->setObjectName("menuSaveSqlAs");
    saveAs->setShortcut(QKeySequence::SaveAs);
    exportAction_ =
        addIconAction(*file, Icon::Export, "导出查询结果", this, &MainWindow::exportCurrent);
    file->addSeparator();
    addIconAction(*file, Icon::Link, "团队工作区同步", this, [this] { openTeamSyncDialog(); })
        ->setObjectName("menuTeamWorkspaceSync");
    auto *newInstance = addIconAction(*file, Icon::Copy, "打开新实例", this, [this] { launchNewInstance(); });
    newInstance->setObjectName("menuNewInstance");
    newInstance->setShortcut(QKeySequence("Ctrl+Shift+N"));
    file->addSeparator();
    auto *closeTab = addIconAction(*file, Icon::Close, "关闭标签", this, [this] {
        if (tabs_->currentIndex() >= 0)
            emit tabs_->tabCloseRequested(tabs_->currentIndex());
    });
    closeTab->setObjectName("menuCloseTab");
    closeTab->setShortcut(QKeySequence::Close);
    auto *closeWindow = addIconAction(*file, Icon::Close, "关闭窗口", this, &QWidget::close);
    closeWindow->setShortcut(QKeySequence("Ctrl+Shift+W"));
    auto *edit = addTopMenu("编辑");
    addIconAction(*edit, Icon::Undo, "撤销", this, [this] { editFocused(0); });
    addIconAction(*edit, Icon::Redo, "重做", this, [this] { editFocused(1); });
    edit->addSeparator();
    addIconAction(*edit, Icon::Cut, "剪切", this, [this] { editFocused(2); });
    addIconAction(*edit, Icon::Copy, "复制", this, [this] { editFocused(3); });
    addIconAction(*edit, Icon::Paste, "粘贴", this, [this] { editFocused(4); });
    edit->addSeparator();
    auto searchEditor = [this]() -> SqlEditor * {
        return resolveActiveSearchEditor(tabs_->currentWidget());
    };
    auto *find = addIconAction(*edit, Icon::Search, "查找", this, [searchEditor] {
        if (auto *msgs = focusedQueryMessages()) { msgs->showFind(); return; }
        if (auto *editor = searchEditor()) editor->showFind();
    });
    find->setObjectName("menuFindSql");
    find->setShortcut(QKeySequence::Find);
    auto *replace = addIconAction(*edit, Icon::Compare, "替换", this, [searchEditor] {
        if (auto *editor = searchEditor()) editor->showFind(true);
    });
    replace->setObjectName("menuReplaceSql");
    replace->setShortcut(QKeySequence::Replace);
    auto *next = addIconAction(*edit, Icon::Next, "查找下一个", this, [searchEditor] {
        if (auto *msgs = focusedQueryMessages()) { msgs->findNext(); return; }
        if (auto *editor = searchEditor()) editor->findNext();
    });
    next->setShortcut(QKeySequence::FindNext);
    auto *previous = addIconAction(*edit, Icon::Previous, "查找上一个", this, [searchEditor] {
        if (auto *msgs = focusedQueryMessages()) { msgs->findNext(true); return; }
        if (auto *editor = searchEditor()) editor->findNext(true);
    });
    previous->setShortcut(QKeySequence::FindPrevious);
    auto searchActions = [searchEditor, find, replace, next, previous] {
        auto *editor = searchEditor();
        find->setEnabled(editor);
        replace->setEnabled(editor && !editor->isReadOnly());
        next->setEnabled(editor);
        previous->setEnabled(editor);
    };
    connect(tabs_, &QTabWidget::currentChanged, this,
            [searchActions](int) { searchActions(); });
    connect(edit, &QMenu::aboutToShow, this, searchActions);
    searchActions();
    edit->addSeparator();
    auto *indent = addIconAction(*edit, Icon::Indent, "增加缩进", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->indentLines();
    });
    indent->setObjectName("menuIndentSql");
    auto *outdent = addIconAction(*edit, Icon::Outdent, "减少缩进", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->indentLines(true);
    });
    outdent->setObjectName("menuOutdentSql");
    auto *comment = addIconAction(*edit, Icon::Message, "切换行注释", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->toggleLineComment();
    });
    comment->setObjectName("menuCommentSql");
    comment->setShortcut(QKeySequence("Ctrl+/"));
    auto *goLine = addIconAction(*edit, Icon::Locate, "转到行", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->goToLine();
    });
    goLine->setObjectName("menuGoToSqlLine");
    goLine->setShortcut(QKeySequence("Ctrl+Alt+L"));
    auto *complete = addIconAction(*edit, Icon::Outline, "补全 SQL", this, [searchEditor] {
        if (auto *editor = searchEditor())
            QTimer::singleShot(0, editor,
                               [editor] { editor->showCompletion(); });
    });
    complete->setObjectName("menuCompleteSql");
    complete->setShortcut(QKeySequence("Alt+/"));
    auto commandActions = [searchEditor, indent, outdent, comment, goLine,
                           complete] {
        auto *editor = searchEditor();
        const bool writable = editor && !editor->isReadOnly();
        indent->setEnabled(writable);
        outdent->setEnabled(writable);
        comment->setEnabled(writable);
        goLine->setEnabled(editor);
        complete->setEnabled(writable);
    };
    connect(tabs_, &QTabWidget::currentChanged, this, [commandActions](int) { commandActions(); });
    connect(edit, &QMenu::aboutToShow, this, commandActions); commandActions();
    auto *view = addTopMenu("视图");
    auto *sidebar = addIconAction(*view, Icon::Sidebar, "连接资源");
    sidebar->setObjectName("menuConnectionResources"); sidebar->setCheckable(true); sidebar->setChecked(true);
    connect(sidebar, &QAction::toggled, this, [this](bool visible) { if (auto *s = findChild<QSplitter *>(QStringLiteral("workspaceSplitter"))) quesail::ui::animateSplitterPane(s, s->indexOf(navigation_), visible, 260); else navigation_->setVisible(visible); });
    refreshAction_ = addIconAction(*view, Icon::Refresh, "刷新选中对象", this, [this] {
        navigation_->expandCatalog(navigation_->currentItem(), true);
    });
    refreshAction_->setShortcut(QKeySequence("Ctrl+R"));
    auto *quickJump = addIconAction(*view, Icon::Query, "快速跳转", this, &MainWindow::openQuickJump); quickJump->setObjectName("menuQuickJump"); quickJump->setShortcut(QKeySequence("Ctrl+K"));
    auto *toggleResultPanel = addIconAction(*view, Icon::LayoutBelow, "切换结果面板", this, [this] { if (auto *pane = currentPane()) pane->toggleResultPanelVisible(); }); toggleResultPanel->setObjectName("menuToggleResultPanel"); toggleResultPanel->setShortcut(QKeySequence(QStringLiteral("Ctrl+J")));
    view->addSeparator();
    themeMenu_ = addIconMenu(*view, Icon::Settings, "界面主题");
    themeMenu_->menuAction()->setObjectName("menuThemeSubmenu");
    rebuildThemeMenu();

    languageMenu_ = addIconMenu(*view, Icon::Settings, "界面语言");
    languageMenu_->menuAction()->setObjectName("menuLanguageSubmenu");
    auto *langGroup = new QActionGroup(languageMenu_);
    langGroup->setExclusive(true);
    languageChoiceActions_.clear();
    for (const auto lang : quesail::supportedUiLanguages()) {
        auto *langAct = languageMenu_->addAction(quesail::uiLanguageLabel(lang));
        langAct->setProperty("i18nSkip", true);
        langAct->setCheckable(true);
        langAct->setObjectName(lang == quesail::UiLanguage::EnUs
                                   ? QStringLiteral("menuEnglishUi")
                                   : QStringLiteral("menuLang_") + quesail::uiLanguageKey(lang));
        langAct->setChecked(quesail::currentUiLanguage() == lang);
        langGroup->addAction(langAct);
        connect(langAct, &QAction::triggered, this, [this, lang]() {
            applyActiveLanguage(lang, true);
        });
        languageChoiceActions_.insert(lang, langAct);
    }
    languageMenu_->addSeparator();
    auto *importLangAct = addIconAction(*languageMenu_, Icon::Import, "导入语言包", this, [this] {
        const QString filePath = QFileDialog::getOpenFileName(
            this, quesail::trText("导入语言包"), quesail::ui::defaultOpenDirectory(this), QStringLiteral("JSON (*.json)"));
        if (filePath.isEmpty())
            return;
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) {
            status_->setText(quesail::trText(QStringLiteral("无法读取语言包文件: %1")).arg(filePath));
            return;
        }
        const QByteArray bytes = f.readAll();
        QString moduleName;
        auto targetLang = quesail::currentUiLanguage();
        const QJsonDocument doc = QJsonDocument::fromJson(bytes);
        if (doc.isObject()) {
            const QJsonObject obj = doc.object();
            if (obj.contains(QStringLiteral("locale")))
                targetLang = quesail::uiLanguageFromKey(obj.value(QStringLiteral("locale")).toString());
            moduleName = obj.value(QStringLiteral("module")).toString().trimmed();
        }
        QString err;
        if (!quesail::loadCustomTranslationsForLanguage(targetLang, bytes, moduleName, &err)) {
            status_->setText(err.isEmpty() ? QStringLiteral("导入语言包失败") : err);
            return;
        }
        const QString i18nBase = QDir(dataDirectory_).filePath(QStringLiteral("i18n"));
        const QString localeDir = QDir(i18nBase).filePath(quesail::uiLanguageKey(targetLang));
        if (QDir().mkpath(localeDir)) {
            const QString fileName = moduleName.isEmpty()
                                         ? QFileInfo(filePath).fileName()
                                         : (moduleName + QStringLiteral(".json"));
            QFile out(QDir(localeDir).filePath(fileName));
            if (out.open(QIODevice::WriteOnly | QIODevice::Truncate))
                out.write(bytes);
        }
        applyActiveLanguage(targetLang, true);
    });
    importLangAct->setObjectName("menuImportLanguagePack");
    auto *exportLangAct = addIconAction(*languageMenu_, Icon::Export, "导出翻译模板", this, [this] {
        const auto lang = quesail::currentUiLanguage();
        const QString suggested = quesail::ui::defaultSaveFilePath(
            this, QStringLiteral("quesail-i18n-%1.json").arg(quesail::uiLanguageKey(lang)));
        const QString filePath = QFileDialog::getSaveFileName(
            this, quesail::trText("导出翻译模板"), suggested, QStringLiteral("JSON (*.json)"));
        if (filePath.isEmpty())
            return;
        QFile out(filePath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            status_->setText(quesail::trText(QStringLiteral("无法写入翻译模板: %1")).arg(filePath));
            return;
        }
        out.write(quesail::exportTranslationJson(lang));
        status_->setText(quesail::trText(QStringLiteral("翻译模板已导出: %1")).arg(filePath));
    });
    exportLangAct->setObjectName("menuExportLanguageTemplate");

    auto *connections = addTopMenu("连接");
    newConnectionAction_ = addIconAction(*connections, Icon::Connection, "新建连接", this, &MainWindow::addConnection); newConnectionAction_->setObjectName("menuNewConnection");
    newLocalDbAction_ = addIconAction(*connections, Icon::Database, "新建本地数据库", this, &MainWindow::addLocalDatabase); newLocalDbAction_->setObjectName("menuNewLocalDatabase");
    addIconAction(*connections, Icon::NewFolder, "新建连接分组", navigation_, &NavigationPane::addConnectionGroup)->setObjectName("menuNewGroup");
    connections->addSeparator();
    connectAction_ = addIconAction(*connections, Icon::Plug, "打开连接", this, [this] { navigation_->openConnection(navigation_->currentItem()); }); connectAction_->setObjectName("menuOpenConnection");
    editConnectionAction_ = addIconAction(*connections, Icon::Edit, "编辑连接", this, &MainWindow::editConnection); editConnectionAction_->setObjectName("menuEditConnection");
    disconnectAction_ = addIconAction(*connections, Icon::Disconnect, "断开会话", this, [this] { closeConnection(navigation_->currentItem()); }); disconnectAction_->setObjectName("menuCloseConnection"); attachCloseAllConnectionsMenuAction(connections);
    renameAction_ = addIconAction(*connections, Icon::Edit, "重命名", navigation_, &NavigationPane::renameSelection); renameAction_->setObjectName("menuRenameConnection"); renameAction_->setShortcut(QKeySequence("F2"));
    removeAction_ = addIconAction(*connections, Icon::Remove, "删除连接", this, &MainWindow::removeConnection); removeAction_->setObjectName("menuDeleteConnection");
    connections->addSeparator();
    auto *connIoMenu = addIconMenu(*connections, Icon::Import, "导入与导出连接"); connIoMenu->setObjectName("menuConnectionImportExport");
    addIconAction(*connIoMenu, Icon::Import, "导入连接", connectionController_, &ConnectionController::importConnections)->setObjectName("menuImportConnections");
    addIconAction(*connIoMenu, Icon::Import, "导入第三方连接", connectionController_, &ConnectionController::importThirdPartyConnections)->setObjectName("menuImportThirdPartyConnections");
    addIconAction(*connIoMenu, Icon::Import, "导入 OpenSSH 配置", connectionController_, &ConnectionController::importOpenSshConfig)->setObjectName("importOpenSshConfig");
    addIconAction(*connIoMenu, Icon::Export, "导出连接", connectionController_, [this] { connectionController_->exportConnections(); })->setObjectName("menuExportConnections");
    auto *quickSsh = addIconAction(*connections, Icon::Terminal, "快速连接 SSH", this, [this] { const auto id = chooseSshConnection(); if (!id.isEmpty()) openSshWorkspace(id); }); quickSsh->setObjectName("quickSshConnection"); quickSsh->setShortcut(QKeySequence("Ctrl+Shift+K"));
    addIconAction(*connections, Icon::Key, "SSH 网络配置与隧道", this, [this] { openSshNetworkProfiles(); })->setObjectName("menuSshNetworkProfiles");
    connections->addSeparator();
    addIconAction(*connections, Icon::Plug, "驱动与运行时", this, [this] { openDriverManager(); })->setObjectName("menuDriverStatus");
    addIconAction(*connections, Icon::Plug, "自定义 JDBC 与离线源", this, [this] { openCustomJdbcRegistry(); })->setObjectName("menuCustomJdbcRegistry");
    addIconAction(*connections, Icon::Key, "云原生认证与密钥库", this, [this] { openCloudSecretDialog(); })->setObjectName("menuCloudSecret");
    auto *table = addTopMenu("表");
    newTableAction_ = addIconAction(*table, Icon::NewTable, "新建表", this, [this] { openTableDesigner(navigation_->currentItem(), false); }); newTableAction_->setObjectName("menuNewTable");
    alterTableAction_ = addIconAction(*table, Icon::EditTable, "修改表", this, [this] { openTableDesigner(navigation_->currentItem(), true); }); alterTableAction_->setObjectName("menuAlterTable");
    addIconAction(*table, Icon::Compile, "批量编译对象", this, [this] { openBatchCompile(); })->setObjectName("menuBatchCompile");
    table->addSeparator();
    addIconAction(*table, Icon::Compare, "结构比对", this, [this] { openSchemaCompare(); })->setObjectName("menuSchemaCompare");
    addIconAction(*table, Icon::Compare, "数据比对", this, [this] { openDataCompare(); })->setObjectName("menuDataCompare");
    table->addSeparator();
    addIconAction(*table, Icon::Import, "数据导入向导", this, [this] { openImportWizard(); })->setObjectName("menuImportWizard");
    addIconAction(*table, Icon::Sequence, "数据生成", this, [this] { openDataGenerator(); })->setObjectName("menuDataGenerator");
    addIconAction(*table, Icon::Export, "数据库转储", this, [this] { openDumpConfigDialog(); })->setObjectName("menuDatabaseDump");
    table->addSeparator();
    addIconAction(*table, Icon::Export, "跨库迁移", this, [this] { openDataTransfer(); })->setObjectName("menuDataTransfer");
    auto *query = addTopMenu("查询"); connect(query, &QMenu::aboutToShow, this, &MainWindow::updateWorkspaceActions);
    auto *newSql = addIconAction(*query, Icon::NewQuery, "新建查询", this, [this] { newQuery(); }); newSql->setObjectName("menuNewQuery"); newSql->setShortcut(QKeySequence("Ctrl+Y"));
    runAction_ = addIconAction(*query, Icon::Run, "运行", this, &MainWindow::runCurrent);
    addIconAction(*query, Icon::Stop, "停止当前查询", this, [this] { if (auto *pane = currentPane()) querySessions_->cancel(*pane); })->setObjectName("menuStopCurrentQuery");
    addIconAction(*query, Icon::Bi, "解释当前语句", this, [this] { if (auto *pane = currentPane()) pane->explainCurrent(); })->setObjectName("menuExplainSql");
    query->addSeparator();
    formatAction_ = addIconAction(*query, Icon::Format, "格式化 SQL", this, &MainWindow::formatCurrent); formatAction_->setShortcut(QKeySequence("Ctrl+Shift+F"));
    addIconAction(*query, Icon::Compare, "转换 SQL", this, [this] { if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->currentWidget())) pane->openSqlTool(EditorSqlTool::Convert); })->setObjectName("menuConvertSql");
    addIconAction(*query, Icon::Settings, "本地优化", this, [this] { if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->currentWidget())) pane->openSqlTool(EditorSqlTool::Optimize); })->setObjectName("menuOptimizeSql");
    addIconAction(*query, Icon::Message, "发送 SQL 选区给 AI", this, [this] { openAiAssistant(); aiAssistant_->includeEditorSelection(); })->setObjectName("menuSendSelectionToAi");
    query->addSeparator();
    addIconAction(*query, Icon::Query, "执行历史", this, [this] { openQueryHistory(); })->setObjectName("menuQueryHistory");
    addIconAction(*query, Icon::Folder, "查询库", this, [this] { openQueryLibrary(); })->setObjectName("menuQueryLibrary");
    addIconAction(*query, Icon::Save, "保存到查询库", this, [this] { saveQueryInLibrary(currentPane()); })->setObjectName("menuSaveQueryInLibrary");
    addIconAction(*query, Icon::SaveAs, "将选中 SQL 另存为片段", this, [this] { if (auto *editor = snippetActionEditor()) emit editor->saveSnippetRequested(); })->setObjectName("menuSaveQuerySnippet");
    addIconAction(*query, Icon::Link, "插入片段引用", this, [this] { if (auto *editor = snippetActionEditor()) emit editor->insertSnippetRequested(); })->setObjectName("menuInsertQuerySnippet");
    addIconAction(*query, Icon::Document, "Git SQL 工作区", this, [this] { openGitWorkspace(); })->setObjectName("menuGitWorkspace");
    query->addSeparator();
    addIconAction(*query, Icon::Model, "可视化查询构建", this, [this] { openVisualQueryBuilder(); })->setObjectName("menuVisualQueryBuilder");
    addIconAction(*query, Icon::Query, "跨库联邦查询", this, [this] { openFederatedQuery(); })->setObjectName("menuFederatedQuery");
    addIconAction(*query, Icon::Query, "多连接 SQL 执行", this, [this] { openMultiQuery(); })->setObjectName("menuMultiQuery");
    auto *sqlDiagMenu = addIconMenu(*query, Icon::Bi, "SQL 诊断与分析"); sqlDiagMenu->setObjectName("menuSqlDiagnosticsSubmenu"); sqlDiagMenu->menuAction()->setObjectName("menuSqlDiagnosticsSubmenu");
    addIconAction(*sqlDiagMenu, Icon::Outline, "血缘与计划对比", this, [this] { openLineagePlan(); })->setObjectName("menuLineagePlan");
    auto *tools = addTopMenu("工具");
    auto *settings = addIconAction(*tools, Icon::Settings, "首选项", this, [this] { showSettings(); }); settings->setObjectName("applicationSettingsAction"); settings->setMenuRole(QAction::PreferencesRole); settings->setShortcut(QKeySequence("Ctrl+,"));
    tools->addSeparator();
    auto *assistant = addIconAction(*tools, Icon::Message, "AI 助手", this, &MainWindow::toggleAiAssistant); assistant->setObjectName("menuAiAssistant"); assistant->setCheckable(true); assistant->setShortcut(QKeySequence("Ctrl+Shift+I"));
    tools->addSeparator();
    addIconAction(*tools, Icon::Bi, "数据库监控", this, [this] { openDbMonitor(); })->setObjectName("menuDbMonitor");
    addIconAction(*tools, Icon::Bi, "内存监控", this, [this] { openMemoryMonitor(); })->setObjectName("menuMemoryMonitor");
    addIconAction(*tools, Icon::Tasks, "后台任务", taskCenter_, &quesail::ui::TaskCenter::show)->setObjectName("menuBackgroundTasks");
    tools->addSeparator();
    addIconAction(*tools, Icon::Bi, "BI 看板", this, [this] { openBiDashboard(); })->setObjectName("menuBiDashboard");
    addIconAction(*tools, Icon::Document, "本地文件分析", this, [this] { openFileAnalytics(); })->setObjectName("menuFileAnalytics");
    addIconAction(*tools, Icon::NewTable, "现代数据库高阶工作区", this, [this] { openModernDbWorkbench(); })->setObjectName("menuModernDbWorkbench");
    tools->addSeparator();
    auto *govMenu = addIconMenu(*tools, Icon::Protection, "治理与安全"); govMenu->setObjectName("menuGovernanceSecuritySubmenu"); govMenu->menuAction()->setObjectName("menuGovernanceSecuritySubmenu");
    addIconAction(*govMenu, Icon::Protection, "防呆巡检与恢复", this, [this] { openHealthRecoveryPane(); })->setObjectName("menuHealthRecoveryPane");
    addIconAction(*govMenu, Icon::Protection, "敏感数据脱敏规则", this, [this] { openPiiMaskingDialog(); })->setObjectName("menuPiiMasking");
    auto *advMenu = addIconMenu(*tools, Icon::Settings, "进阶开发与排障"); advMenu->setObjectName("menuAdvancedDevToolsSubmenu"); advMenu->menuAction()->setObjectName("menuAdvancedDevToolsSubmenu");
    addIconAction(*advMenu, Icon::Automation, "自动化批处理", this, [this] { openAutomationPane(); })->setObjectName("menuAutomationPipeline");
    addIconAction(*advMenu, Icon::Message, "MQ 与 SSH 进阶排障", this, [this] { openMqSshTools(); })->setObjectName("menuMqSshTools");
    tools->addSeparator();
    addIconAction(*tools, Icon::Key, "快捷键方案", this, [this] { openKeymapDialog(); })->setObjectName("menuKeymapPresets");
    addIconAction(*tools, Icon::Plug, "插件与扩展管理", this, [this] { openPluginManager(); })->setObjectName("menuPluginManager");
    quesail::ui::appendWave2ToolsMenuActions(table, query, tools, this);
    updateNodeActions();
    auto *modeling = addTopMenu("建模");
    auto *newModel = addIconAction(*modeling, Icon::NewQuery, "新建 ER 模型", this, &MainWindow::newErProject);
    newModel->setObjectName("menuNewErModel");
    auto *openModel = addIconAction(*modeling, Icon::Open, "打开 ER 模型", this, &MainWindow::openErProject);
    openModel->setObjectName("menuOpenErModel");
    auto *reverseModel = addIconAction(*modeling, Icon::Import, "从数据库逆向导入", this,
        [this] { importErProject(navigation_->currentItem()); });
    reverseModel->setObjectName("menuReverseErModel");
    quickEntries_->setModelActions({newModel, openModel, reverseModel});
    auto *help = addTopMenu("帮助");
    applicationHelp_ =
        new ApplicationHelp(help, this, dataDirectory_, startupTiming_);
    applicationHelp_->setOpenUpdateCenterCallback([this] { openUpdateCenter(0); });
    if (quesail::currentUiLanguage() != quesail::UiLanguage::ZhCn) retranslateUi(); else refreshDynamicLanguageLabels();
}

void MainWindow::rebuildThemeMenu() {
    if (!themeMenu_)
        return;
    using Icon = quesail::ui::QuickActionIcon;
    using quesail::ui::addIconAction;
    themeMenu_->clear();
    themeChoiceActions_.clear();
    followSystemThemeAction_ = nullptr;

    auto *group = new QActionGroup(themeMenu_);
    group->setExclusive(true);
    const QString normalizedSetting = quesail::normalizeThemeSetting(preferences_.themeMode);
    const QString resolvedId = quesail::ui::resolveThemeId(normalizedSetting);

    for (const auto &spec : quesail::availableThemes()) {
        auto *act = themeMenu_->addAction(quesail::trText(spec.name));
        act->setProperty("i18nKey", spec.name);
        act->setProperty("themeId", spec.id);
        act->setCheckable(true);
        act->setObjectName(spec.id == QLatin1String("dark")
                               ? QStringLiteral("menuDarkTheme")
                               : QStringLiteral("menuTheme_") + spec.id);
        act->setChecked(normalizedSetting != QLatin1String("system") && resolvedId == spec.id);
        group->addAction(act);
        const QString themeId = spec.id;
        connect(act, &QAction::triggered, this, [this, themeId]() {
            applyActiveTheme(themeId, true);
        });
        themeChoiceActions_.push_back(act);
    }

    followSystemThemeAction_ = themeMenu_->addAction(quesail::trText("跟随系统"));
    followSystemThemeAction_->setProperty("i18nKey", QStringLiteral("跟随系统"));
    followSystemThemeAction_->setObjectName(QStringLiteral("menuSystemTheme"));
    followSystemThemeAction_->setCheckable(true);
    followSystemThemeAction_->setChecked(normalizedSetting == QLatin1String("system"));
    group->addAction(followSystemThemeAction_);
    connect(followSystemThemeAction_, &QAction::triggered, this, [this]() {
        applyActiveTheme(QStringLiteral("system"), true);
    });

    themeMenu_->addSeparator();
    auto *importThemeAct = addIconAction(*themeMenu_, Icon::Import, "导入主题 JSON", this, [this] {
        const QString filePath = QFileDialog::getOpenFileName(
            this, quesail::trText("导入主题 JSON"), quesail::ui::defaultOpenDirectory(this), QStringLiteral("JSON (*.json)"));
        if (filePath.isEmpty())
            return;
        QFile f(filePath);
        if (!f.open(QIODevice::ReadOnly)) {
            status_->setText(quesail::trText(QStringLiteral("无法读取主题文件: %1")).arg(filePath));
            return;
        }
        const QByteArray bytes = f.readAll();
        QString themeId;
        QString err;
        if (!quesail::registerCustomThemeJson(bytes, &themeId, &err)) {
            status_->setText(err.isEmpty() ? QStringLiteral("导入主题失败") : err);
            return;
        }
        const QString themesDir = QDir(dataDirectory_).filePath(QStringLiteral("themes"));
        if (QDir().mkpath(themesDir)) {
            QFile out(QDir(themesDir).filePath(themeId + QStringLiteral(".json")));
            if (out.open(QIODevice::WriteOnly | QIODevice::Truncate))
                out.write(bytes);
        }
        rebuildThemeMenu();
        applyActiveTheme(themeId, true);
    });
    importThemeAct->setObjectName(QStringLiteral("menuImportTheme"));

    auto *exportThemeAct = addIconAction(*themeMenu_, Icon::Export, "导出当前主题模板", this, [this] {
        const auto spec = quesail::activeThemeSpec();
        const QString suggested = quesail::ui::defaultSaveFilePath(this, spec.id + QStringLiteral(".json"));
        const QString filePath = QFileDialog::getSaveFileName(
            this, quesail::trText("导出当前主题模板"), suggested, QStringLiteral("JSON (*.json)"));
        if (filePath.isEmpty())
            return;
        QFile out(filePath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            status_->setText(quesail::trText(QStringLiteral("无法导出主题文件: %1")).arg(filePath));
            return;
        }
        out.write(quesail::exportThemeSpecJson(spec));
        status_->setText(quesail::trText(QStringLiteral("主题模板已导出: %1")).arg(filePath));
    });
    exportThemeAct->setObjectName(QStringLiteral("menuExportThemeTemplate"));
}
