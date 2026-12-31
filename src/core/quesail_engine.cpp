// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/quesail_engine.hpp"

#include "quesail/column_lineage.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/rpc_contract_adapters.hpp"
#include "quesail/rpc_contracts_generated.hpp"
#include "quesail/version.hpp"
#include "quesail/worker_protocol.hpp"

#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QMutex>
#include <QMutexLocker>
#include <QPair>
#include <QStringList>

#include <algorithm>
#include <cstdint>
#include <utility>

namespace quesail {

namespace {

constexpr int kDefaultMaxEventHistory = 128;
constexpr int kMaxImpactNames = 64;

QJsonObject makeRpcResult(const QJsonValue &id, const QJsonValue &result) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("result"), result},
    };
}

QJsonObject makeRpcError(const QJsonValue &id, int code, const QString &message) {
    return QJsonObject{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), id},
        {QStringLiteral("error"),
         QJsonObject{
             {QStringLiteral("code"), code},
             {QStringLiteral("message"), message},
         }},
    };
}

DatabaseKind parseEngineDriverKey(const QString &raw) {
    const QString lower = raw.trimmed().toLower();
    if (lower.isEmpty())
        return DatabaseKind::Unknown;
    const DatabaseKind direct = databaseKindFromKey(lower);
    if (direct != DatabaseKind::Unknown)
        return direct;
    if (lower == QLatin1String("postgres") || lower == QLatin1String("postgresql") ||
        lower == QLatin1String("pg")) {
        return DatabaseKind::PostgreSQL;
    }
    return DatabaseKind::Unknown;
}

EntityKind parseEntityKindKey(const QString &raw) {
    const QString lower = raw.trimmed().toLower();
    if (lower == QLatin1String("table"))
        return EntityKind::Table;
    if (lower == QLatin1String("view"))
        return EntityKind::View;
    if (lower == QLatin1String("materialized_view") || lower == QLatin1String("materializedview"))
        return EntityKind::MaterializedView;
    if (lower == QLatin1String("column"))
        return EntityKind::Column;
    if (lower == QLatin1String("routine") || lower == QLatin1String("function") ||
        lower == QLatin1String("procedure")) {
        return EntityKind::Routine;
    }
    if (lower == QLatin1String("script"))
        return EntityKind::Script;
    return EntityKind::Table;
}

QJsonObject serializeStorageAspect(const StorageAspect &storage) {
    return QJsonObject{
        {QStringLiteral("totalBytes"), static_cast<double>(storage.totalBytes)},
        {QStringLiteral("dataBytes"), static_cast<double>(storage.dataBytes)},
        {QStringLiteral("indexBytes"), static_cast<double>(storage.indexBytes)},
        {QStringLiteral("freeBytes"), static_cast<double>(storage.freeBytes)},
        {QStringLiteral("estimatedRows"), static_cast<double>(storage.estimatedRows)},
        {QStringLiteral("capturedAtMs"), static_cast<double>(storage.capturedAtMs)},
    };
}

QString governanceSensitivityKey(GovernanceSensitivity level) {
    if (level == GovernanceSensitivity::Critical)
        return QStringLiteral("critical");
    if (level == GovernanceSensitivity::High)
        return QStringLiteral("high");
    if (level == GovernanceSensitivity::Medium)
        return QStringLiteral("medium");
    if (level == GovernanceSensitivity::Low)
        return QStringLiteral("low");
    return QStringLiteral("none");
}

QJsonObject serializeGovernanceAspect(const GovernanceAspect &gov) {
    return QJsonObject{
        {QStringLiteral("highestRisk"), governanceSensitivityKey(gov.highestRisk)},
        {QStringLiteral("findingKinds"), QJsonArray::fromStringList(gov.findingKinds)},
        {QStringLiteral("matchedRows"), static_cast<double>(gov.matchedRows)},
        {QStringLiteral("scannedAtIso"), gov.scannedAtIso},
    };
}

QString semanticEdgeKindKey(SemanticEdgeKind kind) {
    if (kind == SemanticEdgeKind::Contains)
        return QStringLiteral("contains");
    if (kind == SemanticEdgeKind::ForeignKey)
        return QStringLiteral("foreign_key");
    if (kind == SemanticEdgeKind::ViewSource)
        return QStringLiteral("view_source");
    if (kind == SemanticEdgeKind::RoutineReference)
        return QStringLiteral("routine_reference");
    if (kind == SemanticEdgeKind::ScriptReference)
        return QStringLiteral("script_reference");
    return QStringLiteral("object_reference");
}

QJsonObject serializeSemanticEdge(const SemanticEdge &e) {
    QJsonObject obj{
        {QStringLiteral("from"), e.fromKey},
        {QStringLiteral("to"), e.toKey},
        {QStringLiteral("kind"), semanticEdgeKindKey(e.kind)},
    };
    if (!e.label.isEmpty())
        obj.insert(QStringLiteral("label"), e.label);
    return obj;
}

