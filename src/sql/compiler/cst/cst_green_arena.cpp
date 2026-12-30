// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/green_arena.hpp"
#include <algorithm>
#include <stdexcept>
#include <unordered_set>

namespace quesail::sql::cst {
namespace {

static_assert(static_cast<std::size_t>(SyntaxKind::ErrorNode) < 256U,
              "SyntaxKind must fit in uint8_t");
static_assert(static_cast<std::size_t>(compiler::TokenKind::Db2zGigabytes) < 256U,
              "compiler::TokenKind must fit in uint8_t");

constexpr std::size_t kSharedPtrControlBlockBytes = 2U * sizeof(void *);

std::uint64_t fnv1aHash(std::string_view text) noexcept {
  std::uint64_t h = 14695981039346656037ULL;
  for (unsigned char b : text) {
    h ^= b;
    h *= 1099511628211ULL;
  }
  return h;
}

std::size_t stringSsoThreshold() noexcept {
  const std::string empty;
  return empty.capacity();
}

std::size_t stringHeapBytes(const std::string &s, std::size_t ssoThreshold) noexcept {
  return s.capacity() > ssoThreshold ? (s.capacity() + 1U) : 0U;
}

std::size_t diagnosticHeapBytes(const compiler::Diagnostic &d,
                                std::size_t ssoThreshold) noexcept {
  std::size_t bytes = 0;
  bytes += stringHeapBytes(d.message, ssoThreshold);
  bytes += stringHeapBytes(d.expected, ssoThreshold);
  bytes += stringHeapBytes(d.found, ssoThreshold);
  bytes += stringHeapBytes(d.ruleId, ssoThreshold);
  bytes += d.related.capacity() * sizeof(compiler::DiagnosticRelated);
  for (const auto &rel : d.related) {
    bytes += stringHeapBytes(rel.message, ssoThreshold);
  }
  bytes += d.quickFixes.capacity() * sizeof(compiler::QuickFix);
  for (const auto &qf : d.quickFixes) {
    bytes += stringHeapBytes(qf.id, ssoThreshold);
    bytes += stringHeapBytes(qf.title, ssoThreshold);
    bytes += qf.edits.capacity() * sizeof(compiler::TextEdit);
    for (const auto &ed : qf.edits) {
      bytes += stringHeapBytes(ed.replacement, ssoThreshold);
    }
  }
  return bytes;
}

std::uint32_t checkedU32(std::size_t v, const char *what) {
  if (v > static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max())) {
    throw std::length_error(std::string("GreenArena overflow in ") + what);
  }
  return static_cast<std::uint32_t>(v);
}

std::uint32_t checkedChildIndex(std::size_t v, const char *what) {
  if (v > static_cast<std::size_t>(FlatChildRef::kIndexMask)) {
    throw std::length_error(std::string("GreenArena index limit exceeded in ") + what);
  }
  return static_cast<std::uint32_t>(v);
}

void appendTokenText(const GreenArena &arena, const FlatGreenToken &tok, std::string &out) {
  for (const FlatTrivia &tr : arena.leadingTrivia(tok)) {
    out.append(arena.triviaText(tr));
  }
  out.append(arena.tokenText(tok));
  for (const FlatTrivia &tr : arena.trailingTrivia(tok)) {
    out.append(arena.triviaText(tr));
  }
}

} // namespace

void GreenArena::clear() noexcept {
  nodes_.clear();
  tokens_.clear();
  trivia_.clear();
  children_.clear();
  diagnostics_.clear();
  stringSlices_.clear();
  stringBuffer_.clear();
  stringTable_.clear();
  tokenSymbols_.clear();
  tokenHashCons_.clear();
  nodeHashCons_.clear();
  dedupTokenHits_ = 0;
  dedupNodeHits_ = 0;
  dedupSavedBytes_ = 0;
}

void GreenArena::reserve(std::size_t nodes,
                         std::size_t tokens,
                         std::size_t trivia,
                         std::size_t children,
                         std::size_t stringBytes) {
  nodes_.reserve(nodes);
  tokens_.reserve(tokens);
  if (trivia > 0) trivia_.reserve(trivia);
  if (children > 0) children_.reserve(children);
  if (stringBytes > 0) stringBuffer_.reserve(stringBytes);
}

