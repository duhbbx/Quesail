#include "project_scope_controller.hpp"
#include "result_grid_appearance.hpp"
#include "main_window_internal.hpp"
#include "main_window_app_lock.hpp"
#include "perf_status_badge.hpp"
#include "driver_error_action.hpp"
#include "lazy_workspace_pane.hpp"
#include "sql_formatting.hpp"
#include "application_settings_editor_prefs.hpp"
#include "saved_sql_target_store.hpp"
#include "mongo_workbench_pane.hpp"
#include "mq_workbench_pane.hpp"
#include "graph_workbench_pane.hpp"
#include "olap_ts_workbench_pane.hpp"
#include "bi_dashboard_pane.hpp"
#include "table_ddl_pane.hpp"
#include "database_job.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/sql_live_templates.hpp"
#include <QDir>
#include <QSet>
#include <QTabBar>

using quesail::desktop::main_window_detail::connectionsDigest;

void MainWindow::editConnection() {
    auto *item = navigation_->currentItem();
    if (!item ||
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    connectionController_->edit(item->data(0, Qt::UserRole).toString());
}
bool MainWindow::hasConnectionDrafts(const QString &id) const {
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
        if (!pane || pane->profileId != id)
            continue;
        if (auto *query = dynamic_cast<QueryPane *>(pane);
            query && (query->hasActiveTransaction() || query->hasResultEdits() || query->committingResultEdits()))
            return true;
        for (auto *source : sourceEditors(pane))
            if (source->dirty())
                return true;
        if (auto *data = dynamic_cast<DataPane *>(pane); data && data->dirty())
            return true;
        if (auto *table = dynamic_cast<TablePane *>(pane);
            table && table->dirty())
            return true;
        if (auto *designer = dynamic_cast<ObjectDesignPane *>(pane);
            designer && (designer->hasDraftChanges() || designer->isOperationInProgress()))
            return true;
    }
    return false;
}
void MainWindow::handleConnectionSaved(const QString &id, bool edited, bool endpointChanged) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &entry) { return entry.id == id; });
    if (profile == profiles_.cend())
        return;
    const auto name = profile->name;
    if (quesail::isNonDatabaseConnection(profile->driver)) {
        if (endpointChanged && profile->driver == quesail::DatabaseKind::Ssh) {
            for (auto *pane : sshPanes())
                if (pane->usesProfile(id)) pane->disconnectSession();
        }
        for (int i = tabs_->count() - 1; i >= 0; --i) {
            if (auto *pane = dynamic_cast<SshPane *>(tabs_->widget(i)); pane && pane->profileId == id) {
                if (endpointChanged) disposeWorkspacePane(pane);
                else if (pane->property("workspaceCustomTitle").toString().trimmed().isEmpty())
                    tabs_->setTabText(i, pane->tabTitle(name));
            } else if (auto *wp = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
                       wp && wp->profileId == id && endpointChanged) {
                if (dynamic_cast<SshPortForwardPane *>(wp) || qobject_cast<ServerOpsPane *>(wp) ||
                    qobject_cast<ObjectStoragePane *>(wp) || qobject_cast<CommPane *>(wp) ||
                    qobject_cast<InfraBrowserPane *>(wp)) {
                    disposeWorkspacePane(wp);
                }
            }
        }
        navigation_->rebuild();
        navigation_->selectItem(navigation_->connectionItem(id), true);
        lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
        return;
    }
    if (endpointChanged) {
        metadata_->removeProfile(id);
        querySessions_->disconnectProfile(id);
        if (auto *item = navigation_->connectionItem(id))
            navigation_->clearConnectionCatalog(item);
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i));
                query && query->profileId == id)
                query->database.clear();
            if (auto *data = dynamic_cast<DataPane *>(tabs_->widget(i));
                data && data->profileId == id)
                data->preventEditingAfterConnectionChange();
            if (auto *table = dynamic_cast<TablePane *>(tabs_->widget(i));
                table && table->profileId == id)
                table->invalidateConnection();
            for (auto *source : sourceEditors(tabs_->widget(i)))
                if (source->profileId == id) {
                    source->needsReload = true;
                    source->loaded = false;
                    source->setBusy(false);
                    source->message->setText("连接配置已修改，请重新读取对象定义。");
                }
        }
    }
    if (auto *pc = ProjectScopeController::findOn(this)) pc->populateConnectionCombo(connection_, id, true, false);
    else if (edited) connection_->setItemText(connection_->findData(id), name);
    else { connection_->addItem(name, id); connection_->setCurrentIndex(connection_->count() - 1); }
    syncConnections();
    lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
    navigation_->rebuild();
    navigation_->selectItem(navigation_->connectionItem(id), true);
}

bool MainWindow::saveTableSettings(const QJsonObject &settings) {
    if (!tableSettingsWritable_) {
        quesail::ui::MessageDialog::warning(
            this, "设置未保存",
            "原表视图设置文件无法读取；请先修复该文件，程序未覆盖它。");
        return false;
    }
    auto bytes = QJsonDocument(settings).toJson();
    if (bytes.size() > 4 * 1024 * 1024) {
        quesail::ui::MessageDialog::warning(this, "设置未保存", "表视图设置超过上限");
        return false;
    }
    try {
        quesail::LocalStore db(quesail::localStorePath(dataDirectory_));
        db.putDocument("table-views", bytes);
        return true;
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "设置未保存", QString::fromUtf8(e.what()));
        return false;
    }
}
void MainWindow::saveTableView(QTreeWidgetItem *item) {
    if (!item)
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    const auto node =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    auto *pane = dynamic_cast<DataPane *>(tabs_->currentWidget());
    if (!pane || !pane->isLoaded() || !pane->matchesTable(id, node)) {
        quesail::ui::MessageDialog::information(this, "保存配置",
                                 "请先打开该表的数据页并应用筛选 / 排序。");
        return;
    }
    bool ok = false;
    auto name = QInputDialog::getText(this, "保存表视图配置", "配置名称",
                                      QLineEdit::Normal, {}, &ok)
                    .trimmed();
    if (!ok || name.isEmpty())
        return;
    auto key = NavigationPane::tableSettingsKey(id, node);
    auto before = tableSettings_;
    auto settings = tableSettings_[key].toObject();
    auto all = settings["profiles"].toObject();
    auto views = all[node.object].toArray();
    for (auto view : views)
        if (view.toObject()["name"].toString() == name) {
            quesail::ui::MessageDialog::information(this, "名称重复", "请使用新的配置名称。");
            return;
        }
    auto view = pane->viewSettings();
    view["name"] = name;
    views << view;
    all[node.object] = views;
    settings["profiles"] = all;
    tableSettings_[key] = settings;
    if (!saveTableSettings(tableSettings_))
        tableSettings_ = before;
}
void MainWindow::openTableView(QTreeWidgetItem *item, const QJsonObject &view) {
    if (!item || service_.busy())
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    const auto n =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    for (auto p : profiles_)
        if (p.id == id) {
            createDataPane(p, n)->openSavedView(view);
            return;
        }
}