QJsonObject serializeImpactReport(const SemanticImpactReport &report) {
    QStringList names;
    const int total = int(report.affected.size());
    const int limit = total < kMaxImpactNames ? total : kMaxImpactNames;
    for (int i = 0; i < limit; ++i) {
        const auto &entry = report.affected.at(i);
        const QString name = entry.entity.name.trimmed().isEmpty()
                                 ? entry.label.trimmed()
                                 : entry.entity.name.trimmed();
        if (!name.isEmpty() && !names.contains(name))
            names.append(name);
    }
    QJsonObject obj{
        {QStringLiteral("graphRevision"), static_cast<double>(report.graphRevision)},
        {QStringLiteral("totalAffected"), report.totalAffected()},
        {QStringLiteral("foreignKeyCount"), report.foreignKeyCount},
        {QStringLiteral("viewCount"), report.viewCount},
        {QStringLiteral("routineCount"), report.routineCount},
        {QStringLiteral("scriptCount"), report.scriptCount},
        {QStringLiteral("truncated"), report.truncated},
        {QStringLiteral("affectedNames"), QJsonArray::fromStringList(names)},
    };
    if (report.targetStorage.present)
        obj.insert(QStringLiteral("targetStorage"), serializeStorageAspect(report.targetStorage));
    if (report.targetGovernance.present)
        obj.insert(QStringLiteral("targetGovernance"), serializeGovernanceAspect(report.targetGovernance));
    return obj;
}

} // namespace

QString engineDeploymentModeKey(EngineDeploymentMode mode) {
    if (mode == EngineDeploymentMode::Daemon)
        return QStringLiteral("daemon");
    if (mode == EngineDeploymentMode::RemoteClient)
        return QStringLiteral("remote_client");
    return QStringLiteral("in_process");
}

QString engineEventKindKey(EngineEventKind kind) {
    if (kind == EngineEventKind::StorageSnapshotAttached)
        return QStringLiteral("storage_snapshot_attached");
    if (kind == EngineEventKind::ComplianceReportAttached)
        return QStringLiteral("compliance_report_attached");
    if (kind == EngineEventKind::ChangePlanVerified)
        return QStringLiteral("change_plan_verified");
    if (kind == EngineEventKind::CapabilityCatalogUpdated)
        return QStringLiteral("capability_catalog_updated");
    if (kind == EngineEventKind::DaemonStarted)
        return QStringLiteral("daemon_started");
    if (kind == EngineEventKind::DaemonStopped)
        return QStringLiteral("daemon_stopped");
    if (kind == EngineEventKind::DependenciesIngested)
        return QStringLiteral("dependencies_ingested");
    if (kind == EngineEventKind::ScriptIndexed)
        return QStringLiteral("script_indexed");
    return QStringLiteral("metadata_ingested");
}

QJsonObject EngineEvent::toJson() const {
    return QJsonObject{
        {QStringLiteral("sequence"), static_cast<qint64>(sequence)},
        {QStringLiteral("timestampMs"), timestampMs},
        {QStringLiteral("kind"), engineEventKindKey(kind)},
        {QStringLiteral("profileId"), profileId},
        {QStringLiteral("summary"), summary},
        {QStringLiteral("payload"), payload},
    };
}

struct QuesailEngine::Impl {
    EngineConfig config;
    SemanticGraph graph;
    CapabilityCatalog catalog;

    mutable QMutex eventMutex;
    quint64 nextSeq = 1;
    quint64 nextSubId = 1;
    QVector<QPair<quint64, EventListener>> listeners;
    QVector<EngineEvent> history;

    mutable QMutex handlerMutex;
    QHash<QString, RpcHandler> customHandlers;

    std::unique_ptr<QLocalServer> server;
    QString socketPath;
};

QuesailEngine::QuesailEngine(EngineConfig config, QObject *parent)
    : QObject(parent), impl_(std::make_unique<Impl>()) {
    impl_->config = config;
    if (impl_->config.maxEventHistory <= 0)
        impl_->config.maxEventHistory = kDefaultMaxEventHistory;
    if (impl_->config.loadBuiltinCapabilities)
        impl_->catalog = CapabilityCatalog::builtinAgentCatalog();
}

QuesailEngine::~QuesailEngine() {
    stopDaemon();
}

EngineDeploymentMode QuesailEngine::deploymentMode() const {
    return impl_->config.mode;
}

const EngineRegistry &QuesailEngine::engineRegistry() const {
    return EngineRegistry::instance();
}

SemanticGraph &QuesailEngine::semanticGraph() {
    return impl_->graph;
}