void GreenArena::growStringTable() {
  const std::size_t newCap = stringTable_.empty() ? 256U : stringTable_.size() * 2U;
  std::vector<GreenArenaStringId> next(newCap, kInvalidArenaId);
  const std::size_t mask = newCap - 1U;
  for (GreenArenaStringId id : stringTable_) {
    if (id == kInvalidArenaId) continue;
    const StringSlice &slice = stringSlices_[id];
    const std::string_view sv(stringBuffer_.data() + slice.offset, slice.length);
    std::size_t slot = static_cast<std::size_t>(fnv1aHash(sv)) & mask;
    while (next[slot] != kInvalidArenaId) {
      slot = (slot + 1U) & mask;
    }
    next[slot] = id;
  }
  stringTable_.swap(next);
}

GreenArenaStringId GreenArena::internString(std::string_view text) {
  if (stringTable_.empty() || (stringSlices_.size() + 1U) * 10U >= stringTable_.size() * 7U) {
    growStringTable();
  }
  const std::size_t mask = stringTable_.size() - 1U;
  std::size_t slot = static_cast<std::size_t>(fnv1aHash(text)) & mask;
  while (stringTable_[slot] != kInvalidArenaId) {
    const GreenArenaStringId existingId = stringTable_[slot];
    const StringSlice &slice = stringSlices_[existingId];
    if (slice.length == text.size() &&
        std::string_view(stringBuffer_.data() + slice.offset, slice.length) == text) {
      return existingId;
    }
    slot = (slot + 1U) & mask;
  }

  const GreenArenaStringId newId = checkedU32(stringSlices_.size(), "stringSlices");
  if (newId == kInvalidArenaId) {
    throw std::length_error("GreenArena string ID space exhausted");
  }
  const std::uint32_t offset = checkedU32(stringBuffer_.size(), "stringBuffer offset");
  const std::uint32_t length = checkedU32(text.size(), "string length");
  stringBuffer_.append(text.data(), text.size());
  stringSlices_.push_back(StringSlice{offset, length});
  stringTable_[slot] = newId;
  return newId;
}

