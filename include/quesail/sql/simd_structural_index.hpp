// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

namespace quesail::sql::simd {

struct StructuralSpan {
  std::size_t begin = 0;
  std::size_t end = 0;
};

struct ParenPair {
  std::uint32_t openPos = 0;
  std::uint32_t closePos = 0;
  std::uint16_t depth = 0;
};

struct StructuralIndexOptions {
  bool allowBackslashEscape = true;
  bool allowHashLineComment = false;
  bool allowNestedBlockComment = false;
  bool allowDollarQuote = false;
  bool allowBacktickIdent = false;
  bool allowBracketIdent = false;
  bool collectParenPairs = true;
  std::size_t maxStatements = 200000;
};

/**
 * Result of 64-byte SIMD block structural indexing over a SQL buffer.
 * Identifies statement boundaries, line start offsets, and matched/unmatched
 * parentheses without allocating per-token AST objects.
 */
struct StructuralIndex {
  const char *backendName = "Scalar";
  std::size_t bytesScanned = 0;
  std::size_t blocks64Scanned = 0;
  std::vector<std::uint32_t> lineStarts;
  std::vector<StructuralSpan> statements;
  std::vector<ParenPair> parenPairs;
  std::vector<std::uint32_t> unmatchedOpens;
  std::vector<std::uint32_t> unmatchedCloses;
  std::size_t stringLiteralCount = 0;
  std::size_t commentCount = 0;
};

StructuralIndexOptions structuralOptionsForDialect(compiler::Dialect dialect) noexcept;

StructuralIndex buildStructuralIndex(std::string_view sql,
                                     const StructuralIndexOptions &options);

StructuralIndex buildStructuralIndex(std::string_view sql,
                                     compiler::Dialect dialect);

std::vector<StructuralSpan> splitStatementsFast(std::string_view sql,
                                                compiler::Dialect dialect);

} // namespace quesail::sql::simd