const SemanticGraph &QuesailEngine::semanticGraph() const {
    return impl_->graph;
}

CapabilityCatalog &QuesailEngine::capabilityCatalog() {
    return impl_->catalog;
}

const CapabilityCatalog &QuesailEngine::capabilityCatalog() const {
    return impl_->catalog;
}

void QuesailEngine::ingestMetadataSnapshot(const MetadataSnapshot &snapshot, bool includeViewLineage) {
    impl_->graph.ingestMetadataSnapshot(snapshot);
    if (includeViewLineage)
        impl_->graph.ingestSnapshotViewLineage(snapshot);
    publishEvent(EngineEventKind::MetadataIngested,
                 snapshot.profileId,
                 QStringLiteral("Ingested metadata snapshot: %1 (%2 objects)")
                     .arg(snapshot.key)
                     .arg(int(snapshot.objects.size())),
                 QJsonObject{
                     {QStringLiteral("key"), snapshot.key},
                     {QStringLiteral("database"), snapshot.database},
                     {QStringLiteral("schema"), snapshot.schema},
                     {QStringLiteral("objectCount"), int(snapshot.objects.size())},
                     {QStringLiteral("graphRevision"), static_cast<qint64>(impl_->graph.revision())},
                 });
}

void QuesailEngine::attachStorageSnapshot(const DatabaseStorageSnapshot &snapshot) {
    impl_->graph.attachStorageSnapshot(snapshot);
    publishEvent(EngineEventKind::StorageSnapshotAttached,
                 snapshot.profileId,
                 QStringLiteral("Attached storage snapshot (%1 tables)")
                     .arg(int(snapshot.tables.size())),
                 QJsonObject{
                     {QStringLiteral("database"), snapshot.databaseScope},
                     {QStringLiteral("schema"), snapshot.schemaScope},
                     {QStringLiteral("tableCount"), int(snapshot.tables.size())},
                     {QStringLiteral("totalBytes"), snapshot.totalBytes},
                     {QStringLiteral("graphRevision"), static_cast<qint64>(impl_->graph.revision())},
                 });
}

void QuesailEngine::attachComplianceReport(const QString &profileId, const ComplianceScanReport &report) {
    impl_->graph.attachComplianceReport(profileId, report);
    publishEvent(EngineEventKind::ComplianceReportAttached,
                 profileId,
                 QStringLiteral("Attached PII compliance report (%1 findings)")
                     .arg(int(report.findings.size())),
                 QJsonObject{
                     {QStringLiteral("database"), report.database},
                     {QStringLiteral("schema"), report.schema},
                     {QStringLiteral("findingCount"), int(report.findings.size())},
                     {QStringLiteral("graphRevision"), static_cast<qint64>(impl_->graph.revision())},
                 });
}

void QuesailEngine::ingestCatalogDependencies(const QString &profileId,
                                              DatabaseKind driver,
                                              const CatalogDependencyResult &deps,
                                              const QString &sourceScopeKey) {
    const quint64 rev = impl_->graph.ingestCatalogDependencies(profileId, driver, deps, sourceScopeKey);
    publishEvent(EngineEventKind::DependenciesIngested,
                 profileId,
                 QStringLiteral("Ingested catalog dependencies (%1 edges)").arg(int(deps.edges.size())),
                 QJsonObject{
                     {QStringLiteral("edgeCount"), int(deps.edges.size())},
                     {QStringLiteral("graphRevision"), static_cast<qint64>(rev)},
                 });
}

void QuesailEngine::ingestSqlScript(const QString &profileId,
                                    DatabaseKind driver,
                                    const QString &database,
                                    const QString &schema,
                                    const QString &scriptId,
                                    const QString &sql) {
    const quint64 rev = impl_->graph.ingestSqlScript(profileId, driver, database, schema, scriptId, sql);
    publishEvent(EngineEventKind::ScriptIndexed,
                 profileId,
                 QStringLiteral("Indexed SQL script: %1").arg(scriptId),
                 QJsonObject{
                     {QStringLiteral("scriptId"), scriptId},
                     {QStringLiteral("graphRevision"), static_cast<qint64>(rev)},
                 });
}

void QuesailEngine::removeSqlScript(const QString &profileId, const QString &scriptId) {
    const quint64 rev = impl_->graph.removeSqlScript(profileId, scriptId);
    publishEvent(EngineEventKind::ScriptIndexed,
                 profileId,
                 QStringLiteral("Removed SQL script: %1").arg(scriptId),
                 QJsonObject{
                     {QStringLiteral("scriptId"), scriptId},
                     {QStringLiteral("removed"), true},
                     {QStringLiteral("graphRevision"), static_cast<qint64>(rev)},
                 });
}

SemanticGraphStats QuesailEngine::graphStats() const {
    return impl_->graph.stats();
}

