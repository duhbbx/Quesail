#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/health_inspection.hpp"
#include "quesail/recovery_wizard.hpp"
#include "quesail/sql_policy_guard.hpp"
#include "workspace_pane.hpp"

#include <QPointer>
#include <QVector>
#include <functional>

class QEvent;
class QFrame;
class QLabel;
class QPlainTextEdit;
class QSplitter;
class QTabWidget;

namespace quesail::ui {
class Button;
class NumberInput;
class ObjectGrid;
class PushButton;
class Select;
class TextInput;
} // namespace quesail::ui

/**
 * Enterprise governance workspace pane providing SQL policy guard & rollback rehearsal,
 * automated database health inspection, and flashback/PITR recovery runbook generation.
 */
class HealthRecoveryPane final : public WorkspacePane {
    Q_OBJECT

public:
    HealthRecoveryPane(const QVector<quesail::ConnectionProfile> *profiles,
                       std::function<quesail::ConnectionProfile(QString)> resolveProfile,
                       std::function<void(QString, QString, QString)> openQuery,
                       std::function<void(QString, QString)> openAiPrompt,
                       QWidget *parent = nullptr);
    ~HealthRecoveryPane() override;

    void refreshConnections();
    QJsonObject sessionState() const override;
    void setBusy(bool busy) override;

protected:
    void changeEvent(QEvent *event) override;

private:
    class PolicyRuleTableModel;
    class PolicyViolationTableModel;
    class InspectionFindingTableModel;

    void buildPolicyTab(QWidget *page);
    void buildInspectionTab(QWidget *page);
    void buildRecoveryTab(QWidget *page);

    void populateConnections();
    void applyThemeStyling();

    // Tab 1: SQL Policy Guard & Rollback Rehearsal
    void evaluateCurrentPolicy();
    void generateRollbackPreview();
    void importPolicyJson();
    void exportPolicyJson();
    void sendRollbackToQuery();
    void updatePolicyStatusBadge(const quesail::SqlPolicyEvaluation &eval);

    // Tab 2: Automated Health Inspection
    void startHealthInspection();
    void cancelHealthInspection();
    void applyInspectionReport(const quesail::HealthInspectionReport &report, quint64 generation);
    void updateInspectionDetail();
    void updateHealthScoreBadge();
    void exportInspectionMarkdown();
    void exportInspectionHtml();
    void triggerAiRootCauseAnalysis();
    void updateInspectionActionStates();

    // Tab 3: Flashback & PITR Recovery Wizard
    void onRecoveryConnectionChanged();
    void generateRecoveryScript();
    void sendRecoveryToQuery();

    QString selectedConnectionId(const quesail::ui::Select *select) const;
    quesail::DatabaseKind driverForConnection(const QString &profileId,
                                              quesail::DatabaseKind fallback = quesail::DatabaseKind::MySQL) const;

    const QVector<quesail::ConnectionProfile> *profiles_ = nullptr;
    std::function<quesail::ConnectionProfile(QString)> resolveProfile_;
    std::function<void(QString, QString, QString)> openQuery_;
    std::function<void(QString, QString)> openAiPrompt_;

    QTabWidget *tabs_ = nullptr;
    bool externalBusy_ = false;

    // Tab 1 widgets
    QFrame *policyTopCard_ = nullptr;
    quesail::ui::Select *policyConnSelect_ = nullptr;
    quesail::ui::Select *policyEnvSelect_ = nullptr;
    quesail::ui::TextInput *policySchemaInput_ = nullptr;
    quesail::ui::NumberInput *policyMaxWriteSpin_ = nullptr;
    quesail::ui::PushButton *evaluateBtn_ = nullptr;
    quesail::ui::Button *rollbackBtn_ = nullptr;
    quesail::ui::Button *importRulesBtn_ = nullptr;
    quesail::ui::Button *exportRulesBtn_ = nullptr;
    quesail::ui::Button *sendPolicyQueryBtn_ = nullptr;
    QLabel *policyStatusBadge_ = nullptr;
    QLabel *policySummaryLabel_ = nullptr;
    QPlainTextEdit *policySqlInput_ = nullptr;
    quesail::ui::ObjectGrid *policyRuleTable_ = nullptr;
    PolicyRuleTableModel *policyRuleModel_ = nullptr;
    quesail::ui::ObjectGrid *policyViolationTable_ = nullptr;
    PolicyViolationTableModel *policyViolationModel_ = nullptr;
    QPlainTextEdit *rollbackPreviewEdit_ = nullptr;
    quesail::SqlPolicyRuleSet ruleSet_;
    quesail::PreChangeRollbackPlan currentRollbackPlan_;

    // Tab 2 widgets
    QFrame *inspectTopCard_ = nullptr;
    quesail::ui::Select *inspectConnSelect_ = nullptr;
    quesail::ui::PushButton *inspectStartBtn_ = nullptr;
    quesail::ui::Button *inspectCancelBtn_ = nullptr;
    quesail::ui::Button *exportMdBtn_ = nullptr;
    quesail::ui::Button *exportHtmlBtn_ = nullptr;
    quesail::ui::Button *aiPromptBtn_ = nullptr;
    QLabel *healthScoreBadge_ = nullptr;
    QLabel *inspectSummaryLabel_ = nullptr;
    quesail::ui::ObjectGrid *findingTable_ = nullptr;
    InspectionFindingTableModel *findingModel_ = nullptr;
    QPlainTextEdit *findingDetailEdit_ = nullptr;
    quesail::HealthInspectionReport currentReport_;
    quesail::Cancellation inspectionCancel_;
    bool inspectionRunning_ = false;
    quint64 inspectionGen_ = 0;

    // Tab 3 widgets
    QFrame *recoveryTopCard_ = nullptr;
    quesail::ui::Select *recoveryConnSelect_ = nullptr;
    quesail::ui::Select *recoveryModeSelect_ = nullptr;
    quesail::ui::TextInput *recoverySchemaInput_ = nullptr;
    quesail::ui::TextInput *recoveryTableInput_ = nullptr;
    quesail::ui::TextInput *recoveryTimestampInput_ = nullptr;
    quesail::ui::TextInput *recoveryStopTimestampInput_ = nullptr;
    quesail::ui::TextInput *recoveryScnInput_ = nullptr;
    quesail::ui::TextInput *recoveryBinlogInput_ = nullptr;
    quesail::ui::PushButton *recoveryGenerateBtn_ = nullptr;
    quesail::ui::Button *recoverySendQueryBtn_ = nullptr;
    QLabel *recoveryStatusLabel_ = nullptr;
    QPlainTextEdit *recoveryPreflightEdit_ = nullptr;
    QPlainTextEdit *recoveryPreviewEdit_ = nullptr;
    QPlainTextEdit *recoveryScriptEdit_ = nullptr;
    QPlainTextEdit *recoveryVerifyEdit_ = nullptr;
    quesail::RecoveryPlan currentRecoveryPlan_;
};