GreenArenaTokenId GreenArena::packToken(const GreenToken &tok) {
  FlatGreenToken flat;
  flat.kind = static_cast<std::uint8_t>(tok.kind);
  flat.tokenKind = static_cast<std::uint8_t>(tok.tokenKind);
  flat.flags = tok.hasError ? FlatGreenToken::kFlagHasError : 0U;
  flat.stringId = internString(tok.text);
  flat.valueStringId = (tok.value == tok.text) ? flat.stringId : internString(tok.value);

  std::size_t width = tok.text.size();

  flat.leadingTriviaBegin = checkedU32(trivia_.size(), "leadingTriviaBegin");
  flat.leadingTriviaCount = checkedU32(tok.leadingTrivia.size(), "leadingTriviaCount");
  for (const GreenTrivia &tr : tok.leadingTrivia) {
    const GreenArenaStringId sid = internString(tr.text);
    const std::uint32_t len = checkedU32(tr.text.size(), "trivia byteLen");
    trivia_.push_back(FlatTrivia{sid, len, static_cast<std::uint8_t>(tr.kind)});
    width += tr.text.size();
  }

  flat.trailingTriviaBegin = checkedU32(trivia_.size(), "trailingTriviaBegin");
  flat.trailingTriviaCount = checkedU32(tok.trailingTrivia.size(), "trailingTriviaCount");
  for (const GreenTrivia &tr : tok.trailingTrivia) {
    const GreenArenaStringId sid = internString(tr.text);
    const std::uint32_t len = checkedU32(tr.text.size(), "trivia byteLen");
    trivia_.push_back(FlatTrivia{sid, len, static_cast<std::uint8_t>(tr.kind)});
    width += tr.text.size();
  }

  flat.widthBytes = checkedU32(width, "token widthBytes");

  const bool hasSyms = (tok.textSymbol != 0U || tok.valueSymbol != 0U);
  if (hashConsEnabled_ && !hasSyms) {
    std::uint64_t th = 14695981039346656037ULL;
    auto mix = [&](std::uint64_t v) { th ^= v; th *= 1099511628211ULL; };
    mix(flat.stringId); mix(flat.valueStringId); mix(flat.widthBytes);
    mix(flat.kind); mix(flat.tokenKind); mix(flat.flags);
    mix(flat.leadingTriviaCount); mix(flat.trailingTriviaCount);
    for (std::uint32_t i = 0; i < flat.leadingTriviaCount; ++i) {
      const auto &tr = trivia_[flat.leadingTriviaBegin + i];
      mix(tr.stringId); mix(tr.byteLen); mix(tr.kind);
    }
    for (std::uint32_t i = 0; i < flat.trailingTriviaCount; ++i) {
      const auto &tr = trivia_[flat.trailingTriviaBegin + i];
      mix(tr.stringId); mix(tr.byteLen); mix(tr.kind);
    }
    auto &bucket = tokenHashCons_[th];
    for (GreenArenaTokenId candId : bucket) {
      const FlatGreenToken &c = tokens_[candId];
      if (c.stringId != flat.stringId || c.valueStringId != flat.valueStringId ||
          c.widthBytes != flat.widthBytes || c.kind != flat.kind ||
          c.tokenKind != flat.tokenKind || c.flags != flat.flags ||
          c.leadingTriviaCount != flat.leadingTriviaCount ||
          c.trailingTriviaCount != flat.trailingTriviaCount) continue;
      bool eq = true;
      for (std::uint32_t i = 0; i < flat.leadingTriviaCount && eq; ++i) {
        const auto &a = trivia_[c.leadingTriviaBegin + i];
        const auto &b = trivia_[flat.leadingTriviaBegin + i];
        if (a.stringId != b.stringId || a.byteLen != b.byteLen || a.kind != b.kind) eq = false;
      }
      for (std::uint32_t i = 0; i < flat.trailingTriviaCount && eq; ++i) {
        const auto &a = trivia_[c.trailingTriviaBegin + i];
        const auto &b = trivia_[flat.trailingTriviaBegin + i];
        if (a.stringId != b.stringId || a.byteLen != b.byteLen || a.kind != b.kind) eq = false;
      }
      if (eq) {
        trivia_.resize(flat.leadingTriviaBegin);
        ++dedupTokenHits_;
        dedupSavedBytes_ += sizeof(FlatGreenToken) + (static_cast<std::size_t>(flat.leadingTriviaCount) + flat.trailingTriviaCount) * sizeof(FlatTrivia);
        return candId;
      }
    }
    const GreenArenaTokenId tokId = checkedChildIndex(tokens_.size(), "tokens");
    tokens_.push_back(flat);
    bucket.push_back(tokId);
    return tokId;
  }

  const GreenArenaTokenId tokId = checkedChildIndex(tokens_.size(), "tokens");
  tokens_.push_back(flat);
  if (hasSyms) {
    tokenSymbols_.emplace(tokId, TokenSymbols{tok.textSymbol, tok.valueSymbol});
  }
  return tokId;
}