ChangePlan QuesailEngine::verifyChangePlan(const ChangePlanRequest &request) {
    ChangePlanRequest effective = request;
    if (!effective.semanticGraph)
        effective.semanticGraph = &impl_->graph;
    ChangePlan plan = quesail::verifyChangePlan(effective);
    publishEvent(EngineEventKind::ChangePlanVerified,
                 effective.profileId,
                 QStringLiteral("Verified change plan: %1").arg(changePlanVerdictKey(plan.verdict)),
                 QJsonObject{
                     {QStringLiteral("verdict"), changePlanVerdictKey(plan.verdict)},
                     {QStringLiteral("riskTier"), capabilityRiskTierKey(plan.riskTier)},
                     {QStringLiteral("compilerPassed"), plan.compilerPassed},
                     {QStringLiteral("policyAllowed"), plan.policyAllowed},
                     {QStringLiteral("errorCount"), plan.errorCount()},
                     {QStringLiteral("affectedCount"), plan.impact.totalAffected()},
                 });
    return plan;
}

ChangePlanRepairResult QuesailEngine::verifyAndRepairChangePlan(const ChangePlanRequest &request,
                                                                const ChangePlanRepairCallback &repairFn,
                                                                int maxRepairRounds) {
    ChangePlanRequest effective = request;
    if (!effective.semanticGraph)
        effective.semanticGraph = &impl_->graph;
    ChangePlanRepairResult result = quesail::verifyAndRepairChangePlan(effective, repairFn, maxRepairRounds);
    publishEvent(EngineEventKind::ChangePlanVerified,
                 effective.profileId,
                 QStringLiteral("Verified change plan (repairs=%1): %2")
                     .arg(result.repairAttempts)
                     .arg(changePlanVerdictKey(result.finalPlan.verdict)),
                 QJsonObject{
                     {QStringLiteral("verdict"), changePlanVerdictKey(result.finalPlan.verdict)},
                     {QStringLiteral("repairAttempts"), result.repairAttempts},
                     {QStringLiteral("repaired"), result.repaired},
                 });
    return result;
}

SemanticImpactReport QuesailEngine::computeDropImpact(const EntityId &target,
                                                      int maxDepth,
                                                      int maxNodes) const {
    return computeSemanticDropImpact(impl_->graph, target, maxDepth, maxNodes);
}

SemanticRagContext QuesailEngine::buildRagContextForSql(const QString &profileId,
                                                        DatabaseKind driver,
                                                        const QString &database,
                                                        const QString &schema,
                                                        const QString &sql,
                                                        int maxHops,
                                                        int maxNodes) const {
    return buildSemanticRagContextForSql(impl_->graph, profileId, driver, database, schema, sql, maxHops, maxNodes);
}

quint64 QuesailEngine::subscribeEvents(EventListener listener) {
    if (!listener)
        return 0;
    QMutexLocker locker(&impl_->eventMutex);
    const quint64 subId = impl_->nextSubId++;
    impl_->listeners.append(qMakePair(subId, std::move(listener)));
    return subId;
}

void QuesailEngine::unsubscribeEvents(quint64 subscriptionId) {
    if (subscriptionId == 0)
        return;
    QMutexLocker locker(&impl_->eventMutex);
    for (int i = int(impl_->listeners.size()) - 1; i >= 0; --i) {
        if (impl_->listeners.at(i).first == subscriptionId) {
            impl_->listeners.removeAt(i);
            break;
        }
    }
}

QVector<EngineEvent> QuesailEngine::recentEvents(int limit) const {
    QMutexLocker locker(&impl_->eventMutex);
    const int total = int(impl_->history.size());
    if (limit <= 0 || total == 0)
        return {};
    const int count = std::min(total, limit);
    QVector<EngineEvent> out;
    out.reserve(count);
    for (int i = total - count; i < total; ++i) {
        out.append(impl_->history.at(i));
    }
    return out;
}

void QuesailEngine::publishEvent(EngineEventKind kind,
                                 const QString &profileId,
                                 const QString &summary,
                                 const QJsonObject &payload) {
    EngineEvent ev;
    ev.timestampMs = QDateTime::currentMSecsSinceEpoch();
    ev.kind = kind;
    ev.profileId = profileId;
    ev.summary = summary;
    ev.payload = payload;

    QVector<EventListener> snapshot;
    {
        QMutexLocker locker(&impl_->eventMutex);
        ev.sequence = impl_->nextSeq++;
        impl_->history.append(ev);
        while (int(impl_->history.size()) > impl_->config.maxEventHistory)
            impl_->history.removeFirst();
        snapshot.reserve(int(impl_->listeners.size()));
        for (int i = 0; i < int(impl_->listeners.size()); ++i) {
            snapshot.append(impl_->listeners.at(i).second);
        }
    }

    for (int i = 0; i < int(snapshot.size()); ++i) {
        if (snapshot.at(i))
            snapshot.at(i)(ev);
    }
}