void MainWindow::removeConnection() {
    if (service_.busy()) {
        status_->setText("请先停止查询");
        return;
    }
    auto *item = navigation_->currentItem();
    if (!item || NavigationPane::isConnectionGroup(item) ||
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    if (id.isEmpty())
        return;
    if (hasConnectionDrafts(id)) {
        quesail::ui::MessageDialog::information(this, "删除连接",
                                 "请先处理此连接下的未提交事务和编辑草稿。");
        return;
    }
    int tabCount = 0;
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
            pane && pane->profileId == id)
            ++tabCount;
    if (quesail::ui::MessageDialog::question(
            this, "删除连接",
            quesail::trText(QString(
                "删除连接“%"
                "1”？\n仅删除本地配置，数据库文件与数据不受影响。\n将关闭此连"
                "接的 %2 个标签；未提交的 SQL 事务会回滚。"))
                .arg(item->text(0))
                .arg(tabCount),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    try {
        eraseConnection(id);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "无法保存", QString::fromUtf8(e.what()));
    }
}

void MainWindow::eraseConnection(const QString &id) {
    auto updated = profiles_;
    updated.erase(std::remove_if(updated.begin(), updated.end(), [&](const auto &p) { return p.id == id; }),
                  updated.end());
    store_.save(updated);
    navigation_->setSshConnected(id, false);
    quesail::sharedSshSessionPool().invalidateProfile(id);
    for (auto *pane : sshPanes())
        if (pane->usesProfile(id)) pane->disconnectSession();
    metadata_->removeProfile(id);
    querySessions_->disconnectProfile(id);
    if (auto *item = navigation_->connectionItem(id)) navigation_->clearConnectionCatalog(item);
    profiles_ = updated;
    if (const auto index = connection_->findData(id); index >= 0) connection_->removeItem(index);
    for (int i = tabs_->count() - 1; i >= 0; --i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
            pane && pane->profileId == id) {
            tabs_->removeTab(i);
            pane->deleteLater();
        }
    syncConnections();
    navigation_->rebuild();
    if (tabs_->count() == 0)
        newQuery();
    status_->setText("连接已删除，数据库数据未改变。");
}

void MainWindow::applyEditorSettings() {
    quesail::setLiveTemplatesStoragePath(QDir(dataDirectory_).filePath(QStringLiteral("live_templates.json")));
    const auto kc = preferences_.formatting.keywordCase;
    quesail::setLiveTemplateKeywordCase(
        kc == quesail::sql::compiler::KeywordCase::Lower ? quesail::LiveTemplateKeywordCase::Lower
        : kc == quesail::sql::compiler::KeywordCase::Upper ? quesail::LiveTemplateKeywordCase::Upper
        : quesail::LiveTemplateKeywordCase::Preserve);
    setSqlTextAppearance(*this, preferences_.editorFontFamily,
        preferences_.editorFontSize, preferences_.editorIndentWidth);
    for (auto *editor : findChildren<SqlEditor *>()) {
        editor->setQuerySafetyPolicy(preferences_.querySafety);
        editor->setHoverDdlPreviewEnabled(preferences_.hoverDdlPreview);
        editor->setEmacsKeybindingsEnabled(keymapProfile_.preset == quesail::KeymapPreset::Emacs);
        editor->applyPreferences(preferences_);
    }
    applyDatabaseConsoleSettings();
    querySessions_->refreshLiveSafety();
}
void MainWindow::showSettings(int category, const QString &mcpConnection, const QString &mcpDatabase) {
    if (!mcpRuntime_) mcpRuntime_ = new AgentMcpRuntime(dataDirectory_, this);
    auto *pane = currentPane();
    auto *source = activeSourceEditor(tabs_->currentWidget());
    auto *workspace = dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
    auto p =
        std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) {
            return workspace && p.id == workspace->profileId;
        });
    const auto dialect =
        quesail::compilerDialectFor(p == profiles_.end() ? quesail::DatabaseKind::SQLite : p->driver)
            .value_or(quesail::sql::compiler::Dialect::SQLite);
    const QPointer<SqlEditor> editor = source ? source->editor : pane ? pane->editor : nullptr;
    std::function<QString()> sample;
    if (editor && !editor->largeDocument() && !editor->document()->isEmpty())
        sample = [editor] { return editor ? editor->toPlainText().left(12000) : QString{}; };
    if (!settingsEditor_)
        settingsEditor_ = std::make_unique<ApplicationSettingsEditor>(this, quesail::localStorePath(dataDirectory_),
                                                                       preferences_, &aiSessionSecrets_, mcpRuntime_);
    auto applySavedPreferences = [this](const ApplicationSettings &nextSettings) {
        const ApplicationSettings prev = preferences_;
        const auto showedSystemObjects = prev.objectNavigation.showSystemObjects;
        preferences_ = nextSettings;
        const bool themeChanged =
            quesail::normalizeThemeSetting(prev.themeMode) != quesail::normalizeThemeSetting(preferences_.themeMode);
        const bool uiFontChanged =
            prev.uiFontFamily.trimmed() != preferences_.uiFontFamily.trimmed() ||
            prev.uiFontSize != preferences_.uiFontSize;
        const bool langChanged =
            quesail::uiLanguageFromKey(prev.uiLanguage) != quesail::uiLanguageFromKey(preferences_.uiLanguage);
        if (themeChanged) {
            if (uiFontChanged)
                quesail::ui::setActiveUiFont(preferences_.uiFontFamily, preferences_.uiFontSize);
            applyActiveTheme(preferences_.themeMode, false);
        } else if (uiFontChanged) {
            applyActiveUiFont(preferences_.uiFontFamily, preferences_.uiFontSize);
        }
        if (langChanged)
            applyActiveLanguage(quesail::uiLanguageFromKey(preferences_.uiLanguage), false);
        setProperty("quesailMinimalQuoting", preferences_.minimalSqlIdentifierQuoting);
        tabs_->applyPreferences(preferences_.workspaceTabs);
        navigation_->setObjectNavigationSettings(preferences_.objectNavigation);
        navigation_->setCatalogObjectLimit(preferences_.objectNavigation.catalogObjectLimit);
        const bool gridChanged =
            prev.queryRowLimit != preferences_.queryRowLimit ||
            prev.queryStatementLimit != preferences_.queryStatementLimit ||
            prev.sqlFileStatementLimit != preferences_.sqlFileStatementLimit ||
            prev.defaultTablePkSortDescending != preferences_.defaultTablePkSortDescending ||
            prev.showGridColumnComments != preferences_.showGridColumnComments ||
            prev.gridTypeColorCoding != preferences_.gridTypeColorCoding ||
            prev.freezeTransposedFieldColumns != preferences_.freezeTransposedFieldColumns ||
            prev.allowExplicitColumnQueryEditing != preferences_.allowExplicitColumnQueryEditing ||
            prev.queryContinueOnError != preferences_.queryContinueOnError ||
            prev.maxGridColumnWidth != preferences_.maxGridColumnWidth ||
            prev.gridFontPreset != preferences_.gridFontPreset || prev.gridFontFamily != preferences_.gridFontFamily || prev.gridFontSize != preferences_.gridFontSize || prev.gridTabularNumbers != preferences_.gridTabularNumbers || prev.gridNumericAlign != preferences_.gridNumericAlign || prev.gridRowDensity != preferences_.gridRowDensity || prev.gridHighlightMatchingValues != preferences_.gridHighlightMatchingValues || prev.gridShowInvisibleChars != preferences_.gridShowInvisibleChars ||
            prev.resultsBeside != preferences_.resultsBeside ||
            prev.minimalSqlIdentifierQuoting != preferences_.minimalSqlIdentifierQuoting;
        if (gridChanged) {
            quesail::ui::ResultGridAppearanceBus::instance().setFromSettings(quesail::ui::extractGridAppearance(preferences_));
            for (int i = 0; i < tabs_->count(); ++i) {
                if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i))) applyGridPreferences(query);
                else if (auto *data = dynamic_cast<DataPane *>(tabs_->widget(i))) applyGridPreferences(data);
            }
        }
        if (showedSystemObjects != preferences_.objectNavigation.showSystemObjects) {
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i)))
                    configureQueryContext(query, true);
            refreshObjectsPanes();
        }
        connectionController_->setSshDefaults(preferences_.sshDefaults);
        quesail::ui::syncMainWindowAppLock(this);
        if (prev.productionWatermark != preferences_.productionWatermark)
            applyProductionWatermarkSettings(preferences_.productionWatermark);
        if (prev.sshCursorStyle != preferences_.sshCursorStyle || prev.sshCursorBlink != preferences_.sshCursorBlink) {
            for (auto *ssh : sshPanes())
                ssh->setCursorAppearance(preferences_.sshCursorStyle, preferences_.sshCursorBlink);
        }
        if (prev.exportDirectory != preferences_.exportDirectory)
            quesail::ui::setExportDirectory(*this, preferences_.exportDirectory);
        if (prev.debugLogEnabled != preferences_.debugLogEnabled) {
            quesail::setLogLevel(preferences_.debugLogEnabled ? quesail::LogLevel::Debug : quesail::LogLevel::Info);
            quesail::logMessage(quesail::LogLevel::Info, QStringLiteral("app"),
                                preferences_.debugLogEnabled
                                    ? QStringLiteral("Debug logging enabled by user preference.")
                                    : QStringLiteral("Debug logging disabled by user preference."));
        }
        {
            const QString piiPath = QDir(dataDirectory_).filePath(QStringLiteral("pii-masking.json"));
            quesail::PiiMaskingConfig loadedPii;
            if (QFile::exists(piiPath) && quesail::loadPiiMaskingConfig(piiPath, loadedPii))
                *piiMaskingConfig_ = loadedPii;
            else
                *piiMaskingConfig_ = quesail::defaultPiiMaskingConfig();
        }
        const bool safetyChanged =
            prev.querySafety.enabled != preferences_.querySafety.enabled ||
            prev.querySafety.confirm != preferences_.querySafety.confirm ||
            prev.querySafety.warnings != preferences_.querySafety.warnings ||
            prev.querySafety.previewBeforeRun != preferences_.querySafety.previewBeforeRun ||
            prev.querySafety.previewWhileEditing != preferences_.querySafety.previewWhileEditing ||
            prev.querySafety.confirmUnmeasured != preferences_.querySafety.confirmUnmeasured ||
            prev.querySafety.rowThreshold != preferences_.querySafety.rowThreshold ||
            prev.querySafety.percentThreshold != preferences_.querySafety.percentThreshold ||
            prev.querySafety.timeoutMs != preferences_.querySafety.timeoutMs ||
            prev.querySafety.ddlGuard != preferences_.querySafety.ddlGuard;
        const bool consoleChanged =
            prev.databaseConsole.inputFontSize != preferences_.databaseConsole.inputFontSize ||
            prev.databaseConsole.outputFontSize != preferences_.databaseConsole.outputFontSize ||
            prev.databaseConsole.inputLines != preferences_.databaseConsole.inputLines ||
            prev.databaseConsole.resultRows != preferences_.databaseConsole.resultRows ||
            prev.databaseConsole.retainedLines != preferences_.databaseConsole.retainedLines;
        const bool editorChanged =
            safetyChanged || consoleChanged ||
            prev.editorFontFamily != preferences_.editorFontFamily ||
            prev.editorFontSize != preferences_.editorFontSize ||
            prev.editorIndentWidth != preferences_.editorIndentWidth ||
            prev.editorWordWrap != preferences_.editorWordWrap ||
            prev.showIndentGuides != preferences_.showIndentGuides ||
            prev.highlightCurrentStatement != preferences_.highlightCurrentStatement ||
            prev.statementFrameStyle != preferences_.statementFrameStyle ||
            prev.statementFrameRiskHighlight != preferences_.statementFrameRiskHighlight ||
            prev.editorCompletion != preferences_.editorCompletion ||
            prev.completionAcceptOnEnter != preferences_.completionAcceptOnEnter ||
            prev.uppercaseKeywordsOnSpace != preferences_.uppercaseKeywordsOnSpace ||
            prev.smartFullwidthPunctuation != preferences_.smartFullwidthPunctuation ||
            prev.autoCloseBracketsAndQuotes != preferences_.autoCloseBracketsAndQuotes ||
            prev.completionQualifyWithAlias != preferences_.completionQualifyWithAlias ||
            prev.completionAutoTableAlias != preferences_.completionAutoTableAlias || prev.completionTableAliasStyle != preferences_.completionTableAliasStyle || prev.completionTableAliasUseAs != preferences_.completionTableAliasUseAs || prev.capitalizeGeneratedTableAliases != preferences_.capitalizeGeneratedTableAliases ||
            prev.completionSequenceNames != preferences_.completionSequenceNames ||
            prev.completionPrefixOnly != preferences_.completionPrefixOnly ||
            prev.completionMinPrefix != preferences_.completionMinPrefix ||
            prev.completionTriggerDelayMs != preferences_.completionTriggerDelayMs ||
            !qFuzzyCompare(prev.editorLineSpacing, preferences_.editorLineSpacing) ||
            prev.hoverDdlPreview != preferences_.hoverDdlPreview ||
            prev.sqlStaticLintEnabled != preferences_.sqlStaticLintEnabled ||
            prev.sqlInlayHintsEnabled != preferences_.sqlInlayHintsEnabled ||
            prev.sqlLintDisabledRules != preferences_.sqlLintDisabledRules ||
            prev.sqlLintRuleConfigJson != preferences_.sqlLintRuleConfigJson ||
            prev.formatting.keywordCase != preferences_.formatting.keywordCase;
        if (editorChanged)
            applyEditorSettings();
        if (prev.damengVarcharUnit != preferences_.damengVarcharUnit) {
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto *tbl = dynamic_cast<TablePane *>(tabs_->widget(i)))
                    tbl->setDamengVarcharUnit(preferences_.damengVarcharUnit);
        }
        if (prev.autoMetadata != preferences_.autoMetadata)
            metadata_->setAutoRefreshEnabled(preferences_.autoMetadata);
        service_.setIdleSessionTimeoutMinutes(preferences_.idleSessionTimeoutMinutes);
        if (aiAssistant_)
            aiAssistant_->reloadModelSettings();
        status_->setText(quesail::trText(QStringLiteral("设置已保存。")));
    };
    settingsEditor_->setLiveAppearancePreviewCallback(
        [this](const QString &themeMode, const QString &uiLang,
               const QString &uiFontFamily, int uiFontSize) {
            if (preferences_.themeMode != themeMode)
                applyActiveTheme(themeMode, false);
            if (preferences_.uiFontFamily != uiFontFamily || preferences_.uiFontSize != uiFontSize)
                applyActiveUiFont(uiFontFamily, uiFontSize);
            const auto nextLang = quesail::uiLanguageFromKey(uiLang);
            if (quesail::currentUiLanguage() != nextLang)
                applyActiveLanguage(nextLang, false);
        });
    settingsEditor_->setApplySettingsCallback(applySavedPreferences);
    const bool preferencesSaved = settingsEditor_->open(dialect, std::move(sample), category,
        profiles_, mcpConnection, mcpDatabase);
    if (aiAssistant_)
        aiAssistant_->reloadModelSettings();
    Q_UNUSED(preferencesSaved);
}