GreenArenaNodeId GreenArena::packGreenTree(const GreenNode &root) {
  struct PackFrame {
    const GreenNode *node = nullptr;
    std::size_t nextChild = 0;
    std::size_t tempBegin = 0;
  };

  std::unordered_map<const GreenNode *, GreenArenaNodeId> nodeMemo;
  std::unordered_map<const GreenToken *, GreenArenaTokenId> tokenMemo;
  std::vector<PackFrame> stack;
  std::vector<FlatChildRef> tempChildren;
  stack.reserve(64);
  tempChildren.reserve(128);

  stack.push_back(PackFrame{&root, 0U, 0U});
  GreenArenaNodeId lastNodeId = kInvalidArenaId;

  while (!stack.empty()) {
    PackFrame &frame = stack.back();
    const GreenNode *cur = frame.node;
    if (frame.nextChild < cur->children.size()) {
      const auto &childVariant = cur->children[frame.nextChild++];
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(childVariant)) {
        const auto &tokPtr = std::get<std::shared_ptr<const GreenToken>>(childVariant);
        if (tokPtr) {
          auto it = tokenMemo.find(tokPtr.get());
          GreenArenaTokenId tokId = kInvalidArenaId;
          if (it != tokenMemo.end()) {
            tokId = it->second;
          } else {
            tokId = packToken(*tokPtr);
            tokenMemo.emplace(tokPtr.get(), tokId);
          }
          tempChildren.push_back(FlatChildRef::forToken(tokId));
        }
      } else {
        const auto &subPtr = std::get<std::shared_ptr<const GreenNode>>(childVariant);
        if (subPtr) {
          auto it = nodeMemo.find(subPtr.get());
          if (it != nodeMemo.end()) {
            tempChildren.push_back(FlatChildRef::forNode(it->second));
          } else {
            stack.push_back(PackFrame{subPtr.get(), 0U, tempChildren.size()});
          }
        }
      }
      continue;
    }

    const std::size_t tempBegin = frame.tempBegin;
    const std::size_t childCnt = tempChildren.size() - tempBegin;

    FlatGreenNode flat;
    flat.kind = static_cast<std::uint8_t>(cur->kind);
    flat.flags = 0U;
    if (cur->hasErrors) flat.flags |= FlatGreenNode::kFlagHasErrors;
    if (cur->endsWithSemicolon) flat.flags |= FlatGreenNode::kFlagEndsWithSemicolon;
    if (cur->cleanBoundary) flat.flags |= FlatGreenNode::kFlagCleanBoundary;
    flat.widthBytes = checkedU32(cur->widthBytes, "node widthBytes");
    flat.contentHash = cur->contentHash;

    flat.childBegin = checkedU32(children_.size(), "childBegin");
    flat.childCount = checkedU32(childCnt, "childCount");
    if (childCnt > 0U) {
      children_.insert(children_.end(),
                       tempChildren.begin() + static_cast<std::ptrdiff_t>(tempBegin),
                       tempChildren.end());
      tempChildren.resize(tempBegin);
    }

    flat.diagBegin = checkedU32(diagnostics_.size(), "diagBegin");
    flat.diagCount = checkedU32(cur->diagnostics.size(), "diagCount");
    if (!cur->diagnostics.empty()) {
      diagnostics_.insert(diagnostics_.end(), cur->diagnostics.begin(), cur->diagnostics.end());
    }

    GreenArenaNodeId nodeId = kInvalidArenaId;
    bool reusedNode = false;
    if (hashConsEnabled_ && flat.diagCount == 0U) {
      std::uint64_t nh = 14695981039346656037ULL;
      auto mix = [&](std::uint64_t v) { nh ^= v; nh *= 1099511628211ULL; };
      mix(flat.kind); mix(flat.flags); mix(flat.widthBytes); mix(flat.childCount);
      for (std::uint32_t i = 0; i < flat.childCount; ++i) mix(children_[flat.childBegin + i].raw);
      auto &bucket = nodeHashCons_[nh];
      for (GreenArenaNodeId candId : bucket) {
        const FlatGreenNode &c = nodes_[candId];
        if (c.kind != flat.kind || c.flags != flat.flags || c.widthBytes != flat.widthBytes ||
            c.childCount != flat.childCount || c.diagCount != 0U) continue;
        bool eq = true;
        for (std::uint32_t i = 0; i < flat.childCount; ++i) {
          if (children_[c.childBegin + i].raw != children_[flat.childBegin + i].raw) { eq = false; break; }
        }
        if (eq) {
          children_.resize(flat.childBegin);
          nodeId = candId;
          reusedNode = true;
          ++dedupNodeHits_;
          dedupSavedBytes_ += sizeof(FlatGreenNode) + static_cast<std::size_t>(flat.childCount) * sizeof(FlatChildRef);
          break;
        }
      }
      if (!reusedNode) {
        nodeId = checkedChildIndex(nodes_.size(), "nodes");
        nodes_.push_back(flat);
        bucket.push_back(nodeId);
      }
    } else {
      nodeId = checkedChildIndex(nodes_.size(), "nodes");
      nodes_.push_back(flat);
    }
    nodeMemo.emplace(cur, nodeId);
    lastNodeId = nodeId;
    stack.pop_back();

    if (!stack.empty()) {
      tempChildren.push_back(FlatChildRef::forNode(nodeId));
    }
  }

  return lastNodeId;
}

