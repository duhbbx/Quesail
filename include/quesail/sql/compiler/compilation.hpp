// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "model_ir.hpp"
#include "language_options.hpp"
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

} // namespace quesail::sql::compiler