bool MainWindow::saveWorkspace() {
    try {
        store_.saveWorkspace({profiles_, navigation_->connectionGroups()});
        lastConnectionsDigest_ = connectionsDigest(dataDirectory_);
        return true;
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "无法保存", QString::fromUtf8(e.what()));
        return false;
    }
}
void MainWindow::closeDatabase(QTreeWidgetItem *item) {
    if (!item || service_.busy())
        return;
    auto n = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    if (n.kind != "database" && n.kind != "schema")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    auto actualDatabase = n.database;
    for (const auto &profile : profiles_)
        if (profile.id == id && profile.driver == quesail::DatabaseKind::SQLite)
            actualDatabase = profile.database;
    if (n.kind == "database" && querySessions_->hasActiveTransaction(id, &actualDatabase) &&
        quesail::ui::MessageDialog::question(
            this, "关闭数据库",
            "该数据库的查询标签仍有未提交事务，关闭后将回滚。继续？",
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    navigation_->clearNamespace(item);
    if (n.kind == "database")
        querySessions_->disconnectDatabase(id, actualDatabase);
    status_->setText(n.kind == "schema"
                         ? "Schema 已收起"
                         : "数据库已关闭；该数据库会话中未提交事务会回滚");
}

void MainWindow::scheduleUpdateCheck() {
    if (!preferences_.automaticUpdateCheck)
        return;
    if (updatesController_) {
        updatesController_->scheduleStartupCheck();
        return;
    }
    QTimer::singleShot(5000, this, [this] {
        if (preferences_.automaticUpdateCheck && isVisible())
            applicationHelp_->checkForUpdates(false);
    });
}

void MainWindow::closeEvent(QCloseEvent *event) {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (returnFromDriverManager(dynamic_cast<WorkspacePane*>(tabs_->widget(i)))) {
            status_->setText("请先保存或取消当前连接设置");
            event->ignore();
            return;
        }
    }
    if (tasks_->activeCount()) {
        status_->setText("请等待后台任务完成，或在任务列表中取消后再退出");
        taskCenter_->show();
        event->ignore();
        return;
    }
    if (workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty()) {
        status_->setText("正在关闭标签，请稍候再退出");
        event->ignore();
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = qobject_cast<QueryPane *>(tabs_->widget(i)); pane && pane->savingScript()) {
            status_->setText("请等待 SQL 文件保存完成再退出");
            event->ignore();
            return;
        }
    if (service_.busy()) {
        status_->setText("请等待当前数据库请求完成或停止后再退出");
        event->ignore();
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<ErPane *>(tabs_->widget(i));
            pane && pane->busy()) {
            tabs_->setCurrentWidget(pane);
            status_->setText("请等待 ER 工作区操作完成，或停止后再退出");
            event->ignore();
            return;
        }
    for(int i=0;i<tabs_->count();++i)if(auto* source=qobject_cast<SourcePane*>(tabs_->widget(i));source && source->debugging()){
        source->debugger->stop();tabs_->setCurrentWidget(source);
        status_->setText("正在停止数据库调试并释放目标会话；完成后可退出，查询草稿会保留");event->ignore();return;
    }
    bool activeTransaction = querySessions_->hasActiveTransaction();
    for (int i = 0; i < tabs_->count(); ++i)
        activeTransaction |= databaseConsoleHasTransaction(tabs_->widget(i));
    if (activeTransaction &&
        quesail::ui::MessageDialog::question(
            this, "未提交事务",
            "退出会关闭查询会话，未提交事务将回滚。仍要退出？",
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes) {
        event->ignore();
        return;
    }
    bool dirty = false;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
            pane && pane->dirty())
            dirty = true;
        if (auto *query = qobject_cast<QueryPane *>(tabs_->widget(i))) {
            query->finishResultCellEditing();
            dirty |= query->hasResultEdits();
        }
    }
    if (dirty &&
        quesail::ui::MessageDialog::question(this, "未提交数据",
                              "数据页或查询结果中仍有未提交修改。丢弃这些修改并退出？",
                              QMessageBox::Discard | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Discard) {
        event->ignore();
        return;
    }
    bool dropUnsavedSqlDrafts = false;
    const QString exitSqlPolicy = normalizeUnsavedSqlOnExit(preferences_.unsavedSqlOnExit);
    QVector<QueryPane *> dirtySqlPanes;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *query = qobject_cast<QueryPane *>(tabs_->widget(i));
            query && query->kind == quesail::WorkspaceTabKind::Query && query->dirty())
            dirtySqlPanes.append(query);
    }
    if (!dirtySqlPanes.isEmpty()) {
        if (exitSqlPolicy == QLatin1String("discard")) {
            dropUnsavedSqlDrafts = true;
        } else if (exitSqlPolicy == QLatin1String("ask")) {
            const auto choice = quesail::ui::MessageDialog::question(
                this, "未保存的 SQL",
                quesail::trText(QStringLiteral("仍有 %1 个 SQL 标签页存在未保存修改。退出前是否保存？"))
                    .arg(int(dirtySqlPanes.size())),
                QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel,
                QMessageBox::Cancel);
            if (choice == QMessageBox::Cancel) { event->ignore(); return; }
            if (choice == QMessageBox::Save) {
                for (QueryPane *query : dirtySqlPanes) {
                    tabs_->setCurrentWidget(query);
                    if (!query->saveSqlFile()) { event->ignore(); return; }
                }
            } else {
                dropUnsavedSqlDrafts = true;
            }
        }
    }
    if (!dirty && !activeTransaction && preferences_.confirmBeforeExit &&
        (exitSqlPolicy != QLatin1String("ask") || dirtySqlPanes.isEmpty()) &&
        quesail::ui::MessageDialog::question(this, "确认退出",
                              "确定要退出 Quesail？当前工作区和标签会话将被保留。",
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes) {
        event->ignore();
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *diagram = dynamic_cast<ErPane *>(tabs_->widget(i)))
            try {
                diagram->persistDraft();
            } catch (const std::exception &e) {
                showError("ER 草稿保存失败", QString::fromUtf8(e.what()));
                event->ignore();
                return;
            }
    if (primaryInstance_) {
        try {
            workspaceCloseFlow_ = true;
            const auto resetCloseFlow = qScopeGuard([this] { workspaceCloseFlow_ = false; });
            WorkspaceSessionStore(dataDirectory_).save(*this, *tabs_, !navigation_->isHidden(), runningInstanceCount() <= 1, navigation_->captureNavigationState(), dropUnsavedSqlDrafts, ProjectScopeController::activeProjectIdFor(this));
        } catch (const std::exception &e) {
            status_->setText(quesail::trText(QStringLiteral("查询标签保存失败：%1")).arg(QString::fromUtf8(e.what())));
            event->ignore();
            return;
        }
    }
    quesail::ui::handleMainWindowAppLockShutdown(this);
    flushWorkspaceWrites();
    event->accept();
}
void MainWindow::presentTaskCenterPane(WorkspacePane *pane) {
    if (!pane || !tabs_)
        return;
    int idx = tabs_->indexOf(pane);
    if (idx < 0)
        idx = addTranslatedWorkspaceTab(pane, QStringLiteral("后台任务"),
                                        quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Tasks, false));
    if (idx >= 0)
        tabs_->setCurrentIndex(idx);
}

