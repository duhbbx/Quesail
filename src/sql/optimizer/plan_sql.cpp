#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include <algorithm>

namespace quesail::sql::optimizer {
using namespace compiler;

GeneratedSql generatePlanSql(const LogicalPlan &plan, RelId root,
                             DialectProfile target, GenerationOptions options,
                             PlanSqlStyle style) {
  return renderUnifiedRelSql(plan, root, target, options, style);
}

GeneratedSql generatePlanSql(const LogicalPlan &plan, RelId root,
                             DialectProfile target, GenerationOptions options) {
  return renderUnifiedRelSql(plan, root, target, options, PlanSqlStyle::Auto);
}

GeneratedSql generatePlanSql(const LogicalPlan &plan, RelId root,
                             GenerationOptions options) {
  return renderUnifiedRelSql(plan, root, plan.program.sourceProfile(), options,
                             PlanSqlStyle::Auto);
}

GeneratedSql generatePlanSql(const OptimizationResult &result,
                             DialectProfile target, GenerationOptions options,
                             PlanSqlStyle style) {
  if (!result.diagnostics.empty()) return {{}, result.diagnostics};
  if (!result.best.root)
    return {{}, {{DiagnosticCode::InvalidQueryShape, {}, "optimization has no selected plan"}}};
  const auto &plan = result.logical;
  const auto fallback = result.heuristicRoot ? result.heuristicRoot : plan.root;
  if (result.best.root && result.best.root < result.best.nodes.size()) {
    const auto selected = result.best.nodes[result.best.root].logical;
    if (selected && selected != fallback && selected != plan.root &&
        selected < plan.nodes.size() && fallback < plan.nodes.size()) {
      const auto &output = plan.nodes[selected].outputs, &expected = plan.nodes[fallback].outputs;
      if (output.size() == expected.size() &&
          std::equal(output.begin(), output.end(), expected.begin(),
                     [](const auto &a, const auto &b) {
                       return a.query == b.query && a.table == b.table && a.name == b.name;
                     })) {
        auto sql = renderUnifiedRelSql(plan, selected, target, options, style);
        if (sql.ok() ||
            (!sql.diagnostics.empty() && sql.diagnostics.front().code == DiagnosticCode::Stopped))
          return sql;
      }
    }
  }
  return renderUnifiedRelSql(plan, fallback, target, options, style);
}

GeneratedSql generatePlanSql(const OptimizationResult &result,
                             DialectProfile target, GenerationOptions options) {
  return generatePlanSql(result, target, std::move(options), PlanSqlStyle::Auto);
}

GeneratedSql generatePlanSql(const OptimizationResult &result,
                             GenerationOptions options) {
  return generatePlanSql(result, result.logical.program.sourceProfile(),
                         std::move(options), PlanSqlStyle::Auto);
}

} // namespace quesail::sql::optimizer
