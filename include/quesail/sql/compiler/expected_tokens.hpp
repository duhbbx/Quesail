// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class Dialect;
struct LanguageOptions;

struct ExpectedTokenSet {
  std::size_t cursorOffset = 0;
  std::vector<std::string> keywords;
  std::vector<std::string> symbols;
  bool expectsIdentifier = false;
  bool expectsExpression = false;
  bool expectsTypeName = false;

  bool containsKeyword(std::string_view keyword) const;
  bool containsSymbol(std::string_view symbol) const;
};

ExpectedTokenSet expectedTokensAtCursor(Dialect dialect,
                                        std::string sql,
                                        std::size_t byteOffset,
                                        LanguageOptions options = {});

} // namespace quesail::sql::compiler
