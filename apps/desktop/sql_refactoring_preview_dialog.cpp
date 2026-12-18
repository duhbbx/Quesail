#include "sql_refactoring_preview_dialog.hpp"

#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "sql_i18n_adapter.hpp"
#include <QClipboard>
#include <QColor>
#include <QEvent>
#include <QFontDatabase>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QStringList>
#include <QTreeWidgetItem>
#include <QVBoxLayout>
#include <algorithm>

namespace {

constexpr int kItemKindRole = Qt::UserRole + 1;
constexpr int kItemIndexRole = Qt::UserRole + 2;

enum PreviewItemKind {
  PreviewFileEdit = 1,
  PreviewDdl = 2,
  PreviewConflict = 3
};

QString buildUnifiedDiffText(const QString &beforeText, const QString &afterText) {
  const QStringList oldLines = beforeText.split(QLatin1Char('\n'));
  const QStringList newLines = afterText.split(QLatin1Char('\n'));
  QStringList out;
  out << quesail::trText(QStringLiteral("--- 重构前"));
  out << quesail::trText(QStringLiteral("+++ 重构后"));
  const int maxLines = static_cast<int>(std::max(oldLines.size(), newLines.size()));
  for (int i = 0; i < maxLines; ++i) {
    const bool hasOld = i < oldLines.size();
    const bool hasNew = i < newLines.size();
    if (hasOld && hasNew && oldLines.at(i) == newLines.at(i)) {
      out << QStringLiteral("  ") + oldLines.at(i);
    } else {
      if (hasOld)
        out << QStringLiteral("- ") + oldLines.at(i);
      if (hasNew)
        out << QStringLiteral("+ ") + newLines.at(i);
    }
  }
  return out.join(QLatin1Char('\n'));
}

QString localizeRefactorConflict(const quesail::sql::compiler::RefactoringConflict &conflict) {
  const QString code = QString::fromStdString(conflict.code);
  const QString fallback = QString::fromStdString(conflict.message);
  if (code == QLatin1String("refactor.cte_name_collision"))
    return quesail::trText(QStringLiteral("WITH 子句中已存在同名 CTE"));
  if (code == QLatin1String("refactor.recursive_cte"))
    return quesail::trText(QStringLiteral("不能内联自引用的递归 CTE"));
  if (code == QLatin1String("refactor.cte_multiple_uses"))
    return quesail::trText(QStringLiteral("该 CTE 被多处引用，内联后将复制子查询语句"));
  if (code == QLatin1String("refactor.cte_unused"))
    return quesail::trText(QStringLiteral("该 CTE 未被引用，内联时将直接移除"));
  if (code == QLatin1String("refactor.ambiguous_column"))
    return quesail::trText(QStringLiteral("存在多个连接表共有同名列，无法唯一限定别名"));
  if (code == QLatin1String("refactor.cross_join_no_predicate"))
    return quesail::trText(QStringLiteral("WHERE 中未找到可转换为 ON 的等值连接条件"));
  if (code == QLatin1String("refactor.not_in_null_semantics"))
    return quesail::trText(QStringLiteral("NOT IN 遇到子查询返回 NULL 时行为与 NOT EXISTS 不同，请确认语义"));
  if (code == QLatin1String("refactor.empty_new_name"))
    return quesail::trText(QStringLiteral("新标识符名称不能为空"));
  if (code == QLatin1String("refactor.name_collision"))
    return quesail::trText(QStringLiteral("新名称与当前作用域内已有符号冲突"));
  if (code == QLatin1String("refactor.select_star_impact"))
    return quesail::trText(QStringLiteral("查询包含通配符 *，请确认下游投影列名兼容性"));
  return fallback;
}

} // namespace

