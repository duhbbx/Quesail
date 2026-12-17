#include "quesail/sql/compiler/incremental.hpp"
#include <algorithm>
#include <cctype>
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

std::string toLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input)
    out.push_back(static_cast<char>(std::tolower(ch)));
  return out;
}

std::string normalizeObjectToken(std::string_view raw) {
  std::string out;
  out.reserve(raw.size());
  std::size_t start = 0;
  while (start <= raw.size()) {
    const std::size_t dot = raw.find('.', start);
    std::string_view seg = dot == std::string_view::npos
                               ? raw.substr(start)
                               : raw.substr(start, dot - start);
    while (!seg.empty() && std::isspace(static_cast<unsigned char>(seg.front())))
      seg.remove_prefix(1);
    while (!seg.empty() && std::isspace(static_cast<unsigned char>(seg.back())))
      seg.remove_suffix(1);
    if (seg.size() >= 2 &&
        ((seg.front() == '"' && seg.back() == '"') ||
         (seg.front() == '`' && seg.back() == '`') ||
         (seg.front() == '[' && seg.back() == ']'))) {
      seg = seg.substr(1, seg.size() - 2);
    }
    if (!seg.empty()) {
      if (!out.empty())
        out.push_back('.');
      out += toLowerAscii(seg);
    }
    if (dot == std::string_view::npos)
      break;
    start = dot + 1;
  }
  return out;
}

void recordQualifiedName(const std::vector<std::string> &parts,
                         std::unordered_set<std::string> &targetSet,
                         std::unordered_set<std::string> &schemas) {
  std::vector<std::string> lowered;
  lowered.reserve(parts.size());
  for (const auto &part : parts) {
    const auto norm = toLowerAscii(part);
    if (!norm.empty())
      lowered.push_back(norm);
  }
  if (lowered.empty())
    return;
  targetSet.insert(lowered.back());
  if (lowered.size() >= 2) {
    const auto &schema = lowered[lowered.size() - 2];
    schemas.insert(schema);
    targetSet.insert(schema + "." + lowered.back());
  }
  if (lowered.size() >= 3) {
    std::string full;
    for (std::size_t i = 0; i < lowered.size(); ++i) {
      if (i > 0)
        full.push_back('.');
      full += lowered[i];
    }
    targetSet.insert(std::move(full));
  }
}

bool isSchemaMutatingStatement(StatementKind kind) {
  switch (kind) {
  case StatementKind::Create:
  case StatementKind::Alter:
  case StatementKind::Drop:
  case StatementKind::Truncate:
  case StatementKind::Rename:
  case StatementKind::Comment:
  case StatementKind::Trigger:
  case StatementKind::TriggerSet:
  case StatementKind::Package:
  case StatementKind::Role:
  case StatementKind::RowPolicy:
    return true;
  default:
    return false;
  }
}

} // namespace

