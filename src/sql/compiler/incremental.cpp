#include "quesail/sql/compiler/incremental.hpp"
#include "quesail/sql/compiler/compiler.hpp"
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
    : maxEntries_(maxEntries),
      maxSourceBytes_(maxSourceBytes),
      greenCache_(std::make_shared<cst::GreenNodeCache>()),
      blockCache_(std::make_shared<cst::BlockGreenCache>()) {}

void IncrementalCompileCache::configureBlockCstCache(cst::GreenNodeCacheConfig nodeConfig,
                                                     cst::BlockGreenCacheConfig blockConfig) {
  std::lock_guard<std::mutex> lock(mutex_);
  greenCache_ = std::make_shared<cst::GreenNodeCache>(nodeConfig);
  blockCache_ = std::make_shared<cst::BlockGreenCache>(blockConfig);
  lastCstRoot_.reset();
  lastCstSql_.clear();
  lastBlockCstStats_ = {};
}

std::shared_ptr<cst::GreenNodeCache> IncrementalCompileCache::greenNodeCache() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return greenCache_;
}

std::shared_ptr<cst::BlockGreenCache> IncrementalCompileCache::blockGreenCache() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return blockCache_;
}

cst::BlockCstReuseStats IncrementalCompileCache::applySourceCstEdit(
    Dialect dialect,
    const std::string &oldSql,
    const std::string &newSql,
    const LanguageOptions &options,
    std::shared_ptr<const cst::GreenNode> *outGreen) {
  const cst::CstEditRange edit = cst::computeMinimalEditRange(oldSql, newSql);
  return applySourceCstEdit(dialect, oldSql, edit, options, outGreen);
}

cst::BlockCstReuseStats IncrementalCompileCache::applySourceCstEdit(
    Dialect dialect,
    const std::string &oldSql,
    const cst::CstEditRange &edit,
    const LanguageOptions &options,
    std::shared_ptr<const cst::GreenNode> *outGreen) {
  const std::size_t clampedBegin = std::min(edit.oldBegin, oldSql.size());
  const std::size_t clampedEnd = std::max(clampedBegin, std::min(edit.oldEnd, oldSql.size()));
  const std::string_view removedSpan(oldSql.data() + clampedBegin, clampedEnd - clampedBegin);
  const cst::CstEditRange minimized = cst::computeMinimalEditRange(removedSpan, edit.replacement);
  const cst::CstEditRange clamped{
      clampedBegin + minimized.oldBegin,
      clampedBegin + minimized.oldEnd,
      minimized.replacement};
  std::string newSql = oldSql;
  newSql.replace(clamped.oldBegin, clamped.oldEnd - clamped.oldBegin, clamped.replacement);
  const std::uint64_t digest = cst::detail::computeBlockContextDigest(dialect, options);

  std::shared_ptr<cst::GreenNodeCache> nodeCache;
  std::shared_ptr<cst::BlockGreenCache> blkCache;
  std::shared_ptr<const cst::GreenNode> prevRoot;
  bool canReusePrev = false;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!greenCache_) greenCache_ = std::make_shared<cst::GreenNodeCache>();
    if (!blockCache_) blockCache_ = std::make_shared<cst::BlockGreenCache>();
    nodeCache = greenCache_;
    blkCache = blockCache_;
    if (lastCstRoot_ && lastCstDialect_ == dialect &&
        lastCstContextDigest_ == digest && lastCstSql_ == oldSql) {
      prevRoot = lastCstRoot_;
      canReusePrev = true;
    }
  }

  std::shared_ptr<const cst::GreenNode> nextRoot;
  cst::BlockCstReuseStats st;

  if (!canReusePrev) {
    auto slice = cst::detail::parseIncrementalSlice(
        dialect, oldSql, options, nodeCache.get(), blkCache.get(), digest);
    std::vector<Diagnostic> initDiags;
    prevRoot = cst::detail::assembleIncrementalScriptRoot(
        std::move(slice.statements), std::move(slice.eofToken),
        std::move(slice.unattributedDiagnostics), initDiags);
  }

  if (oldSql == newSql && prevRoot) {
    nextRoot = prevRoot;
    const std::size_t totalNodes = cst::countGreenNodes(*nextRoot);
    st.totalGreenNodes = totalNodes;
    st.reusedGreenNodes = totalNodes;
    st.reparsedGreenNodes = 0;
    const auto blocks = cst::extractReusableCstBlocks(*nextRoot, newSql);
    st.totalBlocks = blocks.size();
    st.reusedBlocks = blocks.size();
  } else {
    std::string reason;
    const bool hazard = cst::detectBlockEditHazard(oldSql, newSql, clamped, &reason);
    if (!hazard && prevRoot) {
      std::vector<Diagnostic> nextDiags;
      if (cst::detail::tryBlockLevelIncrementalUpdate(
              dialect, options, digest, oldSql, newSql, clamped, prevRoot,
              nodeCache.get(), blkCache.get(), nextRoot, nextDiags, st) &&
          nextRoot && nextRoot->toText() == newSql) {
        st.totalGreenNodes = cst::countGreenNodes(*nextRoot);
        st.reusedGreenNodes = cst::countSharedGreenNodes(*prevRoot, *nextRoot);
        st.reparsedGreenNodes =
            st.totalGreenNodes >= st.reusedGreenNodes
                ? st.totalGreenNodes - st.reusedGreenNodes
                : 0;
      } else {
        reason = st.fallbackReason.empty() ? "incremental splice unavailable" : st.fallbackReason;
        nextRoot.reset();
      }
    }
    if (!nextRoot) {
      auto slice = cst::detail::parseIncrementalSlice(
          dialect, newSql, options, nodeCache.get(), blkCache.get(), digest);
      std::vector<Diagnostic> fullDiags;
      nextRoot = cst::detail::assembleIncrementalScriptRoot(
          std::move(slice.statements), std::move(slice.eofToken),
          std::move(slice.unattributedDiagnostics), fullDiags);
      const std::size_t totalNodes = nextRoot ? cst::countGreenNodes(*nextRoot) : 0;
      std::size_t blockCount = 0;
      if (nextRoot) {
        for (const auto &c : nextRoot->children) {
          if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(c)) ++blockCount;
        }
      }
      st = {};
      st.totalGreenNodes = totalNodes;
      st.reusedGreenNodes = 0;
      st.reparsedGreenNodes = totalNodes;
      st.totalBlocks = blockCount;
      st.reusedBlocks = 0;
      st.reparsedBlocks = blockCount;
      st.fellBackToFullReparse = true;
      st.fallbackReason = reason.empty() ? "full reparse" : std::move(reason);
    }
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    lastCstSql_ = std::move(newSql);
    lastCstDialect_ = dialect;
    lastCstContextDigest_ = digest;
    lastCstRoot_ = nextRoot;
    lastBlockCstStats_ = st;
  }
  if (outGreen) *outGreen = std::move(nextRoot);
  return st;
}

