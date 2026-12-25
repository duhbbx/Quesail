#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include <cstddef>
#include <initializer_list>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quesail::sql::optimizer::ir_canonical_detail {

struct RenderFailure {
  compiler::Diagnostic diagnostic;
};

class CanonicalRelSqlRenderer {
  using Demand = std::vector<bool>;
  struct Input {
    const RelNode *node;
    std::string alias;
    Demand columns;
  };
  struct Cte {
    RelId root;
    compiler::CteMaterialization materialization;
    bool recursive;
  };
  struct ScalarDependency {
    RelId root;
    bool correlated;
  };
  enum class ExpressionScope { Scalar, Sort, Grouped, Windowed, GroupedWindow };

  const LogicalPlan &plan;
  OptimizerDialectPolicy policy;
  const compiler::GenerationOptions &options;
  std::map<compiler::QueryId, Cte> ctes;
  std::vector<compiler::QueryId> cteOrder;
  std::map<std::pair<compiler::QueryId, compiler::QueryId>, ScalarDependency> scalarInputs;
  std::optional<compiler::QueryId> recursiveScope;
  std::vector<Input *> outerInputs;
  std::size_t rowDepth = 0;
  std::string sql;
  std::size_t visits = 0;
  std::size_t nextAlias = 0;
  std::size_t pendingBytes = 0;

  // Core emitter & budget helpers (ir_rel_to_sql_canonical_expr.cpp)
  [[noreturn]] void fail(compiler::SourceRange origin, std::string message,
                         compiler::DiagnosticCode code = compiler::DiagnosticCode::UnsupportedSyntax) const;
  void visit(compiler::SourceRange origin);
  void write(std::string_view text);
  template <class Write> std::string collectSuffix(Write emit) {
    const auto begin = sql.size();
    emit();
    auto suffix = sql.substr(begin);
    sql.resize(begin);
    pendingBytes += suffix.size();
    return suffix;
  }
  void appendSuffix(const std::string &suffix);
  void identifier(std::string_view text);
  void tableAliasSpace();
  static std::string slotName(std::size_t ordinal);
  void column(Input &input, std::size_t i);
  const RelNode &node(RelId id);
  Input input(RelId id);
  const RelNode &unary(const RelNode &n);
  const RelNode &primary(const RelNode &n);
  static bool sameColumn(const ColumnRef &a, const ColumnRef &b);
  void sameShape(const RelNode &n, const RelNode &child);
  void label(const RelNode &n, std::size_t i, bool visible);
  template <class Field> void fields(const RelNode &n, const Demand &needed, bool visible, Field emit) {
    bool any = false;
    for (std::size_t i = 0; i < n.outputs.size(); ++i) {
      if (!needed[i]) continue;
      visit(n.origin);
      if (any) write(", ");
      emit(i);
      label(n, i, visible);
      any = true;
    }
    if (!any) write("1");
  }
  void inputColumns(const RelNode &n, Input &source, const Demand &needed, bool visible);
  void from(RelId id, const Input &source, std::size_t depth);

