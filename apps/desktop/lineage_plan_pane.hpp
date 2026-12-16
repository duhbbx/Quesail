#pragma once

#include "quesail/column_lineage.hpp"
#include "quesail/types.hpp"
#include "workspace_pane.hpp"

#include <atomic>
#include <memory>
#include <optional>

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableView;

namespace quesail {
class AiCompletion;
class QueryService;
namespace ui {
class Button;
class Select;
} // namespace ui
} // namespace quesail

class LineageGraphCanvas;
class LineageEdgeTableModel;
class PlanDiffTableModel;

/// Workspace pane providing column-level SQL data lineage visualization,
/// explain-plan diff comparison, and Monitor -> Plan -> AI Optimize closed loop.
class LineagePlanPane final : public WorkspacePane {
    Q_OBJECT
public:
    explicit LineagePlanPane(QWidget *parent = nullptr);
    ~LineagePlanPane() override;

    QJsonObject sessionState() const override;

    void openPlanOptimizationLoop(const quesail::ConnectionProfile &profile,
                                  const QString &sql,
                                  const QString &sourceLabel = {});
    void setTargetConnection(const quesail::ConnectionProfile &profile);
    void setSqlForOptimization(const QString &sql);
    void fetchBeforePlan();
    void triggerAiOptimization();
    void compareOptimizedPlan();

signals:
    void optimizationCompleted(bool usedAiModel);

private:
    QWidget *buildLineageTab();
    QWidget *buildPlanDiffTab();

    void runLineageAnalysis();
    void clearLineage();
    void loadPlanJsonFile(bool isBefore);
    void runPlanDiff();
    void updateDiffBadges(const quesail::PlanDiffResult &diff);
    void ensurePlanService();
    void updateOptimizationControls();
    void handleExplainOutcome(const quesail::QueryOutcome &outcome);
    void applyLocalOptimizationResults(const QString &sourceSql,
                                       const QString &rewrittenSql,
                                       const QStringList &indexAdvices,
                                       const QStringList &rationales);
    void applyAiOptimizationAnswer(const QString &answer);
    QString buildOfflineOptimizedPlanJson(const QString &beforeJson, const QStringList &indexAdvices) const;

    QTabWidget *tabs_ = nullptr;

    // Tab 1: Column Lineage
    quesail::ui::Select *dialectSelect_ = nullptr;
    quesail::ui::Button *analyzeBtn_ = nullptr;
    quesail::ui::Button *fitGraphBtn_ = nullptr;
    quesail::ui::Button *sampleSqlBtn_ = nullptr;
    quesail::ui::Button *clearLineageBtn_ = nullptr;
    QLabel *lineageSummaryLabel_ = nullptr;
    QLabel *lineageWarningLabel_ = nullptr;
    QPlainTextEdit *sqlInput_ = nullptr;
    LineageGraphCanvas *graphCanvas_ = nullptr;
    QTableView *edgeTable_ = nullptr;
    LineageEdgeTableModel *edgeModel_ = nullptr;

    // Tab 2: Explain Plan Diff & AI Optimize Closed Loop
    std::optional<quesail::ConnectionProfile> targetProfile_;
    QString sourceLabel_;
    quesail::QueryService *planService_ = nullptr;
    quesail::AiCompletion *aiCompletion_ = nullptr;
    std::shared_ptr<std::atomic_bool> localOptCancel_;
    enum class PendingExplainRole { None, Before, After };
    PendingExplainRole pendingExplain_ = PendingExplainRole::None;
    bool aiRunning_ = false;
    bool localOptRunning_ = false;

    QLabel *targetConnLabel_ = nullptr;
    QLabel *loopStatusLabel_ = nullptr;
    quesail::ui::Button *fetchBeforeBtn_ = nullptr;
    quesail::ui::Button *aiOptimizeBtn_ = nullptr;
    quesail::ui::Button *compareOptimizedBtn_ = nullptr;
    QPlainTextEdit *planSourceSqlEdit_ = nullptr;
    QPlainTextEdit *optimizedSqlEdit_ = nullptr;
    QPlainTextEdit *indexAdviceEdit_ = nullptr;

    quesail::ui::Button *comparePlanBtn_ = nullptr;
    quesail::ui::Button *samplePlanBtn_ = nullptr;
    quesail::ui::Button *loadBeforeBtn_ = nullptr;
    quesail::ui::Button *loadAfterBtn_ = nullptr;
    QLabel *improvedBadge_ = nullptr;
    QLabel *regressedBadge_ = nullptr;
    QLabel *addedBadge_ = nullptr;
    QLabel *removedBadge_ = nullptr;
    QLabel *diffSummaryLabel_ = nullptr;
    QPlainTextEdit *beforeJsonEdit_ = nullptr;
    QPlainTextEdit *afterJsonEdit_ = nullptr;
    QTableView *diffTable_ = nullptr;
    PlanDiffTableModel *diffModel_ = nullptr;
};
