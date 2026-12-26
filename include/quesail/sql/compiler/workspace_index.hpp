// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "language_options.hpp"
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler {

enum class WorkspaceDocKind { QueryTab, ScriptFile, DatabaseView, DatabaseRoutine, DatabaseTrigger };

enum class WorkspaceRefRole { Read, Write, DdlDefinition, ViewDependency };

struct WorkspaceReferenceHit {
  std::string uri;
  WorkspaceDocKind docKind = WorkspaceDocKind::QueryTab;
  WorkspaceRefRole role = WorkspaceRefRole::Read;
  SourceRange range{};
  std::string objectName;
  std::string columnName;
  std::string previewLine;
  bool quoted = false;
};

struct WorkspaceObjectMetadata {
  std::string schemaName;
  std::string objectName;
  std::string objectKind; // e.g. "view", "materializedview", "procedure", "function", "package", "trigger"
  std::string signature;
  std::string definition;
};

struct WorkspaceImpactReport {
  std::string targetObject;
  std::string targetColumn;
  std::size_t readCount = 0;
  std::size_t writeCount = 0;
  std::size_t ddlCount = 0;
  std::size_t viewDependencyCount = 0;
  std::size_t queryTabCount = 0;
  std::size_t scriptFileCount = 0;
  std::size_t viewCount = 0;
  std::size_t routineCount = 0;
  std::size_t triggerCount = 0;
  std::vector<std::string> affectedUris;
  std::vector<WorkspaceReferenceHit> hits;
};

struct WorkspaceFileEdit {
  std::string uri;
  Dialect dialect = Dialect::PostgreSQL;
  std::vector<TextEdit> edits;
};

struct WorkspaceRenamePlan {
  bool ok = false;
  std::string error;
  std::string oldName;
  std::string newName;
  std::vector<WorkspaceFileEdit> fileEdits;
  std::vector<std::string> conflicts;
  std::size_t totalReplacements = 0;
  bool hasConflicts() const noexcept { return !conflicts.empty(); }
};

struct WorkspaceStubRecord {
  std::string uri;
  WorkspaceDocKind docKind = WorkspaceDocKind::QueryTab;
  Dialect dialect = Dialect::PostgreSQL;
  SqlExtension extension = SqlExtension::None;
  std::uint64_t contentHash = 0;
  std::int64_t mtimeNs = 0;
  std::uint64_t byteSize = 0;
  WorkspaceObjectMetadata metadata;
  std::vector<WorkspaceReferenceHit> hits;
};

struct WorkspaceScanOptions {
  std::size_t maxFiles = 512;
  std::size_t maxFileBytes = 512 * 1024;
  std::size_t maxDepth = 8;
};

struct WorkspaceScanStats {
  std::size_t scannedFiles = 0;
  std::size_t reparsedFiles = 0;
  std::size_t cacheHitFiles = 0;
  std::size_t removedFiles = 0;
  std::size_t skippedFiles = 0;
};

struct ParallelIndexBatchItem {
  std::string uri;
  WorkspaceDocKind docKind = WorkspaceDocKind::ScriptFile;
  Dialect dialect = Dialect::PostgreSQL;
  std::string sql;
  LanguageOptions options = {};
  std::int64_t mtimeNs = 0;
  std::uint64_t byteSize = 0;
};

/**
 * Thread-safe, bounded workspace symbol stub index.
 * Aggregates lightweight table/view/routine/column references across open query tabs,
 * local .sql files, and loaded database object definitions using content-hash
 * incremental updates.
 */
class SqlWorkspaceStubIndex {
public:
  explicit SqlWorkspaceStubIndex(std::size_t maxDocuments = 512,
                                 std::size_t maxDocBytes = 512 * 1024);

  /// Returns true if the document was parsed/updated, false if skipped via unchanged hash or empty URI.
  bool upsertDocument(std::string uri,
                      WorkspaceDocKind docKind,
                      Dialect dialect,
                      std::string_view sql,
                      LanguageOptions options = {});

  /// Ingests or updates a live database object definition with explicit schema/name/kind/signature metadata.
  bool upsertDatabaseObject(std::string uri,
                            WorkspaceDocKind docKind,
                            Dialect dialect,
                            std::string_view sql,
                            WorkspaceObjectMetadata metadata,
                            LanguageOptions options = {});

  bool getRecord(std::string_view uri, WorkspaceStubRecord &out) const;

  void removeDocument(std::string_view uri);
  void clear();
  std::size_t documentCount() const;

  std::vector<std::string> declaredObjectNames(std::string_view uri) const;
  std::vector<std::string> affectedDocumentsForDeclarationChange(
      std::string_view changedUri,
      const std::vector<std::string> &previousDeclaredNames,
      const std::vector<std::string> &currentDeclaredNames) const;

  std::vector<WorkspaceReferenceHit> findUsages(std::string_view objectName,
                                                std::string_view columnName = {}) const;

  WorkspaceImpactReport analyzeImpact(std::string_view objectName,
                                      std::string_view columnName = {}) const;

  WorkspaceRenamePlan computeWorkspaceRename(std::string_view oldObjectName,
                                             std::string_view newObjectName) const;

  WorkspaceRenamePlan computeWorkspaceColumnRename(std::string_view objectName,
                                                   std::string_view oldColumnName,
                                                   std::string_view newColumnName) const;

  std::vector<WorkspaceStubRecord> exportRecords() const;
  void importRecords(std::vector<WorkspaceStubRecord> records);

  bool saveToFile(const std::string &filePath) const;
  bool loadFromFile(const std::string &filePath);

  WorkspaceScanStats scanDirectory(const std::string &rootDir,
                                   Dialect defaultDialect,
                                   WorkspaceScanOptions scanOpts = {},
                                   LanguageOptions langOpts = {});

  WorkspaceScanStats upsertDocumentsParallel(const std::vector<ParallelIndexBatchItem> &items,
                                             std::size_t workerCount = 0);

  WorkspaceScanStats indexDirectoryParallel(const std::string &rootPath,
                                            Dialect dialect,
                                            const LanguageOptions &options = {},
                                            const WorkspaceScanOptions &scanOptions = {},
                                            std::size_t workerCount = 0);

private:
  static std::uint64_t computeDocumentHash(std::string_view clampedSql,
                                           WorkspaceDocKind docKind,
                                           Dialect dialect,
                                           SqlExtension ext,
                                           const WorkspaceObjectMetadata &metadata);
  static std::vector<WorkspaceReferenceHit> parseDocumentHits(const std::string &uri,
                                                              WorkspaceDocKind docKind,
                                                              Dialect dialect,
                                                              const LanguageOptions &options,
                                                              std::string_view clampedSql);
  struct StubEntry {
    std::string uri;
    WorkspaceDocKind docKind = WorkspaceDocKind::QueryTab;
    Dialect dialect = Dialect::PostgreSQL;
    SqlExtension extension = SqlExtension::None;
    std::uint64_t contentHash = 0;
    std::int64_t mtimeNs = 0;
    std::uint64_t byteSize = 0;
    std::uint64_t stamp = 0;
    WorkspaceObjectMetadata metadata;
    std::vector<WorkspaceReferenceHit> hits;
  };

  std::size_t maxDocuments_;
  std::size_t maxDocBytes_;
  mutable std::mutex mutex_;
  std::unordered_map<std::string, StubEntry> docs_;
  std::uint64_t nextStamp_ = 1;
};

} // namespace quesail::sql::compiler
