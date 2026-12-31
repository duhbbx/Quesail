// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/quesail_engine.hpp"

#include "quesail/json_integer.hpp"
#include "quesail/metadata_cache.hpp"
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
    return QJsonObject{
        {QStringLiteral("totalAffected"), report.totalAffected()},
        {QStringLiteral("foreignKeyCount"), report.foreignKeyCount},
        {QStringLiteral("viewCount"), report.viewCount},
        {QStringLiteral("routineCount"), report.routineCount},
        {QStringLiteral("scriptCount"), report.scriptCount},
        {QStringLiteral("truncated"), report.truncated},
        {QStringLiteral("affectedNames"), QJsonArray::fromStringList(names)},
    };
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
        QVector<EngineManifest> manifests;
        if (!family.isEmpty()) {
            manifests = registry.enginesInFamily(family);
        } else {
            const auto &kinds = allDatabaseKinds();
            for (int i = 0; i < int(kinds.size()); ++i) {
                if (auto found = registry.find(kinds.at(i)))
                    manifests.append(*found);
            }
        }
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
