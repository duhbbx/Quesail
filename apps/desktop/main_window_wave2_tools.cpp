// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "main_window_wave2_tools.hpp"
#include "command_registry.hpp"
#include "desktop_engine_host.hpp"
#include "main_window_app_lock.hpp"
#include "components.hpp"
#include "data_pane.hpp"
#include "editor_live_template_session.hpp"
#include "live_template_manager_dialog.hpp"
#include "database_storage_monitor.hpp"
#include "database_storage_pane.hpp"
#include "semantic_graph_inspector_dialog.hpp"
#include "change_plan_audit_dialog.hpp"
#include "semantic_graph_workspace_indexer.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/query_service.hpp"
#include "fulltext_data_search_pane.hpp"
#include "project_scope_controller.hpp"
#include "connection_controller.hpp"
#include "metadata_controller.hpp"
#include "navigation_pane.hpp"
#include "quesail/local_store.hpp"
#include <QJsonDocument>
#include <QTimer>
#include "local_kv_browser_pane.hpp"
#include "main_window.hpp"
#include "pii_compliance_pane.hpp"
#include "referential_subset_pane.hpp"
#include "schema_payload_dialog.hpp"
#include "schema_payload_preview_widget.hpp"
#include "sql_v16_migration_opt_dialog.hpp"
#include "sql_v16_tools_dialog.hpp"
#include "storage_waste_pane.hpp"
#include "wire_proxy_pane.hpp"
#include "workspace_pane.hpp"
#include "workspace_split_controller.hpp"
#include "quesail/i18n.hpp"

#include <QMenu>
#include <QVBoxLayout>

