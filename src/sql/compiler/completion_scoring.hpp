// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "completion_cst_context.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler::completion_detail {

struct CompletionScoringContext {
  CompletionCstSyntaxContext syntaxContext = CompletionCstSyntaxContext::Unknown;
  CompletionCstSyntaxContext enclosingClause = CompletionCstSyntaxContext::Unknown;
  std::string_view prefix;
  std::string_view qualifier;
  ValueType expectedValueType = ValueType::Unknown;
  TypeFamily expectedTypeFamily = TypeFamily::Unknown;
  std::string_view comparisonColumn;
  std::string_view comparisonQualifier;
  const std::vector<ForeignKeyJoinHint> *joinHints = nullptr;
  const std::vector<CompletionVisibleRelation> *visibleRelations = nullptr;
  const std::unordered_map<std::string, int> *recentUsage = nullptr;
  bool isJoinCondition = false;
  bool typeRankingAlreadyApplied = false;
};

struct CompletionScoreBreakdown {
  int fkJoinKeyBoost = 0;
  int typeCompatDelta = 0;
  int scopePriorityBoost = 0;
  int matchQualityDelta = 0;

  int total() const noexcept {
    return fkJoinKeyBoost + typeCompatDelta + scopePriorityBoost + matchQualityDelta;
  }
};

// Score identifier match quality: exact > prefix > camel/snake initials > substring > fuzzy.
int scoreMatchQuality(std::string_view candidateLabel,
                      std::string_view prefix,
                      bool allowFuzzy = true);

// Score SQL type compatibility for comparison/assignment contexts (WHERE col = ..., SET col = ...).
int scoreTypeCompatibility(ValueType expectedValue,
                           TypeFamily expectedFamily,
                           ValueType candidateValue,
                           TypeFamily candidateFamily,
                           bool emptyPrefix);

// Score FK / join-key match inside JOIN ... ON clauses.
int scoreFkJoinKeyBoost(const CompletionItem &item,
                        const CompletionScoringContext &ctx);

// Score local scope / nearest alias priority.
int scoreScopePriority(const CompletionItem &item,
                       const CompletionScoringContext &ctx);

// Full multi-factor score breakdown for a single completion item.
CompletionScoreBreakdown evaluateCompletionScore(const CompletionItem &item,
                                                 const CompletionScoringContext &ctx);

// Apply contextual smart ranking adjustments in-place to completion items.
void applySmartCompletionScoring(const CompletionScoringContext &ctx,
                                 std::vector<CompletionItem> &items);

} // namespace quesail::sql::compiler::completion_detail
