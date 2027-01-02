#include "quesail/database_sql.hpp"
#include "quesail/i18n.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "query_pane_dialect_bar.hpp"
#include "quesail/spark_catalog.hpp"
#include "query_session_controller.hpp"
#include "quesail/session_language_sync.hpp"
#include "quesail/expired_password.hpp"
#include "connection_controller.hpp"
#include "query_pane.hpp"
#include "query_parameter_dialog.hpp"
#include "grid_fk_peek.hpp"
#include "quesail/sql_script_includes.hpp"
#include "quesail/sql_param_template.hpp"
#include "application_settings_editor_prefs.hpp"
#include "quesail/operation_timing.hpp"
#include "ui_hang_watchdog.hpp"
#include "query_pane_cql_bar.hpp"
#include "quesail/query_service.hpp"
#include "quesail/read_only_guard.hpp"
#include "read_only_guard_dialog.hpp"

#include "message_dialog.hpp"
#include <QDateTime>
#include <QRunnable>
#include <QScopeGuard>
#include <QTabWidget>
#include <QTextBlock>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {
const auto localResultSessionPrefix = QStringLiteral("local-result:");

quesail::ImpactQueryTrace previewMessages(QPointer<QueryPane> pane, bool live) {
    return [pane, live](int index, quesail::ImpactQueryKind kind, const QString& sql) {
        if (!pane) return;
        pane->messages->appendSql(quesail::trText(QString("%1 · 第 %2 条 · %3"))
            .arg(live ? "编辑时预查" : "执行前预查").arg(index + 1)
            .arg(kind == quesail::ImpactQueryKind::MatchingRows ? "匹配行数" : "目标总行数"), sql);
    };
}
}

QuerySessionController::QuerySessionController(
    quesail::QueryService &service, ConnectionController &connections,
    const QVector<quesail::ConnectionProfile> &profiles, QTabWidget &tabs,
    WorkspaceAccess workspace, const quesail::QuerySafetyPolicy& safetyPolicy,
    const int &queryStatementLimit, const bool &allowExplicitColumnQueryEditing, QWidget *owner)
    : QObject(owner), service_(service), connections_(connections), profiles_(profiles),
      tabs_(tabs), workspace_(std::move(workspace)), owner_(owner), safetyPolicy_(safetyPolicy),
      queryStatementLimit_(queryStatementLimit), allowExplicitColumnQueryEditing_(allowExplicitColumnQueryEditing),
      safety_(this) {
    parameterChecks_.setMaxThreadCount(2);
    liveSafetyTimer_.setSingleShot(true);
    connect(&liveSafetyTimer_, &QTimer::timeout, this, &QuerySessionController::checkLiveSafety);
    connect(&tabs_, &QTabWidget::currentChanged, this, &QuerySessionController::refreshLiveSafety);
    connect(&service_, &quesail::QueryService::previewReady, this,
            [this](const QString &sessionId, const quesail::QueryResult &batch) {
        enqueueQueryPreview(sessionId, batch);
    });
    connect(&service_, &quesail::QueryService::statementProgress, this,
            [this](const quesail::StatementExecutionProgress &progress) {
        const auto request = pending_.constFind(progress.sessionId);
        if (request == pending_.cend() || !request->pane || request->pane->sessionId != progress.sessionId)
            return;
        request->pane->onStatementProgress(progress);
        if (progress.completed && request->pane->editor && request->pane->editor->document() &&
            request->source.document == request->pane->editor->document() &&
            request->source.revision == request->pane->editor->document()->revision() &&
            progress.end > progress.begin) {
            const int line = request->pane->editor->resolveStatementAnchorLine(
                request->source.start + progress.begin, request->source.start + progress.end);
            if (!progress.succeeded && !progress.cancelled && !progress.error.isEmpty())
                request->pane->editor->setStatementExecutionError(line, progress.error);
            else if (progress.succeeded)
                request->pane->editor->clearStatementExecutionErrorAtLine(line);
        }
    });
    connect(&service_, &quesail::QueryService::completed,
            this, &QuerySessionController::complete);
    connect(&service_, &quesail::QueryService::resultSourcesReady, this,
            [this](const quesail::QueryResultSourcesUpdate &update) {
        if (update.sessionId.isEmpty() || latestExecutionId_.value(update.sessionId) != update.executionId)
            return;
        for (int i = 0; i < tabs_.count(); ++i) {
            if (auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
                pane && pane->sessionId == update.sessionId && !pane->executing) {
                pane->applyDeferredResultSources(update.resultDataSources, update.dataSource);
                break;
            }
        }
    });
}

QuerySessionController::~QuerySessionController() {
    if (liveSafetyCancel_) liveSafetyCancel_->store(true);
    for (const auto& stop : safetyReviews_) stop->store(true);
    for (const auto& timer : previewTimers_) {
        if (timer) {
            timer->stop();
            timer->deleteLater();
        }
    }
    previewTimers_.clear();
    bufferedPreviews_.clear();
}

void QuerySessionController::enqueueQueryPreview(const QString &sessionId, const quesail::QueryResult &batch) {
    const auto request = pending_.constFind(sessionId);
    if (request == pending_.cend() || !request->pane || request->pane->sessionId != sessionId) {
        discardBufferedPreview(sessionId);
        return;
    }
    if (request->pane->hasQueryPreview()) {
        request->pane->showQueryPreview(batch);
        return;
    }
    auto &buf = bufferedPreviews_[sessionId];
    if (buf.rows.isEmpty() || buf.columns != batch.columns) {
        buf = batch;
    } else {
        buf.rows += batch.rows;
        buf.cachedBytes += batch.cachedBytes;
    }
    if (buf.rows.size() >= 128) {
        flushBufferedPreview(sessionId);
        return;
    }
    if (!previewTimers_.contains(sessionId)) {
        auto *timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, sessionId] {
            flushBufferedPreview(sessionId);
        });
        previewTimers_.insert(sessionId, timer);
        timer->start(50);
    }
}

void QuerySessionController::flushBufferedPreview(const QString &sessionId) {
    if (auto timer = previewTimers_.take(sessionId)) {
        timer->stop();
        timer->deleteLater();
    }
    const quesail::QueryResult batch = bufferedPreviews_.take(sessionId);
    if (batch.rows.isEmpty())
        return;
    const auto request = pending_.constFind(sessionId);
    if (request == pending_.cend() || !request->pane || request->pane->sessionId != sessionId)
        return;
    const bool first = !request->pane->hasQueryPreview();
    request->pane->showQueryPreview(batch);
    if (first)
        quesail::recordOperationTiming(quesail::TimedOperation::QueryFirstRows, request->submitted.elapsed());
}