bool MainWindow::restoreSessionEntry(QJsonObject q) {
    const int previousCount = tabs_->count();
    const auto restoreTabPreferences = qScopeGuard([this, previousCount, &q] {
        if (tabs_->count() > previousCount) {
            if (const QString customTitle = q["customTitle"].toString().trimmed();
                !customTitle.isEmpty()) {
                tabs_->setCustomTabTitle(previousCount, customTitle);
            }
            tabs_->restoreTabState(previousCount, q["tabPinned"].toBool(),
                                   q["tabLastUsed"].toString().toULongLong());
        }
    });
    auto id = q["profileId"].toString();
    auto kind = normalizeRestoredSessionKind(q);
    if (!isRestorableSessionKind(kind)) return false;
    if (quesail::isRetiredDemoConnection(id) &&
        (kind == "query" || kind == "preview" || kind == "definition")) {
        id.clear();
        kind = "query";
        q.remove("database");
        q.remove("schema");
    }
    const bool unboundQuery = kind == "query" && id.isEmpty();
    if (!isConnectionIndependentSessionKind(kind) && !unboundQuery &&
        std::none_of(profiles_.begin(), profiles_.end(),
                     [&](auto &p) { return p.id == id; }))
        return false;
    if (kind == "redisBrowser") {
        if (auto *pane = openRedisBrowser(id, q["database"].toString(), false)) pane->restoreView(q);
    } else if (kind == "redisConsole") {
        if (!openRedisConsole(id, q["database"].toString(), q["commandDraft"].toString())) return false;
    } else if (kind == "searchWorkbench") {
        if (auto *pane = openSearchWorkbench(id)) pane->restoreView(q);
        else return false;
    } else if (kind == "mongoWorkbench") {
        if (auto *pane = openMongoWorkbench(id)) pane->restoreView(q);
        else return false;
    } else if (kind == "mqWorkbench") {
        if (auto *pane = openMqWorkbench(id)) pane->restoreView(q);
        else return false;
    } else if (kind == "graphWorkbench") {
        if (auto *pane = openGraphWorkbench(id)) pane->restoreView(q);
        else return false;
    } else if (kind == "olapTsWorkbench") {
        if (auto *pane = openOlapTsWorkbench(id)) pane->restoreView(q);
        else return false;
    } else if (kind == "kvBrowser") {
        if (!openKvBrowser(id, q["prefix"].toString())) return false;
    } else if (kind == "ssh") {
        const auto parseViewMode = [](const QJsonObject &obj) {
            const QString mode = obj["viewMode"].toString();
            if (mode == QLatin1String("sftp")) return SshViewMode::SftpOnly;
            if (mode == QLatin1String("all")) return SshViewMode::LegacyAll;
            return SshViewMode::TerminalOnly;
        };
        auto *pane = createSshPane(id, false, false, parseViewMode(q));
        if (!pane) return false;
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                          [&](const auto &p) { return p.id == id; });
        addWorkspaceTab(pane, pane->tabTitle(profile->name));
        const auto orientation = q["orientation"].toInt() == Qt::Vertical ? Qt::Vertical : Qt::Horizontal;
        const auto children = q["children"].toArray();
        for (int index = 0; index < qMin(3, int(children.size())); ++index) {
            const auto state = children.at(index).toObject();
            if (auto *child = createSshPane(state["profileId"].toString(), true, false, parseViewMode(state))) {
                pane->addSplit(child, orientation);
                child->restoreView(state);
            }
        }
        pane->restoreView(q);
    } else if (kind == "erModel") {
        createErPane()->restore(q);
    } else if (kind == "querySnippet") {
        snippets_->restorePane(q);
        return tabs_->count() > previousCount;
    } else if (kind == "driverManager") {
        openDriverManager(quesail::DatabaseKind::Unknown, {}, q["section"].toInt(-1));
    } else if (kind == "taskCenter") {
        if (taskCenter_)
            taskCenter_->show();
    } else if (kind == "queryLibrary") {
        openQueryLibrary(id, q["database"].toString(),
                         q["schema"].toString(), q["group"].toString());
    } else if (kind == "databaseSearch" || kind == "databaseConsole") {
        quesail::CatalogNode scope;
        scope.database = q["database"].toString();
        scope.schema = q["schema"].toString();
        scope.kind = scope.schema.isEmpty() ? "database" : "schema";
        if (kind == "databaseSearch")
            openDatabaseSearch(id, scope, q);
        else
            openDatabaseConsole(id, scope);
    } else if (kind == "serverAccounts") {
        if (auto *pane = openServerAccounts(id, q["database"].toString(), false))
            pane->restoreState(q);
    } else if (kind == "mysqlAccounts") {
        if (auto *pane = openMySqlAccounts(id, false))
            pane->restoreState(q);
    } else if (restoreEventWorkspace(q)) {
        return tabs_->count() > previousCount;
    } else if (restoreObjectDesignWorkspace(q)) {
        return tabs_->count() > previousCount;
    } else if (kind == "objects") {
        auto p = *std::find_if(profiles_.begin(), profiles_.end(),
                               [&](const auto &p) { return p.id == id; });
        quesail::CatalogNode folder;
        folder.kind = q["folderKind"].toString();
        folder.name = q["folderName"].toString();
        folder.database = q["database"].toString();
        folder.schema = q["schema"].toString();
        folder.key = q["key"].toString();
        auto *restoredObjects = createObjectsPane(p, folder);
        tabs_->setCurrentWidget(restoredObjects);
    } else if (kind == "data") {
        auto p = *std::find_if(profiles_.begin(), profiles_.end(),
                               [&](auto p) { return p.id == id; });
        quesail::CatalogNode n;
        n.kind = q["nodeKind"].toString("table");
        n.object = n.name = q["object"].toString();
        n.database = q["database"].toString();
        n.schema = q["schema"].toString();
        createDataPane(p, n)->restoreState(q);
    } else if (kind == "source" || kind == "packageSplit") {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &p) { return p.id == id; });
        restoreSourceTab(*profile, q);
    } else if (kind == "tableDdl") {
        const auto p = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &entry) { return entry.id == id; });
        if (p == profiles_.cend()) return false;
        quesail::CatalogNode n;
        const QString nodeKind = q["nodeKind"].toString();
        n.kind = nodeKind.isEmpty() ? QStringLiteral("table") : nodeKind;
        n.name = n.object = q["object"].toString();
        n.database = q["database"].toString();
        n.schema = q["schema"].toString();
        n.key = q["key"].toString();
        const QString tbl = q["table"].toString();
        if (!tbl.isEmpty())
            n.tableProperties.insert(QStringLiteral("table"), tbl);
        createTableDdlPane(*p, n);
    } else if (kind == "createTable" || kind == "alterTable") {
        auto p = *std::find_if(profiles_.begin(), profiles_.end(), [&](auto p) { return p.id == id; });
        quesail::CatalogNode n;
        n.kind = "table"; n.name = n.object = q["object"].toString();
        n.database = q["database"].toString(); n.schema = q["schema"].toString();
        createTablePane(p, n, kind == "alterTable")->restoreState(q);
    } else if (kind == "dataGenerator") {
        if (auto *pane = openDataGenerator({}, {}, false)) pane->restoreView(q);
        else return false;
    } else if (kind == "biDashboard") {
        openBiDashboard();
        if (auto *pane = qobject_cast<BiDashboardPane *>(tabs_->currentWidget()))
            if (const QString dashId = q["dashboardId"].toString(); !dashId.isEmpty()) pane->reloadFromDiskAndSelect(dashId);
    } else if (kind == "query" || kind == "preview" || kind == "definition") {
        QString sql = q["sql"].toString();
        if (kind == "definition") {
            const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                            [&](const auto &entry) { return entry.id == id; });
            if (found != profiles_.cend() && found->driver == quesail::DatabaseKind::Dameng)
                sql = quesail::upgradeLegacyDamengTypeDefinitionSql(sql);
        }
        if (kind == "query" && !q["externalSql"].toBool() && q["file"].toObject()["path"].toString().isEmpty() &&
            !sql.contains('\n') && openRedisConsole(id, q["database"].toString(), sql))
            return tabs_->count() > previousCount;
        newQuery(sql, id, q["database"].toString(),
                 kind == "preview" ? quesail::WorkspaceTabKind::Preview
                 : kind == "definition" ? quesail::WorkspaceTabKind::Definition : quesail::WorkspaceTabKind::Query,
                 q["schema"].toString(), true, false);
        auto *pane = currentPane();
        if (sql.isEmpty()) pane->editor->clear();
        if (q["externalSql"].toBool())
            pane->restoreLargeScript(q, WorkspaceSessionStore(dataDirectory_).sqlDraftPath(q["draft"].toString()));
        else pane->restoreScriptState(q);
        pane->setResultsLayout(q["resultLayout"].toString() == "beside");
        pane->setEditorFocus(q["editorFocus"].toBool());
        pane->restoreOutlineState(q);
        const auto limit = pane->limit->findData(q["rowLimit"].toInt(1000));
        pane->limit->setCurrentIndex(limit < 0 ? 0 : limit);
        { QSignalBlocker blocker(pane->autoCommit); pane->autoCommit->setChecked(q["autoCommit"].toBool(true)); }
        pane->setContinueOnError(q["continueOnError"].toBool(preferences_.queryContinueOnError));
    } else {
        return false;
    }
    if (tabs_->count() > previousCount) {
        if (const QString savedTitle = q["title"].toString(); !savedTitle.isEmpty())
            tabs_->setTabText(previousCount, savedTitle);
        return true;
    }
    return false;
}

