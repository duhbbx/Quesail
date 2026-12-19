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
#include <unordered_map>

namespace {

constexpr int kItemKindRole = Qt::UserRole + 1;
constexpr int kItemIndexRole = Qt::UserRole + 2;
constexpr int kItemSeverityRole = Qt::UserRole + 3; // 0=none, 1=safe, 2=warning, 3=blocking
constexpr int kItemSeverityColRole = Qt::UserRole + 4;

enum PreviewItemKind {
  PreviewFileEdit = 1,
  PreviewDdl = 2,
  PreviewConflict = 3,
  PreviewMigrationStep = 4,
  PreviewMigrationScript = 5,
  PreviewAffectedTarget = 6
};

using DocKind = quesail::sql::compiler::WorkspaceDocKind;
using MigSeverity = quesail::sql::compiler::MigrationConflictSeverity;

QString docKindGroupLabel(DocKind kind) {
  switch (kind) {
  case DocKind::ScriptFile:
    return quesail::trText(QStringLiteral("本地 SQL 脚本"));
  case DocKind::QueryTab:
    return quesail::trText(QStringLiteral("打开的查询标签"));
  case DocKind::DatabaseView:
    return quesail::trText(QStringLiteral("数据库视图"));
  case DocKind::DatabaseRoutine:
    return quesail::trText(QStringLiteral("存储过程与函数"));
  case DocKind::DatabaseTrigger:
    return quesail::trText(QStringLiteral("触发器"));
  }
  return quesail::trText(QStringLiteral("其他影响对象"));
}

QString migrationSeverityLabel(MigSeverity sev) {
  switch (sev) {
  case MigSeverity::Safe:
    return quesail::trText(QStringLiteral("安全"));
  case MigSeverity::Warning:
    return quesail::trText(QStringLiteral("警告"));
  case MigSeverity::Blocking:
    return quesail::trText(QStringLiteral("阻塞"));
  }
  return quesail::trText(QStringLiteral("安全"));
}

QString localizedObjectKindLabel(const std::string &kind) {
  if (kind == "table") return quesail::trText(QStringLiteral("表"));
  if (kind == "foreign_key") return quesail::trText(QStringLiteral("外键"));
  if (kind == "view" || kind == "materializedview") return quesail::trText(QStringLiteral("视图"));
  if (kind == "routine" || kind == "procedure") return quesail::trText(QStringLiteral("存储过程"));
  if (kind == "function") return quesail::trText(QStringLiteral("函数"));
  if (kind == "package") return quesail::trText(QStringLiteral("包"));
  if (kind == "trigger") return quesail::trText(QStringLiteral("触发器"));
  return QString::fromStdString(kind);
}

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
  if (code == QLatin1String("refactor.correlated_subquery"))
    return quesail::trText(QStringLiteral("子查询引用了外层表别名，无法直接提升为独立 CTE"));
  if (code == QLatin1String("refactor.unknown_table_columns"))
    return quesail::trText(QStringLiteral("缺少表列元数据，无法安全展开 SELECT *"));
  if (code == QLatin1String("refactor.duplicate_expanded_column"))
    return quesail::trText(QStringLiteral("展开后的列存在同名列，建议补充列别名"));
  if (code == QLatin1String("refactor.unknown_qualifier"))
    return quesail::trText(QStringLiteral("限定符在 FROM 子句中未找到匹配的表或别名"));
  if (code == QLatin1String("refactor.predicate_redundant_branch"))
    return quesail::trText(QStringLiteral("某个 OR 分支被公共条件覆盖，提取后将自动简化"));
  if (code == QLatin1String("refactor.nondeterministic_predicate"))
    return quesail::trText(QStringLiteral("公共条件包含非确定性函数，提取可能改变调用次数"));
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
  tree_->setRootIsDecorated(true);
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

