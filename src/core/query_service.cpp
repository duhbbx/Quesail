#include "quesail/bigquery.hpp"
#include "quesail/catalog_session_helpers.hpp"
#include "quesail/i18n.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/cql_table_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/etcd_commands.hpp"
#include "quesail/consul_commands.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/fault_injection.hpp"
#include "quesail/query_cursor_paging.hpp"
#include "quesail/query_instrumentation.hpp"
#include "quesail/query_service.hpp"
#include "quesail/session_language_sync.hpp"
#include "query_preview_dispatcher.hpp"
#include "query_source_cache.hpp"
#include "query_service_helpers.hpp"
#include "quesail/source_preview.hpp"
#include "quesail/remote_sqlite.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/zookeeper_commands.hpp"
#include <QJsonDocument>
#include <QJsonObject>
#include "quesail/db2_materialized_query.hpp"
#include "quesail/database.hpp"
#include "quesail/infra_connection.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/session_reconnect.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/document_commands.hpp"
#include <QElapsedTimer>
#include <QHash>
#include <QSemaphore>
#include <QTimer>
#include <QPointer>
#include <QScopeGuard>
#include <map>
#include <functional>
#include <stdexcept>

namespace quesail {
class QueryWorker : public QObject {
public:
    struct Session {
        ConnectionProfile profile;
        std::unique_ptr<Database> db;
        QString schema;
        bool catalogChangesPending=false;
        // Only for catalog invalidation. Never redirect the driver or re-key
        // a live session based on a parsed USE statement.
        QString catalogDatabase;
        CatalogDatabaseSet pendingCatalogDatabases;
        QuerySourceCache sourceCache;
        void resetCatalogContext() { catalogChangesPending = false; catalogDatabase.clear(); pendingCatalogDatabases = {}; sourceCache.clear(); }
        bool autoCommit=true,protectedSessionContext=false; qint64 lastUsedMs=0;
    };
    std::map<QString, Session> sessions;
    Session& session(const ConnectionProfile& profile,const QString& sessionId={},bool* reusedOut=nullptr) {
        // One session per saved profile/database context, all owned by this worker.
        const auto key = profile.id + QChar(0x1f) + profile.database + (sessionId.isEmpty()?QString{}:QChar(0x1f)+sessionId);
        auto it = sessions.find(key);
        if (it == sessions.end()) {
            if(profile.advanced.maxSessions>0){int count=0;for(const auto& entry:sessions)if(entry.second.db && entry.second.profile.id==profile.id)++count;if(count>=profile.advanced.maxSessions)throw std::runtime_error("已达到此连接设置的会话数量上限");}
            if (sessions.size() >= 16) throw std::runtime_error("已达到 16 个会话上限，请断开不再使用的连接");
            it = sessions.emplace(key, Session{}).first;
        }
        auto& session = it->second;
        auto comparable=profile; comparable.notes=session.profile.notes; comparable.name=session.profile.name; comparable.groupId=session.profile.groupId; comparable.version=session.profile.version; comparable.detectedVersion=session.profile.detectedVersion; comparable.serverVersion=session.profile.serverVersion;
        const bool reused = session.db && session.db->healthy() && session.profile == comparable;
        if (reusedOut) *reusedOut = reused;
        if (!reused) {
            session.db.reset(); session.resetCatalogContext();session.autoCommit=true;session.protectedSessionContext=false;
            session.db = connectDatabase(profile); session.profile = profile;session.schema.clear();
        }
        session.lastUsedMs = QDateTime::currentMSecsSinceEpoch(); return session;
    }
    template <class Fn> auto runPooled(const ConnectionProfile& target, const Cancellation& token, Fn&& fn) {
        const auto sessionKey = target.id + QChar(0x1f) + target.database; const bool reused = sessions.find(sessionKey) != sessions.end();
        for (int attempt = 0; attempt < 2; ++attempt) {
            try { auto& s = session(target); auto res = fn(*s.db); s.lastUsedMs = QDateTime::currentMSecsSinceEpoch(); if (!s.db->healthy()) sessions.erase(sessionKey); return res; }
            catch (const std::exception& e) { const bool retry = attempt == 0 && shouldRetryCatalogDisconnect(reused, token->load(), true, QString::fromUtf8(e.what())); sessions.erase(sessionKey); if (!retry) throw; }
        }
        return decltype(fn(*static_cast<Database*>(nullptr))){};
    }
    QStringList reapIdleSessions(qint64 nowMs, qint64 defaultIdleMs, qint64 overrideIdleMs) {
        QStringList reaped; for (auto it = sessions.begin(); it != sessions.end();) { const auto& s = it->second; qint64 eff = overrideIdleMs; if (eff < 0) { const int per = s.profile.advanced.idleSessionTimeoutMinutes; eff = per == 0 ? -1 : (per > 0 ? qint64(per) * 60000LL : defaultIdleMs); } if (eff >= 0 && s.db && s.lastUsedMs > 0 && (nowMs - s.lastUsedMs) >= eff && s.autoCommit && !s.protectedSessionContext && s.db->transactionState() == TransactionState::Idle) { if (!reaped.contains(s.profile.id)) reaped << s.profile.id; it = sessions.erase(it); } else ++it; } return reaped;
    }
    QStringList connectedProfiles() const {
        QStringList ids;
        for (const auto& entry : sessions) if (entry.second.db && !ids.contains(entry.second.profile.id)) ids << entry.second.profile.id;
        return ids;
    }
    void disconnectProfile(const QString& id) {
        for (auto it = sessions.begin(); it != sessions.end();) {
            if (it->second.profile.id == id || it->first.startsWith(id + QChar(0x1f))) it = sessions.erase(it); else ++it;
        }
    }
    QString checkFirebirdDefinitionChange(const ConnectionProfile& profile,const Cancellation& cancel) {
        if(profile.driver!=DatabaseKind::Firebird)return {};
        const auto matches=[&](const Session& s){return s.db && s.profile.id==profile.id && s.profile.database==profile.database;};
        for(const auto& entry:sessions)
            if(matches(entry.second) && entry.second.db->transactionState()!=TransactionState::Idle)
                return "Firebird 查询会话仍有未结束的事务；请先提交或回滚，再修改对象定义。";
        for(auto& entry:sessions)if(matches(entry.second)) {
            auto& session=entry.second;
            if(session.protectedSessionContext)return "Firebird 查询会话包含 SET 会话设置，已保留该连接；请先显式断开相关查询连接，再修改定义。";
            // Inspect without leaving a new transaction in a manually committed tab.
            session.db->setAutoCommit(true);QString reason;
            try {
                const auto exists=[&](const QString& sql) {
                    const auto r=session.db->execute(sql,{1,2048,256},cancel);
                    if(r.cancelled || cancel->load())throw std::runtime_error("操作已停止");
                    if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());
                    if(r.truncated || r.cellTruncated)throw std::runtime_error("Firebird 会话状态检查不完整");
                    return !r.rows.isEmpty();
                };
                if(exists("SELECT FIRST 1 1 FROM RDB$RELATIONS WHERE RDB$RELATION_TYPE=4"))
                    reason="Firebird 数据库含保持会话数据的临时表，已保留查询连接；请先处理临时表数据并显式断开相关连接，再修改定义。";
                else if(exists("SELECT FIRST 1 1 FROM MON$CONTEXT_VARIABLES WHERE MON$ATTACHMENT_ID=CURRENT_CONNECTION"))
                    reason="Firebird 查询会话包含会话上下文变量，已保留该连接；请先显式断开相关查询连接，再修改定义。";
            } catch(...) {session.db->setAutoCommit(session.autoCommit);throw;}
            session.db->setAutoCommit(session.autoCommit);if(!reason.isEmpty())return reason;
        }
        return {};
    }
    void releaseFirebirdDefinitionSessions(const ConnectionProfile& profile) {
        const auto matches=[&](const Session& s){return s.db && s.profile.id==profile.id && s.profile.database==profile.database;};
        // Firebird retains compiled routine dependencies until the attachment closes,
        // even after a result statement is freed. Release only idle attachments.
        for(auto it=sessions.begin();it!=sessions.end();) {
            if(matches(it->second))it=sessions.erase(it);else ++it;
        }
    }
    QueryOutcome execute(const ConnectionProfile& profile,const QString& script,QueryLimits limits,const Cancellation& cancel,const QueryExecutionOptions& options,const std::function<void()>& connected={},const std::function<void()>& structureChanged={},
                         const std::function<void(const QueryResult &)> &preview={},
                         const std::function<void(const StatementExecutionProgress &)> &onProgress={},
                         const std::function<void(const QueryResult &)> &flushPreview={},
                         DeferredResultSourceTask *deferredSources = nullptr) {
        const OperationTimer timing(options.analyzeOnly ? TimedOperation::SqlAnalyze : options.explain ? TimedOperation::Explain : TimedOperation::QueryExecute);
        QElapsedTimer timer;timer.start();qint64 sqlElapsedMs=0;QueryOutcome outcome;outcome.profileId=profile.id;outcome.database=profile.database;outcome.sessionId=options.sessionId;outcome.executionId=options.executionId;outcome.transactionAction=options.transaction;const auto key=profile.id+QChar(0x1f)+profile.database+(options.sessionId.isEmpty()?QString{}:QChar(0x1f)+options.sessionId); const auto touchLastUsed = qScopeGuard([&]{ if (auto it=sessions.find(key); it!=sessions.end()) it->second.lastUsedMs = QDateTime::currentMSecsSinceEpoch(); });
        auto cancelledBeforeExecution=[&]{outcome.result.cancelled=true;outcome.result.elapsedMs=timer.elapsed();auto existing=sessions.find(key);if(existing!=sessions.end() && existing->second.db)outcome.transactionState=existing->second.db->transactionState();return outcome;};
        auto resetAttempt=[&]{outcome.result={};outcome.results.clear();outcome.statements.clear();outcome.statementTrace.clear();outcome.attemptedStatements=0;outcome.executedStatements=0;outcome.failedStatement=-1;outcome.failedStatements=0;outcome.metadataChanged=false;outcome.sessionContextChanged=false;outcome.sessionClosed=false;outcome.resultDataSources.clear();outcome.dataSource.reset();};
        if (((isCommandDatabase(profile.driver) && !isRedisFamily(profile.driver)) ||
             (usesRemoteSqliteDialect(profile.driver) && isSqliteHttpInfoCommand(script))) &&
            !(options.analyzeOnly && profile.driver == DatabaseKind::InfluxDb3)) {
            const bool mongo = isMongoFamily(profile.driver);
            outcome.transactionState=TransactionState::Unavailable;
            for (int attempt = 0; attempt < 2; ++attempt) {
                bool reused = false, activeHealthy = true;
                try {
                    if (options.explain && mongo) {
                        outcome.explained = true; outcome.estimatedPlan.driver = profile.driver;
                        outcome.result = readQueryPlan(profile, script, limits, cancel, connected, {}, &outcome.estimatedPlan.request);
                        auto trace = std::move(outcome.estimatedPlan.request); outcome.estimatedPlan = decodeEstimatedPlan(profile.driver, outcome.result); outcome.estimatedPlan.request = std::move(trace);
                        outcome.results << outcome.result; outcome.result.elapsedMs = timer.elapsed(); return outcome;
                    }
                    if(options.explain || options.analyzeOnly || options.transaction!=TransactionAction::None) throw std::runtime_error(quesail::trText(QStringLiteral("%1 查询页不支持此操作")).arg(databaseKindName(profile.driver)).toStdString());
                    if(cancel->load()) return cancelledBeforeExecution();
                    auto& active=session(profile,options.sessionId,&reused);
                    if(connected)connected();
                    outcome.serverVersion=active.db->serverVersion(); outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion); outcome.attemptedStatements=1;
                    if (options.traceStatements && !cancel->load()) outcome.statementTrace << QueryStatementTrace{0, 0, int(script.size()), queryTraceText(script)};
                    outcome.result=preview ? active.db->executeWithPreview(script,nullptr,limits,cancel,preview) : active.db->execute(script,limits,cancel);
                    activeHealthy = active.db->healthy();
                    if (!outcome.result.error.isEmpty()) {
                        SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = outcome.result.cancelled || cancel->load(); rctx.readOnlyOperation = isReadOnlyCommandScript(profile.driver, script); rctx.sessionHealthy = activeHealthy; rctx.hadPartialOutput = !outcome.result.rows.isEmpty(); rctx.errorMessage = outcome.result.error;
                        if (canTransparentlyRetryAfterDisconnect(rctx)) { sessions.erase(key); resetAttempt(); continue; }
                        if (shouldEvictSessionOnError(activeHealthy, outcome.result.error)) { sessions.erase(key); outcome.sessionClosed = true; }
                    }
                    if (flushPreview && outcome.result.error.isEmpty() && !outcome.result.cancelled) flushPreview(outcome.result);
                    const auto moreResults = std::move(outcome.result.moreResults); outcome.result.moreResults.clear(); outcome.results << outcome.result; outcome.results += moreResults; outcome.executedStatements=1;
                    const auto command = mongo ? parseDocumentCommand(script).name : QString{};
                    const QString jsonOp = QJsonDocument::fromJson(script.toUtf8()).object().value("operation").toString();
                    const bool mongoCatalog = mongo && QStringList{"create","drop","dropDatabase","renameCollection","createIndexes","dropIndexes","collMod"}.contains(command);
                    const bool neo4jCatalog = profile.driver == DatabaseKind::Neo4j && outcome.result.affectedRows > 0;
                    const bool searchCatalog = supportsSearchIndexManagement(profile.driver) && (profile.driver==DatabaseKind::Meilisearch ? outcome.result.affectedRows>0 && (isSearchIndexChange(jsonOp) || jsonOp=="task") : isSearchCatalogChange(jsonOp));
                    const bool dynamoCatalog = profile.driver==DatabaseKind::DynamoDb && outcome.result.affectedRows>0 && QStringList{"createTable","updateTable","deleteTable"}.contains(jsonOp);
                    const bool vectorCatalog = supportsVectorService(profile.driver) && vectorCatalogWrite(profile.driver, jsonOp);
                    const bool etcdCatalog = isEtcd(profile.driver) && isEtcdMutation(jsonOp);
                    const bool zooCatalog = profile.driver==DatabaseKind::ZooKeeper && isZooKeeperMutation(jsonOp);
                    const bool consulCatalog = profile.driver==DatabaseKind::Consul && isConsulKvMutation(jsonOp);
                    const bool nacosCatalog = profile.driver==DatabaseKind::Nacos && isNacosMutation(jsonOp);
                    outcome.catalogChanged = (mongoCatalog || neo4jCatalog || searchCatalog || dynamoCatalog) && outcome.result.error.isEmpty() && !outcome.result.cancelled;
                    outcome.catalogChanged |= vectorCatalog && (outcome.result.executionUnknown || (outcome.result.error.isEmpty() && !outcome.result.cancelled));
                    outcome.catalogChanged |= (etcdCatalog || zooCatalog || consulCatalog || nacosCatalog) && (outcome.result.executionUnknown || outcome.result.affectedRows==1);
                    if(outcome.catalogChanged && structureChanged)structureChanged();
                } catch(const std::exception& error) {
                    outcome.result.error=QString::fromUtf8(error.what());
                    if (options.explain) { outcome.estimatedPlan.warning = outcome.result.error; }
                    else {
                        SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = cancel->load(); rctx.readOnlyOperation = isReadOnlyCommandScript(profile.driver, script); rctx.sessionHealthy = false; rctx.errorMessage = outcome.result.error;
                        sessions.erase(key);
                        if (canTransparentlyRetryAfterDisconnect(rctx)) { resetAttempt(); continue; }
                        outcome.sessionClosed=true;
                    }
                }
                break;
            }
            outcome.result.cancelled|=cancel->load() && !outcome.result.executionUnknown && !outcome.result.affectedRows;
            outcome.result.elapsedMs=timer.elapsed();
            return outcome;
        }
        if(isRedisFamily(profile.driver)) {
            outcome.transactionState=TransactionState::Unavailable;
            for (int attempt = 0; attempt < 2; ++attempt) {
                bool reused = false;
                const qint64 origMaxBytes = limits.maxBytes;
                try {
                    if (options.explain || options.analyzeOnly || options.transaction!=TransactionAction::None) throw std::runtime_error("Redis 使用命令控制台");
                    if (cancel->load()) return cancelledBeforeExecution();
                    if (options.redisOperation && !options.confirmedRedisFlush && (options.redisOperation->operation == RedisOperation::FlushDatabase || options.redisOperation->operation == RedisOperation::FlushInstance)) { outcome.result.error = "清库命令需要在 Redis 命令台确认"; return outcome; }
                    const auto lines = script.split('\n');
                    const bool runsCommands = !options.redisOperation && !options.redisScan && !options.redisKey;
                    if (runsCommands) {
                        for (const auto &line : lines) {
                            const auto parsed = parseRedisCommand(line); const auto command = classifyRedisConsoleCommand(parsed);
                            if (command == RedisConsoleCommand::SwitchDatabase) { const auto database = profile.database.isEmpty() ? QStringLiteral("0") : profile.database; outcome.result.error = quesail::trText(QString("Redis 命令台固定在当前逻辑库 db%1，请从导航树打开目标库的命令台")).arg(database); return outcome; }
                            if (command == RedisConsoleCommand::FlushDatabase || command == RedisConsoleCommand::FlushInstance) {
                                if (!parsed.error.isEmpty()) outcome.result.error = parsed.error;
                                else if (profile.readOnly) outcome.result.error = "Redis 只读连接不能执行清库";
                                else if (!options.confirmedRedisFlush) outcome.result.error = "清库命令需要在 Redis 命令台确认";
                                if (!outcome.result.error.isEmpty()) return outcome;
                            }
                        }
                    }
                    auto& active=session(profile,options.sessionId,&reused);
                    if(connected)connected();
                    outcome.serverVersion=active.db->serverVersion(); outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);
                    bool retryRedis = false;
                    if (options.redisOperation) {
                        outcome.result = active.db->redisOperation(*options.redisOperation, limits, cancel, preview);
                        if (!outcome.result.error.isEmpty() && shouldEvictSessionOnError(active.db->healthy(), outcome.result.error)) { sessions.erase(key); outcome.sessionClosed = true; }
                    } else if (options.redisScan || options.redisKey) {
                        outcome.result = options.redisScan ? active.db->redisScan(*options.redisScan, limits, cancel) : active.db->redisPreview(*options.redisKey, limits, cancel, options.redisValuePage);
                        if (!outcome.result.error.isEmpty()) {
                            SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = outcome.result.cancelled || cancel->load(); rctx.readOnlyOperation = true; rctx.sessionHealthy = active.db->healthy(); rctx.hadPartialOutput = !outcome.result.rows.isEmpty(); rctx.errorMessage = outcome.result.error;
                            if (canTransparentlyRetryAfterDisconnect(rctx)) { sessions.erase(key); resetAttempt(); continue; }
                            if (shouldEvictSessionOnError(active.db->healthy(), outcome.result.error)) { sessions.erase(key); outcome.sessionClosed = true; }
                        }
                        if (options.redisKey) outcome.results << outcome.result;
                    } else {
                        int sourceEnd = 0; qint64 remBytes = origMaxBytes;
                        for(const auto& line:lines) {
                            const int sourceBegin = sourceEnd; sourceEnd = sourceBegin + int(line.size()) + 1;
                            if(cancel->load())break;
                            const auto parsed=parseRedisCommand(line); if(parsed.arguments.isEmpty() && parsed.error.isEmpty())continue;
                            if(outcome.results.size()>=sql::maxQueryStatements || remBytes<128) { outcome.result.error="已达到 Redis 批处理结果上限，请分批执行"; break; }
                            const auto command = classifyRedisConsoleCommand(parsed);
                            const bool isFlush = (command == RedisConsoleCommand::FlushDatabase || command == RedisConsoleCommand::FlushInstance);
                            const bool isMulti = !parsed.arguments.isEmpty() && QStringList{QStringLiteral("MULTI"),QStringLiteral("WATCH")}.contains(parsed.arguments.front().toUpper());
                            QueryLimits curLimits = limits; curLimits.maxBytes = remBytes;
                            QueryResult r;
                            if (isFlush) { RedisOperationRequest flush; flush.operation = command == RedisConsoleCommand::FlushDatabase ? RedisOperation::FlushDatabase : RedisOperation::FlushInstance; flush.value = parsed.arguments.value(1); r = active.db->redisOperation(flush, curLimits, cancel); }
                            else r = active.db->execute(line, curLimits, cancel);
                            if (!r.error.isEmpty() && outcome.executedStatements == 0 && !outcome.sessionContextChanged && !isFlush) {
                                SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = r.cancelled || cancel->load(); rctx.readOnlyOperation = isReadOnlyRedisCommand(line); rctx.sessionHealthy = active.db->healthy(); rctx.hadPartialOutput = !r.rows.isEmpty(); rctx.errorMessage = r.error;
                                if (canTransparentlyRetryAfterDisconnect(rctx)) { retryRedis = true; break; }
                            }
                            ++outcome.attemptedStatements;
                            if (options.traceStatements) outcome.statementTrace << QueryStatementTrace{outcome.attemptedStatements - 1, sourceBegin, sourceEnd - 1, queryTraceText(line)};
                            if (isMulti) outcome.sessionContextChanged = true;
                            outcome.result = r; remBytes -= outcome.result.cachedBytes; outcome.result.statementIndex = outcome.attemptedStatements - 1; outcome.results << outcome.result; ++outcome.executedStatements;
                            if(!outcome.result.error.isEmpty() || outcome.result.cancelled) {
                                if (!outcome.result.error.isEmpty() && shouldEvictSessionOnError(active.db->healthy(), outcome.result.error)) { sessions.erase(key); outcome.sessionClosed = true; }
                                break;
                            }
                        }
                        if (retryRedis) { sessions.erase(key); resetAttempt(); continue; }
                    }
                } catch(const std::exception& error) {
                    outcome.result.error=QString::fromUtf8(error.what());
                    const bool readOnlyFallback = options.redisScan.has_value() || options.redisKey.has_value();
                    SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = cancel->load(); rctx.readOnlyOperation = readOnlyFallback; rctx.sessionHealthy = false; rctx.errorMessage = outcome.result.error;
                    sessions.erase(key);
                    if (canTransparentlyRetryAfterDisconnect(rctx)) { resetAttempt(); continue; }
                    outcome.sessionClosed=true;
                }
                break;
            }
            outcome.result.cancelled|=cancel->load();
            if(cancel->load() && sessions.erase(key))outcome.sessionClosed=true;
            outcome.result.elapsedMs=timer.elapsed();
            return outcome;
        }
        sql::ScriptLimits scriptLimits;
        scriptLimits.statements = std::clamp(options.statementLimit, 1, sql::maxQueryStatements);
        if(options.analyzeOnly) {
            outcome.analyzedOnly=true;
            try {
                const auto d=connectionScriptDialect(profile);
                const auto bytes=script.toUtf8();const auto spans=sql::splitStatements(bytes.toStdString(),d,scriptLimits);
                outcome.analysis=analyzeQueryScript(profile,options.schema,std::string_view(bytes.constData(),bytes.size()),spans,cancel);
            }catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());}
            outcome.result.cancelled=cancel->load();outcome.result.elapsedMs=timer.elapsed();
            const auto existing=sessions.find(key);if(existing!=sessions.end() && existing->second.db)outcome.transactionState=existing->second.db->transactionState();
            return outcome; // Deliberately before session(), authentication and all database calls.
        }
        if(options.explain){
            outcome.explained=true;outcome.estimatedPlan.driver=profile.driver;try{if(options.bindings.size()>1)throw std::runtime_error("执行计划只能绑定一条语句");auto bytes=script.toUtf8();auto d=connectionScriptDialect(profile);auto spans=sql::splitStatements(bytes.toStdString(),d,scriptLimits);outcome.analysis=analyzeQueryScript(profile,options.schema,std::string_view(bytes.constData(),bytes.size()),spans,cancel);if(cancel->load())return cancelledBeforeExecution();outcome.result=readQueryPlan(profile,script,limits,cancel,connected,options.schema,&outcome.estimatedPlan.request,
                options.bindings.isEmpty() ? nullptr : &options.bindings.front());auto trace=std::move(outcome.estimatedPlan.request);outcome.estimatedPlan=decodeEstimatedPlan(profile.driver,outcome.result);outcome.estimatedPlan.request=std::move(trace);outcome.results<<outcome.result;}catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());outcome.estimatedPlan.warning=outcome.result.error;}
            outcome.result.cancelled|=cancel->load();auto existing=sessions.find(key);if(existing!=sessions.end() && existing->second.db)outcome.transactionState=existing->second.db->transactionState();outcome.result.elapsedMs=timer.elapsed();return outcome;
        }
        try {
            if(cancel->load())return cancelledBeforeExecution();
            const auto dialect=connectionScriptDialect(profile);
            auto bytes=script.toUtf8();std::vector<sql::StatementSpan> statements;if(options.transaction==TransactionAction::None)statements=sql::splitStatements(bytes.toStdString(),dialect,scriptLimits);
            if(options.transaction==TransactionAction::None)outcome.analysis=analyzeQueryScript(profile,options.schema,std::string_view(bytes.constData(),bytes.size()),statements,cancel);
            const bool bigQueryScript=profile.driver==DatabaseKind::BigQuery &&
                options.transaction==TransactionAction::None && bigQueryTransactionScript(script);
            if (bigQueryScript) {
                if (!options.bindings.isEmpty())
                    throw std::runtime_error("BigQuery 事务脚本请在脚本中声明和使用变量。");
                statements={{0,std::size_t(bytes.size()),true}};
            }
            QHash<int, const BoundQueryStatement*> bindings;
            for (const auto& bound : options.bindings) {
                if (bound.index < 0 || std::size_t(bound.index) >= statements.size() ||
                    bound.sql.isEmpty() || bound.values.isEmpty() || bindings.contains(bound.index))
                    throw std::runtime_error("SQL 参数与待执行语句不匹配");
                const auto original = sql::statementSource(
                    std::string_view(bytes.constData(), bytes.size()), statements[bound.index], dialect);
                if (bound.original != QString::fromUtf8(original.data(), int(original.size())))
                    throw std::runtime_error("SQL 已变化，请重新绑定参数");
                bindings.insert(bound.index, &bound);
            }
            if(cancel->load())return cancelledBeforeExecution();
            const bool preExecReadOnly = !statements.empty() && options.transaction == TransactionAction::None && [&] {
                const auto s0 = sql::statementSource(std::string_view(bytes.constData(), bytes.size()), statements[0], dialect);
                return isReadOnlySqlStatement(QString::fromUtf8(s0.data(), int(s0.size())), dialect, statements[0].compound);
            }();
            for (int attempt = 0; attempt < 2; ++attempt) {
            bool reused = false, retryWholeSql = false, stmtReadOnly = preExecReadOnly, stmtTxActive = false, stmtProtected = false;
            try {
            QElapsedTimer connectTimer; connectTimer.start(); auto& active=session(profile,options.sessionId,&reused); const qint64 connectUs = qMax<qint64>(0, connectTimer.nsecsElapsed() / 1000); stmtProtected = active.protectedSessionContext; if (const auto f = evaluateFaultPoint("query.after_connect", cancel); f.triggered() && f.action == FaultAction::FailWithError) throw std::runtime_error(f.errorMessage.isEmpty() ? "Injected fault at query.after_connect" : f.errorMessage.toStdString());
            if(active.schema!=options.schema){
                const auto transactionState=active.db->transactionState(); stmtTxActive = (transactionState != TransactionState::Idle && transactionState != TransactionState::Unavailable);
                if(stmtTxActive)throw std::runtime_error("请先提交或回滚当前事务，再切换 Schema");
                if (options.schema.isEmpty()) { active.db.reset(); active.resetCatalogContext(); active.db = connectDatabase(profile); active.schema.clear(); }
                else{try{applyQuerySchema(*active.db,profile,options.schema,cancel);active.schema=options.schema;}catch(...){active.db.reset();throw;}}
            }
            if(connected)connected();outcome.serverVersion=active.db->serverVersion();outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);active.db->setAutoCommit(options.autoCommit);active.autoCommit=options.autoCommit;
            auto publishCatalogChange=[&](bool rolledBack) {
                const auto state = active.db->transactionState();
                if(active.catalogChangesPending && (state==TransactionState::Idle || state==TransactionState::Unavailable)) {
                    if (!rolledBack) {
                        outcome.catalogChanged = true;
                        outcome.committedCatalogDatabases.merge(active.pendingCatalogDatabases);
                    }
                    active.pendingCatalogDatabases = {};
                    active.catalogChangesPending=false;
                }
            };
            QVector<QString> resultSourceStatements;
            int lastMutationResultIndex = -1;
            if (isCqlFamily(profile.driver)) active.db->setCqlConsistency(options.cassandraConsistency, cancel);
            if(options.transaction!=TransactionAction::None) { if(options.transaction==TransactionAction::Commit && active.db->transactionState()==TransactionState::Failed)
                    throw std::runtime_error("事务已失败，请先回滚，不能提交");
                outcome.result=active.db->transaction(options.transaction,cancel);
                outcome.results<<outcome.result;
                if(outcome.result.error.isEmpty() && !outcome.result.cancelled)
                    publishCatalogChange(options.transaction==TransactionAction::Rollback);
            }
            else {
                bool rollbackScript = false;
                const auto rollback = qScopeGuard([&] {
                    if (!rollbackScript)
                        return;
                    try {
                        const auto state = active.db->transactionState();
                        if (state == TransactionState::Active || state == TransactionState::Failed) {
                            const auto result = active.db->transaction(TransactionAction::Rollback, cancellation());
                            outcome.scriptRolledBack = result.error.isEmpty() && !result.cancelled &&
                                active.db->transactionState() == TransactionState::Idle;
                            if (outcome.scriptRolledBack)
                                publishCatalogChange(true);
                        }
                    } catch (const std::exception &) {}
                    if (!outcome.scriptRolledBack)
                        outcome.result.executionUnknown = true;
                });
                if (options.atomicScript) {
                    if (active.db->transactionState() != TransactionState::Idle)
                        throw std::runtime_error("请结束当前事务后再执行 Agent SQL");
                    const auto began = active.db->transaction(TransactionAction::Begin, cancel);
                    rollbackScript = active.db->transactionState() == TransactionState::Active;
                    if (!rollbackScript || !began.error.isEmpty() || began.cancelled)
                        throw std::runtime_error(began.error.isEmpty() ? "无法建立 Agent SQL 事务" : began.error.toStdString());
                }
                qint64 remaining=limits.maxBytes;
                QString databaseLookup;
                if (options.trackSessionDatabase) {
                    if (isMySqlFamily(profile.driver)) databaseLookup = "SELECT DATABASE()";
                    else if (profile.driver == DatabaseKind::SQLServer) databaseLookup = "SELECT DB_NAME()";
                    else if (profile.driver==DatabaseKind::Snowflake) databaseLookup="SELECT CURRENT_DATABASE()";
                    else if (profile.driver==DatabaseKind::DatabricksSql) databaseLookup="SELECT current_catalog()";
                }
                bool usedDatabase = false; std::size_t previousByte = 0;
                int inlineExplainIdx = -1, nonEmptyResultCount = 0; QString inlineExplainSql;
                int previousPosition = 0; ScriptErrorCollector scriptErrors; scriptErrors.enabled = options.continueOnError && !options.atomicScript;
                for(std::size_t i=0;i<statements.size();++i){outcome.failedStatement=int(i);auto span=statements[i];auto original=sql::statementSource(std::string_view(bytes.constData(),bytes.size()),span,dialect);auto text=QString::fromUtf8(original.data(),int(original.size()));outcome.statements<<text.left(4096);
                    if(cancel->load()){outcome.result.cancelled=true;break;}
                    if(outcome.results.size()>=256 || remaining<128){outcome.result.error="本批结果已达到 256 个结果 / 总缓存上限，剩余语句尚未执行，请分批运行";break;}
                    auto words=sql::lex(text.toStdString(),dialect).tokens;QString first;for(auto t:words)if(t.kind!=sql::TokenKind::Comment){auto utf=text.toUtf8();first=QString::fromUtf8(utf.mid(t.begin,t.end-t.begin)).toUpper();break;}
                    if((first=="COMMIT" || first=="END") && active.db->transactionState()==TransactionState::Failed)throw std::runtime_error("事务已失败，请执行 ROLLBACK");
                    const bool control=QStringList{"BEGIN","START","COMMIT","ROLLBACK","ABORT","SAVEPOINT","RELEASE","END"}.contains(first);
                    if(!options.autoCommit && !control && active.db->transactionState()==TransactionState::Idle){auto began=active.db->transaction(TransactionAction::Begin,cancel);if(!began.error.isEmpty())throw std::runtime_error(began.error.toStdString());}
                    const auto* analysis = i < std::size_t(outcome.analysis.statements.size()) ?
                        &outcome.analysis.statements[int(i)] : nullptr;
                    const bool analyzed = analysis && analysis->index == int(i) &&
                        analysis->state == SqlAnalysisState::Parsed;
                    const bool explainedDdl = first == "EXPLAIN" && analysis &&
                        analysis->index == int(i) && analysis->explainCreatesObject;
                    const bool recoveredCatalog = profile.driver == DatabaseKind::TiDB &&
                        (first == "RECOVER" || first == "FLASHBACK");
                    const bool catalogShape = explainedDdl || recoveredCatalog ||
                        QStringList{"CREATE","ALTER","DROP","RENAME","COMMENT"}.contains(first);
                    if (explainedDdl && analysis->explainCreatesTemporaryObject)
                        outcome.sessionContextChanged = true;
                    const bool trackedUse = !databaseLookup.isEmpty() && first == "USE" && !span.compound;
                    const bool structure = catalogShape || (!trackedUse &&
                        QStringList{"TRUNCATE","GRANT","REVOKE","SET","USE","DO","CALL","EXEC","EXECUTE","DECLARE","DISCARD"}.contains(first));
                    if(structure && !outcome.metadataChanged){outcome.metadataChanged=true;if(structureChanged)structureChanged();}
                    if (!trackedUse && QStringList{"SET","USE","DECLARE","DISCARD","CALL","EXEC","EXECUTE","DO"}.contains(first))
                        outcome.sessionContextChanged = true;
                    if(first=="SELECT")for(auto token:words)if(token.kind==sql::TokenKind::Word && text.toUtf8().mid(token.begin,token.end-token.begin).toUpper()=="SET_CONFIG")outcome.sessionContextChanged=true;
                    if(first=="CREATE")for(auto token:words)if(token.kind==sql::TokenKind::Word){auto raw=text.toUtf8().mid(token.begin,token.end-token.begin).toUpper();if(raw=="TEMP" || raw=="TEMPORARY")outcome.sessionContextChanged=true;}
                    QueryLimits current=limits;current.maxBytes=remaining;current.collectServerOutput=true;QElapsedTimer statementTimer;statementTimer.start();++outcome.attemptedStatements;
                    const auto* bound = bindings.value(int(i)); int traceBegin = 0, traceEnd = 0;
                    if (options.traceStatements) {
                        const int begin = previousPosition + int(QString::fromUtf8(bytes.constData() + previousByte, int(span.begin - previousByte)).size());
                        previousPosition = begin + int(text.size()); previousByte = span.begin + original.size();
                        int leadingSpace = 0; while (leadingSpace < text.size() && text.at(leadingSpace).isSpace()) ++leadingSpace;
                        traceBegin = begin + leadingSpace; traceEnd = previousPosition;
                        outcome.statementTrace << QueryStatementTrace{int(i), traceBegin, traceEnd, queryTraceText(bound ? bound->sql : text)};
                    }
                    StatementExecutionProgress progress;
                    if (onProgress) {
                        progress.sessionId = options.sessionId; progress.statementIndex = int(i) + 1;
                        progress.totalStatements = int(statements.size()); progress.sqlPreview = text.simplified().left(240);
                        progress.begin = traceBegin; progress.end = traceEnd; onProgress(progress);
                    }
                    const auto reportCompletion = [&](const QueryResult &result) {
                        if (!onProgress) return;
                        progress.completed = true; progress.succeeded = result.error.isEmpty() && !result.cancelled && !result.executionUnknown;
                        progress.cancelled = result.cancelled; progress.elapsedMs = result.elapsedMs;
                        progress.rowOrAffectedCount = result.rows.isEmpty() ? result.affectedRows : result.rows.size();
                        progress.error = result.error.left(240); progress.serverMessages = result.serverMessages; progress.serverMessagesTruncated = result.serverMessagesTruncated; onProgress(progress);
                    };
                    QueryResult result;
                    const auto txBefore = active.db->transactionState();
                    stmtTxActive = (txBefore != TransactionState::Idle && txBefore != TransactionState::Unavailable);
                    stmtReadOnly = isReadOnlySqlStatement(text, dialect, span.compound);
                    stmtProtected = active.protectedSessionContext;
                    Database::ProgressGuard progressGuard(*active.db, [&](double pct, qint64 rows, qint64 total) { if (onProgress) onProgress({options.sessionId, int(i) + 1, int(statements.size()), {}, false, true, false, 0, 0, {}, int(span.begin), int(span.end), pct, rows, total}); });
                    try {
                        const bool usePreview = preview && i == 0 && !span.compound && (first == "SELECT" || first == "WITH");
                        const bool useCursor = !span.compound && (!options.pageCursor.isEmpty() || quesail::supportsQueryCursorPaging(profile.driver));
                        result = executeStatementInstrumented(*active.db, profile, text, bound, span.compound, usePreview, useCursor, current, options.pageCursor, cancel, preview, flushPreview, options.traceContext ? &*options.traceContext : nullptr, connectUs, reused);
                    } catch (const std::exception &error) {
                        result.error = QString::fromUtf8(error.what()); result.cancelled = cancel->load(); result.elapsedMs = statementTimer.elapsed();
                        SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = result.cancelled || cancel->load(); rctx.readOnlyOperation = stmtReadOnly; rctx.inActiveTransaction = stmtTxActive; rctx.atomicScript = options.atomicScript; rctx.protectedSessionContext = stmtProtected; rctx.sessionHealthy = active.db->healthy(); rctx.hadPartialOutput = !result.rows.isEmpty(); rctx.executedStatements = outcome.executedStatements; rctx.errorMessage = result.error;
                        if (i == 0 && canTransparentlyRetryAfterDisconnect(rctx)) { retryWholeSql = true; break; }
                        if (!scriptErrors.enabled || result.cancelled || cancel->load() || !active.db->healthy()) { reportCompletion(result); throw; }
                    }
                    result.elapsedMs = statementTimer.elapsed(); if (!result.traceId.isEmpty()) { outcome.traceId = result.traceId; outcome.traceparent = result.traceparent; }
                    if (i == 0 && !result.error.isEmpty()) {
                        SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = result.cancelled || cancel->load(); rctx.readOnlyOperation = stmtReadOnly; rctx.inActiveTransaction = stmtTxActive; rctx.atomicScript = options.atomicScript; rctx.protectedSessionContext = stmtProtected; rctx.sessionHealthy = active.db->healthy(); rctx.hadPartialOutput = !result.rows.isEmpty(); rctx.executedStatements = outcome.executedStatements; rctx.errorMessage = result.error;
                        if (canTransparentlyRetryAfterDisconnect(rctx)) { retryWholeSql = true; break; }
                    }
                    reportCompletion(result);
                    const QString commentTitle = extractLeadingSqlCommentTitle(text);
                    if (!commentTitle.isEmpty()) result.title = commentTitle;
                    auto more=std::move(result.moreResults);result.moreResults.clear();result.statementIndex=int(i);outcome.results<<result;outcome.result=result;remaining-=result.cachedBytes;
                    resultSourceStatements << (more.isEmpty() ? text : QString{});
                    if (!result.columns.isEmpty()) { ++nonEmptyResultCount; if (!span.compound && first == "EXPLAIN" && result.error.isEmpty() && !result.cancelled && !result.rows.isEmpty()) { inlineExplainIdx = int(outcome.results.size()) - 1; inlineExplainSql = text; } }
                    if (result.error.isEmpty() && !result.cancelled) {
                        if(profile.driver==DatabaseKind::Firebird && first=="SET")active.protectedSessionContext=true;
                        usedDatabase |= trackedUse;
                        if (first == "USE" && !profile.http.enabled) active.catalogDatabase = analyzed && !result.executionUnknown ? analysis->useDatabase : QString{};
                        if (catalogShape && !result.executionUnknown) {
                            if (analyzed) active.pendingCatalogDatabases.merge(analysis->ddlDatabases);
                            // A USE may have run in a previous submission on this
                            // very session. Do not infer it from the editor's scope.
                            if ((analyzed && analysis->ddlUsesSessionDatabase) ||
                                (!analyzed && !active.catalogDatabase.isEmpty()))
                                active.pendingCatalogDatabases.add(active.catalogDatabase.isEmpty()
                                    ? profile.database : active.catalogDatabase);
                        }
                        active.catalogChangesPending|=catalogShape;
                        publishCatalogChange(first=="ROLLBACK");
                    }
                    int extraIdx = 1;
                    for(auto extra:more){
                        if(outcome.results.size()>=256 || extra.cachedBytes>remaining){outcome.result.truncated=true;break;}
                        if (!commentTitle.isEmpty()) extra.title = QString("%1 (%2)").arg(commentTitle).arg(extraIdx + 1);
                        if (!extra.columns.isEmpty()) ++nonEmptyResultCount;
                        ++extraIdx; remaining-=extra.cachedBytes;extra.statementIndex=int(i);outcome.results<<std::move(extra); resultSourceStatements << QString{};
                    }
                    if (!stmtReadOnly)
                        lastMutationResultIndex = int(outcome.results.size()) - 1;
                    ++outcome.executedStatements;
                    if (!result.error.isEmpty() || result.cancelled) {
                        if (result.cancelled || cancel->load() || !scriptErrors.enabled || !active.db->healthy()) break;
                        scriptErrors.recordFailure(int(i), result.error); outcome.failedStatement = -1; continue;
                    }
                    outcome.failedStatement = -1;
                    if (options.atomicScript && active.db->transactionState() != TransactionState::Active) {
                        outcome.result.error = "驱动提前结束了 Agent SQL 事务，已停止后续语句";
                        outcome.result.executionUnknown = true;
                        break;
                    }
                } if (retryWholeSql) { sessions.erase(key); resetAttempt(); continue; } scriptErrors.finalize(outcome);
                if (options.atomicScript && !cancel->load() && !outcome.result.cancelled &&
                    !outcome.result.executionUnknown && outcome.result.error.isEmpty() &&
                    outcome.attemptedStatements == int(statements.size())) {
                    const auto commit = active.db->transaction(TransactionAction::Commit, cancel);
                    if (commit.error.isEmpty() && !commit.cancelled && !commit.executionUnknown &&
                        active.db->transactionState() == TransactionState::Idle) {
                        rollbackScript = false;
                        outcome.scriptCommitted = true;
                        publishCatalogChange(false);
                    } else {
                        outcome.result.error = commit.error.isEmpty() ? "无法确认 Agent SQL 事务提交" : commit.error;
                        outcome.result.cancelled |= commit.cancelled;
                        outcome.result.executionUnknown |= commit.executionUnknown;
                    }
                }
                if (usedDatabase) {
                    const bool readDatabase = !outcome.sessionContextChanged && !cancel->load();
                    outcome.sessionContextChanged = true;
                    if (readDatabase) {
                        try {
                            const auto context = active.db->execute(databaseLookup, QueryLimits{1, 4096, 1024}, cancel);
                            if (context.error.isEmpty() && !context.cancelled && !context.rows.isEmpty() && !context.rows.first().isEmpty()) {
                                outcome.sessionDatabase = context.rows.first().first().toString();
                                if (profile.driver == DatabaseKind::SQLServer || isMySqlFamily(profile.driver)) active.catalogDatabase = outcome.sessionDatabase;
                            }
                        } catch (const std::exception&) { /* Keep user result if separate lookup fails. */ }
                    }
                }
                maybeProbeQuerySessionLanguageState(*active.db, profile.driver, outcome, outcome.statements, cancel);
                if (!outcome.explained && outcome.result.error.isEmpty() && !outcome.result.cancelled && nonEmptyResultCount == 1 && inlineExplainIdx >= 0 && inlineExplainIdx < outcome.results.size()) { if (auto p = decodeInlineExplainStatement(profile.driver, outcome.results[inlineExplainIdx], inlineExplainSql, profile.name, profile.database, options.schema, active.db->serverVersion())) { outcome.estimatedPlan = std::move(*p); outcome.explained = true; } }
            }
            outcome.transactionState=active.db->transactionState();
            sqlElapsedMs = timer.elapsed();
            if (outcome.metadataChanged || outcome.sessionContextChanged || lastMutationResultIndex >= 0 || outcome.transactionState != TransactionState::Idle) active.sourceCache.clear();
            const bool bigquery=profile.driver==DatabaseKind::BigQuery;
            const bool autocommitOnly=(profile.driver==DatabaseKind::CnosDb || profile.driver==DatabaseKind::IoTDb || profile.driver==DatabaseKind::Tdengine) && outcome.transactionState==TransactionState::Unavailable;
            outcome.resultDataSources.resize(outcome.results.size());
            if (options.trackResultSource && (options.autoCommit || bigquery || autocommitOnly) && options.bindings.isEmpty() && (outcome.transactionState == TransactionState::Idle || bigquery || autocommitOnly) && !outcome.sessionContextChanged && !outcome.explained && !outcome.analyzedOnly && outcome.result.error.isEmpty() && !outcome.result.cancelled && !outcome.results.isEmpty()) {
                auto sourceProfile=profile; if (bigquery && !options.schema.isEmpty()) sourceProfile.database=profile.database.section('.',0,0)+"."+options.schema;
                bool assignedPrimarySource = false; int resolvedCount = 0;
                for (qsizetype r = 0; r < outcome.results.size() && resolvedCount < 32 && !cancel->load(); ++r) {
                    if (outcome.results[r].columns.isEmpty()) continue;
                    if (r > lastMutationResultIndex && !resultSourceStatements.value(r).isEmpty()) {
                        const QString &srcSql = resultSourceStatements[r];
                        auto cached = active.sourceCache.lookup(sourceProfile.database, options.schema, srcSql, options.allowExplicitColumnResultEditing, outcome.results[r], profile.driver);
                        if (cached) outcome.resultDataSources[r] = std::move(cached);
                        else if (options.deferResultSource && deferredSources) deferredSources->items.push_back({int(r), srcSql, outcome.results[r]});
                        else { auto source = queryDataSource(*active.db, sourceProfile, srcSql, cancel, &outcome.results[r], options.allowExplicitColumnResultEditing); if (source) { source->sourceSql = srcSql; active.sourceCache.store(sourceProfile.database, options.schema, srcSql, options.allowExplicitColumnResultEditing, *source); } outcome.resultDataSources[r] = std::move(source); }
                        ++resolvedCount;
                    }
                    if (!assignedPrimarySource && outcome.resultDataSources[r]) { outcome.dataSource = outcome.resultDataSources[r]; assignedPrimarySource = true; }
                }
                if (deferredSources && !deferredSources->items.isEmpty()) { deferredSources->sessionKey = key; deferredSources->sourceProfile = sourceProfile; deferredSources->schema = options.schema; deferredSources->sessionId = options.sessionId; deferredSources->executionId = options.executionId; deferredSources->allowExplicitColumns = options.allowExplicitColumnResultEditing; deferredSources->totalResults = int(outcome.results.size()); deferredSources->preResolved = outcome.resultDataSources; }
            }
            if(outcome.result.cancelled && profile.driver!=DatabaseKind::SQLite && !(profile.driver==DatabaseKind::DuckDb && active.db->healthy())){sessions.erase(key);outcome.sessionClosed=true;outcome.transactionState=TransactionState::Idle;}
            else if(!outcome.result.error.isEmpty() && shouldEvictSessionOnError(active.db->healthy(),outcome.result.error)){sessions.erase(key);outcome.sessionClosed=true;outcome.transactionState=TransactionState::Unknown;}
            break;
            }catch(const std::exception& e){
                outcome.result.error=QString::fromUtf8(e.what());auto it=sessions.find(key);const bool healthyAfter=(it!=sessions.end() && it->second.db)?it->second.db->healthy():false;
                SessionRetryContext rctx; rctx.reusedSession = reused; rctx.alreadyRetried = (attempt > 0); rctx.cancelled = cancel->load(); rctx.readOnlyOperation = stmtReadOnly; rctx.inActiveTransaction = stmtTxActive; rctx.atomicScript = options.atomicScript; rctx.protectedSessionContext = stmtProtected; rctx.sessionHealthy = healthyAfter; rctx.executedStatements = outcome.executedStatements; rctx.errorMessage = outcome.result.error;
                if(canTransparentlyRetryAfterDisconnect(rctx)){sessions.erase(key);resetAttempt();continue;}
                if(it!=sessions.end() && !it->second.db){sessions.erase(it);}else if(it!=sessions.end() && it->second.db){outcome.transactionState=it->second.db->transactionState();if(shouldEvictSessionOnError(healthyAfter,outcome.result.error)){sessions.erase(it);outcome.sessionClosed=true;outcome.transactionState=TransactionState::Unknown;}}
                break;
            }
            }
        }catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());auto it=sessions.find(key);if(it!=sessions.end() && !it->second.db){sessions.erase(it);}else if(it!=sessions.end() && it->second.db){outcome.transactionState=it->second.db->transactionState();if(shouldEvictSessionOnError(it->second.db->healthy(),outcome.result.error)){sessions.erase(it);outcome.sessionClosed=true;outcome.transactionState=TransactionState::Unknown;}}}
        if(cancel->load() && !outcome.scriptCommitted){outcome.result.cancelled=true;if(profile.driver!=DatabaseKind::SQLite && !(profile.driver==DatabaseKind::DuckDb && sessions.count(key) && sessions.at(key).db && sessions.at(key).db->healthy()) && sessions.erase(key)){outcome.sessionClosed=true;outcome.transactionState=TransactionState::Idle;}}
        if(!outcome.result.error.isEmpty() && outcome.failedStatement>=0 && outcome.failedStatements==0)outcome.result.error=quesail::trText(QString("第 %1 条语句失败：\n")).arg(outcome.failedStatement+1)+outcome.result.error;
        outcome.result.elapsedMs = sqlElapsedMs > 0 ? sqlElapsedMs : timer.elapsed();return outcome;
    }
};
namespace {
QString queryKey(const QString& profile,const QString& database,const QString& session){return profile+QChar(0x1f)+database+QChar(0x1f)+session;}
// Query analysis runs the bounded SQL parser before dispatching to the database.
// The default macOS worker stack is too small for unoptimized DDL parsing.
}
struct QueryLane {
    QThread thread;
    QueryWorker* worker=new QueryWorker;
    Cancellation token, sourceToken;
    QString profileId,database,sessionId;
    int count=0;
    bool busy=false,closing=false;
    QueryLane() {
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.setObjectName("quesail-query-session");
        thread.setStackSize(sql::compiler::workerStackBytes);
        thread.start();
    }
    ~QueryLane(){if(token)token->store(true);thread.quit();thread.wait();}
};
struct DataReadLane {
    QThread thread;
    QObject *worker = new QObject;
    std::unique_ptr<DataPageReader> reader;
    QTimer *idle = nullptr;