SqlRefactoringPreviewDialog::SqlRefactoringPreviewDialog(
    const quesail::sql::compiler::RefactoringPlan &plan,
    QWidget *parent)
    : quesail::ui::Dialog(parent), plan_(plan) {
  setObjectName(QStringLiteral("sqlRefactoringPreviewDialog"));
  setMinimumSize(760, 480);
  const QString localizedTitle = quesail::desktop::localizeSqlQuickFixTitle(
      QString::fromStdString(plan_.id), QString::fromStdString(plan_.title));
  setWindowTitle(quesail::trText(QStringLiteral("重构影响预览 - %1")).arg(localizedTitle));

  auto *root = new QVBoxLayout(this);
  root->setContentsMargins(16, 14, 16, 14);
  root->setSpacing(10);

  summaryLabel_ = new QLabel(this);
  summaryLabel_->setObjectName(QStringLiteral("refactoringSummaryLabel"));
  summaryLabel_->setWordWrap(true);
  root->addWidget(summaryLabel_);

  auto *splitter = new QSplitter(Qt::Horizontal, this);
  splitter->setChildrenCollapsible(false);

  tree_ = new quesail::ui::ObjectTree(splitter);
  tree_->setObjectName(QStringLiteral("refactoringTargetsTree"));
  tree_->setRootIsDecorated(false);
  tree_->setAlternatingRowColors(true);
  tree_->setSelectionMode(QAbstractItemView::SingleSelection);
  tree_->setHeaderLabels({quesail::trText(QStringLiteral("影响项")),
                          quesail::trText(QStringLiteral("状态 / 详情"))});
  if (auto *hdr = tree_->header()) {
    hdr->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    hdr->setSectionResizeMode(1, QHeaderView::Stretch);
  }
  splitter->addWidget(tree_);

  previewEdit_ = new QPlainTextEdit(splitter);
  previewEdit_->setObjectName(QStringLiteral("refactoringDiffPreviewEdit"));
  previewEdit_->setReadOnly(true);
  previewEdit_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
  previewEdit_->setProperty("i18nSkip", true);
  splitter->addWidget(previewEdit_);
  splitter->setStretchFactor(0, 2);
  splitter->setStretchFactor(1, 3);
  root->addWidget(splitter, 1);

  auto *buttons = new QHBoxLayout;
  buttons->setSpacing(8);
  buttons->addStretch(1);

  if (!plan_.ddlStatements.empty()) {
    copyDdlButton_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("复制迁移 DDL")), this);
    copyDdlButton_->setObjectName(QStringLiteral("refactoringCopyDdlButton"));
    buttons->addWidget(copyDdlButton_);
    connect(copyDdlButton_, &QPushButton::clicked, this, [this] {
      QStringList allDdl;
      for (const auto &stmt : plan_.ddlStatements)
        allDdl << QString::fromStdString(stmt);
      if (auto *cb = QGuiApplication::clipboard())
        cb->setText(allDdl.join(QStringLiteral("\n\n")));
    });
  }

  auto *cancelButton = new quesail::ui::PushButton(
      quesail::trText(QStringLiteral("取消")), this);
  cancelButton->setObjectName(QStringLiteral("refactoringCancelButton"));
  buttons->addWidget(cancelButton);
  connect(cancelButton, &QPushButton::clicked, this, &QDialog::reject);

  applyButton_ = new quesail::ui::PushButton(
      quesail::trText(QStringLiteral("应用重构")), this);
  applyButton_->setObjectName(QStringLiteral("refactoringApplyButton"));
  applyButton_->setProperty("primary", true);
  applyButton_->setEnabled(plan_.applicable && plan_.safeToApply && !plan_.fileEdits.empty());
  buttons->addWidget(applyButton_);
  connect(applyButton_, &QPushButton::clicked, this, &QDialog::accept);

  root->addLayout(buttons);

  connect(tree_, &QTreeWidget::currentItemChanged, this,
          [this](QTreeWidgetItem *current, QTreeWidgetItem *) {
            updatePreviewForSelection(current);
          });

  populate();
  applyTheme();
}

void SqlRefactoringPreviewDialog::changeEvent(QEvent *event) {
  quesail::ui::Dialog::changeEvent(event);
  if (event && (event->type() == QEvent::PaletteChange || event->type() == QEvent::StyleChange))
    applyTheme();
}

void SqlRefactoringPreviewDialog::applyTheme() {
  const auto &theme = quesail::activeThemeSpec();
  if (previewEdit_) {
    QPalette pal = previewEdit_->palette();
    pal.setColor(QPalette::Base, QColor(theme.editor.background));
    pal.setColor(QPalette::Text, QColor(theme.editor.foreground));
    previewEdit_->setPalette(pal);
  }
  if (summaryLabel_) {
    QPalette pal = summaryLabel_->palette();
    pal.setColor(QPalette::WindowText,
                 QColor(plan_.safeToApply ? theme.colors.textPrimary : theme.colors.warning));
    summaryLabel_->setPalette(pal);
  }
}

