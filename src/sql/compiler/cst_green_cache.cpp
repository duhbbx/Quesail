#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/green_arena.hpp"
#include <algorithm>
#include <unordered_set>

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

std::size_t estimateTokenBytes(std::string_view text,
                               std::string_view value,
                               const std::vector<GreenTrivia> &leadingTrivia,
                               const std::vector<GreenTrivia> &trailingTrivia) {
  std::size_t bytes = sizeof(GreenToken) + text.size() + value.size();
  for (const auto &t : leadingTrivia) bytes += sizeof(GreenTrivia) + t.text.size();
  for (const auto &t : trailingTrivia) bytes += sizeof(GreenTrivia) + t.text.size();
  return bytes;
}

std::size_t estimateNodeBytes(const std::vector<GreenNode::Child> &children) {
  return sizeof(GreenNode) + children.size() * sizeof(GreenNode::Child);
}

std::size_t estimateBlockEntryBytes(std::string_view sourceSlice, const GreenNode &node) {
  std::size_t bytes = sourceSlice.size() + sizeof(GreenNode) + node.children.size() * sizeof(GreenNode::Child);
  for (const auto &c : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
        bytes += sizeof(GreenNode) + sub->children.size() * sizeof(GreenNode::Child);
      }
    } else if (const auto &tok = std::get<std::shared_ptr<const GreenToken>>(c)) {
      bytes += sizeof(GreenToken) + tok->widthBytes();
    }
  }
  return bytes;
}

bool isUtf8Continuation(unsigned char b) noexcept {
  return (b & 0xc0u) == 0x80u;
}

bool diagnosticsEqual(const std::vector<compiler::Diagnostic> &a,
                      const std::vector<compiler::Diagnostic> &b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (a[i].code != b[i].code || a[i].severity != b[i].severity ||
        a[i].range.begin != b[i].range.begin || a[i].range.end != b[i].range.end ||
        a[i].message != b[i].message || a[i].expected != b[i].expected ||
        a[i].found != b[i].found || a[i].ruleId != b[i].ruleId) {
      return false;
    }
  }
  return true;
}

std::size_t countGreenNodesImpl(const GreenNode &node) {
  std::size_t count = 1;
  for (const auto &c : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
        count += countGreenNodesImpl(*sub);
      }
    }
  }
  return count;
}

void collectGreenNodePtrs(const GreenNode &node,
                          std::unordered_set<const GreenNode *> &out) {
  out.insert(&node);
  for (const auto &c : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
        collectGreenNodePtrs(*sub, out);
      }
    }
  }
}

std::size_t countSharedImpl(const GreenNode &node,
                            const std::unordered_set<const GreenNode *> &prevPtrs) {
  std::size_t shared = prevPtrs.count(&node) > 0 ? 1 : 0;
  for (const auto &c : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c)) {
        shared += countSharedImpl(*sub, prevPtrs);
      }
    }
  }
  return shared;
}

std::uint64_t hashSlice(std::string_view s) {
  return fnv1aHashBytes(fnv1aHashU64(14695981039346656037ULL, s.size()), s);
}

