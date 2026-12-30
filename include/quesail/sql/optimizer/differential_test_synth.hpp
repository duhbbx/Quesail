// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct DifferentialHazard {
  std::string code;
  std::string category;
  std::string description;
  std::string probeValueHint;
};

struct DifferentialTestSuite {
  compiler::DialectProfile source{};
  compiler::DialectProfile target{};
  std::string sourceSql;
  std::string targetSql;
  std::vector<std::string> seedDdlSource;
  std::vector<std::string> seedDdlTarget;
  std::vector<std::string> seedInserts;
  std::vector<DifferentialHazard> hazards;
  std::string verificationChecklist;
};

/**
 * Synthesizes dual-dialect minimal seed DDL, adversarial INSERT rows, and a
 * semantic hazard checklist to verify source vs converted SQL equivalence.
 */
DifferentialTestSuite synthesizeDifferentialTestSuite(
    compiler::DialectProfile source,
    compiler::DialectProfile target,
    std::string_view sourceSql,
    std::string_view targetSql,
    const compiler::CatalogSnapshot *catalog = nullptr);

} // namespace quesail::sql::optimizer
