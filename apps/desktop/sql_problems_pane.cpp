#include "sql_problems_pane.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include <QApplication>
#include <QClipboard>
#include <QEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QPalette>
#include <QRegularExpression>
#include <QShortcut>
#include <QTextBlock>
#include <QTextDocument>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

SqlProblemsPane::SqlProblemsPane(QWidget *parent) : QWidget(parent) {
  setObjectName("queryProblemsPane");
  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(0, 0, 0, 0);
  layout->setSpacing(0);

  auto *toolbar = new QWidget(this);
  auto *barLayout = new QHBoxLayout(toolbar);
  barLayout->setContentsMargins(8, 4, 8, 4);
  barLayout->setSpacing(8);

  severityFilter_ = new quesail::ui::Select(toolbar);
  severityFilter_->setObjectName("problemsSeverityFilter");
  severityFilter_->addItem(quesail::trText(QStringLiteral("全部问题")), QStringLiteral("all"));
  severityFilter_->addItem(quesail::trText(QStringLiteral("错误")), QStringLiteral("error"));
  severityFilter_->addItem(quesail::trText(QStringLiteral("警告")), QStringLiteral("warning"));
  severityFilter_->addItem(quesail::trText(QStringLiteral("建议/信息")), QStringLiteral("info"));
  barLayout->addWidget(severityFilter_);

  summaryLabel_ = new QLabel(quesail::trText(QStringLiteral("未发现问题")), toolbar);
  summaryLabel_->setObjectName("problemsSummaryLabel");
  barLayout->addWidget(summaryLabel_, 1);

  copyAllButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("复制全部")), toolbar);
  copyAllButton_->setObjectName("problemsCopyAllBtn");
  copyAllButton_->setEnabled(false);
  barLayout->addWidget(copyAllButton_);

  fixSelectedButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("修复选中项")), toolbar);
  fixSelectedButton_->setObjectName("problemsFixSelectedBtn");
  fixSelectedButton_->setEnabled(false);
  barLayout->addWidget(fixSelectedButton_);

  fixAllButton_ = new quesail::ui::PushButton(quesail::trText(QStringLiteral("全部修复")), toolbar);
  fixAllButton_->setObjectName("problemsFixAllBtn");
  fixAllButton_->setEnabled(false);
  barLayout->addWidget(fixAllButton_);

  layout->addWidget(toolbar);

  tree_ = new QTreeWidget(this);
  tree_->setObjectName("problemsTree");
  tree_->setRootIsDecorated(false);
  tree_->setUniformRowHeights(true);
  tree_->setAlternatingRowColors(true);
  tree_->setAllColumnsShowFocus(true);
  tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
  tree_->setContextMenuPolicy(Qt::CustomContextMenu);
  tree_->setHeaderLabels({
      quesail::trText(QStringLiteral("级别")),
      quesail::trText(QStringLiteral("位置")),
      quesail::trText(QStringLiteral("规则")),
      quesail::trText(QStringLiteral("说明")),
      quesail::trText(QStringLiteral("快速修复")),
  });
  if (auto *header = tree_->header()) {
    header->setStretchLastSection(false);
    header->setSectionResizeMode(3, QHeaderView::Stretch);
    header->resizeSection(0, 72);
    header->resizeSection(1, 68);
    header->resizeSection(2, 165);
    header->resizeSection(4, 175);
  }
  layout->addWidget(tree_, 1);

  auto updateSelectedFixState = [this] {
    if (!fixSelectedButton_)
      return;
    QTreeWidgetItem *item = tree_ ? tree_->currentItem() : nullptr;
    const int idx = item ? item->data(0, Qt::UserRole).toInt() : -1;
    const bool canFix = !readOnly_ && idx >= 0 && idx < diagnostics_.size() &&
                        !diagnostics_.at(idx).quickFixes.isEmpty();
    fixSelectedButton_->setEnabled(canFix);
  };

  connect(severityFilter_, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
          [this, updateSelectedFixState](int) {
            rebuildTree();
            updateSelectedFixState();
          });
  connect(tree_, &QTreeWidget::currentItemChanged, this,
          [updateSelectedFixState](QTreeWidgetItem *, QTreeWidgetItem *) { updateSelectedFixState(); });
  connect(fixSelectedButton_, &QPushButton::clicked, this, [this] {
    if (readOnly_ || !tree_)
      return;
    QTreeWidgetItem *item = tree_->currentItem();
    if (!item)
      return;
    const int idx = item->data(0, Qt::UserRole).toInt();
    if (idx < 0 || idx >= diagnostics_.size())
      return;
    const auto &fixes = diagnostics_.at(idx).quickFixes;
    if (fixes.isEmpty())
      return;
    if (fixes.size() == 1) {
      emit applyQuickFixRequested(fixes.first());
      return;
    }
    quesail::ui::ContextMenu menu(this);
    for (const auto &fix : fixes) {
      auto *act = quesail::ui::addIconAction(
          menu, quesail::ui::QuickActionIcon::Edit, fix.title, this,
          [this, fix] { emit applyQuickFixRequested(fix); });
      act->setProperty("i18nSkip", true);
    }
    menu.exec(fixSelectedButton_->mapToGlobal(QPoint(0, fixSelectedButton_->height())));
  });
  connect(copyAllButton_, &QPushButton::clicked, this, [this] { copyAllVisibleDiagnostics(); });
  connect(fixAllButton_, &QPushButton::clicked, this, &SqlProblemsPane::fixAllRequested);
  connect(tree_, &QTreeWidget::itemClicked, this,
          [this](QTreeWidgetItem *item, int) {
            if ((QApplication::keyboardModifiers() &
                 (Qt::ShiftModifier | Qt::ControlModifier | Qt::MetaModifier)) ||
                tree_->selectedItems().size() > 1)
              return;
            navigateToItem(item, false);
          });
  connect(tree_, &QTreeWidget::itemActivated, this,
          [this](QTreeWidgetItem *item, int) { navigateToItem(item, true); });
  tree_->installEventFilter(this);
  auto *copyShortcut = new QShortcut(QKeySequence::Copy, tree_, nullptr, nullptr, Qt::WidgetWithChildrenShortcut);
  connect(copyShortcut, &QShortcut::activated, this, [this] { copySelectedDiagnostics(); });
  connect(tree_, &QWidget::customContextMenuRequested, this, [this](const QPoint &pos) {
    QTreeWidgetItem *item = tree_->itemAt(pos);
    const int visibleCount = tree_->topLevelItemCount();
    if (!item && visibleCount == 0)
      return;
    quesail::ui::ContextMenu menu(this);
    if (item) {
      const int idx = item->data(0, Qt::UserRole).toInt();
      if (idx >= 0 && idx < diagnostics_.size()) {
        const auto &diag = diagnostics_.at(idx);
        auto *jumpAct = quesail::ui::addIconAction(
            menu, quesail::ui::QuickActionIcon::Locate, "跳转到位置", this,
            [this, diag] { emit navigateRequested(diag.begin, diag.end); });
        jumpAct->setObjectName("problemJumpToLocation");
        if (tree_->selectedItems().size() > 1) {
          auto *copyAct = quesail::ui::addIconAction(
              menu, quesail::ui::QuickActionIcon::Copy, "复制选中问题", this,
              [this] { copySelectedDiagnostics(); });
          copyAct->setObjectName("problemCopyDiagnostic");
        } else {
          auto *copyAct = quesail::ui::addIconAction(
              menu, quesail::ui::QuickActionIcon::Copy, "复制诊断信息", this,
              [this, idx] { copyDiagnosticIndices({idx}); });
          copyAct->setObjectName("problemCopyDiagnostic");
        }
        if (visibleCount > 0) {
          auto *copyAllAct = quesail::ui::addIconAction(
              menu, quesail::ui::QuickActionIcon::Copy, "复制全部问题", this,
              [this] { copyAllVisibleDiagnostics(); });
          copyAllAct->setObjectName("problemCopyAll");
        }
        if (!readOnly_ && !diag.quickFixes.isEmpty()) {
          menu.addSeparator();
          for (const auto &fix : diag.quickFixes) {
            auto *act = quesail::ui::addIconAction(
                menu, quesail::ui::QuickActionIcon::Edit, fix.title, this,
                [this, fix] { emit applyQuickFixRequested(fix); });
            act->setProperty("i18nSkip", true);
          }
        }
      }
    } else {
      auto *copyAllAct = quesail::ui::addIconAction(
          menu, quesail::ui::QuickActionIcon::Copy, "复制全部问题", this,
          [this] { copyAllVisibleDiagnostics(); });
      copyAllAct->setObjectName("problemCopyAll");
    }
    if (!readOnly_ && fixableCount_ > 0) {
      menu.addSeparator();
      auto *fixAllAct = quesail::ui::addIconAction(
          menu, quesail::ui::QuickActionIcon::Repair, "全部修复", this,
          [this] { emit fixAllRequested(); });
      fixAllAct->setObjectName("problemFixAll");
    }
    menu.exec(tree_->viewport()->mapToGlobal(pos));
  });

  refreshTheme();
}

