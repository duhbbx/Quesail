#include "quesail/sql/optimizer/ir_flat_render.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"

namespace quesail::sql::optimizer {

compiler::GeneratedSql renderFlatSingleBlockSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options) {
  return renderMultiBlockRelSql(plan, root, target, options);
}

} // namespace quesail::sql::optimizer
