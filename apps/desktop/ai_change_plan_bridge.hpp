// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/agent_access.hpp"
#include "quesail/change_plan.hpp"
#include "quesail/change_plan_audit.hpp"
#include "quesail/database_types.hpp"

#include <QString>

#include <functional>

class QFrame;
class QHBoxLayout;
class QVBoxLayout;
class QWidget;

namespace quesail {
class SemanticGraph;
namespace ui {
class ChangePlanCard;
} // namespace ui
} // namespace quesail

namespace quesail::ui {

struct AiChangePlanInput {
    QString profileId;
    DatabaseKind driver = DatabaseKind::PostgreSQL;
    QString database;
    QString schema;
    QString sql;
    AgentPermission permission = AgentPermission::FullAccess;
    bool isProduction = false;
    bool requireWriteConfirmation = true;
    const SemanticGraph *semanticGraph = nullptr;
    QString dataDirectory;
    ChangePlanLiveExplainCallback liveExplainProbe;
    int repairAttempts = 0;
    bool repaired = false;
};

struct AiChangePlanCardCallbacks {
    std::function<void(const QString &sql)> approveAndExecute;
    std::function<void(const QString &sql)> previewSql;
    std::function<void(const QString &sql)> copySql;
    std::function<void(const QString &rollbackSql)> copyRollbackSql;
    std::function<void(const QString &feedbackPrompt)> repairRequested;
    std::function<void()> cancelled;
};

struct AiChangePlanAutoRepairState {
    int attempts = 0;
    int maxRounds = 2;

    bool shouldAutoRepair(const ChangePlan &plan) const {
        return (!plan.compilerPassed || !plan.semanticPassed) && attempts < maxRounds;
    }

    QString nextRepairPrompt(const ChangePlan &plan) {
        if (!shouldAutoRepair(plan))
            return {};
        ++attempts;
        return formatChangePlanRepairFeedback(plan);
    }

    void reset() { attempts = 0; }
};

void recordDesktopChangePlanAudit(const AiChangePlanInput &input,
                                  const ChangePlan &plan,
                                  ChangePlanAuditOutcome outcome,
                                  const QString &summary = {});

ChangePlan evaluateAiSqlChangePlan(const AiChangePlanInput &input);

bool shouldAutoShowChangePlanCard(const ChangePlan &plan);

ChangePlanCard *createAiChangePlanCard(const ChangePlan &plan,
                                       const AiChangePlanCardCallbacks &callbacks,
                                       QWidget *parent = nullptr);

void attachAiChangePlanUi(QVBoxLayout *turnLayout,
                          QHBoxLayout *actionRow,
                          const AiChangePlanInput &input,
                          const AiChangePlanCardCallbacks &callbacks,
                          QWidget *parent);

void embedReviewChangePlanCard(QFrame *reviewCard,
                               const AiChangePlanInput &input,
                               const AiChangePlanCardCallbacks &callbacks);

QJsonObject buildAiSemanticGraphRagJson(const SemanticGraph *graph,
                                        const QString &profileId,
                                        DatabaseKind driver,
                                        const QString &database,
                                        const QString &schema,
                                        const QString &selection,
                                        const QString &currentSql,
                                        const QString &question);

} // namespace quesail::ui