void SqlProblemsPane::changeEvent(QEvent *event) {
  QWidget::changeEvent(event);
  if (event && event->type() == QEvent::PaletteChange)
    refreshTheme();
}

bool SqlProblemsPane::eventFilter(QObject *watched, QEvent *event) {
  if (watched == tree_) {
    if (event->type() == QEvent::ShortcutOverride || event->type() == QEvent::KeyPress) {
      auto *key = static_cast<QKeyEvent *>(event);
      if (key->matches(QKeySequence::Copy)) {
        if (event->type() == QEvent::ShortcutOverride)
          event->accept();
        else
          copySelectedDiagnostics();
        return true;
      }
    }
  }
  return QWidget::eventFilter(watched, event);
}

QString SqlProblemsPane::severityKey(const SqlEditorDiagnostic &d) const {
  using Sev = quesail::sql::compiler::DiagnosticSeverity;
  if (d.safety)
    return QStringLiteral("warning");
  if (d.error || d.metadata || d.severity == Sev::Error)
    return QStringLiteral("error");
  if (d.warning || d.severity == Sev::Warning)
    return QStringLiteral("warning");
  return QStringLiteral("info");
}

QString SqlProblemsPane::severityLabel(const SqlEditorDiagnostic &d) const {
  const QString key = severityKey(d);
  if (key == QLatin1String("error"))
    return quesail::trText(QStringLiteral("错误"));
  if (key == QLatin1String("warning"))
    return quesail::trText(QStringLiteral("警告"));
  return quesail::trText(QStringLiteral("建议"));
}

