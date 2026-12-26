// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compilation.hpp"
#include <cstddef>
#include <functional>
#include <optional>
#include <vector>

namespace quesail::sql::compiler {

struct FormatterHintFlags {
  bool sqlServerJson = false;
  bool oracleReturning = false;
  bool damengDatetimeTypedLiteral = false;
  bool isOlapExtension = false;
  bool isDorisGrammar = false;
  bool isDuckDb = false;
  bool isMySqlFamily = false;
  bool isMySqlPlain = false;
  bool isJsonMembership = false;
  bool isOracle = false;
  bool checkWindowDb2Trim = false;
};

struct FormatterAstHints {
  std::vector<SourceRange> sqlServerJsonClauseOrigins;
  std::vector<SourceRange> oracleReturningKeywordRanges;
  std::vector<std::size_t> typedLiteralEraseOffsets;
  std::vector<SourceRange> dorisCollectionTypeRanges;
  std::vector<SourceRange> dorisInlineTypeRanges;
  std::vector<std::size_t> dorisCastHeadOffsets;
  std::vector<std::size_t> dorisArrayLiteralOffsets;
  std::vector<std::size_t> duckDbWildcardModifierOffsets;
  std::vector<std::size_t> mysqlLiteralIntroducerOffsets;
  std::vector<std::size_t> mysqlJsonPathIntroducerOffsets;
  std::vector<SourceRange> memberOfKeywordSpans;
  std::vector<std::size_t> mysqlGroupConcatSepOffsets;
  std::vector<SourceRange> oracleListAggOverflowRanges;
  std::vector<std::size_t> windowPositionFromOffsets;
  std::vector<SourceRange> db2CurrentLockTimeoutRanges;
  std::vector<SourceRange> sqlTrimRanges;
};

FormatterAstHints collectFormatterAstHints(const Compilation &comp,
                                           const FormatterHintFlags &flags);

void forEachModelQuery(const Compilation &comp,
                       const std::function<void(const ModelStatement &)> &fn);

std::optional<SourceRange> modelQueryRange(const Compilation &comp, QueryId id);

} // namespace quesail::sql::compiler
