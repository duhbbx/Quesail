#pragma once

#include "catalog.hpp"
#include "compiler.hpp"
#include "workspace_index.hpp"
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class RefactoringKind {
  ExtractCte,
  InlineCte,
  QualifyColumns,
  ImplicitJoinToExplicitJoin,
  InToExists,
  SafeRenameSymbol
};

enum class RefactoringConflictSeverity {
  Warning,
  Blocking
};

struct RefactoringConflict {
  RefactoringConflictSeverity severity = RefactoringConflictSeverity::Warning;
  std::string code;
  std::string message;
  SourceRange range{};
  std::string uri;
};

struct RefactoringFileEdit {
  std::string uri;
  std::vector<TextEdit> edits;
  std::string previewBefore;
  std::string previewAfter;
};

struct RefactoringPlan {
  RefactoringKind kind = RefactoringKind::ExtractCte;
  std::string id;
  std::string title;
  bool applicable = false;
  bool safeToApply = false;
  std::vector<RefactoringConflict> conflicts;
  std::vector<RefactoringFileEdit> fileEdits;
  std::vector<std::string> ddlStatements;
};

enum class RenameTargetKind {
  Auto,
  Cte,
  Alias,
  Parameter,
  Table,
  Column,
  View,
  Routine
};

struct RefactoringRequest {
  Dialect dialect = Dialect::PostgreSQL;
  SqlExtension extension = SqlExtension::None;
  RefactoringKind kind = RefactoringKind::ExtractCte;
  RenameTargetKind renameTarget = RenameTargetKind::Auto;
  std::string uri = "file:///current.sql";
  std::string source;
  SourceRange selection{};
  std::string schemaName;
  std::string objectName;
  std::string columnName;
  std::string newName;
};

std::vector<RefactoringPlan> discoverRefactorings(const RefactoringRequest &request,
                                                  const CatalogSnapshot *catalog = nullptr,
                                                  const SqlWorkspaceStubIndex *workspaceIndex = nullptr,
                                                  const NameResolutionContext &names = {});

RefactoringPlan planRefactoring(const RefactoringRequest &request,
                                const CatalogSnapshot *catalog = nullptr,
                                const SqlWorkspaceStubIndex *workspaceIndex = nullptr,
                                const NameResolutionContext &names = {});

} // namespace quesail::sql::compiler