    DataReadLane() {
        worker->moveToThread(&thread);
        QObject::connect(&thread, &QThread::finished, worker, [this] { reader.reset(); });
        QObject::connect(&thread, &QThread::finished, worker, &QObject::deleteLater);
        thread.setObjectName("quesail-data-page");
        thread.start();
    }

    ~DataReadLane() {
        thread.quit();
        thread.wait();
    }

    DataPageReader &pageReader() {
        if (!idle) {
            idle = new QTimer(worker);
            idle->setSingleShot(true);
            QObject::connect(idle, &QTimer::timeout, worker, [this] { reader.reset(); });
        }
        idle->start(60000);
        if (!reader)
            reader = std::make_unique<DataPageReader>();
        return *reader;
    }
};
// Collect idle attachments on their owning threads before Firebird DDL.
// Named query tabs use separate workers; none of their transactions may be lost.
void QueryService::prepareDefinitionSessions(const ConnectionProfile& p,std::function<void(QString)> operation) {
    if(p.driver!=DatabaseKind::Firebird) {
        QMetaObject::invokeMethod(worker_,[operation=std::move(operation)]{operation({});},Qt::QueuedConnection);return;
    }
    struct Preparation {int pending=0;QString error;std::function<void(QString)> operation;};
    auto state=std::make_shared<Preparation>();state->operation=std::move(operation);
    QVector<QPair<QString,QPointer<QueryWorker>>> workers{{QString{},worker_}};
    for(const auto& entry:queryLanes_)
        if(entry.second->profileId==p.id && entry.second->database==p.database && !entry.second->closing)
            workers<<qMakePair(entry.first,QPointer<QueryWorker>(entry.second->worker));
    const auto finish=[this,state](const QString& error) {
        if(state->error.isEmpty())state->error=error;
        if(--state->pending==0)QMetaObject::invokeMethod(worker_,[state]{state->operation(state->error);},Qt::QueuedConnection);
    };
    const auto release=[this,p,state,workers,finish] {
      state->pending=workers.size();for(const auto& lane:dataReadLanes_)if(lane)++state->pending;
      for(const auto& entry:workers) {
        auto worker=entry.second;const auto key=entry.first;
        if(!worker){finish({});continue;}
        if(!key.isEmpty()) {const auto found=queryLanes_.find(key);if(found==queryLanes_.end() || found->second->closing || found->second->worker!=worker.data()){finish({});continue;}}
        QMetaObject::invokeMethod(worker,[this,worker,p,key,finish] {
            QString error;try{worker->releaseFirebirdDefinitionSessions(p);}catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            const auto count=int(worker->sessions.size());const auto ids=worker->connectedProfiles();
            QMetaObject::invokeMethod(this,[this,key,count,ids,error,finish] {
                if(key.isEmpty())updateSessions(count,ids);
                else {const auto found=queryLanes_.find(key);if(found!=queryLanes_.end()){if(count)found->second->count=count;else queryLanes_.erase(found);}publishSessions();}
                finish(error);
            },Qt::QueuedConnection);
        },Qt::QueuedConnection);
      }
      for(const auto& entry:dataReadLanes_)if(auto* lane=entry.get())
        QMetaObject::invokeMethod(lane->worker,[this,lane,p,finish] {
            QString error;try{if(lane->reader)lane->reader->invalidate(p.id,p.database,true);}catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            QMetaObject::invokeMethod(this,[finish,error]{finish(error);},Qt::QueuedConnection);
        },Qt::QueuedConnection);
    };
    // Validate every tab before releasing any attachment or data reader.
    state->pending=workers.size();const auto cancel=cancellation_;
    const auto checked=[this,state,release](const QString& error) {
        if(state->error.isEmpty())state->error=error;
        if(--state->pending!=0)return;
        if(state->error.isEmpty())release();
        else QMetaObject::invokeMethod(worker_,[state]{state->operation(state->error);},Qt::QueuedConnection);
    };
    for(const auto& entry:workers) {
        auto worker=entry.second;if(!worker){checked({});continue;}
        QMetaObject::invokeMethod(worker,[this,worker,p,cancel,checked] {
            QString error;try{error=worker->checkFirebirdDefinitionChange(p,cancel);}catch(const std::exception& e){error=QString::fromUtf8(e.what());}
            QMetaObject::invokeMethod(this,[checked,error]{checked(error);},Qt::QueuedConnection);
        },Qt::QueuedConnection);
    }
}
bool QueryService::busy()const{if(busy_ || !dataReads_.isEmpty())return true;for(const auto& entry:queryLanes_)if(entry.second->busy || entry.second->closing)return true;return false;}
bool QueryService::runQuery(const ConnectionProfile& profile,const QString& sql,QueryLimits limits,QueryExecutionOptions options){
    if(operationBusy())return false;int active=0;for(const auto& entry:queryLanes_)if(entry.second->busy)++active;if(active>=4)return false;
    const auto key=queryKey(profile.id,profile.database,options.sessionId);auto found=queryLanes_.find(key);
    if(found==queryLanes_.end()){
        if(queryLanes_.size()>=16)return false;auto lane=std::make_unique<QueryLane>();lane->profileId=profile.id;lane->database=profile.database;lane->sessionId=options.sessionId;found=queryLanes_.emplace(key,std::move(lane)).first;
    }
    auto* lane=found->second.get();if(lane->busy || lane->closing)return false;if(lane->sourceToken)lane->sourceToken->store(true);lane->busy=true;lane->token=cancellation();auto token=lane->token;auto srcToken=cancellation();lane->sourceToken=srcToken;
    QMetaObject::invokeMethod(lane->worker,[this,lane,key,profile,sql,limits,options,token,srcToken]{
        auto dispatcher = std::make_shared<QueryPreviewDispatcher>(token,
            [this, id = options.sessionId, token](QueryResult &&batch, std::shared_ptr<QSemaphore> deliverySlots) mutable {
                QMetaObject::invokeMethod(this, [this, id, token, deliverySlots, b = std::move(batch)]() mutable {
                    if (!token->load()) emit previewReady(id, std::move(b));
                    deliverySlots->release();
                }, Qt::QueuedConnection);
            });
        auto preview = [dispatcher](const QueryResult &partial) { dispatcher->onRow(partial); };
        auto flushPreview = [dispatcher](const QueryResult &finalResult) { dispatcher->flush(finalResult); };
        auto onProgress = [this](const StatementExecutionProgress &progress) {
            QMetaObject::invokeMethod(this, [this, progress] { emit statementProgress(progress); }, Qt::QueuedConnection);
        };
        DeferredResultSourceTask deferredTask;
        auto outcome = lane->worker->execute(profile, sql, limits, token, options,
            [this, lane, options] {
                const int count = lane->worker->sessions.size() + (options.explain ? 1 : 0);
                QMetaObject::invokeMethod(this, [this, lane, count] { lane->count = count; publishSessions(); }, Qt::QueuedConnection);
            },
            [this, profile] {
                QMetaObject::invokeMethod(this, [this, profile] { invalidateMetadata(profile.id, supportsVectorService(profile.driver) ? QString{} : profile.database); }, Qt::QueuedConnection);
            }, preview, onProgress, flushPreview, &deferredTask);
        const int count = lane->worker->sessions.size();
        QMetaObject::invokeMethod(this,[this,lane,key,count,outcome=std::move(outcome)]()mutable{
            lane->count=count;lane->busy=false;if(!count && !lane->closing)queryLanes_.erase(key);
            publishCatalogChanges(outcome);publishSessions();emit completed(std::move(outcome));
        },Qt::QueuedConnection);
        if (!deferredTask.items.isEmpty() && !token->load() && !srcToken->load()) {
            QMetaObject::invokeMethod(lane->worker, [this, lane, srcToken, deferredTask = std::move(deferredTask)]() mutable {
                if (srcToken->load()) return;
                auto it = lane->worker->sessions.find(deferredTask.sessionKey);
                if (it == lane->worker->sessions.end() || !it->second.db || !it->second.db->healthy() || it->second.db->transactionState() == TransactionState::Active) return;
                auto update = resolveDeferredResultSources(*it->second.db, it->second.sourceCache, deferredTask, srcToken);
                if (!srcToken->load()) QMetaObject::invokeMethod(this, [this, update = std::move(update)]() mutable { emit resultSourcesReady(std::move(update)); }, Qt::QueuedConnection);
            }, Qt::QueuedConnection);
        }
    },Qt::QueuedConnection);return true;
}
void QueryService::closeQueryLanes(const QString& profileId,const QString* database,const QString* sessionId){
    for(auto& entry:queryLanes_){auto* lane=entry.second.get();if(lane->profileId!=profileId || (database && lane->database!=*database) || (sessionId && lane->sessionId!=*sessionId) || lane->closing)continue;
        lane->closing=true;if(lane->token)lane->token->store(true);if(lane->sourceToken)lane->sourceToken->store(true);const auto key=entry.first;
        QMetaObject::invokeMethod(lane->worker,[this,lane,key]{lane->worker->sessions.clear();QMetaObject::invokeMethod(this,[this,key]{queryLanes_.erase(key);publishSessions();},Qt::QueuedConnection);},Qt::QueuedConnection);
    }
}
void QueryService::cancelQuery(const QString& profileId,const QString& database,const QString& sessionId){auto it=queryLanes_.find(queryKey(profileId,database,sessionId));if(it!=queryLanes_.end()){if(it->second->token)it->second->token->store(true);if(it->second->sourceToken)it->second->sourceToken->store(true);}}
void QueryService::publishSessions(){
    int count=metadataCount_;auto ids=metadataProfiles_;for(const auto& entry:queryLanes_)if(entry.second->count){count+=entry.second->count;if(!ids.contains(entry.second->profileId))ids<<entry.second->profileId;}
    const bool cc=sessionCount_!=count,ic=connectedProfiles_!=ids;sessionCount_=count;connectedProfiles_=ids;if(cc)emit sessionCountChanged(count);if(cc||ic)emit connectionStatesChanged(ids);
}
QueryService::QueryService(QObject* parent) : QObject(parent), worker_(new QueryWorker), metadataWorker_(new QObject), metadataDiskWorker_(new QObject) {
    qRegisterMetaType<MetadataResult>();qRegisterMetaType<MetadataSnapshotPtr>();qRegisterMetaType<StatementExecutionProgress>();qRegisterMetaType<QueryResultSourcesUpdate>();
    qRegisterMetaType<QVector<CatalogChildCount>>();
    qRegisterMetaType<MysqlEventResult>();
    qRegisterMetaType<ScheduledJobResult>();
    qRegisterMetaType<Db2TableMoveState>();
    qRegisterMetaType<Db2TableMoveResult>();
    qRegisterMetaType<SqlServerIndexedViewState>();
    qRegisterMetaType<CatalogObjectDetails>();qRegisterMetaType<CatalogObjectChangeResult>();qRegisterMetaType<CatalogBatchDropResult>();qRegisterMetaType<CatalogDependencyResult>();
    qRegisterMetaType<SourceDesignResult>();qRegisterMetaType<TableTaskResult>();qRegisterMetaType<NamespaceOptions>();qRegisterMetaType<NamespaceResult>();qRegisterMetaType<QueryOutcome>(); qRegisterMetaType<CatalogResult>(); qRegisterMetaType<TableDesignResult>();qRegisterMetaType<DataPageResult>();qRegisterMetaType<DataCommitResult>(); worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_.setObjectName("quesail-catalog-worker");
    thread_.setStackSize(sql::compiler::workerStackBytes);
    thread_.start();
    metadataWorker_->moveToThread(&metadataThread_);
    connect(&metadataThread_, &QThread::finished, metadataWorker_, &QObject::deleteLater);
    metadataThread_.setObjectName("quesail-metadata-worker"); metadataThread_.start();
    metadataDiskWorker_->moveToThread(&metadataDiskThread_);
    connect(&metadataDiskThread_, &QThread::finished, metadataDiskWorker_, &QObject::deleteLater);
    metadataDiskThread_.setObjectName("quesail-metadata-disk");
    metadataDiskThread_.start();
    idleReapTimer_ = new QTimer(this); idleReapTimer_->setInterval(60000); connect(idleReapTimer_, &QTimer::timeout, this, [this] { reapIdleSessions(); }); idleReapTimer_->start(); setIdleSessionTimeoutMinutes(15);
}
QueryService::~QueryService() {
    if (metadataCancellation_)
        metadataCancellation_->store(true);
    cancel();
    metadataDiskThread_.quit();
    metadataThread_.quit();
    thread_.quit();
    metadataDiskThread_.wait();
    metadataThread_.wait();
    thread_.wait();
    for (auto &lane : dataReadLanes_)
        lane.reset();
    queryLanes_.clear();
}
bool QueryService::run(const ConnectionProfile& profile,const QString& sql,QueryLimits limits,QueryExecutionOptions options) {
    if(!options.sessionId.isEmpty())return runQuery(profile,sql,limits,options);
    if(busy())return false;
    busy_ = true; cancellation_ = cancellation(); auto token = cancellation_;
    QMetaObject::invokeMethod(worker_, [this, profile, sql, limits, token, options] {
        const auto onProgress = [this](const StatementExecutionProgress &progress) {
            emit statementProgress(progress);
        };
        auto outcome = worker_->execute(profile, sql, limits, token, options, {},
            [this, profile] {
                QMetaObject::invokeMethod(this, [this, profile] {
                    invalidateMetadata(profile.id, supportsVectorService(profile.driver) ? QString{} : profile.database);
                }, Qt::QueuedConnection);
            }, {}, onProgress);
        const int count = worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this, [this, count, ids, outcome = std::move(outcome)]() mutable {
            publishCatalogChanges(outcome);
            busy_ = false; updateSessions(count,ids); emit completed(std::move(outcome));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
void QueryService::setMetadataCachePath(QString path) {
    if (metadataPath_ == path) return;
    metadataPath_ = std::move(path);
    for (auto &read : metadataReads_) read.superseded = true;
    pendingMetadataInvalidations_.clear();
}
bool QueryService::metadata(const ConnectionProfile& original, const QString& database,
                            const QString& schema, QString requestId, bool refresh,
                            MetadataRefreshPolicy policy) {
    if(metadataPath_.isEmpty() || metadataReads_.size()>=8 || (refresh && (busy() || metadataRefreshing_)))return false;
    if(refresh){metadataRefreshing_=true;metadataCancellation_=cancellation();}
    auto token=refresh?metadataCancellation_:cancellation();auto profile=original;
    if (profile.driver==DatabaseKind::SparkSql || (canUseSparkObjectDialect(profile) && !database.isEmpty()))
        profile=scopeSparkCatalog(std::move(profile),database);
    else if (profile.driver==DatabaseKind::Kylin) {
        try { profile=scopeKylinProject(profile,database); }
        catch (const std::exception&) {
            if (refresh) metadataRefreshing_=false;
            return false;
        }
    } else if (profile.driver!=DatabaseKind::Kyuubi) profile.database=metadataDatabase(profile,database);
    const auto scope=profile.driver==DatabaseKind::Kyuubi ? database : profile.database;
    if(refresh){metadataProfileId_=profile.id;metadataDatabase_=scope;}
    // TTL revalidation is not a schema change. Keep the last directory for
    // suggestions while collecting a replacement. A real invalidation still
    // supersedes this read and all disk reads in the same scope.
    const bool revalidate = refresh && policy == MetadataRefreshPolicy::Revalidate;
    if (refresh && !revalidate) invalidateMetadata(profile.id, scope, false);
    const auto epoch = ++metadataSequence_;
    const auto path = metadataPath_;
    const auto pending = pendingMetadataInvalidations_.constFind(profile.id);
    const bool invalidationPending = !refresh && pending != pendingMetadataInvalidations_.cend() &&
        (pending->contains(QString{}) || pending->contains(scope));
    metadataReads_.insert(epoch, MetadataReadScope{profile.id, scope});
    // Catalog navigation must never queue behind a slow automatic metadata scan.
    // Each refresh owns a short-lived driver connection on this dedicated thread.
    QMetaObject::invokeMethod(refresh ? metadataWorker_ : metadataDiskWorker_,[this,profile,scope,schema=profile.driver==DatabaseKind::BigQuery && schema.isEmpty() ? original.database.section('.',1,1) : schema,requestId,refresh,token,epoch,path,invalidationPending,revalidate]{
        const OperationTimer timing(refresh ? TimedOperation::RefreshMetadata : TimedOperation::LoadMetadataCache);
        MetadataResult result;result.fromDisk=!refresh;
        try {
            MetadataStore store(path);
            if (refresh) {
                if (token->load()) throw std::runtime_error("metadata refresh cancelled");
                auto db = connectDatabase(profile);
                auto collected = collectMetadata(*db, profile, schema, token);
                if (token->load()) throw std::runtime_error("metadata refresh cancelled");
                store.replace(collected);
                result.snapshot = std::make_shared<const MetadataSnapshot>(std::move(collected));
            } else {
                result.snapshot = store.load(metadataKey(profile, scope, schema), invalidationPending);
            }
            // Publish a warm Oracle snapshot. Otherwise completion and
            // diagnostics can race to build the same index, consuming the
            // first keystroke's time budget before parsing even begins.
            if (result.snapshot && !result.snapshot->invalidated && !token->load() &&
                result.snapshot->driver == DatabaseKind::Oracle)
                (void)MetadataCatalog{result.snapshot};
        } catch (const std::exception& e) {
            result.error = QString::fromUtf8(e.what());
        }
        result.cancelled = token->load();
        if (result.cancelled) {
            // A cancelled background scan that never replaced the previous
            // snapshot must not poison that snapshot on disk either.
            if (refresh && (!revalidate || result.snapshot)) {
                try { MetadataStore(path).invalidate(profile.id, scope); } catch (...) {}
            }
            result.snapshot.reset();
        }
        QMetaObject::invokeMethod(this,[this,profile,requestId,refresh,epoch,path,result]()mutable{
            const auto read = metadataReads_.take(epoch);
            if(refresh){metadataRefreshing_=false;metadataProfileId_.clear();metadataDatabase_.clear();}
            if (metadataPath_ != path || read.superseded) {
                result.snapshot.reset();
                result.superseded = !result.cancelled;
                result.error = "元数据刷新期间已失效，等待后台重试";
                if (refresh) {
                    QMetaObject::invokeMethod(metadataWorker_, [path, profile, database = read.database] {
                        try { MetadataStore(path).invalidate(profile.id, database); } catch (...) {}
                    }, Qt::QueuedConnection);
                }
            }
            emit metadataCompleted(requestId,result);
        },Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
void QueryService::publishCatalogChanges(const QueryOutcome &outcome) {
    if (!outcome.catalogChanged) return;
    invalidateDataReaders(outcome.profileId, outcome.database, false);
    // Skip the pre-execution invalidation only within the same submission.
    // A later COMMIT can make DDL visible after another reader refreshed.
    // Never cancel independent readers as a side effect of a cache hint.
    if (outcome.metadataChanged && outcome.database.isEmpty()) return;
    const auto &changed = outcome.committedCatalogDatabases;
    if (changed.overflow) {
        invalidateMetadata(outcome.profileId, {}, false);
        return;
    }
    for (const auto &database : changed.names)
        if (!database.isEmpty() && (!outcome.metadataChanged || database != outcome.database))
            invalidateMetadata(outcome.profileId, database, false);
}

void QueryService::invalidateMetadata(const QString& id,const QString& database,bool dataChanged) {
    if (dataChanged)
        invalidateDataReaders(id, database, false);
    // Compare only against the bounded set of in-flight reads. An ALTER in
    // one database must not discard a sibling's refresh or invalidate the
    // entire profile on disk when that unrelated refresh completes.
    for (auto &read : metadataReads_)
        if (read.profileId == id && (database.isEmpty() || read.database == database))
            read.superseded = true;
    const auto epoch = ++metadataSequence_;
    const auto path = metadataPath_;
    if (!path.isEmpty()) {
        // Disk reads run on a separate lane and may finish before this write.
        pendingMetadataInvalidations_[id][database] = epoch;
        QMetaObject::invokeMethod(metadataWorker_, [this, path, id, database, epoch] {
            try {
                MetadataStore(path).invalidate(id, database);
            } catch (const std::exception&) {
                return;
            }
            QMetaObject::invokeMethod(this, [this, path, id, database, epoch] {
                if (metadataPath_ != path) return;
                const auto scope = pendingMetadataInvalidations_.find(id);
                if (scope == pendingMetadataInvalidations_.end() || scope->value(database) != epoch) return;
                if (!database.isEmpty()) scope->remove(database);
                else {
                    for (auto entry = scope->begin(); entry != scope->end();) {
                        if (entry.value() <= epoch) entry = scope->erase(entry);
                        else ++entry;
                    }
                }
                if (scope->isEmpty()) pendingMetadataInvalidations_.erase(scope);
            }, Qt::QueuedConnection);
        }, Qt::QueuedConnection);
    }
    emit metadataInvalidated(id, database);
}
void QueryService::removeMetadata(const QString& id) {
    invalidateMetadata(id);if(metadataPath_.isEmpty())return;const auto path=metadataPath_;
    QMetaObject::invokeMethod(metadataWorker_,[path,id]{try{MetadataStore(path).removeProfile(id);}catch(...){}},Qt::QueuedConnection);
}
bool QueryService::catalog(const ConnectionProfile& original, const CatalogNode& node, QString requestId,bool isolated) {
    if(busy_)return false;
    if (catalogCountCancellation_)
        catalogCountCancellation_->store(true);
    busy_ = true;catalogBusy_=true; cancellation_ = cancellation(); auto token = cancellation_;
    QMetaObject::invokeMethod(worker_, [this, original, node, requestId, token,isolated] {
        const OperationTimer timing(node.kind == "connection" ? TimedOperation::OpenConnection : TimedOperation::LoadCatalog);
        CatalogResult result;
        auto profile=original;
        try {
            if (isNonDatabaseConnection(original.driver)) {
                if (token->load()) result.cancelled = true;
                else result = loadInfraCatalog(original, node, token);
            } else {
                profile=resolveCatalogSessionProfile(original,node);
                const auto sessionKey=profile.id+QChar(0x1f)+profile.database;
                if (token->load()) result.cancelled = true;
                else if (isolated) {
                    auto fresh=connectDatabase(profile);
                    result = loadCatalog(*fresh, profile, node, token);
                    result.serverVersion=fresh->serverVersion(); result.detectedVersion=detectVersion(profile.driver,result.serverVersion);
                } else {
                    const bool reused=worker_->sessions.find(sessionKey)!=worker_->sessions.end();
                    result=executeCatalogWithDisconnectRetry(reused,token,[&]() -> std::pair<CatalogResult,bool> {
                        auto& db=*worker_->session(profile).db;
                        auto res=loadCatalog(db,profile,node,token);
                        res.serverVersion=db.serverVersion(); res.detectedVersion=detectVersion(profile.driver,res.serverVersion);
                        return {std::move(res),db.healthy()};
                    },[&]{ worker_->sessions.erase(sessionKey); });
                }
            }
        } catch (const std::exception& e) { result.error = QString::fromUtf8(e.what()); if(!isolated)worker_->sessions.erase(profile.id+QChar(0x1f)+profile.database); }
        if (token->load()) { result.cancelled = true; result.nodes.clear(); if(!isolated)worker_->sessions.erase(profile.id+QChar(0x1f)+profile.database); }
        const int count = worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this, [this, requestId, count, ids, result=std::move(result)]() mutable {
            busy_=false;catalogBusy_=false; updateSessions(count,ids); emit catalogCompleted(requestId, std::move(result));
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::catalogCounts(const ConnectionProfile &original, const QVector<CatalogNode> &folders,
                                 bool showSystemObjects, QString requestId, const Cancellation &token) {
    if (busy_ || catalogCountCancellation_ || folders.isEmpty() || !isConnected(original.id))
        return false;
    ConnectionProfile profile;
    try { profile=resolveCatalogSessionProfile(original,folders.first()); }
    catch (const std::exception&) { return false; }
    catalogCountCancellation_ = token;
    QMetaObject::invokeMethod(worker_, [this, profile = std::move(profile), folders,
                                     showSystemObjects, requestId = std::move(requestId), token] {
        QVector<CatalogChildCount> counts; bool dropped = false;
        const auto key = profile.id + QChar(0x1f) + profile.database;
        const auto session = worker_->sessions.find(key);
        if (session != worker_->sessions.end() && session->second.db) {
            if (!session->second.db->healthy()) { worker_->sessions.erase(session); dropped = true; }
            else if (!token->load()) {
                counts = countCatalogChildren(*session->second.db, profile, folders, showSystemObjects, token);
                const auto after = worker_->sessions.find(key);
                if (after != worker_->sessions.end() && (!after->second.db || !after->second.db->healthy())) { worker_->sessions.erase(after); dropped = true; }
            }
        }
        const int count = dropped ? int(worker_->sessions.size()) : 0; const auto ids = dropped ? worker_->connectedProfiles() : QStringList{};
        QMetaObject::invokeMethod(this, [this, requestId, dropped, count, ids, counts = std::move(counts)] {
            catalogCountCancellation_.reset(); if (dropped) updateSessions(count, ids); emit catalogCountsCompleted(requestId, counts);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

void QueryService::disconnectProfile(const QString& id) {
    invalidateDataReaders(id, {}, true);
    if(metadataRefreshing_ && metadataProfileId_==id && metadataCancellation_)metadataCancellation_->store(true);
    closeQueryLanes(id);
    QMetaObject::invokeMethod(worker_, [this,id] {
        worker_->disconnectProfile(id); const int count=worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this,[this,count,ids] { updateSessions(count,ids); },Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
bool QueryService::tableDefinition(const ConnectionProfile &profile, const CatalogNode &node, QString id) {
    auto target = isGenericJdbc(profile.driver) ? profile : scopeDatabase(profile, node);
    if (target.driver==DatabaseKind::Snowflake || target.driver==DatabaseKind::DatabricksSql ||
        isInterSystems(target.driver) || isGenericJdbc(target.driver))
        target.advanced.initialSql.clear();
    Cancellation token;
    auto *lane = beginRead(target, id, token);
    if (!lane)
        return false;
    QMetaObject::invokeMethod(lane->worker, [this, target, node, id, token] {
        const OperationTimer timing(TimedOperation::ReadTableDefinition);
        TableDesignResult result;
        if (!token->load()) {
            try {
                auto db = connectDatabase(target);
                result.definition = readTableDefinition(*db, target, node, token);
            } catch (const std::exception &error) {
                result.error = QString::fromUtf8(error.what());
            }
        }
        QMetaObject::invokeMethod(this, [this, id, pid = target.id, token, result = std::move(result)]() mutable {
            dataReads_.remove(id);
            if (token->load()) {
                result = {};
                result.cancelled = true;
            }
            emit tableDesignCompleted(id, std::move(result)); if (!token->load()) emit profileActivityDetected(pid);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::saveTable(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after,QString id) {
    if(busy())return false;invalidateMetadata(p.id,p.database);
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,before,after,id,token]{
        const OperationTimer timing(TimedOperation::SaveTableDefinition);
        auto result=applyTableChanges(p,before,after,token);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit tableDesignCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
void QueryService::disconnectDatabase(const QString& id,const QString& database) {
    invalidateDataReaders(id, database, true);
    if(metadataRefreshing_ && metadataProfileId_==id && metadataDatabase_==database && metadataCancellation_)metadataCancellation_->store(true);
    closeQueryLanes(id,&database);
    QMetaObject::invokeMethod(worker_,[this,id,database]{
        const auto prefix=id+QChar(0x1f)+database;for(auto it=worker_->sessions.begin();it!=worker_->sessions.end();)if(it->first==prefix || it->first.startsWith(prefix+QChar(0x1f)))it=worker_->sessions.erase(it);else ++it; const int count=worker_->sessions.size(); const auto ids=worker_->connectedProfiles();
        QMetaObject::invokeMethod(this,[this,count,ids]{updateSessions(count,ids);},Qt::QueuedConnection);
    },Qt::QueuedConnection);
}
void QueryService::cancelRead(const QString &id) {
    const auto request = dataReads_.constFind(id);
    if (request != dataReads_.cend())
        request->token->store(true);
}

void QueryService::invalidateDataReaders(const QString &profileId, const QString &database, bool disconnect) {
    for (const auto &request : std::as_const(dataReads_))
        if (request.profileId == profileId && (database.isEmpty() || request.database == database))
            request.token->store(true);
    for (auto &entry : dataReadLanes_)
        if (auto *lane = entry.get())
            QMetaObject::invokeMethod(lane->worker, [lane, profileId, database, disconnect] {
                if (lane->reader)
                    lane->reader->invalidate(profileId, database, disconnect);
            }, Qt::QueuedConnection);
}

DataReadLane *QueryService::beginRead(const ConnectionProfile &profile, const QString &id, Cancellation &token) {
    if (operationBusy() || dataReads_.size() >= 8 || dataReads_.contains(id))
        return nullptr;
    auto &entry = dataReadLanes_[qHash(queryKey(profile.id, profile.database, {})) % dataReadLanes_.size()];
    if (!entry)
        entry = std::make_unique<DataReadLane>();
    token = cancellation();
    dataReads_.insert(id, {profile.id, profile.database, token});
    return entry.get();
}

bool QueryService::dataPage(const ConnectionProfile &profile, const DataPageRequest &request, QString id) {
    Cancellation token;
    auto *lane = beginRead(profile, id, token);
    if (!lane)
        return false;
    QMetaObject::invokeMethod(lane->worker, [this, lane, profile, request, id, token] {
        const OperationTimer timing(TimedOperation::ReadTableData);
        auto result = lane->pageReader().read(profile, request, token);
        QMetaObject::invokeMethod(this, [this, id, pid = profile.id, token, result = std::move(result)]() mutable {
            dataReads_.remove(id);
            if (token->load()) {
                result = {};
                result.cancelled = true;
            }
            emit dataPageCompleted(id, std::move(result)); if (!token->load()) emit profileActivityDetected(pid);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::commitData(const ConnectionProfile& p,const TableDefinition& schema,const QVector<DataRowChange>& changes,QString id) {
    if(busy())return false;
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,schema,changes,id,token]{
        const OperationTimer timing(TimedOperation::SaveTableData);
        auto result=commitDataChanges(p,schema,changes,token);QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit dataCommitCompleted(id,result);},Qt::QueuedConnection);},Qt::QueuedConnection);return true;
}
void QueryService::updateSessions(int count,const QStringList& ids) {
    metadataCount_=count;metadataProfiles_=ids;publishSessions();
}
void QueryService::disconnectSession(const QString& id,const QString& database,const QString& sessionId){
    if(!sessionId.isEmpty()){closeQueryLanes(id,&database,&sessionId);return;}
    QMetaObject::invokeMethod(worker_,[this,id,database,sessionId]{worker_->sessions.erase(id+QChar(0x1f)+database+(sessionId.isEmpty()?QString{}:QChar(0x1f)+sessionId));auto count=worker_->sessions.size();auto ids=worker_->connectedProfiles();QMetaObject::invokeMethod(this,[this,count,ids]{updateSessions(count,ids);},Qt::QueuedConnection);},Qt::QueuedConnection);
}
bool QueryService::objectDetails(const ConnectionProfile& profile, const CatalogNode& node, QString id, bool indexTablespace) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, id, token, indexTablespace] {
        const OperationTimer timing(TimedOperation::ReadSourceDefinition); CatalogObjectDetails result;
        const bool poolable = !isNonDatabaseConnection(profile.driver) && !isInterSystems(profile.driver) && !isGenericJdbc(profile.driver) && !indexTablespace && !(profile.driver==DatabaseKind::Neo4j && node.kind=="database");
        try {
            auto connection = isGenericJdbc(profile.driver) ? profile : scopeDatabase(profile, node);
            if (indexTablespace || isInterSystems(profile.driver)) connection.advanced.initialSql.clear();
            if (profile.driver==DatabaseKind::Neo4j && node.kind=="database") { connection.database="system"; connection.advanced.initialSql.clear(); }
            if (poolable) result = worker_->runPooled(connection, token, [&](Database& db) { return readCatalogObjectDetails(db, connection, node, token); });
            else { auto db = connectDatabase(connection); result = indexTablespace ? readIndexTablespaceSettings(*db, profile, node, token) : readCatalogObjectDetails(*db, connection, node, token); }
        } catch (const std::exception& error) { result.error = QString::fromUtf8(error.what()); }
        result.cancelled = token->load(); if (result.cancelled && poolable) worker_->sessions.erase((isGenericJdbc(profile.driver) ? profile : scopeDatabase(profile, node)).id + QChar(0x1f) + (isGenericJdbc(profile.driver) ? profile : scopeDatabase(profile, node)).database);
        const int count = int(worker_->sessions.size()); const auto ids = worker_->connectedProfiles();
        QMetaObject::invokeMethod(this, [this, id, pid = profile.id, drv = profile.driver, nd = node, count, ids, result = std::move(result)] {
            busy_ = false; updateSessions(count, ids);
            emit objectDetailsCompleted(id, result); if (!result.cancelled && result.error.isEmpty() && !result.sql.trimmed().isEmpty()) emit objectDefinitionCaptured(pid, drv, nd.database, nd.schema, nd.kind, nd.object.isEmpty() ? nd.name : nd.object, result.sql);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::objectDependencies(const ConnectionProfile& profile, const CatalogNode& node, bool completeGraph, QString id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, completeGraph, id, token] {
        const OperationTimer timing(TimedOperation::ReadSourceDefinition); CatalogDependencyResult result;
        const bool poolable = !isNonDatabaseConnection(profile.driver) && !isInterSystems(profile.driver) && !isGenericJdbc(profile.driver);
        try {
            auto connection = profile.driver == DatabaseKind::Kylin ? scopeKylinProject(profile, node.database) : profile;
            if (isInterSystems(profile.driver)) { connection = scopeDatabase(profile, node); connection.advanced.initialSql.clear(); }
            if (poolable) result = worker_->runPooled(connection, token, [&](Database& db) { return readCatalogDependencies(db, connection, node, completeGraph, token); });
            else { auto db = connectDatabase(connection); result = readCatalogDependencies(*db, connection, node, completeGraph, token); }
        } catch (const std::exception& error) { result.error = QString::fromUtf8(error.what()); }
        result.cancelled = token->load();
        const int count = int(worker_->sessions.size()); const auto ids = worker_->connectedProfiles();
        QMetaObject::invokeMethod(this, [this, id, pid = profile.id, drv = profile.driver, count, ids, result = std::move(result)] {
            busy_ = false; updateSessions(count, ids);
            emit objectDependenciesCompleted(id, result); if (!result.cancelled && result.error.isEmpty()) emit objectDependenciesCaptured(pid, drv, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeObject(const ConnectionProfile& profile, const CatalogNode& node,
                                CatalogObjectChange change, QString id, const QString& newName) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    prepareDefinitionSessions(profile, [this, profile, node, change, id, token, newName](QString sessionError) {
        const OperationTimer timing(TimedOperation::SaveSourceDefinition);
        CatalogObjectChangeResult result;
        result.error=sessionError;result.cancelled=token->load();
        if(result.error.isEmpty())result=changeCatalogObject(profile,node,change,token,newName);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, profile.database);
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool QueryService::dropObjects(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                               bool cascade, QString id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    prepareDefinitionSessions(profile, [this, profile, nodes, cascade, id, token](QString sessionError) {
        const OperationTimer timing(TimedOperation::SaveSourceDefinition);
        CatalogBatchDropResult result;
        result.error=sessionError;result.cancelled=token->load();
        if(result.error.isEmpty())result=dropCatalogBatch(profile,nodes,cascade,{token,{}});
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (!result.removed.isEmpty() || result.cancelled || !result.error.isEmpty())
                invalidateMetadata(profile.id, profile.database);
            emit objectBatchDropCompleted(id, result);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool QueryService::sourceDefinition(const ConnectionProfile& p,const CatalogNode& node,QString id){
    if(busy())return false;busy_=true;cancellation_=cancellation();auto token=cancellation_;QMetaObject::invokeMethod(worker_,[this,p,node,id,token]{
        const OperationTimer timing(TimedOperation::ReadSourceDefinition); SourceDesignResult result;
        const bool poolable = !isNonDatabaseConnection(p.driver) && !isInterSystems(p.driver) && !isGenericJdbc(p.driver);
        auto target = p;
        try {
            if (isInterSystems(p.driver)) { target = scopeDatabase(p, node); target.advanced.initialSql.clear(); }
            else if (isGenericJdbc(p.driver)) target.advanced.initialSql.clear();
            else if (poolable) target = resolveCatalogSessionProfile(p, node);
            if (!poolable) { auto db = connectDatabase(target); result.definition = readSourceForEditor(*db, target, node, token); }
            else result.definition = worker_->runPooled(target, token, [&](Database& db) { return readSourceForEditor(db, target, node, token); });
        } catch (const std::exception& error) { result.error = QString::fromUtf8(error.what()); }
        result.cancelled = token->load(); if (result.cancelled && poolable) worker_->sessions.erase(target.id + QChar(0x1f) + target.database);
        const int count = int(worker_->sessions.size()); const auto ids = worker_->connectedProfiles();
        QMetaObject::invokeMethod(this,[this,id,pid=p.id,drv=p.driver,nd=node,count,ids,result]{busy_=false;updateSessions(count,ids);emit sourceDesignCompleted(id,result);if(!result.cancelled&&result.error.isEmpty()&&!result.definition.sql.trimmed().isEmpty())emit objectDefinitionCaptured(pid,drv,nd.database,nd.schema,nd.kind,nd.object.isEmpty()?nd.name:nd.object,result.definition.sql);},Qt::QueuedConnection);
    },Qt::QueuedConnection);
    return true;
}
bool QueryService::saveSource(const ConnectionProfile& p,const SourceDefinition& before,const CatalogNode& node,const QString& sql,bool remove,QString id){
    if(busy())return false;invalidateMetadata(p.id,p.database);busy_=true;cancellation_=cancellation();auto token=cancellation_;prepareDefinitionSessions(p,[this,p,before,node,sql,remove,id,token](QString sessionError){
        const OperationTimer timing(TimedOperation::SaveSourceDefinition);
        SourceDesignResult result;result.definition=before;result.error=sessionError;result.cancelled=token->load();
        if(result.error.isEmpty())result=applySourceChanges(p,before,node,sql,remove,token);QMetaObject::invokeMethod(this,[this,id,pid=p.id,drv=p.driver,nd=node,remove,result]{busy_=false;emit sourceDesignCompleted(id,result);if(!remove&&!result.cancelled&&result.error.isEmpty()&&!result.definition.sql.trimmed().isEmpty())emit objectDefinitionCaptured(pid,drv,nd.database,nd.schema,nd.kind,nd.object.isEmpty()?nd.name:nd.object,result.definition.sql);},Qt::QueuedConnection);});return true;
}
bool QueryService::submitMysqlEvent(const ConnectionProfile &profile, const QString &requestId, bool writing,
                                    std::function<MysqlEventDefinition(Database &, const Cancellation &)> operation) {
    if (busy())
        return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, requestId, writing, token, operation = std::move(operation)] {
        const OperationTimer timing(writing ? TimedOperation::SaveSourceDefinition : TimedOperation::ReadSourceDefinition);
        MysqlEventResult result;
        try {
            if (!token->load()) {
                auto connection = profile;
                if (connection.driver == DatabaseKind::Dolt) connection.advanced.initialSql.clear();
                auto database = connectDatabase(connection);
                result.definition = operation(*database, token);
            }
        } catch (const std::exception &error) {
            result.error = QString::fromUtf8(error.what());
        }
        result.cancelled = token->load();
        QMetaObject::invokeMethod(this, [this, profile, requestId, writing, result = std::move(result)] {
            busy_ = false;
            if (writing && result.error.isEmpty() && !result.cancelled)
                invalidateMetadata(profile.id, profile.database);
            emit mysqlEventCompleted(requestId, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::readMysqlEvent(const ConnectionProfile &profile, const QString &name, QString requestId,
                                  const QString &schema) {
    return submitMysqlEvent(profile, requestId, false, [profile, name, schema](Database &db, const Cancellation &token) {
        return quesail::readMysqlEvent(db, profile, name, token, schema);
    });
}

bool QueryService::saveMysqlEvent(const ConnectionProfile &profile, const MysqlEventDefinition &before,
                                 const MysqlEventDraft &draft, QString requestId) {
    return submitMysqlEvent(profile, requestId, true, [profile, before, draft](Database &db, const Cancellation &token) {
        quesail::saveMysqlEvent(db, profile, before, draft, token);
        return before;
    });
}

bool QueryService::scheduledJobs(const ConnectionProfile &profile, const ScheduledJobRequest &request,
                                 QString requestId) {
    if (busy())
        return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, request, requestId, token] {
        ScheduledJobResult result;
        try {
            if (!token->load()) {
                auto database = connectDatabase(profile);
                result = runScheduledJobRequest(*database, profile, request, token);
            }
        } catch (const std::exception &error) {
            result.error = QString::fromUtf8(error.what());
        }
        result.cancelled = token->load();
        QMetaObject::invokeMethod(this, [this, requestId, result = std::move(result)] {
            busy_ = false;
            emit scheduledJobsCompleted(requestId, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::testConnection(const ConnectionProfile& profile,QString requestId) {
    if(busy())return false;
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,profile,requestId,token]{
        QueryOutcome outcome;QElapsedTimer timer;timer.start();
        try {
            if(token->load())outcome.result.cancelled=true;
            else if (profile.driver == DatabaseKind::Ssh) {
                const auto session = openSshSession(profile, token);
                outcome.serverVersion = session->serverBanner();
            } else if (isObjectStorage(profile.driver) || isCommProtocol(profile.driver) ||
                       isInfraService(profile.driver)) {
                outcome = testInfraConnection(profile, token);
            } else {
                auto db=connectDatabase(profile);
                outcome.serverVersion=db->serverVersion();outcome.detectedVersion=detectVersion(profile.driver,outcome.serverVersion);
                QueryLimits limits;limits.maxRows=1;limits.maxBytes=1024;
                const QString probe = connectionTestProbe(profile.driver);
                if (!isManualJdbc(profile.driver)) outcome.result=db->execute(probe,limits,token);
                if (profile.driver == DatabaseKind::QuestDb && outcome.result.error.isEmpty() && !outcome.result.rows.isEmpty())
                    outcome.serverVersion=outcome.result.rows.first().value(0).toString();
            }
        }catch(const SshHostKeyError& e){outcome.result.error=QString::fromUtf8(e.what());outcome.sshHostKey=e.publicKey;outcome.sshFingerprint=e.fingerprint;outcome.sshHostKeyMismatch=e.mismatch;outcome.sshHostKeyHop=e.hop;}catch(const std::exception& e){outcome.result.error=QString::fromUtf8(e.what());}
        outcome.result.cancelled=outcome.result.cancelled || token->load();outcome.result.elapsedMs=timer.elapsed();
        recordOperationTiming(TimedOperation::TestConnection, outcome.result.elapsedMs);
        QMetaObject::invokeMethod(this,[this,requestId,outcome]{busy_=false;emit connectionTestCompleted(requestId,outcome);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::tableTask(const ConnectionProfile& p,const TableTask& task,QString id) {
    if (busy()) return false;
    const bool readOnlyPreview = task.action == TableAction::GenerateData && task.generation.preview;
    if (tableActionWrites(task.action) && !readOnlyPreview) invalidateMetadata(p.id,p.database);
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,task,id,token]{
        auto result = runTableTask(p, task, token, [this, id](qint64 done, qint64 total) {
            QMetaObject::invokeMethod(this, [this, id, done, total] { emit tableTaskProgress(id, done, total); },
                                      Qt::QueuedConnection);
        });
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit tableTaskCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::namespaceOptions(const ConnectionProfile& p, NamespaceKind kind, QString id, const QString& keyspace) {
    if(busy())return false;
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,kind,id,token,keyspace]{
        auto result=loadNamespaceOptions(p,kind,token,keyspace);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit namespaceOptionsCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::createNamespace(const ConnectionProfile& p,const NamespaceDraft& draft,QString id) {
    if(busy())return false;
    invalidateMetadata(p.id,isCqlFamily(p.driver) || isMongoFamily(p.driver) ? QString{} : p.database);
    busy_=true;cancellation_=cancellation();auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,draft,id,token]{
        auto result=quesail::createNamespace(p,draft,token);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit namespaceCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);return true;
}
bool QueryService::changeCqlIndex(const ConnectionProfile& profile, const CatalogNode& node,
                                  const CqlIndexRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyCqlIndex(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::changeCqlTable(const ConnectionProfile& profile, const CatalogNode& node,
                                  const CqlTableRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyCqlTable(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::changeCqlView(const ConnectionProfile& profile, const CatalogNode& node,
                                 const CqlViewRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyCqlView(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::changeTablespace(const ConnectionProfile& profile, const CatalogNode& node,
                                    const TablespaceRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyTablespace(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, {});
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}
bool QueryService::inspectInnoDbTransport(const ConnectionProfile& profile, const CatalogNode& node,
                                         const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, id, token] {
        auto state = readInnoDbTransportState(profile, node, token);
        QMetaObject::invokeMethod(this, [this, id, state = std::move(state)] {
            busy_ = false;
            emit innoDbTransportInspected(id, state);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeInnoDbTransport(const ConnectionProfile& profile, const CatalogNode& node,
                                        InnoDbTransportAction action, const InnoDbTransportState& state,
                                        const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, action, state, id, token] {
        const auto result = applyInnoDbTransport(profile, node, action, state, token);
        QMetaObject::invokeMethod(this, [this, id, profile, node, result] {
            busy_ = false;
            if (result.submitted) invalidateMetadata(profile.id, node.database);
            emit innoDbTransportCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::db2TableMoveState(const ConnectionProfile& profile, const CatalogNode& node, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, id, token] {
        auto state = readDb2TableMove(profile, node, token);
        QMetaObject::invokeMethod(this, [this, id, state = std::move(state)] {
            busy_ = false;
            emit db2TableMoveStateCompleted(id, state);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeDb2TablePlacement(const ConnectionProfile& profile, const CatalogNode& node,
                                           const Db2TableMoveRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = moveDb2Table(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.submitted) invalidateMetadata(profile.id, profile.database);
            emit db2TableMoveCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::inspectIndexedView(const ConnectionProfile& profile, const CatalogNode& node,
                                      const QString& select, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, select, id, token] {
        auto state = inspectSqlServerIndexedView(profile, node, select, token);
        QMetaObject::invokeMethod(this, [this, id, state = std::move(state)] {
            busy_ = false;
            emit indexedViewInspectionCompleted(id, state);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::createIndexedView(const ConnectionProfile& profile, const CatalogNode& node,
                                     const SqlServerIndexedViewDraft& draft, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, draft, id, token] {
        const auto result = createSqlServerIndexedView(profile, node, draft, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            invalidateMetadata(profile.id, profile.database);
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::changeDb2Mqt(const ConnectionProfile& profile, const CatalogNode& node,
                               const Db2MqtRequest& request, const QString& id) {
    if (busy()) return false;
    busy_ = true;
    const auto token = cancellation_ = cancellation();
    QMetaObject::invokeMethod(worker_, [this, profile, node, request, id, token] {
        const auto result = applyDb2Mqt(profile, node, request, token);
        QMetaObject::invokeMethod(this, [this, id, profile, result] {
            busy_ = false;
            if (result.applied || result.cancelled) invalidateMetadata(profile.id, profile.database);
            emit objectChangeCompleted(id, result);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
    return true;
}

bool QueryService::dropNamespace(const ConnectionProfile& p,NamespaceKind kind,const QString& name,
                                 QString id,bool cascade,const QString& expectedIdentity,bool allowDropBoundUser) {
    if(busy())return false;
    invalidateMetadata(p.id,isCqlFamily(p.driver) ? QString{} : kind==NamespaceKind::Database?name:p.database);
    busy_=true;
    cancellation_=cancellation();
    auto token=cancellation_;
    QMetaObject::invokeMethod(worker_,[this,p,kind,name,id,token,cascade,expectedIdentity,allowDropBoundUser]{
        auto result=quesail::dropNamespace(p,kind,name,token,cascade,expectedIdentity,allowDropBoundUser);
        QMetaObject::invokeMethod(this,[this,id,result]{busy_=false;emit namespaceCompleted(id,result);},Qt::QueuedConnection);
    },Qt::QueuedConnection);
    return true;
}
void QueryService::cancel() {
    if (catalogCountCancellation_)
        catalogCountCancellation_->store(true);
    for (const auto &read : std::as_const(dataReads_)) read.token->store(true);if(cancellation_)cancellation_->store(true);for(auto& entry:queryLanes_)if(entry.second->token)entry.second->token->store(true);}
}

void quesail::QueryService::cancelCatalog(){if(catalogBusy_ && cancellation_)cancellation_->store(true);}
void quesail::QueryService::setIdleSessionTimeoutMinutes(int minutes) { idleSessionTimeoutMinutes_ = qBound(0, minutes, 240); if (idleReapTimer_ && !idleReapTimer_->isActive()) idleReapTimer_->start(); }
void quesail::QueryService::reapIdleSessions(qint64 idleMsOverride) {
    if (busy_ || catalogBusy_ || (idleMsOverride < 0 && sessionCount_ <= 0)) return;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const qint64 defaultIdleMs = idleSessionTimeoutMinutes_ > 0 ? qint64(idleSessionTimeoutMinutes_) * 60000LL : -1;
    QMetaObject::invokeMethod(worker_, [this, nowMs, defaultIdleMs, idleMsOverride] { const auto reaped = worker_->reapIdleSessions(nowMs, defaultIdleMs, idleMsOverride); const int count = int(worker_->sessions.size()); const auto ids = worker_->connectedProfiles(); QMetaObject::invokeMethod(this, [this, reaped, count, ids] { updateSessions(count, ids); if (!reaped.isEmpty()) emit idleSessionsReaped(reaped); }, Qt::QueuedConnection); }, Qt::QueuedConnection);
    for (auto& entry : queryLanes_) { if (!entry.second || entry.second->busy || entry.second->closing) continue; const auto key = entry.first; auto* lw = entry.second->worker; QMetaObject::invokeMethod(lw, [this, key, lw, nowMs, defaultIdleMs, idleMsOverride] { const auto reaped = lw->reapIdleSessions(nowMs, defaultIdleMs, idleMsOverride); const int count = int(lw->sessions.size()); QMetaObject::invokeMethod(this, [this, key, reaped, count] { if (const auto f = queryLanes_.find(key); f != queryLanes_.end() && !f->second->busy && !f->second->closing) { if (count) f->second->count = count; else queryLanes_.erase(f); publishSessions(); } if (!reaped.isEmpty()) emit idleSessionsReaped(reaped); }, Qt::QueuedConnection); }, Qt::QueuedConnection); }
}