void QuerySessionController::discardBufferedPreview(const QString &sessionId) {
    if (auto timer = previewTimers_.take(sessionId)) {
        timer->stop();
        timer->deleteLater();
    }
    bufferedPreviews_.remove(sessionId);
}

const quesail::ConnectionProfile *QuerySessionController::profileFor(const QString &id) const {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
        [&](const auto &profile) { return profile.id == id; });
    return found == profiles_.cend() ? nullptr : &*found;
}

void QuerySessionController::bind(QueryPane &pane) {
    connect(pane.editor, &SqlEditor::textChanged, this, [this, &pane] {
        if (tabs_.currentWidget() == &pane) refreshLiveSafety();
    });
    connect(&pane, &QueryPane::contextChangeRequested, this, &QuerySessionController::refreshLiveSafety);
    connect(&pane, &QObject::destroyed, this, [this, key = &pane] {
        cancelSafety(key);
    });
    connect(&pane, &QueryPane::runRequested, this, [this, &pane] { runEditor(pane); });
    connect(&pane, &QueryPane::analyzeRequested, this, [this, &pane] { analyzeEditor(pane); });
    connect(&pane, &QueryPane::runStatementRequested, this, [this, &pane] {
        if (!profileFor(pane.profileId))
            return;
        runAtCursor(pane);
    });
    if (pane.kind == quesail::WorkspaceTabKind::Query && pane.editor) {
        pane.editor->setStatementGutterEnabled(true);
        connect(pane.editor, &SqlEditor::statementRunRequested, this, [this, &pane](int documentOffset) {
            if (!pane.allowSqlAction() || !profileFor(pane.profileId))
                return;
            if (pane.editor && pane.editor->document()) {
                QTextCursor cur(pane.editor->document());
                const int maxPos = qMax(0, pane.editor->document()->characterCount() - 1);
                cur.setPosition(qBound(0, documentOffset, maxPos));
                pane.editor->setTextCursor(cur);
            }
            runAtCursor(pane);
        });
    }
    connect(&pane, &QueryPane::transactionRequested, this,
            [this, &pane](quesail::TransactionAction action) { submit(pane, {}, Mode::Run, -1, action); });
    connect(&pane, &QueryPane::explainRequested, this,
            [this, &pane](const QString &sql, int begin) { submit(pane, sql, Mode::Explain, begin); });
    connect(&pane, &QueryPane::loadNextCursorPageRequested, this,
            [this, &pane](const QString &sql, const QByteArray &cursor) {
                pane.setProperty("quesailPendingPageCursor", cursor);
                submit(pane, sql, Mode::Run, -1);
            });
    connect(&pane, &QueryPane::stopRequested, this, [this, &pane] {
        cancel(pane);
        emit statusChanged("正在停止…");
    });
    connect(&pane, &QueryPane::autoCommitChanged, this, &QuerySessionController::activityChanged);
}

void QuerySessionController::run(QueryPane &pane, const QString &sql, int documentStart) {
    submit(pane, sql, Mode::Run, documentStart);
}

void QuerySessionController::AuthorizedSql::finish(const QString &state, const QString &detail,
                                                   const QJsonObject &receipt) {
    if (auto notify = std::exchange(finished, {}))
        notify(state, detail, receipt);
}

bool QuerySessionController::authorized(const Authorization &authorization, const QueryPane &pane,
                                        const QString &sql) const {
    const auto *profile = profileFor(pane.profileId);
    try {
        return profile && !profile->readOnly && pane.editor->toPlainText() == sql &&
            connections_.sshEnvironment(*profile) != quesail::SshEnvironment::Production &&
            authorization->allowed(*profile, quesail::metadataDatabase(*profile, pane.database), pane.schema);
    } catch (const std::exception &) {
        return false;
    }
}

void QuerySessionController::runAuthorizedSql(QueryPane &pane, const QString &sql, SqlPermission allowed,
                                             SqlFinished finished, bool atomicScript) {
    // Pass the exact displayed SQL. Editor snippets and parameter expansion can change the approved text.
    auto *document = pane.editor->document();
    dispatch(pane, sql, Mode::Run, quesail::TransactionAction::None,
             {document, document->revision(), 0, int(sql.size())}, {},
             std::make_shared<AuthorizedSql>(AuthorizedSql{std::move(allowed), std::move(finished), atomicScript}));
}

void QuerySessionController::runAtCursor(QueryPane &pane) {
    try {
        int begin = 0;
        QString hint;
        const auto statement = pane.statementAtCursor(&begin, &hint);
        if (statement.isEmpty())
            emit statusChanged(hint.isEmpty() ? quesail::trText("当前位置没有可运行的 SQL") : hint);
        else
            run(pane, statement, begin);
    } catch (const std::exception &error) {
        emit errorOccurred("SQL 无法执行", QString::fromUtf8(error.what()));
    }
}

void QuerySessionController::runEditor(QueryPane &pane) {
    if (!pane.allowSqlAction())
        return;
    const auto cursor = pane.editor->textCursor();
    if (!cursor.hasSelection() && pane.defaultQueryRunCurrent() &&
        pane.kind == quesail::WorkspaceTabKind::Query) {
        runAtCursor(pane);
        return;
    }
    run(pane, pane.editor->selectedSqlOrAll(), cursor.hasSelection() ? cursor.selectionStart() : 0);
}

void QuerySessionController::analyzeEditor(QueryPane &pane) {
    if (pane.kind == quesail::WorkspaceTabKind::Query && pane.allowSqlAction())
        submit(pane, pane.editor->selectedSqlOrAll(), Mode::Analyze);
}

