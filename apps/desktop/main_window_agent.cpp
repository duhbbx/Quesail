#include "project_scope_controller.hpp"
#include "quesail/project_scope.hpp"
#include "main_window_internal.hpp"
#include "command_registry.hpp"
#include "app_lock_controller.hpp"
#include "editor_script_includes.hpp"
#include "git_repo_registry.hpp"
#include "script_repo_query_tree.hpp"
#include "quesail/app_lock.hpp"
#include "application_settings_editor_prefs.hpp"
#include "ui_motion.hpp"
#include <QDesktopServices>
#include <QScreen>
#include <QUrl>

QJsonObject MainWindow::runAgentConnectionAction(const QString &name, const QJsonObject &arguments) {
    using namespace quesail;
    const auto fail = [](const QString &code, const QString &message) -> QJsonObject {
        return AgentToolResult{{}, code, message}.json();
    };
    const auto workspace = localStorePath(dataDirectory_);
    if (isWorkspaceAppLockedForAgent(workspace))
        return fail("APP_LOCKED", "Quesail is currently locked. Unlock the desktop application to resume MCP and AI access.");
    const auto minimum = agentConnectionToolPermission(name);
    if (!validAgentConnectionArguments(name, arguments))
        return fail("INVALID_ARGUMENTS", "Supply valid connection action fields.");
    try {
        const auto prefs = loadAgentPreferences(workspace);
        if (!prefs.desktopControls || prefs.disabledTools.contains(name) ||
            agentDefaultPermission(loadAgentPolicy(workspace)) < minimum)
            return fail("ACCESS_DENIED", "This action is disabled or exceeds the global MCP permission.");
        if (QApplication::activeModalWidget() || workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty())
            return fail("DESKTOP_BUSY", "Finish editing or closing the current workspace view first.");

        const auto sourceId = arguments.value("connection").toString();
        const auto source = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &entry) { return entry.id == sourceId; });
        if (name != "quesail_add_connection" && source == profiles_.cend())
            return fail("CONNECTION_NOT_FOUND", "Use a saved connection ID.");
        if (name == "quesail_delete_connection") {
            if (service_.busy() || hasConnectionDrafts(sourceId))
                return fail("CONNECTION_BUSY", "The connection has active requests, transactions or unsaved work.");
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto *query = qobject_cast<QueryPane *>(tabs_->widget(i));
                    query && query->profileId == sourceId && (query->dirty() || query->savingScript()))
                    return fail("CONNECTION_BUSY", "Save the connection's open query drafts before deleting it.");
            eraseConnection(sourceId);
            return {{"state", "deleted"}, {"connection", sourceId}};
        }

        ConnectionProfile profile;
        const bool duplicate = name == "quesail_duplicate_connection";
        const auto suppliedName = arguments.value("name").toString().trimmed();
        if (duplicate) {
            profile = *source;
            connectionController_->prepareDuplicate(profile);
            profile.advanced.initialSql.clear();
        } else {
            profile.driver = databaseKindFromKey(arguments.value("driver").toString());
            const auto registry = driverRegistry();
            const auto entry = std::find_if(registry.cbegin(), registry.cend(), [&](const auto &driver) {
                return driver.id == profile.driver;
            });
            if (entry == registry.cend())
                return fail("DRIVER_UNSUPPORTED", "Choose a registered database driver.");
            profile.port = arguments.value("port").toInt(entry->defaultPort);
            profile.host = arguments.value("host").toString().trimmed();
            profile.user = arguments.value("user").toString();
            profile.database = arguments.value("database").toString();
            profile.tls = arguments.value("tls").toBool(profile.tls);
            profile.credentialSource = arguments.value("passwordless").toBool() ?
                CredentialSource::Passwordless : CredentialSource::Prompt;
            if (profile.driver == DatabaseKind::Ssh) {
                profile.ssh.enabled = true;
                profile.ssh.host = profile.host;
                profile.ssh.port = profile.port ? profile.port : 22;
                profile.ssh.user = profile.user;
                profile.ssh.authentication = arguments.value("passwordless").toBool() ?
                    SshAuthentication::Agent : SshAuthentication::Password;
                if (profile.ssh.host.isEmpty() || profile.ssh.user.isEmpty())
                    return fail("INVALID_HOST", "Provide the SSH host and user.");
            } else if (isFileDatabase(profile.driver)) {
                const QFileInfo target(profile.database);
                if (!target.isAbsolute() || !target.isFile())
                    return fail("INVALID_DATABASE", "Provide an absolute path to an existing database file.");
                profile.database = target.canonicalFilePath();
            } else if (profile.host.isEmpty()) {
                return fail("INVALID_HOST", "Provide the server's host name.");
            }
            validateConnectionOptions(profile);
        }
        if (!suppliedName.isEmpty())
            profile.name = suppliedName;
        if (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &entry) {
                return entry.name.compare(profile.name, Qt::CaseInsensitive) == 0;
            }))
            return fail("NAME_EXISTS", "A connection already uses this name.");
        profile.id = QUuid::createUuid().toString(QUuid::Id128);
        auto updated = profiles_;
        updated.append(profile);
        store_.save(updated);
        profiles_ = std::move(updated);
        handleConnectionSaved(profile.id, false, false);
        return {{"state", duplicate ? "duplicated" : "created"}, {"connection", profile.id}, {"name", profile.name}};
    } catch (const std::exception &) {
        return fail("CONNECTION_ACTION_FAILED", "Quesail could not save the requested connection change.");
    }
}

bool MainWindow::openAgentTarget(const QJsonObject &request) {
    const auto action = request.value("action").toString();
    if (action != "quesail_open_object" && action != "quesail_open_sql_draft")
        return false;
    const auto workspace = quesail::localStorePath(dataDirectory_);
    const auto id = request.value("connection").toString();
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&id](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || quesail::agentProfileIdentity(*profile) != request.value("identity").toString())
        return false;
    const auto database = request.value("database").toString();
    const auto schema = request.value("schema").toString();
    try {
        const auto prefs = quesail::loadAgentPreferences(workspace);
        const auto policy = quesail::loadAgentPolicy(workspace);
        if (!prefs.desktopControls || prefs.disabledTools.contains(action) ||
            quesail::agentDatabasePermission(policy, *profile, database) == quesail::AgentPermission::Disabled)
            return false;
    } catch (const std::exception &) {
        return false;
    }
    if (action == "quesail_open_sql_draft") {
        const auto sql = request.value("sql").toString();
        if (sql.trimmed().isEmpty() || sql.size() > 16000)
            return false;
        newQuery(sql, id, database, quesail::WorkspaceTabKind::Query, schema, true, false);
        raise();
        return true;
    }
    quesail::CatalogNode node;
    const auto kind = request.value("objectKind").toString();
    const auto object = request.value("object").toString();
    if ((kind != "table" && kind != "view" && kind != "materializedView" && kind != "materialized_view") ||
        object.isEmpty() || object.size() > 256)
        return false;
    node.kind = kind == "materialized_view" ? QString("materializedView") : kind;
    node.name = node.object = object;
    node.database = database;
    node.schema = schema;
    if (kind == "table")
        createTablePane(*profile, node, true);
    else
        createSourcePane(*profile, node, true);
    raise();
    return true;
}