WorkspacePane *MainWindow::materializeLazyTab(int index) {
    if (index < 0 || index >= tabs_->count())
        return nullptr;
    auto *placeholder = dynamic_cast<LazyWorkspacePane *>(tabs_->widget(index));
    if (!placeholder)
        return dynamic_cast<WorkspacePane *>(tabs_->widget(index));

    const QJsonObject q = placeholder->sessionEntry();
    const QString tabTitle = tabs_->tabText(index);
    const QString customTitle = tabs_->customTabTitle(index);
    const bool pinned = tabs_->isPinned(index);
    const qulonglong lastUsed = tabs_->lastUsed(index);
    const QColor accent = tabs_->tabAccentColor(index);
    const bool wasCurrent = (index == tabs_->currentIndex());

    QSet<QWidget *> beforeWidgets;
    for (int i = 0; i < tabs_->count(); ++i)
        beforeWidgets.insert(tabs_->widget(i));

    QWidget *created = nullptr;
    {
        tabs_->setRestoring(true);
        const auto resetRestoring = qScopeGuard([this] { tabs_->setRestoring(false); });
        QSignalBlocker blockTabs(tabs_);
        restoreSessionEntry(q);
        for (int i = 0; i < tabs_->count(); ++i) {
            if (QWidget *w = tabs_->widget(i); !beforeWidgets.contains(w)) {
                created = w;
                break;
            }
        }
        const int placeholderIdx = tabs_->indexOf(placeholder);
        if (placeholderIdx >= 0)
            tabs_->removeTab(placeholderIdx);
        placeholder->deleteLater();
        if (created) {
            const int createdIdx = tabs_->indexOf(created);
            const int targetIdx = std::clamp(index, 0, tabs_->count() - 1);
            if (createdIdx >= 0 && createdIdx != targetIdx)
                tabs_->tabBar()->moveTab(createdIdx, targetIdx);
            const int finalIdx = tabs_->indexOf(created);
            if (finalIdx >= 0) {
                if (!tabTitle.isEmpty())
                    tabs_->setTabText(finalIdx, tabTitle);
                if (!customTitle.isEmpty())
                    tabs_->setCustomTabTitle(finalIdx, customTitle);
                tabs_->restoreTabState(finalIdx, pinned, lastUsed);
                if (accent.isValid())
                    tabs_->setTabAccentColor(finalIdx, accent);
                if (wasCurrent)
                    tabs_->setCurrentIndex(finalIdx);
            }
        }
    }
    if (wasCurrent && created)
        emit tabs_->currentChanged(tabs_->currentIndex());
    return dynamic_cast<WorkspacePane *>(created);
}

void MainWindow::restoreSession() {
    navigation_->setSilentCredentialLoader([this](quesail::ConnectionProfile &profile) {
        return connectionController_->prepareSilentCredentials(profile);
    });
    std::optional<WorkspaceSession> session;
    try {
        session = WorkspaceSessionStore(dataDirectory_).load(ProjectScopeController::activeProjectIdFor(this));
    } catch (const std::exception &e) {
        status_->setText(QString::fromUtf8(e.what()));
        return;
    }
    if (!session)
        return;
    const QString navMode = normalizeRestoreNavigationState(preferences_.restoreNavigationState);
    if (!session->navigationState.isEmpty() && navMode != QLatin1String("off"))
        navigation_->restoreNavigationState(session->navigationState, navMode);
    if (!preferences_.restoreWorkspace)
        return;
    if (!session->geometry.isEmpty())
        restoreGeometry(session->geometry);
    if (!session->splitterState.isEmpty())
        if (auto *splitter = findChild<QSplitter *>("workspaceSplitter"))
            splitter->restoreState(session->splitterState);
    if (auto *sidebar = findChild<QAction *>("menuConnectionResources"))
        sidebar->setChecked(session->sidebarVisible);
    if (!session->tabs)
        return;
    const auto &queries = *session->tabs;
    if (queries.isEmpty()) {
        restoredSession_ = true;
        return;
    }

    QVector<QJsonObject> validEntries;
    validEntries.reserve(queries.size());
    int targetActiveFiltered = 0;
    for (int rawIdx = 0; rawIdx < queries.size(); ++rawIdx) {
        auto q = queries.at(rawIdx).toObject();
        auto id = q["profileId"].toString();
        auto kind = normalizeRestoredSessionKind(q);
        if (!isRestorableSessionKind(kind)) continue;
        if (q["kind"].toString().isEmpty() && !kind.isEmpty()) q["kind"] = kind;
        if (quesail::isRetiredDemoConnection(id) &&
            (kind == "query" || kind == "preview" || kind == "definition")) {
            id.clear(); kind = "query";
            q["profileId"] = QString{}; q["kind"] = kind;
            q.remove("database"); q.remove("schema");
        }
        const bool unboundQuery = (kind == "query" && id.isEmpty());
        if (!isConnectionIndependentSessionKind(kind) && !unboundQuery &&
            std::none_of(profiles_.begin(), profiles_.end(),
                         [&](const auto &p) { return p.id == id; })) continue;
        if (rawIdx == session->activeTab)
            targetActiveFiltered = validEntries.size();
        validEntries.push_back(std::move(q));
    }
    if (validEntries.isEmpty())
        return;
    targetActiveFiltered = std::clamp(targetActiveFiltered, 0, int(validEntries.size()) - 1);

    tabs_->setRestoring(true);
    const auto restoreTabLayout = qScopeGuard([this] { tabs_->setRestoring(false); });
    const bool useLazyTabs = validEntries.size() > 1;
    int activeTabWidgetIndex = -1;
    for (int i = 0; i < validEntries.size(); ++i) {
        const auto &q = validEntries.at(i);
        if (!useLazyTabs || i == targetActiveFiltered) {
            const int before = tabs_->count();
            if (restoreSessionEntry(q) && i == targetActiveFiltered)
                activeTabWidgetIndex = before;
        } else {
            auto *lazy = new LazyWorkspacePane(q, tabs_);
            const QString title = q["title"].toString(QStringLiteral("查询"));
            const int idx = tabs_->insertWorkspace(lazy, QIcon(), title);
            if (const QString customTitle = q["customTitle"].toString().trimmed();
                !customTitle.isEmpty()) {
                tabs_->setCustomTabTitle(idx, customTitle);
            }
            tabs_->restoreTabState(idx, q["tabPinned"].toBool(),
                                   q["tabLastUsed"].toString().toULongLong());
        }
    }
    if (tabs_->count()) {
        const int idx = activeTabWidgetIndex >= 0
            ? std::clamp(activeTabWidgetIndex, 0, tabs_->count() - 1)
            : std::clamp(targetActiveFiltered, 0, tabs_->count() - 1);
        tabs_->setCurrentIndex(idx);
        if (useLazyTabs && !tabs_->property("_qLazyTabHook").toBool()) {
            tabs_->setProperty("_qLazyTabHook", true);
            connect(tabs_, &QTabWidget::currentChanged, this, [this](int changedIdx) {
                if (dynamic_cast<LazyWorkspacePane *>(tabs_->widget(changedIdx)))
                    materializeLazyTab(changedIdx);
            });
        }
        restoredSession_ = true;
    }
}

