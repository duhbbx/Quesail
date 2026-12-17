#pragma once

#include "compiler.hpp"
#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

namespace quesail::sql::compiler {

struct IncrementalCompileStats {
  std::size_t hits = 0;
  std::size_t misses = 0;
  std::size_t entries = 0;
  std::size_t approxBytes = 0;
};

/**
 * Bounded, thread-safe LRU cache for statement-level incremental compilation.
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

  void invalidateCatalog(std::uint64_t newCatalogTag);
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
    std::size_t bytes = 0;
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
};

} // namespace quesail::sql::compiler