void QuerySessionController::submit(QueryPane &pane, const QString &sql, Mode mode, int documentStart,
                                    quesail::TransactionAction action) {
    if (pane.editingResultRows()) {
        if (pane.hasResultEdits() || pane.committingResultEdits()) {
            emit statusChanged("请先结束查询结果编辑再运行 SQL。");
            return;
        }
        pane.closeCleanResultEditor();
    }
    if (pane.executing || safetyReviews_.contains(&pane) || pane.property("bindingQueryParameters").toBool()) {
        emit statusChanged("此标签正在准备或执行查询");
        return;
    }
    QueryMessageSource source;
    if (documentStart >= 0) {
        auto* document = pane.editor->document();
        source = {document, document->revision(), documentStart, int(sql.size())};
    }
    const auto* profile = profileFor(pane.profileId);
    const QPointer<QueryPane> fkPane(&pane);
    quesail::ui::installQueryPaneFkPeekBackend(&pane, {
        [this, fkPane]() -> std::optional<quesail::ConnectionProfile> {
            if (!fkPane) return std::nullopt;
            if (const auto *p = profileFor(fkPane->profileId)) return *p;
            return std::nullopt;
        },
        [this, fkPane](const quesail::FkJumpTarget &target, const QVariant &val,
                       quesail::ui::FkInlinePreviewPopup::FetchDoneCallback done) {
            if (!fkPane) { if (done) done({}, {}); return; }
            const auto *p = profileFor(fkPane->profileId);
            if (!p) { if (done) done({}, {}); return; }
            quesail::CatalogNode dest;
            dest.kind = QStringLiteral("table");
            dest.database = fkPane->database;
            dest.schema = target.targetSchema.isEmpty() ? fkPane->schema : target.targetSchema;
            dest.name = dest.object = dest.key = target.targetTable;
            quesail::DataPageRequest req;
            req.node = dest;
            req.pageSize = 1;
            req.filters = {{target.targetColumn, quesail::DataFilter::Equal, val.toString()}};
            const QString rid = QStringLiteral("qfk-peek-%1").arg(QUuid::createUuid().toString(QUuid::Id128));
            auto conn = std::make_shared<QMetaObject::Connection>();
            *conn = connect(&service_, &quesail::QueryService::dataPageCompleted, fkPane,
                            [rid, conn, done = std::move(done)](const QString &id, const quesail::DataPageResult &res) {
                                if (id != rid) return;
                                QObject::disconnect(*conn);
                                if (done) done(res.result, res.error);
                            });
            if (!service_.dataPage(*p, req, rid)) {
                QObject::disconnect(*conn);
                if (done) done({}, {});
            }
        },
        [fkPane](const quesail::FkJumpTarget &target, const QVariant &) {
            if (fkPane && fkPane->editor)
                emit fkPane->editor->objectNavigationRequested(target.targetSchema, target.targetTable, false, QStringLiteral("table"));
        },
    });
    const bool templates = profile && quesail::mayHaveQueryTemplates(profile->driver, sql);
    const bool hasIncludes = profile && quesail::mayHaveEditorScriptIncludes(sql);
    const bool hasTplParams = profile && quesail::hasTemplateSqlParameters(sql);
    if (!profile || (mode == Mode::Analyze && !templates && !hasIncludes) || action != quesail::TransactionAction::None ||
        (!templates && !hasIncludes && !hasTplParams && !quesail::mayHaveQueryParameters(profile->driver, sql)) || workspace_.closingTabs() ||
        pane.property("closingWorkspace").toBool() || service_.operationBusy()) {
        dispatch(pane, sql, mode, action, source);
        return;
    }
    const auto id = pane.profileId;
    const auto session = pane.sessionId;
    const auto database = pane.database;
    const auto schema = pane.schema;
    const auto kind = profile->driver;
    const auto catalogDatabase = database.isEmpty() ? profile->database : database;
    const auto effectiveProfile = quesail::profileWithSqlDialectOverride(
        *profile, quesail::currentQueryDialectOverride(&pane));
    const auto lexicalDialect = quesail::connectionScriptDialect(effectiveProfile);
    const auto versions = quesail::compilerServerVersions(effectiveProfile);
    auto metadata = workspace_.metadata ? workspace_.metadata(*profile, pane) : quesail::MetadataSnapshotPtr{};
    const QPointer<QueryPane> guarded(&pane);
    pane.setProperty("bindingQueryParameters", true);
    emit statusChanged(hasIncludes ? "正在展开引用脚本并检查 SQL 参数"
                       : templates ? "正在展开片段并检查 SQL 参数…"
                                   : "正在检查 SQL 参数…");
    const auto expand = workspace_.expandSnippets;
    const auto currentScriptPath = pane.script.path;
    const auto searchRoots = workspace_.scriptSearchRoots ? workspace_.scriptSearchRoots() : QStringList{};
    const auto paramSettings = workspace_.paramSubstitution ? workspace_.paramSubstitution() : SqlParamSubstitutionSettings{};
    const auto paramPolicy = effectiveSqlParamPolicy(paramSettings, kind);
    const quesail::SqlTemplateScanOptions tplScanOpts{paramPolicy.colon, paramPolicy.mustache, paramPolicy.dollarBrace};
    parameterChecks_.start(QRunnable::create([this, guarded, inputSql = sql, expand, templates, hasIncludes,
                                              currentScriptPath, searchRoots, id, session, database, schema,
                                              kind, catalogDatabase, metadata, lexicalDialect, versions, mode, action, source,
                                              paramSettings, paramPolicy, tplScanOpts] {
        quesail::QueryParameterPlan plan;
        QString sql = inputSql;
        auto resolvedSource = source;
        QString error;
        try {
            if (hasIncludes) {
                quesail::EditorScriptIncludeOptions includeOpts;
                includeOpts.currentScriptPath = currentScriptPath;
                includeOpts.searchRoots = searchRoots;
                includeOpts.dialect = lexicalDialect;
                sql = quesail::expandEditorScriptIncludes(sql, includeOpts).sql;
            }
            const bool hasTemplatesNow = templates || quesail::mayHaveQueryTemplates(kind, sql);
            if (hasTemplatesNow && expand && quesail::isMySqlFamily(kind))
                sql = expand(id, catalogDatabase, sql);
            if (paramSettings.enabled && (paramPolicy.positional || paramPolicy.colon || paramPolicy.mustache || paramPolicy.dollarBrace)) {
                auto candidatePlan = quesail::inspectQueryParameters(kind, sql, catalogDatabase, schema, metadata, lexicalDialect, versions);
                bool anyBlocked = false;
                for (const auto &param : candidatePlan.parameters) {
                    const QString &nm = param.name;
                    const bool isPos = nm.startsWith(QLatin1Char('?')) || (nm.startsWith(QLatin1Char('$')) && !nm.startsWith(QLatin1String("${")));
                    const bool isCol = nm.startsWith(QLatin1Char(':'));
                    const bool isMust = nm.startsWith(QLatin1String("{{"));
                    const bool isDollar = nm.startsWith(QLatin1String("${"));
                    if ((isPos && !paramPolicy.positional) || (isCol && !paramPolicy.colon) ||
                        (isMust && !paramPolicy.mustache) || (isDollar && !paramPolicy.dollarBrace)) {
                        anyBlocked = true;
                        break;
                    }
                }
                if (!anyBlocked) {
                    plan = std::move(candidatePlan);
                    if (hasTemplatesNow) sql = quesail::nativeQueryParameterSql(kind,sql,plan);
                }
            }
            if (sql != inputSql) resolvedSource = {}; // Expanded offsets do not map directly to the editor.
        } catch (const std::exception& failure) {
            error = QString::fromUtf8(failure.what());
        }
        QMetaObject::invokeMethod(this, [this, guarded, sql, id, session, database, schema, kind, mode, action,
                                        plan = std::move(plan), error, source = resolvedSource,
                                        paramSettings, paramPolicy, tplScanOpts] {
            if (!guarded) return;
            const auto reset = qScopeGuard([guarded] {
                if (guarded) guarded->setProperty("bindingQueryParameters", false);
            });
            const auto valid = [&] {
                if (!guarded || workspace_.closingTabs() || guarded->property("closingWorkspace").toBool())
                    return false;
                const auto* activeProfile = profileFor(id);
                return activeProfile && activeProfile->driver == kind && guarded->profileId == id &&
                    guarded->sessionId == session && guarded->database == database && guarded->schema == schema;
            };
            if (!valid()) {
                emit statusChanged("查询上下文已变化，请重新运行");
                return;
            }
            if (!error.isEmpty()) {
                emit statusChanged("SQL 模板与参数检查失败");
                emit errorOccurred("无法准备 SQL 模板与参数", error);
                return;
            }
            QVector<quesail::BoundQueryStatement> bindings;
            QString finalSql = sql;
            QueryMessageSource finalSource = source;
            if (paramSettings.enabled && !plan.parameters.isEmpty()) {
                if (mode == Mode::Explain && plan.statements.size() != 1) {
                    emit errorOccurred("无法查看执行计划", "请选择一条语句再查看执行计划");
                    return;
                }
                const auto values = quesail::ui::promptQueryParameters(owner_, plan.parameters);
                if (!values) {
                    emit statusChanged("已取消 SQL 执行");
                    return;
                }
                if (!valid()) {
                    emit statusChanged("查询上下文已变化，请重新运行");
                    return;
                }
                try {
                    bindings = quesail::bindQueryParameters(plan, *values);
                } catch (const std::exception& failure) {
                    emit errorOccurred("无法绑定 SQL 参数", QString::fromUtf8(failure.what()));
                    return;
                }
            } else if (paramSettings.enabled &&
                       (paramPolicy.colon || paramPolicy.mustache || paramPolicy.dollarBrace) &&
                       quesail::hasTemplateSqlParameters(sql, tplScanOpts)) {
                const auto tplParams = quesail::scanTemplateSqlParameters(sql, tplScanOpts);
                if (!tplParams.isEmpty()) {
                    const auto tplRes = quesail::ui::promptTemplateSqlParameters(owner_, kind, sql, tplParams, tplScanOpts);
                    if (!tplRes) {
                        emit statusChanged("已取消 SQL 执行");
                        return;
                    }
                    if (!valid()) {
                        emit statusChanged("查询上下文已变化，请重新运行");
                        return;
                    }
                    finalSql = tplRes->renderedSql;
                    finalSource = {};
                }
            }
            dispatch(*guarded, finalSql, mode, action, finalSource, std::move(bindings));
        }, Qt::QueuedConnection);
    }));
}

