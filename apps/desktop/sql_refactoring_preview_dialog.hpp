#pragma once

#include "components.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include <QString>

class QEvent;
class QLabel;
class QPlainTextEdit;
class QTreeWidgetItem;

class SqlRefactoringPreviewDialog final : public quesail::ui::Dialog {
  Q_OBJECT
public:
  explicit SqlRefactoringPreviewDialog(
      const quesail::sql::compiler::RefactoringPlan &plan,
      QWidget *parent = nullptr);

  const quesail::sql::compiler::RefactoringPlan &plan() const noexcept { return plan_; }

protected:
  void changeEvent(QEvent *event) override;

private:
  void populate();
  void applyTheme();
  void updatePreviewForSelection(QTreeWidgetItem *item);
  QString combinedMigrationScript() const;

  quesail::sql::compiler::RefactoringPlan plan_;
  QLabel *summaryLabel_ = nullptr;
  quesail::ui::ObjectTree *tree_ = nullptr;
  QPlainTextEdit *previewEdit_ = nullptr;
  quesail::ui::PushButton *applyButton_ = nullptr;
  quesail::ui::PushButton *copyDdlButton_ = nullptr;
};