void MainWindow::openAiAssistant() {
    if (!aiAssistant_) {
        auto boundContext = [this](const QString &id, const QString &database, const QString &schema) {
            AiQueryContext result;
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&id](const auto &p) { return p.id == id; });
            if (profile == profiles_.cend() || profile->driver == quesail::DatabaseKind::Ssh)
                return result;
            result.profileId = profile->id;
            result.profileName = profile->name;
            result.identity = quesail::metadataIdentity(*profile) + QChar::Null + profile->database;
            result.driver = profile->driver;
            result.executionIdentity = quesail::agentProfileIdentity(*profile);
            result.database = quesail::metadataDatabase(*profile, database);
            result.schema = schema;
            if (!quesail::isCommandDatabase(profile->driver))
                result.metadata = metadata_->assistantSnapshot(*profile, result.database, result.schema);
            return result;
        };
        auto context = [this, boundContext](bool includeCurrentSql) {
            const auto *pane = currentPane();
            const auto *tab = dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
            if (!tab)
                return AiQueryContext{};
            const auto *source = activeSourceEditor(tabs_->currentWidget());
            const quesail::CatalogNode *object = nullptr;
            QString tabKind;
            if (auto *data = dynamic_cast<const DataPane *>(tab)) {
                object = &data->tableNode();
                tabKind = "表数据";
            } else if (auto *table = dynamic_cast<const TablePane *>(tab)) {
                object = &table->tableNode();
                tabKind = "表设计";
            } else if (source) {
                object = &source->node;
                tabKind = "对象定义";
            } else if (auto *objects = dynamic_cast<const ObjectsPane *>(tab)) {
                object = &objects->folder;
                tabKind = "对象浏览";
            } else if (pane) {
                tabKind = pane->kind == quesail::WorkspaceTabKind::Query ? "SQL 编辑器" : "查询预览";
            }
            const auto db = pane && !pane->sessionDatabase.isEmpty() ? pane->sessionDatabase : tab->database;
            const auto schema = pane ? pane->schema : object ? object->schema : tab->metadataEditor().schema;
            auto result = boundContext(tab->profileId, db, schema);
            if (result.profileId.isEmpty())
                return result;
            result.tabKind = tabKind;
            if (object && (!object->object.isEmpty() || tabKind != QStringLiteral("对象浏览"))) {
                result.objectName = object->object.isEmpty() ? object->name : object->object;
                result.objectKind = object->kind;
            }
            const auto *editor = pane ? pane->editor : source ? source->editor : nullptr;
            if (editor && !quesail::isCommandDatabase(result.driver)) {
                result.hasCurrentSql = !editor->largeDocument() && !editor->document()->isEmpty() &&
                    editor->document()->characterCount() <= 256000;
                if (includeCurrentSql && result.hasCurrentSql) {
                    try {
                        if (pane)
                            result.currentSql = pane->statementAtCursor().left(12001);
                        else {
                            QTextCursor range(editor->document());
                            range.setPosition(qMin(12001, editor->document()->characterCount() - 1), QTextCursor::KeepAnchor);
                            result.currentSql = range.selectedText().replace(QChar::ParagraphSeparator, '\n');
                        }
                    } catch (const std::exception &) {}
                }
                const auto cursor = editor->textCursor();
                if (cursor.hasSelection()) {
                    QTextCursor slice(editor->document());
                    slice.setPosition(cursor.selectionStart());
                    slice.setPosition(cursor.selectionStart() + qMin(16001, cursor.selectionEnd() - cursor.selectionStart()), QTextCursor::KeepAnchor);
                    result.selection = slice.selectedText().replace(QChar::ParagraphSeparator, '\n');
                }
            }
            if (!pane)
                return result;
            const auto &evidence = pane->aiEvidence();
            if (evidence.profile == pane->profileId && evidence.database == pane->database &&
                evidence.schema == pane->schema && evidence.revision == pane->editor->document()->revision()) {
                result.error = evidence.error;
                result.failedSql = evidence.failedSql;
                const auto &cached = pane->primaryCachedResult();
                if (evidence.hasRows && !cached.columns.isEmpty()) {
                    QJsonArray columns, rows;
                    const int width = std::min<int>(cached.columns.size(), 12);
                    for (int index = 0; index < width; ++index)
                        columns.append(cached.columns.at(index).left(120));
                    for (int index = 0; index < cached.rows.size() && index < 5; ++index) {
                        QJsonArray row;
                        for (int column = 0; column < width; ++column) {
                            const auto cell = cached.rows.at(index).value(column);
                            row.append(!cell.isValid() || cell.isNull() ? QJsonValue(QJsonValue::Null) :
                                QJsonValue(cell.userType() == QMetaType::QByteArray ? QString("[binary]") :
                                                                                     cell.toString().left(140)));
                        }
                        rows.append(row);
                    }
                    result.result = {{"columns", columns}, {"rows", rows}, {"truncated",
                        cached.truncated || cached.cellTruncated || cached.rows.size() > 5 || cached.columns.size() > width}};
                }
            }
            return result;
        };
        auto openDraft = [this](const AiQueryContext &context, const QString &sql, quesail::AiDraftTarget target) {
            if (!context.profileId.isEmpty()) {
                const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&context](const auto &p) { return p.id == context.profileId; });
                if (profile == profiles_.cend() ||
                    (quesail::metadataIdentity(*profile) + QChar::Null + profile->database) != context.identity)
                    return false;

                if (target == quesail::AiDraftTarget::MatchingEditor) {
                    const auto matches = [&context, &profile](const QueryPane *pane) {
                        return pane && pane->kind == quesail::WorkspaceTabKind::Query && !pane->editor->isReadOnly() &&
                            pane->profileId == context.profileId && pane->schema == context.schema &&
                            quesail::metadataDatabase(*profile, pane->database) == context.database;
                    };
                    auto *destination = currentPane();
                    if (!matches(destination)) {
                        destination = nullptr;
                        for (int i = 0; i < tabs_->count(); ++i) {
                            auto *candidate = dynamic_cast<QueryPane *>(tabs_->widget(i));
                            if (matches(candidate)) {
                                destination = candidate;
                                break;
                            }
                        }
                    }
                    if (destination) {
                        auto cursor = destination->editor->textCursor();
                        cursor.movePosition(QTextCursor::End);
                        cursor.insertText((destination->editor->document()->isEmpty() ? QString{} : QStringLiteral("\n\n")) + sql);
                        destination->editor->setTextCursor(cursor);
                        tabs_->setCurrentWidget(destination);
                        destination->editor->setFocus();
                        return true;
                    }
                }
            }
            newQuery(sql, context.profileId, context.database, quesail::WorkspaceTabKind::Query,
                     context.schema, true, false);
            return true;
        };
        auto runChatSql = [this](const QString &id, const QString &database, const QString &schema,
                                 const QString &sql, QuerySessionController::SqlPermission allowed,
                                 QuerySessionController::SqlFinished finished,
                                 const AiAssistant::RegisterSqlCancel &registerCancel = {}) {
            newQuery(sql, id, database, quesail::WorkspaceTabKind::Query, schema, true, false);
            auto *pane = currentPane();
            if (!pane || pane->profileId != id || pane->editor->toPlainText() != sql)
                return false;
            if (registerCancel) {
                const auto cancelled = quesail::cancellation();
                const QPointer<MainWindow> self(this);
                const QPointer<QueryPane> query(pane);
                registerCancel([self, query, cancelled] {
                    cancelled->store(true);
                    if (self && query)
                        self->querySessions_->cancel(*query);
                });
                allowed = [cancelled, guard = std::move(allowed)](const auto &profile, const auto &database,
                                                                 const auto &schema) {
                    return !cancelled->load() && guard(profile, database, schema);
                };
            }
            querySessions_->runAuthorizedSql(*pane, sql, std::move(allowed), std::move(finished), bool(registerCancel));
            return true;
        };
        auto executeReview = [this, runChatSql](const QJsonObject &draft) {
            const auto id = draft.value("connection").toString();
            const auto selected = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&id](const auto &profile) { return profile.id == id; });
            if (selected == profiles_.cend() || selected->readOnly ||
                connectionController_->sshEnvironment(*selected) == quesail::SshEnvironment::Production)
                return false;
            const auto sql = draft.value("sql").toString();
            const auto reviewId = draft.value("id").toString();
            const auto workspace = quesail::localStorePath(dataDirectory_);
            try {
                const auto authorized = quesail::authorizeAgentReview(workspace, reviewId, sql, true);
                if (authorized.isEmpty())
                    return false;
                const auto finished = [workspace, reviewId](const QString &state, const QString &, const QJsonObject &) {
                    try {
                        quesail::updateAgentReviewResult(workspace, reviewId, state == "blocked" ? "cancelled" : state);
                    } catch (const std::exception &) {}
                };
                if (runChatSql(id, authorized.value("database").toString(), authorized.value("schema").toString(), sql,
                    [workspace, reviewId, sql](const auto &profile, const auto &database, const auto &schema) {
                        return quesail::canExecuteAgentReview(workspace, reviewId, sql, profile, database, schema);
                    }, finished))
                    return true;
                finished("cancelled", {}, {});
            } catch (const std::exception &) {}
            return false;
        };
        aiAssistant_ = new AiAssistant(dataDirectory_, context, [this] {
            if (auto *pc = ProjectScopeController::findOn(this); pc && !pc->activeProjectId().isEmpty())
                return pc->visibleProfiles();
            return profiles_;
        }, openDraft, executeReview,
            [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
            aiSessionSecrets_, [this] { showSettings(aiSettingsCategory); },
            [this] { showSettings(mcpSettingsCategory); }, this);
        aiAssistant_->setAppLocked(appLock_ && appLock_->isLocked());
        aiAssistant_->setSystemObjectVisibility([this] { return preferences_.objectNavigation.showSystemObjects; });
        aiAssistant_->setReplySqlExecutor([this, context, boundContext](const AiQueryContext &original, const QString &sql) {
            const auto target = original.profileId.isEmpty() ? context(false) :
                boundContext(original.profileId, original.database, original.schema);
            if (target.profileId.isEmpty() || quesail::isCommandDatabase(target.driver) ||
                (!original.identity.isEmpty() && original.identity != target.identity) ||
                (!original.executionIdentity.isEmpty() && original.executionIdentity != target.executionIdentity) ||
                service_.operationBusy())
                return false;
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &candidate) {
                return candidate.id == target.profileId;
            });
            if (profile == profiles_.cend()) return false;
            const auto savedProfile = *profile;
            const auto matches = [&](const QueryPane *pane) {
                return pane && pane->kind == quesail::WorkspaceTabKind::Query &&
                    pane->profileId == target.profileId && quesail::metadataDatabase(savedProfile, pane->database) == target.database &&
                    quesail::agentSqlSchemaMatches(target.driver, pane->schema, target.schema);
            };
            const auto reusable = [&](const QueryPane *candidate) {
                return matches(candidate) && candidate->canRun(false) && !candidate->hasActiveTransaction() &&
                    !candidate->sessionContextChanged && !candidate->property("bindingQueryParameters").toBool();
            };
            const bool alwaysNewTab = normalizeAiGeneratedSqlTarget(preferences_.aiGeneratedSqlTarget) == QLatin1String("newTab");
            auto *pane = alwaysNewTab ? nullptr : currentPane();
            if (!alwaysNewTab && !reusable(pane)) {
                pane = nullptr;
                for (int i = 0; i < tabs_->count(); ++i) {
                    if (auto *candidate = qobject_cast<QueryPane *>(tabs_->widget(i)); reusable(candidate)) {
                        pane = candidate;
                        tabs_->setCurrentWidget(pane);
                        break;
                    }
                }
            }
            if (!pane) {
                auto *previous = tabs_->currentWidget();
                newQuery(sql, target.profileId, target.database, quesail::WorkspaceTabKind::Query,
                         target.schema, true, false);
                pane = currentPane();
                if (!matches(pane) || pane == previous || pane->editor->toPlainText() != sql)
                    return false;
                querySessions_->run(*pane, sql, 0);
                return true;
            }
            auto cursor = pane->editor->textCursor();
            cursor.movePosition(QTextCursor::End);
            if (!cursor.atStart()) cursor.insertText("\n\n");
            const auto start = cursor.position();
            cursor.insertText(sql);
            pane->editor->setTextCursor(cursor);
            querySessions_->run(*pane, sql, start);
            return true;
        });
        aiAssistant_->setAuthorizationPreferences([this](const AiQueryContext &context) {
            showSettings(mcpSettingsCategory, context.profileId, context.database);
        });
        if (metadata_)
            aiAssistant_->setSemanticGraph(&metadata_->semanticGraph());
        aiAssistant_->setProductionChecker([this](const QString &id) {
            const auto it = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                         [&id](const auto &p) { return p.id == id; });
            return it != profiles_.cend() &&
                   connectionController_->sshEnvironment(*it) == quesail::SshEnvironment::Production;
        });
        aiAssistant_->setDirectExecutor([this, runChatSql](const AiQueryContext &context, const QString &sql,
                                                           QuerySessionController::SqlFinished finished,
                                                           AiAssistant::RegisterSqlCancel registerCancel) -> QString {
            const auto workspace = quesail::localStorePath(dataDirectory_);
            const auto resolveDb = [](const quesail::ConnectionProfile &p, const QString &db) {
                return db.isEmpty() ? p.database : db;
            };
            const auto sameTarget = [context, resolveDb](const auto &profile, const auto &database, const auto &schema) {
                return profile.id == context.profileId && resolveDb(profile, database) == resolveDb(profile, context.database) &&
                    quesail::agentSqlSchemaMatches(profile.driver, context.schema, schema) &&
                    quesail::agentProfileIdentity(profile) == context.executionIdentity;
            };
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&context](const auto &p) { return p.id == context.profileId; });
            try {
                if (profile == profiles_.cend() || !sameTarget(*profile, context.database, context.schema))
                    return "原连接或数据库范围已变化。";
                if (profile->readOnly)
                    return "目标连接处于只读模式。";
                if (connectionController_->sshEnvironment(*profile) == quesail::SshEnvironment::Production ||
                    quesail::agentIsProtectedConnection(*profile, workspace))
                    return "目标连接受保护。";
                const auto targetDatabase = resolveDb(*profile, context.database);
                const auto error = quesail::agentDirectSqlError(workspace, sql, *profile, targetDatabase, context.schema);
                if (!error.isEmpty())
                    return error;
                const auto allowed = [workspace, sameTarget, resolveDb, sql](const auto &live, const auto &database, const auto &schema) {
                    return sameTarget(live, database, schema) &&
                        quesail::canExecuteAgentDirectSql(workspace, sql, live, resolveDb(live, database), schema);
                };
                if (runChatSql(context.profileId, context.database, context.schema, sql, allowed, std::move(finished),
                               registerCancel))
                    return {};
                return "查询页未能接收完整的 SQL。";
            } catch (const std::exception &) {
                return "无法读取原连接的授权。";
            }
        });
        aiAssistant_->setContextSources(boundContext, [this](const QString &id) {
            auto scopes = navigation_->namespaces(id);
            for (const auto &database : queryDatabases_.value(id))
                scopes.append({"database", database, database});
            const auto prefix = id + QChar(0x1f);
            for (auto it = querySchemas_.cbegin(); it != querySchemas_.cend(); ++it)
                if (it.key().startsWith(prefix))
                    for (const auto &schema : it.value())
                        scopes.append({"schema", schema, it.key().mid(prefix.size()), schema});
            for (int i = 0; i < tabs_->count(); ++i) {
                const auto *pane = dynamic_cast<QueryPane *>(tabs_->widget(i));
                if (pane && pane->profileId == id) {
                    const auto database = pane->sessionDatabase.isEmpty() ? pane->database : pane->sessionDatabase;
                    if (!database.isEmpty())
                        scopes.append({"database", database, database});
                    if (!pane->schema.isEmpty())
                        scopes.append({"schema", pane->schema, database, pane->schema});
                }
            }
            return scopes;
        }, [this](const AiQueryContext &context) {
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&context](const auto &p) {
                return p.id == context.profileId;
            });
            return profile != profiles_.cend() && !quesail::isCommandDatabase(profile->driver) &&
                quesail::metadataIdentity(*profile) + QChar::Null + profile->database == context.identity &&
                metadata_->requestAssistantObjects(*profile, context.database, context.schema);
        });
        aiWorkspaceSplitter_->addWidget(aiAssistant_);
        aiWorkspaceSplitter_->setStretchFactor(0, 1);
        aiWorkspaceSplitter_->setStretchFactor(1, 0);
        aiWorkspaceSplitter_->setSizes({qMax(300, aiWorkspaceSplitter_->width() - 405), 405});
        connect(aiAssistant_, &AiAssistant::expansionChanged, this, [this](bool expanded) {
            auto *workbench = aiWorkspaceSplitter_->widget(0);
            if (expanded)
                aiWorkspaceSizes_ = aiWorkspaceSplitter_->sizes();
            workbench->setVisible(!expanded);
            if (!expanded && aiWorkspaceSizes_.size() == 2)
                aiWorkspaceSplitter_->setSizes(aiWorkspaceSizes_);
        });
        connect(tabs_, &QTabWidget::currentChanged, aiAssistant_, [this] { aiAssistant_->refreshContext(); });
    }
    quesail::ui::animateSplitterPane(aiWorkspaceSplitter_, aiWorkspaceSplitter_->indexOf(aiAssistant_), true, 405);
    quickEntries_->setAiAssistantVisible(true);
    if (auto *entry = findChild<QAction *>("menuAiAssistant"))
        entry->setChecked(true);
    syncTopUtilityBarState();
    aiAssistant_->refreshContext();
}

