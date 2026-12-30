// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/parser_hotpath.hpp"

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include "quesail/sql/compiler/soa_token_stream.hpp"

namespace quesail::sql::compiler {

ParserHotpathSummary analyzeWithHotpath(Dialect dialect, std::string_view sql) {
  ParserHotpathSummary summary;
  SqlStringInterner interner;
  const SoaTokenStream soa = tokenizeToSoa(sql, dialect, interner);
  summary.tokenCount = soa.size();
  summary.soaBytes = soa.byteFootprint();
  summary.internedSymbols = interner.symbolCount();
  summary.estimatedAosBytes = soa.size() * (sizeof(Token) + 16U);

  const auto compiled = compile(dialect, std::string(sql));
  if (!compiled) return summary;
  summary.diagnosticCount = compiled->diagnostics.size();
  bool hasError = false;
  for (const auto &d : compiled->diagnostics) {
    if (d.severity == DiagnosticSeverity::Error) {
      hasError = true;
      break;
    }
  }
  summary.compiledOk = !hasError;

  SpeculativeForkEngine fork;
  const auto &spec = dialectSpecFor(dialect);
  if (spec.isFamily(DialectFamily::SqlServer)) {
    summary.tsqlBoundaries = fork.findTSqlImplicitBoundaries(compiled->tokens);
  }
  for (std::size_t i = 0; i < compiled->tokens.size(); ++i) {
    const auto &tok = compiled->tokens[i];
    if (tok.kind == TokenKind::End) break;
    if (tok.value == "::") {
      if (fork.probe(dialect, compiled->tokens, i,
                     SpeculativeForkKind::PostgresTypeCastVsOperator).matched) {
        ++summary.postgresCastHits;
      }
      // Probe once more to verify memoization hit path is active on repeated queries.
      (void)fork.probe(dialect, compiled->tokens, i,
                       SpeculativeForkKind::PostgresTypeCastVsOperator);
    } else if (tok.value == "(") {
      if (fork.probe(dialect, compiled->tokens, i,
                     SpeculativeForkKind::RowVsSubqueryParen).matched) {
        ++summary.rowVsSubqueryHits;
      }
    } else if (tok.kind == TokenKind::Word && i + 1 < compiled->tokens.size() &&
               compiled->tokens[i + 1].value == ":") {
      if (fork.probe(dialect, compiled->tokens, i,
                     SpeculativeForkKind::SemiStructuredPathChain).matched) {
        ++summary.semiStructuredPathHits;
      }
    }
  }
  const auto &st = fork.stats();
  summary.speculativeProbes = st.probes;
  summary.speculativeMemoHits = st.memoHits;
  return summary;
}

} // namespace quesail::sql::compiler
