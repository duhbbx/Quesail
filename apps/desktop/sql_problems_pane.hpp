#pragma once

#include "editor_diagnostics.hpp"
#include <QVector>
#include <QWidget>

class QLabel;
class QTextDocument;
class QTreeWidget;
class QTreeWidgetItem;

namespace quesail::ui {
class PushButton;
class Select;
} // namespace quesail::ui

class SqlProblemsPane final : public QWidget {
  Q_OBJECT
public:
  explicit SqlProblemsPane(QWidget *parent = nullptr);

  void setDiagnostics(const QVector<SqlEditorDiagnostic> &diagnostics,
                      const QTextDocument *doc,
                      bool readOnly = false);
  int totalCount() const { return diagnostics_.size(); }
  int errorCount() const { return errorCount_; }
  int warningCount() const { return warningCount_; }
  int infoCount() const { return infoCount_; }
  void copySelectedDiagnostics() const;
  void refreshTheme();

signals:
  void navigateRequested(int begin, int end, bool focusEditor = true);
  void fixAllRequested();
  void applyQuickFixRequested(const SqlQuickFix &fix);

protected:
  void changeEvent(QEvent *event) override;
  bool eventFilter(QObject *watched, QEvent *event) override;

private:
  void rebuildTree();
  void navigateToItem(QTreeWidgetItem *item, bool focusEditor = true);
  QString formatDiagnosticLine(int idx) const;
  void copyDiagnosticIndices(const QVector<int> &indices) const;
  void copyAllVisibleDiagnostics() const;
  QString severityKey(const SqlEditorDiagnostic &d) const;
  QString severityLabel(const SqlEditorDiagnostic &d) const;
  QColor severityColor(const QString &key) const;

  quesail::ui::Select *severityFilter_ = nullptr;
  QLabel *summaryLabel_ = nullptr;
  quesail::ui::PushButton *copyAllButton_ = nullptr;
  quesail::ui::PushButton *fixSelectedButton_ = nullptr;
  quesail::ui::PushButton *fixAllButton_ = nullptr;
  QTreeWidget *tree_ = nullptr;

  QVector<SqlEditorDiagnostic> diagnostics_;
  QVector<QString> locations_;
  bool readOnly_ = false;
  int errorCount_ = 0;
  int warningCount_ = 0;
  int infoCount_ = 0;
  int fixableCount_ = 0;
};