std::shared_ptr<const GreenNode> GreenArena::unpackGreenTree(GreenArenaNodeId rootId) const {
  if (rootId == kInvalidArenaId || rootId >= nodes_.size()) return nullptr;

  struct UnpackFrame {
    GreenArenaNodeId nodeId = kInvalidArenaId;
    std::size_t nextChild = 0;
    std::size_t tempBegin = 0;
  };

  std::vector<UnpackFrame> stack;
  std::vector<GreenNode::Child> tempChildren;
  stack.reserve(64);
  tempChildren.reserve(128);

  stack.push_back(UnpackFrame{rootId, 0U, 0U});
  std::shared_ptr<const GreenNode> lastNode;

  while (!stack.empty()) {
    UnpackFrame &frame = stack.back();
    const FlatGreenNode &flat = nodes_[frame.nodeId];
    const ArenaSpan<FlatChildRef> kids = childrenOf(flat);
    if (frame.nextChild < kids.size()) {
      const FlatChildRef ref = kids[frame.nextChild++];
      if (ref.isToken()) {
        const FlatGreenToken &ft = tokens_.at(ref.index());
        std::vector<GreenTrivia> leading;
        const ArenaSpan<FlatTrivia> leadSpan = leadingTrivia(ft);
        leading.reserve(leadSpan.size());
        for (const FlatTrivia &tr : leadSpan) {
          leading.push_back(GreenTrivia{tr.syntaxKind(), std::string(triviaText(tr))});
        }
        std::vector<GreenTrivia> trailing;
        const ArenaSpan<FlatTrivia> trailSpan = trailingTrivia(ft);
        trailing.reserve(trailSpan.size());
        for (const FlatTrivia &tr : trailSpan) {
          trailing.push_back(GreenTrivia{tr.syntaxKind(), std::string(triviaText(tr))});
        }
        std::uint32_t textSym = 0U;
        std::uint32_t valueSym = 0U;
        if (const auto it = tokenSymbols_.find(ref.index()); it != tokenSymbols_.end()) {
          textSym = it->second.textSymbol;
          valueSym = it->second.valueSymbol;
        }
        tempChildren.emplace_back(GreenToken::make(ft.syntaxKind(),
                                                   ft.compilerTokenKind(),
                                                   std::string(tokenText(ft)),
                                                   std::string(tokenValue(ft)),
                                                   std::move(leading),
                                                   std::move(trailing),
                                                   ft.hasError(),
                                                   textSym,
                                                   valueSym));
      } else if (ref.isNode()) {
        stack.push_back(UnpackFrame{ref.index(), 0U, tempChildren.size()});
      }
      continue;
    }

    const std::size_t tempBegin = frame.tempBegin;
    std::vector<GreenNode::Child> nodeChildren;
    nodeChildren.reserve(tempChildren.size() - tempBegin);
    for (std::size_t i = tempBegin; i < tempChildren.size(); ++i) {
      nodeChildren.push_back(std::move(tempChildren[i]));
    }
    tempChildren.resize(tempBegin);

    const ArenaSpan<compiler::Diagnostic> diagSpan = diagnosticsOf(flat);
    std::vector<compiler::Diagnostic> nodeDiags(diagSpan.begin(), diagSpan.end());

    lastNode = GreenNode::make(flat.syntaxKind(),
                               std::move(nodeChildren),
                               std::move(nodeDiags),
                               flat.hasErrors(),
                               flat.endsWithSemicolon(),
                               flat.cleanBoundary());
    stack.pop_back();
    if (!stack.empty()) {
      tempChildren.emplace_back(lastNode);
    }
  }

  return lastNode;
}

void GreenArena::appendArenaText(GreenArenaNodeId rootId, std::string &out) const {
  if (rootId == kInvalidArenaId || rootId >= nodes_.size()) return;

  std::vector<FlatChildRef> stack;
  stack.reserve(64);
  stack.push_back(FlatChildRef::forNode(rootId));

  while (!stack.empty()) {
    const FlatChildRef ref = stack.back();
    stack.pop_back();
    if (ref.isToken()) {
      if (ref.index() < tokens_.size()) {
        appendTokenText(*this, tokens_[ref.index()], out);
      }
    } else if (ref.isNode()) {
      if (ref.index() >= nodes_.size()) continue;
      const ArenaSpan<FlatChildRef> kids = childrenOf(nodes_[ref.index()]);
      for (std::size_t i = kids.size(); i > 0U; --i) {
        stack.push_back(kids[i - 1U]);
      }
    }
  }
}

std::string GreenArena::arenaToText(GreenArenaNodeId rootId) const {
  if (rootId == kInvalidArenaId || rootId >= nodes_.size()) return {};
  std::string out;
  out.reserve(nodes_[rootId].widthBytes);
  appendArenaText(rootId, out);
  return out;
}

