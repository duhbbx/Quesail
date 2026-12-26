// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "language_options.hpp"
#include "source.hpp"
#include <cstddef>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

struct ParameterHelp {
  std::string label;
  std::string type;
  std::string documentation;
  bool optional = false;
  bool variadic = false;
};

struct SignatureHelpItem {
  std::string label;
  std::string documentation;
  std::string returnType;
  std::vector<ParameterHelp> parameters;
};

struct SignatureHelpResult {
  std::vector<SignatureHelpItem> signatures;
  std::size_t activeSignature = 0;
  std::size_t activeParameter = 0;
  SourceRange callRange = {};
};

SignatureHelpResult sqlSignatureHelp(Dialect dialect,
                                     const std::string &source,
                                     std::size_t cursor,
                                     const CatalogSnapshot *catalog = nullptr,
                                     NameResolutionContext names = {},
                                     LanguageOptions options = {});

} // namespace quesail::sql::compiler