template <typename MapT, typename KeyT, typename IterT>
void eraseIteratorFromBucket(MapT &buckets, const KeyT &key, IterT target) {
  auto bIt = buckets.find(key);
  if (bIt == buckets.end()) return;
  auto &vec = bIt->second;
  for (std::size_t i = 0; i < vec.size(); ++i) {
    if (vec[i] == target) {
      vec[i] = vec.back();
      vec.pop_back();
      break;
    }
  }
  if (vec.empty()) buckets.erase(bIt);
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

void GreenNodeCache::evictTokensLocked() {
  while (!tokenLru_.empty() &&
         (stats_.cachedTokens > config_.maxTokens ||
          stats_.cachedTokenBytes + stats_.cachedNodeBytes > config_.maxBytes)) {
    auto last = std::prev(tokenLru_.end());
    eraseIteratorFromBucket(tokenBuckets_, last->hash, last);
    stats_.cachedTokenBytes -= std::min(stats_.cachedTokenBytes, last->bytes);
    if (stats_.cachedTokens > 0) --stats_.cachedTokens;
    ++stats_.tokenEvictions;
    tokenLru_.pop_back();
  }
  while (!nodeLru_.empty() &&
         stats_.cachedTokenBytes + stats_.cachedNodeBytes > config_.maxBytes) {
    auto last = std::prev(nodeLru_.end());
    eraseIteratorFromBucket(nodeBuckets_, last->hash, last);
    stats_.cachedNodeBytes -= std::min(stats_.cachedNodeBytes, last->bytes);
    if (stats_.cachedNodes > 0) --stats_.cachedNodes;
    ++stats_.nodeEvictions;
    nodeLru_.pop_back();
  }
}

void GreenNodeCache::evictNodesLocked() {
  while (!nodeLru_.empty() &&
         (stats_.cachedNodes > config_.maxNodes ||
          stats_.cachedTokenBytes + stats_.cachedNodeBytes > config_.maxBytes)) {
    auto last = std::prev(nodeLru_.end());
    eraseIteratorFromBucket(nodeBuckets_, last->hash, last);
    stats_.cachedNodeBytes -= std::min(stats_.cachedNodeBytes, last->bytes);
    if (stats_.cachedNodes > 0) --stats_.cachedNodes;
    ++stats_.nodeEvictions;
    nodeLru_.pop_back();
  }
  while (!tokenLru_.empty() &&
         stats_.cachedTokenBytes + stats_.cachedNodeBytes > config_.maxBytes) {
    auto last = std::prev(tokenLru_.end());
    eraseIteratorFromBucket(tokenBuckets_, last->hash, last);
    stats_.cachedTokenBytes -= std::min(stats_.cachedTokenBytes, last->bytes);
    if (stats_.cachedTokens > 0) --stats_.cachedTokens;
    ++stats_.tokenEvictions;
    tokenLru_.pop_back();
  }
}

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
  const std::size_t entryBytes = estimateTokenBytes(text, value, leadingTrivia, trailingTrivia);

  if (totalWidth <= config_.maxCachedTokenBytes && config_.maxTokens > 0 &&
      entryBytes <= config_.maxBytes) {
    const std::uint64_t hash =
        computeTokenHash(kind, tokenKind, text, value, leadingTrivia, trailingTrivia, hasError);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = tokenBuckets_.find(hash);
    if (it != tokenBuckets_.end()) {
      for (const auto &listIt : it->second) {
        if (tokensEqual(*listIt->token, kind, tokenKind, text, value, leadingTrivia,
                        trailingTrivia, hasError)) {
          tokenLru_.splice(tokenLru_.begin(), tokenLru_, listIt);
          ++stats_.tokenHits;
          return listIt->token;
        }
      }
    }

    auto created = GreenToken::make(kind, tokenKind, std::string(text), std::string(value),
                                    std::move(leadingTrivia), std::move(trailingTrivia), hasError,
                                    textSym, valueSym);
    tokenLru_.push_front(TokenEntry{hash, entryBytes, created});
    tokenBuckets_[hash].push_back(tokenLru_.begin());
    ++stats_.cachedTokens;
    stats_.cachedTokenBytes += entryBytes;
    ++stats_.tokenMisses;
    evictTokensLocked();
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
  const std::size_t entryBytes = estimateNodeBytes(children);
  const bool eligible = kind != SyntaxKind::Script && diagnostics.empty() &&
                        children.size() <= config_.maxCachedNodeChildren &&
                        config_.maxNodes > 0 && entryBytes <= config_.maxBytes;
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
      for (const auto &listIt : it->second) {
        if (nodesEqual(*listIt->node, kind, children, err, endsWithSemicolon, cleanBoundary, h)) {
          nodeLru_.splice(nodeLru_.begin(), nodeLru_, listIt);
          ++stats_.nodeHits;
          return listIt->node;
        }
      }
    }

    auto created = GreenNode::make(kind, std::move(children), {}, err, endsWithSemicolon,
                                   cleanBoundary);
    nodeLru_.push_front(NodeEntry{h, entryBytes, created});
    nodeBuckets_[h].push_back(nodeLru_.begin());
    ++stats_.cachedNodes;
    stats_.cachedNodeBytes += entryBytes;
    ++stats_.nodeMisses;
    evictNodesLocked();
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
    tokenLru_.clear();
    nodeLru_.clear();
    tokenBuckets_.clear();
    nodeBuckets_.clear();
    stats_ = {};
  }
  interner_.clear();
}

