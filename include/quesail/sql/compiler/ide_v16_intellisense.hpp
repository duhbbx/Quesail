// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct FkJoinHop {
  std::string fromTable;
  std::string fromColumn;
  std::string toTable;
  std::string toColumn;
};

struct FkJoinSuggestion {
  std::string targetTable;
  std::size_t hopCount = 1;
  std::vector<FkJoinHop> path;
  std::string joinClauseSql;
  double score = 0.0;
};

std::vector<FkJoinSuggestion> suggestFkGraphJoins(
    DialectProfile profile,
    std::string_view sql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx = {},
    std::size_t maxHops = 3);

struct PostfixExpansion {
  bool matched = false;
  std::string templateName;
  TextEdit edit;
  std::string previewSql;
};

PostfixExpansion expandPostfixTemplate(
    DialectProfile profile,
    std::string_view sql,
    std::size_t cursorOffset);

enum class SemanticInlayHintKind { InsertColumnName, ImplicitTypeCast };

struct SemanticInlayHint {
  SemanticInlayHintKind kind = SemanticInlayHintKind::InsertColumnName;
  std::size_t byteOffset = 0;
  std::string label;
  std::string tooltip;
};

std::vector<SemanticInlayHint> computeSemanticInlayHints(
    DialectProfile profile,
    std::string_view sql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx = {});

enum class AiHallucinationKind {
  UnknownTable,
  UnknownColumn,
  SyntaxError,
  DialectMismatch
};

struct AiValidationIssue {
  AiHallucinationKind kind = AiHallucinationKind::UnknownColumn;
  std::string identifier;
  std::string suggestedReplacement;
  std::string message;
  SourceRange range;
};

struct AiValidationReport {
  bool valid = false;
  bool autoRepaired = false;
  std::string originalSql;
  std::string repairedSql;
  std::vector<AiValidationIssue> issues;
};

/**
 * Compiler-guided AI SQL completion validator. Compiles candidate SQL against
 * `catalog` (works with MemoryCatalog and OverlayCatalog), detects hallucinated
 * tables/columns, suggests closest catalog identifiers via Levenshtein distance,
 * applies auto-repairs, and re-compiles to verify validity.
 */
AiValidationReport validateAiSqlCandidate(
    DialectProfile profile,
    std::string_view aiSql,
    const CatalogSnapshot &catalog,
    const NameResolutionContext &ctx = {});

} // namespace quesail::sql::compiler