  // Expression, Rex, type, cast & predicate helpers (ir_rel_to_sql_canonical_expr.cpp)
  const compiler::ModelExpression &exprAt(compiler::QueryId qid, compiler::ExprId eid) const;
  const compiler::ModelExpression *tryExprAt(RexId id) const;
  const compiler::ModelExpression &modelExprAt(RexId id) const;
  std::optional<ColumnRef> scopedModelCol(compiler::QueryId qid, compiler::ExprId eid,
                                          compiler::QueryId scope, bool allowArray) const;
  void expression(compiler::QueryId qid, compiler::ExprId eid,
                  std::initializer_list<Input *> scope,
                  ExpressionScope mode = ExpressionScope::Scalar);
  void renderRexExpr(RexId rid, std::initializer_list<Input *> scope, ExpressionScope mode);
  bool rexMatchesScope(RexId rid, std::initializer_list<Input *> scope, std::size_t depth = 0) const;
  static bool hasPredicates(const RelNode &n);
  void emitKey(const RelNode &n, std::size_t i, std::initializer_list<Input *> scope,
               ExpressionScope mode = ExpressionScope::Scalar);
  void predicates(const RelNode &n, std::initializer_list<Input *> scope,
                  ExpressionScope mode = ExpressionScope::Scalar);
  void scalarTypeSql(const compiler::SqlType &type, compiler::SourceRange origin);
  void typeSql(compiler::TypeId id, compiler::SourceRange origin);
  void unpivotText(std::string_view value, compiler::SourceRange origin);
  void groupKeys(const std::vector<RexId> &rexKeys, Input &source);
  void groupBy(const RelNode &group, Input &source);
  void order(const RelNode &n, Input &source);
  void page(const RelNode &n, const RelNode *ordering = nullptr);
  std::optional<int> integerWidth(RelId id, std::size_t column, std::size_t depth = 0);
  bool exactNumericUnionState(RelId id, std::size_t ordinal);
  const compiler::SqlType *directUnionFieldType(RelId id, std::size_t ordinal, std::size_t depth = 0);
  bool isNullAwareAntiJoin(const RelNode &join) const;
  std::optional<std::pair<ColumnRef, ColumnRef>> boundJoinKeys(const RelNode &join,
                                                               const JoinKeyPair &keys) const;
  std::optional<std::pair<ColumnRef, ColumnRef>> resolveMembershipColumns(const RelNode &join) const;
  std::optional<std::pair<ColumnRef, ColumnRef>> resolveCorrelationColumns(const RelNode &join) const;
  void integerArrayArgument(RexId ref, Input &source);

  // Relational operator & CTE emitters (ir_rel_to_sql_canonical_ops.cpp)
  void values(const RelNode &n, const Demand &needed, bool visible);
  void scan(const RelNode &n, const compiler::ModelStatement &q, const Demand &needed, bool visible,
            const compiler::TableSampling *sampling = nullptr);
  static std::string cteName(compiler::QueryId id);
  const compiler::ModelTable &relationalBinding(const RelNode &n);
  void discoverCtes(RelId id, std::vector<bool> &done, std::vector<bool> &active, std::size_t depth);
  void recursiveDefinition(compiler::QueryId owner, const Cte &definition);
  void verifyWorkingTable(const RelNode &n);
  void workingFrom(const Input &source);
  void workingTable(const RelNode &n, const Demand &needed, bool visible);
  void recursiveStep(RelId id, const Demand &needed);
  void emitCtes();
  void positionalProjection(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void distinctRows(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void scalarCalc(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void project(const RelNode &n, const compiler::ModelStatement &q, const Demand &needed,
               bool visible, std::size_t depth);
  void groupingUnion(const RelNode &n, const compiler::ModelStatement &query, const Demand &needed,
                     bool visible, std::size_t depth);
  void coerce(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void setMembership(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void setBranchAggregate(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void setOperation(const RelNode &n, const compiler::ModelStatement &query, const Demand &needed,
                    bool visible, std::size_t depth);
  void membership(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void rowExpansion(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void pivot(const RelNode &n, const compiler::ModelStatement &q, const Demand &needed,
             bool visible, std::size_t depth);
  void unpivot(const RelNode &n, const compiler::ModelStatement &q, const Demand &needed,
               bool visible, std::size_t depth);
  void join(const RelNode &n, const Demand &needed, bool visible, std::size_t depth);
  void rows(RelId id, const Demand &needed, bool visible, std::size_t depth);

public:
  CanonicalRelSqlRenderer(const LogicalPlan &p, const compiler::GenerationOptions &limits,
                          compiler::DialectProfile target);
  std::string run(RelId root);
};

compiler::GeneratedSql renderCanonicalRelSql(
    const LogicalPlan &plan, RelId root, compiler::DialectProfile target,
    const compiler::GenerationOptions &options = {});

} // namespace quesail::sql::optimizer::ir_canonical_detail