CstEditRange computeMinimalEditRange(std::string_view oldText, std::string_view newText) {
  const std::size_t minLen = std::min(oldText.size(), newText.size());
  std::size_t prefix = 0;
  while (prefix < minLen && oldText[prefix] == newText[prefix]) {
    ++prefix;
  }
  // Avoid splitting a multi-byte UTF-8 sequence at the prefix boundary.
  while (prefix > 0 && prefix < oldText.size() && prefix < newText.size() &&
         (isUtf8Continuation(static_cast<unsigned char>(oldText[prefix])) ||
          isUtf8Continuation(static_cast<unsigned char>(newText[prefix])))) {
    --prefix;
  }

  std::size_t suffix = 0;
  while (suffix < oldText.size() - prefix &&
         suffix < newText.size() - prefix &&
         oldText[oldText.size() - 1 - suffix] == newText[newText.size() - 1 - suffix]) {
    ++suffix;
  }
  // Avoid splitting a multi-byte UTF-8 sequence at the suffix boundary.
  while (suffix > 0 &&
         (isUtf8Continuation(static_cast<unsigned char>(oldText[oldText.size() - suffix])) ||
          isUtf8Continuation(static_cast<unsigned char>(newText[newText.size() - suffix])))) {
    --suffix;
  }

  CstEditRange edit;
  edit.oldBegin = prefix;
  edit.oldEnd = oldText.size() - suffix;
  edit.replacement.assign(newText.substr(prefix, newText.size() - prefix - suffix));
  return edit;
}

std::size_t BlockGreenCache::KeyHash::operator()(const Key &k) const noexcept {
  std::uint64_t h = fnv1aHashU64(14695981039346656037ULL, k.contextDigest);
  h = fnv1aHashU64(h, k.sourceHash);
  h = fnv1aHashU64(h, static_cast<std::uint64_t>(k.kind));
  return static_cast<std::size_t>(h);
}

BlockGreenCache::BlockGreenCache(BlockGreenCacheConfig config)
    : config_(config),
      coldStore_(std::make_unique<CompactGreenStore>(
          std::max<std::size_t>(64, config.maxEntries * 4))) {}

BlockGreenCache::~BlockGreenCache() = default;

namespace {
std::uint64_t coldStoreKey(const BlockGreenCacheConfig &cfg,
                           std::uint64_t contextDigest,
                           CstBlockKind kind,
                           std::uint64_t sourceHash) noexcept {
  (void)cfg;
  std::uint64_t h = contextDigest ^ (sourceHash * 1099511628211ULL);
  h ^= static_cast<std::uint64_t>(kind) * 0x9e3779b97f4a7c15ULL;
  return h;
}
} // namespace

void BlockGreenCache::evictLocked() {
  while (!lru_.empty() &&
         (stats_.entries > config_.maxEntries || stats_.approxBytes > config_.maxBytes)) {
    auto last = std::prev(lru_.end());
    if (coldStore_ && last->node) {
      const std::uint64_t ck =
          coldStoreKey(config_, last->key.contextDigest, last->key.kind, last->key.sourceHash);
      if (coldStore_->pack(ck, *last->node)) {
        const auto cst = coldStore_->stats();
        stats_.coldCompactedBlocks = cst.packedBlocks;
        stats_.coldArenaBytes = cst.arenaBytes;
      }
    }
    eraseIteratorFromBucket(buckets_, last->key, last);
    stats_.approxBytes -= std::min(stats_.approxBytes, last->approxBytes);
    if (stats_.entries > 0) --stats_.entries;
    ++stats_.evictions;
    lru_.pop_back();
  }
}

