// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer {

enum class SmtDomainKind {
  Integer,
  Real,
  Boolean,
  String
};

struct SmtVarDecl {
  std::string name;
  SmtDomainKind domain = SmtDomainKind::Integer;
  bool nullable = true;
};

struct SmtModelValue {
  bool isNull = false;
  double numericValue = 0.0;
  bool isInteger = false;
  std::string stringValue;
};

enum class SmtStatus {
  ProvenEquivalent,
  ProvenNotEquivalent,
  Unknown
};

struct SmtEquivalenceResult {
  SmtStatus status = SmtStatus::Unknown;
  std::string explanation;
  std::vector<std::pair<std::string, SmtModelValue>> witnessAssignment;
  bool lhsEvalTrue = false;
  bool rhsEvalTrue = false;
};

/**
 * Lightweight built-in LIA/LRA Difference-Logic + 3VL SQL predicate SMT solver.
 * Handles AND/OR/NOT, IS [NOT] NULL, [NOT] BETWEEN, [NOT] IN, comparisons,
 * linear shifts (x + c, x - c, x - y), and CASE WHEN ... THEN ... ELSE ... END.
 * Every ProvenNotEquivalent witness is independently verified via exact 3VL
 * evaluation confirming (eval(lhs) == True) != (eval(rhs) == True).
 */
SmtEquivalenceResult checkPredicateEquivalenceSmt(
    std::string_view lhsWhereSql,
    std::string_view rhsWhereSql,
    const std::vector<SmtVarDecl> &vars);

/**
 * Returns true iff the SQL WHERE predicate is provably unsatisfiable (never
 * evaluates to TRUE) under the declared variable domains and nullabilities.
 */
bool isPredicateUnsatisfiableSmt(
    std::string_view whereSql,
    const std::vector<SmtVarDecl> &vars);

} // namespace quesail::sql::optimizer