namespace quesail::ui {

namespace {
class ToolWorkspacePane final : public WorkspacePane {
public:
    ToolWorkspacePane(QWidget *content, const QString &toolId, QWidget *parent = nullptr)
        : WorkspacePane(parent), toolId_(toolId) {
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(0);
        content->setParent(this);
        layout->addWidget(content);
    }
    QJsonObject sessionState() const override {
        QJsonObject obj;
        obj.insert(QStringLiteral("tool"), toolId_);
        return obj;
    }
private:
    QString toolId_;
};
} // namespace

void appendWave2ToolsMenuActions(QMenu *tableMenu, QMenu *queryMenu, QMenu *toolsMenu, MainWindow *window) {
    if (!toolsMenu || !window)
        return;
    CommandRegistry *registry = window->commandRegistry();
    if (!registry)
        return;
    if (auto *engineHost = DesktopEngineHost::ensureForParent(window)) {
        engineHost->attachCommandRegistry(registry);
        engineHost->startDaemonIfConfigured();
    }
    auto registerAndBind = [&](QMenu *menu,
                               const QString &id,
                               const QString &objectName,
                               QuickActionIcon icon,
                               const QString &titleKey,
                               const QString &categoryKey,
                               CommandCategory category,
                               bool aiCallable,
                               std::function<void()> fn) {
        CommandDescriptor desc;
        desc.id = id;
        desc.actionObjectName = objectName;
        desc.titleKey = titleKey;
        desc.categoryPath = categoryKey;
        desc.icon = icon;
        desc.category = category;
        desc.riskTier = CommandRiskTier::ReadOnly;
        desc.aiCallable = aiCallable;
        desc.execute = std::move(fn);
        registry->registerCommand(std::move(desc));
        if (menu)
            registry->bindToMenu(id, *menu, window);
    };

    if (tableMenu) {
        registerAndBind(tableMenu,
                        QStringLiteral("tools.fullTextDataSearch"),
                        QStringLiteral("toolFullTextDataSearch"),
                        QuickActionIcon::Search,
                        QStringLiteral("全库数据全文检索"),
                        QStringLiteral("表"),
                        CommandCategory::Table,
                        true,
                        [window] { openFullTextDataSearchDialog(window); });
    }
    if (queryMenu) {
        registerAndBind(queryMenu,
                        QStringLiteral("query.liveTemplates"),
                        QStringLiteral("toolLiveTemplates"),
                        QuickActionIcon::Outline,
                        QStringLiteral("自动替换与实时模板"),
                        QStringLiteral("查询"),
                        CommandCategory::Query,
                        false,
                        [window] { openLiveTemplateManagerDialog(window); });
    }
    if (tableMenu) {
        tableMenu->addSeparator();
        registerAndBind(tableMenu,
                        QStringLiteral("table.sqlMigrationDiff"),
                        QStringLiteral("toolSqlMigrationDiff"),
                        QuickActionIcon::Network,
                        QStringLiteral("跨库迁移降级与差分验证"),
                        QStringLiteral("表"),
                        CommandCategory::Table,
                        false,
                        [window] {
                            openSqlMigrationAndDiffDialog(window, {}, sql::compiler::Dialect::Oracle);
                        });
        registerAndBind(tableMenu,
                        QStringLiteral("table.referentialSubset"),
                        QStringLiteral("toolReferentialSubset"),
                        QuickActionIcon::Copy,
                        QStringLiteral("参照完整脱敏子集抽取"),
                        QStringLiteral("表"),
                        CommandCategory::Table,
                        false,
                        [window] { openReferentialSubsetPane(window); });
    }
    if (queryMenu) {
        QMenu *diagMenu = queryMenu->findChild<QMenu *>(QStringLiteral("menuSqlDiagnosticsSubmenu"));
        if (!diagMenu) {
            queryMenu->addSeparator();
            diagMenu = addIconMenu(*queryMenu, QuickActionIcon::Bi,
                                   quesail::trText(QStringLiteral("SQL 诊断与分析")));
            diagMenu->menuAction()->setObjectName(QStringLiteral("menuSqlDiagnosticsSubmenu"));
            diagMenu->setObjectName(QStringLiteral("menuSqlDiagnosticsSubmenu"));
        }
        registerAndBind(diagMenu,
                        QStringLiteral("query.sqlEquivalenceWitness"),
                        QStringLiteral("toolSqlEquivalenceWitness"),
                        QuickActionIcon::Check,
                        QStringLiteral("SQL 等价性与反例验证"),
                        QStringLiteral("SQL 诊断与分析"),
                        CommandCategory::Query,
                        true,
                        [window] { openSqlEquivalenceWitnessDialog(window, {}); });
        registerAndBind(diagMenu,
                        QStringLiteral("query.sqlStylePatternDsl"),
                        QStringLiteral("toolSqlStylePatternDsl"),
                        QuickActionIcon::Outline,
                        QStringLiteral("SQL 风格学习与模式检测"),
                        QStringLiteral("SQL 诊断与分析"),
                        CommandCategory::Query,
                        true,
                        [window] {
                            openSqlStyleAndPatternDslDialog(window, {}, sql::compiler::Dialect::PostgreSQL);
                        });
        registerAndBind(diagMenu,
                        QStringLiteral("query.sqlWorkloadSqo"),
                        QStringLiteral("toolSqlWorkloadSqo"),
                        QuickActionIcon::Check,
                        QStringLiteral("工作负载索引与语义优化"),
                        QStringLiteral("SQL 诊断与分析"),
                        CommandCategory::Query,
                        true,
                        [window] {
                            openSqlWorkloadAndSqoDialog(window, {}, sql::compiler::Dialect::PostgreSQL);
                        });
    }
    if (QMenu *govMenu = toolsMenu->findChild<QMenu *>(QStringLiteral("menuGovernanceSecuritySubmenu"))) {
        registerAndBind(govMenu,
                        QStringLiteral("tools.databaseStorageUsage"),
                        QStringLiteral("toolDatabaseStorageUsage"),
                        QuickActionIcon::Database,
                        QStringLiteral("磁盘与内存占用"),
                        QStringLiteral("治理与安全"),
                        CommandCategory::Governance,
                        true,
                        [window] { openDatabaseStoragePane(window); });
        registerAndBind(govMenu,
                        QStringLiteral("tools.storageWasteAdvisor"),
                        QStringLiteral("toolStorageWasteAdvisor"),
                        QuickActionIcon::Check,
                        QStringLiteral("存储瘦身与成本顾问"),
                        QStringLiteral("治理与安全"),
                        CommandCategory::Governance,
                        true,
                        [window] { openStorageWastePane(window); });
        registerAndBind(govMenu,
                        QStringLiteral("tools.piiComplianceScanner"),
                        QStringLiteral("toolPiiComplianceScanner"),
                        QuickActionIcon::Protection,
                        QStringLiteral("隐私合规残留扫描"),
                        QStringLiteral("治理与安全"),
                        CommandCategory::Governance,
                        true,
                        [window] { openPiiCompliancePane(window); });
        registerAndBind(govMenu,
                        QStringLiteral("tools.semanticGraphInspector"),
                        QStringLiteral("toolSemanticGraphInspector"),
                        QuickActionIcon::Network,
                        QStringLiteral("依赖图"),
                        QStringLiteral("治理与安全"),
                        CommandCategory::Governance,
                        true,
                        [window] {
                            if (!window)
                                return;
                            auto *indexer = window->findChild<SemanticGraphWorkspaceIndexer *>(
                                QStringLiteral("semanticGraphWorkspaceIndexer"));
                            const quesail::SemanticGraph *graph = indexer ? indexer->semanticGraph() : workspaceSemanticGraphForWindow(window);
                            if (!graph)
                                return;
                            auto *dlg = new SemanticGraphInspectorDialog(graph, indexer, window);
                            dlg->setAttribute(Qt::WA_DeleteOnClose);
                            dlg->show();
                        });
        registerAndBind(govMenu,
                        QStringLiteral("tools.changePlanAudit"),
                        QStringLiteral("toolChangePlanAudit"),
                        QuickActionIcon::Check,
                        QStringLiteral("执行计划"),
                        QStringLiteral("治理与安全"),
                        CommandCategory::Governance,
                        true,
                        [window] {
                            if (!window)
                                return;
                            auto *indexer = window->findChild<SemanticGraphWorkspaceIndexer *>(
                                QStringLiteral("semanticGraphWorkspaceIndexer"));
                            const QString dataDir = indexer ? indexer->dataDirectory() : QString{};
                            auto *dlg = new ChangePlanAuditDialog(dataDir, {}, window);
                            dlg->setAttribute(Qt::WA_DeleteOnClose);
                            dlg->show();
                        });
        appendAppLockMenuActions(govMenu, window);
    } else {
        appendAppLockMenuActions(toolsMenu, window);
    }
    if (QMenu *advMenu = toolsMenu->findChild<QMenu *>(QStringLiteral("menuAdvancedDevToolsSubmenu"))) {
        registerAndBind(advMenu,
                        QStringLiteral("tools.localWireProxy"),
                        QStringLiteral("toolLocalWireProxy"),
                        QuickActionIcon::Network,
                        QStringLiteral("本地 SQL 透明代理抓包"),
                        QStringLiteral("进阶开发与排障"),
                        CommandCategory::Advanced,
                        false,
                        [window] { openWireProxyPane(window); });
        registerAndBind(advMenu,
                        QStringLiteral("tools.schemaPayloadCodec"),
                        QStringLiteral("toolSchemaPayloadCodec"),
                        QuickActionIcon::Type,
                        QStringLiteral("二进制 Schema 解码"),
                        QStringLiteral("进阶开发与排障"),
                        CommandCategory::Advanced,
                        false,
                        [window] { openSchemaPayloadDialog(window); });
        registerAndBind(advMenu,
                        QStringLiteral("tools.localKvBrowser"),
                        QStringLiteral("toolLocalKvBrowser"),
                        QuickActionIcon::Database,
                        QStringLiteral("本地 KV 文件浏览器"),
                        QStringLiteral("进阶开发与排障"),
                        CommandCategory::Advanced,
                        false,
                        [window] { openLocalKvBrowserPane(window); });
    }
}

void openFullTextDataSearchDialog(MainWindow *window,
                                  const QString &profileId,
                                  const QString &database,
                                  const QString &schema) {
    if (!window)
        return;
    QString effectiveProfileId = profileId;
    QString effectiveDatabase = database;
    QString effectiveSchema = schema;
    if (effectiveProfileId.isEmpty() && window->navigation_) {
        for (auto *item = window->navigation_->currentItem(); item; item = item->parent()) {
            const QString id = item->data(0, Qt::UserRole).toString();
            const auto node = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            if (effectiveSchema.isEmpty()) {
                if (!node.schema.isEmpty())
                    effectiveSchema = node.schema;
                else if (node.kind == QLatin1String("schema") && !node.name.isEmpty())
                    effectiveSchema = node.name;
            }
            if (effectiveDatabase.isEmpty()) {
                if (!node.database.isEmpty())
                    effectiveDatabase = node.database;
                else if (node.kind == QLatin1String("database") && !node.name.isEmpty())
                    effectiveDatabase = node.name;
            }
            if (!id.isEmpty()) {
                effectiveProfileId = id;
                break;
            }
        }
    }
    if (!effectiveProfileId.isEmpty()) {
        bool validDb = false;
        for (int i = 0; i < int(window->profiles_.size()); ++i) {
            if (window->profiles_.at(i).id == effectiveProfileId) {
                validDb = !quesail::isNonDatabaseConnection(window->profiles_.at(i).driver);
                break;
            }
        }
        if (!validDb) {
            effectiveProfileId.clear();
            effectiveDatabase.clear();
            effectiveSchema.clear();
        }
    }
    auto *pc = ProjectScopeController::findOn(window);
    auto *pane = new FullTextDataSearchPane(
        pc ? pc->visibleProfiles() : window->profiles_,
        [window](const QString &id) {
            return window->connectionController_
                       ? window->connectionController_->authenticatedProfile(id)
                       : std::optional<quesail::ConnectionProfile>{};
        },
        [window](const QString &id) {
            return window->navigation_ ? window->navigation_->namespaces(id)
                                       : QVector<quesail::CatalogNode>{};
        },
        effectiveProfileId, effectiveDatabase, effectiveSchema, window);
    QObject::connect(pane, &FullTextDataSearchPane::openPreviewSqlRequested, window,
                     [window](const QString &pid, const QString &db, const QString &sch, const QString &sql) {
                         window->newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, sch);
                     });
    QObject::connect(pane, &FullTextDataSearchPane::openTableRowRequested, window,
                     [window](const QString &pid, const quesail::CatalogNode &node,
                              const QString &col, const QVariant &val) {
                         auto it = window->profiles_.cend();
                         for (auto cur = window->profiles_.cbegin(); cur != window->profiles_.cend(); ++cur) {
                             if (cur->id == pid) { it = cur; break; }
                         }
                         if (it == window->profiles_.cend())
                             return;
                         if (auto *dp = window->createDataPane(*it, node)) {
                             if (!col.isEmpty())
                                 dp->applyInitialFilter(col, quesail::DataFilter::Equal, val);
                             const int dpIdx = window->addWorkspaceTab(dp, dp->tabTitle(), quesail::ui::databaseIcon(it->driver));
                             window->tabs_->setCurrentIndex(dpIdx);
                         }
                     });
    const int idx = window->addTranslatedWorkspaceTab(pane, QStringLiteral("全库数据全文检索"),
                                                      quickActionIcon(QuickActionIcon::Search));
    window->tabs_->setCurrentIndex(idx);
}

