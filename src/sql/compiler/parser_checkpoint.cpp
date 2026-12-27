// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "parser.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include <exception>

namespace quesail::sql::compiler {

ParserCheckpoint::ParserCheckpoint(Parser &parser) noexcept
    : parser_(&parser), cursor_(parser.cursor_), depth_(parser.depth_),
      syntaxNodes_(parser.syntaxNodes_), caseDepth_(parser.caseDepth_),
      statementRecovered_(parser.statementRecovered_),
      diagnosticsCount_(parser.context_.diagnostics.size()),
      analysisDiagnosticsCount_(parser.analysisDiagnostics_.size()),
      identifierRangesCount_(parser.context_.identifierRanges.size()),
      ddlOptionListsCount_(parser.context_.ddlOptionLists.size()),
      ddlOptionKeywordsCount_(parser.context_.ddlOptionKeywords.size()),
      parsedExprCount_(parser.parsed_.expressions.size()),
      parsedQueryCount_(parser.parsed_.queries.size()),
      initialUncaught_(std::uncaught_exceptions()),
      active_(true) {
  if (parser.cstRecorder_) {
    const auto cp = parser.cstRecorder_->checkpoint();
    cstSpanCount_ = cp.spanCount;
    cstMissingCount_ = cp.missingCount;
    cstCompletedCount_ = cp.completedCount;
  }
}

ParserCheckpoint::ParserCheckpoint(ParserCheckpoint &&other) noexcept
    : parser_(other.parser_), cursor_(other.cursor_), depth_(other.depth_),
      syntaxNodes_(other.syntaxNodes_), caseDepth_(other.caseDepth_),
      statementRecovered_(other.statementRecovered_),
      cstSpanCount_(other.cstSpanCount_), cstMissingCount_(other.cstMissingCount_),
      cstCompletedCount_(other.cstCompletedCount_),
      diagnosticsCount_(other.diagnosticsCount_),
      analysisDiagnosticsCount_(other.analysisDiagnosticsCount_),
      identifierRangesCount_(other.identifierRangesCount_),
      ddlOptionListsCount_(other.ddlOptionListsCount_),
      ddlOptionKeywordsCount_(other.ddlOptionKeywordsCount_),
      parsedExprCount_(other.parsedExprCount_),
      parsedQueryCount_(other.parsedQueryCount_),
      initialUncaught_(other.initialUncaught_),
      active_(other.active_) {
  other.active_ = false;
  other.parser_ = nullptr;
}

ParserCheckpoint::~ParserCheckpoint() noexcept {
  if (!active_) return;
  // Preserve diagnostics when an uncaught ParseFailure unwinds to statement
  // recovery; explicit restore() / non-throwing exits roll back everything.
  restoreState(true, std::uncaught_exceptions() != initialUncaught_);
}

void ParserCheckpoint::restoreState(bool truncateParsed, bool keepDiagnostics) noexcept {
  if (!parser_) return;
  parser_->cursor_ = cursor_;
  parser_->depth_ = depth_;
  parser_->syntaxNodes_ = syntaxNodes_;
  parser_->caseDepth_ = caseDepth_;
  parser_->statementRecovered_ = statementRecovered_;
  if (parser_->cstRecorder_)
    parser_->cstRecorder_->rollback({cstSpanCount_, cstMissingCount_, cstCompletedCount_});
  if (!keepDiagnostics) {
    if (parser_->context_.diagnostics.size() > diagnosticsCount_)
      parser_->context_.diagnostics.resize(diagnosticsCount_);
    if (parser_->analysisDiagnostics_.size() > analysisDiagnosticsCount_)
      parser_->analysisDiagnostics_.resize(analysisDiagnosticsCount_);
  }
  if (parser_->context_.identifierRanges.size() > identifierRangesCount_)
    parser_->context_.identifierRanges.resize(identifierRangesCount_);
  if (parser_->context_.ddlOptionLists.size() > ddlOptionListsCount_)
    parser_->context_.ddlOptionLists.resize(ddlOptionListsCount_);
  if (parser_->context_.ddlOptionKeywords.size() > ddlOptionKeywordsCount_)
    parser_->context_.ddlOptionKeywords.resize(ddlOptionKeywordsCount_);
  if (truncateParsed) {
    if (parser_->parsed_.expressions.size() > parsedExprCount_)
      parser_->parsed_.expressions.resize(parsedExprCount_);
    if (parser_->parsed_.queries.size() > parsedQueryCount_)
      parser_->parsed_.queries.resize(parsedQueryCount_);
  }
}

void ParserCheckpoint::restoreCursorAndCst() noexcept { restoreState(false, false); }
void ParserCheckpoint::restore() noexcept { restoreState(true, false); }

ParserCheckpoint Parser::makeCheckpoint() noexcept { return ParserCheckpoint(*this); }

} // namespace quesail::sql::compiler