StatementDependencySet extractStatementDependencies(const Compilation &compilation) {
  StatementDependencySet deps;
  if (!compilation.syntaxValid || compilation.model.queries.empty())
    deps.hasWildcard = !compilation.syntaxValid;

  if (!compilation.names.schema.empty())
    deps.schemas.insert(toLowerAscii(compilation.names.schema));

  std::unordered_set<std::string> localCtes;
  for (const auto &stmt : compilation.model.queries) {
    for (const auto &cte : stmt.ctes) {
      if (!cte.name.empty())
        localCtes.insert(toLowerAscii(cte.name));
    }
  }

  for (const auto &stmt : compilation.model.queries) {
    if (isSchemaMutatingStatement(stmt.kind))
      deps.hasWildcard = true;
    if (stmt.target && !stmt.target->name.empty())
      recordQualifiedName(stmt.target->name, deps.tables, deps.schemas);
    if (stmt.targetReference && !stmt.targetReference->name.empty())
      recordQualifiedName(stmt.targetReference->name, deps.tables, deps.schemas);
    for (const auto &tbl : stmt.tables) {
      if (tbl.pseudo || tbl.mysqlDual || tbl.sqlServerTableVariable ||
          tbl.query != 0 || tbl.workingTableOf != 0 || tbl.name.empty()) {
        continue;
      }
      if (tbl.name.size() == 1 && localCtes.count(toLowerAscii(tbl.name.front())))
        continue;
      recordQualifiedName(tbl.name, deps.tables, deps.schemas);
    }
    if (!stmt.routine.empty())
      recordQualifiedName(stmt.routine, deps.routines, deps.schemas);
    for (const auto &expr : stmt.expressions) {
      if ((expr.kind == ExprKind::Call || expr.routineResolved) && !expr.name.empty())
        recordQualifiedName(expr.name, deps.routines, deps.schemas);
    }
  }
  return deps;
}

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
  if (sql.size() > kMaxCacheableStatementBytes || maxEntries_ == 0 ||
      options.expectedTokensCursor.has_value()) {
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
      auto deps = extractStatementDependencies(*shared);
      const std::size_t approx = key.sql.size() + key.database.size() + key.schema.size() +
                                 shared->tokens.size() * 24 + 512;
      auto existing = index_.find(key);
      if (existing != index_.end()) {
        lru_.splice(lru_.begin(), lru_, existing->second);
        totalBytes_ -= existing->second->bytes;
        existing->second->compilation = shared;
        existing->second->dependencies = std::move(deps);
        existing->second->bytes = approx;
        totalBytes_ += approx;
      } else {
        lru_.push_front(Entry{std::move(key), shared, std::move(deps), approx});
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

std::size_t IncrementalCompileCache::invalidateObjects(const std::vector<std::string> &objectNames) {
  std::vector<std::string> targets;
  targets.reserve(objectNames.size() * 2);
  for (const auto &raw : objectNames) {
    const auto norm = normalizeObjectToken(raw);
    if (norm.empty())
      continue;
    targets.push_back(norm);
    const auto dot = norm.rfind('.');
    if (dot != std::string::npos && dot + 1 < norm.size())
      targets.push_back(norm.substr(dot + 1));
  }
  if (targets.empty())
    return 0;

  std::lock_guard<std::mutex> lock(mutex_);
  std::size_t evicted = 0;
  for (auto it = lru_.begin(); it != lru_.end();) {
    bool match = it->dependencies.hasWildcard;
    if (!match) {
      for (const auto &target : targets) {
        if (it->dependencies.tables.count(target) || it->dependencies.routines.count(target)) {
          match = true;
          break;
        }
      }
    }
    if (match) {
      totalBytes_ -= it->bytes;
      index_.erase(it->key);
      it = lru_.erase(it);
      ++evicted;
    } else {
      ++it;
    }
  }
  targetedInvalidations_ += evicted;
  return evicted;
}

std::size_t IncrementalCompileCache::invalidateSchema(std::string_view schemaName) {
  const auto target = normalizeObjectToken(schemaName);
  if (target.empty())
    return 0;

  std::lock_guard<std::mutex> lock(mutex_);
  std::size_t evicted = 0;
  for (auto it = lru_.begin(); it != lru_.end();) {
    const bool match = it->dependencies.hasWildcard ||
                       it->dependencies.schemas.count(target) > 0 ||
                       toLowerAscii(it->key.schema) == target;
    if (match) {
      totalBytes_ -= it->bytes;
      index_.erase(it->key);
      it = lru_.erase(it);
      ++evicted;
    } else {
      ++it;
    }
  }
  targetedInvalidations_ += evicted;
  return evicted;
}

void IncrementalCompileCache::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  lru_.clear();
  index_.clear();
  totalBytes_ = 0;
  hits_ = 0;
  misses_ = 0;
  targetedInvalidations_ = 0;
}

IncrementalCompileStats IncrementalCompileCache::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return IncrementalCompileStats{hits_, misses_, lru_.size(), totalBytes_, targetedInvalidations_};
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