void QuerySessionController::dispatch(QueryPane &pane, const QString &sql, Mode mode,
                                      quesail::TransactionAction action,
                                      const QueryMessageSource& source,
                                      QVector<quesail::BoundQueryStatement> bindings, Authorization authorization) {
    const auto finishIfUnsent = qScopeGuard([&authorization] {
        if (authorization)
            authorization->finish("cancelled");
    });
    if (workspace_.closingTabs() || pane.property("closingWorkspace").toBool()) {
        emit statusChanged("正在处理标签关闭，请稍后执行");
        return;
    }
    if (pane.editingResultRows()) {
        if (pane.hasResultEdits() || pane.committingResultEdits()) {
            emit statusChanged("请先结束查询结果编辑再运行 SQL。");
            return;
        }
        pane.closeCleanResultEditor();
    }
    if (pane.executing) {
        emit statusChanged("此标签正在执行，请等待完成或点击停止");
        return;
    }
    if (service_.operationBusy()) {
        emit statusChanged("正在读取或保存数据库对象，请等待完成后执行");
        return;
    }
    const auto id = pane.profileId;
    const auto *profile = profileFor(id);
    if (!profile) {
        emit statusChanged("请先选择或新建数据库连接");
        return;
    }
    if (authorization && !authorized(authorization, pane, sql)) {
        emit statusChanged("SQL 或连接授权已变化，请重新检查执行范围。");
        authorization->finish("blocked");
        return;
    }
    const bool analyzeOnly = mode == Mode::Analyze;
    const QPointer<QueryPane> alive(&pane);
    auto target = *profile;
    const auto originalDriver = target.driver;
    const auto originalDatabase = pane.database;
    const auto originalSchema = pane.schema;
    if (!analyzeOnly) {
        const auto authenticated = connections_.authenticatedProfile(id);
        if (!authenticated || !alive || !workspace_.prepareContext(pane) ||
            !alive || pane.profileId != id || pane.property("closingWorkspace").toBool())
            return;
        if (authorization && (!authorized(authorization, pane, sql) ||
            quesail::agentProfileIdentity(*authenticated) != quesail::agentProfileIdentity(target) ||
            authenticated->readOnly)) {
            emit statusChanged("原连接或数据库已变化。");
            authorization->finish("blocked");
            return;
        }
        target = *authenticated;
        if (!bindings.isEmpty() && (target.driver != originalDriver ||
            pane.database != originalDatabase || pane.schema != originalSchema)) {
            emit statusChanged("查询上下文已变化，请重新确认参数");
            return;
        }
    }
    if (target.driver==quesail::DatabaseKind::SparkSql ||
        (quesail::canUseSparkObjectDialect(target) && !pane.database.isEmpty()))
        target=quesail::scopeSparkCatalog(std::move(target),pane.database);
    else if (target.driver==quesail::DatabaseKind::Kylin) {
        try { target=quesail::scopeKylinProject(target,pane.database); }
        catch (const std::exception& error) {
            emit statusChanged(QString::fromUtf8(error.what()));
            return;
        }
    } else if (target.driver!=quesail::DatabaseKind::Kyuubi && target.driver!=quesail::DatabaseKind::BigQuery && !pane.database.isEmpty() && !quesail::isFileDatabase(target.driver) &&
        !quesail::usesOracleSql(target.driver))
        target.database = pane.database;
    quesail::QueryLimits limits;
    limits.maxRows = pane.limit->currentData().toInt();
    quesail::QueryExecutionOptions options;
    options.sessionId = pane.sessionId;
    options.autoCommit = pane.requestedAutoCommit();
    options.continueOnError = pane.continueOnErrorEnabled();
    options.atomicScript = authorization && authorization->atomicScript && options.autoCommit &&
        (target.driver == quesail::DatabaseKind::SQLite || target.driver == quesail::DatabaseKind::PostgreSQL ||
         target.driver == quesail::DatabaseKind::HighGo);
    options.transaction = action;
    options.explain = mode == Mode::Explain;
    options.analyzeOnly = analyzeOnly;
    options.cassandraConsistency = quesail::currentCqlConsistency(&pane);
    if (const auto cursorProp = pane.property("quesailPendingPageCursor"); cursorProp.isValid()) {
        options.pageCursor = cursorProp.toByteArray();
        pane.setProperty("quesailPendingPageCursor", QVariant{});
    }
    options.schema = pane.schema;
    options.bindings = std::move(bindings);
    options.statementLimit = authorization ? quesail::sql::maxQueryStatements : queryStatementLimit_;
    options.traceStatements = mode == Mode::Run;
    options.trackResultSource = pane.kind == quesail::WorkspaceTabKind::Query &&
        !pane.sessionContextChanged && !target.readOnly;
    options.deferResultSource = options.trackResultSource;
    options.executionId = ++executionSequence_;
    latestExecutionId_.insert(pane.sessionId, options.executionId);
    options.allowExplicitColumnResultEditing = allowExplicitColumnQueryEditing_;
    if (const auto redisKey = pane.property("redisPreviewKey"); redisKey.isValid())
        options.redisKey = QByteArray::fromBase64(redisKey.toString().toLatin1());
    if (mode == Mode::Run && action == quesail::TransactionAction::None && target.readOnly) {
        const auto blocked = quesail::inspectReadOnlyBlockedSql(
            target.driver, sql, quesail::connectionScriptDialect(target));
        if (!blocked.isEmpty()) {
            emit statusChanged(quesail::trText(QStringLiteral("只读连接已拦截 %1 条写入或结构变更语句")).arg(blocked.size()));
            quesail::ui::ReadOnlyGuardDialog::showSqlBlocked(owner_, target, options.schema, blocked, sql);
            if (authorization)
                authorization->finish("blocked");
            return;
        }
    }
    if (mode == Mode::Run && action == quesail::TransactionAction::None &&
        ((safetyPolicy_.enabled && quesail::mightNeedQuerySafety(target.driver, sql)) ||
         target.advanced.restrictDdl)) {
        if (liveSafetyCancel_) liveSafetyCancel_->store(true);
        const auto stop = quesail::cancellation();
        const auto policy = safetyPolicy_;
        const auto revision = pane.editor->document()->revision();
        const auto scopeDatabase = pane.database;
        const bool measure = policy.previewBeforeRun && !pane.hasActiveTransaction() &&
            !pane.sessionContextChanged && pane.transactionState != quesail::TransactionState::Unknown;
        safetyReviews_.insert(&pane, stop);
        if (authorization)
            safetySql_.insert(&pane, authorization);
        pane.setSafetyReviewPending(true);
        emit statusChanged("正在检查写入风险…");
        safety_.assess(target, options.schema, sql, options.bindings, policy, measure, false, stop,
            [this, alive, target, sql, limits, options, stop, policy, revision, scopeDatabase, source,
             authorization = std::exchange(authorization, {})]
            (QuerySafetyController::Findings findings) {
                const auto valid = [&] {
                    return alive && safetyReviews_.value(alive.data()) == stop &&
                        !workspace_.closingTabs() && !alive->property("closingWorkspace").toBool() &&
                        alive->profileId == target.id && profileFor(target.id) &&
                        alive->sessionId == options.sessionId && alive->database == scopeDatabase &&
                        alive->schema == options.schema && alive->editor->document()->revision() == revision;
                };
                const auto finish = [&] {
                    if (alive && safetyReviews_.value(alive.data()) == stop) {
                        safetyReviews_.remove(alive.data());
                        safetySql_.remove(alive.data());
                        alive->setSafetyReviewPending(false);
                    }
                };
                if (!valid()) {
                    finish();
                    if (authorization)
                        authorization->finish("cancelled");
                    emit statusChanged("SQL 或连接上下文已改变，请重新运行");
                    return;
                }
                if (!alive->editor->largeDocument() && !alive->editor->textCursor().hasSelection() &&
                    sql == alive->editor->toPlainText())
                    alive->editor->setLiveSafetyMarks(querySafetyMarks(findings, policy, true));
                const auto confirmed = QuerySafetyController::confirm(owner_, target, options.schema, policy, findings);
                const bool current = valid();
                finish();
                if (!confirmed || !current) {
                    if (!confirmed && alive) {
                        alive->messages->appendPlainText("已取消执行，原 SQL 未发送到驱动。");
                        alive->resultTabs->setCurrentWidget(alive->messages);
                    }
                    if (authorization)
                        authorization->finish("cancelled");
                    emit statusChanged(confirmed ? "SQL 或连接上下文已改变，请重新运行" : "已取消危险语句执行");
                    return;
                }
                alive->editor->setLiveSafetyMarks({});
                execute(*alive, target, sql, limits, options, source, authorization);
            }, previewMessages(alive, false));
        return;
    }
    execute(pane, target, sql, limits, options, source, std::exchange(authorization, {}));
}

