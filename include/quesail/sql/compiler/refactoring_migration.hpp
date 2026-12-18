#pragma once

#include "catalog.hpp"
#include "dialect.hpp"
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

struct SchemaMigrationPlan {
  bool safeToApply = false;
  std::string migrationSql;
  std::vector<std::string> warnings;
  std::vector<std::string> blockingErrors;
  std::vector<std::string> dependentViews;
  std::vector<std::string> dependentForeignKeys;
  std::vector<std::string> affectedUris;
  std::vector<std::string> cascadeDropStatements;
  std::vector<std::string> cascadeRecreateStatements;
};

SchemaMigrationPlan planSchemaMigration(const SchemaMigrationRequest &request,
                                        const CatalogSnapshot *catalog = nullptr,
                                        const SqlWorkspaceStubIndex *workspaceIndex = nullptr,
                                        const NameResolutionContext &nameContext = {});

} // namespace quesail::sql::compiler
