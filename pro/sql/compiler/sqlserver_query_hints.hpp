#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
struct SqlServerHintSpec {
  SqlServerQueryHintKind kind;
  std::string_view spelling;
  bool number = false;
};
inline constexpr SqlServerHintSpec sqlServerHintSpecs[] = {
    {SqlServerQueryHintKind::Recompile, "RECOMPILE"},
    {SqlServerQueryHintKind::UseHint, "USE HINT"},
    {SqlServerQueryHintKind::ForceOrder, "FORCE ORDER"},
    {SqlServerQueryHintKind::KeepPlan, "KEEP PLAN"},
    {SqlServerQueryHintKind::KeepFixedPlan, "KEEPFIXED PLAN"},
    {SqlServerQueryHintKind::OptimizeUnknown, "OPTIMIZE FOR UNKNOWN"},
    {SqlServerQueryHintKind::MaxDop, "MAXDOP", true},
    {SqlServerQueryHintKind::MaxRecursion, "MAXRECURSION", true},
    {SqlServerQueryHintKind::Fast, "FAST", true},
    {SqlServerQueryHintKind::HashJoin, "HASH JOIN"},
    {SqlServerQueryHintKind::MergeJoin, "MERGE JOIN"},
    {SqlServerQueryHintKind::LoopJoin, "LOOP JOIN"},
    {SqlServerQueryHintKind::HashGroup, "HASH GROUP"},
    {SqlServerQueryHintKind::OrderGroup, "ORDER GROUP"},
    {SqlServerQueryHintKind::HashUnion, "HASH UNION"},
    {SqlServerQueryHintKind::MergeUnion, "MERGE UNION"},
    {SqlServerQueryHintKind::ConcatUnion, "CONCAT UNION"},
};
inline const SqlServerHintSpec *sqlServerHintSpec(SqlServerQueryHintKind kind) {
  for (const auto &spec : sqlServerHintSpecs)
    if (spec.kind == kind) return &spec;
  return nullptr;
}
} // namespace quesail::sql::compiler