void QuerySessionController::execute(QueryPane &pane, const quesail::ConnectionProfile& target,
        const QString& sql, quesail::QueryLimits limits, const quesail::QueryExecutionOptions& options,
        const QueryMessageSource& source, Authorization authorization) {
    if (authorization && !authorized(authorization, pane, sql)) {
        emit statusChanged("SQL 或连接授权已变化，请重新检查执行范围。");
        authorization->finish("blocked");
        return;
    }
    if (!service_.run(target, sql, limits, options)) {
        if (authorization)
            authorization->finish("cancelled");
        emit statusChanged("最多同时执行 4 个查询、保留 16 个查询会话；请等待执行完成或关闭不用的查询会话后重试");
        return;
    }
    QElapsedTimer submitted;
    submitted.start();
    pending_.insert(pane.sessionId, {&pane, target.id, target.database, options.schema, sql, source, submitted, std::move(authorization)});
    if (!options.analyzeOnly)
        pane.sessionDatabase = target.database;
    if (pane.messages && !options.analyzeOnly && options.transaction == quesail::TransactionAction::None)
        pane.messages->beginStatementBatch(source);
    if (pane.editor && pane.editor->document() && !options.analyzeOnly &&
        options.transaction == quesail::TransactionAction::None &&
        source.document == pane.editor->document()) {
        if (source.start == 0 && source.length >= pane.editor->document()->characterCount() - 2)
            pane.editor->clearStatementExecutionErrors();
        else
            pane.editor->clearStatementExecutionErrorsInRange(source.start, source.start + source.length);
    }
    quesail::ui::setStatusLabelDetailSql(pane.summary, {});
    pane.startExecution(options.analyzeOnly, options.transaction);
    emit activityChanged();
    emit statusChanged(options.analyzeOnly ? "正在本地解析 · SQL 未执行" : "正在执行…");
}

