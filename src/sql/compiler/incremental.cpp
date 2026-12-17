#include "quesail/sql/compiler/incremental.hpp"
#include <algorithm>
#include <tuple>

namespace quesail::sql::compiler {
namespace {

constexpr std::size_t kMaxCacheableStatementBytes = 256 * 1024;

void hashCombine(std::size_t &seed, std::size_t value) noexcept {
  seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
}

bool wasInterruptedOrLimited(const Compilation &comp) {
  return std::any_of(comp.diagnostics.begin(), comp.diagnostics.end(), [](const Diagnostic &d) {
    return d.code == DiagnosticCode::Stopped || d.code == DiagnosticCode::ResourceLimit;
  });
}

} // namespace

bool IncrementalCompileCache::Key::operator==(const Key &other) const {
  return dialect == other.dialect && extension == other.extension &&
         versions == other.versions &&
         unreferencedOutputLimit == other.unreferencedOutputLimit &&
         calciteExtensions == other.calciteExtensions &&
         mysqlAnsiQuotes == other.mysqlAnsiQuotes &&
         mysqlNoBackslashEscapes == other.mysqlNoBackslashEscapes &&
         mysqlPipesAsConcat == other.mysqlPipesAsConcat &&
         describeSelectArity == other.describeSelectArity &&
         describeQueryOutput == other.describeQueryOutput &&
         sqlServerQuotedIdentifier == other.sqlServerQuotedIdentifier &&
         catalogTag == other.catalogTag &&
         nameDialect == other.nameDialect &&
         database == other.database &&
         schema == other.schema &&
         sql == other.sql;
}

std::size_t IncrementalCompileCache::KeyHash::operator()(const Key &k) const noexcept {
  std::size_t h = static_cast<std::size_t>(k.dialect);
  hashCombine(h, static_cast<std::size_t>(k.extension));
  hashCombine(h, k.unreferencedOutputLimit);
  hashCombine(h, static_cast<std::size_t>(k.calciteExtensions));
  hashCombine(h, static_cast<std::size_t>(k.mysqlAnsiQuotes));
  hashCombine(h, static_cast<std::size_t>(k.mysqlNoBackslashEscapes));
  hashCombine(h, static_cast<std::size_t>(k.mysqlPipesAsConcat));
  hashCombine(h, static_cast<std::size_t>(k.describeSelectArity));
  hashCombine(h, static_cast<std::size_t>(k.describeQueryOutput));
  hashCombine(h, static_cast<std::size_t>(k.sqlServerQuotedIdentifier));
  hashCombine(h, static_cast<std::size_t>(k.catalogTag));
  hashCombine(h, static_cast<std::size_t>(k.nameDialect));
  hashCombine(h, std::hash<std::string>{}(k.database));
  hashCombine(h, std::hash<std::string>{}(k.schema));
  hashCombine(h, std::hash<std::string>{}(k.sql));
  return h;
}

IncrementalCompileCache::IncrementalCompileCache(std::size_t maxEntries,
                                                 std::size_t maxSourceBytes)
    : maxEntries_(maxEntries), maxSourceBytes_(maxSourceBytes) {}

std::shared_ptr<const Compilation> IncrementalCompileCache::compileStatement(
    Dialect dialect,
    const std::string &sql,
    const LanguageOptions &options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    std::uint64_t catalogTag,
    const std::string &file) {
  if (sql.size() > kMaxCacheableStatementBytes || maxEntries_ == 0) {
    auto compiled = compile(dialect, sql, options, catalog, names, file);
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++misses_;
    }
    return std::shared_ptr<const Compilation>(std::move(compiled));
  }

  Key key;
  key.dialect = dialect;
  key.extension = options.extension;
  key.versions = static_cast<const ServerVersionOptions &>(options);
  key.unreferencedOutputLimit = options.unreferencedOutputLimit;
  key.calciteExtensions = options.calciteExtensions;
  key.mysqlAnsiQuotes = options.mysqlAnsiQuotes;
  key.mysqlNoBackslashEscapes = options.mysqlNoBackslashEscapes;
  key.mysqlPipesAsConcat = options.mysqlPipesAsConcat;
  key.describeSelectArity = options.describeSelectArity;
  key.describeQueryOutput = options.describeQueryOutput;
  key.sqlServerQuotedIdentifier = options.sqlServerQuotedIdentifier;
  key.catalogTag = catalog ? catalogTag : 0;
  key.nameDialect = names.dialect;
  key.database = names.database;
  key.schema = names.schema;
  key.sql = sql;

  {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = index_.find(key);
    if (it != index_.end()) {
      lru_.splice(lru_.begin(), lru_, it->second);
      ++hits_;
      return it->second->compilation;
    }
  }

  auto compiled = compile(dialect, sql, options, catalog, names, file);
  std::shared_ptr<const Compilation> shared(std::move(compiled));

  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++misses_;
    if (shared && !wasInterruptedOrLimited(*shared)) {
      const std::size_t approx = key.sql.size() + key.database.size() + key.schema.size() +
                                 shared->tokens.size() * 24 + 512;
      auto existing = index_.find(key);
      if (existing != index_.end()) {
        lru_.splice(lru_.begin(), lru_, existing->second);
        totalBytes_ -= existing->second->bytes;
        existing->second->compilation = shared;
        existing->second->bytes = approx;
        totalBytes_ += approx;
      } else {
        lru_.push_front(Entry{std::move(key), shared, approx});
        index_.emplace(lru_.front().key, lru_.begin());
        totalBytes_ += approx;
      }
      evictIfNeeded();
    }
  }

  return shared;
}

void IncrementalCompileCache::invalidateCatalog(std::uint64_t newCatalogTag) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (auto it = lru_.begin(); it != lru_.end();) {
    if (it->key.catalogTag != 0 && it->key.catalogTag != newCatalogTag) {
      totalBytes_ -= it->bytes;
      index_.erase(it->key);
      it = lru_.erase(it);
    } else {
      ++it;
    }
  }
}

void IncrementalCompileCache::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  lru_.clear();
  index_.clear();
  totalBytes_ = 0;
  hits_ = 0;
  misses_ = 0;
}

IncrementalCompileStats IncrementalCompileCache::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return IncrementalCompileStats{hits_, misses_, lru_.size(), totalBytes_};
}

void IncrementalCompileCache::evictIfNeeded() {
  while (!lru_.empty() &&
         (lru_.size() > maxEntries_ || totalBytes_ > maxSourceBytes_)) {
    auto last = std::prev(lru_.end());
    totalBytes_ -= last->bytes;
    index_.erase(last->key);
    lru_.pop_back();
  }
}

} // namespace quesail::sql::compiler
