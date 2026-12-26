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

struct ExplainFeedback {
  compiler::Dialect dialect = compiler::Dialect::PostgreSQL;
  bool hasActualStats = false;
  std::vector<TableCardinalityFeedback> tables;
  std::vector<JoinCardinalityFeedback> joins;
  double globalSelectivityCalibration = 1.0;
  std::string provenance;
};

} // namespace quesail::sql::optimizer