void MainWindow::toggleAiAssistant() {
    if (aiAssistant_ && !aiAssistant_->isHidden()) {
        aiAssistant_->setExpanded(false);
        quesail::ui::animateSplitterPane(aiWorkspaceSplitter_, aiWorkspaceSplitter_->indexOf(aiAssistant_), false, 405);
        quickEntries_->setAiAssistantVisible(false);
        if (auto *entry = findChild<QAction *>("menuAiAssistant"))
            entry->setChecked(false);
        syncTopUtilityBarState();
    } else {
        openAiAssistant();
    }
}

ScriptRepoDock *MainWindow::ensureScriptRepoDock() {
    if (scriptRepoDock_)
        return scriptRepoDock_;
    auto *workspaceSplit = findChild<QSplitter *>(QStringLiteral("workspaceSplitter"));
    if (!workspaceSplit)
        return nullptr;
    const QList<int> prevSizes = workspaceSplit->sizes();
    scriptRepoDock_ = new ScriptRepoDock(dataDirectory_, workspaceSplit);
    scriptRepoDock_->hide();
    workspaceSplit->addWidget(scriptRepoDock_);
    workspaceSplit->setStretchFactor(0, 0);
    workspaceSplit->setStretchFactor(1, 1);
    workspaceSplit->setStretchFactor(2, 0);
    if (prevSizes.size() == 2)
        workspaceSplit->setSizes({prevSizes.at(0), prevSizes.at(1), 0});
    connect(scriptRepoDock_, &ScriptRepoDock::closeRequested, this, [this] {
        setScriptRepoDockVisible(false);
    });
    auto *repos = scriptRepoDock_->scriptRepos();
    repos->setQueryLibraryInputProvider([this] {
        const auto *pc = ProjectScopeController::findOn(this);
        const auto scopedProfiles = (pc && !pc->activeProjectId().isEmpty()) ? pc->visibleProfiles() : profiles_;
        return quesail::desktop::captureQueryLibraryMetadataInput(
            scopedProfiles,
            snippets_ ? snippets_->library() : quesail::QuerySnippetLibrary{},
            metadata_.get());
    });
    connect(repos, &ScriptRepoSidebar::openScriptRequested, this,
            [this](const QString &repo, const QString &abs, const QString &rel) {
                for (int i = 0; i < tabs_->count(); ++i) {
                    if (auto *q = qobject_cast<QueryPane *>(tabs_->widget(i));
                        q && QDir::cleanPath(q->script.path) == QDir::cleanPath(abs)) {
                        tabs_->setCurrentIndex(i);
                        return;
                    }
                }
                const auto *pc = ProjectScopeController::findOn(this);
                const auto scopedProfiles = (pc && !pc->activeProjectId().isEmpty()) ? pc->visibleProfiles() : profiles_;
                auto t = resolveRepoScriptTarget(
                    dataDirectory_, repo, abs, rel, scopedProfiles,
                    connection_->currentData().toString(), {}, {});
                if (t.profileId.isEmpty() && scopedProfiles.size() != profiles_.size()) {
                    t = resolveRepoScriptTarget(
                        dataDirectory_, repo, abs, rel, profiles_,
                        connection_->currentData().toString(), {}, {});
                }
                newQuery({}, t.profileId, t.database, quesail::WorkspaceTabKind::Query, t.schema, true);
                if (auto *qp = currentPane())
                    qp->openScriptFile(abs);
            });
    connect(repos, &ScriptRepoSidebar::insertScriptReferenceRequested, this,
            [this](const QString &repo, const QString &abs, const QString &) {
                auto *qp = currentPane();
                if (!qp) {
                    newQuery();
                    qp = currentPane();
                }
                if (!qp || !qp->editor)
                    return;
                const QString directive = quesail::ui::formatScriptIncludeReference(abs, repo, qp->script.path);
                auto cursor = qp->editor->textCursor();
                if (cursor.positionInBlock() > 0)
                    cursor.insertText(QStringLiteral("\n"));
                cursor.insertText(directive + QStringLiteral("\n"));
                qp->editor->setTextCursor(cursor);
                qp->editor->setFocus();
                status_->setText(quesail::trText(QStringLiteral("已插入脚本引用：%1")).arg(directive));
            });
    connect(repos, &ScriptRepoSidebar::openGitWorkspaceRequested, this, [this](const QString &repo) {
        openGitWorkspace();
        if (auto *gp = qobject_cast<GitWorkspacePane *>(tabs_->currentWidget()))
            gp->setRepositoryPath(repo);
    });
    connect(repos, &ScriptRepoSidebar::openDiffRequested, this,
            [this](const QString &repo, const QString &rel, bool staged) {
                openGitWorkspace();
                if (auto *gp = qobject_cast<GitWorkspacePane *>(tabs_->currentWidget())) {
                    gp->setRepositoryPath(repo);
                    gp->selectFileDiff(rel, staged);
                }
            });
    connect(repos, &ScriptRepoSidebar::initQueryLibraryRequested, this, [this] {
        QString r;
        if (initAndMountQueryLibraryGit(this, dataDirectory_, &r) && ensureScriptRepoDock()) {
            scriptRepoDock_->scriptRepos()->mountAndActivateRepo(r, quesail::trText(QStringLiteral("查询库")));
            setScriptRepoDockVisible(true);
        }
    });
    return scriptRepoDock_;
}

