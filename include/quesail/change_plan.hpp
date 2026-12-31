// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "agent_access.hpp"
#include "capability_catalog.hpp"
#include "semantic_graph.hpp"
#include "semantic_graph_queries.hpp"

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include <functional>
#include <optional>

namespace quesail {

enum class ChangePlanVerdict : quint8 {
    Ready = 0,
    NeedsApproval = 1,
    Blocked = 2,
};

enum class ChangePlanDiagSeverity : quint8 {
    Info = 0,
    Warning = 1,
    Error = 2,
};

QString changePlanVerdictKey(ChangePlanVerdict verdict);

struct ChangePlanDiagnostic {
    QString stage;
    ChangePlanDiagSeverity severity = ChangePlanDiagSeverity::Info;
    int statementIndex = 0;
    int byteOffset = 0;
    QString message;
};

struct ChangePlanExplainProbe {
    bool attempted = false;
    bool succeeded = false;
    bool fullTableScan = false;
    bool lockWaitRisk = false;
    qint64 estimatedRows = -1;
    double estimatedCost = -1.0;
    QString explainSql;
    QString summary;
    QString error;

    QJsonObject toJson() const;
};

using ChangePlanLiveExplainCallback =
    std::function<ChangePlanExplainProbe(DatabaseKind driver, const QString &statementSql)>;

class Database;

struct ChangePlanRequest {
    QString profileId;
    DatabaseKind driver = DatabaseKind::PostgreSQL;
    QString database;
    QString schema;
    QString sql;
    AgentPermission permission = AgentPermission::ReadOnly;
    bool isProduction = false;
    bool requireWriteConfirmation = true;
    const SemanticGraph *semanticGraph = nullptr;
    bool verifyObjectsExistInGraph = false;
    ChangePlanLiveExplainCallback liveExplainProbe;
};

struct ChangePlan {
    QString sql;
    DatabaseKind driver = DatabaseKind::PostgreSQL;
    int statementCount = 0;
    bool compilerPassed = true;
    bool semanticPassed = true;
    bool policyAllowed = false;
    bool requiresApproval = false;
    CapabilityRiskTier riskTier = CapabilityRiskTier::ReadOnly;
    ChangePlanVerdict verdict = ChangePlanVerdict::Blocked;
    QString policyReason;
    QVector<ChangePlanDiagnostic> diagnostics;
    QStringList targetObjects;
    SemanticImpactReport impact;
    bool touchesSensitiveData = false;
    GovernanceSensitivity highestPiiRisk = GovernanceSensitivity::None;
    qint64 maxTouchedTableBytes = -1;
    qint64 maxTouchedTableRows = -1;
    bool largeTableLockRisk = false;
    ChangePlanExplainProbe explainProbe;
    bool rollbackReversible = true;
    QString rollbackSql;
    QString rollbackNote;

    int errorCount() const;
    int warningCount() const;
    QJsonObject toJson() const;
};

using ChangePlanRepairCallback =
    std::function<std::optional<QString>(const ChangePlan &failedPlan, int attempt)>;

struct ChangePlanRepairResult {
    ChangePlan finalPlan;
    int repairAttempts = 0;
    QVector<ChangePlan> history;
    bool repaired = false;
};

ChangePlan verifyChangePlan(const ChangePlanRequest &request);

ChangePlanExplainProbe runLiveExplainProbe(Database &db,
                                           DatabaseKind driver,
                                           const QString &statementSql);

QString formatChangePlanRepairFeedback(const ChangePlan &failedPlan);

ChangePlanRepairResult verifyAndRepairChangePlan(const ChangePlanRequest &request,
                                                 const ChangePlanRepairCallback &repairFn,
                                                 int maxRepairRounds = 2);

} // namespace quesail
