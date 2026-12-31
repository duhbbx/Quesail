// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "change_plan_card.hpp"

#include "chrome_buttons.hpp"
#include "quesail/i18n.hpp"
#include "quick_action_icons.hpp"
#include "theme_style.hpp"

#include <QClipboard>
#include <QColor>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QStyle>
#include <QVBoxLayout>

namespace quesail::ui {

namespace {

constexpr int kMaxListedImpactNames = 5;

QString diagnosticSeverityTag(quesail::ChangePlanDiagSeverity severity) {
    switch (severity) {
    case quesail::ChangePlanDiagSeverity::Error:
        return QStringLiteral("ERROR");
    case quesail::ChangePlanDiagSeverity::Warning:
        return QStringLiteral("WARN");
    case quesail::ChangePlanDiagSeverity::Info:
        return QStringLiteral("INFO");
    }
    return QStringLiteral("INFO");
}

QString formatRollbackBody(const quesail::ChangePlan &plan) {
    const QString sql = plan.rollbackSql.trimmed();
    const QString note = plan.rollbackNote.trimmed();
    if (!sql.isEmpty() && !note.isEmpty())
        return QStringLiteral("%1\n-- %2").arg(sql, note);
    if (!sql.isEmpty())
        return sql;
    return note;
}

} // namespace

ChangePlanCard::ChangePlanCard(QWidget *parent) : QFrame(parent) {
    setObjectName(QStringLiteral("changePlanCard"));
    styleCardPanel(this);

    auto *rootLayout = new QVBoxLayout(this);
    rootLayout->setContentsMargins(12, 10, 12, 10);
    rootLayout->setSpacing(8);

    // Header badge strip
    auto *badgeRow = new QHBoxLayout();
    badgeRow->setContentsMargins(0, 0, 0, 0);
    badgeRow->setSpacing(6);

    verdictBadge_ = makeBadgeLabel(quesail::trText("禁止执行"), QStringLiteral("danger"), this);
    verdictBadge_->setObjectName(QStringLiteral("changePlanVerdictBadge"));
    riskBadge_ = makeBadgeLabel(quesail::trText("只读"), QStringLiteral("dev"), this);
    riskBadge_->setObjectName(QStringLiteral("changePlanRiskBadge"));
    compilerBadge_ = makeBadgeLabel(quesail::trText("语法校验"), QStringLiteral("default"), this);
    compilerBadge_->setObjectName(QStringLiteral("changePlanCompilerBadge"));
    repairBadge_ = makeBadgeLabel(quesail::trText("语法校验"), QStringLiteral("staging"), this);
    repairBadge_->setObjectName(QStringLiteral("changePlanRepairBadge"));
    repairBadge_->setProperty("i18nSkip", true);
    piiBadge_ = makeBadgeLabel(quesail::trText("隐私合规扫描"), QStringLiteral("warning"), this);
    piiBadge_->setObjectName(QStringLiteral("changePlanPiiBadge"));
    largeTableBadge_ = makeBadgeLabel(quesail::trText("大表"), QStringLiteral("warning"), this);
    largeTableBadge_->setObjectName(QStringLiteral("changePlanLargeTableBadge"));
    explainBadge_ = makeBadgeLabel(quesail::trText("执行计划"), QStringLiteral("dev"), this);
    explainBadge_->setObjectName(QStringLiteral("changePlanExplainBadge"));
    rollbackBadge_ = makeBadgeLabel(quesail::trText("可回滚"), QStringLiteral("success"), this);
    rollbackBadge_->setObjectName(QStringLiteral("changePlanRollbackBadge"));

    badgeRow->addWidget(verdictBadge_);
    badgeRow->addWidget(riskBadge_);
    badgeRow->addWidget(compilerBadge_);
    badgeRow->addWidget(repairBadge_);
    badgeRow->addWidget(piiBadge_);
    badgeRow->addWidget(largeTableBadge_);
    badgeRow->addWidget(explainBadge_);
    badgeRow->addWidget(rollbackBadge_);
    badgeRow->addStretch(1);
    rootLayout->addLayout(badgeRow);

    repairBadge_->setVisible(false);
    piiBadge_->setVisible(false);
    largeTableBadge_->setVisible(false);
    explainBadge_->setVisible(false);
    rollbackBadge_->setVisible(false);

    // Body summary labels & read-only views
    policyReasonLabel_ = new QLabel(this);
    policyReasonLabel_->setObjectName(QStringLiteral("changePlanPolicyReason"));
    policyReasonLabel_->setWordWrap(true);
    policyReasonLabel_->setProperty("i18nSkip", true);
    rootLayout->addWidget(policyReasonLabel_);
    policyReasonLabel_->setVisible(false);

    targetsLabel_ = new QLabel(this);
    targetsLabel_->setObjectName(QStringLiteral("changePlanTargets"));
    targetsLabel_->setWordWrap(true);
    targetsLabel_->setProperty("i18nSkip", true);
    rootLayout->addWidget(targetsLabel_);
    targetsLabel_->setVisible(false);

    impactLabel_ = new QLabel(this);
    impactLabel_->setObjectName(QStringLiteral("changePlanImpact"));
    impactLabel_->setWordWrap(true);
    impactLabel_->setProperty("i18nSkip", true);
    rootLayout->addWidget(impactLabel_);
    impactLabel_->setVisible(false);

    explainLabel_ = new QLabel(this);
    explainLabel_->setObjectName(QStringLiteral("changePlanExplainSummary"));
    explainLabel_->setWordWrap(true);
    explainLabel_->setProperty("i18nSkip", true);
    rootLayout->addWidget(explainLabel_);
    explainLabel_->setVisible(false);

    diagnosticsHeaderLabel_ = new QLabel(this);
    diagnosticsHeaderLabel_->setObjectName(QStringLiteral("changePlanDiagHeader"));
    diagnosticsHeaderLabel_->setProperty("i18nSkip", true);
    rootLayout->addWidget(diagnosticsHeaderLabel_);
    diagnosticsHeaderLabel_->setVisible(false);

    diagnosticsView_ = new MultiLineInput(this);
    diagnosticsView_->setObjectName(QStringLiteral("changePlanDiagView"));
    diagnosticsView_->setReadOnly(true);
    diagnosticsView_->setMaximumHeight(96);
    diagnosticsView_->setProperty("i18nSkip", true);
    rootLayout->addWidget(diagnosticsView_);
    diagnosticsView_->setVisible(false);

    rollbackHeaderLabel_ = new QLabel(quesail::trText("回滚"), this);
    rollbackHeaderLabel_->setObjectName(QStringLiteral("changePlanRollbackHeader"));
    rootLayout->addWidget(rollbackHeaderLabel_);
    rollbackHeaderLabel_->setVisible(false);

    rollbackView_ = new MultiLineInput(this);
    rollbackView_->setObjectName(QStringLiteral("changePlanRollbackView"));
    rollbackView_->setReadOnly(true);
    rollbackView_->setMaximumHeight(84);
    rollbackView_->setProperty("i18nSkip", true);
    rootLayout->addWidget(rollbackView_);
    rollbackView_->setVisible(false);

    // Action bar
    auto *actionRow = new QHBoxLayout();
    actionRow->setContentsMargins(0, 2, 0, 0);
    actionRow->setSpacing(6);

    approveButton_ = new PushButton(quesail::trText("执行"), this);
    approveButton_->setObjectName(QStringLiteral("changePlanApproveBtn"));
    repairButton_ = new Button(quesail::trText("语法校验"), QStringLiteral("changePlanRepairBtn"),
                               QuickActionIcon::Check, this);
    previewButton_ = new Button(quesail::trText("打开预览 SQL"), QStringLiteral("changePlanPreviewBtn"),
                                QuickActionIcon::Open, this);
    copySqlButton_ = new Button(quesail::trText("复制 SQL"), QStringLiteral("changePlanCopySqlBtn"),
                                QuickActionIcon::Copy, this);
    copyRollbackButton_ = new Button(quesail::trText("回滚"), QStringLiteral("changePlanCopyRollbackBtn"),
                                     QuickActionIcon::Undo, this);
    cancelButton_ = new Button(quesail::trText("取消"), QStringLiteral("changePlanCancelBtn"),
                               QuickActionIcon::Close, this);

    actionRow->addWidget(approveButton_);
    actionRow->addWidget(repairButton_);
    actionRow->addWidget(previewButton_);
    actionRow->addWidget(copySqlButton_);
    actionRow->addWidget(copyRollbackButton_);
    actionRow->addStretch(1);
    actionRow->addWidget(cancelButton_);
    rootLayout->addLayout(actionRow);

    repairButton_->setVisible(false);
    copyRollbackButton_->setVisible(false);

    connect(approveButton_, &QPushButton::clicked, this, [this]() {
        if (plan_.verdict != quesail::ChangePlanVerdict::Blocked && !plan_.sql.trimmed().isEmpty())
            emit approveAndExecuteRequested(plan_.sql);
    });
    connect(repairButton_, &QToolButton::clicked, this, [this]() {
        if (!plan_.compilerPassed || !plan_.semanticPassed)
            emit repairRequested(quesail::formatChangePlanRepairFeedback(plan_));
    });
    connect(previewButton_, &QToolButton::clicked, this, [this]() {
        if (!plan_.sql.trimmed().isEmpty())
            emit previewSqlRequested(plan_.sql);
    });
    connect(copySqlButton_, &QToolButton::clicked, this, [this]() {
        if (plan_.sql.trimmed().isEmpty())
            return;
        if (QClipboard *clipboard = QGuiApplication::clipboard())
            clipboard->setText(plan_.sql);
        emit copySqlRequested(plan_.sql);
    });
    connect(copyRollbackButton_, &QToolButton::clicked, this, [this]() {
        if (plan_.rollbackSql.trimmed().isEmpty())
            return;
        if (QClipboard *clipboard = QGuiApplication::clipboard())
            clipboard->setText(plan_.rollbackSql);
        emit copyRollbackSqlRequested(plan_.rollbackSql);
    });
    connect(cancelButton_, &QToolButton::clicked, this, &ChangePlanCard::cancelled);

    bindThemeRefresh(this, [this]() { applyThemeStyle(); });
    rebuildView();
}

void ChangePlanCard::setChangePlan(const quesail::ChangePlan &plan) {
    plan_ = plan;
    rebuildView();
}

void ChangePlanCard::setRepairInfo(int repairAttempts, bool repaired) {
    repairAttempts_ = repairAttempts < 0 ? 0 : repairAttempts;
    repaired_ = repaired;
    rebuildView();
}

void ChangePlanCard::setBadgeKind(QLabel *label, const QString &kind) {
    if (!label)
        return;
    label->setProperty("badgeKind", kind);
    if (QStyle *s = label->style()) {
        s->unpolish(label);
        s->polish(label);
    }
}

void ChangePlanCard::setStatusTone(QLabel *label, const QString &tone) {
    if (!label)
        return;
    label->setProperty("statusTone", tone);
    if (QStyle *s = label->style()) {
        s->unpolish(label);
        s->polish(label);
    }
}

QString ChangePlanCard::formatDiagnosticsText(const quesail::ChangePlan &plan) {
    QStringList lines;
    lines.reserve(int(plan.diagnostics.size()));
    for (int i = 0; i < int(plan.diagnostics.size()); ++i) {
        const auto &diag = plan.diagnostics.at(i);
        const QString stage = diag.stage.trimmed().isEmpty() ? QStringLiteral("check") : diag.stage.trimmed();
        lines.append(QStringLiteral("[%1][%2] %3")
                         .arg(stage, diagnosticSeverityTag(diag.severity), diag.message.trimmed()));
    }
    return lines.join(QLatin1Char('\n'));
}

QString ChangePlanCard::formatImpactSummary(const quesail::ChangePlan &plan) {
    const auto &impact = plan.impact;
    QStringList counts;
    if (impact.foreignKeyCount > 0)
        counts.append(QStringLiteral("%1: %2").arg(quesail::trText("外键")).arg(impact.foreignKeyCount));
    if (impact.viewCount > 0)
        counts.append(QStringLiteral("%1: %2").arg(quesail::trText("视图")).arg(impact.viewCount));
    if (impact.routineCount > 0)
        counts.append(QStringLiteral("%1: %2").arg(quesail::trText("例程")).arg(impact.routineCount));
    if (impact.scriptCount > 0)
        counts.append(QStringLiteral("%1: %2").arg(quesail::trText("脚本")).arg(impact.scriptCount));

    QStringList names;
    const int total = int(impact.affected.size());
    const int limit = total < kMaxListedImpactNames ? total : kMaxListedImpactNames;
    for (int i = 0; i < limit; ++i) {
        const auto &entry = impact.affected.at(i);
        const QString display = entry.entity.name.trimmed().isEmpty() ? entry.label.trimmed()
                                                                      : entry.entity.name.trimmed();
        if (!display.isEmpty() && !names.contains(display))
            names.append(display);
    }

    QString summary = QStringLiteral("%1 (%2)").arg(quesail::trText("依赖对象")).arg(impact.totalAffected());
    if (!counts.isEmpty())
        summary += QStringLiteral(": %1").arg(counts.join(QStringLiteral(", ")));
    if (!names.isEmpty()) {
        summary += QStringLiteral(" — %1").arg(names.join(QStringLiteral(", ")));
        if (total > limit)
            summary += QStringLiteral(" (+%1)").arg(total - limit);
    }
    return summary;
}

void ChangePlanCard::rebuildView() {
    // Verdict badge
    if (plan_.verdict == quesail::ChangePlanVerdict::Ready) {
        verdictBadge_->setText(quesail::trText("允许执行"));
        setBadgeKind(verdictBadge_, QStringLiteral("success"));
    } else if (plan_.verdict == quesail::ChangePlanVerdict::NeedsApproval) {
        verdictBadge_->setText(quesail::trText("需要确认"));
        setBadgeKind(verdictBadge_, QStringLiteral("warning"));
    } else {
        verdictBadge_->setText(quesail::trText("禁止执行"));
        setBadgeKind(verdictBadge_, QStringLiteral("danger"));
    }

    // Risk badge
    if (plan_.riskTier == quesail::CapabilityRiskTier::Destructive) {
        riskBadge_->setText(quesail::trText("高风险"));
        setBadgeKind(riskBadge_, QStringLiteral("danger"));
    } else if (plan_.riskTier == quesail::CapabilityRiskTier::Mutating) {
        riskBadge_->setText(quesail::trText("需要确认"));
        setBadgeKind(riskBadge_, QStringLiteral("warning"));
    } else {
        riskBadge_->setText(quesail::trText("只读"));
        setBadgeKind(riskBadge_, QStringLiteral("dev"));
    }

    // Compiler check badge
    compilerBadge_->setText(quesail::trText("语法校验"));
    setBadgeKind(compilerBadge_,
                 plan_.compilerPassed ? QStringLiteral("success") : QStringLiteral("danger"));

    // Repair badge
    const bool showRepair = repairAttempts_ > 0 && repaired_;
    if (showRepair) {
        repairBadge_->setText(
            QStringLiteral("%1 #%2").arg(quesail::trText("语法校验")).arg(repairAttempts_));
        setBadgeKind(repairBadge_, QStringLiteral("staging"));
    }
    repairBadge_->setVisible(showRepair);

    // Optional warning/reversibility badges
    piiBadge_->setVisible(plan_.touchesSensitiveData);
    largeTableBadge_->setVisible(plan_.largeTableLockRisk);
    const bool showExplain = plan_.explainProbe.attempted;
    if (showExplain) {
        if (!plan_.explainProbe.succeeded) {
            setBadgeKind(explainBadge_, QStringLiteral("default"));
        } else if (plan_.explainProbe.fullTableScan || plan_.explainProbe.lockWaitRisk) {
            setBadgeKind(explainBadge_, QStringLiteral("warning"));
        } else {
            setBadgeKind(explainBadge_, QStringLiteral("success"));
        }
        QStringList meta;
        if (plan_.explainProbe.fullTableScan)
            meta.append(QStringLiteral("FULL SCAN"));
        if (plan_.explainProbe.lockWaitRisk)
            meta.append(quesail::trText("锁等待"));
        if (plan_.explainProbe.estimatedRows >= 0)
            meta.append(QStringLiteral("rows=%1").arg(plan_.explainProbe.estimatedRows));
        if (plan_.explainProbe.estimatedCost >= 0.0)
            meta.append(QStringLiteral("cost=%1").arg(plan_.explainProbe.estimatedCost, 0, 'f', 1));
        QString text = quesail::trText("执行计划");
        if (!meta.isEmpty())
            text += QStringLiteral(": %1").arg(meta.join(QStringLiteral(" · ")));
        if (!plan_.explainProbe.summary.trimmed().isEmpty())
            text += QStringLiteral("\n%1").arg(plan_.explainProbe.summary.trimmed());
        else if (!plan_.explainProbe.error.trimmed().isEmpty())
            text += QStringLiteral(": %1").arg(plan_.explainProbe.error.trimmed());
        explainLabel_->setText(text);
        setStatusTone(explainLabel_, (plan_.explainProbe.fullTableScan || plan_.explainProbe.lockWaitRisk)
                                         ? QStringLiteral("warning")
                                         : QStringLiteral("muted"));
    } else {
        explainLabel_->clear();
    }
    explainBadge_->setVisible(showExplain);
    explainLabel_->setVisible(showExplain);
    rollbackBadge_->setVisible(plan_.rollbackReversible);

    // Policy reason
    const QString reason = plan_.policyReason.trimmed();
    policyReasonLabel_->setText(reason);
    if (plan_.verdict == quesail::ChangePlanVerdict::Blocked) {
        setStatusTone(policyReasonLabel_, QStringLiteral("error"));
    } else if (plan_.verdict == quesail::ChangePlanVerdict::NeedsApproval) {
        setStatusTone(policyReasonLabel_, QStringLiteral("warning"));
    } else {
        setStatusTone(policyReasonLabel_, QStringLiteral("muted"));
    }
    policyReasonLabel_->setVisible(!reason.isEmpty());

    // Target objects
    if (!plan_.targetObjects.isEmpty()) {
        targetsLabel_->setText(QStringLiteral("%1: %2").arg(
            quesail::trText("目标对象"), plan_.targetObjects.join(QStringLiteral(", "))));
        targetsLabel_->setVisible(true);
    } else {
        targetsLabel_->clear();
        targetsLabel_->setVisible(false);
    }

    // Impact summary
    if (plan_.impact.totalAffected() > 0) {
        impactLabel_->setText(formatImpactSummary(plan_));
        impactLabel_->setVisible(true);
    } else {
        impactLabel_->clear();
        impactLabel_->setVisible(false);
    }

    // Diagnostics
    const bool hasDiagnostics = !plan_.diagnostics.isEmpty();
    if (hasDiagnostics) {
        const QString header = QStringLiteral("%1 (%2: %3, %4: %5)")
                                   .arg(quesail::trText("诊断"), quesail::trText("错误"))
                                   .arg(plan_.errorCount())
                                   .arg(quesail::trText("警告"))
                                   .arg(plan_.warningCount());
        diagnosticsHeaderLabel_->setText(header);
        diagnosticsView_->setPlainText(formatDiagnosticsText(plan_));
    } else {
        diagnosticsHeaderLabel_->clear();
        diagnosticsView_->clear();
    }
    diagnosticsHeaderLabel_->setVisible(hasDiagnostics);
    diagnosticsView_->setVisible(hasDiagnostics);

    // Rollback block
    const QString rollbackBody = formatRollbackBody(plan_);
    const bool hasRollbackDetails = !rollbackBody.isEmpty();
    if (hasRollbackDetails) {
        rollbackView_->setPlainText(rollbackBody);
    } else {
        rollbackView_->clear();
    }
    rollbackHeaderLabel_->setVisible(hasRollbackDetails);
    rollbackView_->setVisible(hasRollbackDetails);

    // Action button enablement
    const bool hasSql = !plan_.sql.trimmed().isEmpty();
    const bool canExecute = hasSql && plan_.verdict != quesail::ChangePlanVerdict::Blocked;
    const bool canRepair = hasSql && (!plan_.compilerPassed || !plan_.semanticPassed);
    const bool hasRollbackSql = !plan_.rollbackSql.trimmed().isEmpty();

    approveButton_->setEnabled(canExecute);
    repairButton_->setVisible(canRepair);
    repairButton_->setEnabled(canRepair);
    previewButton_->setEnabled(hasSql);
    copySqlButton_->setEnabled(hasSql);
    copyRollbackButton_->setEnabled(hasRollbackSql);
    copyRollbackButton_->setVisible(hasRollbackSql);

    applyThemeStyle();
}

void ChangePlanCard::applyThemeStyle() {
    const auto &c = quesail::activeThemeSpec().colors;
    const QColor approveColor = approveButton_->isEnabled()
                                    ? (plan_.verdict == quesail::ChangePlanVerdict::NeedsApproval
                                           ? QColor(c.warning)
                                           : QColor(c.accent))
                                    : QColor(c.textMuted);
    approveButton_->setIcon(quickActionIcon(QuickActionIcon::Run, false, approveColor));

    const QColor secondaryColor(c.textSecondary);
    setButtonIcon(repairButton_, QuickActionIcon::Check, QColor(c.warning));
    setButtonIcon(previewButton_, QuickActionIcon::Open, secondaryColor);
    setButtonIcon(copySqlButton_, QuickActionIcon::Copy, secondaryColor);
    setButtonIcon(copyRollbackButton_, QuickActionIcon::Undo, secondaryColor);
    setButtonIcon(cancelButton_, QuickActionIcon::Close, secondaryColor);
}

} // namespace quesail::ui