cst::BlockCstReuseStats IncrementalCompileCache::lastBlockCstStats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return lastBlockCstStats_;
}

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
      const std::size_t dIdx = static_cast<std::size_t>(it->second->minDependencyDurability);
      if (it->second->verifiedAt >= durabilityRevision_[dIdx]) {
        ++durabilityFastSkips_;
      }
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
      const InputDurability dur =
          (deps.tables.empty() && deps.routines.empty() && !deps.hasWildcard)
              ? InputDurability::High
              : (catalog ? InputDurability::Medium : InputDurability::Low);
      const std::size_t approx = key.sql.size() + key.database.size() + key.schema.size() +
                                 shared->tokens.size() * 24 + 512;
      auto existing = index_.find(key);
      if (existing != index_.end()) {
        lru_.splice(lru_.begin(), lru_, existing->second);
        totalBytes_ -= existing->second->bytes;
        existing->second->compilation = shared;
        existing->second->dependencies = std::move(deps);
        existing->second->bytes = approx;
        existing->second->verifiedAt = revision_;
        existing->second->minDependencyDurability = dur;
        totalBytes_ += approx;
      } else {
        lru_.push_front(Entry{std::move(key), shared, std::move(deps), approx, revision_, dur});
        index_.emplace(lru_.front().key, lru_.begin());
        totalBytes_ += approx;
      }
      evictIfNeeded();
    }
  }

  return shared;
}

std::uint64_t IncrementalCompileCache::currentRevision() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return revision_;
}

std::uint64_t IncrementalCompileCache::bumpDurability(InputDurability durability) {
  std::lock_guard<std::mutex> lock(mutex_);
  ++revision_;
  const std::size_t maxIdx = static_cast<std::size_t>(durability);
  for (std::size_t i = 0; i <= maxIdx && i < durabilityRevision_.size(); ++i) {
    durabilityRevision_[i] = revision_;
  }
  return revision_;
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
  earlyCutoffHits_ = 0;
  earlyCutoffMisses_ = 0;
  durabilityFastSkips_ = 0;
  revision_ = 1;
  durabilityRevision_ = {1, 1, 1};
  producerSignatures_.clear();
  if (greenCache_) greenCache_->clear();
  if (blockCache_) blockCache_->clear();
  lastCstRoot_.reset();
  lastCstSql_.clear();
  lastBlockCstStats_ = {};
}