void MainWindow::setupRightScriptRepoAndUtilityBar(QSplitter *workspaceSplit) {
    auto *bar = quickEntries_ ? quickEntries_->utilityBar() : nullptr;
    if (!bar)
        return;

    auto saveLastNavWidth = [this, workspaceSplit] {
        if (!workspaceSplit || !navigation_ || navigation_->isHidden())
            return;
        const int navIdx = workspaceSplit->indexOf(navigation_);
        const QList<int> sizes = workspaceSplit->sizes();
        if (navIdx >= 0 && navIdx < int(sizes.size()) && sizes[navIdx] >= 120)
            workspaceSplit->setProperty("_quesailLastNavWidth", qBound(180, sizes[navIdx], 640));
    };
    if (workspaceSplit) {
        connect(workspaceSplit, &QSplitter::splitterMoved, this, [saveLastNavWidth](int, int) {
            saveLastNavWidth();
        });
    }
    if (auto *sidebar = findChild<QAction *>(QStringLiteral("menuConnectionResources"))) {
        connect(sidebar, &QAction::toggled, this, [this, workspaceSplit, saveLastNavWidth](bool visible) {
            if (workspaceSplit && navigation_) {
                const int navIdx = workspaceSplit->indexOf(navigation_);
                if (!visible)
                    saveLastNavWidth();
                int targetWidth = workspaceSplit->property("_quesailLastNavWidth").toInt();
                if (targetWidth < 120)
                    targetWidth = 260;
                quesail::ui::animateSplitterPane(workspaceSplit, navIdx, visible, targetWidth);
            } else if (navigation_) {
                navigation_->setVisible(visible);
            }
            if (auto *uBar = quickEntries_ ? quickEntries_->utilityBar() : nullptr)
                uBar->setNavigationSidebarActive(visible);
            if (tabs_)
                tabs_->setNavigationSidebarVisible(visible);
        });
    }
    connect(bar, &quesail::ui::TopUtilityToolbar::navigationSidebarRequested, this, [this] {
        if (auto *sidebar = findChild<QAction *>(QStringLiteral("menuConnectionResources")))
            sidebar->toggle();
    });
    if (navigation_) {
        connect(navigation_, &NavigationPane::collapsePanelRequested, this, [this] {
            if (auto *sidebar = findChild<QAction *>(QStringLiteral("menuConnectionResources"));
                sidebar && sidebar->isChecked()) {
                sidebar->setChecked(false);
            }
        });
    }
    if (tabs_) {
        connect(tabs_, &quesail::ui::WorkspaceTabs::expandNavigationRequested, this, [this] {
            if (auto *sidebar = findChild<QAction *>(QStringLiteral("menuConnectionResources"));
                sidebar && !sidebar->isChecked()) {
                sidebar->setChecked(true);
            }
        });
    }
    if (commandRegistry_ && !commandRegistry_->contains(QStringLiteral("view.toggleNavigationSidebar"))) {
        quesail::ui::CommandDescriptor desc;
        desc.id = QStringLiteral("view.toggleNavigationSidebar");
        desc.actionObjectName = QStringLiteral("menuConnectionResources");
        desc.titleKey = QStringLiteral("切换左侧导航面板");
        desc.categoryPath = QStringLiteral("视图");
        desc.icon = quesail::ui::QuickActionIcon::Sidebar;
        desc.defaultShortcut = QStringLiteral("Ctrl+B");
        desc.category = quesail::ui::CommandCategory::View;
        desc.riskTier = quesail::ui::CommandRiskTier::ReadOnly;
        desc.aiCallable = true;
        desc.execute = [this] {
            if (auto *sidebar = findChild<QAction *>(QStringLiteral("menuConnectionResources")))
                sidebar->toggle();
        };
        commandRegistry_->registerCommand(std::move(desc));
    }

    connect(bar, &quesail::ui::TopUtilityToolbar::updateRequested, this, [this] {
        openUpdateCenter(0);
    });
    connect(bar, &quesail::ui::TopUtilityToolbar::tasksRequested, this, [this] {
        if (taskCenter_)
            taskCenter_->show();
    });
    connect(bar, &quesail::ui::TopUtilityToolbar::queryLibraryRequested, this,
            [this, lastTabBeforeLibrary = QPointer<QWidget>{}]() mutable {
                if (!tabs_) {
                    openQueryLibrary();
                    return;
                }
                QWidget *current = tabs_->currentWidget();
                if (current && current->objectName() == QLatin1String("queryLibrary")) {
                    if (lastTabBeforeLibrary && lastTabBeforeLibrary != current) {
                        const int prevIdx = tabs_->indexOf(lastTabBeforeLibrary);
                        if (prevIdx >= 0) {
                            tabs_->setCurrentIndex(prevIdx);
                            return;
                        }
                    }
                    for (int i = 0; i < tabs_->count(); ++i) {
                        QWidget *w = tabs_->widget(i);
                        if (w && w != current && w->objectName() != QLatin1String("queryLibrary")) {
                            tabs_->setCurrentIndex(i);
                            return;
                        }
                    }
                    if (auto *pane = dynamic_cast<WorkspacePane *>(current))
                        requestCloseWorkspaceTab(pane);
                    return;
                }
                lastTabBeforeLibrary = current;
                for (int i = 0; i < tabs_->count(); ++i) {
                    if (QWidget *w = tabs_->widget(i); w && w->objectName() == QLatin1String("queryLibrary")) {
                        tabs_->setCurrentIndex(i);
                        return;
                    }
                }
                openQueryLibrary();
            });
    connect(bar, &quesail::ui::TopUtilityToolbar::scriptRepoRequested, this, [this] {
        toggleScriptRepoDock();
    });
    connect(bar, &quesail::ui::TopUtilityToolbar::historyRequested, this, [this] {
        openQueryHistory();
    });
    connect(bar, &quesail::ui::TopUtilityToolbar::themeMenuRequested, this, [this](QToolButton *anchor) {
        if (!themeMenu_ || !anchor)
            return;
        const QSize sz = themeMenu_->sizeHint();
        const QPoint bottomRight = anchor->mapToGlobal(QPoint(anchor->width(), anchor->height() + 4));
        QPoint pos(bottomRight.x() - sz.width(), bottomRight.y());
        if (const auto *screen = anchor->screen()) {
            const QRect avail = screen->availableGeometry().adjusted(4, 4, -4, -4);
            pos.setX(qBound(avail.left(), pos.x(), qMax(avail.left(), avail.right() - sz.width())));
            pos.setY(qBound(avail.top(), pos.y(), qMax(avail.top(), avail.bottom() - sz.height())));
        }
        themeMenu_->popup(pos);
    });
    connect(bar, &quesail::ui::TopUtilityToolbar::githubRequested, this, [] {
        QDesktopServices::openUrl(QUrl(QStringLiteral("https://github.com/duhbbx/Quesail")));
    });
    connect(bar, &quesail::ui::TopUtilityToolbar::settingsRequested, this, [this] {
        showSettings();
    });

    if (tabs_) {
        connect(tabs_, &QTabWidget::currentChanged, this, [this](int) {
            syncTopUtilityBarState();
        });
    }
    if (tasks_) {
        connect(tasks_, &quesail::BackgroundTasks::changed, this, [this](const QString &) {
            syncTopUtilityBarState();
        });
        connect(tasks_, &quesail::BackgroundTasks::finished, this,
                [this](const QString &, const quesail::TaskResult &) {
                    syncTopUtilityBarState();
                });
    }
    if (updatesController_ && updatesController_->service()) {
        auto *svc = updatesController_->service();
        connect(svc, &quesail::UpdateService::stateChanged, this, [this] {
            syncTopUtilityBarState();
        });
        connect(svc, &quesail::UpdateService::appUpdateReadyToRestart, this,
                [this](const QString &, const QString &) {
                    syncTopUtilityBarState();
                });
    }
    syncTopUtilityBarState();
}

