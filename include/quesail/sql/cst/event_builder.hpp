// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {

enum class CstEventKind : std::uint8_t {
  StartNode,
  Token,
  MissingToken,
  Error,
  AttachDiagnostic,
  FinishNode,
  Tombstone
};

struct CstCheckpoint {
  std::size_t eventIndex = 0;
  std::size_t tokenCursor = 0;
};

struct CstEvent {
  CstEventKind kind = CstEventKind::Tombstone;
  SyntaxKind syntaxKind = SyntaxKind::Statement;
  std::size_t tokenIndex = 0;
  // Relative forward delta to a wrapping StartNode event inserted by startNodeAt().
  // Zero means no forward parent wraps this node.
  std::size_t forwardParent = 0;
  std::string text;
  compiler::SourceRange range{};
  compiler::Diagnostic diagnostic{};
  bool explicitMeta = false;
  bool cleanBoundary = true;
  bool endsWithSemicolon = false;
};

/**
 * Linear event stream for single-pass event-driven CST construction
 * (rust-analyzer / Roslyn / SwiftSyntax style).
 *
 * Supports O(1) left-recursive wrapping via checkpoint() + startNodeAt(),
 * zero-width resilient MissingToken recovery, and speculative abandon().
 */
class CstEventStream {
public:
  CstCheckpoint checkpoint(std::size_t tokenCursor = 0) const noexcept;
  std::size_t startNode(SyntaxKind kind);
  void startNodeAt(CstCheckpoint cp, SyntaxKind kind);
  void token(std::size_t tokenIndex);
  void missingToken(std::string expectedLabel, compiler::SourceRange at);
  void error(std::string message, compiler::SourceRange range);
  void attachDiagnostic(compiler::Diagnostic diag);
  void finishNode();
  void finishNodeWithMeta(bool cleanBoundary, bool endsWithSemicolon);
  void abandon(CstCheckpoint cp);

  const std::vector<CstEvent> &events() const noexcept { return events_; }
  std::size_t size() const noexcept { return events_.size(); }
  bool empty() const noexcept { return events_.empty(); }
  void reserve(std::size_t count) { events_.reserve(count); }

private:
  std::vector<CstEvent> events_;
};

/**
 * Replays a CstEventStream in O(n) time into an immutable, byte-lossless Green CST.
 * Resolves forwardParent chains for left-recursive expressions, materializes
 * zero-width SyntaxKind::Missing nodes with attached diagnostics, and interns
 * clean subtrees when cache is provided.
 */
CstParseResult buildGreenTreeFromEvents(
    std::string_view source,
    const std::vector<std::shared_ptr<const GreenToken>> &tokens,
    const CstEventStream &stream,
    GreenNodeCache *cache = nullptr);

/**
 * Resilient LL CST parser driven by CstEventStream + FOLLOW recovery bitmasks.
 * Preserves sibling clauses across truncated or malformed queries, emits
 * zero-width SyntaxKind::Missing placeholders at incomplete sites, and strictly
 * maintains the byte-lossless invariant (result.green->toText() == source).
 */
CstParseResult parseSqlCstResilient(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &options = {},
    GreenNodeCache *cache = nullptr);

} // namespace quesail::sql::cst