void SqlRefactoringPreviewDialog::populate() {
  int blockingCount = 0;
  int warningCount = 0;
  for (const auto &c : plan_.conflicts) {
    if (c.severity == quesail::sql::compiler::RefactoringConflictSeverity::Blocking)
      ++blockingCount;
    else
      ++warningCount;
  }
  const int editFiles = int(plan_.fileEdits.size());
  summaryLabel_->setText(
      quesail::trText(QStringLiteral("涉及文件：%1，迁移 DDL：%2，阻塞冲突：%3，注意事项：%4"))
          .arg(editFiles)
          .arg(int(plan_.ddlStatements.size()))
          .arg(blockingCount)
          .arg(warningCount));

  QTreeWidgetItem *firstSelectable = nullptr;
  for (int i = 0; i < int(plan_.fileEdits.size()); ++i) {
    const auto &fe = plan_.fileEdits[std::size_t(i)];
    auto *item = new QTreeWidgetItem(tree_);
    item->setText(0, QString::fromStdString(fe.uri));
    item->setText(1, quesail::trText(QStringLiteral("%1 处编辑")).arg(int(fe.edits.size())));
    item->setData(0, kItemKindRole, PreviewFileEdit);
    item->setData(0, kItemIndexRole, i);
    if (!firstSelectable)
      firstSelectable = item;
  }
  for (int i = 0; i < int(plan_.ddlStatements.size()); ++i) {
    auto *item = new QTreeWidgetItem(tree_);
    item->setText(0, quesail::trText(QStringLiteral("迁移 DDL #%1")).arg(i + 1));
    item->setText(1, quesail::trText(QStringLiteral("库对象变更语句")));
    item->setData(0, kItemKindRole, PreviewDdl);
    item->setData(0, kItemIndexRole, i);
    if (!firstSelectable)
      firstSelectable = item;
  }
  for (int i = 0; i < int(plan_.conflicts.size()); ++i) {
    const auto &c = plan_.conflicts[std::size_t(i)];
    auto *item = new QTreeWidgetItem(tree_);
    const bool blocking =
        c.severity == quesail::sql::compiler::RefactoringConflictSeverity::Blocking;
    item->setText(0, blocking ? quesail::trText(QStringLiteral("阻塞冲突"))
                              : quesail::trText(QStringLiteral("提示警告")));
    item->setText(1, localizeRefactorConflict(c));
    item->setData(0, kItemKindRole, PreviewConflict);
    item->setData(0, kItemIndexRole, i);
    if (!firstSelectable)
      firstSelectable = item;
  }
  if (firstSelectable)
    tree_->setCurrentItem(firstSelectable);
}

void SqlRefactoringPreviewDialog::updatePreviewForSelection(QTreeWidgetItem *item) {
  if (!item || !previewEdit_) return;
  const int kind = item->data(0, kItemKindRole).toInt();
  const int index = item->data(0, kItemIndexRole).toInt();
  if (kind == PreviewFileEdit && index >= 0 && index < int(plan_.fileEdits.size())) {
    const auto &fe = plan_.fileEdits[std::size_t(index)];
    if (!fe.previewBefore.empty() || !fe.previewAfter.empty()) {
      previewEdit_->setPlainText(buildUnifiedDiffText(
          QString::fromStdString(fe.previewBefore),
          QString::fromStdString(fe.previewAfter)));
    } else {
      previewEdit_->setPlainText(
          quesail::trText(QStringLiteral("文件 %1 包含 %2 处重命名替换"))
              .arg(QString::fromStdString(fe.uri))
              .arg(int(fe.edits.size())));
    }
    return;
  }
  if (kind == PreviewDdl && index >= 0 && index < int(plan_.ddlStatements.size())) {
    previewEdit_->setPlainText(QString::fromStdString(plan_.ddlStatements[std::size_t(index)]));
    return;
  }
  if (kind == PreviewConflict && index >= 0 && index < int(plan_.conflicts.size())) {
    const auto &c = plan_.conflicts[std::size_t(index)];
    previewEdit_->setPlainText(localizeRefactorConflict(c) + QStringLiteral("\n\n") +
                               QString::fromStdString(c.message));
  }
}
