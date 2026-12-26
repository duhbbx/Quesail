// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst {

struct ParserSyntaxSpan {
  SyntaxKind kind = SyntaxKind::Statement;
  compiler::SourceRange range{};
  std::size_t order = 0;
  bool completed = false;
};

struct ParserMissingSite {
  std::string expected;
  compiler::SourceRange at{};
};

/**
 * Event collector invoked during the main Parser's recursive-descent pass.
 * Unfinished/backtracked spans can be abandoned so speculative failures never
 * pollute the resulting CST.
 */
struct CstRecorderCheckpoint {
  std::size_t spanCount = 0;
  std::size_t missingCount = 0;
  std::size_t completedCount = 0;
};

class ParserCstEventRecorder {
public:
  std::size_t openSpan(SyntaxKind kind, std::size_t beginByte);
  void finishSpan(std::size_t handle, std::size_t endByte);
  void abandonSpan(std::size_t handle);
  void recordSpan(SyntaxKind kind, compiler::SourceRange range);
  void recordMissing(std::string expected, compiler::SourceRange at);
  CstRecorderCheckpoint checkpoint() const noexcept;
  void rollback(CstRecorderCheckpoint cp) noexcept;

  const std::vector<ParserSyntaxSpan> &spans() const noexcept { return spans_; }
  const std::vector<ParserMissingSite> &missingSites() const noexcept { return missingSites_; }
  std::size_t recordedCount() const noexcept { return completedCount_; }

private:
  std::vector<ParserSyntaxSpan> spans_;
  std::vector<ParserMissingSite> missingSites_;
  std::size_t completedCount_ = 0;
};

struct MainParserCstOutput {
  std::unique_ptr<compiler::Compilation> compilation;
  CstParseResult cst;
  std::size_t parserEventCount = 0;
};

/**
 * Constructs a 100% byte-lossless Green CST directly from tokens plus completed
 * parser spans. Invariant: result.green->toText() == source.
 */
CstParseResult buildGreenCstFromParserEvents(compiler::Dialect dialect,
                                             std::string_view source,
                                             const ParserCstEventRecorder &recorder,
                                             compiler::LanguageOptions options = {},
                                             GreenNodeCache *cache = nullptr);

/**
 * Single-pass overload reusing tokens & diagnostics already produced by main
 * Parser Compilation (eliminating duplicate lexing).
 */
CstParseResult buildGreenCstFromParserEvents(compiler::Dialect dialect,
                                             std::string_view source,
                                             const compiler::Compilation &compiled,
                                             const ParserCstEventRecorder &recorder,
                                             GreenNodeCache *cache = nullptr);

/**
 * Runs the main multi-dialect Parser once to produce BOTH semantic Compilation
 * and a lossless Green/Red CST from parser-recorded structural events.
 */
MainParserCstOutput parseSqlCstWithMainParser(
    compiler::Dialect dialect,
    std::string_view source,
    compiler::LanguageOptions options = {},
    const compiler::CatalogSnapshot *catalog = nullptr,
    compiler::NameResolutionContext names = {},
    GreenNodeCache *cache = nullptr);

} // namespace quesail::sql::cst