QColor SqlProblemsPane::severityColor(const QString &key) const {
  const auto &c = quesail::activeThemeSpec().colors;
  if (key == QLatin1String("error"))
    return QColor(c.danger);
  if (key == QLatin1String("warning"))
    return QColor(c.warning);
  return QColor(c.accent);
}

void SqlProblemsPane::setDiagnostics(const QVector<SqlEditorDiagnostic> &diagnostics,
                                     const QTextDocument *doc,
                                     bool readOnly) {
  diagnostics_ = diagnostics;
  readOnly_ = readOnly;
  locations_.clear();
  locations_.reserve(diagnostics_.size());
  errorCount_ = 0;
  warningCount_ = 0;
  infoCount_ = 0;
  fixableCount_ = 0;

  for (const auto &d : diagnostics_) {
    const QString key = severityKey(d);
    if (key == QLatin1String("error"))
      ++errorCount_;
    else if (key == QLatin1String("warning"))
      ++warningCount_;
    else
      ++infoCount_;

    if (!d.quickFixes.isEmpty())
      ++fixableCount_;

    QString loc = QStringLiteral("1:1");
    if (doc) {
      const int maxPos = qMax(0, doc->characterCount() - 1);
      const QTextBlock block = doc->findBlock(qBound(0, d.begin, maxPos));
      if (block.isValid()) {
        const int line = block.blockNumber() + 1;
        const int col = qMax(1, d.begin - block.position() + 1);
        loc = QStringLiteral("%1:%2").arg(line).arg(col);
      }
    }
    locations_.push_back(loc);
  }

  if (diagnostics_.isEmpty()) {
    summaryLabel_->setText(quesail::trText(QStringLiteral("未发现问题")));
  } else {
    summaryLabel_->setText(
        quesail::trText(QStringLiteral("%1 处错误 · %2 处警告 · %3 处建议"))
            .arg(errorCount_)
            .arg(warningCount_)
            .arg(infoCount_));
  }
  fixAllButton_->setEnabled(!readOnly_ && fixableCount_ > 0);
  if (fixSelectedButton_)
    fixSelectedButton_->setEnabled(false);
  rebuildTree();
}

