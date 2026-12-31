// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "capability_catalog.hpp"
#include "change_plan.hpp"
#include "database_storage_usage.hpp"
#include "engine_registry.hpp"
#include "semantic_graph.hpp"
#include "semantic_graph_queries.hpp"

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QVector>

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

namespace quesail {

enum class EngineDeploymentMode : quint8 {
    InProcess = 0,
    Daemon = 1,
    RemoteClient = 2,
};

QString engineDeploymentModeKey(EngineDeploymentMode mode);

enum class EngineEventKind : quint8 {
    MetadataIngested = 0,
    StorageSnapshotAttached = 1,
    ComplianceReportAttached = 2,
    ChangePlanVerified = 3,
    CapabilityCatalogUpdated = 4,
    DaemonStarted = 5,
    DaemonStopped = 6,
    DependenciesIngested = 7,
    ScriptIndexed = 8,
};

QString engineEventKindKey(EngineEventKind kind);

struct EngineEvent {
    quint64 sequence = 0;
    qint64 timestampMs = 0;
    EngineEventKind kind = EngineEventKind::MetadataIngested;
    QString profileId;
    QString summary;
    QJsonObject payload;

    QJsonObject toJson() const;
};

struct EngineConfig {
    EngineDeploymentMode mode = EngineDeploymentMode::InProcess;
    bool loadBuiltinCapabilities = true;
    int maxEventHistory = 128;
};

/**
 * Dual-mode headless control plane facade unifying EngineRegistry, SemanticGraph,
 * CapabilityCatalog, verifiable ChangePlan verification, Schema-First RPC dispatch,
 * and a thread-safe structured event bus.
 *
 * Desktop hosts call methods directly in-process (zero serialization overhead);
 * Web, CLI, MCP, and remote tools talk to the exact same contract over a local
 * Unix domain socket JSON-RPC 2.0 daemon.
 */
class QuesailEngine final : public QObject {
    Q_OBJECT

public:
    using EventListener = std::function<void(const EngineEvent &)>;
    using RpcHandler = std::function<QJsonObject(const QJsonObject &params,
                                                 QString *errorOut,
                                                 int *errorCodeOut)>;

    explicit QuesailEngine(EngineConfig config = {}, QObject *parent = nullptr);
    ~QuesailEngine() override;

    EngineDeploymentMode deploymentMode() const;
    const EngineRegistry &engineRegistry() const;
    SemanticGraph &semanticGraph();
    const SemanticGraph &semanticGraph() const;
    CapabilityCatalog &capabilityCatalog();
    const CapabilityCatalog &capabilityCatalog() const;

    // Direct in-process facade (zero serialization overhead).
    void ingestMetadataSnapshot(const MetadataSnapshot &snapshot, bool includeViewLineage = true);
    void attachStorageSnapshot(const DatabaseStorageSnapshot &snapshot);
    void attachComplianceReport(const QString &profileId, const ComplianceScanReport &report);
    void ingestCatalogDependencies(const QString &profileId,
                                   DatabaseKind driver,
                                   const CatalogDependencyResult &deps,
                                   const QString &sourceScopeKey = {});
    void ingestSqlScript(const QString &profileId,
                         DatabaseKind driver,
                         const QString &database,
                         const QString &schema,
                         const QString &scriptId,
                         const QString &sql);
    void removeSqlScript(const QString &profileId, const QString &scriptId);
    SemanticGraphStats graphStats() const;
    ChangePlan verifyChangePlan(const ChangePlanRequest &request);
    ChangePlanRepairResult verifyAndRepairChangePlan(const ChangePlanRequest &request,
                                                     const ChangePlanRepairCallback &repairFn,
                                                     int maxRepairRounds = 2);
    SemanticImpactReport computeDropImpact(const EntityId &target,
                                           int maxDepth = 3,
                                           int maxNodes = 128) const;
    SemanticRagContext buildRagContextForSql(const QString &profileId,
                                             DatabaseKind driver,
                                             const QString &database,
                                             const QString &schema,
                                             const QString &sql,
                                             int maxHops = 2,
                                             int maxNodes = 48) const;

    // Thread-safe structured event bus.
    quint64 subscribeEvents(EventListener listener);
    void unsubscribeEvents(quint64 subscriptionId);
    QVector<EngineEvent> recentEvents(int limit = 50) const;
    void publishEvent(EngineEventKind kind,
                      const QString &profileId,
                      const QString &summary,
                      const QJsonObject &payload = {});

    // Unified JSON-RPC 2.0 control plane dispatch.
    void registerRpcHandler(const QString &method, RpcHandler handler);
    bool unregisterRpcHandler(const QString &method);
    QJsonObject dispatchJsonRpc(const QJsonObject &request);

    // Dual-mode daemon transport over owner-only (0600) local socket.
    bool startDaemon(const QString &socketPath, QString *error = nullptr);
    void stopDaemon();
    bool isDaemonRunning() const;
    QString daemonSocketPath() const;

    static std::optional<QJsonObject> callDaemonJsonRpc(const QString &socketPath,
                                                        const QString &method,
                                                        const QJsonObject &params = {},
                                                        int timeoutMs = 5000,
                                                        QString *error = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace quesail
