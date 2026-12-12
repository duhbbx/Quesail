#pragma once

#include "quesail/column_lineage.hpp"
#include "workspace_pane.hpp"

class QLabel;
class QPlainTextEdit;
class QTabWidget;
class QTableView;

namespace quesail::ui {
class Button;
class Select;
}

class LineageGraphCanvas;
class LineageEdgeTableModel;
class PlanDiffTableModel;

/// Workspace pane providing column-level SQL data lineage visualization and explain-plan diff comparison.
class LineagePlanPane final : public WorkspacePane {
    Q_OBJECT
public:
    explicit LineagePlanPane(QWidget *parent = nullptr);
    ~LineagePlanPane() override = default;

    QJsonObject sessionState() const override;

private:
    QWidget *buildLineageTab();
    QWidget *buildPlanDiffTab();

    void runLineageAnalysis();
    void clearLineage();
    void loadPlanJsonFile(bool isBefore);
    void runPlanDiff();
    void updateDiffBadges(const quesail::PlanDiffResult &diff);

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

    // Tab 2: Explain Plan Diff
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