  if (!plan_.ddlStatements.empty() || !plan_.orderedMigrationSteps.empty()) {
    copyDdlButton_ = new quesail::ui::PushButton(
        quesail::trText(QStringLiteral("复制迁移脚本")), this);
    copyDdlButton_->setObjectName(QStringLiteral("refactoringCopyDdlButton"));
    buttons->addWidget(copyDdlButton_);
    connect(copyDdlButton_, &QPushButton::clicked, this, [this] {
      if (auto *cb = QGuiApplication::clipboard())
        cb->setText(combinedMigrationScript());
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
  if (tree_) {
    auto refreshItem = [&](auto &&self, QTreeWidgetItem *it) -> void {
      const int sev = it->data(0, kItemSeverityRole).toInt();
      const int col = it->data(0, kItemSeverityColRole).toInt();
      if (sev == 1) it->setForeground(col, QColor(theme.colors.success));
      else if (sev == 2) it->setForeground(col, QColor(theme.colors.warning));
      else if (sev == 3) it->setForeground(col, QColor(theme.colors.danger));
      for (int i = 0; i < it->childCount(); ++i)
        self(self, it->child(i));
    };
    for (int i = 0; i < tree_->topLevelItemCount(); ++i)
      refreshItem(refreshItem, tree_->topLevelItem(i));
  }
}

QString SqlRefactoringPreviewDialog::combinedMigrationScript() const {
  if (!plan_.ddlStatements.empty()) {
    QStringList allDdl;
    for (const auto &stmt : plan_.ddlStatements)
      allDdl << QString::fromStdString(stmt);
    return allDdl.join(QStringLiteral("\n\n"));
  }
  QStringList steps;
  for (const auto &st : plan_.orderedMigrationSteps) {
    steps << QStringLiteral("-- Step %1 [%2] %3 (%4)\n%5")
                 .arg(int(st.order))
                 .arg(QString::fromStdString(st.objectKind),
                      QString::fromStdString(st.objectName),
                      migrationSeverityLabel(st.severity),
                      QString::fromStdString(st.statement));
  }
  return steps.join(QStringLiteral("\n\n"));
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
  const auto &sum = plan_.impactSummary;
  const std::size_t liveObjects = sum.viewCount + sum.routineCount + sum.triggerCount;
  if (liveObjects > 0 || sum.scriptFileCount > 0 || !plan_.orderedMigrationSteps.empty()) {
    summaryLabel_->setText(
        quesail::trText(QStringLiteral(
                            "脚本：%1，标签页：%2，视图：%3，过程/函数：%4，触发器：%5，迁移步骤：%6，阻塞：%7，警告：%8"))
            .arg(int(sum.scriptFileCount))
            .arg(int(sum.queryTabCount))
            .arg(int(sum.viewCount))
            .arg(int(sum.routineCount))
            .arg(int(sum.triggerCount))
            .arg(int(plan_.orderedMigrationSteps.size()))
            .arg(blockingCount)
            .arg(warningCount));
  } else {
    summaryLabel_->setText(
        quesail::trText(QStringLiteral("涉及文件：%1，迁移 DDL：%2，阻塞冲突：%3，注意事项：%4"))
            .arg(int(plan_.fileEdits.size()))
            .arg(int(plan_.ddlStatements.size()))
            .arg(blockingCount)
            .arg(warningCount));
  }

  const auto &theme = quesail::activeThemeSpec();
  std::unordered_map<std::string, int> fileEditIndexByUri;
  for (int i = 0; i < int(plan_.fileEdits.size()); ++i)
    fileEditIndexByUri[plan_.fileEdits[std::size_t(i)].uri] = i;

  QTreeWidgetItem *firstSelectable = nullptr;
  auto makeGroup = [&](const QString &label, int count) {
    auto *grp = new QTreeWidgetItem(tree_);
    grp->setText(0, label);
    grp->setText(1, quesail::trText(QStringLiteral("%1 项")).arg(count));
    grp->setExpanded(true);
    return grp;
  };

  if (!plan_.affectedTargets.empty()) {
    static const DocKind kGroupOrder[] = {
        DocKind::ScriptFile,
        DocKind::QueryTab,
        DocKind::DatabaseView,
        DocKind::DatabaseRoutine,
        DocKind::DatabaseTrigger
    };
    for (const DocKind dk : kGroupOrder) {
      QVector<int> indices;
      for (int i = 0; i < int(plan_.affectedTargets.size()); ++i) {
        if (plan_.affectedTargets[std::size_t(i)].docKind == dk)
          indices.push_back(i);
      }
      if (indices.isEmpty()) continue;
      auto *grp = makeGroup(docKindGroupLabel(dk), indices.size());
      for (const int idx : indices) {
        const auto &t = plan_.affectedTargets[std::size_t(idx)];
        auto *item = new QTreeWidgetItem(grp);
        const QString display = t.objectName.empty()
                                    ? QString::fromStdString(t.uri)
                                    : (t.schemaName.empty()
                                           ? QString::fromStdString(t.objectName)
                                           : QString::fromStdString(t.schemaName + "." + t.objectName));
        item->setText(0, display);
        QString detail = t.editCount > 0
                             ? quesail::trText(QStringLiteral("%1 处编辑")).arg(int(t.editCount))
                             : quesail::trText(QStringLiteral("依赖对象"));
        if (t.hasBlockingConflict) {
          detail += quesail::trText(QStringLiteral(" · 阻塞"));
          item->setData(0, kItemSeverityRole, 3);
          item->setData(0, kItemSeverityColRole, 1);
          item->setForeground(1, QColor(theme.colors.danger));
        } else if (t.hasWarning) {
          detail += quesail::trText(QStringLiteral(" · 警告"));
          item->setData(0, kItemSeverityRole, 2);
          item->setData(0, kItemSeverityColRole, 1);
          item->setForeground(1, QColor(theme.colors.warning));
        }
        item->setText(1, detail);
        const auto feIt = fileEditIndexByUri.find(t.uri);
        if (feIt != fileEditIndexByUri.end()) {
          item->setData(0, kItemKindRole, PreviewFileEdit);
          item->setData(0, kItemIndexRole, feIt->second);
        } else {
          item->setData(0, kItemKindRole, PreviewAffectedTarget);
          item->setData(0, kItemIndexRole, idx);
        }
        if (!firstSelectable) firstSelectable = item;
      }
    }
  } else if (!plan_.fileEdits.empty()) {
    for (int i = 0; i < int(plan_.fileEdits.size()); ++i) {
      const auto &fe = plan_.fileEdits[std::size_t(i)];
      auto *item = new QTreeWidgetItem(tree_);
      item->setText(0, QString::fromStdString(fe.uri));
      item->setText(1, quesail::trText(QStringLiteral("%1 处编辑")).arg(int(fe.edits.size())));
      item->setData(0, kItemKindRole, PreviewFileEdit);
      item->setData(0, kItemIndexRole, i);
      if (!firstSelectable) firstSelectable = item;
    }
  }

  if (!plan_.orderedMigrationSteps.empty()) {
    auto *ddlGroup = makeGroup(
        quesail::trText(QStringLiteral("拓扑有序迁移 DDL")),
        int(plan_.orderedMigrationSteps.size()));
    ddlGroup->setData(0, kItemKindRole, PreviewMigrationScript);
    ddlGroup->setData(0, kItemIndexRole, 0);
    for (int i = 0; i < int(plan_.orderedMigrationSteps.size()); ++i) {
      const auto &st = plan_.orderedMigrationSteps[std::size_t(i)];
      auto *item = new QTreeWidgetItem(ddlGroup);
      item->setText(0, quesail::trText(QStringLiteral("步骤 %1 [%2] %3"))
                           .arg(int(st.order))
                           .arg(localizedObjectKindLabel(st.objectKind),
                                QString::fromStdString(st.objectName)));
      item->setText(1, migrationSeverityLabel(st.severity));
      item->setData(0, kItemSeverityColRole, 1);
      if (st.severity == MigSeverity::Blocking) {
        item->setData(0, kItemSeverityRole, 3);
        item->setForeground(1, QColor(theme.colors.danger));
      } else if (st.severity == MigSeverity::Warning) {
        item->setData(0, kItemSeverityRole, 2);
        item->setForeground(1, QColor(theme.colors.warning));
      } else {
        item->setData(0, kItemSeverityRole, 1);
        item->setForeground(1, QColor(theme.colors.success));
      }
      item->setData(0, kItemKindRole, PreviewMigrationStep);
      item->setData(0, kItemIndexRole, i);
      if (!firstSelectable) firstSelectable = item;
    }
  } else if (!plan_.ddlStatements.empty()) {
    for (int i = 0; i < int(plan_.ddlStatements.size()); ++i) {
      auto *item = new QTreeWidgetItem(tree_);
      item->setText(0, quesail::trText(QStringLiteral("迁移 DDL #%1")).arg(i + 1));
      item->setText(1, quesail::trText(QStringLiteral("库对象变更语句")));
      item->setData(0, kItemKindRole, PreviewDdl);
      item->setData(0, kItemIndexRole, i);
      if (!firstSelectable) firstSelectable = item;
    }
  }

  if (!plan_.conflicts.empty()) {
    auto *conflictGroup = makeGroup(
        quesail::trText(QStringLiteral("冲突与注意事项")),
        int(plan_.conflicts.size()));
    for (int i = 0; i < int(plan_.conflicts.size()); ++i) {
      const auto &c = plan_.conflicts[std::size_t(i)];
      auto *item = new QTreeWidgetItem(conflictGroup);
      const bool blocking =
          c.severity == quesail::sql::compiler::RefactoringConflictSeverity::Blocking;
      item->setText(0, blocking ? quesail::trText(QStringLiteral("阻塞冲突"))
                                : quesail::trText(QStringLiteral("提示警告")));
      item->setText(1, localizeRefactorConflict(c));
      item->setData(0, kItemSeverityRole, blocking ? 3 : 2);
      item->setData(0, kItemSeverityColRole, 0);
      item->setForeground(0, QColor(blocking ? theme.colors.danger : theme.colors.warning));
      item->setData(0, kItemKindRole, PreviewConflict);
      item->setData(0, kItemIndexRole, i);
      if (!firstSelectable) firstSelectable = item;
    }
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
  if (kind == PreviewAffectedTarget && index >= 0 && index < int(plan_.affectedTargets.size())) {
    const auto &t = plan_.affectedTargets[std::size_t(index)];
    previewEdit_->setPlainText(
        quesail::trText(QStringLiteral("对象：%1\nURI：%2\n类型：%3"))
            .arg(QString::fromStdString(t.objectName),
                 QString::fromStdString(t.uri),
                 docKindGroupLabel(t.docKind)));
    return;
  }
  if (kind == PreviewMigrationScript) {
    previewEdit_->setPlainText(combinedMigrationScript());
    return;
  }
  if (kind == PreviewMigrationStep && index >= 0 &&
      index < int(plan_.orderedMigrationSteps.size())) {
    const auto &st = plan_.orderedMigrationSteps[std::size_t(index)];
    QString header = QStringLiteral("-- Step %1 [%2] %3 (%4)\n")
                         .arg(int(st.order))
                         .arg(localizedObjectKindLabel(st.objectKind),
                              QString::fromStdString(st.objectName),
                              migrationSeverityLabel(st.severity));
    if (!st.note.empty())
      header += QStringLiteral("-- ") + QString::fromStdString(st.note) + QLatin1Char('\n');
    previewEdit_->setPlainText(header + QString::fromStdString(st.statement));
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