std::shared_ptr<const GreenNode> BlockGreenCache::lookup(std::uint64_t contextDigest,
                                                         CstBlockKind kind,
                                                         std::string_view sourceSlice) {
  if (config_.maxEntries == 0 || config_.maxBytes == 0 || sourceSlice.empty()) return nullptr;
  const std::uint64_t sh = hashSlice(sourceSlice);
  const Key key{contextDigest, sh, kind};
  std::lock_guard<std::mutex> lock(mutex_);
  auto bIt = buckets_.find(key);
  if (bIt != buckets_.end()) {
    for (const auto &listIt : bIt->second) {
      if (listIt->sourceText == sourceSlice) {
        lru_.splice(lru_.begin(), lru_, listIt);
        ++stats_.hits;
        return listIt->node;
      }
    }
  }
  if (coldStore_) {
    const std::uint64_t ck = coldStoreKey(config_, contextDigest, kind, sh);
    if (coldStore_->contains(ck) && coldStore_->reconstructText(ck) == sourceSlice) {
      auto unpacked = coldStore_->unpack(ck);
      if (unpacked) {
        ++stats_.coldHits;
        ++stats_.hits;
        const std::size_t entryBytes = estimateBlockEntryBytes(sourceSlice, *unpacked);
        if (entryBytes <= config_.maxBytes) {
          lru_.push_front(Entry{key, std::string(sourceSlice), unpacked, entryBytes});
          buckets_[key].push_back(lru_.begin());
          ++stats_.entries;
          stats_.approxBytes += entryBytes;
          evictLocked();
        }
        return unpacked;
      }
    }
  }
  ++stats_.misses;
  return nullptr;
}

void BlockGreenCache::insert(std::uint64_t contextDigest,
                             CstBlockKind kind,
                             std::string_view sourceSlice,
                             std::shared_ptr<const GreenNode> node) {
  if (!node || config_.maxEntries == 0 || config_.maxBytes == 0 || sourceSlice.empty()) return;
  const std::size_t entryBytes = estimateBlockEntryBytes(sourceSlice, *node);
  if (entryBytes > config_.maxBytes) return;

  const Key key{contextDigest, hashSlice(sourceSlice), kind};
  std::lock_guard<std::mutex> lock(mutex_);
  auto bIt = buckets_.find(key);
  if (bIt != buckets_.end()) {
    for (const auto &listIt : bIt->second) {
      if (listIt->sourceText == sourceSlice) {
        stats_.approxBytes -= std::min(stats_.approxBytes, listIt->approxBytes);
        listIt->node = std::move(node);
        listIt->approxBytes = entryBytes;
        stats_.approxBytes += entryBytes;
        lru_.splice(lru_.begin(), lru_, listIt);
        evictLocked();
        return;
      }
    }
  }

  lru_.push_front(Entry{key, std::string(sourceSlice), std::move(node), entryBytes});
  buckets_[key].push_back(lru_.begin());
  ++stats_.entries;
  stats_.approxBytes += entryBytes;
  evictLocked();
}

std::size_t BlockGreenCache::invalidateByText(std::string_view sourceSlice) {
  if (sourceSlice.empty()) return 0;
  const std::uint64_t h = hashSlice(sourceSlice);
  std::lock_guard<std::mutex> lock(mutex_);
  std::size_t removed = 0;
  for (auto it = lru_.begin(); it != lru_.end();) {
    if (it->key.sourceHash == h && it->sourceText == sourceSlice) {
      auto bIt = buckets_.find(it->key);
      if (bIt != buckets_.end()) {
        auto &vec = bIt->second;
        for (std::size_t i = 0; i < vec.size(); ++i) {
          if (vec[i] == it) {
            vec[i] = vec.back();
            vec.pop_back();
            break;
          }
        }
        if (vec.empty()) buckets_.erase(bIt);
      }
      stats_.approxBytes -= std::min(stats_.approxBytes, it->approxBytes);
      if (stats_.entries > 0) --stats_.entries;
      ++stats_.invalidated;
      ++removed;
      it = lru_.erase(it);
    } else {
      ++it;
    }
  }
  return removed;
}

void BlockGreenCache::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  lru_.clear();
  buckets_.clear();
  if (coldStore_) coldStore_->clear();
  stats_ = {};
}

BlockGreenCacheStats BlockGreenCache::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return stats_;
}

std::size_t countGreenNodes(const GreenNode &root) {
  return countGreenNodesImpl(root);
}

std::size_t countSharedGreenNodes(const GreenNode &prevRoot, const GreenNode &nextRoot) {
  std::unordered_set<const GreenNode *> prevPtrs;
  collectGreenNodePtrs(prevRoot, prevPtrs);
  return countSharedImpl(nextRoot, prevPtrs);
}

bool greenTokensEqual(const GreenToken &a, const GreenToken &b) {
  if (&a == &b) return true;
  if (a.contentHash != b.contentHash) return false;
  return tokensEqual(a, b.kind, b.tokenKind, b.text, b.value, b.leadingTrivia, b.trailingTrivia,
                     b.hasError);
}

