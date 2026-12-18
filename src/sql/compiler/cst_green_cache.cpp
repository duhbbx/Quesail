#include "quesail/sql/cst/green_cache.hpp"

namespace quesail::sql::cst {
namespace {

std::uint64_t fnv1aHashBytes(std::uint64_t seed, std::string_view bytes) {
  for (unsigned char b : bytes) {
    seed ^= b;
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::uint64_t fnv1aHashU64(std::uint64_t seed, std::uint64_t value) {
  for (int i = 0; i < 8; ++i) {
    seed ^= static_cast<unsigned char>((value >> (i * 8)) & 0xffU);
    seed *= 1099511628211ULL;
  }
  return seed;
}

std::uint64_t computeTokenHash(SyntaxKind kind,
                               compiler::TokenKind tokenKind,
                               std::string_view text,
                               std::string_view value,
                               const std::vector<GreenTrivia> &leadingTrivia,
                               const std::vector<GreenTrivia> &trailingTrivia,
                               bool hasError) {
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(kind));
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(tokenKind));
  h = fnv1aHashU64(h, hasError ? 1ULL : 0ULL);
  h = fnv1aHashU64(h, text.size());
  h = fnv1aHashBytes(h, text);
  h = fnv1aHashU64(h, value.size());
  h = fnv1aHashBytes(h, value);
  h = fnv1aHashU64(h, leadingTrivia.size());
  for (const auto &t : leadingTrivia) {
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(t.kind));
    h = fnv1aHashU64(h, t.text.size());
    h = fnv1aHashBytes(h, t.text);
  }
  h = fnv1aHashU64(h, trailingTrivia.size());
  for (const auto &t : trailingTrivia) {
    h = fnv1aHashU64(h, static_cast<std::uint64_t>(t.kind));
    h = fnv1aHashU64(h, t.text.size());
    h = fnv1aHashBytes(h, t.text);
  }
  return h;
}

bool triviaListEqual(const std::vector<GreenTrivia> &a, const std::vector<GreenTrivia> &b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].kind != b[i].kind || a[i].text != b[i].text) return false;
  }
  return true;
}

bool tokensEqual(const GreenToken &a,
                 SyntaxKind kind,
                 compiler::TokenKind tokenKind,
                 std::string_view text,
                 std::string_view value,
                 const std::vector<GreenTrivia> &leadingTrivia,
                 const std::vector<GreenTrivia> &trailingTrivia,
                 bool hasError) {
  return a.kind == kind && a.tokenKind == tokenKind && a.hasError == hasError &&
         a.text == text && a.value == value &&
         triviaListEqual(a.leadingTrivia, leadingTrivia) &&
         triviaListEqual(a.trailingTrivia, trailingTrivia);
}

bool tokenStructurallyEqual(const GreenToken &a, const GreenToken &b) {
  if (&a == &b) return true;
  if (a.contentHash != b.contentHash) return false;
  return tokensEqual(a, b.kind, b.tokenKind, b.text, b.value, b.leadingTrivia, b.trailingTrivia,
                     b.hasError);
}

bool nodeStructurallyEqual(const GreenNode &a, const GreenNode &b) {
  if (&a == &b) return true;
  if (a.contentHash != b.contentHash || a.kind != b.kind || a.widthBytes != b.widthBytes ||
      a.hasErrors != b.hasErrors || a.endsWithSemicolon != b.endsWithSemicolon ||
      a.cleanBoundary != b.cleanBoundary || a.children.size() != b.children.size() ||
      !a.diagnostics.empty() || !b.diagnostics.empty()) {
    return false;
  }
  for (std::size_t i = 0; i < a.children.size(); ++i) {
    if (a.children[i].index() != b.children[i].index()) return false;
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(a.children[i])) {
      const auto &t1 = std::get<std::shared_ptr<const GreenToken>>(a.children[i]);
      const auto &t2 = std::get<std::shared_ptr<const GreenToken>>(b.children[i]);
      if (t1.get() == t2.get()) continue;
      if (!t1 || !t2 || !tokenStructurallyEqual(*t1, *t2)) return false;
    } else {
      const auto &n1 = std::get<std::shared_ptr<const GreenNode>>(a.children[i]);
      const auto &n2 = std::get<std::shared_ptr<const GreenNode>>(b.children[i]);
      if (n1.get() == n2.get()) continue;
      if (!n1 || !n2 || !nodeStructurallyEqual(*n1, *n2)) return false;
    }
  }
  return true;
}