void MainWindow::setScriptRepoDockVisible(bool visible) {
    if (visible && !scriptRepoDock_)
        ensureScriptRepoDock();
    if (!scriptRepoDock_)
        return;
    QPointer<ScriptRepoDock> dockGuard(scriptRepoDock_);
    auto refreshAfterOpen = [dockGuard, visible] {
        if (visible && dockGuard && dockGuard->scriptRepos())
            dockGuard->scriptRepos()->refreshIfStale(3000);
    };
    if (auto *s = findChild<QSplitter *>(QStringLiteral("workspaceSplitter"))) {
        quesail::ui::animateSplitterPane(s, s->indexOf(scriptRepoDock_), visible, 300, refreshAfterOpen);
    } else {
        scriptRepoDock_->setVisible(visible);
        refreshAfterOpen();
    }
    if (quickEntries_ && quickEntries_->utilityBar())
        quickEntries_->utilityBar()->setScriptRepoActive(visible);
}

void MainWindow::toggleScriptRepoDock() {
    setScriptRepoDockVisible(!scriptRepoDock_ || scriptRepoDock_->isHidden());
}

void MainWindow::syncTopUtilityBarState() {
    auto *bar = quickEntries_ ? quickEntries_->utilityBar() : nullptr;
    if (!bar)
        return;
    QWidget *current = tabs_ ? tabs_->currentWidget() : nullptr;
    const bool isLibrary = current && current->objectName() == QLatin1String("queryLibrary");
    const bool isHistory = qobject_cast<QueryHistoryPane *>(current) != nullptr;
    const bool isScriptRepoOpen = scriptRepoDock_ && !scriptRepoDock_->isHidden();
    const bool isAiOpen = aiAssistant_ && !aiAssistant_->isHidden();
    const int activeTasks = tasks_ ? tasks_->activeCount() : 0;

    const auto *sidebarAct = findChild<QAction *>(QStringLiteral("menuConnectionResources"));
    const bool isNavVisible = sidebarAct ? sidebarAct->isChecked() : (navigation_ && !navigation_->isHidden());
    bar->setNavigationSidebarActive(isNavVisible);
    if (tabs_)
        tabs_->setNavigationSidebarVisible(isNavVisible);
    bar->setQueryLibraryActive(isLibrary);
    bar->setHistoryActive(isHistory);
    bar->setScriptRepoActive(isScriptRepoOpen);
    bar->setAiActive(isAiOpen);
    bar->setTasksActive(activeTasks > 0, activeTasks);
    if (updatesController_ && updatesController_->service()) {
        auto *svc = updatesController_->service();
        bar->setUpdateBadge(svc->readyCount(), svc->totalAvailableCount());
    }
}