void QuesailEngine::registerRpcHandler(const QString &method, RpcHandler handler) {
    if (method.trimmed().isEmpty() || !handler)
        return;
    QMutexLocker locker(&impl_->handlerMutex);
    impl_->customHandlers.insert(method.trimmed(), std::move(handler));
}

bool QuesailEngine::unregisterRpcHandler(const QString &method) {
    QMutexLocker locker(&impl_->handlerMutex);
    return impl_->customHandlers.remove(method.trimmed()) > 0;
}

QJsonObject QuesailEngine::dispatchJsonRpc(const QJsonObject &request) {
    const QJsonValue id = request.value(QStringLiteral("id"));
    const QString method = request.value(QStringLiteral("method")).toString().trimmed();
    const QJsonObject params = request.value(QStringLiteral("params")).toObject();
    if (method.isEmpty()) {
        return makeRpcError(id, static_cast<int>(WorkerRpcErrorCode::InvalidRequest),
                            QStringLiteral("Missing RPC method"));
    }

    if (method == QLatin1String("engine.health")) {
        int eventCount = 0;
        {
            QMutexLocker locker(&impl_->eventMutex);
            eventCount = int(impl_->history.size());
        }
        return makeRpcResult(id, QJsonObject{
            {QStringLiteral("mode"), engineDeploymentModeKey(impl_->config.mode)},
            {QStringLiteral("version"), quesail::versionString()},
            {QStringLiteral("graphRevision"), static_cast<qint64>(impl_->graph.revision())},
            {QStringLiteral("graphNodes"), impl_->graph.nodeCount()},
            {QStringLiteral("graphEdges"), impl_->graph.edgeCount()},
            {QStringLiteral("capabilityCount"), impl_->catalog.count()},
            {QStringLiteral("engineManifestCount"), EngineRegistry::instance().count()},
            {QStringLiteral("daemonRunning"), isDaemonRunning()},
            {QStringLiteral("recentEventCount"), eventCount},
        });
    }

    if (method == QLatin1String("engine.capabilities")) {
        return makeRpcResult(id, QJsonObject{
            {QStringLiteral("count"), impl_->catalog.count()},
            {QStringLiteral("capabilities"), impl_->catalog.exportCatalogJson()},
        });
    }

    if (method == QLatin1String("engine.engines")) {
        const QString family = params.value(QStringLiteral("family")).toString().trimmed();
        const auto &registry = EngineRegistry::instance();
        const QVector<EngineManifest> manifests =
            family.isEmpty() ? registry.allEngines() : registry.enginesInFamily(family);
        QJsonArray arr;
        for (int i = 0; i < int(manifests.size()); ++i) {
            const auto &m = manifests.at(i);
            arr.append(QJsonObject{
                {QStringLiteral("key"), m.key},
                {QStringLiteral("family"), m.family},
                {QStringLiteral("dialect"), m.dialect},
                {QStringLiteral("protocol"), m.protocol},
                {QStringLiteral("defaultPort"), m.defaultPort},
            });
        }
        return makeRpcResult(id, QJsonObject{
            {QStringLiteral("count"), int(arr.size())},
            {QStringLiteral("engines"), arr},
        });
    }

    if (method == QLatin1String("engine.impact")) {
        EntityId target;
        target.profileId = params.value(QStringLiteral("profileId")).toString();
        target.database = params.value(QStringLiteral("database")).toString();
        target.schema = params.value(QStringLiteral("schema")).toString();
        target.kind = parseEntityKindKey(params.value(QStringLiteral("kind")).toString());
        target.name = params.value(QStringLiteral("name")).toString();
        target.column = params.value(QStringLiteral("column")).toString();
        const int maxDepth = static_cast<int>(quesail::jsonInteger(params.value(QStringLiteral("maxDepth")), 3));
        const int maxNodes = static_cast<int>(quesail::jsonInteger(params.value(QStringLiteral("maxNodes")), 128));
        const SemanticImpactReport report = computeDropImpact(target, maxDepth, maxNodes);
        return makeRpcResult(id, serializeImpactReport(report));
    }

    if (method == QLatin1String("engine.rag_context")) {
        const QString profileId = params.value(QStringLiteral("profileId")).toString();
        const DatabaseKind driver = parseEngineDriverKey(params.value(QStringLiteral("driver")).toString());
        const QString database = params.value(QStringLiteral("database")).toString();
        const QString schema = params.value(QStringLiteral("schema")).toString();
        const QString sql = params.value(QStringLiteral("sql")).toString();
        const int maxHops = static_cast<int>(quesail::jsonInteger(params.value(QStringLiteral("maxHops")), 2));
        const int maxNodes = static_cast<int>(quesail::jsonInteger(params.value(QStringLiteral("maxNodes")), 48));
        const SemanticRagContext ctx = buildRagContextForSql(profileId, driver, database, schema, sql, maxHops, maxNodes);
        return makeRpcResult(id, ctx.toJson(impl_->graph));
    }

    if (method == QLatin1String("engine.graph_stats")) {
        return makeRpcResult(id, impl_->graph.stats().toJson());
    }

    if (method == QLatin1String("engine.summarize_entity")) {
        EntityId target;
        target.profileId = params.value(QStringLiteral("profileId")).toString();
        target.database = params.value(QStringLiteral("database")).toString();
        target.schema = params.value(QStringLiteral("schema")).toString();
        target.kind = parseEntityKindKey(params.value(QStringLiteral("kind")).toString());
        target.name = params.value(QStringLiteral("name")).toString();
        target.column = params.value(QStringLiteral("column")).toString();
        const EntitySemanticSummary summary = impl_->graph.summarizeEntity(target);
        QJsonArray upArr;
        for (int i = 0; i < int(summary.upstreamSources.size()); ++i)
            upArr.append(serializeSemanticEdge(summary.upstreamSources.at(i)));
        QJsonArray depArr;
        for (int i = 0; i < int(summary.directDependents.size()); ++i)
            depArr.append(serializeSemanticEdge(summary.directDependents.at(i)));
        QJsonArray originsArr;
        if (target.kind == EntityKind::Column) {
            const QVector<EntityId> origins = impl_->graph.traceViewColumnOrigins(target, 4);
            for (int i = 0; i < int(origins.size()); ++i) {
                const EntityId &o = origins.at(i);
                originsArr.append(QJsonObject{
                    {QStringLiteral("database"), o.database},
                    {QStringLiteral("schema"), o.schema},
                    {QStringLiteral("name"), o.name},
                    {QStringLiteral("column"), o.column},
                    {QStringLiteral("key"), o.canonicalKey()},
                });
            }
        }
        QJsonObject out{
            {QStringLiteral("found"), summary.node.has_value()},
            {QStringLiteral("graphRevision"), static_cast<double>(summary.graphRevision)},
            {QStringLiteral("upstreamSources"), upArr},
            {QStringLiteral("directDependents"), depArr},
            {QStringLiteral("viewColumnOrigins"), originsArr},
        };
        if (summary.node.has_value()) {
            const SemanticNode &n = *summary.node;
            out.insert(QStringLiteral("node"), QJsonObject{
                {QStringLiteral("key"), n.canonicalKey},
                {QStringLiteral("kind"), entityKindKey(n.id.kind)},
                {QStringLiteral("name"), n.id.name},
                {QStringLiteral("column"), n.id.column},
                {QStringLiteral("type"), n.displayType},
                {QStringLiteral("comment"), n.comment},
                {QStringLiteral("nullable"), n.nullable},
                {QStringLiteral("primaryKey"), n.isPrimaryKey},
            });
            if (n.storage.present)
                out.insert(QStringLiteral("storage"), serializeStorageAspect(n.storage));
            if (n.governance.present)
                out.insert(QStringLiteral("governance"), serializeGovernanceAspect(n.governance));
        }
        return makeRpcResult(id, out);
    }

    if (method == QLatin1String("engine.ingest_script")) {
        const QString profileId = params.value(QStringLiteral("profileId")).toString();
        const DatabaseKind driver = parseEngineDriverKey(params.value(QStringLiteral("driver")).toString());
        const QString database = params.value(QStringLiteral("database")).toString();
        const QString schema = params.value(QStringLiteral("schema")).toString();
        const QString scriptId = params.value(QStringLiteral("scriptId")).toString();
        const QString sql = params.value(QStringLiteral("sql")).toString();
        if (profileId.trimmed().isEmpty() || scriptId.trimmed().isEmpty()) {
            return makeRpcError(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                QStringLiteral("profileId and scriptId are required"));
        }
        ingestSqlScript(profileId, driver, database, schema, scriptId, sql);
        return makeRpcResult(id, QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("graphRevision"), static_cast<double>(impl_->graph.revision())},
        });
    }

    if (method == QLatin1String("engine.remove_script")) {
        const QString profileId = params.value(QStringLiteral("profileId")).toString();
        const QString scriptId = params.value(QStringLiteral("scriptId")).toString();
        if (profileId.trimmed().isEmpty() || scriptId.trimmed().isEmpty()) {
            return makeRpcError(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                QStringLiteral("profileId and scriptId are required"));
        }
        removeSqlScript(profileId, scriptId);
        return makeRpcResult(id, QJsonObject{
            {QStringLiteral("ok"), true},
            {QStringLiteral("graphRevision"), static_cast<double>(impl_->graph.revision())},
        });
    }

    if (method == QLatin1String(rpc::kMethodColumnLineage)) {
        const rpc::ColumnLineageRequest req = rpc::ColumnLineageRequest::fromJson(params);
        if (req.sql.trimmed().isEmpty()) {
            return makeRpcError(id, static_cast<int>(WorkerRpcErrorCode::InvalidParams),
                                QStringLiteral("sql is required"));
        }
        const DatabaseKind kind = req.driver.trimmed().isEmpty()
                                      ? DatabaseKind::PostgreSQL
                                      : parseEngineDriverKey(req.driver);
        const ColumnLineageGraph graph = analyzeColumnLineage(
            req.sql, kind == DatabaseKind::Unknown ? DatabaseKind::PostgreSQL : kind);
        rpc::ColumnLineageResponse resp;
        for (int i = 0; i < int(graph.nodes.size()); ++i) {
            const auto &n = graph.nodes.at(i);
            rpc::ColumnLineageNodeDto dto;
            dto.id = n.id;
            if (n.kind == LineageNodeKind::SourceTable) dto.kind = QStringLiteral("source_table");
            else if (n.kind == LineageNodeKind::Cte) dto.kind = QStringLiteral("cte");
            else if (n.kind == LineageNodeKind::Subquery) dto.kind = QStringLiteral("subquery");
            else if (n.kind == LineageNodeKind::Output) dto.kind = QStringLiteral("output");
            else if (n.kind == LineageNodeKind::TargetTable) dto.kind = QStringLiteral("target_table");
            else dto.kind = QStringLiteral("unknown");
            dto.tableOrScope = n.tableOrScope;
            dto.columnName = n.columnName;
            dto.layer = n.layer;
            resp.nodes.append(std::move(dto));
        }
        for (int i = 0; i < int(graph.edges.size()); ++i) {
            const auto &e = graph.edges.at(i);
            rpc::ColumnLineageEdgeDto dto;
            dto.fromNodeId = e.fromNodeId;
            dto.toNodeId = e.toNodeId;
            dto.transform = e.transform;
            resp.edges.append(std::move(dto));
        }
        resp.warnings = graph.warnings;
        return makeRpcResult(id, resp.toJson());
    }

    if (method == QLatin1String(rpc::kMethodVerifyChangePlan)) {
        const rpc::VerifyChangePlanRequest req = rpc::VerifyChangePlanRequest::fromJson(params);
        const ChangePlanRequest domainReq = rpc::toDomainChangePlanRequest(req, &impl_->graph);
        const ChangePlan plan = verifyChangePlan(domainReq);
        return makeRpcResult(id, rpc::toRpcDto(plan).toJson());
    }

    RpcHandler handler;
    {
        QMutexLocker locker(&impl_->handlerMutex);
        const auto it = impl_->customHandlers.constFind(method);
        if (it != impl_->customHandlers.constEnd())
            handler = it.value();
    }
    if (handler) {
        QString err;
        int errCode = static_cast<int>(WorkerRpcErrorCode::ExecutionError);
        const QJsonObject result = handler(params, &err, &errCode);
        if (!err.isEmpty())
            return makeRpcError(id, errCode, err);
        return makeRpcResult(id, result);
    }

    return makeRpcError(id, static_cast<int>(WorkerRpcErrorCode::MethodNotFound),
                        QStringLiteral("Unknown RPC method: %1").arg(method));
}