void openLiveTemplateManagerDialog(MainWindow *window) {
    if (!window)
        return;
    auto *dlg = new LiveTemplateManagerDialog(window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

void openSchemaPayloadDialog(MainWindow *window) {
    if (!window)
        return;
    auto *dlg = new SchemaPayloadDialog(window);
    dlg->setAttribute(Qt::WA_DeleteOnClose, true);
    dlg->show();
}

void openWireProxyPane(MainWindow *window) {
    if (!window)
        return;
    auto *content = new ::WireProxyPane(window);
    auto *pane = new ToolWorkspacePane(content, QStringLiteral("wireProxy"), window);
    QObject::connect(content, &::WireProxyPane::openSqlInEditor, window,
                     [window](const QString &sql, quesail::WireProtocolKind) {
                         window->newQuery(sql);
                     });
    window->addWorkspaceTab(pane, content->tabTitle(), quickActionIcon(QuickActionIcon::Network));
}

void openLocalKvBrowserPane(MainWindow *window) {
    if (!window)
        return;
    auto *content = new LocalKvBrowserPane(window);
    auto *schemaPreview = new SchemaPayloadPreviewWidget(content);
    content->addValueInspectorTab(quesail::trText(QStringLiteral("Schema 解码")), schemaPreview);
    QObject::connect(content, &LocalKvBrowserPane::currentValueChanged, schemaPreview,
                     [schemaPreview](const QByteArray &value) {
                         if (value.isEmpty())
                             schemaPreview->clear();
                         else
                             schemaPreview->setData(value);
                     });
    auto *pane = new ToolWorkspacePane(content, QStringLiteral("localKvBrowser"), window);
    window->addWorkspaceTab(pane, content->tabTitle(), quickActionIcon(QuickActionIcon::Database));
}

void openReferentialSubsetPane(MainWindow *window) {
    if (!window)
        return;
    auto *pane = new ReferentialSubsetPane(window->profiles_, {}, {}, {}, {}, window);
    pane->setCachedNamespacesProvider([window](const QString &pid) {
        return window->navigation_ ? window->navigation_->namespaces(pid) : QVector<quesail::CatalogNode>{};
    });
    QObject::connect(pane, &ReferentialSubsetPane::openSqlInEditor, window,
                     [window](const QString &sql, const QString &pid, const QString &db, const QString &schema) {
                         window->newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, schema);
                     });
    window->addWorkspaceTab(pane, quesail::trText(QStringLiteral("脱敏子集抽取")),
                            quickActionIcon(QuickActionIcon::Copy));
}

void openStorageWastePane(MainWindow *window) {
    if (!window)
        return;
    auto *pane = new StorageWastePane(window->profiles_, {}, {}, {}, window);
    pane->setCachedNamespacesProvider([window](const QString &pid) {
        return window->navigation_ ? window->navigation_->namespaces(pid) : QVector<quesail::CatalogNode>{};
    });
    QObject::connect(pane, &StorageWastePane::openSqlInEditor, window,
                     [window](const QString &sql, const QString &pid, const QString &db, const QString &schema) {
                         window->newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, schema);
                     });
    window->addWorkspaceTab(pane, quesail::trText(QStringLiteral("存储瘦身顾问")),
                            quickActionIcon(QuickActionIcon::Check));
}