void MainWindow::openSqlFile() {
    auto paths = QFileDialog::getOpenFileNames(
        this, "打开 SQL 文件", quesail::ui::defaultOpenDirectory(this), "SQL 文件 (*.sql);;所有文件 (*)");
    if (paths.isEmpty())
        return;
    constexpr int kMaxMultiSqlFiles = 20;
    const bool truncated = paths.size() > kMaxMultiSqlFiles;
    if (truncated)
        paths = paths.mid(0, kMaxMultiSqlFiles);

    QString id = connection_->currentData().toString(), database, schema;
    if (auto *current = dynamic_cast<WorkspacePane *>(tabs_->currentWidget())) {
        id = current->profileId;
        database = current->database;
        if (auto *query = dynamic_cast<QueryPane *>(current))
            schema = query->schema;
    }
    const bool preferSaved = normalizeSavedSqlOpenTarget(preferences_.savedSqlOpenTarget) == QLatin1String("saved");
    for (const QString &path : paths) {
        if (path.isEmpty())
            continue;
        QString targetId = id, targetDb = database, targetSchema = schema;
        if (preferSaved) {
            if (const auto saved = lookupSavedSqlTarget(dataDirectory_, path)) {
                const bool exists = std::any_of(profiles_.cbegin(), profiles_.cend(),
                                                [&](const auto &p) { return p.id == saved->profileId; });
                if (exists) { targetId = saved->profileId; targetDb = saved->database; targetSchema = saved->schema; }
            }
        }
        newQuery({}, targetId, targetDb, quesail::WorkspaceTabKind::Query, targetSchema, true);
        if (auto *pane = currentPane())
            pane->openScriptFile(path);
    }
    if (truncated) {
        status_->setText(quesail::trText(QStringLiteral("一次最多打开 %1 个 SQL 文件，其余文件请分批打开"))
                             .arg(kMaxMultiSqlFiles));
    }
}
void MainWindow::saveCurrentDocument(bool saveAs) {
    if (auto *widget = tabs_->currentWidget();
        widget && widget->property("closingWorkspace").toBool())
        return;
    if (auto *pane = dynamic_cast<ErPane *>(tabs_->currentWidget())) {
        pane->saveFile(saveAs);
        return;
    }
    if (auto *pane = qobject_cast<QuerySnippetPane *>(tabs_->currentWidget())) {
        if (!saveAs) emit pane->saveRequested();
        return;
    }
    if (auto *pane = currentPane()) {
        pane->saveSqlFile(saveAs);
        return;
    }
    if (saveAs)
        return;
    if (auto *pane = dynamic_cast<TablePane *>(tabs_->currentWidget()))
        pane->requestSave();
    else if (auto *pane = activeSourceEditor(tabs_->currentWidget());
             pane && pane->save->isEnabled())
        saveSource(pane);
    else if (auto *designer = dynamic_cast<ObjectDesignPane *>(tabs_->currentWidget());
             designer && designer->canExecute())
        designer->requestExecute();
}

void MainWindow::launchNewInstance() {
    const QString appPath = QCoreApplication::applicationFilePath();
    if (!QProcess::startDetached(appPath, QStringList{"--data-dir", dataDirectory_})) {
        quesail::ui::MessageDialog::warning(
            this, "打开新实例失败",
            quesail::trText(QString("无法启动新的 Quesail 实例：%1")).arg(appPath));
        return;
    }
    status_->setText("已启动新的 Quesail 实例（共享工作区、元数据与 JRE 连接）");
}

int MainWindow::runningInstanceCount() const {
    const QDir dir(QDir(dataDirectory_).filePath("instances"));
    if (!dir.exists())
        return 1;
    int count = 0;
    const auto files = dir.entryInfoList(QStringList{"instance-*.lock"}, QDir::Files);
    for (const auto &info : files) {
        QLockFile probe(info.absoluteFilePath());
        probe.setStaleLockTime(0);
        if (probe.tryLock(0)) {
            probe.unlock();
        } else {
            ++count;
        }
    }
    return std::max(1, count);
}

WorkspaceMemorySnapshot MainWindow::collectWorkspaceMemorySnapshot() const {
    WorkspaceMemorySnapshot snapshot;
    snapshot.dataDirectory = dataDirectory_;
    snapshot.primaryInstance = primaryInstance_;
    snapshot.runningInstanceCount = runningInstanceCount();
    snapshot.openTabs = tabs_->count();
    snapshot.activeSessions = service_.sessionCount();
    snapshot.activeTasks = tasks_ ? tasks_->activeCount() : 0;
    for (const auto &p : profiles_)
        if (service_.isConnected(p.id))
            ++snapshot.openConnections;

    qint64 queryResultBytes = 0;
    int queryResultTabs = 0;
    qint64 dataGridBytes = 0;
    int dataGridRows = 0;
    qint64 editorBytes = 0;
    int editorCount = 0;

    for (int i = 0; i < tabs_->count(); ++i) {
        auto *widget = tabs_->widget(i);
        if (auto *query = qobject_cast<QueryPane *>(widget)) {
            const qint64 qBytes = query->cachedResultBytes();
            if (qBytes > 0) {
                queryResultBytes += qBytes;
                ++queryResultTabs;
            }
            if (query->editor && query->editor->document()) {
                editorBytes += qint64(query->editor->document()->characterCount()) * 2;
                ++editorCount;
            }
        }
        if (auto *data = qobject_cast<DataPane *>(widget)) {
            const qint64 dBytes = data->cachedDataBytes();
            if (dBytes > 0)
                dataGridBytes += dBytes;
            dataGridRows += data->cachedRowCount();
        }
        for (auto *source : sourceEditors(widget)) {
            if (source && source->editor && source->editor->document()) {
                editorBytes += qint64(source->editor->document()->characterCount()) * 2;
                ++editorCount;
            }
        }
    }

    const auto metaStats = metadata_ ? metadata_->memoryStats() : MetadataController::MemoryStats{};
    if (metadata_) {
        for (const auto &s : metadata_->scopeSummaries())
            snapshot.metadataScopes.push_back({s.connectionName, s.driverName, s.database, s.schema, s.objectCount, s.columnCount, s.estimatedBytes, s.stateLabel, s.remainingTtlSec});
    }
    const int navItems = navigation_ ? navigation_->treeItemCount() : 0;
    const qint64 navEstimatedBytes = qint64(navItems) * 512;

    snapshot.rows = {
        {"查询结果缓存",
         quesail::trText(QString("%1 个包含缓存结果集的查询标签页")).arg(queryResultTabs),
         queryResultBytes,
         queryResultTabs},
        {"表数据网格缓存",
         QString("当前已加载的数据页行缓存"),
         dataGridBytes,
         dataGridRows},
        {"元数据缓存",
         quesail::trText(QString("%1 个数据库快照 / %2 个对象 / %3 列"))
             .arg(metaStats.snapshotCount)
             .arg(metaStats.objectCount)
             .arg(metaStats.columnCount),
         metaStats.estimatedBytes,
         metaStats.objectCount},
        {"SQL 编辑器文本",
         quesail::trText(QString("%1 个打开的编辑器文档（UTF-16 估算）")).arg(editorCount),
         editorBytes,
         editorCount},
        {"导航树节点（估算）",
         quesail::trText(QString("%1 个树节点（按每节点 512 B 估算）")).arg(navItems),
         navEstimatedBytes,
         navItems},
    };
    snapshot.totalTrackedBytes =
        queryResultBytes + dataGridBytes + metaStats.estimatedBytes + editorBytes + navEstimatedBytes;
    return snapshot;
}