void QuerySessionController::refreshLiveSafety() {
    if (liveSafetyCancel_) liveSafetyCancel_->store(true);
    if (liveSafetyPane_) liveSafetyPane_->editor->setLiveSafetyMarks({});
    liveSafetyPane_.clear();
    liveSafetyTimer_.stop();
    if (safetyPolicy_.enabled && safetyPolicy_.previewWhileEditing && safetyPolicy_.warnings)
        liveSafetyTimer_.start(1100);
}

void QuerySessionController::checkLiveSafety() {
    auto *pane = qobject_cast<QueryPane*>(tabs_.currentWidget());
    if (!pane || pane->kind != quesail::WorkspaceTabKind::Query ||
        pane->executing || safetyReviews_.contains(pane) || !pane->scriptReady() ||
        pane->hasActiveTransaction() || pane->sessionContextChanged ||
        pane->transactionState == quesail::TransactionState::Unknown || pane->editor->largeDocument() ||
        pane->editor->document()->characterCount() > 64 * 1024) return;
    if (workspace_.isManuallyDisconnected && workspace_.isManuallyDisconnected(pane->profileId)) return;
    const auto *profile = profileFor(pane->profileId);
    if (!profile) return;
    auto target = *profile; // Only reuse available credentials; never prompt during typing.
    if (target.ssh.enabled && !target.ssh.jumpIds.isEmpty()) return;
    if (!connections_.prepareSilentCredentials(target)) return;
    const auto database = pane->database;
    const auto schema = pane->schema;
    if (!database.isEmpty() && !quesail::isFileDatabase(target.driver) && !quesail::usesOracleSql(target.driver))
        target.database = database;
    int begin = 0;
    QString sql;
    try { sql = pane->statementAtCursor(&begin); }
    catch (const std::exception&) { return; }
    if (quesail::mayHaveQueryTemplates(target.driver, sql)) return;
    if (!quesail::mightNeedQuerySafety(target.driver, sql)) return;
    const auto stop = liveSafetyCancel_ = quesail::cancellation();
    const auto session = pane->sessionId;
    const auto revision = pane->editor->document()->revision();
    const auto policy = safetyPolicy_;
    const QPointer<QueryPane> guarded(pane);
    liveSafetyPane_ = pane;
    safety_.assess(target, schema, sql, {}, policy, true, true, stop,
        [this, guarded, session, database, schema, revision, stop, policy, begin](QuerySafetyController::Findings findings) {
            if (!guarded || tabs_.currentWidget() != guarded || liveSafetyCancel_ != stop ||
                guarded->sessionId != session || guarded->database != database || guarded->schema != schema ||
                guarded->editor->document()->revision() != revision || guarded->hasActiveTransaction() ||
                guarded->sessionContextChanged || guarded->executing) return;
            for (auto& item : findings) {
                item.begin += begin;
                item.end += begin;
            }
            guarded->editor->setLiveSafetyMarks(querySafetyMarks(findings, policy, true));
        }, previewMessages(guarded, true));
}

bool QuerySessionController::runWithInlineErrors(const quesail::ConnectionProfile &profile, const QString &sql,
                                                 quesail::QueryLimits limits,
                                                 const quesail::QueryExecutionOptions &options) {
    if (!service_.run(profile, sql, limits, options))
        return false;
    inlineErrorSessions_.insert(options.sessionId);
    return true;
}

QString QuerySessionController::createLocalResultSessionId() {
    return localResultSessionPrefix + QUuid::createUuid().toString(QUuid::Id128);
}

