#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler::detail {

// Shared by the parser, completion and the native emitter. LOGICAL is
// standalone on StarRocks but introduces LOGICAL PLAN on Doris.
struct OlapExplainOption {
  OlapExplainMode mode;
  const char *word;
  bool starRocks, doris, dorisStage;
  bool available(SqlExtension extension) const {
    return extension == SqlExtension::StarRocks ? starRocks : isDorisGrammar(extension) && doris;
  }
  bool requiresPlan(SqlExtension extension) const {
    return isDorisGrammar(extension) && dorisStage;
  }
  bool acceptsProcess(SqlExtension extension) const {
    return isDorisGrammar(extension) && (dorisStage || mode == OlapExplainMode::Plan);
  }
};

inline constexpr OlapExplainOption olapExplainOptions[] = {
    {OlapExplainMode::Verbose, "VERBOSE", true, true, false},
    {OlapExplainMode::Logical, "LOGICAL", true, true, true},
    {OlapExplainMode::Costs, "COSTS", true, false, false},
    {OlapExplainMode::Scheduler, "SCHEDULER", true, false, false},
    {OlapExplainMode::Analyze, "ANALYZE", true, false, false},
    {OlapExplainMode::Tree, "TREE", false, true, false},
    {OlapExplainMode::Graph, "GRAPH", false, true, false},
    {OlapExplainMode::Plan, "PLAN", false, true, false},
    {OlapExplainMode::Parsed, "PARSED", false, true, true},
    {OlapExplainMode::Analyzed, "ANALYZED", false, true, true},
    {OlapExplainMode::Rewritten, "REWRITTEN", false, true, true},
    {OlapExplainMode::Optimized, "OPTIMIZED", false, true, true},
    {OlapExplainMode::Physical, "PHYSICAL", false, true, true},
    {OlapExplainMode::Shape, "SHAPE", false, true, true},
    {OlapExplainMode::Memo, "MEMO", false, true, true},
    {OlapExplainMode::Distributed, "DISTRIBUTED", false, true, true},
    {OlapExplainMode::All, "ALL", false, true, true}
};

inline const OlapExplainOption *olapExplainOption(OlapExplainMode mode) {
  for (const auto &option : olapExplainOptions)
    if (option.mode == mode) return &option;
  return nullptr;
}
inline const OlapExplainOption *olapExplainOption(std::string_view word, SqlExtension extension) {
  for (const auto &option : olapExplainOptions)
    if (option.word == word && option.available(extension)) return &option;
  return nullptr;
}
inline bool olapExplainSource(OlapExplainMode mode, StatementKind kind) {
  return kind == StatementKind::Select || kind == StatementKind::Insert ||
         (mode != OlapExplainMode::Analyze && (kind == StatementKind::Update || kind == StatementKind::Delete));
}

} // namespace quesail::sql::compiler::detail