void MainWindow::openMemoryMonitor() {
    if (!memoryMonitor_) {
        memoryMonitor_ = new MemoryMonitorDialog(
            [this] { return collectWorkspaceMemorySnapshot(); },
            [this]() -> QString {
                auto *current = tabs_->currentWidget();
                int clearedTabs = 0; qint64 freedBytes = 0;
                for (int i = 0; i < tabs_->count(); ++i) {
                    auto *pane = qobject_cast<QueryPane *>(tabs_->widget(i));
                    if (!pane || pane == current || pane->executing) continue;
                    const qint64 bytes = pane->cachedResultBytes();
                    if (bytes <= 0) continue;
                    pane->discardCachedResults(); ++clearedTabs; freedBytes += bytes;
                }
                quesail::releaseUnusedProcessMemory();
                if (clearedTabs == 0) return "当前没有可释放的非活动标签页查询结果缓存。";
                return quesail::trText(QString("已清理 %1 个非活动标签页的查询结果缓存（约 %2 MB）"))
                    .arg(clearedTabs).arg(double(freedBytes) / (1024.0 * 1024.0), 0, 'f', 2);
            },
            [this]() -> QString {
                if (!metadata_) return "元数据缓存不可用。";
                const int cleared = metadata_->clearMemoryCache();
                quesail::releaseUnusedProcessMemory();
                return cleared > 0 ? quesail::trText(QString("已清空 %1 个内存元数据快照缓存（已提交后台保留数据不丢失）")).arg(cleared) : QString("当前内存元数据缓存为空。");
            },
            this,
            [this]() -> QString {
                return metadata_ && metadata_->forceRefreshCurrent()
                    ? quesail::trText(QStringLiteral("已触发当前页签元数据后台刷新。"))
                    : quesail::trText(QStringLiteral("当前页签无法立即刷新元数据（可能未连接、在事务中或正忙）。"));
            });
        memoryMonitor_->setAttribute(Qt::WA_DeleteOnClose);
    }
    memoryMonitor_->setDataDirectory(dataDirectory_);
    memoryMonitor_->setPerfConfigHandlers([this](bool on, qint64 ms) { preferences_.perfLogEnabled = on; preferences_.perfLogThresholdMs = int(ms); saveApplicationSettings(quesail::localStorePath(dataDirectory_), preferences_); }, [this](bool vis) { preferences_.showStatusBarPerfBadge = vis; if (auto *b = findChild<quesail::ui::PerfStatusBadge *>(QStringLiteral("perfStatusBadge"))) b->setBadgeVisiblePreference(vis); saveApplicationSettings(quesail::localStorePath(dataDirectory_), preferences_); }, preferences_.showStatusBarPerfBadge);
    memoryMonitor_->show(); memoryMonitor_->raise(); memoryMonitor_->activateWindow();
    memoryMonitor_->refreshOverview();
}

void MainWindow::reloadSharedConnectionsIfChanged() {
    if (workspaceCloseFlow_)
        return;
    for (auto *dialog : findChildren<QDialog *>()) {
        if (dialog->isVisible() && dialog != memoryMonitor_)
            return;
    }
    const QByteArray digest = connectionsDigest(dataDirectory_);
    if (digest.isEmpty() || digest == lastConnectionsDigest_)
        return;
    try {
        auto workspace = store_.loadWorkspace();
        QHash<QString, quesail::ConnectionProfile> existingById;
        for (const auto &p : std::as_const(profiles_))
            existingById.insert(p.id, p);
        for (auto &updated : workspace.connections) {
            quesail::useSessionCredentialsOnly(updated);
            const auto it = existingById.constFind(updated.id);
            if (it == existingById.constEnd())
                continue;
            const auto &prev = *it;
            const bool sameEndpoint =
                prev.driver == updated.driver && prev.host == updated.host &&
                prev.port == updated.port && prev.user == updated.user &&
                prev.database == updated.database && prev.ssh.host == updated.ssh.host &&
                prev.ssh.port == updated.ssh.port && prev.ssh.user == updated.ssh.user;
            if (sameEndpoint) {
                if (updated.password.isEmpty() && !prev.password.isEmpty())
                    updated.password = prev.password;
                if (updated.ssh.password.isEmpty() && !prev.ssh.password.isEmpty())
                    updated.ssh.password = prev.ssh.password;
                if (updated.ssh.passphrase.isEmpty() && !prev.ssh.passphrase.isEmpty())
                    updated.ssh.passphrase = prev.ssh.passphrase;
                if (updated.http.password.isEmpty() && !prev.http.password.isEmpty())
                    updated.http.password = prev.http.password;
                if (updated.http.proxyPassword.isEmpty() && !prev.http.proxyPassword.isEmpty())
                    updated.http.proxyPassword = prev.http.proxyPassword;
                if (updated.proxy.password.isEmpty() && !prev.proxy.password.isEmpty())
                    updated.proxy.password = prev.proxy.password;
                if (updated.ssl.damengKeystorePassword.isEmpty() &&
                    !prev.ssl.damengKeystorePassword.isEmpty())
                    updated.ssl.damengKeystorePassword = prev.ssl.damengKeystorePassword;
                if (updated.redis.sentinelPassword.isEmpty() &&
                    !prev.redis.sentinelPassword.isEmpty())
                    updated.redis.sentinelPassword = prev.redis.sentinelPassword;
                if (updated.sshJumps.isEmpty() && !prev.sshJumps.isEmpty())
                    updated.sshJumps = prev.sshJumps;
                if (prev.secretsLoaded)
                    updated.secretsLoaded = true;
            }
        }
        profiles_ = std::move(workspace.connections);
        navigation_->setConnectionGroups(std::move(workspace.groups));
        const auto current = connection_->currentData();
        {
            const QSignalBlocker blocker(connection_);
            connection_->clear();
            for (const auto &p : std::as_const(profiles_))
                if (!quesail::isNonDatabaseConnection(p.driver))
                    connection_->addItem(p.name, p.id);
            connection_->setCurrentIndex(connection_->findData(current));
        }
        syncConnections();
        navigation_->rebuild();
        lastConnectionsDigest_ = digest;
    } catch (...) {
        // Keep current in-memory workspace intact if another instance is mid-save.
    }
}

void MainWindow::applyGridPreferences(QueryPane *pane) {
    if (!pane) return;
    auto &bus = quesail::ui::ResultGridAppearanceBus::instance();
    bus.setFromSettings(quesail::ui::extractGridAppearance(preferences_));
    bus.setPersistCallback([guard = QPointer<MainWindow>(this)](const quesail::ui::ResultGridAppearance &a) {
        if (!guard) return;
        quesail::ui::applyGridAppearanceToSettings(guard->preferences_, a);
        try { saveApplicationSettings(quesail::localStorePath(guard->dataDirectory_), guard->preferences_); } catch (...) {}
        for (int i = 0; i < guard->tabs_->count(); ++i) {
            if (auto *q = dynamic_cast<QueryPane *>(guard->tabs_->widget(i))) { q->setShowColumnComments(a.showColumnComments); q->setTypeColorCodingEnabled(a.typeColorCoding); q->setFreezeTransposedFieldColumns(a.freezeTransposedFieldColumns); q->setMaxGridColumnWidth(a.maxGridColumnWidth); }
            else if (auto *d = dynamic_cast<DataPane *>(guard->tabs_->widget(i))) { d->setShowColumnComments(a.showColumnComments); d->setTypeColorCodingEnabled(a.typeColorCoding); d->setFreezeTransposedFieldColumns(a.freezeTransposedFieldColumns); d->setMaxGridColumnWidth(a.maxGridColumnWidth); }
        }
    });
    pane->setMinimalIdentifierQuoting(preferences_.minimalSqlIdentifierQuoting); pane->setShowColumnComments(preferences_.showGridColumnComments);
    pane->setTypeColorCodingEnabled(preferences_.gridTypeColorCoding); pane->setFreezeTransposedFieldColumns(preferences_.freezeTransposedFieldColumns);
    pane->setMaxGridColumnWidth(preferences_.maxGridColumnWidth); pane->setDefaultQueryRunCurrent(preferences_.defaultQueryRunCurrent);
    registerQueryPaneSaveHooks(
        pane,
        [this, pane](const QString &targetPath) {
            maybeFormatEditorOnSave(pane->editor, pane->editor->highlightDialect(),
                                    quesail::localStorePath(dataDirectory_), targetPath);
        },
        [this, pane](const QString &savedPath) {
            recordSavedSqlTarget(dataDirectory_, savedPath, {pane->profileId, pane->database, pane->schema});
            refreshQueryPaneGitBar(pane);
        });
    attachQueryPaneGitBar(pane, {
        [this](const QString &repoRoot) { openGitWorkspace(); if (auto *gp = qobject_cast<GitWorkspacePane *>(tabs_->currentWidget())) gp->setRepositoryPath(repoRoot); },
        [this](const QString &sqlText, const QString &title) { newQuery(sqlText, connection_->currentData().toString(), {}, quesail::WorkspaceTabKind::Query, {}, true); status_->setText(quesail::trText(QStringLiteral("已打开历史版本：%1")).arg(title)); },
        [this](const QString &) { if (scriptRepoDock_ && scriptRepoDock_->scriptRepos()) scriptRepoDock_->scriptRepos()->refreshCurrentRepo(); }
    }); bindQueryPaneScriptIncludes(pane);
}