namespace {

std::uint64_t fnv1aUpdate(std::uint64_t h, std::string_view s) noexcept {
  for (unsigned char b : s) {
    h ^= b;
    h *= 1099511628211ULL;
  }
  return h;
}

std::uint64_t fnv1aUpdateByte(std::uint64_t h, std::uint8_t b) noexcept {
  h ^= b;
  h *= 1099511628211ULL;
  return h;
}

std::uint64_t hashQueryOutputSignature(const ModelProgram &model,
                                       const ModelStatement &stmt,
                                       std::vector<std::string> *colsOut,
                                       std::vector<TypeFamily> *typesOut) {
  std::uint64_t h = 14695981039346656037ULL;
  for (const auto &proj : stmt.projections) {
    std::string label = proj.alias;
    if (label.empty() && proj.expression != 0 && proj.expression < stmt.expressions.size()) {
      const auto &ex = stmt.expressions[proj.expression];
      if (!ex.name.empty()) label = ex.name.back();
      else label = ex.value;
    }
    const std::string low = toLowerAscii(label);
    h = fnv1aUpdate(h, low);
    h = fnv1aUpdateByte(h, 0x1F);
    TypeFamily fam = TypeFamily::Unknown;
    Nullability nul = Nullability::Unknown;
    if (proj.expression != 0 && proj.expression < stmt.expressions.size()) {
      const auto &st = model.types.get(stmt.expressions[proj.expression].sqlType);
      fam = st.family;
      nul = st.nullability;
    }
    h = fnv1aUpdateByte(h, static_cast<std::uint8_t>(fam));
    h = fnv1aUpdateByte(h, static_cast<std::uint8_t>(nul));
    h = fnv1aUpdateByte(h, 0x1E);
    if (colsOut) colsOut->push_back(low);
    if (typesOut) typesOut->push_back(fam);
  }
  return h;
}

} // namespace

StatementSignature computeStatementSignature(const Compilation &compilation) {
  StatementSignature sig;
  if (!compilation.syntaxValid || compilation.model.queries.empty()) {
    return sig;
  }
  const auto &root = compilation.model.queries.front();
  sig.outputSchemaHash =
      hashQueryOutputSignature(compilation.model, root, &sig.outputColumns, &sig.outputTypes);
  for (const auto &cte : root.ctes) {
    if (cte.query > 0 && cte.query <= compilation.model.queries.size()) {
      const auto &cteStmt = compilation.model.queries[cte.query - 1];
      sig.cteSignatureHashes[toLowerAscii(cte.name)] =
          hashQueryOutputSignature(compilation.model, cteStmt, nullptr, nullptr);
    }
  }
  sig.valid = true;
  return sig;
}

EarlyCutoffUpdateResult IncrementalCompileCache::updateProducerAndCheckCutoff(
    const std::string &producerName,
    Dialect dialect,
    const std::string &newProducerSql,
    const LanguageOptions &options,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    std::uint64_t catalogTag) {
  EarlyCutoffUpdateResult res;
  (void)catalogTag;
  auto comp = compile(dialect, newProducerSql, options, catalog, names);
  if (!comp) return res;
  auto owned = std::shared_ptr<const Compilation>(std::move(comp));
  res.producerCompilation = owned;

  const auto sig = computeStatementSignature(*owned);
  if (!sig.valid) {
    res.invalidatedDependents = invalidateObjects({producerName});
    std::lock_guard<std::mutex> lock(mutex_);
    ++earlyCutoffMisses_;
    return res;
  }

  const std::string norm = normalizeObjectToken(producerName);
  std::string bare = norm;
  if (const auto dot = norm.rfind('.'); dot != std::string::npos && dot + 1 < norm.size()) {
    bare = norm.substr(dot + 1);
  }

  bool unchanged = false;
  std::size_t dependents = 0;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = producerSignatures_.find(norm);
    if (it != producerSignatures_.end() && it->second == sig.outputSchemaHash) {
      unchanged = true;
      ++earlyCutoffHits_;
      for (const auto &entry : lru_) {
        if (entry.dependencies.tables.count(norm) || entry.dependencies.tables.count(bare) ||
            entry.dependencies.routines.count(norm) || entry.dependencies.routines.count(bare)) {
          ++dependents;
        }
      }
    } else {
      producerSignatures_[norm] = sig.outputSchemaHash;
      if (it != producerSignatures_.end()) {
        ++earlyCutoffMisses_;
      }
    }
  }

  res.signatureUnchanged = unchanged;
  if (unchanged) {
    res.preservedDependents = dependents;
  } else {
    res.invalidatedDependents = invalidateObjects({producerName});
  }
  return res;
}

IncrementalCompileStats IncrementalCompileCache::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return IncrementalCompileStats{hits_,
                                 misses_,
                                 lru_.size(),
                                 totalBytes_,
                                 targetedInvalidations_,
                                 lastBlockCstStats_.reusedGreenNodes,
                                 lastBlockCstStats_.totalGreenNodes,
                                 lastBlockCstStats_.reusedBlocks,
                                 lastBlockCstStats_.reparsedBlocks,
                                 earlyCutoffHits_,
                                 earlyCutoffMisses_,
                                 durabilityFastSkips_};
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