std::string_view GreenArena::stringById(GreenArenaStringId id) const noexcept {
  if (id == kInvalidArenaId || id >= stringSlices_.size()) return {};
  const StringSlice &slice = stringSlices_[id];
  if (static_cast<std::size_t>(slice.offset) + slice.length > stringBuffer_.size()) return {};
  return std::string_view(stringBuffer_.data() + slice.offset, slice.length);
}

ArenaSpan<FlatTrivia> GreenArena::leadingTrivia(const FlatGreenToken &tok) const noexcept {
  if (tok.leadingTriviaCount == 0U ||
      static_cast<std::size_t>(tok.leadingTriviaBegin) + tok.leadingTriviaCount > trivia_.size()) {
    return {};
  }
  return ArenaSpan<FlatTrivia>{trivia_.data() + tok.leadingTriviaBegin, tok.leadingTriviaCount};
}

ArenaSpan<FlatTrivia> GreenArena::trailingTrivia(const FlatGreenToken &tok) const noexcept {
  if (tok.trailingTriviaCount == 0U ||
      static_cast<std::size_t>(tok.trailingTriviaBegin) + tok.trailingTriviaCount > trivia_.size()) {
    return {};
  }
  return ArenaSpan<FlatTrivia>{trivia_.data() + tok.trailingTriviaBegin, tok.trailingTriviaCount};
}

ArenaSpan<FlatChildRef> GreenArena::childrenOf(const FlatGreenNode &n) const noexcept {
  if (n.childCount == 0U ||
      static_cast<std::size_t>(n.childBegin) + n.childCount > children_.size()) {
    return {};
  }
  return ArenaSpan<FlatChildRef>{children_.data() + n.childBegin, n.childCount};
}

ArenaSpan<compiler::Diagnostic> GreenArena::diagnosticsOf(const FlatGreenNode &n) const noexcept {
  if (n.diagCount == 0U ||
      static_cast<std::size_t>(n.diagBegin) + n.diagCount > diagnostics_.size()) {
    return {};
  }
  return ArenaSpan<compiler::Diagnostic>{diagnostics_.data() + n.diagBegin, n.diagCount};
}

std::size_t GreenArena::arenaBytes() const noexcept {
  std::size_t bytes = 0;
  bytes += nodes_.size() * sizeof(FlatGreenNode);
  bytes += tokens_.size() * sizeof(FlatGreenToken);
  bytes += trivia_.size() * sizeof(FlatTrivia);
  bytes += children_.size() * sizeof(FlatChildRef);
  bytes += diagnostics_.size() * sizeof(compiler::Diagnostic);
  const std::size_t ssoThreshold = stringSsoThreshold();
  for (const auto &d : diagnostics_) {
    bytes += diagnosticHeapBytes(d, ssoThreshold);
  }
  bytes += stringSlices_.size() * sizeof(StringSlice);
  bytes += stringBuffer_.size();
  bytes += stringTable_.size() * sizeof(GreenArenaStringId);
  bytes += tokenSymbols_.size() * (sizeof(GreenArenaTokenId) + sizeof(TokenSymbols) + sizeof(void *));
  return bytes;
}

std::size_t GreenArena::arenaCapacityBytes() const noexcept {
  std::size_t bytes = 0;
  bytes += nodes_.capacity() * sizeof(FlatGreenNode);
  bytes += tokens_.capacity() * sizeof(FlatGreenToken);
  bytes += trivia_.capacity() * sizeof(FlatTrivia);
  bytes += children_.capacity() * sizeof(FlatChildRef);
  bytes += diagnostics_.capacity() * sizeof(compiler::Diagnostic);
  const std::size_t ssoThreshold = stringSsoThreshold();
  for (const auto &d : diagnostics_) {
    bytes += diagnosticHeapBytes(d, ssoThreshold);
  }
  bytes += stringSlices_.capacity() * sizeof(StringSlice);
  bytes += stringBuffer_.capacity();
  bytes += stringTable_.capacity() * sizeof(GreenArenaStringId);
  bytes += tokenSymbols_.bucket_count() * sizeof(void *);
  bytes += tokenSymbols_.size() * (sizeof(GreenArenaTokenId) + sizeof(TokenSymbols) + sizeof(void *));
  return bytes;
}

