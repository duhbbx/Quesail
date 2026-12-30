// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/optimizer/usemiring_equivalence.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct CounterexampleCell {
  bool isNull = false;
  std::string value;
};

struct CounterexampleTable {
  std::string tableName;
  std::vector<std::string> columns;
  std::vector<std::vector<CounterexampleCell>> rows;
};

struct CounterexampleWitness {
  bool found = false;
  std::string divergenceCategory;
  std::string explanation;
  std::vector<CounterexampleTable> inputTables;
  std::vector<std::string> lhsOutputRows;
  std::vector<std::string> rhsOutputRows;
};

struct ExtendedEquivalenceReport {
  USemiringVerdict verdict;
  CounterexampleWitness counterexample;
  bool usedExtendedAggregateOrOuterRules = false;
};

/**
 * Extended U-Semiring equivalence verifier with minimal concrete counterexample
 * table synthesis. Extends pure SPJ verification with aggregate NULL semantics
 * (COUNT(*) vs COUNT(col), SUM vs COALESCE(SUM,0), COUNT DISTINCT), LEFT vs
 * INNER join / predicate placement, UNION vs UNION ALL bag semantics, 3VL
 * NOT IN with NULL, and boundary filter comparisons.
 */
ExtendedEquivalenceReport checkEquivalenceWithCounterexample(
    compiler::DialectProfile profile,
    std::string_view lhsSql,
    std::string_view rhsSql,
    const compiler::CatalogSnapshot &catalog,
    const compiler::NameResolutionContext &ctx);

} // namespace quesail::sql::optimizer
