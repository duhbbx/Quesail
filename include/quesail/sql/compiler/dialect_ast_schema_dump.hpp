// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/types.hpp"
#include "quesail/sql/compiler/source.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::compiler {

struct SchemaDumpResult {
  bool ok = false;
  std::string dump;
  std::vector<std::string> errors;
};

struct SchemaParseResult {
  bool ok = false;
  std::string statementName;
  std::string dumpTag;
  std::vector<std::pair<std::string, std::string>> slots;
  std::size_t consumedTokens = 0;
  std::vector<std::string> errors;
};

struct SchemaPrintResult {
  bool ok = false;
  std::string sql;
  std::vector<std::string> errors;
};

/**
 * Validates and formats a generic DialectAst admin/DDL statement dump strictly
 * from the CMake-generated dialect_ast_schema_gen.hpp descriptor tables.
 */
SchemaDumpResult dumpDialectAstBySchema(
    std::string_view nameOrTag,
    const std::vector<std::pair<std::string, std::string>> &slots);

/**
 * Table-driven parser backed by the 4-in-1 DDL micro-grammar DSL patterns.
 */
SchemaParseResult parseDialectAstBySchema(
    const std::vector<Token> &tokens,
    std::size_t startIdx = 0);

/**
 * Reconstructs canonical SQL from a schema statement name/tag and typed slots.
 */
SchemaPrintResult printDialectAstBySchema(
    std::string_view nameOrTag,
    const std::vector<std::pair<std::string, std::string>> &slots,
    Dialect targetDialect = Dialect::PostgreSQL);

/**
 * Returns deduplicated next-expected uppercase keywords derived from all
 * schema statement patterns matching the provided uppercase token prefix.
 */
std::vector<std::string_view> expectedKeywordsForSchemaPrefix(
    const std::vector<std::string_view> &upperPrefix);

} // namespace quesail::sql::compiler
