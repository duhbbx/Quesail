// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "workspace_index.hpp"
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler {

enum class LineageSourceKind {
  DatabaseView,
  MaterializedView,
  DatabaseRoutine,
  DatabaseTrigger,
  DatabaseEvent,
  GitSqlFile,
  MyBatisMapperXml,
  MigrationSql,
  QueryTab
};

enum class ColumnSchemaChangeKind {
  Rename,
  Drop,
  NarrowTypeOrLength
};

struct LineageColumnKey {
  std::string schema;
  std::string objectName;
  std::string columnName;

  LineageColumnKey normalized() const;
  bool equalsNormalized(const LineageColumnKey &other) const;
  bool operator==(const LineageColumnKey &other) const;
  bool operator!=(const LineageColumnKey &other) const { return !(*this == other); }
  std::size_t hash() const noexcept;
  std::string format() const;
};

struct LineageColumnKeyHash {
  std::size_t operator()(const LineageColumnKey &key) const noexcept { return key.hash(); }
};

struct PersistentLineageEdge {
  LineageColumnKey from;
  LineageColumnKey to;
  std::string uri;
  LineageSourceKind sourceKind = LineageSourceKind::GitSqlFile;
  std::string transform;
  SourceRange range{};
};

struct XmlSqlFragment {
  std::string id;
  std::string tag;
  std::size_t bodyOffset = 0;
  std::string normalizedSql;
};

struct LineageDocumentRecord {
  std::string uri;
  LineageSourceKind sourceKind = LineageSourceKind::GitSqlFile;
  Dialect dialect = Dialect::PostgreSQL;
  std::uint64_t contentHash = 0;
  std::int64_t mtimeNs = 0;
  std::vector<PersistentLineageEdge> edges;
  std::vector<WorkspaceReferenceHit> references;
  std::string definedObjectSchema;
  std::string definedObjectName;
};

struct LineageScanStats {
  std::size_t scannedFiles = 0;
  std::size_t updatedFiles = 0;
  std::size_t skippedUnchanged = 0;
  std::size_t xmlFragmentsExtracted = 0;
  std::size_t totalEdges = 0;
};

struct ColumnImpactPath {
  std::vector<LineageColumnKey> chain;
  std::string uri;
  LineageSourceKind sourceKind = LineageSourceKind::GitSqlFile;
  SourceRange range{};
  std::string snippet;
};

struct ColumnImpactGraphReport {
  LineageColumnKey target;
  ColumnSchemaChangeKind changeKind = ColumnSchemaChangeKind::Rename;
  std::string proposedNewName;
  std::size_t viewCount = 0;
  std::size_t materializedViewCount = 0;
  std::size_t routineCount = 0;
  std::size_t triggerCount = 0;
  std::size_t eventCount = 0;
  std::size_t repoSqlFileCount = 0;
  std::size_t mapperXmlFileCount = 0;
  std::size_t migrationFileCount = 0;
  std::size_t queryTabCount = 0;
  std::vector<ColumnImpactPath> impactPaths;
  std::vector<std::string> affectedUris;
  WorkspaceRenamePlan renamePlan;
};

const char *lineageSourceKindName(LineageSourceKind kind) noexcept;
std::optional<LineageSourceKind> parseLineageSourceKind(std::string_view name) noexcept;
const char *columnSchemaChangeKindName(ColumnSchemaChangeKind kind) noexcept;
std::optional<ColumnSchemaChangeKind> parseColumnSchemaChangeKind(std::string_view name) noexcept;

/**
 * Persistent, thread-safe column-level lineage & cross-file reference index.
 * Indexes database object DDLs, local/Git SQL scripts, migration scripts,
 * MyBatis mapper XML files (with exact byte-offset alignment), and query tabs.
 */
class PersistentLineageIndex {
public:
  PersistentLineageIndex() = default;

  bool upsertDocument(const std::string &uri,
                      LineageSourceKind sourceKind,
                      Dialect dialect,
                      std::string_view content,
                      std::int64_t mtimeNs = 0);

  bool removeDocument(std::string_view uri);
  void clear();

  static std::vector<XmlSqlFragment> extractSqlFragmentsFromMapperXml(std::string_view xmlContent);

  LineageScanStats scanDirectoryIncremental(const std::string &rootDir,
                                            Dialect defaultDialect = Dialect::PostgreSQL,
                                            const WorkspaceScanOptions &options = {});

  bool saveSnapshot(const std::string &filePath) const;
  bool loadSnapshot(const std::string &filePath);

  ColumnImpactGraphReport analyzeColumnImpact(std::string_view schema,
                                              std::string_view table,
                                              std::string_view column,
                                              ColumnSchemaChangeKind changeKind,
                                              std::string_view proposedNewName = "") const;

  static bool applyCrossFileRenamePlan(const WorkspaceRenamePlan &plan,
                                       bool dryRun,
                                       std::vector<std::string> *modifiedFilesOut = nullptr,
                                       std::string *errorOut = nullptr);

  std::size_t documentCount() const;
  std::size_t edgeCount() const;
  bool hasDocument(std::string_view uri) const;
  std::optional<LineageDocumentRecord> getDocument(std::string_view uri) const;

private:
  static std::uint64_t computeHash(LineageSourceKind sourceKind,
                                   Dialect dialect,
                                   std::string_view content);
  static LineageDocumentRecord buildRecord(const std::string &uri,
                                           LineageSourceKind sourceKind,
                                           Dialect dialect,
                                           std::string_view content,
                                           std::int64_t mtimeNs,
                                           std::uint64_t contentHash,
                                           std::size_t *xmlFragmentCountOut = nullptr);

  mutable std::mutex mutex_;
  std::unordered_map<std::string, LineageDocumentRecord> docs_;
};

} // namespace quesail::sql::compiler