void QuerySessionController::complete(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId.startsWith(localResultSessionPrefix)) {
        if (!outcome.serverVersion.isEmpty())
            emit serverInfoReceived(outcome.profileId, outcome.serverVersion, outcome.detectedVersion);
        return;
    }
    const quesail::ui::UiActivityScope activity(QStringLiteral("apply_query_results"));
    const quesail::OperationTimer timing(
        quesail::TimedOperation::ApplyQueryResults,
        QStringLiteral("rows=%1").arg(int(outcome.result.rows.size())));
    quesail::recordBreadcrumb(QStringLiteral("query"), QStringLiteral("apply_results"),
                              QStringLiteral("rows=%1 cols=%2")
                                  .arg(int(outcome.result.rows.size()))
                                  .arg(int(outcome.result.columns.size())));
    const auto request = pending_.take(outcome.sessionId);
    discardBufferedPreview(outcome.sessionId);
    const bool inlineError = inlineErrorSessions_.remove(outcome.sessionId);
    const auto &result = outcome.result;
    const auto message = outcome.analyzedOnly ? QString{} : QueryPane::resultSummary(result);
    if (!outcome.analyzedOnly)
        emit serverInfoReceived(outcome.profileId, outcome.serverVersion, outcome.detectedVersion);
    if (request.pane && request.pane->sessionId == outcome.sessionId) {
        const auto *profile = !outcome.analyzedOnly &&
                              outcome.transactionAction == quesail::TransactionAction::None
                                  ? profileFor(outcome.profileId) : nullptr;
        const bool hasPreview = request.pane->hasQueryPreview();
        request.pane->applyOutcome(outcome, message, profile, request.source);
        if (!outcome.analyzedOnly && request.pane->editor) {
            if (outcome.sessionClosed)
                request.pane->editor->clearSessionLanguageState();
            else if (!outcome.sessionLanguagePatch.isEmpty())
                request.pane->editor->setSessionLanguageState(
                    quesail::sessionLanguageStateFromVariantMap(outcome.sessionLanguagePatch));
        }
        if (!outcome.analyzedOnly && request.pane->summary) {
            if (!result.cancelled && !result.error.isEmpty()) {
                QString failedSql;
                if (outcome.failedStatement >= 0) {
                    const auto it = std::find_if(outcome.statementTrace.cbegin(), outcome.statementTrace.cend(),
                        [&outcome](const auto &trace) { return trace.index == outcome.failedStatement; });
                    if (it != outcome.statementTrace.cend() && it->begin >= 0 &&
                        it->end > it->begin && it->end <= int(request.sql.size())) {
                        failedSql = request.sql.mid(it->begin, it->end - it->begin).trimmed();
                    }
                }
                if (failedSql.isEmpty())
                    failedSql = request.sql.trimmed();
                quesail::ui::setStatusLabelDetailSql(request.pane->summary, failedSql.left(32768));
            } else {
                quesail::ui::setStatusLabelDetailSql(request.pane->summary, {});
            }
        }
        if (!outcome.analyzedOnly && !outcome.explained && request.pane->editor &&
            request.pane->editor->document() &&
            request.source.document == request.pane->editor->document() &&
            request.source.revision == request.pane->editor->document()->revision()) {
            const int traceCount = int(outcome.statementTrace.size());
            for (const auto &trace : outcome.statementTrace) {
                const quesail::QueryResult *res = (trace.index >= 0 && trace.index < outcome.results.size())
                                                      ? &outcome.results.at(trace.index)
                                                      : nullptr;
                const bool matchesFinal = (outcome.failedStatement == trace.index) ||
                                          (traceCount == 1 && outcome.failedStatement < 0);
                const bool isCancelled = (res && res->cancelled) ||
                                         (!res && matchesFinal && outcome.result.cancelled);
                const bool isFailed = !isCancelled &&
                                      ((res && !res->error.isEmpty()) ||
                                       (matchesFinal && !outcome.result.error.isEmpty()));
                const int line = request.pane->editor->resolveStatementAnchorLine(
                    request.source.start + trace.begin, request.source.start + trace.end);
                if (isFailed) {
                    const QString errText = (res && !res->error.isEmpty()) ? res->error : outcome.result.error;
                    request.pane->editor->setStatementExecutionError(line, errText);
                } else if (!isCancelled) {
                    request.pane->editor->clearStatementExecutionErrorAtLine(line);
                }
            }
        }
        if (!hasPreview && request.submitted.isValid() && !result.cancelled && result.error.isEmpty()) {
            for (const auto &part : outcome.results)
                if (!part.rows.isEmpty()) {
                    quesail::recordOperationTiming(quesail::TimedOperation::QueryFirstRows, request.submitted.elapsed());
                    break;
                }
        }
    }
    if (!result.cancelled && !result.error.isEmpty()) {
        if (const auto *prof = profileFor(request.profileId);
            prof && quesail::detectExpiredPasswordSupport(*prof, result.error).supported) {
            emit passwordExpiredDetected(request.profileId, result.error);
        }
    }
    if (request.authorization) {
        const bool failed = !result.cancelled && !result.error.isEmpty();
        QString detail;
        if (failed)
            detail = outcome.failedStatement >= 0 ?
                quesail::trText(QStringLiteral("第 %1 条 SQL · %2")).arg(outcome.failedStatement + 1).arg(result.error) : result.error;
        QJsonObject receipt{{"attemptedStatements", outcome.attemptedStatements},
                            {"executedStatements", outcome.executedStatements},
                            {"executionUnknown", result.executionUnknown},
                            {"committed", outcome.scriptCommitted},
                            {"rolledBack", outcome.scriptRolledBack}};
        if (outcome.failedStatement >= 0)
            receipt.insert("failedStatement", outcome.failedStatement + 1);
        if (!failed && !result.cancelled && !result.executionUnknown) {
            qint64 affectedRows = 0;
            for (const auto &part : outcome.results)
                affectedRows += qMax<qint64>(part.affectedRows, 0);
            receipt.insert("affectedRows", double(affectedRows));
        }
        request.authorization->finish(result.cancelled ? "cancelled" : failed ? "failed" :
            outcome.transactionState == quesail::TransactionState::Active ? "transaction_open" : "executed", detail, receipt);
    }
    constexpr qint64 budget = 64 * 1024 * 1024;
    QVector<QueryPane *> inactive;
    qint64 bytes = 0;
    for (int i = 0; i < tabs_.count(); ++i) {
        auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
        if (!pane)
            continue;
        bytes += pane->cachedResultBytes();
        if (pane != tabs_.currentWidget() && pane != request.pane && !pane->executing && !pane->editingResultRows())
            inactive.push_back(pane);
    }
    for (auto *pane : inactive) {
        if (bytes <= budget)
            break;
        const auto cached = pane->cachedResultBytes();
        if (cached > 0) {
            bytes -= cached;
            pane->discardCachedResults();
        }
    }
    if (outcome.analyzedOnly) {
        emit statusChanged(result.cancelled ? "本地解析已停止"
                           : result.error.isEmpty() ? "本地 AST 解析完成 · SQL 未执行"
                                                    : "本地解析失败");
    } else {
        if (outcome.catalogChanged)
            emit catalogChanged(outcome.profileId);
        emit statusChanged(!result.error.isEmpty() ? QString("SQL 执行失败")
                           : outcome.explained && !result.cancelled
                                 ? quesail::trText(QStringLiteral("执行计划 · %1")).arg(message)
                                                                   : message);
        if (outcome.transactionAction == quesail::TransactionAction::None &&
            !request.sql.trimmed().isEmpty()) {
            quesail::QueryHistoryEntry entry;
            entry.executedAtUtcMs = QDateTime::currentMSecsSinceEpoch();
            entry.profileId = outcome.profileId;
            if (const auto *prof = profileFor(outcome.profileId)) {
                entry.connectionName = prof->name;
                entry.environment = prof->environment;
                entry.driver = prof->driver;
            }
            entry.database = request.database;
            entry.schema = request.schema;
            entry.sql = quesail::sanitizeHistorySql(request.sql, &entry.truncated);
            entry.durationMs = result.elapsedMs > 0 ? result.elapsedMs
                                                    : (request.submitted.isValid() ? request.submitted.elapsed() : 0);
            qint64 affected = 0, returned = 0;
            for (const auto &part : outcome.results) {
                affected += qMax<qint64>(part.affectedRows, 0);
                returned += part.rows.size();
            }
            if (outcome.results.isEmpty()) {
                affected = qMax<qint64>(result.affectedRows, 0);
                returned = result.rows.size();
            }
            entry.affectedRows = affected;
            entry.returnedRows = returned;
            entry.status = result.cancelled ? quesail::QueryHistoryStatus::Cancelled
                         : !result.error.isEmpty() ? quesail::QueryHistoryStatus::Failed
                                                   : quesail::QueryHistoryStatus::Succeeded;
            entry.errorSummary = result.error.left(1024);
            emit queryExecuted(entry);
        }
    }
    emit activityChanged();
    if (!inlineError && !request.authorization && !outcome.analyzedOnly && !result.error.isEmpty() && !result.cancelled) {
        QVector<quesail::ui::DatabaseErrorJumpTarget> targets;
        if (request.pane && request.source.document && request.pane->editor &&
            request.pane->editor->document() == request.source.document) {
            auto addTraceTarget = [&](const quesail::QueryStatementTrace &trace) {
                const int docStart = request.source.start + trace.begin;
                const int docEnd = request.source.start + trace.end;
                if (docStart < 0 || docEnd <= docStart || docStart >= request.source.document->characterCount())
                    return;
                quesail::ui::DatabaseErrorJumpTarget target;
                target.statementNumber = trace.index + 1;
                const auto block = request.source.document->findBlock(docStart);
                if (block.isValid())
                    target.lineNumber = block.blockNumber() + 1;
                QPointer<QuerySessionController> self(this);
                QPointer<QueryPane> pane(request.pane);
                QPointer<QTabWidget> tabs(&tabs_);
                const QueryMessageSource source = request.source;
                const int begin = trace.begin;
                const int end = trace.end;
                target.jump = [self, pane, tabs, source, begin, end] {
                    if (!pane || !pane->editor || !source.document)
                        return;
                    if (tabs && tabs->indexOf(pane) >= 0)
                        tabs->setCurrentWidget(pane);
                    auto *doc = pane->editor->document();
                    const int start = source.start + begin;
                    const int finish = source.start + end;
                    if (source.document != doc || source.revision != doc->revision() ||
                        start < 0 || finish <= start || start >= doc->characterCount()) {
                        if (self)
                            emit self->statusChanged(quesail::trText(
                                QStringLiteral("SQL 编辑器内容已变化，请重新执行或在编辑器中查找该语句。")));
                        return;
                    }
                    pane->editor->centerRangeInViewport(start, qMin(finish, doc->characterCount() - 1), true);
                    pane->editor->setFocus();
                    if (auto *win = pane->window()) {
                        win->raise();
                        win->activateWindow();
                    }
                };
                targets.append(std::move(target));
            };
            for (const auto &trace : outcome.statementTrace) {
                if (trace.index >= 0 && trace.index < outcome.results.size()) {
                    const auto &part = outcome.results.at(trace.index);
                    if (!part.error.isEmpty() && !part.cancelled)
                        addTraceTarget(trace);
                }
            }
            if (targets.isEmpty() && outcome.failedStatement >= 0) {
                for (const auto &trace : outcome.statementTrace) {
                    if (trace.index == outcome.failedStatement) {
                        addTraceTarget(trace);
                        break;
                    }
                }
            }
            if (targets.isEmpty() && outcome.statementTrace.size() == 1)
                addTraceTarget(outcome.statementTrace.first());
        }
        emit queryErrorOccurred("SQL 执行失败", result.error, targets);
    }
    emit operationFinished();
}