void openPiiCompliancePane(MainWindow *window) {
    if (!window)
        return;
    auto *pane = new PiiCompliancePane(window->profiles_, {}, {}, {}, window);
    pane->setCachedNamespacesProvider([window](const QString &pid) {
        return window->navigation_ ? window->navigation_->namespaces(pid) : QVector<quesail::CatalogNode>{};
    });
    QObject::connect(pane, &PiiCompliancePane::openSqlInEditor, window,
                     [window](const QString &sql, const QString &pid, const QString &db, const QString &schema) {
                         window->newQuery(sql, pid, db, quesail::WorkspaceTabKind::Query, schema);
                     });
    QObject::connect(pane, &PiiCompliancePane::complianceReportReady, window,
                     [window](const QString &pid, const quesail::ComplianceScanReport &report) {
                         if (window && window->metadata_) {
                             window->metadata_->semanticGraph().attachComplianceReport(pid, report);
                             quesail::recordComplianceScanReport(
                                 quesail::localStorePath(window->dataDirectory_), pid, report);
                         }
                     });
    window->addWorkspaceTab(pane, quesail::trText(QStringLiteral("隐私合规扫描")),
                            quickActionIcon(QuickActionIcon::Protection));
}

void installDatabaseStorageMonitor(MainWindow *window) {
    if (!window)
        return;
    auto *monitor = new DatabaseStorageMonitor(
        window,
        window->statusBar(),
        quesail::localStorePath(window->dataDirectory_),
        [window]() -> const QVector<quesail::ConnectionProfile> & { return window->profiles_; },
        [window] { return quesail::storageAlertPolicyFromJson(QJsonDocument::fromJson(window->preferences_.storageAlertJson.toUtf8()).object()); },
        [window](const QString &pid, const QString &db) { openDatabaseStoragePane(window, pid, db); },
        window);
    monitor->setObjectName(QStringLiteral("databaseStorageMonitor"));
    monitor->setSnapshotObserver([window](const quesail::DatabaseStorageSnapshot &snap) {
        if (window && window->metadata_)
            window->metadata_->semanticGraph().attachStorageSnapshot(snap);
    });
    if (window->metadata_) {
        auto *indexer = new SemanticGraphWorkspaceIndexer(
            &window->metadata_->semanticGraph(),
            window->tabs_,
            window->dataDirectory_,
            [window]() -> const QVector<quesail::ConnectionProfile> & { return window->profiles_; },
            window);
        indexer->setObjectName(QStringLiteral("semanticGraphWorkspaceIndexer"));
        QObject::connect(&window->service_, &quesail::QueryService::objectDependenciesCaptured,
                         window,
                         [window](const QString &pid, quesail::DatabaseKind drv,
                                  const quesail::CatalogDependencyResult &deps) {
                             if (window && window->metadata_)
                                 window->metadata_->semanticGraph().ingestCatalogDependencies(pid, drv, deps);
                         });
        QObject::connect(&window->service_, &quesail::QueryService::objectDefinitionCaptured,
                         window,
                         [window](const QString &pid, quesail::DatabaseKind drv,
                                  const QString &db, const QString &sch,
                                  const QString &kind, const QString &name, const QString &sql) {
                             if (window && window->metadata_) {
                                 window->metadata_->semanticGraph().ingestObjectDefinition(
                                     pid, drv, db, sch, quesail::entityKindFromMetadataString(kind), name, sql);
                             }
                         });
        QTimer::singleShot(800, indexer, &SemanticGraphWorkspaceIndexer::refreshQueryLibraryAsync);
        QTimer::singleShot(0, window, [window, monitor, indexer] {
            if (!window->navigation_)
                return;
            QObject::connect(window->navigation_, &NavigationPane::catalogLoaded, monitor,
                             [monitor](const QString &id, const quesail::CatalogNode &, const quesail::CatalogResult &res) {
                                 if (res.error.isEmpty())
                                     monitor->onConnectionCatalogLoaded(id);
                             });
            QObject::connect(window->navigation_, &NavigationPane::queryLibraryRefreshRequested, indexer,
                             &SemanticGraphWorkspaceIndexer::refreshQueryLibraryAsync);
        });
    } else {
        QTimer::singleShot(0, window, [window, monitor] {
            if (!window->navigation_)
                return;
            QObject::connect(window->navigation_, &NavigationPane::catalogLoaded, monitor,
                             [monitor](const QString &id, const quesail::CatalogNode &, const quesail::CatalogResult &res) {
                                 if (res.error.isEmpty())
                                     monitor->onConnectionCatalogLoaded(id);
                             });
        });
    }
}

