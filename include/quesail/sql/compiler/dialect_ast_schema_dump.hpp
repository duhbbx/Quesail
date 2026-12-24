// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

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

/**
 * Validates and formats a generic DialectAst admin/DDL statement dump strictly
 * from the CMake-generated dialect_ast_schema_gen.hpp descriptor tables.
 */
SchemaDumpResult dumpDialectAstBySchema(
    std::string_view nameOrTag,
    const std::vector<std::pair<std::string, std::string>> &slots);

} // namespace quesail::sql::compiler
