// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "parser.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler::symbol_detail {

std::string foldUpper(std::string s);
bool sameName(std::string_view a, std::string_view b);
bool isIdentToken(const Token &t);
bool isSymbolToken(const Token &t);
std::string_view tokenSymbolText(const Token &t);
std::string joinParts(const std::vector<std::string> &parts);
std::string trimSlice(std::string_view src, SourceRange r);
SourceRange shiftRange(SourceRange r, std::size_t base);
bool rangeHas(SourceRange outer, SourceRange inner);
const Token *findTokenAtOffset(const std::vector<Token> &tokens, std::size_t offset);
SourceRange findFirstIdentInRange(const std::vector<Token> &tokens,
                                  SourceRange range,
                                  std::string_view name);
std::pair<SourceRange, SourceRange> findQualifiedHeaderRanges(
    const std::vector<Token> &tokens,
    SourceRange searchRange,
    const std::vector<std::string> &nameParts,
    std::string_view afterKeyword);
SourceRange findEndNameRange(const std::vector<Token> &tokens,
                             SourceRange searchRange,
                             std::string_view expectedName);
void blankProceduralIntoClause(std::string &sql, const ProceduralAstNode &node);
void expandDollarQuotedRoutineTokens(Dialect dialect,
                                     std::string_view text,
                                     const LanguageOptions &options,
                                     std::vector<Token> &tokens);
bool symbolVisibleAt(const RoutineAst &ast,
                     ProceduralScopeId nodeScope,
                     const std::string &name,
                     ProceduralSymbolId &outId);
bool cursorVisibleAt(const RoutineAst &ast,
                     ProceduralScopeId nodeScope,
                     const std::string &name,
                     ProceduralCursorId &outId);
ProceduralScopeId scopeAtOffset(const RoutineAst &ast, std::size_t localOffset);
std::string formatRoutineSignature(const RoutineDefinition &r);
std::string formatSqlTypeName(const SqlType &st, ValueType fallback);

struct LocalPackageParamDef {
  std::string name;
  SourceRange nameRange = {};
};

struct LocalPackageMemberDef {
  std::string name;
  bool isFunction = false;
  bool isVariable = false;
  bool isConstant = false;
  std::string typeText;
  std::string signature;
  std::string defaultText;
  SourceRange nameRange = {};
  SourceRange fullRange = {};
  std::vector<LocalPackageParamDef> parameters;
};

struct LocalPackageSpecDef {
  std::string schema;
  std::string name;
  std::string qualifiedName;
  SourceRange nameRange = {};
  SourceRange endNameRange = {};
  SourceRange schemaRange = {};
  std::vector<LocalPackageMemberDef> members;
};

struct LocalScriptObjectDef {
  SqlSymbolKind kind = SqlSymbolKind::None;
  std::string schema;
  std::string name;
  std::string qualifiedName;
  std::string signature;
  std::string targetTable;
  std::string detail;
  std::string documentation;
  SourceRange nameRange = {};
  SourceRange schemaRange = {};
};

std::string summarizePackageSpec(const LocalPackageSpecDef &spec);
std::string formatPackageSpecDoc(const LocalPackageSpecDef &spec);

void extractPackageSpecDef(const Compilation &comp,
                           std::size_t baseOffset,
                           std::vector<LocalPackageSpecDef> &out);

void extractScriptObjectDefs(const Compilation &comp,
                             std::size_t baseOffset,
                             std::vector<LocalScriptObjectDef> &out);

void extractRoutineObjectDef(const RoutineCompilation &rc,
                             const std::vector<Token> &routineTokens,
                             std::string_view routineText,
                             std::size_t baseOffset,
                             std::vector<LocalScriptObjectDef> &out);

const LocalPackageSpecDef *findPackageSpec(const std::vector<LocalPackageSpecDef> &specs,
                                           std::string_view schema,
                                           std::string_view name);

const LocalPackageMemberDef *findPackageMember(const LocalPackageSpecDef &spec,
                                               std::string_view name);

const LocalScriptObjectDef *findScriptObject(const std::vector<LocalScriptObjectDef> &objects,
                                             SqlSymbolKind kind,
                                             std::string_view name);

void enrichCatalogNamespaceHover(Dialect dialect,
                                 const CatalogSnapshot *catalog,
                                 const NameResolutionContext &names,
                                 SymbolInfo &info);

void enrichCatalogObjectHover(Dialect dialect,
                              const CatalogSnapshot *catalog,
                              const NameResolutionContext &names,
                              SymbolInfo &info);

bool inspectPackageSpecSymbol(Dialect dialect,
                              const Compilation &comp,
                              std::size_t baseOffset,
                              std::size_t localOffset,
                              const CatalogSnapshot *catalog,
                              const NameResolutionContext &names,
                              const std::vector<LocalPackageSpecDef> &specs,
                              SymbolInfo &out);

bool inspectRoutineSymbol(Dialect dialect,
                          const RoutineCompilation &rc,
                          const std::vector<Token> &routineTokens,
                          std::string_view routineText,
                          std::size_t baseOffset,
                          std::size_t localOffset,
                          const CatalogSnapshot *catalog,
                          const NameResolutionContext &names,
                          const std::vector<LocalPackageSpecDef> &specs,
                          const std::vector<LocalScriptObjectDef> &objects,
                          SymbolInfo &out);

} // namespace quesail::sql::compiler::symbol_detail
