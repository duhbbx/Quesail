// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "conversion.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class MigrationStage {
  TypesAndSequences = 0,
  Tables = 1,
  Views = 2,
  IndexesAndDeferredForeignKeys = 3,
  RoutinesAndTriggers = 4
};

struct MigrationStageItem {
  MigrationStage stage = MigrationStage::Tables;
  std::string objectName;
  std::string sourceSql;
  std::string targetSql;
  bool deferredForeignKey = false;
  std::vector<Diagnostic> diagnostics;
  ConversionFidelityReport fidelity;
};

struct TopologicalMigrationResult {
  Dialect source = Dialect::PostgreSQL;
  Dialect target = Dialect::MySQL;
  std::string combinedSql;
  std::vector<MigrationStageItem> items;
  std::vector<Diagnostic> diagnostics;
  ConversionFidelityReport fidelity;
  std::size_t cyclicForeignKeysDeferred = 0;
  bool targetValidated = false;

  bool ok() const { return targetValidated && diagnostics.empty(); }
};

TopologicalMigrationResult planTopologicalSchemaConversion(
    Dialect source,
    Dialect target,
    const std::string &scriptSql,
    ConversionOptions options = {});

} // namespace quesail::sql::compiler
