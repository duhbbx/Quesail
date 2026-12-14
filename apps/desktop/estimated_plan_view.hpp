#pragma once
#include "quesail/estimated_plan.hpp"
#include "export_paths.hpp"
#include <QColor>
#include <QWidget>
class QTreeView;
namespace quesail::ui { class ObjectGrid; }
class QStandardItemModel;
class QPlainTextEdit;
class SqlReadOnlyView;
class QLabel;
class QToolButton;
class QLineEdit;
class QSortFilterProxyModel;
class QStackedWidget;
class QSplitter;
class FlatPlanModel;
class EstimatedPlanView final : public QWidget {
public:
  enum class PlanNodeSeverity { Neutral, Good, Warning, Danger };
  explicit EstimatedPlanView(QWidget *parent = nullptr);
  void setPlan(const quesail::EstimatedPlan &);
  void setExportContext(quesail::ui::ExportContext context) { exportContext_ = std::move(context); }
  static QByteArray renderPlanPng(const quesail::EstimatedPlan &plan);
  static PlanNodeSeverity classifyPlanNode(const quesail::EstimatedPlanNode &node, double maxCost = 0.0);
  static QColor severityForeground(PlanNodeSeverity severity, bool dark);
  static QColor severityBackground(PlanNodeSeverity severity, bool dark);
protected:
  void changeEvent(QEvent *event) override;
private:
  quesail::EstimatedPlan plan_;
  quesail::ui::ExportContext exportContext_;
  QTreeView *tree_;
  quesail::ui::ObjectGrid *table_;
  QStandardItemModel *model_;
  FlatPlanModel *flat_;
  QSortFilterProxyModel *proxy_,*flatProxy_;
  QStackedWidget *pages_;
  QSplitter *split_;
  QLineEdit *search_;
  QPlainTextEdit *details_,*rawDocument_;
  SqlReadOnlyView *request_;
  QLabel *status_,*source_;
  QToolButton *copy_,*save_,*raw_,*expand_,*collapse_,*detailsToggle_;
  int selected_=-1;
  void showNode(int);
};