bool QuesailEngine::startDaemon(const QString &socketPath, QString *error) {
    const QString cleaned = socketPath.trimmed();
    if (cleaned.isEmpty()) {
        if (error)
            *error = QStringLiteral("Socket path must not be empty");
        return false;
    }

    stopDaemon();

    auto server = std::make_unique<QLocalServer>(this);
    server->setSocketOptions(QLocalServer::UserAccessOption);
    QLocalServer::removeServer(cleaned);
    QFile::remove(cleaned);

    if (!server->listen(cleaned)) {
        if (error)
            *error = server->errorString();
        return false;
    }

    QLocalServer *rawServer = server.get();
    connect(rawServer, &QLocalServer::newConnection, this, [this, rawServer]() {
        while (QLocalSocket *client = rawServer->nextPendingConnection()) {
            auto buffer = std::make_shared<QByteArray>();
            connect(client, &QLocalSocket::readyRead, this, [this, client, buffer]() {
                buffer->append(client->readAll());
                for (;;) {
                    QByteArray payload;
                    QString frameErr;
                    const WorkerFrameDecodeStatus st =
                        tryDecodeWorkerRpcFrame(*buffer, payload, &frameErr);
                    if (st == WorkerFrameDecodeStatus::Incomplete)
                        break;
                    if (st == WorkerFrameDecodeStatus::Invalid) {
                        const QByteArray errFrame = encodeWorkerRpcErrorFrame(
                            QJsonValue(), static_cast<int>(WorkerRpcErrorCode::ParseError), frameErr);
                        if (!errFrame.isEmpty())
                            client->write(errFrame);
                        client->flush();
                        buffer->clear();
                        break;
                    }
                    QJsonParseError parseErr;
                    const QJsonDocument doc = QJsonDocument::fromJson(payload, &parseErr);
                    QJsonObject respObj;
                    if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
                        respObj = makeRpcError(QJsonValue(),
                                               static_cast<int>(WorkerRpcErrorCode::ParseError),
                                               parseErr.errorString());
                    } else {
                        respObj = dispatchJsonRpc(doc.object());
                    }
                    const QByteArray outBytes = QJsonDocument(respObj).toJson(QJsonDocument::Compact);
                    const QByteArray frame = encodeWorkerRpcFrame(outBytes);
                    if (!frame.isEmpty()) {
                        client->write(frame);
                        client->flush();
                    }
                }
            });
            connect(client, &QLocalSocket::disconnected, client, &QObject::deleteLater);
        }
    });

    impl_->server = std::move(server);
    impl_->socketPath = cleaned;
    impl_->config.mode = EngineDeploymentMode::Daemon;
    publishEvent(EngineEventKind::DaemonStarted, {}, QStringLiteral("Daemon started on %1").arg(cleaned),
                 QJsonObject{{QStringLiteral("socketPath"), cleaned}});
    return true;
}

