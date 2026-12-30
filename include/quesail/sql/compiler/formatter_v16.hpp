// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct DirtyFormatResult {
  bool ok = false;
  std::string sql;
  std::size_t formattedStatementCount = 0;
  std::size_t untouchedStatementCount = 0;
  std::size_t preservedComments = 0;
  std::vector<std::size_t> dirtyStatementIndices;
};

/**
 * Formats strictly the SQL statements intersecting `dirtyRanges` via the
 * lossless CST formatter, leaving all untouched statements and surrounding
 * whitespace/comments byte-for-byte identical.
 */
DirtyFormatResult formatDirtyStatementsOnly(
    Dialect dialect,
    std::string_view sql,
    const std::vector<SourceRange> &dirtyRanges,
    const FormatStyle &style = {},
    const FormatOptions &options = {});

enum class CommentAttachmentKind { Leading, Trailing, Dangling };

struct AttachedComment {
  CommentAttachmentKind kind = CommentAttachmentKind::Leading;
  SourceRange commentRange;
  SourceRange ownerTokenRange;
  std::string text;
  std::size_t line = 1;
};

struct CommentAttachmentReport {
  std::vector<AttachedComment> comments;
  std::size_t leadingCount = 0;
  std::size_t trailingCount = 0;
  std::size_t danglingCount = 0;
};

CommentAttachmentReport attachCommentsThreeState(
    DialectProfile profile,
    std::string_view sql);

bool verifyCommentsPreserved(
    DialectProfile profile,
    std::string_view beforeSql,
    std::string_view afterSql);

struct StyleInferenceStats {
  std::size_t samplesAnalyzed = 0;
  std::size_t upperKeywords = 0;
  std::size_t lowerKeywords = 0;
  std::size_t tabIndentedLines = 0;
  std::size_t spaceIndentedLines = 0;
  std::size_t leadingCommas = 0;
  std::size_t trailingCommas = 0;
  std::size_t crlfLines = 0;
  std::size_t lfLines = 0;
};

struct StyleInferenceReport {
  FormatStyle style;
  double confidence = 0.0;
  StyleInferenceStats stats;
  std::string jsonConfig;
};

StyleInferenceReport inferFormatStyleFromCorpus(
    DialectProfile profile,
    const std::vector<std::string_view> &samples);

const char *commentAttachmentKindName(CommentAttachmentKind kind) noexcept;

} // namespace quesail::sql::compiler
