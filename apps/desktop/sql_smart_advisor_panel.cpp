// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "sql_smart_advisor_panel.hpp"
#include "components.hpp"
#include "quesail/i18n.hpp"
#include <QAbstractItemView>
#include <QApplication>
#include <QClipboard>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QTableWidget>
#include <QVBoxLayout>
#include <cmath>
#include <cstdint>

namespace {
namespace opt = quesail::sql::optimizer;

QString stdToQ(const std::string &s) { return QString::fromStdString(s); }

QString joinStrings(const std::vector<std::string> &items) {
  QStringList parts;
  parts.reserve(int(items.size()));
  for (const auto &it : items) {
    parts.append(stdToQ(it));
  }
  return parts.join(QStringLiteral(", "));
}

QString formatBytes(std::uint64_t bytes) {
  if (bytes >= 1024ULL * 1024ULL * 1024ULL) {
    return QStringLiteral("%1 GiB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
  }
  if (bytes >= 1024ULL * 1024ULL) {
    return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
  }
  if (bytes >= 1024ULL) {
    return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
  }
  return QStringLiteral("%1 B").arg(qulonglong(bytes));
}

void configureReadOnlyTable(QTableWidget *table, const QStringList &headers) {
  table->setColumnCount(headers.size());
  table->setHorizontalHeaderLabels(headers);
  table->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table->setSelectionBehavior(QAbstractItemView::SelectRows);
  table->setSelectionMode(QAbstractItemView::SingleSelection);
  table->setAlternatingRowColors(true);
  table->verticalHeader()->setVisible(false);
  table->verticalHeader()->setDefaultSectionSize(26);
  table->horizontalHeader()->setStretchLastSection(true);
  table->setWordWrap(false);
}

void applyPreviewPalette(QPlainTextEdit *edit, const quesail::ThemeSpec &spec) {
  if (!edit) return;
  QPalette pal = edit->palette();
  pal.setColor(QPalette::Base, QColor(spec.editor.background));
  pal.setColor(QPalette::Text, QColor(spec.editor.foreground));
  pal.setColor(QPalette::Highlight, QColor(spec.editor.selectionBg));
  pal.setColor(QPalette::HighlightedText, QColor(spec.editor.selectionFg));
  edit->setPalette(pal);
}

void applyTablePalette(QTableWidget *table, const quesail::ThemeSpec &spec) {
  if (!table) return;
  QPalette pal = table->palette();
  pal.setColor(QPalette::Base, QColor(spec.colors.bgSurface));
  pal.setColor(QPalette::AlternateBase, QColor(spec.colors.bgSubtle));
  pal.setColor(QPalette::Text, QColor(spec.colors.textPrimary));
  pal.setColor(QPalette::Highlight, QColor(spec.colors.bgSelected));
  pal.setColor(QPalette::HighlightedText, QColor(spec.colors.textSelected));
  table->setPalette(pal);
}

void applyLabelColor(QLabel *label, const QString &colorHex) {
  if (!label || colorHex.isEmpty()) return;
  QPalette pal = label->palette();
  pal.setColor(QPalette::WindowText, QColor(colorHex));
  label->setPalette(pal);
}

} // namespace

SqlSmartAdvisorPanel::SqlSmartAdvisorPanel(QWidget *parent) : QWidget(parent) {
  setObjectName(QStringLiteral("sqlSmartAdvisorPanel"));

  auto *rootLayout = new QVBoxLayout(this);
  rootLayout->setContentsMargins(6, 6, 6, 6);
  rootLayout->setSpacing(6);

  summaryLabel_ = new QLabel(
      quesail::trText(QStringLiteral("运行本地分析后显示等价改写、虚拟索引建议及 EXPLAIN 基数校准反馈。")),
      this);
  summaryLabel_->setObjectName(QStringLiteral("smartAdvisorSummary"));
  summaryLabel_->setWordWrap(true);
  rootLayout->addWidget(summaryLabel_);

  egglogSummaryLabel_ = new QLabel(this);
  egglogSummaryLabel_->setObjectName(QStringLiteral("smartAdvisorEgglogSummary"));
  egglogSummaryLabel_->setWordWrap(true);
  egglogSummaryLabel_->setAutoFillBackground(true);
  egglogSummaryLabel_->setContentsMargins(8, 4, 8, 4);
  rootLayout->addWidget(egglogSummaryLabel_);
  egglogSummaryLabel_->setVisible(false);

  auto *mainSplitter = new QSplitter(Qt::Vertical, this);
  mainSplitter->setChildrenCollapsible(false);

  // --- Section 1: Equivalent rewrites ---
  auto *rewritesPane = new QWidget(mainSplitter);
  auto *rewritesLayout = new QVBoxLayout(rewritesPane);
  rewritesLayout->setContentsMargins(0, 0, 0, 0);
  rewritesLayout->setSpacing(4);

  auto *rewritesTopBar = new QHBoxLayout;
  rewritesHeader_ = new QLabel(quesail::trText(QStringLiteral("等价改写建议")), rewritesPane);
  quesail::ui::applyRelativeFont(rewritesHeader_, 0, true);
  applyRewriteBtn_ = new quesail::ui::Button(
      quesail::trText(QStringLiteral("应用选中改写")),
      QStringLiteral("applySmartAdvisorRewrite"),
      rewritesPane);
  applyRewriteBtn_->setEnabled(false);
  rewritesTopBar->addWidget(rewritesHeader_);
  rewritesTopBar->addStretch();
  rewritesTopBar->addWidget(applyRewriteBtn_);
  rewritesLayout->addLayout(rewritesTopBar);

  rewritesTable_ = new QTableWidget(rewritesPane);
  rewritesTable_->setObjectName(QStringLiteral("smartAdvisorRewritesTable"));
  configureReadOnlyTable(
      rewritesTable_,
      QStringList{quesail::trText(QStringLiteral("规则")),
                  quesail::trText(QStringLiteral("来源")),
                  quesail::trText(QStringLiteral("保真度")),
                  quesail::trText(QStringLiteral("验证状态"))});
  rewritesTable_->setColumnWidth(0, 220);
  rewritesTable_->setColumnWidth(1, 110);
  rewritesTable_->setColumnWidth(2, 95);
  rewritesLayout->addWidget(rewritesTable_, 1);

  auto *previewRow = new QHBoxLayout;
  previewRow->setSpacing(6);

  auto *beforeBox = new QVBoxLayout;
  beforeBox->setSpacing(2);
  beforeLabel_ = new QLabel(quesail::trText(QStringLiteral("改写前")), rewritesPane);
  beforePreview_ = new QPlainTextEdit(rewritesPane);
  beforePreview_->setObjectName(QStringLiteral("smartAdvisorBeforePreview"));
  beforePreview_->setReadOnly(true);
  beforePreview_->setMaximumHeight(82);
  beforePreview_->setProperty("i18nSkip", true);
  beforeBox->addWidget(beforeLabel_);
  beforeBox->addWidget(beforePreview_);

  auto *afterBox = new QVBoxLayout;
  afterBox->setSpacing(2);
  afterLabel_ = new QLabel(quesail::trText(QStringLiteral("改写后")), rewritesPane);
  afterPreview_ = new QPlainTextEdit(rewritesPane);
  afterPreview_->setObjectName(QStringLiteral("smartAdvisorAfterPreview"));
  afterPreview_->setReadOnly(true);
  afterPreview_->setMaximumHeight(82);
  afterPreview_->setProperty("i18nSkip", true);
  afterBox->addWidget(afterLabel_);
  afterBox->addWidget(afterPreview_);

  previewRow->addLayout(beforeBox, 1);
  previewRow->addLayout(afterBox, 1);
  rewritesLayout->addLayout(previewRow);

  rewriteRationale_ = new QLabel(rewritesPane);
  rewriteRationale_->setObjectName(QStringLiteral("smartAdvisorRewriteRationale"));
  rewriteRationale_->setWordWrap(true);
  rewritesLayout->addWidget(rewriteRationale_);

  // --- Section 2: Virtual indexes ---
  auto *indexesPane = new QWidget(mainSplitter);
  auto *indexesLayout = new QVBoxLayout(indexesPane);
  indexesLayout->setContentsMargins(0, 0, 0, 0);
  indexesLayout->setSpacing(4);

  auto *indexesTopBar = new QHBoxLayout;
  indexesHeader_ = new QLabel(quesail::trText(QStringLiteral("虚拟索引建议")), indexesPane);
  quesail::ui::applyRelativeFont(indexesHeader_, 0, true);
  copyIndexDdlBtn_ = new quesail::ui::Button(
      quesail::trText(QStringLiteral("复制 DDL")),
      QStringLiteral("copySmartAdvisorIndexDdl"),
      indexesPane);
  copyIndexDdlBtn_->setEnabled(false);
  indexesTopBar->addWidget(indexesHeader_);
  indexesTopBar->addStretch();
  indexesTopBar->addWidget(copyIndexDdlBtn_);
  indexesLayout->addLayout(indexesTopBar);

  indexesTable_ = new QTableWidget(indexesPane);
  indexesTable_->setObjectName(QStringLiteral("smartAdvisorIndexesTable"));
  configureReadOnlyTable(
      indexesTable_,
      QStringList{quesail::trText(QStringLiteral("表名")),
                  quesail::trText(QStringLiteral("键列")),
                  quesail::trText(QStringLiteral("覆盖列")),
                  quesail::trText(QStringLiteral("代价降幅")),
                  quesail::trText(QStringLiteral("估算大小"))});
  indexesTable_->setColumnWidth(0, 120);
  indexesTable_->setColumnWidth(1, 140);
  indexesTable_->setColumnWidth(2, 120);
  indexesTable_->setColumnWidth(3, 85);
  indexesLayout->addWidget(indexesTable_, 1);

  indexDdlPreview_ = new QPlainTextEdit(indexesPane);
  indexDdlPreview_->setObjectName(QStringLiteral("smartAdvisorIndexDdlPreview"));
  indexDdlPreview_->setReadOnly(true);
  indexDdlPreview_->setMaximumHeight(64);
  indexDdlPreview_->setPlaceholderText(quesail::trText(QStringLiteral("选中虚拟索引后显示 CREATE INDEX DDL")));
  indexDdlPreview_->setProperty("i18nSkip", true);
  indexesLayout->addWidget(indexDdlPreview_);

  // --- Section 3: EXPLAIN cardinality calibration feedback ---
  auto *feedbackPane = new QWidget(mainSplitter);
  auto *feedbackLayout = new QVBoxLayout(feedbackPane);
  feedbackLayout->setContentsMargins(0, 0, 0, 0);
  feedbackLayout->setSpacing(4);

  auto *feedbackTopBar = new QHBoxLayout;
  feedbackHeader_ = new QLabel(quesail::trText(QStringLiteral("EXPLAIN 基数校准反馈")), feedbackPane);
  quesail::ui::applyRelativeFont(feedbackHeader_, 0, true);
  calibrationBadge_ = new QLabel(quesail::trText(QStringLiteral("未校准")), feedbackPane);
  calibrationBadge_->setObjectName(QStringLiteral("smartAdvisorCalibrationBadge"));
  feedbackTopBar->addWidget(feedbackHeader_);
  feedbackTopBar->addSpacing(8);
  feedbackTopBar->addWidget(calibrationBadge_);
  feedbackTopBar->addStretch();
  feedbackLayout->addLayout(feedbackTopBar);

  feedbackTable_ = new QTableWidget(feedbackPane);
  feedbackTable_->setObjectName(QStringLiteral("smartAdvisorFeedbackTable"));
  configureReadOnlyTable(
      feedbackTable_,
      QStringList{quesail::trText(QStringLiteral("对象")),
                  quesail::trText(QStringLiteral("算子")),
                  quesail::trText(QStringLiteral("预估行数")),
                  quesail::trText(QStringLiteral("实际行数")),
                  quesail::trText(QStringLiteral("偏差倍数")),
                  quesail::trText(QStringLiteral("告警与建议"))});
  feedbackTable_->setColumnWidth(0, 110);
  feedbackTable_->setColumnWidth(1, 110);
  feedbackTable_->setColumnWidth(2, 85);
  feedbackTable_->setColumnWidth(3, 85);
  feedbackTable_->setColumnWidth(4, 85);
  feedbackLayout->addWidget(feedbackTable_, 1);

  mainSplitter->addWidget(rewritesPane);
  mainSplitter->addWidget(indexesPane);
  mainSplitter->addWidget(feedbackPane);
  mainSplitter->setSizes(QList<int>{260, 170, 150});
  rootLayout->addWidget(mainSplitter, 1);

  connect(rewritesTable_, &QTableWidget::currentCellChanged, this,
          [this](int row, int, int, int) { updateRewritePreview(row); });
  connect(rewritesTable_, &QTableWidget::cellDoubleClicked, this,
          [this](int, int) { applySelectedRewrite(); });
  connect(applyRewriteBtn_, &QToolButton::clicked, this,
          [this] { applySelectedRewrite(); });

  connect(indexesTable_, &QTableWidget::currentCellChanged, this,
          [this](int row, int, int, int) { updateIndexPreview(row); });
  connect(indexesTable_, &QTableWidget::cellDoubleClicked, this,
          [this](int, int) { copySelectedIndexDdl(); });
  connect(copyIndexDdlBtn_, &QToolButton::clicked, this,
          [this] { copySelectedIndexDdl(); });

  quesail::ui::bindThemeRefresh(this, [this] { refreshTheme(); });
  refreshTheme();
}

void SqlSmartAdvisorPanel::setReport(const opt::SmartAdvisorReport &report) {
  report_ = report;
  populateRewrites();
  populateIndexes();
  populateFeedback();

  const int rewriteCount = int(report_.rewrites.size());
  const int indexCount = int(report_.indexAdvice.recommendations.size());
  const int misestCount = int(report_.misestimates.size());
  const QString calText = report_.statsCalibrated
                              ? quesail::trText(QStringLiteral("已校准"))
                              : quesail::trText(QStringLiteral("未校准"));
  summaryLabel_->setText(
      quesail::trText(QStringLiteral("智能顾问完成：%1 条改写建议 · %2 条虚拟索引 · %3 项基数偏差（%4）"))
          .arg(rewriteCount)
          .arg(indexCount)
          .arg(misestCount)
          .arg(calText));

  qulonglong factsDerived = 0;
  qulonglong emptyCount = 0;
  qulonglong fdCount = 0;
  if (report_.egglogReport.has_value()) {
    factsDerived = qulonglong(report_.egglogReport->factsDerived);
    emptyCount = qulonglong(report_.egglogReport->emptyClassesDetected);
    fdCount = qulonglong(report_.egglogReport->redundantDistinctsEliminated +
                         report_.egglogReport->redundantGroupByKeysDetected);
  }
  int savingPct = 0;
  if (report_.dagCteResult.has_value() && !report_.dagCteResult->extractedCtes.empty()) {
    savingPct = int(std::round(report_.dagCteResult->savingRatio * 100.0));
  }
  if (report_.egglogReport.has_value() || savingPct > 0) {
    egglogSummaryLabel_->setText(
        quesail::trText(QStringLiteral("Egglog 引擎：推导 %1 条事实 · 空集 %2 · 冗余去重/分组 %3 · DAG CTE 预计节省 %4%"))
            .arg(factsDerived)
            .arg(emptyCount)
            .arg(fdCount)
            .arg(savingPct));
    egglogSummaryLabel_->setVisible(true);
  } else {
    egglogSummaryLabel_->clear();
    egglogSummaryLabel_->setVisible(false);
  }
  refreshTheme();
}

void SqlSmartAdvisorPanel::clearReport() {
  report_ = opt::SmartAdvisorReport{};
  rewritesTable_->setRowCount(0);
  indexesTable_->setRowCount(0);
  feedbackTable_->setRowCount(0);
  beforePreview_->clear();
  afterPreview_->clear();
  rewriteRationale_->clear();
  indexDdlPreview_->clear();
  applyRewriteBtn_->setEnabled(false);
  copyIndexDdlBtn_->setEnabled(false);
  calibrationBadge_->setText(quesail::trText(QStringLiteral("未校准")));
  summaryLabel_->setText(
      quesail::trText(QStringLiteral("运行本地分析后显示等价改写、虚拟索引建议及 EXPLAIN 基数校准反馈。")));
  egglogSummaryLabel_->clear();
  egglogSummaryLabel_->setVisible(false);
  refreshTheme();
}

void SqlSmartAdvisorPanel::populateRewrites() {
  rewritesTable_->setRowCount(0);
  beforePreview_->clear();
  afterPreview_->clear();
  rewriteRationale_->clear();
  applyRewriteBtn_->setEnabled(false);

  const int count = int(report_.rewrites.size());
  rewritesTable_->setRowCount(count);
  for (int i = 0; i < count; ++i) {
    const auto &item = report_.rewrites[std::size_t(i)];
    auto *titleItem = new QTableWidgetItem(stdToQ(item.title));
    titleItem->setToolTip(stdToQ(item.rationale));

    const QString sourceLabel = item.source == "cst-anti-pattern"
                                    ? quesail::trText(QStringLiteral("反模式检测"))
                                    : quesail::trText(QStringLiteral("声明式规则"));
    auto *srcItem = new QTableWidgetItem(sourceLabel);

    auto *fidItem = new QTableWidgetItem(labelForFidelity(item.fidelity));
    fidItem->setForeground(colorForFidelity(item.fidelity));

    auto *eqItem = new QTableWidgetItem(labelForEquivalence(item.equivalence));
    eqItem->setForeground(colorForEquivalence(item.equivalence));
    if (item.equivalence && !item.equivalence->proofSummary.empty()) {
      eqItem->setToolTip(stdToQ(item.equivalence->proofSummary));
    } else if (item.equivalence && item.equivalence->counterexample) {
      eqItem->setToolTip(stdToQ(item.equivalence->counterexample->reason));
    }

    rewritesTable_->setItem(i, 0, titleItem);
    rewritesTable_->setItem(i, 1, srcItem);
    rewritesTable_->setItem(i, 2, fidItem);
    rewritesTable_->setItem(i, 3, eqItem);
  }
  if (count > 0) {
    rewritesTable_->selectRow(0);
    updateRewritePreview(0);
  }
}

void SqlSmartAdvisorPanel::populateIndexes() {
  indexesTable_->setRowCount(0);
  indexDdlPreview_->clear();
  copyIndexDdlBtn_->setEnabled(false);

  const auto &recs = report_.indexAdvice.recommendations;
  const int count = int(recs.size());
  indexesTable_->setRowCount(count);
  for (int i = 0; i < count; ++i) {
    const auto &rec = recs[std::size_t(i)];
    const int pct = int(std::round(rec.benefitRatio * 100.0));
    auto *tableItem = new QTableWidgetItem(stdToQ(rec.tableName));
    auto *keysItem = new QTableWidgetItem(joinStrings(rec.keyColumns));
    auto *incItem = new QTableWidgetItem(
        rec.includeColumns.empty()
            ? quesail::trText(QStringLiteral("-"))
            : joinStrings(rec.includeColumns));
    auto *pctItem = new QTableWidgetItem(QStringLiteral("-%1%").arg(pct));
    auto *sizeItem = new QTableWidgetItem(formatBytes(rec.estimatedSizeBytes));
    tableItem->setToolTip(stdToQ(rec.rationale));
    pctItem->setToolTip(
        quesail::trText(QStringLiteral("基线成本 %1 -> 预估成本 %2"))
            .arg(rec.baselineCost, 0, 'g', 6)
            .arg(rec.whatIfCost, 0, 'g', 6));

    indexesTable_->setItem(i, 0, tableItem);
    indexesTable_->setItem(i, 1, keysItem);
    indexesTable_->setItem(i, 2, incItem);
    indexesTable_->setItem(i, 3, pctItem);
    indexesTable_->setItem(i, 4, sizeItem);
  }
  if (count > 0) {
    indexesTable_->selectRow(0);
    updateIndexPreview(0);
  }
}

void SqlSmartAdvisorPanel::populateFeedback() {
  feedbackTable_->setRowCount(0);
  const auto &colors = quesail::activeThemeSpec().colors;

  if (report_.statsCalibrated) {
    calibrationBadge_->setText(quesail::trText(QStringLiteral("已按实库 EXPLAIN 校准")));
    applyLabelColor(calibrationBadge_, colors.success);
  } else {
    calibrationBadge_->setText(quesail::trText(QStringLiteral("未校准")));
    applyLabelColor(calibrationBadge_, colors.textMuted);
  }

  const int count = int(report_.misestimates.size());
  feedbackTable_->setRowCount(count);
  for (int i = 0; i < count; ++i) {
    const auto &m = report_.misestimates[std::size_t(i)];
    const QString direction = m.underestimated
                                  ? quesail::trText(QStringLiteral("低估 %1x"))
                                  : quesail::trText(QStringLiteral("高估 %1x"));
    auto *objItem = new QTableWidgetItem(stdToQ(m.object));
    auto *opItem = new QTableWidgetItem(stdToQ(m.nodeType));
    auto *estItem = new QTableWidgetItem(QString::number(m.estimatedRows, 'g', 6));
    auto *actItem = new QTableWidgetItem(QString::number(m.actualRows, 'g', 6));
    auto *ratioItem = new QTableWidgetItem(direction.arg(m.ratio, 0, 'f', 1));
    ratioItem->setForeground(QColor(m.ratio >= 50.0 ? colors.danger : colors.warning));
    auto *recItem = new QTableWidgetItem(stdToQ(m.recommendation));
    recItem->setToolTip(stdToQ(m.recommendation));

    feedbackTable_->setItem(i, 0, objItem);
    feedbackTable_->setItem(i, 1, opItem);
    feedbackTable_->setItem(i, 2, estItem);
    feedbackTable_->setItem(i, 3, actItem);
    feedbackTable_->setItem(i, 4, ratioItem);
    feedbackTable_->setItem(i, 5, recItem);
  }
}

void SqlSmartAdvisorPanel::updateRewritePreview(int row) {
  if (row < 0 || std::size_t(row) >= report_.rewrites.size()) {
    beforePreview_->clear();
    afterPreview_->clear();
    rewriteRationale_->clear();
    applyRewriteBtn_->setEnabled(false);
    return;
  }
  const auto &item = report_.rewrites[std::size_t(row)];
  beforePreview_->setPlainText(stdToQ(item.originalSql));
  afterPreview_->setPlainText(stdToQ(item.rewrittenSql));
  rewriteRationale_->setText(stdToQ(item.rationale));
  applyRewriteBtn_->setEnabled(!item.fullRewrittenSql.empty());
}

void SqlSmartAdvisorPanel::updateIndexPreview(int row) {
  const auto &recs = report_.indexAdvice.recommendations;
  if (row < 0 || std::size_t(row) >= recs.size()) {
    indexDdlPreview_->clear();
    copyIndexDdlBtn_->setEnabled(false);
    return;
  }
  const QString ddl = stdToQ(recs[std::size_t(row)].createIndexDdl);
  indexDdlPreview_->setPlainText(ddl);
  copyIndexDdlBtn_->setEnabled(!ddl.trimmed().isEmpty());
}

void SqlSmartAdvisorPanel::applySelectedRewrite() {
  const int row = rewritesTable_->currentRow();
  if (row < 0 || std::size_t(row) >= report_.rewrites.size()) return;
  const auto &item = report_.rewrites[std::size_t(row)];
  if (item.fullRewrittenSql.empty()) return;
  emit applyRewriteRequested(stdToQ(item.fullRewrittenSql));
}

void SqlSmartAdvisorPanel::copySelectedIndexDdl() {
  const auto &recs = report_.indexAdvice.recommendations;
  const int row = indexesTable_->currentRow();
  if (row < 0 || std::size_t(row) >= recs.size()) return;
  const QString ddl = stdToQ(recs[std::size_t(row)].createIndexDdl);
  if (ddl.trimmed().isEmpty()) return;
  QApplication::clipboard()->setText(ddl);
  summaryLabel_->setText(quesail::trText(QStringLiteral("已复制虚拟索引 CREATE INDEX DDL。")));
}

QColor SqlSmartAdvisorPanel::colorForEquivalence(
    const std::optional<opt::EquivalenceVerdict> &verdict) const {
  const auto &colors = quesail::activeThemeSpec().colors;
  if (!verdict) return QColor(colors.textMuted);
  switch (verdict->status) {
  case opt::EquivalenceStatus::Equivalent:
    return QColor(colors.success);
  case opt::EquivalenceStatus::NotEquivalent:
    return QColor(colors.danger);
  case opt::EquivalenceStatus::Unsupported:
  case opt::EquivalenceStatus::CompileError:
  case opt::EquivalenceStatus::ResourceLimit:
    return QColor(colors.warning);
  }
  return QColor(colors.textMuted);
}

QString SqlSmartAdvisorPanel::labelForEquivalence(
    const std::optional<opt::EquivalenceVerdict> &verdict) const {
  if (!verdict) return quesail::trText(QStringLiteral("待核验"));
  switch (verdict->status) {
  case opt::EquivalenceStatus::Equivalent:
    return quesail::trText(QStringLiteral("已证明等价"));
  case opt::EquivalenceStatus::NotEquivalent:
    return quesail::trText(QStringLiteral("不等价"));
  case opt::EquivalenceStatus::Unsupported:
  case opt::EquivalenceStatus::CompileError:
  case opt::EquivalenceStatus::ResourceLimit:
    return quesail::trText(QStringLiteral("待核验"));
  }
  return quesail::trText(QStringLiteral("待核验"));
}

QString SqlSmartAdvisorPanel::labelForFidelity(opt::FidelityRiskLevel level) const {
  switch (level) {
  case opt::FidelityRiskLevel::Exact:
    return quesail::trText(QStringLiteral("精确等价"));
  case opt::FidelityRiskLevel::SemanticDiff:
    return quesail::trText(QStringLiteral("语义差异"));
  case opt::FidelityRiskLevel::Emulated:
    return quesail::trText(QStringLiteral("模拟实现"));
  case opt::FidelityRiskLevel::ManualReview:
    return quesail::trText(QStringLiteral("人工复核"));
  }
  return quesail::trText(QStringLiteral("精确等价"));
}

QColor SqlSmartAdvisorPanel::colorForFidelity(opt::FidelityRiskLevel level) const {
  const auto &colors = quesail::activeThemeSpec().colors;
  switch (level) {
  case opt::FidelityRiskLevel::Exact:
    return QColor(colors.success);
  case opt::FidelityRiskLevel::SemanticDiff:
  case opt::FidelityRiskLevel::Emulated:
    return QColor(colors.warning);
  case opt::FidelityRiskLevel::ManualReview:
    return QColor(colors.danger);
  }
  return QColor(colors.textMuted);
}

void SqlSmartAdvisorPanel::refreshTheme() {
  const auto spec = quesail::activeThemeSpec();
  applyTablePalette(rewritesTable_, spec);
  applyTablePalette(indexesTable_, spec);
  applyTablePalette(feedbackTable_, spec);
  applyPreviewPalette(beforePreview_, spec);
  applyPreviewPalette(afterPreview_, spec);
  applyPreviewPalette(indexDdlPreview_, spec);
  applyLabelColor(summaryLabel_, spec.colors.textSecondary);
  if (egglogSummaryLabel_) {
    QPalette pal = egglogSummaryLabel_->palette();
    pal.setColor(QPalette::Window, QColor(spec.colors.accentSoft));
    pal.setColor(QPalette::WindowText, QColor(spec.colors.accentText));
    egglogSummaryLabel_->setPalette(pal);
  }
  applyLabelColor(rewritesHeader_, spec.colors.textPrimary);
  applyLabelColor(indexesHeader_, spec.colors.textPrimary);
  applyLabelColor(feedbackHeader_, spec.colors.textPrimary);
  applyLabelColor(beforeLabel_, spec.colors.textMuted);
  applyLabelColor(afterLabel_, spec.colors.textMuted);
  applyLabelColor(rewriteRationale_, spec.colors.textSecondary);
  applyLabelColor(calibrationBadge_,
                  report_.statsCalibrated ? spec.colors.success : spec.colors.textMuted);

  for (int i = 0; i < rewritesTable_->rowCount() && std::size_t(i) < report_.rewrites.size(); ++i) {
    const auto &item = report_.rewrites[std::size_t(i)];
    if (auto *fid = rewritesTable_->item(i, 2)) {
      fid->setForeground(colorForFidelity(item.fidelity));
    }
    if (auto *eq = rewritesTable_->item(i, 3)) {
      eq->setForeground(colorForEquivalence(item.equivalence));
    }
  }
  for (int i = 0; i < feedbackTable_->rowCount() && std::size_t(i) < report_.misestimates.size(); ++i) {
    const auto &m = report_.misestimates[std::size_t(i)];
    if (auto *ratio = feedbackTable_->item(i, 4)) {
      ratio->setForeground(QColor(m.ratio >= 50.0 ? spec.colors.danger : spec.colors.warning));
    }
  }
}
