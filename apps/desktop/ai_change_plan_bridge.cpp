// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "ai_change_plan_bridge.hpp"

#include "change_plan_card.hpp"
#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/semantic_graph_queries.hpp"
#include "quick_action_icons.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QPointer>
#include <QPushButton>
#include <QVBoxLayout>

namespace quesail::ui {

void recordDesktopChangePlanAudit(const AiChangePlanInput &input,
                                  const ChangePlan &plan,
                                  ChangePlanAuditOutcome outcome,
                                  const QString &summary) {
    if (input.dataDirectory.trimmed().isEmpty())
        return;
    try {
        LocalStore store(localStorePath(input.dataDirectory));
        ChangePlanAuditEntry entry;
        entry.profileId = input.profileId;
        entry.database = input.database;
        entry.schema = input.schema;
        entry.driver = input.driver;
        entry.actor = QStringLiteral("desktop-ai");
        entry.verdict = plan.verdict;
        entry.riskTier = plan.riskTier;
        entry.outcome = outcome;
        entry.repairAttempts = input.repairAttempts;
        entry.sql = plan.sql;
        entry.rollbackSql = plan.rollbackSql;
        entry.summary = summary.isEmpty() ? plan.policyReason : summary;
        appendChangePlanAuditEntry(store, std::move(entry));
    } catch (...) {
        // Audit persistence failure must not crash the interactive UI callback.
    }
}

ChangePlan evaluateAiSqlChangePlan(const AiChangePlanInput &input) {
    ChangePlanRequest request;
    request.profileId = input.profileId;
    request.driver = input.driver;
    request.database = input.database;
    request.schema = input.schema;
    request.sql = input.sql;
    request.permission = input.permission;
    request.isProduction = input.isProduction;
    request.requireWriteConfirmation = input.requireWriteConfirmation;
    request.semanticGraph = input.semanticGraph;
    request.liveExplainProbe = input.liveExplainProbe;
    return verifyChangePlan(request);
}

bool shouldAutoShowChangePlanCard(const ChangePlan &plan) {
    return plan.riskTier != CapabilityRiskTier::ReadOnly ||
           plan.verdict != ChangePlanVerdict::Ready ||
           !plan.compilerPassed ||
           !plan.semanticPassed ||
           plan.touchesSensitiveData ||
           plan.largeTableLockRisk ||
           plan.explainProbe.fullTableScan ||
           plan.explainProbe.lockWaitRisk;
}

ChangePlanCard *createAiChangePlanCard(const ChangePlan &plan,
                                       const AiChangePlanCardCallbacks &callbacks,
                                       QWidget *parent) {
    auto *card = new ChangePlanCard(parent);
    card->setChangePlan(plan);
    if (callbacks.approveAndExecute) {
        QObject::connect(card, &ChangePlanCard::approveAndExecuteRequested,
                         card, callbacks.approveAndExecute);
    }
    if (callbacks.previewSql) {
        QObject::connect(card, &ChangePlanCard::previewSqlRequested,
                         card, callbacks.previewSql);
    }
    if (callbacks.copySql) {
        QObject::connect(card, &ChangePlanCard::copySqlRequested,
                         card, callbacks.copySql);
    }
    if (callbacks.copyRollbackSql) {
        QObject::connect(card, &ChangePlanCard::copyRollbackSqlRequested,
                         card, callbacks.copyRollbackSql);
    }
    if (callbacks.repairRequested) {
        QObject::connect(card, &ChangePlanCard::repairRequested,
                         card, callbacks.repairRequested);
    }
    if (callbacks.cancelled) {
        QObject::connect(card, &ChangePlanCard::cancelled,
                         card, callbacks.cancelled);
    }
    return card;
}

void attachAiChangePlanUi(QVBoxLayout *turnLayout,
                          QHBoxLayout *actionRow,
                          const AiChangePlanInput &input,
                          const AiChangePlanCardCallbacks &callbacks,
                          QWidget *parent) {
    if (!turnLayout || input.sql.trimmed().isEmpty())
        return;

    const ChangePlan plan = evaluateAiSqlChangePlan(input);
    AiChangePlanCardCallbacks audited = callbacks;
    if (!input.dataDirectory.trimmed().isEmpty()) {
        auto origExec = callbacks.approveAndExecute;
        audited.approveAndExecute = [input, plan, origExec](const QString &sql) {
            recordDesktopChangePlanAudit(input, plan, ChangePlanAuditOutcome::ApprovedAndExecuted);
            if (origExec)
                origExec(sql);
        };
        auto origCancel = callbacks.cancelled;
        audited.cancelled = [input, plan, origCancel]() {
            recordDesktopChangePlanAudit(input, plan, ChangePlanAuditOutcome::Rejected);
            if (origCancel)
                origCancel();
        };
    }

    if (shouldAutoShowChangePlanCard(plan)) {
        auto *card = createAiChangePlanCard(plan, audited, parent);
        if (input.repairAttempts > 0)
            card->setRepairInfo(input.repairAttempts, input.repaired);
        QPointer<ChangePlanCard> cardRef(card);
        QObject::connect(card, &ChangePlanCard::cancelled, card, [cardRef]() {
            if (cardRef)
                cardRef->setVisible(false);
        });
        turnLayout->addWidget(card);
        return;
    }

    if (!actionRow)
        return;

    auto *toggle = new PushButton(quickActionIcon(QuickActionIcon::Check, false),
                                  quesail::trText(QStringLiteral("预检")),
                                  parent);
    toggle->setObjectName(QStringLiteral("aiChangePlanInspect"));
    toggle->setCheckable(true);
    actionRow->addWidget(toggle);

    auto cardPtr = QPointer<ChangePlanCard>();
    QPointer<QVBoxLayout> layoutRef(turnLayout);
    QPointer<QWidget> parentRef(parent);
    QObject::connect(toggle, &QPushButton::toggled, toggle,
                     [plan, audited, input, layoutRef, parentRef, toggle, cardPtr](bool checked) mutable {
                         if (!cardPtr && checked) {
                             if (!layoutRef)
                                 return;
                             auto *created = createAiChangePlanCard(plan, audited, parentRef.data());
                             if (input.repairAttempts > 0)
                                 created->setRepairInfo(input.repairAttempts, input.repaired);
                             cardPtr = created;
                             QPointer<QPushButton> toggleRef(toggle);
                             QObject::connect(created, &ChangePlanCard::cancelled, created, [toggleRef]() {
                                 if (toggleRef)
                                     toggleRef->setChecked(false);
                             });
                             layoutRef->addWidget(created);
                             return;
                         }
                         if (cardPtr)
                             cardPtr->setVisible(checked);
                     });
}

void embedReviewChangePlanCard(QFrame *reviewCard,
                               const AiChangePlanInput &input,
                               const AiChangePlanCardCallbacks &callbacks) {
    if (!reviewCard || input.sql.trimmed().isEmpty())
        return;
    auto *layout = qobject_cast<QVBoxLayout *>(reviewCard->layout());
    if (!layout)
        return;

    const ChangePlan plan = evaluateAiSqlChangePlan(input);
    AiChangePlanCardCallbacks audited = callbacks;
    if (!input.dataDirectory.trimmed().isEmpty()) {
        auto origExec = callbacks.approveAndExecute;
        audited.approveAndExecute = [input, plan, origExec](const QString &sql) {
            recordDesktopChangePlanAudit(input, plan, ChangePlanAuditOutcome::ApprovedAndExecuted);
            if (origExec)
                origExec(sql);
        };
        auto origCancel = callbacks.cancelled;
        audited.cancelled = [input, plan, origCancel]() {
            recordDesktopChangePlanAudit(input, plan, ChangePlanAuditOutcome::Rejected);
            if (origCancel)
                origCancel();
        };
    }

    auto *card = createAiChangePlanCard(plan, audited, reviewCard);
    if (input.repairAttempts > 0)
        card->setRepairInfo(input.repairAttempts, input.repaired);
    const int insertPos = layout->count() > 0 ? layout->count() - 1 : 0;
    layout->insertWidget(insertPos, card);
}

QJsonObject buildAiSemanticGraphRagJson(const SemanticGraph *graph,
                                        const QString &profileId,
                                        DatabaseKind driver,
                                        const QString &database,
                                        const QString &schema,
                                        const QString &selection,
                                        const QString &currentSql,
                                        const QString &question) {
    if (!graph || profileId.trimmed().isEmpty())
        return {};
    const QString seed = !selection.trimmed().isEmpty() ? selection
                       : !currentSql.trimmed().isEmpty() ? currentSql
                       : question;
    if (seed.trimmed().isEmpty())
        return {};
    const SemanticRagContext rag = buildSemanticRagContextForSql(
        *graph, profileId, driver, database, schema, seed, 2, 24);
    if (rag.contextNodes.isEmpty())
        return {};
    return rag.toJson(*graph);
}

} // namespace quesail::ui