bool greenNodesEqual(const GreenNode &a, const GreenNode &b) {
  if (&a == &b) return true;
  if (a.contentHash != b.contentHash || a.kind != b.kind || a.widthBytes != b.widthBytes ||
      a.hasErrors != b.hasErrors || a.endsWithSemicolon != b.endsWithSemicolon ||
      a.cleanBoundary != b.cleanBoundary || a.children.size() != b.children.size() ||
      !diagnosticsEqual(a.diagnostics, b.diagnostics)) {
    return false;
  }
  for (std::size_t i = 0; i < a.children.size(); ++i) {
    if (a.children[i].index() != b.children[i].index()) return false;
    if (std::holds_alternative<std::shared_ptr<const GreenToken>>(a.children[i])) {
      const auto &t1 = std::get<std::shared_ptr<const GreenToken>>(a.children[i]);
      const auto &t2 = std::get<std::shared_ptr<const GreenToken>>(b.children[i]);
      if (t1.get() == t2.get()) continue;
      if (!t1 || !t2 || !greenTokensEqual(*t1, *t2)) return false;
    } else {
      const auto &n1 = std::get<std::shared_ptr<const GreenNode>>(a.children[i]);
      const auto &n2 = std::get<std::shared_ptr<const GreenNode>>(b.children[i]);
      if (n1.get() == n2.get()) continue;
      if (!n1 || !n2 || !greenNodesEqual(*n1, *n2)) return false;
    }
  }
  return true;
}

IncrementalBlockCstEngine::IncrementalBlockCstEngine(
    compiler::Dialect dialect,
    std::string initialSql,
    compiler::LanguageOptions options,
    GreenNodeCacheConfig nodeCacheConfig,
    BlockGreenCacheConfig blockCacheConfig)
    : dialect_(dialect),
      options_(std::move(options)),
      contextDigest_(detail::computeBlockContextDigest(dialect_, options_)),
      nodeCache_(std::make_shared<GreenNodeCache>(nodeCacheConfig)),
      blockCache_(std::make_shared<BlockGreenCache>(blockCacheConfig)) {
  reset(std::move(initialSql));
}

void IncrementalBlockCstEngine::reset(std::string sql) {
  text_ = std::move(sql);
  auto slice = detail::parseIncrementalSlice(
      dialect_, text_, options_, nodeCache_.get(), blockCache_.get(), contextDigest_);
  green_ = detail::assembleIncrementalScriptRoot(
      std::move(slice.statements), std::move(slice.eofToken),
      std::move(slice.unattributedDiagnostics), diagnostics_);
  const std::size_t totalNodes = green_ ? countGreenNodes(*green_) : 0;
  std::size_t stmtCount = 0;
  if (green_) {
    for (const auto &c : green_->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) ++stmtCount;
    }
  }
  stats_ = {};
  stats_.totalGreenNodes = totalNodes;
  stats_.reparsedGreenNodes = totalNodes;
  stats_.totalBlocks = stmtCount;
  stats_.reparsedBlocks = stmtCount;
}

BlockCstReuseStats IncrementalBlockCstEngine::applyEdit(std::size_t oldBegin,
                                                        std::size_t oldEnd,
                                                        std::string replacement) {
  return applyEdit(CstEditRange{oldBegin, oldEnd, std::move(replacement)});
}

