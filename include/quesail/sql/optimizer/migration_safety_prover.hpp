// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/language_options.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::optimizer {

struct MigrationViewDependency {
  std::string viewName;
  std::string definitionSql;
};

struct MigrationSafetyOptions {
  std::optional<compiler::EngineVersion> engineVersion;
  std::vector<MigrationViewDependency> existingViews;
  bool requireOnlineDdl = true;
};

enum class MigrationHazardSeverity {
  Info,
  Warning,
  Blocking
};

struct MigrationSafetyHazard {
  std::string code;
  MigrationHazardSeverity severity = MigrationHazardSeverity::Warning;
  std::size_t statementIndex = 0;
  std::string objectName;
  std::string message;
  std::string remediationHint;
};

struct MigrationSafetyReport {
  bool zeroDowntimeSafe = true;
  bool reversible = true;
  bool roundTripEquivalent = true;
  std::size_t statementsAnalyzed = 0;
  std::vector<MigrationSafetyHazard> hazards;
  std::vector<std::string> downMigrationStatements;
  std::vector<std::string> irreversibleReasons;
  std::vector<std::string> roundTripDiffs;
};

/**
 * Multi-step DDL migration safety prover over OverlayCatalog.
 * Checks zero-downtime lock/rewrite hazards, NOT NULL without DEFAULT,
 * destructive drops, broken downstream FK/View dependencies, synthesizes
 * reverse down-migration SQL, and checks Up + Down schema round-trip equality.
 */
MigrationSafetyReport proveMigrationSafety(
    compiler::DialectProfile profile,
    std::string_view upMigrationSql,
    const compiler::CatalogSnapshot *baseCatalog = nullptr,
    const MigrationSafetyOptions &options = {});

} // namespace quesail::sql::optimizer
