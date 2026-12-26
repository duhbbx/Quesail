// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "dialect_kind.hpp"
#include "workspace_index.hpp"
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class SchemaMigrationKind {
  RenameTable,
  RenameColumn,
  DropColumn
};

struct SchemaMigrationRequest {
  Dialect dialect = Dialect::PostgreSQL;
  SqlExtension extension = SqlExtension::None;
  SchemaMigrationKind kind = SchemaMigrationKind::RenameTable;
  std::string schemaName;
  std::string tableName;
  std::string columnName;
  std::string newName;
  bool wrapInTransaction = true;
  bool includeDependentViewDrafts = true;
  bool emitExecutableCascadeDdl = true;
};

enum class MigrationConflictSeverity {
  Safe,
  Warning,
  Blocking
};

struct MigrationImpactSummary {
  std::size_t scriptFileCount = 0;
  std::size_t queryTabCount = 0;
  std::size_t viewCount = 0;
  std::size_t routineCount = 0;
  std::size_t triggerCount = 0;
};

struct MigrationStep {
  std::size_t order = 0;
  std::string objectKind; // "table", "foreign_key", "view", "routine", "trigger"
  std::string uri;
  std::string objectName;
  std::string statement;
  MigrationConflictSeverity severity = MigrationConflictSeverity::Safe;
  std::string note;
};

struct SchemaMigrationPlan {
  bool safeToApply = false;
  std::string migrationSql;
  std::vector<std::string> warnings;
  std::vector<std::string> blockingErrors;
  std::vector<std::string> dependentViews;
  std::vector<std::string> dependentRoutines;
  std::vector<std::string> dependentTriggers;
  std::vector<std::string> dependentForeignKeys;
  std::vector<std::string> affectedUris;
  std::vector<std::string> cascadeDropStatements;
  std::vector<std::string> cascadeRecreateStatements;
  std::vector<std::string> rewrittenObjectStatements;
  MigrationImpactSummary impactSummary{};
  std::vector<MigrationStep> orderedSteps;
};

SchemaMigrationPlan planSchemaMigration(const SchemaMigrationRequest &request,
                                        const CatalogSnapshot *catalog = nullptr,
                                        const SqlWorkspaceStubIndex *workspaceIndex = nullptr,
                                        const NameResolutionContext &nameContext = {});

} // namespace quesail::sql::compiler