void MainWindow::applyGridPreferences(DataPane *pane) {
    if (!pane)
        return;
    pane->setShowColumnComments(preferences_.showGridColumnComments);
    pane->setTypeColorCodingEnabled(preferences_.gridTypeColorCoding);
    pane->setFreezeTransposedFieldColumns(preferences_.freezeTransposedFieldColumns);
    pane->setMaxGridColumnWidth(preferences_.maxGridColumnWidth);
}

TableDdlPane *MainWindow::findTableDdlPane(const QString &profileId,
                                           const quesail::CatalogNode &node) const {
    if (!tabs_)
        return nullptr;
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *pane = qobject_cast<TableDdlPane *>(tabs_->widget(i));
        if (!pane || pane->profileId != profileId)
            continue;
        const auto &existing = pane->tableNode();
        if (existing.kind == node.kind && existing.database == node.database &&
            existing.schema == node.schema && existing.object == node.object &&
            existing.key == node.key)
            return pane;
    }
    return nullptr;
}

TableDdlPane *MainWindow::createTableDdlPane(const quesail::ConnectionProfile &profile,
                                             const quesail::CatalogNode &node) {
    auto *pane = new TableDdlPane(profile, node);
    const int index = addWorkspaceTab(pane, pane->tabTitle());
    tabs_->setTabToolTip(index, profile.name + " · " + node.database + " · " + node.schema);
    connect(pane, &TableDdlPane::reloadRequested, this, [this, pane] {
        loadTableDdl(pane);
    });
    connect(pane, &TableDdlPane::openInQueryRequested, this, [this, pane](const QString &sql) {
        newQuery(sql, pane->profileId, pane->database, quesail::WorkspaceTabKind::Query,
                 pane->tableNode().schema, true, false);
    });
    connect(pane, &TableDdlPane::editDefinitionRequested, this, [this, pane](const QString &sql) {
        openExtendedObjectEditor(pane->profileId, pane->tableNode(), sql);
    });
    connect(pane, &TableDdlPane::tableDesignRequested, this, [this, pane] {
        openTableDesigner(pane->profileId, pane->tableNode(), true);
    });
    connect(pane, &TableDdlPane::propertiesRequested, this, [this, pane] {
        showObjectProperties(pane->profileId, pane->tableNode());
    });
    connect(&service_, &quesail::QueryService::objectDetailsCompleted, pane,
            [this, pane](const QString &done, const quesail::CatalogObjectDetails &details) {
                if (done != pane->requestId())
                    return;
                pane->applyDetails(details);
                if (details.cancelled)
                    status_->setText(quesail::trText(QStringLiteral("读取已取消")));
                else if (!details.error.isEmpty())
                    status_->setText(details.error);
                else
                    status_->setText(pane->tabTitle());
            });
    pane->setBusy(service_.busy());
    return pane;
}

void MainWindow::openTableDdl(const QString &profileId, const quesail::CatalogNode &node) {
    if (auto *existing = findTableDdlPane(profileId, node)) {
        tabs_->setCurrentWidget(existing);
        if (!existing->loaded() && !existing->loading())
            loadTableDdl(existing);
        return;
    }
    const auto profileIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                        [&](const auto &entry) { return entry.id == profileId; });
    if (profileIt == profiles_.cend())
        return;
    if (service_.busy()) {
        status_->setText(quesail::trText(QStringLiteral("请等待当前操作完成")));
        return;
    }
    auto *pane = createTableDdlPane(*profileIt, node);
    tabs_->setCurrentWidget(pane);
    loadTableDdl(pane);
}

void MainWindow::loadTableDdl(TableDdlPane *pane) {
    if (!pane)
        return;
    if (service_.busy()) {
        status_->setText(quesail::trText(QStringLiteral("请等待当前操作完成")));
        return;
    }
    const auto target = databaseToolProfile(pane->profileId, pane->tableNode());
    if (!target) {
        pane->applyError(quesail::trText(QStringLiteral("无法获取当前连接凭据，请先重新连接后再试。")));
        return;
    }
    const QString requestId = QUuid::createUuid().toString(QUuid::Id128);
    pane->beginLoading(requestId);
    if (!service_.objectDetails(*target, pane->tableNode(), requestId)) {
        pane->applyError(quesail::trText(QStringLiteral("请等待当前操作完成")));
        return;
    }
    refreshWorkspaceActivity();
}

void MainWindow::openExtendedObjectEditor(const QString &profileId,
                                          const quesail::CatalogNode &node,
                                          const QString &initialSql) {
    const auto openEditorTab = [this, profileId, node](const QString &script) {
        newQuery(script, profileId, node.database, quesail::WorkspaceTabKind::Query, node.schema);
        if (!tabs_ || tabs_->currentIndex() < 0)
            return;
        const QString name = node.name.isEmpty() ? node.object : node.name;
        tabs_->setTabText(tabs_->currentIndex(),
                          name + QStringLiteral(" · ") + quesail::trText(QStringLiteral("编辑")));
    };
    const auto profileIt = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                        [&](const auto &entry) { return entry.id == profileId; });
    if (profileIt == profiles_.cend())
        return;
    if (profileIt->readOnly || profileIt->http.enabled) {
        status_->setText(quesail::trText(QStringLiteral("只读连接不允许编辑对象")));
        return;
    }
    if (!initialSql.trimmed().isEmpty()) {
        openEditorTab(quesail::extendedObjectEditScript(*profileIt, node, initialSql));
        return;
    }
    if (service_.busy()) {
        status_->setText(quesail::trText(QStringLiteral("请等待当前操作完成")));
        return;
    }
    const auto target = databaseToolProfile(profileId, node);
    if (!target) {
        showError(quesail::trText(QStringLiteral("无法编辑对象")),
                  quesail::trText(QStringLiteral("无法获取当前连接凭据，请先重新连接后再试。")));
        return;
    }
    runDatabaseJob(this, [target = *target, node] {
        auto db = quesail::connectDatabase(target);
        const auto cancel = quesail::cancellation();
        const auto details = quesail::readExtendedObjectDetails(*db, target, node, cancel);
        return quesail::extendedObjectEditScript(target, node, details ? details->sql : QString{});
    }, [this, openEditorTab](std::optional<QString> script, const QString &error) {
        if (!script) {
            showError(quesail::trText(QStringLiteral("读取对象定义失败")), error);
            return;
        }
        openEditorTab(*script);
    });
}

void MainWindow::showErrorWithJumps(const QString &title, const QString &detail,
                                    const QVector<quesail::ui::DatabaseErrorJumpTarget> &targets) {
    auto *box = dynamic_cast<quesail::ui::DatabaseErrorDialog *>(
        findChild<QDialog *>("databaseErrorDialog"));
    if (!box)
        box = new quesail::ui::DatabaseErrorDialog(this);
    quesail::DatabaseKind contextDriver = quesail::DatabaseKind::Unknown;
    if (auto *pane = dynamic_cast<QueryPane *>(tabs_ ? tabs_->currentWidget() : nullptr)) {
        for (const auto &profile : profiles_) {
            if (profile.id == pane->profileId) {
                contextDriver = profile.driver;
                break;
            }
        }
    }
    if (const auto hint = quesail::ui::detectMissingDriverError(detail, contextDriver)) {
        quesail::ui::DatabaseErrorAction action;
        action.label = hint->buttonLabel;
        action.subtitle = hint->subtitle;
        action.primary = true;
        action.trigger = [this, driver = hint->driver, javaRuntime = hint->javaRuntime] {
            if (javaRuntime)
                openDriverManager(quesail::DatabaseKind::Unknown, {}, 1, false);
            else
                openDriverManager(driver, {}, -1, false);
        };
        box->setError(title, detail, targets, std::move(action));
    } else {
        box->setError(title, detail, targets);
    }
    box->show();
    box->raise();
    box->activateWindow();
}