BlockCstReuseStats IncrementalBlockCstEngine::applyEdit(const CstEditRange &edit) {
  const std::size_t clampedBegin = std::min(edit.oldBegin, text_.size());
  const std::size_t clampedEnd = std::max(clampedBegin, std::min(edit.oldEnd, text_.size()));
  const std::string_view removedSpan(text_.data() + clampedBegin, clampedEnd - clampedBegin);
  const CstEditRange minimized = computeMinimalEditRange(removedSpan, edit.replacement);
  const CstEditRange clamped{
      clampedBegin + minimized.oldBegin,
      clampedBegin + minimized.oldEnd,
      minimized.replacement};

  const std::string oldText = text_;
  std::string newText = oldText;
  newText.replace(clamped.oldBegin, clamped.oldEnd - clamped.oldBegin, clamped.replacement);

  if (oldText == newText && green_) {
    const std::size_t totalNodes = countGreenNodes(*green_);
    stats_ = {};
    stats_.totalGreenNodes = totalNodes;
    stats_.reusedGreenNodes = totalNodes;
    stats_.reparsedGreenNodes = 0;
    const auto blocks = extractReusableCstBlocks(*green_, text_);
    stats_.totalBlocks = blocks.size();
    stats_.reusedBlocks = blocks.size();
    return stats_;
  }

  std::string hazardReason;
  bool hasHazard = detectBlockEditHazard(oldText, newText, clamped, &hazardReason);
  if (hasHazard && hazardReason == "comment boundary modified" &&
      clamped.oldBegin == oldText.size() && clamped.oldEnd == oldText.size() &&
      clamped.replacement.find("--") != std::string::npos &&
      clamped.replacement.find("/*") == std::string::npos &&
      clamped.replacement.find("*/") == std::string::npos &&
      clamped.replacement.find("//") == std::string::npos &&
      green_ && !oldText.empty() && oldText.find_last_of(';') != std::string::npos) {
    // Pure trailing line-comment append after the final statement cannot alter prior tokens.
    hasHazard = false;
    hazardReason.clear();
  }
  if (!hasHazard && green_) {
    std::shared_ptr<const GreenNode> nextRoot;
    std::vector<compiler::Diagnostic> nextDiags;
    BlockCstReuseStats attemptStats;
    if (detail::tryBlockLevelIncrementalUpdate(
            dialect_, options_, contextDigest_, oldText, newText, clamped, green_,
            nodeCache_.get(), blockCache_.get(), nextRoot, nextDiags, attemptStats) &&
        nextRoot && nextRoot->toText() == newText) {
      attemptStats.totalGreenNodes = countGreenNodes(*nextRoot);
      attemptStats.reusedGreenNodes = countSharedGreenNodes(*green_, *nextRoot);
      attemptStats.reparsedGreenNodes =
          attemptStats.totalGreenNodes >= attemptStats.reusedGreenNodes
              ? attemptStats.totalGreenNodes - attemptStats.reusedGreenNodes
              : 0;
      text_ = std::move(newText);
      green_ = std::move(nextRoot);
      diagnostics_ = std::move(nextDiags);
      stats_ = std::move(attemptStats);
      return stats_;
    }
    hazardReason = attemptStats.fallbackReason.empty()
                       ? "incremental splice unavailable"
                       : attemptStats.fallbackReason;
  }

  // Safe full reparse fallback.
  text_ = std::move(newText);
  auto slice = detail::parseIncrementalSlice(
      dialect_, text_, options_, nodeCache_.get(), blockCache_.get(), contextDigest_);
  green_ = detail::assembleIncrementalScriptRoot(
      std::move(slice.statements), std::move(slice.eofToken),
      std::move(slice.unattributedDiagnostics), diagnostics_);
  const std::size_t totalNodes = green_ ? countGreenNodes(*green_) : 0;
  std::size_t blockCount = 0;
  if (green_) {
    for (const auto &c : green_->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenNode>>(c)) ++blockCount;
    }
  }
  stats_ = {};
  stats_.totalGreenNodes = totalNodes;
  stats_.reusedGreenNodes = 0;
  stats_.reparsedGreenNodes = totalNodes;
  stats_.totalBlocks = blockCount;
  stats_.reusedBlocks = 0;
  stats_.reparsedBlocks = blockCount;
  stats_.fellBackToFullReparse = true;
  stats_.fallbackReason = hazardReason.empty() ? "full reparse" : std::move(hazardReason);
  return stats_;
}

BlockCstReuseStats IncrementalBlockCstEngine::update(std::string_view newSql) {
  const CstEditRange edit = computeMinimalEditRange(text_, newSql);
  return applyEdit(edit);
}

std::vector<CstBlockSpan> IncrementalBlockCstEngine::reusableBlocks() const {
  if (!green_) return {};
  return extractReusableCstBlocks(*green_, text_);
}

GreenCacheStats IncrementalBlockCstEngine::nodeCacheStats() const {
  return nodeCache_ ? nodeCache_->stats() : GreenCacheStats{};
}

BlockGreenCacheStats IncrementalBlockCstEngine::blockCacheStats() const {
  return blockCache_ ? blockCache_->stats() : BlockGreenCacheStats{};
}

void IncrementalBlockCstEngine::clearCaches() {
  if (nodeCache_) nodeCache_->clear();
  if (blockCache_) blockCache_->clear();
}

} // namespace quesail::sql::cst