void openDatabaseStoragePane(MainWindow *window,
                             const QString &profileId,
                             const QString &database,
                             const QString &schema) {
    if (!window)
        return;
    QString effectiveProfileId = profileId;
    QString effectiveDatabase = database;
    QString effectiveSchema = schema;
    if (effectiveProfileId.isEmpty() && window->navigation_) {
        for (auto *item = window->navigation_->currentItem(); item; item = item->parent()) {
            const QString id = item->data(0, Qt::UserRole).toString();
            const auto node = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
            if (effectiveSchema.isEmpty()) {
                if (!node.schema.isEmpty())
                    effectiveSchema = node.schema;
                else if (node.kind == QLatin1String("schema") && !node.name.isEmpty())
                    effectiveSchema = node.name;
            }
            if (effectiveDatabase.isEmpty()) {
                if (!node.database.isEmpty())
                    effectiveDatabase = node.database;
                else if (node.kind == QLatin1String("database") && !node.name.isEmpty())
                    effectiveDatabase = node.name;
            }
            if (!id.isEmpty()) {
                effectiveProfileId = id;
                break;
            }
        }
    }
    for (int i = 0; i < window->tabs_->count(); ++i) {
        if (auto *existing = qobject_cast<DatabaseStoragePane *>(window->tabs_->widget(i))) {
            existing->focusProfile(effectiveProfileId, effectiveDatabase, effectiveSchema);
            window->tabs_->setCurrentIndex(i);
            return;
        }
    }
    auto *monitor = window->findChild<DatabaseStorageMonitor *>(QStringLiteral("databaseStorageMonitor"));
    auto *pane = new DatabaseStoragePane(
        window->profiles_,
        quesail::localStorePath(window->dataDirectory_),
        [window](const QString &id) {
            return window->connectionController_
                       ? window->connectionController_->authenticatedProfile(id)
                       : std::optional<quesail::ConnectionProfile>{};
        },
        [window] { return quesail::storageAlertPolicyFromJson(QJsonDocument::fromJson(window->preferences_.storageAlertJson.toUtf8()).object()); },
        [window, monitor](const quesail::StorageAlertPolicy &policy) {
            window->preferences_.storageAlertJson = QString::fromUtf8(QJsonDocument(quesail::storageAlertPolicyToJson(policy)).toJson(QJsonDocument::Compact));
            saveApplicationSettings(quesail::localStorePath(window->dataDirectory_), window->preferences_);
            if (monitor)
                monitor->updatePolicy(policy);
        },
        [window, monitor](const quesail::DatabaseStorageSnapshot &snap) {
            if (monitor)
                monitor->ingestSnapshot(snap, false);
            if (window && window->metadata_)
                window->metadata_->semanticGraph().attachStorageSnapshot(snap);
        },
        effectiveProfileId, effectiveDatabase, effectiveSchema, window);
    QObject::connect(pane, &DatabaseStoragePane::openTableRequested, window,
                     [window](const QString &pid, const quesail::CatalogNode &node) {
                         auto it = window->profiles_.cend();
                         for (auto cur = window->profiles_.cbegin(); cur != window->profiles_.cend(); ++cur) {
                             if (cur->id == pid) { it = cur; break; }
                         }
                         if (it == window->profiles_.cend())
                             return;
                         if (auto *dp = window->createDataPane(*it, node)) {
                             const int dpIdx = window->addWorkspaceTab(dp, dp->tabTitle(), quesail::ui::databaseIcon(it->driver));
                             window->tabs_->setCurrentIndex(dpIdx);
                         }
                     });
    QObject::connect(pane, &DatabaseStoragePane::openStorageWasteRequested, window,
                     [window](const QString &, const QString &, const QString &) {
                         openStorageWastePane(window);
                     });
    const int idx = window->addTranslatedWorkspaceTab(pane, QStringLiteral("磁盘与内存占用"),
                                                      quickActionIcon(QuickActionIcon::Database));
    window->tabs_->setCurrentIndex(idx);
}

} // namespace quesail::ui
