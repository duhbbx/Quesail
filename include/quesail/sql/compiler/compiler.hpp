// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "compilation.hpp"
#include "sql_generator.hpp"

namespace quesail::sql::compiler {

std::unique_ptr<Compilation> compile(Dialect dialect, std::string sql,
                                     LanguageOptions options = {},
                                     const CatalogSnapshot *catalog = nullptr,
                                     NameResolutionContext names = {},
                                     std::string file = "<input>");
bool shouldConvertFullwidthSemicolon(Dialect dialect,
                                     std::string_view prefixSql,
                                     LanguageOptions options = {});
std::optional<char> convertFullwidthSqlPunctuation(Dialect dialect,
                                                   std::string_view prefixSql,
                                                   std::string_view fullwidthUtf8,
                                                   LanguageOptions options = {});
bool isInsideSqlOpaqueToken(Dialect dialect,
                            std::string_view prefixSql,
                            LanguageOptions options = {});
std::vector<SourceRange> computeAstSelectionChain(Dialect dialect,
                                                  const std::string &sql,
                                                  SourceRange selection,
                                                  LanguageOptions options = {});
std::string dumpAST(const Compilation &compilation);
std::string dumpModel(const Compilation &compilation,
                      std::size_t maxBytes = 16 * 1024 * 1024);

} // namespace quesail::sql::compiler
