// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "model_ir.hpp"
#include "expected_tokens.hpp"

namespace quesail::sql::cst {
struct GreenNode;
} // namespace quesail::sql::cst

namespace quesail::sql::compiler {

struct ParseArena;

struct SqlServerBatchAnalysis {
  std::vector<std::shared_ptr<const TableDefinition>> resultSets;
  bool resultCountKnown = false;
  std::vector<Diagnostic> advisories;
};
// A SELECT item of a CTE/derived table which no enclosing query reads.
// This is not a diagnostic or a guarantee that removing the item is safe.
struct UnreferencedOutput {
  QueryId producer = 0;
  std::size_t ordinal = 0; // Zero based, before any consumer-specific aliases.
  SourceRange range = {};
  SourceRange declaredName = {}; // Optional CTE / derived column list entry.
};
struct Compilation {
  Compilation(Dialect dialect, std::string sql, LanguageOptions options,
              std::string file);
  Dialect dialect;
  LanguageOptions options;
  SourceBuffer source;
  NameResolutionContext names;
  std::vector<Token>
      tokens; // Includes comments for future source-preserving tooling.
  std::shared_ptr<ParseArena> parseArena_;
  std::shared_ptr<const cst::GreenNode> cstRoot;
  std::vector<SourceRange>
      identifierRanges; // Source roles for non-destructive formatting.
  std::vector<std::vector<SourceRange>> ddlOptionLists;
  std::vector<SourceRange> ddlOptionKeywords;
  ModelProgram model;
  std::vector<Diagnostic> diagnostics;
  std::optional<std::size_t> selectArity;
  std::shared_ptr<const TableDefinition> queryOutput;
  std::shared_ptr<const SqlServerBatchAnalysis> sqlServerBatch;
  std::vector<UnreferencedOutput> unreferencedOutputs;
  bool syntaxValid = false;
  std::size_t lookaheadMemoHits = 0;
  ExpectedTokenSet expectedTokens;
  bool ok() const { return syntaxValid && diagnostics.empty(); }
  void report(DiagnosticCode code, SourceRange range, std::string message,
              std::string expected = {}, std::string found = {});
};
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
struct GenerationOptions {
  std::size_t maxBytes = 2 * 1024 * 1024, maxNesting = 128, maxVisits = 250000;
  std::function<bool()> shouldStop;
  struct LocalName {
    std::string scope, name;
    std::size_t positional = 0; // PostgreSQL parameter declared without a name.
  };
  std::vector<LocalName> localNames;
  bool compactExpressions = false;
};
struct GeneratedSql {
  std::string sql;
  std::vector<Diagnostic> diagnostics;
  bool ok() const { return diagnostics.empty(); }
};
// Generates canonical SQL solely from the owning IR. Unsupported constructs or
// unsafe cross-dialect semantics fail atomically with no partial SQL output.
GeneratedSql generateSql(const ModelProgram &, Dialect target,
                         GenerationOptions options = {});
GeneratedSql generateSql(const ModelProgram &, DialectProfile target,
                         GenerationOptions options = {});
// The resolver gets every column name or positional output reference in
// this expression. Returned components are always quoted as identifiers.
using ExpressionColumnResolver = std::function<std::optional<std::vector<std::string>>(QueryId, ExprId)>;
// An optional backend can supply an already rendered nested SELECT, without a semicolon.
using ExpressionQueryResolver = std::function<std::optional<std::string>(QueryId)>;
GeneratedSql generateExpression(const ModelProgram &, QueryId, ExprId, Dialect,
                                GenerationOptions options = {},
                                ExpressionColumnResolver columns = {},
                                ExpressionQueryResolver subqueries = {});
GeneratedSql generateExpression(const ModelProgram &, QueryId, ExprId, DialectProfile,
                                GenerationOptions options = {},
                                ExpressionColumnResolver columns = {},
                                ExpressionQueryResolver subqueries = {});
GeneratedSql generateTypeSql(const BasicTypeSpec<std::vector<std::string>>&,Dialect);
std::string dumpAST(const Compilation &compilation);
std::string dumpModel(const Compilation &compilation,
                      std::size_t maxBytes = 16 * 1024 * 1024);

} // namespace quesail::sql::compiler
