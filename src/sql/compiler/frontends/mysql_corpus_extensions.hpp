// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../parser/parser.hpp"
#include <cstddef>
#include <optional>
#include <vector>

namespace quesail::sql::compiler {

struct MySqlCloneParseResult {
  std::optional<ModelStatement> statement;
  std::optional<Diagnostic> error;
  std::size_t next = 0;
};

// Parses MySQL 8.0.17+ CLONE LOCAL DATA DIRECTORY and CLONE INSTANCE FROM statements.
// Returns std::nullopt when the current token is not a native MySQL CLONE command.
std::optional<MySqlCloneParseResult> parseMySqlCloneStatement(
    const Compilation &context,
    const std::vector<Token> &tokens,
    std::size_t cursor);

} // namespace quesail::sql::compiler