QStringList MainWindow::activeScriptSearchRoots() const {
    QStringList roots;
    if (scriptRepoDock_ && scriptRepoDock_->scriptRepos()) {
        const QString active = scriptRepoDock_->scriptRepos()->activeRepoPath();
        if (!active.isEmpty())
            roots.append(active);
    }
    const auto mounted = loadMountedGitRepos(dataDirectory_);
    for (const auto &repo : mounted) {
        if (!repo.path.isEmpty() && !roots.contains(repo.path))
            roots.append(repo.path);
    }
    return roots;
}

void MainWindow::bindQueryPaneScriptIncludes(QueryPane *pane) {
    if (!pane || !pane->editor)
        return;
    QPointer<QueryPane> guarded(pane);
    pane->editor->setScriptIncludeProvider([this, guarded] {
        const QString curPath = guarded ? guarded->script.path : QString();
        return quesail::listAvailableScriptIncludePaths(curPath, activeScriptSearchRoots());
    });
    const auto openAbsScript = [this](const QString &absPath) {
        if (absPath.isEmpty())
            return;
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *q = qobject_cast<QueryPane *>(tabs_->widget(i));
                q && QDir::cleanPath(q->script.path) == QDir::cleanPath(absPath)) {
                tabs_->setCurrentIndex(i);
                return;
            }
        }
        const QString repo = quesail::findGitRepoRoot(absPath);
        const QString rel = repo.isEmpty() ? QString() : QDir::fromNativeSeparators(QDir(repo).relativeFilePath(absPath));
        const auto *pc = ProjectScopeController::findOn(this);
        const auto scopedProfiles = (pc && !pc->activeProjectId().isEmpty()) ? pc->visibleProfiles() : profiles_;
        auto t = resolveRepoScriptTarget(
            dataDirectory_, repo, absPath, rel, scopedProfiles,
            connection_->currentData().toString(), {}, {});
        if (t.profileId.isEmpty() && scopedProfiles.size() != profiles_.size()) {
            t = resolveRepoScriptTarget(
                dataDirectory_, repo, absPath, rel, profiles_,
                connection_->currentData().toString(), {}, {});
        }
        newQuery({}, t.profileId, t.database, quesail::WorkspaceTabKind::Query, t.schema, true);
        if (auto *qp = currentPane())
            qp->openScriptFile(absPath);
    };
    connect(pane->editor, &SqlEditor::scriptIncludeOpenRequested, this,
            [this, guarded, openAbsScript](const QString &target, bool preferCurrentDir) {
                const QString curPath = guarded ? guarded->script.path : QString();
                const QString resolved = quesail::resolveEditorScriptIncludePath(
                    target, curPath, activeScriptSearchRoots(), preferCurrentDir);
                if (resolved.isEmpty()) {
                    showError(quesail::trText(QStringLiteral("无法定位引用脚本")),
                              quesail::trText(QStringLiteral("未找到脚本文件：%1")).arg(target));
                    return;
                }
                openAbsScript(resolved);
            });
    connect(pane->editor, &SqlEditor::previewExpandedScriptRequested, this,
            [this, guarded, openAbsScript] {
                if (!guarded || !guarded->editor)
                    return;
                quesail::EditorScriptIncludeOptions opts;
                opts.currentScriptPath = guarded->script.path;
                opts.searchRoots = activeScriptSearchRoots();
                const auto prof = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [pid = guarded->profileId](const auto &p) { return p.id == pid; });
                if (prof != profiles_.cend())
                    opts.dialect = quesail::connectionScriptDialect(*prof);
                const QString profileId = guarded->profileId;
                const QString dbName = guarded->database;
                const QString storePath = quesail::localStorePath(dataDirectory_);
                const auto snippetFn = [storePath, profileId, dbName](const QString &s) {
                    return expandStoredQuerySnippets(storePath, profileId, dbName, s);
                };
                const auto openNewTabFn = [this, profileId, dbName](const QString &expandedSql) {
                    newQuery(expandedSql, profileId, dbName, quesail::WorkspaceTabKind::Query, {}, true);
                };
                quesail::ui::showExpandedScriptPreviewDialog(
                    this, guarded->editor->toPlainText(), opts, guarded->editor->highlightDialect(),
                    snippetFn, openAbsScript, openNewTabFn);
            });
}