void SqlProblemsPane::rebuildTree() {
  tree_->clear();
  const QString filterKey = severityFilter_->currentData().toString();
  const auto &colors = quesail::activeThemeSpec().colors;
  for (int i = 0; i < diagnostics_.size(); ++i) {
    const auto &d = diagnostics_.at(i);
    const QString key = severityKey(d);
    if (filterKey != QLatin1String("all") && key != filterKey)
      continue;

    QString rule = d.ruleId;
    if (rule.isEmpty()) {
      if (d.metadata)
        rule = quesail::trText(QStringLiteral("元数据"));
      else if (d.safety)
        rule = quesail::trText(QStringLiteral("安全检查"));
      else
        rule = quesail::trText(QStringLiteral("语法"));
    }

    QString summary = d.message;
    summary.replace(QRegularExpression(QStringLiteral("\\s+")), QStringLiteral(" "));
    summary = summary.trimmed();

    QString fixLabel = QStringLiteral("—");
    if (!d.quickFixes.isEmpty()) {
      fixLabel = d.quickFixes.size() == 1
                     ? d.quickFixes.first().title
                     : quesail::trText(QStringLiteral("%1 项可修复")).arg(d.quickFixes.size());
    }

    auto *item = new QTreeWidgetItem(tree_);
    item->setText(0, severityLabel(d));
    item->setText(1, locations_.value(i, QStringLiteral("1:1")));
    item->setText(2, rule);
    item->setText(3, summary);
    item->setToolTip(3, d.message);
    item->setText(4, fixLabel);
    item->setToolTip(4, d.quickFixes.isEmpty() ? QString{} : d.quickFixes.first().title);
    item->setData(0, Qt::UserRole, i);
    item->setData(0, Qt::UserRole + 1, key);
    item->setForeground(0, severityColor(key));
    item->setForeground(4, QColor(!d.quickFixes.isEmpty() ? colors.accentText : colors.textMuted));
  }
  if (copyAllButton_)
    copyAllButton_->setEnabled(tree_->topLevelItemCount() > 0);
}

QString SqlProblemsPane::formatDiagnosticLine(int idx) const {
  if (idx < 0 || idx >= diagnostics_.size())
    return {};
  const auto &d = diagnostics_.at(idx);
  const QString loc = locations_.value(idx, QStringLiteral("1:1"));
  const QString rule = d.ruleId.isEmpty() ? QString() : QStringLiteral(" [%1]").arg(d.ruleId);
  return QStringLiteral("[%1] %2%3 %4").arg(severityLabel(d), loc, rule, d.message);
}

void SqlProblemsPane::copyDiagnosticIndices(const QVector<int> &indices) const {
  QStringList lines;
  lines.reserve(indices.size());
  for (int idx : indices) {
    const QString line = formatDiagnosticLine(idx);
    if (!line.isEmpty())
      lines.push_back(line);
  }
  if (!lines.isEmpty()) {
    if (auto *clipboard = QApplication::clipboard())
      clipboard->setText(lines.join(QLatin1Char('\n')));
  }
}

void SqlProblemsPane::copySelectedDiagnostics() const {
  if (!tree_)
    return;
  QVector<int> indices;
  for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
    QTreeWidgetItem *item = tree_->topLevelItem(i);
    if (item && item->isSelected())
      indices.push_back(item->data(0, Qt::UserRole).toInt());
  }
  if (indices.isEmpty()) {
    if (QTreeWidgetItem *cur = tree_->currentItem())
      indices.push_back(cur->data(0, Qt::UserRole).toInt());
  }
  copyDiagnosticIndices(indices);
}

void SqlProblemsPane::copyAllVisibleDiagnostics() const {
  if (!tree_)
    return;
  QVector<int> indices;
  indices.reserve(tree_->topLevelItemCount());
  for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
    if (QTreeWidgetItem *item = tree_->topLevelItem(i))
      indices.push_back(item->data(0, Qt::UserRole).toInt());
  }
  copyDiagnosticIndices(indices);
}

void SqlProblemsPane::navigateToItem(QTreeWidgetItem *item, bool focusEditor) {
  if (!item)
    return;
  const int idx = item->data(0, Qt::UserRole).toInt();
  if (idx < 0 || idx >= diagnostics_.size())
    return;
  const auto &d = diagnostics_.at(idx);
  emit navigateRequested(d.begin, d.end, focusEditor);
}

void SqlProblemsPane::refreshTheme() {
  const auto &c = quesail::activeThemeSpec().colors;
  QPalette pal = summaryLabel_->palette();
  pal.setColor(QPalette::WindowText, QColor(c.textMuted));
  summaryLabel_->setPalette(pal);
  for (int i = 0; i < tree_->topLevelItemCount(); ++i) {
    if (auto *item = tree_->topLevelItem(i)) {
      const QString key = item->data(0, Qt::UserRole + 1).toString();
      item->setForeground(0, severityColor(key));
    }
  }
}
