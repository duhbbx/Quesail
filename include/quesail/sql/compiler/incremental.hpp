// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "compilation.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler {

struct StatementDependencySet {
  std::unordered_set<std::string> tables;   // normalized lowercase bare "t" and qualified "s.t" / "db.s.t"
  std::unordered_set<std::string> routines; // normalized lowercase bare "fn" and qualified "s.fn"
  std::unordered_set<std::string> schemas;  // normalized lowercase schema/database qualifiers
  bool hasWildcard = false;                 // true if dynamic/unresolved/DDL or wildcard catalog dependency
};

StatementDependencySet extractStatementDependencies(const Compilation &compilation);

enum class InputDurability : std::uint8_t {
  Low = 0,    // Editor SQL text buffers (frequently mutated)
  Medium = 1, // Catalog / schema metadata snapshots
  High = 2    // DialectSpec / language options (rarely mutated)
};

struct IncrementalCompileStats {
  std::size_t hits = 0;
  std::size_t misses = 0;
  std::size_t entries = 0;
  std::size_t approxBytes = 0;
  std::size_t targetedInvalidations = 0;
  std::size_t reusedGreenNodes = 0;
  std::size_t totalGreenNodes = 0;
  std::size_t reusedBlocks = 0;
  std::size_t reparsedBlocks = 0;
  std::size_t earlyCutoffHits = 0;
  std::size_t earlyCutoffMisses = 0;
  std::size_t durabilityFastSkips = 0;
};

struct StatementSignature {
  std::uint64_t outputSchemaHash = 0;
  std::vector<std::string> outputColumns;
  std::vector<TypeFamily> outputTypes;
  std::unordered_map<std::string, std::uint64_t> cteSignatureHashes;
  bool valid = false;
};

StatementSignature computeStatementSignature(const Compilation &compilation);

struct EarlyCutoffUpdateResult {
  std::shared_ptr<const Compilation> producerCompilation;
  bool signatureUnchanged = false;
  std::size_t preservedDependents = 0;
  std::size_t invalidatedDependents = 0;
};

/**
 * Bounded, thread-safe LRU cache for statement-level incremental compilation
 * and sub-statement block-level incremental CST reuse.
 * Keys incorporate dialect, language options, unreferenced-output limit, catalog
 * generation tag, schema context, and statement SQL text.
 */
class IncrementalCompileCache {
public:
  explicit IncrementalCompileCache(std::size_t maxEntries = 256,
                                   std::size_t maxSourceBytes = 8 * 1024 * 1024);

  std::shared_ptr<const Compilation> compileStatement(
      Dialect dialect,
      const std::string &sql,
      const LanguageOptions &options = {},
      const CatalogSnapshot *catalog = nullptr,
      const NameResolutionContext &names = {},
      std::uint64_t catalogTag = 0,
      const std::string &file = "<input>");

  void configureBlockCstCache(cst::GreenNodeCacheConfig nodeConfig,
                              cst::BlockGreenCacheConfig blockConfig = {});
  std::shared_ptr<cst::GreenNodeCache> greenNodeCache() const;
  std::shared_ptr<cst::BlockGreenCache> blockGreenCache() const;

  /**
   * Applies a block-level incremental CST update from oldSql to newSql using
   * bounded shared green/block caches. Computes the minimal edit range
   * automatically and guarantees exact equivalence with parseSqlCst.
   */
  cst::BlockCstReuseStats applySourceCstEdit(
      Dialect dialect,
      const std::string &oldSql,
      const std::string &newSql,
      const LanguageOptions &options = {},
      std::shared_ptr<const cst::GreenNode> *outGreen = nullptr);

  cst::BlockCstReuseStats applySourceCstEdit(
      Dialect dialect,
      const std::string &oldSql,
      const cst::CstEditRange &edit,
      const LanguageOptions &options = {},
      std::shared_ptr<const cst::GreenNode> *outGreen = nullptr);

  cst::BlockCstReuseStats lastBlockCstStats() const;

  std::uint64_t currentRevision() const;
  std::uint64_t bumpDurability(InputDurability durability);
  void invalidateCatalog(std::uint64_t newCatalogTag);
  std::size_t invalidateObjects(const std::vector<std::string> &objectNames);
  std::size_t invalidateSchema(std::string_view schemaName);
  EarlyCutoffUpdateResult updateProducerAndCheckCutoff(
      const std::string &producerName,
      Dialect dialect,
      const std::string &newProducerSql,
      const LanguageOptions &options = {},
      const CatalogSnapshot *catalog = nullptr,
      const NameResolutionContext &names = {},
      std::uint64_t catalogTag = 0);
  void clear();
  IncrementalCompileStats stats() const;

private:
  struct Key {
    Dialect dialect = Dialect::PostgreSQL;
    SqlExtension extension = SqlExtension::None;
    ServerVersionOptions versions;
    std::size_t unreferencedOutputLimit = 0;
    bool calciteExtensions = false;
    bool mysqlAnsiQuotes = false;
    bool mysqlNoBackslashEscapes = false;
    bool mysqlPipesAsConcat = false;
    bool describeSelectArity = false;
    bool describeQueryOutput = false;
    bool sqlServerQuotedIdentifier = true;
    std::uint64_t catalogTag = 0;
    Dialect nameDialect = Dialect::PostgreSQL;
    std::string database;
    std::string schema;
    std::string sql;

    bool operator==(const Key &other) const;
  };

  struct KeyHash {
    std::size_t operator()(const Key &k) const noexcept;
  };

  struct Entry {
    Key key;
    std::shared_ptr<const Compilation> compilation;
    StatementDependencySet dependencies;
    std::size_t bytes = 0;
    std::uint64_t verifiedAt = 0;
    InputDurability minDependencyDurability = InputDurability::Low;
  };

  void evictIfNeeded();

  std::size_t maxEntries_ = 256;
  std::size_t maxSourceBytes_ = 8 * 1024 * 1024;
  mutable std::mutex mutex_;
  std::list<Entry> lru_;
  std::unordered_map<Key, std::list<Entry>::iterator, KeyHash> index_;
  std::size_t totalBytes_ = 0;
  std::size_t hits_ = 0;
  std::size_t misses_ = 0;
  std::size_t targetedInvalidations_ = 0;
  std::size_t earlyCutoffHits_ = 0;
  std::size_t earlyCutoffMisses_ = 0;
  std::size_t durabilityFastSkips_ = 0;
  std::uint64_t revision_ = 1;
  std::array<std::uint64_t, 3> durabilityRevision_{1, 1, 1};
  std::unordered_map<std::string, std::uint64_t> producerSignatures_;
  std::shared_ptr<cst::GreenNodeCache> greenCache_;
  std::shared_ptr<cst::BlockGreenCache> blockCache_;
  std::string lastCstSql_;
  Dialect lastCstDialect_ = {};
  std::uint64_t lastCstContextDigest_ = 0;
  std::shared_ptr<const cst::GreenNode> lastCstRoot_;
  cst::BlockCstReuseStats lastBlockCstStats_;
};

} // namespace quesail::sql::compiler
