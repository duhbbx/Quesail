// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/change_plan.hpp"

#include <QFrame>
#include <QString>

class QLabel;
class QWidget;

namespace quesail::ui {

class Button;
class MultiLineInput;
class PushButton;

/**
 * Reusable card widget presenting a verified ChangePlan with risk/impact/PII/
 * rollback badges, diagnostics preview, and explicit execute/preview/copy/cancel
 * actions.
 */
class ChangePlanCard final : public QFrame {
    Q_OBJECT

public:
    explicit ChangePlanCard(QWidget *parent = nullptr);

    void setChangePlan(const quesail::ChangePlan &plan);
    const quesail::ChangePlan &changePlan() const { return plan_; }

    void setRepairInfo(int repairAttempts, bool repaired);
    int repairAttempts() const { return repairAttempts_; }
    bool wasRepaired() const { return repaired_; }

signals:
    void approveAndExecuteRequested(const QString &sql);
    void previewSqlRequested(const QString &sql);
    void copySqlRequested(const QString &sql);
    void copyRollbackSqlRequested(const QString &rollbackSql);
    void repairRequested(const QString &feedbackPrompt);
    void cancelled();

private:
    void rebuildView();
    void applyThemeStyle();
    static void setBadgeKind(QLabel *label, const QString &kind);
    static void setStatusTone(QLabel *label, const QString &tone);
    static QString formatDiagnosticsText(const quesail::ChangePlan &plan);
    static QString formatImpactSummary(const quesail::ChangePlan &plan);

    quesail::ChangePlan plan_;
    int repairAttempts_ = 0;
    bool repaired_ = false;

    QLabel *verdictBadge_ = nullptr;
    QLabel *riskBadge_ = nullptr;
    QLabel *compilerBadge_ = nullptr;
    QLabel *repairBadge_ = nullptr;
    QLabel *piiBadge_ = nullptr;
    QLabel *largeTableBadge_ = nullptr;
    QLabel *explainBadge_ = nullptr;
    QLabel *rollbackBadge_ = nullptr;

    QLabel *policyReasonLabel_ = nullptr;
    QLabel *targetsLabel_ = nullptr;
    QLabel *impactLabel_ = nullptr;
    QLabel *explainLabel_ = nullptr;
    QLabel *diagnosticsHeaderLabel_ = nullptr;
    MultiLineInput *diagnosticsView_ = nullptr;
    QLabel *rollbackHeaderLabel_ = nullptr;
    MultiLineInput *rollbackView_ = nullptr;

    PushButton *approveButton_ = nullptr;
    Button *repairButton_ = nullptr;
    Button *previewButton_ = nullptr;
    Button *copySqlButton_ = nullptr;
    Button *copyRollbackButton_ = nullptr;
    Button *cancelButton_ = nullptr;
};

} // namespace quesail::ui