bool nodesEqual(const GreenNode &existing,
                SyntaxKind kind,
                const std::vector<GreenNode::Child> &children,
                bool effectiveHasErrors,
                bool endsWithSemicolon,
                bool cleanBoundary,
                std::uint64_t expectedHash) {
  if (existing.contentHash != expectedHash || existing.kind != kind ||
      existing.hasErrors != effectiveHasErrors ||
      existing.endsWithSemicolon != endsWithSemicolon ||
      existing.cleanBoundary != cleanBoundary || !existing.diagnostics.empty() ||
      existing.children.size() != children.size()) {
    return false;
  }
  for (std::size_t i = 0; i < children.size(); ++i) {
    if (existing.children[i].index() != children[i].index()) return false;
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(children[i])) {
      const auto &t1 = std::get<std::shared_ptr<const GreenToken>>(existing.children[i]);
      const auto &t2 = std::get<std::shared_ptr<const GreenToken>>(children[i]);
      if (t1.get() == t2.get()) continue;
      if (!t1 || !t2 || !tokenStructurallyEqual(*t1, *t2)) return false;
    } else {
      const auto &n1 = std::get<std::shared_ptr<const GreenNode>>(existing.children[i]);
      const auto &n2 = std::get<std::shared_ptr<const GreenNode>>(children[i]);
      if (n1.get() == n2.get()) continue;
      if (!n1 || !n2 || !nodeStructurallyEqual(*n1, *n2)) return false;
    }
  }
  return true;
}

} // namespace

StringInterner::StringInterner(StringInternerConfig config) : config_(config) {}

SymbolId StringInterner::intern(std::string_view text) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (text.size() > config_.maxStringBytes) {
    ++stats_.bypassed;
    return kInvalidSymbol;
  }
  const auto it = index_.find(text);
  if (it != index_.end()) {
    ++stats_.hits;
    return it->second;
  }
  if (storage_.size() >= config_.maxEntries || stats_.totalBytes + text.size() > config_.maxBytes) {
    ++stats_.bypassed;
    return kInvalidSymbol;
  }
  storage_.emplace_back(text);
  const SymbolId id = static_cast<SymbolId>(storage_.size());
  index_.emplace(std::string_view(storage_.back()), id);
  stats_.entries = storage_.size();
  stats_.totalBytes += text.size();
  ++stats_.misses;
  return id;
}

std::optional<SymbolId> StringInterner::lookup(std::string_view text) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = index_.find(text);
  if (it == index_.end()) return std::nullopt;
  return it->second;
}

std::string_view StringInterner::resolve(SymbolId id) const {
  std::lock_guard<std::mutex> lock(mutex_);
  if (id == kInvalidSymbol || id > storage_.size()) return {};
  return storage_[id - 1];
}

StringInternerStats StringInterner::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return stats_;
}

void StringInterner::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  index_.clear();
  storage_.clear();
  stats_ = {};
}

GreenNodeCache::GreenNodeCache(GreenNodeCacheConfig config)
    : config_(config), interner_(config.interner) {}

