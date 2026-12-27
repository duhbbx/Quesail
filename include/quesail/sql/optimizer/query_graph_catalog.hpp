// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/incremental.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/optimizer/compilation_cache.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace quesail::sql::optimizer {

struct CatalogDiffSummary {
  bool catalogContentChanged = false;
  bool fullReset = false;
  std::unordered_set<std::string> changedTables;   // normalized lowercase bare "t" and qualified "s.t" / "db.s.t"
  std::unordered_set<std::string> changedRoutines; // normalized lowercase bare "fn" and qualified "s.fn" / "db.s.fn"
  std::unordered_set<std::string> changedSchemas;  // normalized lowercase schema/database names
  std::size_t trackedTables = 0;
  std::size_t unchangedTables = 0;
};

/**
 * Normalizes a SQL identifier or qualified object name (stripping quotes and
 * whitespace, lowercasing ASCII) into all lookup forms: bare "t", "s.t",
 * "db.s.t" (and "db.t" when three parts are present? No, only contiguous
 * suffixes matching StatementDependencySet convention).
 */
std::vector<std::string> normalizeCatalogLookupKeys(std::string_view raw);

/**
 * Tracks per-table and per-routine schema fingerprints across catalog
 * snapshots so SqlQueryGraph can skip recomputation when catalogVersion bumps
 * with identical content (catalog early cutoff) or when only unrelated tables
 * changed (table-granular invalidation).
 */
class CatalogTableTracker {
public:
  static std::uint64_t hashTableSchema(const compiler::TableDefinition &table);
  static std::uint64_t hashRoutineSchema(const compiler::RoutineDefinition &routine);

  CatalogDiffSummary sync(std::uint64_t revision,
                          const compiler::CatalogSnapshot *catalog,
                          const compiler::NameResolutionContext &names);

  void invalidateObjects(std::uint64_t revision,
                         const std::vector<std::string> &objectNames);

  std::uint64_t effectiveCatalogChangeRev(
      const compiler::StatementDependencySet &deps) const;

  std::uint64_t latestCatalogChangeRev() const noexcept { return latestCatalogChangeRev_; }
  bool hasSnapshot() const noexcept { return hasSnapshot_; }

private:
  struct TrackedEntry {
    std::uint64_t schemaHash = 0;
    std::vector<std::string> lookupKeys;
    std::string schemaLower;
    std::string databaseLower;
  };

  bool hasSnapshot_ = false;
  bool hadCatalog_ = false;
  bool snapshotTruncated_ = false;
  compiler::Dialect lastDialect_ = compiler::Dialect::PostgreSQL;
  std::string lastDatabase_;
  std::string lastSchema_;
  std::vector<std::string> lastSearchPath_;
  bool hasSearchPath_ = false;

  std::uint64_t globalResetAt_ = 0;
  std::uint64_t latestCatalogChangeRev_ = 0;

  std::unordered_map<std::string, TrackedEntry> prevTables_;
  std::unordered_map<std::string, TrackedEntry> prevRoutines_;
  std::unordered_map<std::string, std::uint64_t> tableChangedAt_;
  std::unordered_map<std::string, std::uint64_t> routineChangedAt_;
  std::unordered_map<std::string, std::uint64_t> schemaChangedAt_;
};

/**
 * Extracts table/routine/schema dependencies for a document from its parsed
 * Green CST and SQL text (falling back to hasWildcard = true on syntax errors,
 * schema-mutating DDL, dynamic SQL, or ungrounded SELECT *).
 */
compiler::StatementDependencySet collectDocumentDependencies(
    const ScriptCacheAnalysis &analysis,
    const cst::GreenNode *cstRoot,
    std::string_view sql);

} // namespace quesail::sql::optimizer