void QuerySessionController::cancelSafety(QueryPane *pane) {
    if (auto stop = safetyReviews_.take(pane))
        stop->store(true);
    if (auto authorization = safetySql_.take(pane))
        authorization->finish("cancelled");
}

void QuerySessionController::cancel(QueryPane &pane) {
    if (safetyReviews_.contains(&pane)) {
        cancelSafety(&pane);
        pane.setSafetyReviewPending(false);
        return;
    }
    const auto request = pending_.constFind(pane.sessionId);
    if (request != pending_.cend()) {
        latestExecutionId_.remove(pane.sessionId);
        discardBufferedPreview(pane.sessionId);
        service_.cancelQuery(request->profileId, request->database, pane.sessionId);
    }
}

bool QuerySessionController::release(QueryPane &pane, bool confirm) {
    if (confirm && (pane.hasActiveTransaction() ||
                    pane.transactionState == quesail::TransactionState::Unknown) &&
        quesail::ui::MessageDialog::question(owner_, "关闭查询会话",
                              "此标签的未提交事务将回滚。继续关闭会话？",
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes)
        return false;
    if (safetyReviews_.contains(&pane)) {
        cancelSafety(&pane);
        pane.setSafetyReviewPending(false);
    }
    if (liveSafetyPane_ == &pane) refreshLiveSafety();
    latestExecutionId_.remove(pane.sessionId);
    discardBufferedPreview(pane.sessionId);
    service_.disconnectSession(pane.profileId, pane.sessionDatabase, pane.sessionId);
    pane.resetSession();
    return true;
}

bool QuerySessionController::hasActiveTransaction(const QString &id, const QString *database) const {
    for (int i = 0; i < tabs_.count(); ++i)
        if (auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
            pane && (id.isEmpty() || pane->profileId == id) &&
            (!database || pane->sessionDatabase == *database) && pane->hasActiveTransaction())
            return true;
    return false;
}

void QuerySessionController::disconnectProfile(const QString &id) {
    service_.disconnectProfile(id);
    resetScope(id, nullptr);
}

void QuerySessionController::disconnectDatabase(const QString &id, const QString &database) {
    service_.disconnectDatabase(id, database);
    resetScope(id, &database);
}

void QuerySessionController::resetScope(const QString &id, const QString *database) {
    for (int i = 0; i < tabs_.count(); ++i)
        if (auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
            pane && pane->profileId == id && (!database || pane->sessionDatabase == *database)) {
            if (safetyReviews_.contains(pane)) {
                cancelSafety(pane);
                pane->setSafetyReviewPending(false);
            }
            latestExecutionId_.remove(pane->sessionId);
            discardBufferedPreview(pane->sessionId);
            pane->resetSession();
        }
    refreshLiveSafety();
}