std::shared_ptr<const GreenToken> GreenNodeCache::internToken(
    SyntaxKind kind,
    compiler::TokenKind tokenKind,
    std::string_view text,
    std::string_view value,
    std::vector<GreenTrivia> leadingTrivia,
    std::vector<GreenTrivia> trailingTrivia,
    bool hasError) {
  std::size_t totalWidth = text.size();
  for (const auto &t : leadingTrivia) totalWidth += t.widthBytes();
  for (const auto &t : trailingTrivia) totalWidth += t.widthBytes();

  const SymbolId textSym = interner_.intern(text);
  const SymbolId valueSym = value.empty() ? kInvalidSymbol : interner_.intern(value);

  if (totalWidth <= config_.maxCachedTokenBytes) {
    const std::uint64_t hash =
        computeTokenHash(kind, tokenKind, text, value, leadingTrivia, trailingTrivia, hasError);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = tokenBuckets_.find(hash);
    if (it != tokenBuckets_.end()) {
      for (const auto &existing : it->second) {
        if (tokensEqual(*existing, kind, tokenKind, text, value, leadingTrivia, trailingTrivia,
                        hasError)) {
          ++stats_.tokenHits;
          return existing;
        }
      }
    }

    auto created = GreenToken::make(kind, tokenKind, std::string(text), std::string(value),
                                    std::move(leadingTrivia), std::move(trailingTrivia), hasError,
                                    textSym, valueSym);
    if (stats_.cachedTokens < config_.maxTokens) {
      tokenBuckets_[hash].push_back(created);
      ++stats_.cachedTokens;
      ++stats_.tokenMisses;
    } else {
      ++stats_.tokenBypassed;
    }
    return created;
  }

  {
    std::lock_guard<std::mutex> lock(mutex_);
    ++stats_.tokenBypassed;
  }
  return GreenToken::make(kind, tokenKind, std::string(text), std::string(value),
                          std::move(leadingTrivia), std::move(trailingTrivia), hasError, textSym,
                          valueSym);
}

std::shared_ptr<const GreenNode> GreenNodeCache::internNode(
    SyntaxKind kind,
    std::vector<GreenNode::Child> children,
    std::vector<compiler::Diagnostic> diagnostics,
    bool hasErrors,
    bool endsWithSemicolon,
    bool cleanBoundary) {
  const bool eligible = kind != SyntaxKind::Script && diagnostics.empty() &&
                        children.size() <= config_.maxCachedNodeChildren;
  if (!eligible) {
    {
      std::lock_guard<std::mutex> lock(mutex_);
      ++stats_.nodeBypassed;
    }
    return GreenNode::make(kind, std::move(children), std::move(diagnostics), hasErrors,
                           endsWithSemicolon, cleanBoundary);
  }

  bool err = hasErrors;
  std::uint64_t h = 14695981039346656037ULL;
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(kind));
  for (const auto &c : children) {
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
      const auto &tok = std::get<std::shared_ptr<const GreenToken>>(c);
      if (tok->hasError) err = true;
      h = fnv1aHashU64(h, 0ULL);
      h = fnv1aHashU64(h, tok->contentHash);
    } else {
      const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c);
      if (sub->hasErrors) err = true;
      h = fnv1aHashU64(h, 1ULL);
      h = fnv1aHashU64(h, sub->contentHash);
    }
  }
  const std::uint64_t flags = (err ? 1ULL : 0ULL) |
                              ((endsWithSemicolon ? 1ULL : 0ULL) << 1) |
                              ((cleanBoundary ? 1ULL : 0ULL) << 2);
  h = fnv1aHashU64(h, flags);

  {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = nodeBuckets_.find(h);
    if (it != nodeBuckets_.end()) {
      for (const auto &existing : it->second) {
        if (nodesEqual(*existing, kind, children, err, endsWithSemicolon, cleanBoundary, h)) {
          ++stats_.nodeHits;
          return existing;
        }
      }
    }

    auto created = GreenNode::make(kind, std::move(children), {}, err, endsWithSemicolon,
                                   cleanBoundary);
    if (stats_.cachedNodes < config_.maxNodes) {
      nodeBuckets_[h].push_back(created);
      ++stats_.cachedNodes;
      ++stats_.nodeMisses;
    } else {
      ++stats_.nodeBypassed;
    }
    return created;
  }
}

GreenCacheStats GreenNodeCache::stats() const {
  GreenCacheStats copy;
  {
    std::lock_guard<std::mutex> lock(mutex_);
    copy = stats_;
  }
  copy.interner = interner_.stats();
  return copy;
}

void GreenNodeCache::clear() {
  {
    std::lock_guard<std::mutex> lock(mutex_);
    tokenBuckets_.clear();
    nodeBuckets_.clear();
    stats_ = {};
  }
  interner_.clear();
}

} // namespace quesail::sql::cst