std::size_t estimateSharedPtrTreeBytes(const GreenNode &root) noexcept {
  const std::size_t ssoThreshold = stringSsoThreshold();
  std::unordered_set<const void *> visited;
  std::vector<const GreenNode *> nodeStack;
  nodeStack.reserve(64);
  nodeStack.push_back(&root);
  visited.insert(&root);

  std::size_t bytes = 0;
  while (!nodeStack.empty()) {
    const GreenNode *node = nodeStack.back();
    nodeStack.pop_back();

    bytes += sizeof(GreenNode) + kSharedPtrControlBlockBytes;
    bytes += node->children.capacity() * sizeof(GreenNode::Child);
    bytes += node->diagnostics.capacity() * sizeof(compiler::Diagnostic);
    for (const auto &d : node->diagnostics) {
      bytes += diagnosticHeapBytes(d, ssoThreshold);
    }

    for (const auto &c : node->children) {
      if (std::holds_alternative<std::shared_ptr<const GreenToken>>(c)) {
        const auto &tok = std::get<std::shared_ptr<const GreenToken>>(c);
        if (!tok || !visited.insert(tok.get()).second) continue;
        bytes += sizeof(GreenToken) + kSharedPtrControlBlockBytes;
        bytes += stringHeapBytes(tok->text, ssoThreshold);
        bytes += stringHeapBytes(tok->value, ssoThreshold);
        bytes += tok->leadingTrivia.capacity() * sizeof(GreenTrivia);
        for (const auto &tr : tok->leadingTrivia) {
          bytes += stringHeapBytes(tr.text, ssoThreshold);
        }
        bytes += tok->trailingTrivia.capacity() * sizeof(GreenTrivia);
        for (const auto &tr : tok->trailingTrivia) {
          bytes += stringHeapBytes(tr.text, ssoThreshold);
        }
      } else {
        const auto &sub = std::get<std::shared_ptr<const GreenNode>>(c);
        if (!sub || !visited.insert(sub.get()).second) continue;
        nodeStack.push_back(sub.get());
      }
    }
  }
  return bytes;
}

std::size_t GreenArena::countFlatTokens(GreenArenaNodeId rootId) const noexcept {
  if (rootId >= nodes_.size()) return 0;
  std::size_t count = 0;
  std::vector<GreenArenaNodeId> stack;
  stack.reserve(64);
  stack.push_back(rootId);
  while (!stack.empty()) {
    const GreenArenaNodeId cur = stack.back();
    stack.pop_back();
    if (cur >= nodes_.size()) continue;
    for (const FlatChildRef ref : childrenOf(nodes_[cur])) {
      if (ref.isNode()) {
        stack.push_back(ref.index());
      } else if (ref.isToken()) {
        ++count;
      }
    }
  }
  return count;
}

bool CompactGreenStore::pack(std::uint64_t key, const GreenNode &root) {
  std::lock_guard<std::mutex> lock(mutex_);
  if (roots_.count(key)) return true;
  if (roots_.size() >= maxBlocks_) return false;
  const std::size_t heapEstimate = estimateSharedPtrTreeBytes(root);
  const GreenArenaNodeId id = arena_.packGreenTree(root);
  roots_.emplace(key, id);
  estimatedHeapBytes_ += heapEstimate;
  return true;
}

bool CompactGreenStore::contains(std::uint64_t key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  return roots_.count(key) != 0;
}

std::string CompactGreenStore::reconstructText(std::uint64_t key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = roots_.find(key);
  if (it == roots_.end()) return {};
  return arena_.arenaToText(it->second);
}

std::shared_ptr<const GreenNode> CompactGreenStore::unpack(std::uint64_t key) const {
  std::lock_guard<std::mutex> lock(mutex_);
  const auto it = roots_.find(key);
  if (it == roots_.end()) return nullptr;
  return arena_.unpackGreenTree(it->second);
}

CompactBlockStats CompactGreenStore::stats() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return CompactBlockStats{
      roots_.size(),
      arena_.arenaBytes(),
      estimatedHeapBytes_,
      arena_.dedupNodeHits(),
      arena_.dedupTokenHits(),
      arena_.dedupSavedBytes()};
}

void CompactGreenStore::clear() {
  std::lock_guard<std::mutex> lock(mutex_);
  arena_.clear();
  roots_.clear();
  estimatedHeapBytes_ = 0;
}

} // namespace quesail::sql::cst