void QuesailEngine::stopDaemon() {
    if (!impl_->server)
        return;
    const QString oldPath = impl_->socketPath;
    impl_->server->close();
    impl_->server.reset();
    if (!oldPath.isEmpty()) {
        QLocalServer::removeServer(oldPath);
        QFile::remove(oldPath);
    }
    impl_->socketPath.clear();
    impl_->config.mode = EngineDeploymentMode::InProcess;
    publishEvent(EngineEventKind::DaemonStopped, {}, QStringLiteral("Daemon stopped"),
                 QJsonObject{{QStringLiteral("socketPath"), oldPath}});
}

bool QuesailEngine::isDaemonRunning() const {
    return impl_->server && impl_->server->isListening();
}

QString QuesailEngine::daemonSocketPath() const {
    return impl_->socketPath;
}

std::optional<QJsonObject> QuesailEngine::callDaemonJsonRpc(const QString &socketPath,
                                                            const QString &method,
                                                            const QJsonObject &params,
                                                            int timeoutMs,
                                                            QString *error) {
    QLocalSocket socket;
    socket.connectToServer(socketPath);
    if (!socket.waitForConnected(timeoutMs)) {
        if (error)
            *error = socket.errorString();
        return std::nullopt;
    }

    const QJsonObject req{
        {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
        {QStringLiteral("id"), 1},
        {QStringLiteral("method"), method},
        {QStringLiteral("params"), params},
    };
    const QByteArray payload = QJsonDocument(req).toJson(QJsonDocument::Compact);
    QString encodeErr;
    const QByteArray frame = encodeWorkerRpcFrame(payload, &encodeErr);
    if (frame.isEmpty()) {
        if (error)
            *error = encodeErr;
        return std::nullopt;
    }

    socket.write(frame);
    if (!socket.waitForBytesWritten(timeoutMs)) {
        if (error)
            *error = socket.errorString();
        return std::nullopt;
    }

    QElapsedTimer timer;
    timer.start();
    QByteArray readBuf;
    while (timer.elapsed() < timeoutMs) {
        const int remaining = std::max(1, timeoutMs - static_cast<int>(timer.elapsed()));
        if (socket.bytesAvailable() <= 0 && !socket.waitForReadyRead(remaining))
            break;
        readBuf.append(socket.readAll());
        QByteArray respPayload;
        QString decodeErr;
        const WorkerFrameDecodeStatus st = tryDecodeWorkerRpcFrame(readBuf, respPayload, &decodeErr);
        if (st == WorkerFrameDecodeStatus::Ok) {
            QJsonParseError parseErr;
            const QJsonDocument doc = QJsonDocument::fromJson(respPayload, &parseErr);
            if (parseErr.error != QJsonParseError::NoError || !doc.isObject()) {
                if (error)
                    *error = parseErr.errorString();
                return std::nullopt;
            }
            return doc.object();
        }
        if (st == WorkerFrameDecodeStatus::Invalid) {
            if (error)
                *error = decodeErr;
            return std::nullopt;
        }
    }

    if (error)
        *error = QStringLiteral("Timed out waiting for daemon JSON-RPC response");
    return std::nullopt;
}

} // namespace quesail
