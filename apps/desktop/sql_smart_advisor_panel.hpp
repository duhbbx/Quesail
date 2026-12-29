// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/optimizer/smart_advisor.hpp"
#include <QWidget>

class QLabel;
class QPlainTextEdit;
class QTableWidget;

namespace quesail::ui {
class Button;
}

/**
 * Embedded desktop panel presenting SmartSqlAdvisor output across three sections:
 *  1) Equivalent SQL rewrite suggestions with proof badges and diff previews.
 *  2) Budgeted virtual index recommendations with CREATE INDEX DDL copy.
 *  3) Live EXPLAIN cardinality misestimate calibration feedback.
 *
 * Uses active theme tokens exclusively and refreshes cleanly on theme changes.
 */
class SqlSmartAdvisorPanel final : public QWidget {
  Q_OBJECT

public:
  explicit SqlSmartAdvisorPanel(QWidget *parent = nullptr);

  void setReport(const quesail::sql::optimizer::SmartAdvisorReport &report);
  void clearReport();
  void refreshTheme();

signals:
  void applyRewriteRequested(const QString &fullRewrittenSql);

private:
  void populateRewrites();
  void populateIndexes();
  void populateFeedback();
  void updateRewritePreview(int row);
  void updateIndexPreview(int row);
  void applySelectedRewrite();
  void copySelectedIndexDdl();
  QColor colorForEquivalence(
      const std::optional<quesail::sql::optimizer::EquivalenceVerdict> &verdict) const;
  QString labelForEquivalence(
      const std::optional<quesail::sql::optimizer::EquivalenceVerdict> &verdict) const;
  QString labelForFidelity(quesail::sql::optimizer::FidelityRiskLevel level) const;
  QColor colorForFidelity(quesail::sql::optimizer::FidelityRiskLevel level) const;

  quesail::sql::optimizer::SmartAdvisorReport report_;

  // Summary header
  QLabel *summaryLabel_ = nullptr;
  QLabel *egglogSummaryLabel_ = nullptr;

  // Section 1: Equivalent rewrites
  QLabel *rewritesHeader_ = nullptr;
  QTableWidget *rewritesTable_ = nullptr;
  QLabel *beforeLabel_ = nullptr;
  QLabel *afterLabel_ = nullptr;
  QPlainTextEdit *beforePreview_ = nullptr;
  QPlainTextEdit *afterPreview_ = nullptr;
  QLabel *rewriteRationale_ = nullptr;
  quesail::ui::Button *applyRewriteBtn_ = nullptr;

  // Section 2: Virtual indexes
  QLabel *indexesHeader_ = nullptr;
  QTableWidget *indexesTable_ = nullptr;
  QPlainTextEdit *indexDdlPreview_ = nullptr;
  quesail::ui::Button *copyIndexDdlBtn_ = nullptr;

  // Section 3: EXPLAIN cardinality calibration feedback
  QLabel *feedbackHeader_ = nullptr;
  QLabel *calibrationBadge_ = nullptr;
  QTableWidget *feedbackTable_ = nullptr;
};
