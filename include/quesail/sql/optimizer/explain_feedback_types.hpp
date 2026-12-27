// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <string>
#include <vector>

namespace quesail::sql::optimizer {

struct TableCardinalityFeedback {
  std::string tableName;
  double observedScanRows = 0.0;
  double observedOutputRows = 0.0;
  double estimatedRows = 0.0;
  double selectivityScale = 1.0;
  bool hasActualRows = false;
  std::string indexUsed;
};

struct JoinCardinalityFeedback {
  std::vector<std::string> tables; // Sorted lowercase bare names
  double observedRows = 0.0;
  double estimatedRows = 0.0;
  double scaleFactor = 1.0;
  bool hasActualRows = false;
  std::string liveJoinAlgorithm;
};

struct CardinalityMisestimate {
  std::string object;
  std::string nodeType;
  double estimatedRows = 0.0;
  double actualRows = 0.0;
  double ratio = 1.0;
  bool underestimated = true;
  bool isJoin = false;
  std::string recommendation;
};

enum class AntiPatternKind {
  NonSargablePredicate,
  SelectStar,
  NullableNotInSubquery,
  LeadingWildcardLike,
  CrossColumnOr,
  DeepOffset,
  RedundantDistinctOnKey
};

struct RewritePatchSuggestion {
  AntiPatternKind kind = AntiPatternKind::SelectStar;
  std::string ruleCode;
  std::string title;
  std::string rationale;
  std::size_t byteBegin = 0;
  std::size_t byteEnd = 0;
  std::string originalText;
  std::string replacementSql;
  bool safeAutoFix = false;
};

struct ExplainFeedback {
  compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
  bool hasActualStats = false;
  std::vector<TableCardinalityFeedback> tables;
  std::vector<JoinCardinalityFeedback> joins;
  std::vector<CardinalityMisestimate> misestimates;
  double globalSelectivityCalibration = 1.0;
  std::string provenance;
};

} // namespace quesail::sql::optimizer