void MainWindow::openQuickJump() {
    QList<quesail::QuickJumpEntry> entries;
    QHash<QString, QPair<QString, quesail::CatalogNode>> jumpTargets;

    for (int i = 0; i < tabs_->count(); ++i) {
        quesail::QuickJumpEntry entry;
        entry.kind = quesail::QuickJumpKind::Tab;
        entry.id = QStringLiteral("tab:%1").arg(i);
        entry.title = tabs_->tabText(i);
        entry.subtitle = tabs_->tabToolTip(i);
        entry.tabIndex = i;
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i)))
            entry.connectionId = pane->profileId;
        entries.push_back(std::move(entry));
    }

    QHash<QString, const quesail::ConnectionProfile *> profileById;
    profileById.reserve(profiles_.size());
    for (const auto &profile : profiles_) {
        profileById.insert(profile.id, &profile);
        quesail::QuickJumpEntry entry;
        entry.kind = quesail::QuickJumpKind::Connection;
        entry.id = QStringLiteral("conn:%1").arg(profile.id);
        entry.title = profile.name;
        entry.subtitle = quesail::databaseKindName(profile.driver);
        if (!profile.database.isEmpty())
            entry.subtitle += QStringLiteral(" · ") + profile.database;
        entry.connectionId = profile.id;
        entries.push_back(std::move(entry));
    }

    if (metadata_) {
        constexpr int maxCachedJumpObjects = 5000;
        int cachedCount = 0;
        QSet<QString> seenObjects;
        const auto snapshots = metadata_->cachedSnapshots();
        for (const auto &snapshot : snapshots) {
            if (!snapshot)
                continue;
            const auto *profile = profileById.value(snapshot->profileId, nullptr);
            const QString connName = profile ? profile->name : snapshot->profileId;
            for (const auto &obj : snapshot->objects) {
                std::optional<quesail::QuickJumpKind> kind;
                if (obj.kind == QLatin1String("table") || obj.kind == QLatin1String("materializedView"))
                    kind = quesail::QuickJumpKind::Table;
                else if (obj.kind == QLatin1String("view"))
                    kind = quesail::QuickJumpKind::View;
                else if (obj.kind == QLatin1String("procedure") || obj.kind == QLatin1String("function") ||
                         obj.kind == QLatin1String("package") || obj.kind == QLatin1String("packageBody") ||
                         obj.kind == QLatin1String("trigger"))
                    kind = quesail::QuickJumpKind::Routine;
                if (!kind)
                    continue;

                const QString objDatabase = obj.database.isEmpty() ? snapshot->database : obj.database;
                const QString objSchema = obj.schema.isEmpty() ? snapshot->schema : obj.schema;
                const QString dedup = snapshot->profileId + QChar('\x1f') + obj.kind + QChar('\x1f') +
                                      objDatabase + QChar('\x1f') + objSchema + QChar('\x1f') + obj.name;
                if (seenObjects.contains(dedup))
                    continue;
                seenObjects.insert(dedup);

                quesail::CatalogNode node;
                node.kind = obj.kind;
                node.name = obj.name;
                node.object = obj.name;
                node.database = objDatabase;
                node.schema = objSchema;
                node.key = obj.key;

                const QString targetId = QStringLiteral("obj:%1").arg(cachedCount);
                jumpTargets.insert(targetId, {snapshot->profileId, std::move(node)});

                quesail::QuickJumpEntry entry;
                entry.kind = *kind;
                entry.id = targetId;
                entry.title = obj.name;
                QStringList parts;
                if (!connName.isEmpty())
                    parts << connName;
                if (!objDatabase.isEmpty())
                    parts << objDatabase;
                if (!objSchema.isEmpty())
                    parts << objSchema;
                entry.subtitle = parts.join(QStringLiteral(" · "));
                entry.connectionId = snapshot->profileId;
                entry.schema = objSchema;
                entry.objectName = obj.name;
                entries.push_back(std::move(entry));

                if (++cachedCount >= maxCachedJumpObjects)
                    break;
            }
            if (cachedCount >= maxCachedJumpObjects)
                break;
        }
    }

    if (auto *pc = ProjectScopeController::findOn(this)) {
        pc->augmentQuickJumpEntries(entries, [pc](const QString &pid) { pc->switchToProject(pid); });
    }
    quesail::QuickJumpDialog dialog(entries, this);
    connect(&dialog, &quesail::QuickJumpDialog::sqlEntryActivated, this,
            [this](const QString &sql, const quesail::QuickJumpEntry &entry) {
                if (auto *qp = qobject_cast<QueryPane *>(tabs_->currentWidget())) {
                    if (qp->editor && !qp->editor->isReadOnly()) {
                        qp->editor->textCursor().insertText(sql);
                        return;
                    }
                }
                newQuery(sql, entry.connectionId);
            });
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto chosen = dialog.selectedEntry();
    if (!chosen)
        return;

    switch (chosen->kind) {
    case quesail::QuickJumpKind::Action:
    case quesail::QuickJumpKind::History:
    case quesail::QuickJumpKind::Snippet:
        break;
    case quesail::QuickJumpKind::Tab:
        if (chosen->tabIndex >= 0 && chosen->tabIndex < tabs_->count())
            tabs_->setCurrentIndex(chosen->tabIndex);
        break;
    case quesail::QuickJumpKind::Connection:
        if (auto *item = navigation_->connectionItem(chosen->connectionId)) {
            navigation_->selectItem(item, true);
            if (!service_.isConnected(chosen->connectionId))
                navigation_->openConnection(item);
        }
        break;
    case quesail::QuickJumpKind::Table:
    case quesail::QuickJumpKind::View:
    case quesail::QuickJumpKind::Routine: {
        const auto targetIt = jumpTargets.constFind(chosen->id);
        if (targetIt == jumpTargets.cend())
            break;
        const QString &profileId = targetIt->first;
        const quesail::CatalogNode &node = targetIt->second;
        const auto *profile = profileById.value(profileId, nullptr);
        if (!profile)
            break;
        if (chosen->kind == quesail::QuickJumpKind::Routine) {
            if (quesail::supportsSourceDesign(profile->driver, node))
                openSource(profileId, node, true);
            else
                showObjectProperties(profileId, node);
            break;
        }
        if (quesail::supportsDataBrowsing(profile->driver)) {
            if (service_.operationBusy()) {
                status_->setText(QStringLiteral("请等待当前操作完成"));
                break;
            }
            createDataPane(*profile, node)->requestRefresh();
        } else if (chosen->kind == quesail::QuickJumpKind::View &&
                   quesail::supportsSourceDesign(profile->driver, node)) {
            openSource(profileId, node, true);
        } else {
            openTableDesigner(profileId, node, true);
        }
        break;
    }
    }
}

