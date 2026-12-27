#include "quesail/sql/compiler/extremum.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "interpreter_internal.hpp"
#include "optimizer_internal.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <deque>
#include <iterator>
#include <limits>
#include <locale>
#include <map>
#include <new>
#include <numeric>
#include <sstream>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace interpreter_eval_detail {
using namespace compiler;
using namespace interpreter_detail;
using Rows = std::vector<LocalRow>;

enum class Truth { Null, False, True };
enum class AggregateKind { Count, Sum, SumNumeric, Average, Min, Max, Mode, PercentileDisc };
struct AggregateTerm {
  AggregateKind kind;
  SourceRange origin;
  Scalar argument, filter;
  bool distinct;
  bool descending = false;
  std::optional<double> fraction;
};
struct OrderedCounts {
  std::map<std::int64_t, std::size_t> frequencies;
  std::size_t rows = 0, modeFrequency = 0;
};
struct Accumulator {
  LocalValue value;
  std::set<LocalValue> seen;
  std::uint32_t averageCount = 0;
  std::unique_ptr<OrderedCounts> ordered;
};
enum class Ranking { RowNumber, Rank, DenseRank };
enum class FrameUnit { Rows, Peers, NumericRange };
struct FrameBound {
  WindowBound kind;
  std::uint64_t offset = 0;
};
struct WindowFrame {
  FrameUnit unit = FrameUnit::Peers;
  FrameBound start{WindowBound::UnboundedPreceding};
  FrameBound end{WindowBound::CurrentRow};
  WindowExclusion exclusion = WindowExclusion::None;
};
struct TileBuckets {
  std::size_t count = 0;
  Scalar countExpression;
};
struct FrameValue {
  Scalar value, positionExpression;
  std::size_t position = 1;
  bool fromEnd = false;
};
struct OffsetValue {
  Scalar value, fallback, offsetExpression;
  std::size_t offset = 1;
  bool following = false;
};
struct WindowTerm {
  std::variant<Ranking, TileBuckets, FrameValue, OffsetValue, AggregateTerm> function;
  SourceRange origin;
  std::vector<Scalar> partition, order;
  std::vector<bool> descending;
  std::vector<std::string> nullOrdering;
  WindowFrame frame;
  bool sumZero = false;
  bool ignoreNulls = false;
};
struct WindowOrder {
  Rows partitions, keys;
  std::vector<std::size_t> order;
};
struct EvalHost {
  bool sqlite = false;
  bool binaryTextComparison = false;
  std::size_t maxDepth = 0;
  std::size_t &evaluationDepth;
  std::deque<LocalRow> &evaluationStacks;
  const std::vector<IntegerArrayLiteral> &arrayLiterals;
  std::function<void(SourceRange, std::size_t)> step;
  std::function<void(SourceRange, std::size_t)> charge;
  std::function<LocalValue(const Instruction &, const LocalValue &, const LocalRow &)> subqueryValue;
};

std::optional<Op> scalarOperation(const ModelExpression &e);
LocalValue eval(EvalHost &host, const Scalar &scalar, const LocalRow &row);
void accumulate(EvalHost &host, const AggregateTerm &term, Accumulator &result, const LocalRow &row);
LocalValue finishAggregate(EvalHost &host, const AggregateTerm &term, const Accumulator &state);
void windowRows(EvalHost &host, const WindowTerm &term, const WindowOrder &layout, Rows &rows, std::size_t slot);
} // namespace interpreter_eval_detail
class PreparedLocalQuery {
public:
  const LogicalPlan plan;
  const std::vector<LocalParameter> parameters;
  const std::size_t accountedBytes;

  PreparedLocalQuery(LogicalPlan logical, std::vector<LocalParameter> inputs, std::size_t bytes)
      : plan(std::move(logical)), parameters(std::move(inputs)), accountedBytes(bytes) {}
};

namespace {
using namespace compiler;
using namespace interpreter_detail;
using Rows = std::vector<LocalRow>;
using Clock = std::chrono::steady_clock;

class Interpreter {
  const LogicalPlan &plan;
  LogicalPlan *mutablePlan = nullptr;
  const InterpreterLimits &limits;
  Clock::time_point deadline;
  bool sqlite;
  RelationProvider *relations;
  const LocalRow *parameters;
  struct ModelRef { QueryId query = 0; ExprId expression = 0; };
  using Truth = interpreter_eval_detail::Truth;
  using AggregateKind = interpreter_eval_detail::AggregateKind;
  using AggregateTerm = interpreter_eval_detail::AggregateTerm;
  using OrderedCounts = interpreter_eval_detail::OrderedCounts;
  using Accumulator = interpreter_eval_detail::Accumulator;
  using Ranking = interpreter_eval_detail::Ranking;
  using FrameUnit = interpreter_eval_detail::FrameUnit;
  using FrameBound = interpreter_eval_detail::FrameBound;
  using WindowFrame = interpreter_eval_detail::WindowFrame;
  using TileBuckets = interpreter_eval_detail::TileBuckets;
  using FrameValue = interpreter_eval_detail::FrameValue;
  using OffsetValue = interpreter_eval_detail::OffsetValue;
  using WindowTerm = interpreter_eval_detail::WindowTerm;
  using WindowOrder = interpreter_eval_detail::WindowOrder;
  interpreter_eval_detail::EvalHost evalHost() {
    return interpreter_eval_detail::EvalHost{
        sqlite,
        limits.binaryTextComparison,
        limits.maxDepth,
        evaluationDepth,
        evaluationStacks,
        arrayLiterals,
        [this](SourceRange at, std::size_t count) { step(at, count); },
        [this](SourceRange at, std::size_t count) { charge(at, count); },
        [this](const Instruction &op, const LocalValue &value, const LocalRow &row) {
          return subqueryValue(op, value, row);
        }};
  }
  const ModelExpression &exprAt(ModelRef ref) const { return modelQuery(plan, ref.query).expressions.at(ref.expression); }
  const ModelExpression &exprAt(QueryId q, ExprId e) const { return modelQuery(plan, q).expressions.at(e); }
  ModelRef refOf(RexId id) const { const auto [q, e] = rexProvenance(plan, id); return {q, e}; }
  RexId arrayRexId(ModelRef ref, SourceRange at) {
    for (std::size_t i = 1; i < plan.rex.nodes.size(); ++i)
      if (rexProvenance(plan, static_cast<RexId>(i)) == std::pair<QueryId, ExprId>{ref.query, ref.expression}) return static_cast<RexId>(i);
    if (!mutablePlan) return 0;
    const auto &e = exprAt(ref); charge(at, sizeof(RexNode)); RexNode rn;
    rn.kind = RexKind::ModelRef; rn.sqlType = e.sqlType; rn.origin = e.origin;
    rn.modelRef.query = ref.query; rn.modelRef.expression = ref.expression;
    if (mutablePlan->rex.nodes.empty()) mutablePlan->rex.nodes.emplace_back();
    mutablePlan->rex.nodes.push_back(std::move(rn)); return static_cast<RexId>(mutablePlan->rex.nodes.size() - 1);
  }
  std::optional<std::int64_t> exactIntLiteral(ModelRef ref) const {
    const auto &e = exprAt(ref); const auto *n = &e; bool neg = false;
    if (e.kind == ModelExprKind::Unary && e.operands.size() == 1 && (e.value == "+" || e.value == "-")) { neg = e.value == "-"; n = &exprAt(ref.query, e.operands.front()); }
    if (n->kind != ModelExprKind::Number || n->value.empty() || n->value.size() > 32 || n->value.find_first_not_of("0123456789") != std::string::npos) return {};
    std::uint64_t m = 0; const auto *end = n->value.data() + n->value.size();
    if (const auto r = std::from_chars(n->value.data(), end, m); r.ec != std::errc{} || r.ptr != end) return {};
    if (neg && m == std::uint64_t(INT64_MAX) + 1) return INT64_MIN;
    return m > std::uint64_t(INT64_MAX) ? std::nullopt : std::optional<std::int64_t>(neg ? -static_cast<std::int64_t>(m) : static_cast<std::int64_t>(m));
  }
  std::optional<ColumnRef> boundScalarCol(ModelRef ref) const {
    const auto &e = exprAt(ref); const auto &t = plan.program.types.get(e.sqlType);
    if (t.family == TypeFamily::Unknown || t.family == TypeFamily::Null || t.arrayDimensions || t.sqliteAffinity || !t.opaqueName.empty() || e.kind != ModelExprKind::Name || e.localSymbol || e.outputColumn || !e.binding || !e.extraOrEmpty().coalescedBindings.empty() || e.binding->scope != ref.query) return {};
    const auto &q = modelQuery(plan, ref.query); if (e.binding->table >= q.tables.size()) return {};
    const auto &def = q.tables[e.binding->table].definition;
    return (!def || e.binding->column >= def->columns.size()) ? std::nullopt : std::optional<ColumnRef>{{ref.query, e.binding->table, def->columns[e.binding->column].name}};
  }
  bool sameIntType(ModelRef a, ModelRef b) const {
    const auto &lt = plan.program.types.get(exprAt(a).sqlType), &rt = plan.program.types.get(exprAt(b).sqlType);
    return lt.family == TypeFamily::Integer && rt.family == TypeFamily::Integer && lt.bits && lt.bits == rt.bits && lt.unsignedInteger && lt.unsignedInteger == rt.unsignedInteger && lt.flavor == rt.flavor;
  }
  void pushRexWork(RexId rid, std::vector<ModelRef> &work) const {
    for (std::vector<RexId> st{rid}; !st.empty();) {
      const RexId cur = st.back(); st.pop_back(); if (!cur || cur >= plan.rex.nodes.size()) continue;
      if (const auto mr = refOf(cur); mr.query && mr.expression) work.push_back(mr);
      else { const auto &rn = plan.rex.get(cur); st.insert(st.end(), rn.args.begin(), rn.args.end()); }
    }
  }
  std::map<std::pair<QueryId,std::size_t>,std::vector<bool>> scanColumns;
  std::size_t steps = 0, bytes = 0;
  std::size_t relationalDepth = 0, evaluationDepth = 0;
  std::deque<LocalRow> evaluationStacks;
  std::vector<IntegerArrayLiteral> arrayLiterals;
  struct SubqueryPlan { RelId root; bool correlated; };
  struct SubqueryRows {
    Rows rows;
    std::optional<std::set<LocalValue>> membership;
  };
  std::map<std::pair<QueryId, QueryId>, SubqueryPlan> subqueries;
  std::map<RelId, SubqueryRows> subqueryCache;
  struct CapturedRow {
    const RelNode &schema;
    const LocalRow &row;
    std::map<RelId, SubqueryRows> subqueries;
  };
  std::deque<CapturedRow> capturedRows;
  struct WorkingRows {
    const Rows &rows;
    RelId seed;
    std::size_t width;
  };
  std::map<QueryId, WorkingRows> working;
  struct ComputedBindings {
    QueryId query;
    std::map<ExprId, std::size_t> terms;
    std::optional<std::set<std::size_t>> groupedColumns;
  };
  struct GroupedRows {
    const RelNode &schema;
    ComputedBindings bindings;
    Rows rows;
  };

  [[noreturn]] static void fail(SourceRange at, std::string message,
                                DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) {
    throw RuntimeFailure{{code, at, std::move(message)}};
  }
  static void requireNonText(const LocalValue &value, SourceRange at) {
    if (std::holds_alternative<LocalText>(value))
      fail(at, "local text comparison requires a verified collation");
  }
  void step(SourceRange at, std::size_t count = 1) {
    if (count > limits.maxSteps - steps)
      fail(at, "local interpreter exceeded its work budget", DiagnosticCode::ResourceLimit);
    steps += count;
    if (limits.shouldStop && limits.shouldStop())
      fail(at, "local interpretation cancelled", DiagnosticCode::Stopped);
    if (Clock::now() >= deadline)
      fail(at, "local interpreter exceeded its time budget", DiagnosticCode::ResourceLimit);
  }
  void charge(SourceRange at, std::size_t count) {
    if (count > (limits.maxBytes - bytes) / 2)
      fail(at, "local interpreter exceeded its allocation budget", DiagnosticCode::ResourceLimit);
    bytes += count * 2;
  }
  void rowBudget(SourceRange at, std::size_t width, std::size_t count) {
    if (count > limits.maxRows)
      fail(at, "local interpreter exceeded its row budget", DiagnosticCode::ResourceLimit);
    charge(at, count * (sizeof(LocalRow) + width * sizeof(LocalValue)));
  }
  LocalValue boolean(bool value) const {
    if (sqlite) return std::int64_t(value);
    return value;
  }
  Truth truth(const LocalValue &value, SourceRange at) const {
    if (isNull(value)) return Truth::Null;
    if (auto boolean = std::get_if<bool>(&value)) return *boolean ? Truth::True : Truth::False;
    if (sqlite) {
      if (auto integer = std::get_if<std::int64_t>(&value)) return *integer ? Truth::True : Truth::False;
    }
    fail(at, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
  }
  LocalValue truthValue(Truth value) const {
    return value == Truth::Null ? LocalValue{std::monostate{}} : boolean(value == Truth::True);
  }
  static std::int64_t integer(const std::string &text, SourceRange at) {
    const auto value=exactIntegerText(text);
    if (!value) fail(at,"local evaluator supports only exact signed integer literals");
    return *value;
  }
  LocalValue integerLiteral(const ModelExpression &expression,const std::string &text) {
    if (!sqlite && numericType(plan.program.types.get(expression.sqlType))) {
      const auto decimal=LocalNumeric::parse(text);
      if (!decimal) fail(expression.origin,"local numeric literals require a plain decimal within 27 integer and 27 fractional digits");
      charge(expression.origin,LocalNumeric::storageBytes);
      return *decimal;
    }
    return integer(text,expression.origin);
  }
  static LocalNumeric numericValue(const LocalValue &value,SourceRange origin) {
    if (const auto *numeric=std::get_if<LocalNumeric>(&value)) return *numeric;
    if (const auto *integer=std::get_if<std::int64_t>(&value)) return LocalNumeric(*integer);
    fail(origin,"local numeric operation requires an exact integer value");
  }
  static bool int32(std::int64_t value) {
    return value >= std::numeric_limits<std::int32_t>::min() &&
           value <= std::numeric_limits<std::int32_t>::max();
  }
  void instruction(Scalar &out, Instruction entry) {
    charge(entry.origin, sizeof(entry));
    out.push_back(std::move(entry));
  }
  std::size_t registerIntegerArray(ModelRef ref,SourceRange at) {
    const auto rid=arrayRexId(ref,at);
    if (!rid) fail(at,"local array operation requires a signed integer array literal");
    constexpr auto cellSize=sizeof(std::optional<std::int64_t>);
    const auto elementBudget=std::min<std::size_t>(65536,(limits.maxBytes-bytes)/(2*cellSize));
    auto array=postgresIntegerArrayLiteral(plan,rid,elementBudget,[&](auto work) { step(at,work); });
    if (array.status==IntegerArrayStatus::ResourceLimit)
      fail(at,"local integer array exceeds the literal budget",DiagnosticCode::ResourceLimit);
    if (array.status!=IntegerArrayStatus::Ready)
      fail(at,"local array operation requires a signed integer array literal");
    charge(at,sizeof(array)+array.elements.size()*cellSize+
              array.dimensions.size()*sizeof(IntegerArrayLiteral::Dimension));
    const auto slot=arrayLiterals.size();
    arrayLiterals.push_back(std::move(array));
    return slot;
  }
  std::size_t binding(const ModelExpression &expression, const RelNode *input) const {
    if (!input || !expression.binding || !expression.extraOrEmpty().coalescedBindings.empty())
      fail(expression.origin, "local evaluator requires a directly bound input column");
    const auto &column = *expression.binding;
    const auto &owner = modelQuery(plan, column.scope);
    if (column.table >= owner.tables.size() || !owner.tables[column.table].definition ||
        column.column >= owner.tables[column.table].definition->columns.size())
      fail(expression.origin, "invalid local input column", DiagnosticCode::InvalidQueryShape);
    const auto &name = owner.tables[column.table].definition->columns[column.column].name;
    std::optional<std::size_t> slot;
    for (std::size_t i = 0; i < input->outputs.size(); ++i) {
      const auto &output = input->outputs[i];
      if (column.scope == output.query && column.table == output.table && name == output.name) {
        if (slot) fail(expression.origin, "local input column identity is ambiguous");
        slot = i;
      }
    }
    if (!slot) fail(expression.origin, "local sort or filter requires a column outside the input projection");
    return *slot;
  }
  const LocalValue *parameterBinding(const ModelExpression &e) const {
    if (sqlite || !parameters || e.kind!=ModelExprKind::Parameter) return nullptr;
    const auto p=parameterPosition(e.value);
    return p && *p<=parameters->size() ? &parameters->at(*p-1) : nullptr;
  }
  const LocalValue *capturedColumn(ModelRef ref) {
    const auto &e=exprAt(ref); if (!e.binding || e.binding->scope==ref.query) return nullptr;
    for (auto frame=capturedRows.rbegin(); frame!=capturedRows.rend(); ++frame) {
      step(e.origin); if (frame->schema.query!=e.binding->scope) continue;
      step(e.origin,frame->schema.outputs.size()); return &frame->row.at(binding(e,&frame->schema));
    }
    return nullptr;
  }
  void compileScalar(Scalar &out, ModelRef ref, const RelNode *input,
                     bool projected, std::size_t depth = 0, const ComputedBindings *aggregate = nullptr) {
    const auto &e = exprAt(ref);
    step(e.origin);
    if (depth >= limits.maxDepth)
      fail(e.origin, "local expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
    if (aggregate && ref.query == aggregate->query) {
      const auto term = aggregate->terms.find(ref.expression);
      if (term != aggregate->terms.end()) {
        instruction(out, {Op::Load, e.origin, std::monostate{}, term->second});
        return;
      }
    }
    if (e.localSymbol || e.extraOrEmpty().window)
      fail(e.origin, "expression has a procedure, subquery or unsupported window dependency");
    const bool usesOperator = (e.kind == ModelExprKind::Binary && e.value != "AND" && e.value != "OR") ||
        (e.kind == ModelExprKind::Unary && e.value != "NOT") ||
        e.kind == ModelExprKind::Between || e.kind == ModelExprKind::In || e.kind == ModelExprKind::Quantified ||
        (e.kind == ModelExprKind::Case && e.value == "simple");
    if (usesOperator && !sqlite && !postgresOperatorsUnshadowed(plan, ref.query))
      fail(e.origin, "PostgreSQL search_path may resolve this operator to a user definition");
    if (e.query) {
      const auto dependency = subqueries.find({ref.query, e.query});
      if (dependency == subqueries.end())
        fail(e.origin, "local expression requires a compiled subquery");
      const auto &query = modelQuery(plan, e.query);
      const RelNode *capture=nullptr;
      if (dependency->second.correlated) {
        if (sqlite || !input || input->query!=ref.query || query.scope.parent!=ref.query || aggregate)
          fail(e.origin,"local correlated expression needs a PostgreSQL input in its declared scope");
        capture=input;
      }
      const bool exists = e.kind == ModelExprKind::Exists && e.operands.empty();
      const bool scalar = e.kind == ModelExprKind::Subquery && e.operands.empty();
      const bool any=!sqlite && e.kind==ModelExprKind::Quantified && (e.value=="= ANY" || e.value=="= SOME");
      const bool all=!sqlite && e.kind==ModelExprKind::Quantified && (e.value=="<> ALL" || e.value=="!= ALL");
      const bool in=e.operands.size()==1 &&
          (any || all || (e.kind==ModelExprKind::In && (e.value=="IN" || e.value=="NOT IN")));
      if (!exists && !scalar && !in)
        fail(e.origin, "unsupported local subquery expression");
      if (exists && capture &&
          std::any_of(query.projections.begin(),query.projections.end(),[&](const auto &output) {
            const auto &value=exprAt({query.id,output.expression});
            return value.kind!=ModelExprKind::Name && value.kind!=ModelExprKind::Number &&
                   value.kind!=ModelExprKind::Null && value.kind!=ModelExprKind::Boolean;
          }))
        fail(e.origin,"local correlated EXISTS requires a directly bound or literal projection");
      if (!exists && plan.nodes.at(dependency->second.root).outputs.size() != 1)
        fail(e.origin, "scalar subquery requires one output column", DiagnosticCode::InvalidQueryShape);
      if (!sqlite && !exists) {
        if (query.projections.size() != 1)
          fail(e.origin, "local PostgreSQL subquery needs a resolved scalar output type");
        const auto &output = exprAt({query.id, query.projections.front().expression});
        if (output.type != ValueType::Integer && output.type != ValueType::Boolean &&
            !(scalar && (output.type==ValueType::String || output.type==ValueType::Decimal)))
          fail(output.origin, "local PostgreSQL subquery needs a supported scalar output");
        if (in) {
          const auto &value = exprAt({ref.query, e.operands.front()});
          if (value.type != output.type && value.type != ValueType::Null)
            fail(value.origin, "local PostgreSQL IN subquery needs compatible exact operand types");
        }
      }
      if (in) compileScalar(out, {ref.query, e.operands.front()}, input, projected, depth + 1, aggregate);
      const auto operation = exists ? Op::ExistsSubquery : scalar ? Op::ScalarSubquery : Op::InSubquery;
      instruction(out, {operation, e.origin, std::monostate{}, dependency->second.root,capture});
      if (in && (e.value=="NOT IN" || all)) instruction(out, {Op::Not, e.origin});
      return;
    }
    if (e.outputColumn) {
      if (!projected || !input || *e.outputColumn >= input->outputs.size() ||
          input->outputs.size() != modelQuery(plan, ref.query).projections.size())
        fail(e.origin, "local output reference lacks a supported projection slot");
      instruction(out, {Op::Load, e.origin, std::monostate{}, *e.outputColumn});
      return;
    }
    if (limits.binaryTextComparison && (e.kind == ModelExprKind::Binary || e.kind == ModelExprKind::LikeEscape) &&
        (e.value == "LIKE" || e.value == "NOT LIKE")) {
      const std::size_t operands = e.kind == ModelExprKind::LikeEscape ? 3 : 2;
      if (e.operands.size() != operands) fail(e.origin, "invalid cached LIKE predicate");
      for (const auto operand : e.operands)
        compileScalar(out, {ref.query, operand}, input, projected, depth + 1, aggregate);
      instruction(out, {Op::Like, e.origin, {}, operands});
      if (e.value == "NOT LIKE") instruction(out, {Op::Not, e.origin});
      return;
    }
    switch (e.kind) {
    case ModelExprKind::Null:
      instruction(out, {Op::Literal, e.origin});
      return;
    case ModelExprKind::Boolean:
      if (e.extraOrEmpty().unresolvedBooleanName)
        fail(e.origin, "SQLite Boolean word needs known column names");
      if (sqlite && input) {
        step(e.origin, input->outputs.size());
        if (std::any_of(input->outputs.begin(), input->outputs.end(), [&](const auto &column) {
              return column.name.size() == e.value.size() && uppercase(column.name) == e.value;
            }))
          fail(e.origin, "SQLite Boolean keyword is shadowed by a visible column");
      }
      instruction(out, {Op::Literal, e.origin, boolean(e.value == "TRUE")});
      return;
    case ModelExprKind::Number:
      instruction(out, {Op::Literal,e.origin,integerLiteral(e,e.value)});
      return;
    case ModelExprKind::String:
      if (!limits.binaryTextComparison)
        fail(e.origin, "text comparison requires an explicit local collation");
      charge(e.origin, sizeof(std::string) + e.value.size());
      instruction(out, {Op::Literal, e.origin, LocalText(e.value)});
      return;
    case ModelExprKind::Parameter: {
      const auto *binding=parameterBinding(e);
      if (!binding) fail(e.origin,"local query parameters require PostgreSQL prepare and execute");
      instruction(out,{Op::Literal,e.origin,*binding});
      if (numericType(plan.program.types.get(e.sqlType)) && std::holds_alternative<std::int64_t>(*binding))
        instruction(out,{Op::ExactNumeric,e.origin});
      return;
    }
    case ModelExprKind::Cast: {
      if (sqlite || e.operands.size()!=1)
        fail(e.origin,"local CAST requires a supported PostgreSQL scalar domain");
      const auto &from=exprAt({ref.query,e.operands.front()});
      const auto &sourceType=plan.program.types.get(from.sqlType);
      const auto &destination=plan.program.types.get(e.sqlType);
      const bool null=from.kind==ModelExprKind::Null;
      const bool boolean=plainBoolean(destination) && (null || plainBoolean(sourceType));
      const auto bits=signedIntegerBits(destination);
      const bool integer=bits && (null || signedIntegerBits(sourceType) || numericType(sourceType));
      const bool numeric=numericType(destination) &&
          (null || signedIntegerBits(sourceType) || numericType(sourceType));
      if (!boolean && !integer && !numeric)
        fail(e.origin,"local CAST requires an exact integer, numeric or Boolean conversion");
      compileScalar(out,{ref.query,e.operands.front()},input,projected,depth+1,aggregate);
      if (integer)
        instruction(out,{numericType(sourceType)?Op::NumericToInteger:Op::Positive,e.origin,
                         std::monostate{},static_cast<std::size_t>(*bits)});
      if (numeric) {
        if (!destination.precision) instruction(out,{Op::ExactNumeric,e.origin});
        else {
          const auto scale=destination.scale.value_or(0);
          if (scale < -LocalNumeric::maxScale || scale>LocalNumeric::maxScale)
            fail(e.origin,"local numeric cast scale must be within -27 to 27",DiagnosticCode::ResourceLimit);
          instruction(out,{Op::TypedNumeric,e.origin,std::int64_t(scale),
                           static_cast<std::size_t>(*destination.precision)});
        }
      }
      return;
    }
    case ModelExprKind::Subscript: {
      const auto axes=e.value.size();
      if (sqlite || !axes || e.operands.size()!=axes+1 ||
          !std::all_of(e.value.begin(),e.value.end(),[](auto c) {
            return c==static_cast<char>(SubscriptKind::Index);
          }))
        fail(e.origin,"local array access requires element subscripts");
      const auto slot=registerIntegerArray({ref.query,e.operands.front()},e.origin);
      for (std::size_t i=1;i<e.operands.size();++i) {
        const ModelRef index{ref.query,e.operands[i]};
        const auto &value=exprAt(index);
        const auto &type=plan.program.types.get(value.sqlType);
        if (!signedIntegerBits(type) && !numericType(type) && value.kind!=ModelExprKind::Null)
          fail(value.origin,"local array subscript requires signed integer or exact numeric");
        compileScalar(out,index,input,projected,depth+1,aggregate);
        instruction(out,{numericType(type)?Op::NumericToInteger:Op::Positive,value.origin,std::monostate{},32});
      }
      instruction(out,{Op::ArrayIndex,e.origin,static_cast<std::int64_t>(axes),slot});
      return;
    }
    case ModelExprKind::Quantified: {
      const auto name=std::string_view(e.value);
      const auto space=name.find(' ');
      if (sqlite || e.operands.size()!=2 || space==std::string_view::npos)
        fail(e.origin,"invalid local PostgreSQL array comparison",DiagnosticCode::InvalidQueryShape);
      const auto operation=comparisonOperation(name.substr(0,space));
      const auto quantifier=name.substr(space+1);
      if (!operation || (quantifier!="ANY" && quantifier!="SOME" && quantifier!="ALL"))
        fail(e.origin,"unsupported local PostgreSQL array comparison");
      const ModelRef left{ref.query,e.operands.front()};
      const auto &operand=exprAt(left);
      const auto &type=plan.program.types.get(operand.sqlType);
      if (operand.kind!=ModelExprKind::Null && !signedIntegerBits(type) && !numericType(type))
        fail(operand.origin,"local PostgreSQL array comparison needs an exact numeric left operand");
      const auto slot=registerIntegerArray({ref.query,e.operands.back()},e.origin);
      compileScalar(out,left,input,projected,depth+1,aggregate);
      const auto packed=2*static_cast<std::int64_t>(*operation)+(quantifier=="ALL");
      instruction(out,{Op::ArrayCompare,e.origin,packed,slot});
      return;
    }
    case ModelExprKind::Name: {
      if (const auto *captured=capturedColumn(ref)) {
        // Bytecode for each dependent invocation is built with that
        // invocation's row. Captures are constant while it executes.
        instruction(out,{Op::Literal,e.origin,*captured});
        return;
      }
      step(e.origin, input ? input->outputs.size() : 0);
      const auto slot = binding(e, input);
      if (aggregate && aggregate->groupedColumns && !aggregate->groupedColumns->count(slot))
        fail(e.origin, "local grouped projection requires a grouping column or aggregate result");
      instruction(out, {Op::Load, e.origin, std::monostate{}, slot});
      return;
    }
    case ModelExprKind::Call: {
      // Native conditional expressions have different evaluation contracts.
      const bool pgNative = nativePostgres(plan.program.sourceProfile());
      if ((!pgNative && !sqlite) || e.routineResolved || e.name.size() != 1 ||
          (!e.nameQuoted.empty() && e.nameQuoted.front()) || e.extraOrEmpty().window || e.distinct || e.operands.empty()) break;
      const auto &result = plan.program.types.get(e.sqlType);
      const auto name = uppercase(e.name.front());
      if (sqlite && name != "COALESCE" && !(name == "IFNULL" && e.operands.size() == 2)) break;
      if (!sqlite && !signedIntegerBits(result) && !numericType(result) && !plainBoolean(result)) {
        // PG resolves an all-NULL list to text, but no collation comparison
        // occurs. Only admit actual NULL tokens, never nullable expressions.
        if (!compiler::extremumName(name) || !std::all_of(e.operands.begin(), e.operands.end(), [&](auto id) {
              return exprAt({ref.query, id}).kind == ModelExprKind::Null;
            })) break;
      }
      if (!sqlite && compiler::extremumName(name)) {
        if (!postgresOperatorsUnshadowed(plan, ref.query)) break;
        // Unlike COALESCE, every argument must be evaluated. Reduce in
        // input order without building a temporary vector of local values.
        bool first = true;
        for (const auto id : e.operands) {
          const ModelRef arg{ref.query, id};
          const auto &value = exprAt(arg);
          const auto &type = plan.program.types.get(value.sqlType);
          if (value.kind != ModelExprKind::Null && !(plainBoolean(result) ? plainBoolean(type) :
              (signedIntegerBits(type) || (numericType(result) && numericType(type)))))
            fail(value.origin, "extremum requires a supported scalar comparison domain");
          compileScalar(out, arg, input, projected, depth + 1, aggregate);
          if (!first) instruction(out, {name == "GREATEST" ? Op::Greatest : Op::Least, e.origin});
          first = false;
        }
        if (numericType(result)) instruction(out, {Op::ExactNumeric, e.origin});
        return;
      }
      if (!sqlite && name == "NULLIF") {
        if (e.operands.size() != 2 || !postgresOperatorsUnshadowed(plan, ref.query)) break;
        // Both arguments execute once, including the right side when the
        // left is NULL. Preserve the promoted left value for an unknown test.
        for (const auto id : e.operands) {
          const ModelRef arg{ref.query, id};
          const auto &value = exprAt(arg);
          const auto &type = plan.program.types.get(value.sqlType);
          if (value.kind != ModelExprKind::Null && !(plainBoolean(result) ? plainBoolean(type) :
              (signedIntegerBits(type) || numericType(type))))
            fail(value.origin, "NULLIF equality requires a supported native scalar domain");
          compileScalar(out, arg, input, projected, depth + 1, aggregate);
        }
        instruction(out, {Op::NullIf, e.origin});
        if (numericType(result)) instruction(out, {Op::ExactNumeric, e.origin});
        return;
      }
      if (name != "COALESCE" && !(sqlite && name == "IFNULL")) break;
      std::vector<std::size_t> finish; charge(e.origin, e.operands.size() * sizeof(std::size_t));
      for (std::size_t i = 0; i < e.operands.size(); ++i) {
        const ModelRef arg{ref.query, e.operands[i]}; const auto &value = exprAt(arg); const auto &type = plan.program.types.get(value.sqlType);
        if (!sqlite && value.kind != ModelExprKind::Null && !(plainBoolean(result) ? plainBoolean(type) : (signedIntegerBits(type) || (numericType(result) && numericType(type))))) fail(value.origin, "COALESCE operand requires a native type coercion");
        compileScalar(out, arg, input, projected, depth + 1, aggregate);
        if (i + 1 == e.operands.size()) break;
        // Test a copy. Keep the original non-null value on the stack and jump past remaining alternatives.
        instruction(out, {Op::Duplicate, value.origin}); instruction(out, {Op::IsNull, value.origin});
        finish.push_back(out.size()); instruction(out, {Op::JumpUnlessTrue, value.origin}); instruction(out, {Op::Pop, value.origin});
      }
      for (auto jump : finish) out[jump].argument = out.size();
      if (!sqlite && numericType(result)) instruction(out, {Op::ExactNumeric, e.origin});
      return;
    }
    case ModelExprKind::Case:
      compileCase(out,ref.query,e,input,projected,depth+1,aggregate);
      if (!sqlite && numericType(plan.program.types.get(e.sqlType)))
        instruction(out,{Op::ExactNumeric,e.origin});
      return;
    case ModelExprKind::TruthTest: {
      const bool negate = e.value.compare(0, 7, "IS NOT ") == 0;
      if (sqlite || e.operands.size() != 1 || e.value.compare(0, 3, "IS ") != 0)
        fail(e.origin, "invalid local truth test", DiagnosticCode::InvalidQueryShape);
      const auto expected = e.value.substr(negate ? 7 : 3);
      if (expected != "TRUE" && expected != "FALSE" && expected != "UNKNOWN")
        fail(e.origin, "invalid local truth test", DiagnosticCode::InvalidQueryShape);
      compileScalar(out, {ref.query, e.operands[0]}, input, projected, depth + 1, aggregate);
      instruction(out, {Op::TruthTest, e.origin,
          expected == "UNKNOWN" ? LocalValue{} : boolean(expected == "TRUE"), negate});
      return;
    }
    case ModelExprKind::Between:
    case ModelExprKind::In: {
      const bool between = e.kind == ModelExprKind::Between;
      const bool symmetric = e.value == "BETWEEN SYMMETRIC" || e.value == "NOT BETWEEN SYMMETRIC";
      const bool negate = e.value.compare(0, 4, "NOT ") == 0;
      const bool valid = between ?
          e.operands.size() == 3 && (symmetric || e.value == "BETWEEN" || e.value == "NOT BETWEEN") :
          (e.operands.size() >= 2 || (sqlite && e.operands.size() == 1)) &&
              (e.value == "IN" || e.value == "NOT IN");
      if (e.query || !valid)
        fail(e.origin, "local predicate needs a scalar BETWEEN or a literal/expression IN list");
      for (auto operand : e.operands)
        compileScalar(out, {ref.query, operand}, input, projected, depth + 1, aggregate);
      instruction(out, {between ? Op::Between : Op::In, e.origin, std::monostate{},
                        between ? std::size_t(symmetric) : e.operands.size() - 1});
      if (negate) instruction(out, {Op::Not, e.origin});
      return;
    }
    default:
      break;
    }
    auto operation = scalarOperation(e);
    if (!operation)
      fail(e.origin, "expression is outside the supported local scalar operations");
    if (*operation == Op::Negative) {
      auto operand = e.operands.front();
      bool negative = true;
      auto operandDepth = depth;
      while (true) {
        if (++operandDepth >= limits.maxDepth)
          fail(e.origin, "local expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
        const auto &inner = exprAt({ref.query, operand});
        step(inner.origin);
        if (inner.kind == ModelExprKind::Number) {
          instruction(out, {Op::Literal, e.origin,
              integerLiteral(e,negative?"-"+inner.value:inner.value)});
          return;
        }
        if (sqlite || inner.kind != ModelExprKind::Unary || inner.value != "-" ||
            inner.operands.size() != 1)
          break;
        negative = !negative;
        operand = inner.operands.front();
      }
    }
    for (auto operand : e.operands)
      compileScalar(out, {ref.query, operand}, input, projected, depth + 1, aggregate);
    if (sqlite && (*operation == Op::Distinct || *operation == Op::NotDistinct) &&
        exprAt({ref.query, e.operands[1]}).kind == ModelExprKind::Boolean)
      operation = *operation == Op::Distinct ? Op::SqliteTruthDifferent : Op::SqliteTruthEqual;
    const auto &type=plan.program.types.get(e.sqlType);
    if (!sqlite && numericType(type)) {
      std::optional<Op> numeric;
      switch (*operation) {
      case Op::Positive:numeric=Op::ExactNumeric;break;
      case Op::Negative:numeric=Op::NumericNegative;break;
      case Op::Add:numeric=Op::NumericAdd;break;
      case Op::Subtract:numeric=Op::NumericSubtract;break;
      case Op::Multiply:numeric=Op::NumericMultiply;break;
      case Op::Divide:numeric=Op::NumericDivide;break;
      case Op::Modulo:numeric=Op::NumericModulo;break;
      default:break;
      }
      if (numeric) {
        instruction(out,{*numeric,e.origin});
        return;
      }
    }
    std::size_t width = 0;
    if (arithmetic(*operation)) {
      if (sqlite)
        width = 64;
      else
        width = signedIntegerBits(type).value_or(0);
    }
    instruction(out, {*operation, e.origin, std::monostate{}, width});
  }
  void compileCase(Scalar &out, QueryId query, const ModelExpression &e,
                   const RelNode *input, bool projected, std::size_t depth,
                   const ComputedBindings *aggregate) {
    const bool simple = e.value == "simple";
    const std::size_t first = simple ? 1 : 0;
    if ((!simple && e.value != "searched") || e.operands.size() < first + 3 ||
        (e.operands.size() - first) % 2 != 1)
      fail(e.origin, "invalid CASE expression shape", DiagnosticCode::InvalidQueryShape);
    const auto compileOperand = [&](ExprId id) {
      compileScalar(out, {query, id}, input, projected, depth, aggregate);
    };
    const auto inferred = [&](ExprId id) { return exprAt({query, id}).type; };
    const auto validatePredicate = [&](ExprId condition) {
      if (sqlite) return;
      const auto type = inferred(condition);
      if (simple) {
        const auto selector = inferred(e.operands.front());
        if ((selector == ValueType::Integer && type == ValueType::Boolean) ||
            (selector == ValueType::Boolean && type == ValueType::Integer))
          fail(exprAt({query, condition}).origin,
               "CASE selector and WHEN value use incompatible types", DiagnosticCode::InvalidQueryShape);
        return;
      }
      if (type != ValueType::Boolean && type != ValueType::Null && type != ValueType::Unknown)
        fail(exprAt({query, condition}).origin,
             "CASE WHEN requires a Boolean predicate", DiagnosticCode::InvalidQueryShape);
    };
    bool sawInteger = false, sawBoolean = false;
    const auto branchType = [&](ExprId value) {
      sawInteger |= inferred(value) == ValueType::Integer;
      sawBoolean |= inferred(value) == ValueType::Boolean;
    };
    if (simple) compileOperand(e.operands.front());
    std::vector<std::size_t> finish;
    charge(e.origin, e.operands.size() * sizeof(std::size_t));
    for (std::size_t i = first; i + 1 < e.operands.size() - 1; i += 2) {
      validatePredicate(e.operands[i]);
      if (simple) instruction(out, {Op::Duplicate, e.origin});
      compileOperand(e.operands[i]);
      if (simple) instruction(out, {Op::Equal, e.origin});
      const auto next = out.size();
      instruction(out, {Op::JumpUnlessTrue, exprAt({query, e.operands[i]}).origin});
      if (simple) instruction(out, {Op::Pop, e.origin});
      branchType(e.operands[i + 1]);
      compileOperand(e.operands[i + 1]);
      finish.push_back(out.size());
      instruction(out, {Op::Jump, e.origin});
      out[next].argument = out.size();
    }
    if (simple) instruction(out, {Op::Pop, e.origin});
    branchType(e.operands.back());
    compileOperand(e.operands.back());
    if (!sqlite && sawInteger && sawBoolean)
      fail(e.origin, "CASE results have incompatible integer and Boolean types", DiagnosticCode::InvalidQueryShape);
    for (auto jump : finish) out[jump].argument = out.size();
  }
  static bool arithmetic(Op op) {
    return op == Op::Positive || op == Op::Negative || op == Op::Add ||
           op == Op::Subtract || op == Op::Multiply || op == Op::Divide || op == Op::Modulo;
  }
  static std::optional<Op> scalarOperation(const ModelExpression &e) {
    return interpreter_eval_detail::scalarOperation(e);
  }
  SubqueryRows &subqueryRows(RelId root, SourceRange origin, std::optional<SubqueryRows> &uncached) {
    if (!working.empty()) {
      uncached.emplace(SubqueryRows{execute(root, relationalDepth + 1), std::nullopt});
      return *uncached;
    }
    auto &cache=capturedRows.empty()?subqueryCache:capturedRows.back().subqueries;
    if (const auto known = cache.find(root); known != cache.end()) return known->second;
    auto rows = execute(root, relationalDepth + 1);
    charge(origin, sizeof(SubqueryRows) + 3 * sizeof(void *));
    return cache.emplace(root, SubqueryRows{std::move(rows), std::nullopt}).first->second;
  }
  LocalValue subqueryValue(const Instruction &op,const LocalValue &value,const LocalRow &input) {
    std::optional<SubqueryRows> uncached;
    const auto root=static_cast<RelId>(op.argument);
    if (op.capturedInput)
      uncached.emplace(SubqueryRows{executeDependent(root,relationalDepth+1,*op.capturedInput,input),
                                   std::nullopt});
    auto &result=op.capturedInput?*uncached:subqueryRows(root,op.origin,uncached);
    if (op.op == Op::ExistsSubquery) return boolean(!result.rows.empty());
    if (result.rows.empty()) return op.op == Op::InSubquery ? boolean(false) : LocalValue{};
    if (op.op == Op::ScalarSubquery) {
      if (!sqlite && result.rows.size() > 1)
        fail(op.origin, "scalar subquery returned more than one row", DiagnosticCode::InvalidQueryShape);
      return result.rows.front().at(0);
    }
    if (isNull(value)) return std::monostate{};
    requireNonText(value, op.origin);
    if (!result.membership) {
      auto &members = result.membership.emplace();
      for (const auto &row : result.rows) {
        step(op.origin);
        const auto &cell = row.at(0);
        requireNonText(cell, op.origin);
        if (!isNull(cell) && cell.index() != value.index())
          fail(op.origin, "local IN subquery rows have incompatible scalar types", DiagnosticCode::InvalidQueryShape);
        if (members.count(cell)) continue;
        charge(op.origin, sizeof(LocalValue) + 3 * sizeof(void *));
        members.insert(cell);
      }
    }
    if (result.membership->count(value)) return boolean(true);
    return result.membership->count(LocalValue{}) ? LocalValue{} : boolean(false);
  }
  LocalValue eval(const Scalar &scalar, const LocalRow &row) {
    auto host = evalHost();
    return interpreter_eval_detail::eval(host, scalar, row);
  }
  void foldConstant(Scalar &e) {
    if (e.size() > 1 && std::none_of(e.begin(), e.end(), [](const auto &op) { return op.op == Op::Load; })) {
      const auto origin = e.back().origin; auto v = eval(e, {}); e.resize(1); e.front() = {Op::Literal, origin, std::move(v)};
    }
  }
  std::vector<Scalar> compileAll(const std::vector<ModelRef> &keys, const RelNode *input,
                                 bool projected, SourceRange at, const ComputedBindings *aggregate = nullptr) {
    charge(at, keys.size() * sizeof(Scalar));
    std::vector<Scalar> expressions(keys.size());
    for (std::size_t i = 0; i < keys.size(); ++i) {
      compileScalar(expressions[i], keys[i], input, projected, 0, aggregate);
      foldConstant(expressions[i]);
    }
    return expressions;
  }
  std::vector<Scalar> compileRexList(const std::vector<RexId> &rexKeys, const RelNode *input,
                                     bool projected, SourceRange at, const ComputedBindings *agg = nullptr) {
    charge(at, rexKeys.size() * sizeof(Scalar));
    std::vector<Scalar> out;
    if (!agg && !rexKeys.empty()) {
      auto ctx = makeRexCtx(input, projected, agg);
      if (compileRexKeyList(ctx, rexKeys, input, at, out)) {
        for (auto &e : out) foldConstant(e);
        return out;
      }
    }
    out.resize(rexKeys.size());
    for (std::size_t i = 0; i < rexKeys.size(); ++i) {
      const auto mr = refOf(rexKeys[i]);
      if (mr.query && mr.expression) compileScalar(out[i], mr, input, projected, 0, agg);
      else {
        auto ctx = makeRexCtx(input, projected, nullptr);
        if (!compileRexNode(ctx, rexKeys[i], input, at, out[i], 0))
          fail(at, "unsupported pure Rex expression in local interpreter");
      }
      foldConstant(out[i]);
    }
    return out;
  }
  void compatible(const Rows &rows, std::vector<std::size_t> &types, SourceRange at) {
    for (const auto &row : rows) {
      if (row.size() != types.size())
        fail(at, "local operator output shape is inconsistent", DiagnosticCode::InvalidQueryShape);
      step(at, row.size() + 1);
      for (std::size_t i = 0; i < row.size(); ++i) {
        if (isNull(row[i])) continue;
        requireNonText(row[i], at);
        if (types[i] && types[i] != row[i].index())
          fail(at, "local output columns require consistent value types", DiagnosticCode::InvalidQueryShape);
        types[i] = row[i].index();
      }
    }
  }
  std::vector<std::size_t> numericColumns(const RelNode &n) {
    const auto &query=modelQuery(plan,n.query);
    std::vector<std::size_t> positions;
    if (sqlite || query.projections.size()!=n.outputs.size()) return positions;
    for (std::size_t i=0;i<query.projections.size();++i) {
      const auto &e=exprAt({query.id,query.projections[i].expression});
      step(e.origin);
      if (numericType(plan.program.types.get(e.sqlType))) {
        charge(e.origin,sizeof(std::size_t));
        positions.push_back(i);
      }
    }
    return positions;
  }
  void normalizeNumericRows(Rows &rows,const std::vector<std::size_t> &positions,SourceRange origin) {
    if (positions.empty()) return;
    for (auto &row:rows) {
      step(origin,positions.size()+1);
      for (auto i:positions) {
        auto &value=row.at(i);
        if (!isNull(value) && !std::holds_alternative<LocalNumeric>(value)) {
          charge(origin,LocalNumeric::storageBytes);
          value=numericValue(value,origin);
        }
      }
    }
  }
  Rows values(const RelNode &n) {
    const auto width = n.outputs.size();
    rowBudget(n.origin, width, n.valueCount);
    if (n.rexKeys.empty() && !n.valueCount) return {};
    if (n.rexKeys.empty() && !width && n.valueCount == 1) return {LocalRow{}};
    if (!width || n.rexKeys.size() != width * n.valueCount)
      fail(n.origin, "local VALUES shape is inconsistent", DiagnosticCode::InvalidQueryShape);
    Rows out;
    out.reserve(n.valueCount);
    std::size_t index = 0;
    for (std::size_t i = 0; i < n.valueCount; ++i) {
      LocalRow row;
      row.reserve(width);
      for (std::size_t j = 0; j < width; ++j) {
        const RexId rid = n.rexKeys.at(index++);
        Scalar value;
        if (!tryCompileRex(rid, nullptr, nullptr, n.origin, value))
          compileScalar(value, refOf(rid), nullptr, false);
        row.push_back(eval(value, {}));
      }
      out.push_back(std::move(row));
    }
    normalizeNumericRows(out,numericColumns(n),n.origin);
    std::vector<std::size_t> types(width);
    compatible(out,types,n.origin);
    return out;
  }
  void emitExpansionRow(Rows &rows,const RelNode &n,const LocalRow &input,
                        LocalValue value,std::size_t ordinal) {
    step(n.origin,n.outputs.size()+1);
    LocalRow row;
    row.reserve(n.outputs.size());
    row.insert(row.end(),input.begin(),input.end());
    row.push_back(std::move(value));
    if (n.withOrdinality) row.push_back(static_cast<std::int64_t>(ordinal));
    rows.push_back(std::move(row));
  }
  Rows integerSeries(const RelNode &n,std::size_t depth) {
    if (sqlite || n.inputs.empty() || n.rexKeys.size()<2 || n.rexKeys.size()>3)
      fail(n.origin,"invalid local PostgreSQL integer series",DiagnosticCode::InvalidQueryShape);
    const auto &input=plan.nodes.at(n.inputs.front());
    if (n.outputs.size()!=input.outputs.size()+(n.withOrdinality?2:1))
      fail(n.origin,"invalid local integer series output width",DiagnosticCode::InvalidQueryShape);
    const auto expressions=compileRexList(n.rexKeys,&input,false,n.origin);
    const auto source=execute(n.inputs.front(),depth+1);
    Rows rows;
    for (const auto &row:source) {
      std::int64_t values[]{0,0,1};
      bool empty=false;
      for (std::size_t i=0;i<expressions.size();++i) {
        const auto value=eval(expressions[i],row);
        if (const auto *integer=std::get_if<std::int64_t>(&value)) values[i]=*integer;
        else if (isNull(value)) empty=true;
        else fail(n.origin,"local series requires signed integer inputs",DiagnosticCode::InvalidQueryShape);
      }
      if (empty) continue;
      if (!values[2]) fail(n.origin,"PostgreSQL generate_series step size cannot equal zero",DiagnosticCode::InvalidQueryShape);
      const auto count=integerSeriesCount(values[0],values[1],values[2]);
      if (!count || *count>limits.maxRows-rows.size())
        fail(n.origin,"local integer series exceeded its output row budget",DiagnosticCode::ResourceLimit);
      rowBudget(n.origin,n.outputs.size(),static_cast<std::size_t>(*count));
      auto value=values[0];
      for (std::size_t i=0;i<*count;++i) {
        emitExpansionRow(rows,n,row,value,i+1);
        if (i+1<*count) value+=values[2]; // The next value remains within the verified start/stop bounds.
      }
    }
    return rows;
  }
  Rows unnest(const RelNode &n,std::size_t depth) {
    const auto query=postgresIntegerArrayQuery(plan,n);
    if (sqlite || n.rexKeys.size()!=1 || (n.inputs.size()!=1 && !query))
      fail(n.origin,"invalid local PostgreSQL array expansion",DiagnosticCode::InvalidQueryShape);
    const auto &inputNode=plan.nodes.at(n.inputs.front());
    const auto &input=inputNode.outputs;
    if (n.outputs.size()!=input.size()+(n.withOrdinality?2:1) ||
        !std::equal(input.begin(),input.end(),n.outputs.begin(),[](const auto &a,const auto &b) {
          return a.query==b.query && a.table==b.table && a.name==b.name;
        }))
      fail(n.origin,"local array expansion changes input field identity",DiagnosticCode::InvalidQueryShape);
    if (query) {
      const auto source=execute(n.inputs.front(),depth+1);
      Rows rows;
      for (const auto &inputRow:source) {
        std::optional<SubqueryRows> temporary;
        if (query->correlated)
          temporary.emplace(SubqueryRows{executeDependent(query->root,depth+1,inputNode,inputRow),std::nullopt});
        const auto &items=query->correlated?temporary->rows:subqueryRows(query->root,n.origin,temporary).rows;
        if (items.size()>limits.maxRows-rows.size())
          fail(n.origin,"local UNNEST exceeded its output row budget",DiagnosticCode::ResourceLimit);
        rowBudget(n.origin,n.outputs.size(),items.size());
        std::size_t ordinal=0;
        for (const auto &item:items) {
          if (item.size()!=1 || (!isNull(item.front()) && !std::holds_alternative<std::int64_t>(item.front())))
            fail(n.origin,"local ARRAY query returned a value outside its signed integer type",DiagnosticCode::InvalidQueryShape);
          emitExpansionRow(rows,n,inputRow,item.front(),++ordinal);
        }
      }
      return rows;
    }
    const auto elementBudget=std::min(limits.maxRows,(limits.maxBytes-bytes)/(2*sizeof(std::optional<std::int64_t>)));
    const auto literal=postgresIntegerArrayLiteral(plan,n.rexKeys.front(),elementBudget,
        [&](std::size_t work) { step(n.origin,work); });
    if (literal.status==IntegerArrayStatus::ResourceLimit)
      fail(n.origin,"local array literal exceeds the expansion budget",DiagnosticCode::ResourceLimit);
    if (literal.status!=IntegerArrayStatus::Ready)
      fail(n.origin,"local UNNEST requires a rectangular signed integer array literal or a single-column signed integer ARRAY query");
    charge(n.origin,literal.elements.size()*sizeof(literal.elements.front()));
    const auto source=execute(n.inputs.front(),depth+1);
    const auto count=literal.elements.size();
    if (count && source.size()>limits.maxRows/count)
      fail(n.origin,"local UNNEST exceeded its output row budget",DiagnosticCode::ResourceLimit);
    rowBudget(n.origin,n.outputs.size(),source.size()*count);
    Rows rows;
    rows.reserve(source.size()*count);
    for (const auto &inputRow:source)
      for (std::size_t i=0;i<count;++i) {
        const auto &element=literal.elements[i];
        emitExpansionRow(rows,n,inputRow,element?LocalValue{*element}:LocalValue{std::monostate{}},i+1);
      }
    return rows;
  }
  Rows projection(const RelNode &n, const RelNode &input, Rows rows,
                  const ComputedBindings *computed = nullptr) {
    if (!computed && n.rexKeys.size() == 1) {
      const auto mr = refOf(n.rexKeys.front());
      if (mr.query && mr.expression) {
        const auto &key = exprAt(mr);
        const auto qualifiedStar=[&] {
          if (key.name.size()!=2) return false;
          const auto &query=modelQuery(plan,n.query);
          const auto &first=input.outputs.front();
          if (first.query!=n.query || first.table>=query.tables.size()) return false;
          const auto &table=query.tables[first.table];
          return (table.unpivot || table.pivot) && table.alias==key.name.front() &&
              std::all_of(input.outputs.begin(),input.outputs.end(),[&](const auto &field) {
                return field.query==first.query && field.table==first.table;
              });
        };
        if (key.kind == ModelExprKind::Star && !input.outputs.empty() &&
            (key.name.empty() || qualifiedStar()) &&
            n.outputs.size() == input.outputs.size() &&
            std::equal(n.outputs.begin(), n.outputs.end(), input.outputs.begin(), [](const auto &a, const auto &b) {
              return a.query == b.query && a.table == b.table && a.name == b.name;
            })) return rows;
      }
    }
    if (n.rexKeys.size() != n.outputs.size())
      fail(n.origin, "local projection requires explicit output columns");
    const auto expressions = compileKeys(n, input, false, computed);
    rowBudget(n.origin, expressions.size(), rows.size());
    for (auto &row : rows) {
      step(n.origin);
      LocalRow result;
      result.reserve(expressions.size());
      for (const auto &value : expressions)
        result.push_back(eval(value, row));
      row = std::move(result);
    }
    return rows;
  }
  RexCompileContext makeRexCtx(const RelNode *input, bool projected, const ComputedBindings *agg) {
    return {plan, limits, sqlite, [this](SourceRange at) { step(at); }, [this](SourceRange at, std::size_t n) { charge(at, n); },
        [this](Scalar &t, Instruction e) { instruction(t, std::move(e)); }, [](SourceRange at, std::string m) { fail(at, std::move(m)); },
        [this, input, projected, agg](RexId rid, Scalar &t, std::size_t d) {
          const auto mr = refOf(rid); if (!mr.query || !mr.expression) fail(plan.rex.get(rid).origin, "missing model provenance"); compileScalar(t, mr, input, projected, d, agg); }};
  }
  bool tryCompileRex(RexId id, const RelNode *input, const ComputedBindings *agg, SourceRange origin, Scalar &out, std::size_t depth = 0) {
    if (agg != nullptr) return false;
    auto ctx = makeRexCtx(input, false, agg); return compileRexNode(ctx, id, input, origin, out, depth);
  }
  std::vector<Scalar> compileKeys(const RelNode &n, const RelNode &input, bool projected, const ComputedBindings *agg = nullptr) {
    return compileRexList(n.rexKeys, &input, projected, n.origin, agg);
  }
  std::vector<Scalar> compilePredicates(const RelNode &n, const RelNode &input, const ComputedBindings *aggregate = nullptr) {
    if (!sqlite) {
      for (const RexId rid : n.rexPredicates) {
        if (!rid || rid >= plan.rex.nodes.size()) continue;
        const auto mr = refOf(rid);
        if (mr.query && mr.expression) {
          const auto &e = exprAt(mr);
          if (e.type != ValueType::Boolean && e.type != ValueType::Null && e.type != ValueType::Unknown)
            fail(e.origin, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
        } else {
          const auto &rn = plan.rex.get(rid);
          if (rn.typeFamily != TypeFamily::Boolean && rn.typeFamily != TypeFamily::Null && rn.typeFamily != TypeFamily::Unknown)
            fail(rn.origin, "local predicate requires a Boolean value", DiagnosticCode::InvalidQueryShape);
        }
      }
    }
    return compileRexList(n.rexPredicates, &input, false, n.origin, aggregate);
  }
  bool matches(const std::vector<Scalar> &expressions, const LocalRow &row) {
    bool kept = true;
    for (const auto &expression : expressions)
      kept &= truth(eval(expression, row), expression.back().origin) == Truth::True;
    return kept;
  }
  Rows filter(const RelNode &n, const RelNode &input, Rows rows) {
    const auto expressions = compilePredicates(n, input);
    rows.erase(std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
      step(n.origin); return !matches(expressions, row);
    }), rows.end());
    return rows;
  }
  Rows scalarCalc(const RelNode &n,const RelNode &input,Rows rows) {
    const auto conditions=compilePredicates(n,input);
    const auto projected=compileKeys(n,input,false);
    std::size_t kept=0;
    for (auto &row:rows) {
      step(n.origin);
      if (!matches(conditions,row)) continue;
      auto &target=rows[kept++];
      if (projected.empty()) {
        if (&target!=&row) target=std::move(row);
      } else {
        rowBudget(n.origin,projected.size(),kept);
        LocalRow values;
        values.reserve(projected.size());
        for (const auto &value:projected) values.push_back(eval(value,row));
        target=std::move(values);
      }
    }
    rows.resize(kept);
    return rows;
  }
  std::optional<OperatorInfo> nativeOperator(const ModelExpression &call, RoutineKind kind) const {
    if (call.kind != ModelExprKind::Call || call.extraOrEmpty().window ||
        (call.routineResolved && (sqlite || call.extraOrEmpty().routineSchema != "pg_catalog" ||
         call.routineKind != kind || call.routineVolatility != FunctionVolatility::Immutable)))
      return std::nullopt;
    const auto builtin = builtinOperator(plan.program.sourceDialect, call.name, call.nameQuoted, call.operands.size());
    return builtin && builtin->kind == kind ? builtin : std::nullopt;
  }
  std::optional<double> literalFraction(ModelRef ref) {
    const auto *value=&exprAt(ref);
    const auto &type=plan.program.types.get(value->sqlType);
    if (value->kind==ModelExprKind::Cast && value->operands.size()==1 &&
        type.family==TypeFamily::Floating && type.bits==64 && !type.arrayDimensions && type.opaqueName.empty())
      value=&exprAt({ref.query,value->operands.front()});
    bool negative=false;
    if (value->kind==ModelExprKind::Unary && value->operands.size()==1 &&
        (value->value=="+" || value->value=="-")) {
      negative=value->value=="-";
      value=&exprAt({ref.query,value->operands.front()});
    }
    if (value->kind==ModelExprKind::Null) return {};
    if (value->kind!=ModelExprKind::Number || value->value.size()>128)
      fail(value->origin,"local discrete percentile needs a bounded numeric literal or NULL fraction");
    std::istringstream input(value->value);
    input.imbue(std::locale::classic());
    double fraction=0;
    if (!(input>>fraction) || !input.eof())
      fail(value->origin,"discrete percentile fraction is outside the supported double precision range");
    return negative?-fraction:fraction;
  }
  AggregateTerm aggregateTerm(ModelRef ref, const ModelExpression &expression,
                              const ModelExpression &call, AggregateKind kind,
                              const RelNode &input, const ComputedBindings *bindings = nullptr) {
    const bool percentile=kind==AggregateKind::PercentileDisc;
    const bool emptyCount=sqlite && kind==AggregateKind::Count && call.operands.empty() && !call.distinct;
    if (!emptyCount && call.operands.size() != (percentile?2u:1u))
      fail(expression.origin, "local aggregate requires one exact scalar");
    AggregateTerm term{kind, expression.origin, {}, {}, call.distinct, false, {}};
    if (!capturedRows.empty() && !bindings) {
      // PostgreSQL can attach an aggregate that uses only outer variables
      // to an enclosing query block. The local operator owns only this block.
      std::vector<ExprId> pending{ref.expression};
      while (!pending.empty()) {
        const auto &part=exprAt({ref.query,pending.back()});
        pending.pop_back();
        step(part.origin);
        if (part.query || (part.binding && part.binding->scope!=ref.query))
          fail(part.origin,"local aggregate requires arguments owned by its query block");
        pending.insert(pending.end(),part.operands.begin(),part.operands.end());
      }
    }
    if (!emptyCount) {
      const ModelRef argument{ref.query, call.operands.back()};
      const auto &arg = exprAt(argument);
      const auto &argumentType=plan.program.types.get(arg.sqlType);
      if (!sqlite && kind==AggregateKind::Sum &&
          (signedIntegerBits(argumentType)==64 || numericType(argumentType)))
        term.kind=AggregateKind::SumNumeric;
      if (kind==AggregateKind::Average &&
          (sqlite || (!signedIntegerBits(argumentType) && !numericType(argumentType))))
        fail(arg.origin,"local AVG requires an exact PostgreSQL integer or numeric input");
      if (kind==AggregateKind::Mode || percentile) {
        if (!call.extraOrEmpty().withinGroup || !signedIntegerBits(argumentType))
          fail(arg.origin,"local ordered-set aggregate requires a signed PostgreSQL integer ordering value");
        term.descending=call.extraOrEmpty().withinGroup->descending;
        if (percentile) term.fraction=literalFraction({ref.query,call.operands.front()});
      }
      if (arg.kind != ModelExprKind::Star) {
        if (!sqlite && kind != AggregateKind::Count && arg.type == ValueType::Boolean)
          fail(arg.origin, "local PostgreSQL SUM/MIN/MAX requires an integer input");
        compileScalar(term.argument, argument, &input, false, 0, bindings);
      } else if (kind != AggregateKind::Count || call.distinct || arg.name.size() > 1) {
        fail(arg.origin, "local wildcard aggregate requires COUNT(*)");
      }
    }
    if (expression.kind == ModelExprKind::AggregateFilter) {
      if (expression.operands.size() != 2)
        fail(expression.origin, "invalid aggregate FILTER shape", DiagnosticCode::InvalidQueryShape);
      const ModelRef refFilter{ref.query, expression.operands.back()};
      const auto &predicate = exprAt(refFilter);
      if (!sqlite && predicate.type != ValueType::Boolean && predicate.type != ValueType::Null &&
          predicate.type != ValueType::Unknown)
        fail(predicate.origin, "aggregate FILTER requires a Boolean predicate", DiagnosticCode::InvalidQueryShape);
      compileScalar(term.filter, refFilter, &input, false, 0, bindings);
    }
    return term;
  }
  std::vector<AggregateTerm> aggregateTerms(const RelNode &project, const RelNode *having,
      const RelNode &input, ComputedBindings &bindings, std::vector<ModelRef> &grouping) {
    const auto &query = modelQuery(plan, project.query);
    std::vector<ModelRef> work;
    for (RexId rid : project.rexKeys) pushRexWork(rid, work);
    if (having) for (RexId rid : having->rexPredicates) pushRexWork(rid, work);
    std::set<ExprId> visited;
    std::vector<AggregateTerm> terms;
    while (!work.empty()) {
      const auto ref = work.back();
      work.pop_back();
      if (ref.query != query.id) fail(project.origin, "aggregate term is outside the query block");
      const auto &expression = exprAt(ref);
      step(expression.origin);
      if (!visited.insert(ref.expression).second) continue;
      if (expression.kind == ModelExprKind::Window && !expression.operands.empty()) {
        const auto &base = exprAt({query.id, expression.operands.front()});
        const bool filtered = base.kind == ModelExprKind::AggregateFilter && base.operands.size() == 2;
        const auto &call = filtered ? exprAt({query.id, base.operands.front()}) : base;
        for (auto child : call.operands) work.push_back({query.id, child});
        if (filtered) work.push_back({query.id, base.operands.back()});
        for (auto child = expression.operands.begin() + 1; child != expression.operands.end(); ++child)
          work.push_back({query.id, *child});
        continue;
      }
      const bool filtered = expression.kind == ModelExprKind::AggregateFilter;
      if (filtered && expression.operands.size() != 2)
        fail(expression.origin, "invalid aggregate FILTER shape", DiagnosticCode::InvalidQueryShape);
      const auto &call = filtered ? exprAt({query.id, expression.operands.front()}) : expression;
      if (!sqlite && !filtered) {
        const auto scalar = nativeOperator(call, RoutineKind::Scalar);
        if (scalar && scalar->name == "GROUPING") {
          charge(expression.origin, sizeof(ModelRef));
          grouping.push_back(ref);
          continue;
        }
      }
      const auto builtin = nativeOperator(call, RoutineKind::Aggregate);
      if (!builtin) {
        for (auto child : expression.operands) work.push_back({query.id, child});
        continue;
      }
      const auto &name = builtin->name;
      const bool mode=name=="MODE" && call.extraOrEmpty().withinGroup;
      const bool percentile=name=="PERCENTILE_DISC" && call.extraOrEmpty().withinGroup;
      const bool emptyCount=sqlite && name=="COUNT" && call.operands.empty() && !call.distinct;
      if ((!emptyCount && call.operands.size()!=(percentile?2u:1u)) ||
          (!mode && !percentile && name!="COUNT" && name!="SUM" && name!="AVG" && name!="MIN" && name!="MAX"))
        fail(expression.origin,"local aggregate requires a supported function of one exact scalar");
      const auto kind=percentile?AggregateKind::PercentileDisc:mode?AggregateKind::Mode:
          name=="COUNT"?AggregateKind::Count:name=="SUM"?AggregateKind::Sum:
          name=="AVG"?AggregateKind::Average:name=="MIN"?AggregateKind::Min:AggregateKind::Max;
      charge(expression.origin, sizeof(AggregateTerm) + 2 * sizeof(std::size_t));
      bindings.terms.emplace(ref.expression, input.outputs.size() + terms.size());
      terms.push_back(aggregateTerm(ref, expression, call, kind, input));
    }
    return terms;
  }
  void accumulate(const AggregateTerm &term, Accumulator &result, const LocalRow &row) {
    auto host = evalHost();
    interpreter_eval_detail::accumulate(host, term, result, row);
  }
  LocalValue finishAggregate(const AggregateTerm &term, const Accumulator &state) {
    auto host = evalHost();
    return interpreter_eval_detail::finishAggregate(host, term, state);
  }
  std::pair<const RelNode *, const RelNode *> groupedInput(const RelNode &input) const {
    if (input.kind == RelKind::Aggregate && !input.distinct) return {&input, nullptr};
    if (input.kind == RelKind::Filter && !input.inputs.empty()) {
      const auto &group = plan.nodes.at(input.inputs.front());
      if (group.kind == RelKind::Aggregate && !group.distinct) return {&group, &input};
    }
    return {nullptr, nullptr};
  }
  std::size_t groupingSlot(ModelRef ref, const RelNode &input) {
    const auto &query = modelQuery(plan, ref.query);
    const auto *key = &exprAt(ref);
    if (key->outputColumn && *key->outputColumn < query.projections.size())
      key = &exprAt({query.id, query.projections[*key->outputColumn].expression});
    step(key->origin, input.outputs.size() + 1);
    if (key->kind != ModelExprKind::Name)
      fail(key->origin, "local GROUP BY requires directly bound columns");
    return binding(*key, &input);
  }
  GroupedRows aggregateRows(const RelNode &project, const RelNode &aggregate,
                            const RelNode *having, std::size_t depth) {
    if (aggregate.query != project.query || aggregate.inputs.size() != 1 ||
        (sqlite && !aggregate.rexGroupingSets.empty()) || (having && having->query != project.query) ||
        project.rexKeys.size() != project.outputs.size())
      fail(project.origin, "local aggregation requires explicit projection and simple grouping columns");
    if (having) checkScalarDependencies(*having, 1);
    const auto &input = plan.nodes.at(aggregate.inputs.front());
    ComputedBindings bindings{project.query, {}, std::set<std::size_t>{}};
    for (RexId rid : aggregate.rexKeys) {
      const auto slot = groupingSlot(refOf(rid), input);
      if (bindings.groupedColumns->insert(slot).second)
        charge(aggregate.origin, sizeof(std::size_t) + 3 * sizeof(void *));
    }
    std::vector<ModelRef> grouping;
    const auto terms = aggregateTerms(project, having, input, bindings, grouping);
    std::vector<std::vector<std::size_t>> maskColumns;
    const auto maskBase = input.outputs.size() + terms.size();
    for (auto ref : grouping) {
      const auto &call = exprAt(ref);
      if (call.operands.empty() || call.operands.size() > 31)
        fail(call.origin, "invalid GROUPING column count", DiagnosticCode::InvalidQueryShape);
      charge(call.origin, sizeof(std::vector<std::size_t>) + (2 + call.operands.size()) * sizeof(std::size_t));
      std::vector<std::size_t> columns;
      for (auto id : call.operands) {
        const auto slot = groupingSlot({ref.query, id}, input);
        if (!bindings.groupedColumns->count(slot))
          fail(call.origin, "GROUPING argument is outside the grouping columns", DiagnosticCode::InvalidQueryShape);
        columns.push_back(slot);
      }
      bindings.terms.emplace(ref.expression, maskBase + maskColumns.size());
      maskColumns.push_back(std::move(columns));
    }
    const auto restrictions = having ? compilePredicates(*having, input, &bindings) : std::vector<Scalar>{};
    const auto source = execute(aggregate.inputs.front(), depth + 1);
    Rows output;
    const auto width = maskBase + maskColumns.size();
    const auto appendGroups = [&](const std::vector<std::size_t> &slots) {
      std::map<LocalRow, std::vector<Accumulator>> groups;
      const auto createGroup = [&](const LocalRow &key) -> std::vector<Accumulator> & {
        if (groups.size() >= limits.maxRows)
          fail(aggregate.origin, "local grouping exceeds its row budget", DiagnosticCode::ResourceLimit);
        charge(project.origin, sizeof(LocalRow) + key.size() * sizeof(LocalValue) +
                               terms.size() * sizeof(Accumulator) + 4 * sizeof(void *));
        return groups.try_emplace(key, terms.size()).first->second;
      };
      if (slots.empty()) createGroup({});
      charge(project.origin, slots.size() * sizeof(LocalValue) + maskColumns.size() * sizeof(std::int64_t));
      LocalRow key(slots.size());
      for (const auto &row : source) {
        step(project.origin, slots.size() + 1);
        for (std::size_t i = 0; i < slots.size(); ++i) {
          key[i] = row.at(slots[i]);
          requireNonText(key[i], aggregate.origin);
        }
        const auto group = groups.find(key);
        auto &values = group == groups.end() ? createGroup(key) : group->second;
        for (std::size_t i = 0; i < terms.size(); ++i) accumulate(terms[i], values[i], row);
      }
      std::vector<std::int64_t> masks;
      for (const auto &columns : maskColumns) {
        std::int64_t mask = 0;
        for (auto slot : columns) {
          step(project.origin);
          mask = mask * 2 + !std::binary_search(slots.begin(), slots.end(), slot);
        }
        masks.push_back(mask);
      }
      rowBudget(project.origin, width, groups.size());
      for (const auto &[group, values] : groups) {
        step(project.origin, slots.size() + terms.size() + masks.size() + 1);
        LocalRow groupRow(width);
        for (std::size_t i = 0; i < slots.size(); ++i) groupRow[slots[i]] = group[i];
        for (std::size_t i=0;i<terms.size();++i)
          groupRow[input.outputs.size()+i]=finishAggregate(terms[i],values[i]);
        for (std::size_t i = 0; i < masks.size(); ++i) groupRow[maskBase + i] = masks[i];
        if (!matches(restrictions, groupRow)) continue;
        if (output.size() >= limits.maxRows)
          fail(aggregate.origin, "local grouping sets exceed their combined row budget", DiagnosticCode::ResourceLimit);
        output.push_back(std::move(groupRow));
      }
    };
    if (aggregate.rexGroupingSets.empty()) {
      charge(aggregate.origin, bindings.groupedColumns->size() * sizeof(std::size_t));
      const std::vector<std::size_t> slots(bindings.groupedColumns->begin(), bindings.groupedColumns->end());
      appendGroups(slots);
    } else for (const auto &set : aggregate.rexGroupingSets) {
      charge(aggregate.origin, set.size() * sizeof(std::size_t));
      std::vector<std::size_t> slots;
      for (RexId rid : set) slots.push_back(groupingSlot(refOf(rid), input));
      std::sort(slots.begin(), slots.end());
      slots.erase(std::unique(slots.begin(), slots.end()), slots.end());
      appendGroups(slots);
    }
    return {input, std::move(bindings), std::move(output)};
  }
  Rows join(const RelNode &n, const RelNode &lhs, const RelNode &rhs,
            const Rows &left, const Rows &right) {
    const auto width = n.outputs.size(), leftWidth = lhs.outputs.size(), rightWidth = rhs.outputs.size();
    const bool preserveLeft = n.join == JoinKind::Left || n.join == JoinKind::Full;
    const bool preserveRight = n.join == JoinKind::Right || n.join == JoinKind::Full;
    const bool unsupportedOrder = n.fixedOrder && !(sqlite && n.join == JoinKind::Cross);
    if (n.distinct || unsupportedOrder || n.correlated || n.join == JoinKind::First ||
        width != leftWidth + rightWidth)
      fail(n.origin, "local join requires independent inputs without column coalescing");
    const auto expressions = compilePredicates(n, n);
    using JoinKey = std::array<std::int64_t, 4>;
    struct JoinKeyHash {
      std::size_t operator()(const JoinKey &key) const {
        std::size_t seed = 0;
        for (auto value : key)
          seed ^= std::hash<std::int64_t>{}(value) + 0x9e3779b9U + (seed << 6) + (seed >> 2);
        return seed;
      }
    };
    std::array<std::size_t, JoinKey{}.size()> leftSlots{}, rightSlots{};
    std::size_t keyCount = 0;
    constexpr auto entryBytes = sizeof(std::pair<const JoinKey,std::vector<std::size_t>>) +
        4 * sizeof(void *) + sizeof(std::size_t);
    const bool preferLeft = n.join == JoinKind::Inner && left.size() < right.size();
    const auto hashRows = preferLeft ? left.size() : right.size();
    if (!sqlite && !n.rexPredicates.empty() && n.rexPredicates.size() <= leftSlots.size() &&
        left.size() >= 16 && right.size() >= 16 &&
        hashRows <= (limits.maxBytes - bytes) / (2 * entryBytes)) {
      const auto slot = [](const RelNode &input, const ColumnRef &key) -> std::optional<std::size_t> {
        std::optional<std::size_t> found;
        for (std::size_t i = 0; i < input.outputs.size(); ++i) {
          const auto &output = input.outputs[i];
          if (output.query != key.query || output.table != key.table || output.name != key.name) continue;
          if (found) return {};
          found = i;
        }
        return found;
      };
      for (auto predicate : n.rexPredicates) {
        const auto equality = integerEqualityColumns(plan, predicate, IntegerEquality::ExactSigned);
        if (!equality) break;
        auto l = slot(lhs, equality->first), r = slot(rhs, equality->second);
        if (!l || !r) {
          l = slot(lhs, equality->second);
          r = slot(rhs, equality->first);
        }
        if (!l || !r) break;
        leftSlots[keyCount] = *l;
        rightSlots[keyCount] = *r;
        ++keyCount;
      }
      if (keyCount != n.rexPredicates.size()) keyCount = 0;
    }
    const auto integerKey = [&](const LocalRow &row, const auto &slots) -> std::optional<JoinKey> {
      JoinKey key{};
      for (std::size_t i = 0; i < keyCount; ++i) {
        const auto &value = row.at(slots[i]);
        if (isNull(value)) return std::nullopt;
        const auto component = std::get_if<std::int64_t>(&value);
        if (!component)
          fail(n.origin, "local integer join key does not match its bound type", DiagnosticCode::InvalidQueryShape);
        key[i] = *component;
      }
      return key;
    };
    // Inner joins may build either side. Outer joins retain the original
    // probe/build orientation, including their unmatched-row handling.
    const bool buildLeft = keyCount && preferLeft;
    const auto &probe = buildLeft ? right : left;
    const auto &build = buildLeft ? left : right;
    const auto &probeSlots = buildLeft ? rightSlots : leftSlots;
    const auto &buildSlots = buildLeft ? leftSlots : rightSlots;
    const auto probeOffset = buildLeft ? leftWidth : 0;
    const auto buildOffset = buildLeft ? 0 : leftWidth;
    const auto probeWidth = buildLeft ? rightWidth : leftWidth;
    const auto buildWidth = buildLeft ? leftWidth : rightWidth;
    std::unordered_map<JoinKey,std::vector<std::size_t>,JoinKeyHash> index;
    if (keyCount) {
      charge(n.origin, build.size() * entryBytes);
      index.reserve(build.size());
      for (std::size_t i = 0; i < build.size(); ++i) {
        step(n.origin, keyCount);
        if (const auto key = integerKey(build[i], buildSlots)) index[*key].push_back(i);
      }
    }
    charge(n.origin, (preserveRight ? right.size() : 0) + width * sizeof(LocalValue));
    std::vector<bool> matchedRight(preserveRight ? right.size() : 0);
    LocalRow pair(width);
    Rows output;
    auto emit = [&]() {
      if (output.size() >= limits.maxRows)
        fail(n.origin, "local interpreter exceeded its row budget", DiagnosticCode::ResourceLimit);
      charge(n.origin, sizeof(LocalRow) + width * sizeof(LocalValue));
      output.push_back(pair);
    };
    for (const auto &row : probe) {
      step(n.origin, probeWidth + 1);
      std::copy(row.begin(), row.end(), pair.begin() + probeOffset);
      bool matched = false;
      const auto visit = [&](std::size_t j) {
        step(n.origin, buildWidth + 1);
        std::copy(build[j].begin(), build[j].end(), pair.begin() + buildOffset);
        if (!keyCount && !matches(expressions, pair)) return;
        matched = true;
        if (preserveRight) matchedRight[j] = true;
        emit();
      };
      if (keyCount) {
        step(n.origin, keyCount);
        if (const auto key = integerKey(row, probeSlots)) {
          const auto found = index.find(*key);
          if (found != index.end())
            for (auto j : found->second) visit(j);
        }
      } else {
        for (std::size_t j = 0; j < build.size(); ++j) visit(j);
      }
      if (preserveLeft && !matched) {
        std::fill(pair.begin() + leftWidth, pair.end(), LocalValue{std::monostate{}});
        emit();
      }
    }
    if (preserveRight) {
      std::fill(pair.begin(), pair.begin() + leftWidth, LocalValue{std::monostate{}});
      for (std::size_t j = 0; j < right.size(); ++j) {
        step(n.origin, rightWidth + 1);
        if (matchedRight[j]) continue;
        std::copy(right[j].begin(), right[j].end(), pair.begin() + leftWidth);
        emit();
      }
    }
    return output;
  }
  Rows executeDependent(RelId id,std::size_t depth,const RelNode &schema,const LocalRow &row) {
    charge(schema.origin,sizeof(CapturedRow));
    capturedRows.push_back({schema,row,{}});
    auto rows=execute(id,depth);
    capturedRows.pop_back();
    return rows;
  }
  Rows correlate(const RelNode &join,std::size_t depth) {
    if (sqlite || join.inputs.size()!=2 || join.distinct || !join.correlated ||
        !join.rexPredicates.empty() || (join.join!=JoinKind::Cross && join.join!=JoinKind::Left))
      fail(join.origin,"local LATERAL requires a PostgreSQL CROSS or LEFT dependent join");
    const auto &left=plan.nodes.at(join.inputs[0]);
    const auto &right=plan.nodes.at(join.inputs[1]);
    const auto &owner=modelQuery(plan,join.query);
    if (right.kind!=RelKind::Subquery || right.scalar || right.materialized ||
        right.query!=join.query || !right.table || *right.table>=owner.tables.size() ||
        left.query!=join.query || join.outputs.size()!=left.outputs.size()+right.outputs.size())
      fail(join.origin,"local LATERAL requires a bound derived right input");
    const auto &derived=owner.tables[*right.table];
    const auto &inner=modelQuery(plan,derived.query);
    if (!derived.name.empty() || inner.scope.parent!=join.query || !inner.scope.parentTables)
      fail(join.origin,"local LATERAL requires verified outer scope bindings");
    auto input=execute(join.inputs[0],depth+1);
    Rows result;
    for (const auto &row:input) {
      step(join.origin);
      auto matches=executeDependent(join.inputs[1],depth+1,left,row);
      const auto append=[&](LocalRow values) {
        if (result.size()>=limits.maxRows)
          fail(join.origin,"local LATERAL exceeded its output row budget",DiagnosticCode::ResourceLimit);
        step(join.origin,join.outputs.size());
        charge(join.origin,sizeof(LocalRow)+join.outputs.size()*sizeof(LocalValue));
        values.insert(values.begin(),row.begin(),row.end());
        result.push_back(std::move(values));
      };
      if (matches.empty() && join.join==JoinKind::Left) append(LocalRow(right.outputs.size()));
      for (auto &match:matches) append(std::move(match));
    }
    return result;
  }
  Rows membership(const RelNode &join,std::size_t depth) {
    const auto fields=membershipColumns(plan,join);
    if (sqlite || !fields)
      fail(join.origin,"local membership requires verified PostgreSQL signed integer or Boolean keys");
    const auto &keys=*join.membershipKeys;
    const auto width=signedIntegerBits(plan.program.types.get(rexExprSqlType(plan,keys.right)));
    const auto keyOf = [&](const LocalValue &value) -> std::optional<std::int64_t> {
      if (std::holds_alternative<std::monostate>(value)) return {};
      if (width) {
        if (const auto *key = std::get_if<std::int64_t>(&value)) return *key;
      } else if (const auto *key = std::get_if<bool>(&value)) return *key ? 1 : 0;
      fail(join.origin, "local membership row has an incompatible key type");
    };
    const auto slot=[&](RelId source,const ColumnRef &field) {
      const auto &columns=plan.nodes.at(source).outputs;
      const auto found=std::find_if(columns.begin(),columns.end(),[&](const auto &column) {
        return column.query==field.query && column.table==field.table && column.name==field.name;
      });
      return static_cast<std::size_t>(found-columns.begin());
    };
    const auto leftOrdinal=slot(join.inputs.front(),fields->first);
    const auto rightOrdinal=slot(join.inputs.back(),fields->second);
    const bool anti=join.kind==RelKind::AntiJoin, mark=join.kind==RelKind::MarkJoin, nullAware=nullAwareAntiJoin(plan,join);
    auto outer=execute(join.inputs[0],depth+1);
    if (outer.empty()) return outer;
    const RelationKeySet *lookup=nullptr;
    RelationKeySet keysAtSource;
    if (relations && width && !nullAware && !(mark && join.distinct) && plan.nodes.at(join.inputs.back()).kind==RelKind::Scan && outer.size()<=RelationKeySet::maxKeys) {
      charge(join.origin,sizeof(RelationKeySet::Column)+outer.size()*sizeof(RelationKeySet::Key));
      keysAtSource.columns.push_back({rexBindingInfo(plan,keys.right)->column,*width}); keysAtSource.keys.reserve(outer.size());
      for (const auto &row:outer) {
        step(join.origin); if (const auto value=keyOf(row.at(leftOrdinal)); value && fitsSignedInteger(*value, *width)) keysAtSource.keys.push_back({*value,0,0,0});
      }
      std::sort(keysAtSource.keys.begin(),keysAtSource.keys.end());
      keysAtSource.keys.erase(std::unique(keysAtSource.keys.begin(),keysAtSource.keys.end()),keysAtSource.keys.end());
      lookup=&keysAtSource;
    }
    auto inner=execute(join.inputs[1],depth+1,{},nullptr,nullptr,lookup);
    std::unordered_set<std::int64_t> matches;
    const auto keyCapacity = width ? inner.size() : std::min<std::size_t>(2, inner.size());
    charge(join.origin,keyCapacity*(sizeof(std::int64_t)+4*sizeof(void *)));
    matches.reserve(keyCapacity);
    bool hasNull=false;
    for (const auto &row:inner) {
      step(join.origin);
      if (const auto key=keyOf(row.at(rightOrdinal))) matches.insert(*key);
      else hasNull=true;
    }
    if (mark) {
      for (auto &row:outer) {
        step(join.origin); const auto key=keyOf(row.at(leftOrdinal)); const bool exists=key && matches.find(*key)!=matches.end();
        row.push_back(join.distinct?(exists?boolean(true):(!inner.empty() && (!key || hasNull)?LocalValue{}:boolean(false))):boolean(exists));
      }
      return outer;
    }
    const auto removed=std::remove_if(outer.begin(),outer.end(),[&](const auto &row) {
      step(join.origin); const auto key=keyOf(row.at(leftOrdinal)); const bool exists=key && matches.find(*key)!=matches.end();
      return (nullAware && !inner.empty() && (!key || hasNull)) || exists==anti;
    });
    outer.erase(removed,outer.end());
    return outer;
  }
  Rows deduplicate(const RelNode &n, Rows rows) {
    rowBudget(n.origin, n.outputs.size(), rows.size());
    std::set<LocalRow> seen;
    const auto firstDropped = std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
      step(n.origin, row.size() + 1);
      for (const auto &value : row) requireNonText(value, n.origin);
      return !seen.insert(row).second;
    });
    rows.erase(firstDropped, rows.end());
    return rows;
  }
  struct RowHash {
    std::size_t operator()(const LocalRow &row) const {
      auto hash = row.size();
      for (const auto &value : row) {
        const auto cell = std::visit([](const auto &scalar) -> std::size_t {
          using T = std::decay_t<decltype(scalar)>;
          if constexpr (std::is_same_v<T, LocalText>) return std::hash<std::string_view>{}(scalar.utf8());
          else if constexpr (std::is_same_v<T, LocalNumeric>) return scalar.hash();
          else return std::hash<T>{}(scalar);
        }, value);
        hash ^= cell + std::size_t{0x9e3779b9u} + (hash << 6) + (hash >> 2);
      }
      return hash;
    }
  };
  Rows set(const RelNode &n, Rows left, Rows right) {
    const auto numeric=numericColumns(n);
    normalizeNumericRows(left,numeric,n.origin);
    normalizeNumericRows(right,numeric,n.origin);
    std::vector<std::size_t> types(n.outputs.size());
    compatible(left, types, n.origin);
    compatible(right, types, n.origin);
    const bool intersect = n.setKind == SetKind::Intersect;
    // Equal numeric cells can have different display scales. Preserve the
    // left arm's representative when returning matched numeric rows.
    const bool buildLeft=intersect && numeric.empty() && left.size()<=right.size();
    auto &build=buildLeft?left:right;
    auto &probe=buildLeft?right:left;
    charge(n.origin, build.size() * (sizeof(std::pair<const LocalRow, std::size_t>) + 4 * sizeof(void *)));
    std::unordered_map<LocalRow, std::size_t, RowHash> counts;
    counts.reserve(build.size());
    for (auto &row : build) {
      step(n.origin, row.size() + 1);
      ++counts[std::move(row)];
    }
    const auto firstDropped = std::remove_if(probe.begin(), probe.end(), [&](const auto &row) {
      step(n.origin, row.size() + 1);
      const auto found = counts.find(row);
      const auto matches = found != counts.end() && found->second != 0;
      if (matches && !n.distinct) --found->second;
      return matches != intersect;
    });
    probe.erase(firstDropped, probe.end());
    if (n.distinct) return deduplicate(n, std::move(probe));
    return std::move(probe);
  }
  Rows unionRows(const RelNode &n, std::size_t depth) {
    Rows output;
    const auto numeric=numericColumns(n);
    std::vector<std::size_t> types(n.outputs.size());
    for (auto input : n.inputs) {
      auto rows = execute(input, depth + 1);
      normalizeNumericRows(rows,numeric,n.origin);
      compatible(rows,types,n.origin);
      if (rows.size() > limits.maxRows - output.size())
        fail(n.origin, "local interpreter exceeded its row budget", DiagnosticCode::ResourceLimit);
      charge(n.origin, rows.size() * sizeof(LocalRow));
      output.insert(output.end(), std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
    }
    return n.distinct ? deduplicate(n, std::move(output)) : std::move(output);
  }
  Rows repeatUnion(const RelNode &n, std::size_t depth) {
    if (sqlite || n.setKind != SetKind::Union || !n.workingTableOf || n.inputs.size() != 2)
      fail(n.origin, "local recursive execution requires a PostgreSQL working-table UNION");
    const auto seed = n.inputs[0];
    auto delta = execute(seed, depth + 1);
    const auto width = n.outputs.size();
    std::vector<std::size_t> types(width);
    compatible(delta, types, n.origin);
    if (!delta.empty() && std::any_of(types.begin(), types.end(), [](auto type) { return type == 0; }))
      fail(n.origin, "local recursion requires a known non-NULL seed value for each output type");
    std::set<LocalRow> seen;
    const auto removeSeen = [&](Rows &rows) {
      if (!n.distinct) return;
      rowBudget(n.origin, width, rows.size());
      const auto duplicate = std::remove_if(rows.begin(), rows.end(), [&](const auto &row) {
        step(n.origin, width + 1);
        return !seen.insert(row).second;
      });
      rows.erase(duplicate, rows.end());
    };
    removeSeen(delta);
    Rows out;
    for (std::size_t iteration = 0; !delta.empty(); ++iteration) {
      step(n.origin);
      if (iteration >= limits.maxIterations || delta.size() > limits.maxRows - out.size())
        fail(n.origin, "local recursive query exceeded its iteration or row budget", DiagnosticCode::ResourceLimit);
      const auto inserted = working.emplace(n.workingTableOf, WorkingRows{delta, seed, width});
      if (!inserted.second)
        fail(n.origin, "recursive work table re-entered its owner", DiagnosticCode::InvalidQueryShape);
      auto next = execute(n.inputs[1], depth + 1);
      working.erase(inserted.first);
      compatible(next, types, n.origin);
      removeSeen(next);
      rowBudget(n.origin, width, delta.size());
      out.insert(out.end(), std::make_move_iterator(delta.begin()), std::make_move_iterator(delta.end()));
      delta = std::move(next);
    }
    return out;
  }
  Rows workingRows(const RelNode &n) {
    const auto source = working.find(n.workingTableOf);
    if (source == working.end() || source->second.seed != n.workingSeed ||
        n.outputs.size() != source->second.width || !n.inputs.empty())
      fail(n.origin, "recursive work table has no compatible active iteration", DiagnosticCode::InvalidQueryShape);
    const auto &rows = source->second.rows;
    rowBudget(n.origin, n.outputs.size(), rows.size());
    step(n.origin, rows.size());
    return rows;
  }
  Rows evaluateKeys(const std::vector<Scalar> &expressions, const Rows &rows, SourceRange origin) {
    rowBudget(origin, expressions.size(), rows.size());
    Rows keys;
    keys.reserve(rows.size());
    for (const auto &row : rows) {
      LocalRow key;
      key.reserve(expressions.size());
      for (const auto &expression : expressions) key.push_back(eval(expression, row));
      keys.push_back(std::move(key));
    }
    std::vector<std::size_t> types(expressions.size());
    compatible(keys, types, origin);
    return keys;
  }
  bool orderedBefore(const LocalRow &a, const LocalRow &b, const std::vector<bool> &descending,
                     const std::vector<std::string> &nullOrdering, SourceRange origin) {
    step(origin, a.size() + 1);
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (a[i] == b[i]) continue;
      if (isNull(a[i]) || isNull(b[i])) {
        const bool first = nullOrdering[i] == "FIRST" ||
            (nullOrdering[i].empty() && descending[i] != sqlite);
        return isNull(a[i]) == first;
      }
      return descending[i] ? b[i] < a[i] : a[i] < b[i];
    }
    return false;
  }
  Rows sort(const RelNode &n, const RelNode &input, Rows rows) {
    if (n.rexKeys.size() != n.descending.size() || n.rexKeys.size() != n.nullOrdering.size())
      fail(n.origin, "invalid local sort key shape", DiagnosticCode::InvalidQueryShape);
    const auto expressions = compileKeys(n, input, true);
    const auto keys = evaluateKeys(expressions, rows, n.origin);
    charge(n.origin, rows.size() * sizeof(std::size_t) + sizeof(LocalRow) * rows.size());
    std::vector<std::size_t> order(rows.size()); std::iota(order.begin(), order.end(), std::size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](auto l, auto r) { return orderedBefore(keys[l], keys[r], n.descending, n.nullOrdering, n.origin); });
    Rows sorted; sorted.reserve(rows.size());
    for (auto i : order) sorted.push_back(std::move(rows[i]));
    return sorted;
  }
  std::size_t windowIntegerArgument(ModelRef ref, bool allowZero = false) {
    const auto &arg = exprAt(ref);
    const auto *message = allowZero ? "local window offset requires a nonnegative 32-bit integer literal"
                                    : "local window position requires a positive 32-bit integer literal";
    if (arg.kind != ModelExprKind::Number)
      fail(arg.origin, message);
    const auto number = integer(arg.value, arg.origin);
    if (!int32(number) || number < (allowZero ? 0 : 1))
      fail(arg.origin, message);
    return static_cast<std::size_t>(number);
  }
  void compileWindowInteger(Scalar &output,ModelRef ref,const RelNode &input,
                            const ComputedBindings &bindings,std::string_view operation) {
    const auto &argument=exprAt(ref);
    const auto bits=signedIntegerBits(plan.program.types.get(argument.sqlType));
    if (argument.kind!=ModelExprKind::Null && (!bits || *bits>32))
      fail(argument.origin,"local PostgreSQL "+std::string(operation)+" requires a signed integer argument");
    compileScalar(output,ref,&input,false,0,&bindings);
  }
  std::optional<std::int64_t> windowIntegerValue(const Scalar &expression,const LocalRow &row,
                                                std::string_view operation) {
    const auto value=eval(expression,row);
    if (isNull(value)) return {};
    const auto number=std::get_if<std::int64_t>(&value);
    if (!number || !int32(*number))
      fail(expression.back().origin,"local "+std::string(operation)+" exceeded the signed integer range",
           DiagnosticCode::InvalidQueryShape);
    return *number;
  }
  Scalar directWindowValue(ModelRef ref, const RelNode &input, const ComputedBindings &bindings) {
    Scalar scalar;
    compileScalar(scalar, ref, &input, false, 0, &bindings);
    if (scalar.size() != 1 || (scalar.front().op != Op::Load && scalar.front().op != Op::Literal))
      fail(exprAt(ref).origin, "local window value requires a literal or an already computed input");
    return scalar;
  }
  WindowFrame windowFrame(ModelRef ref, const ModelExpression &e, std::size_t offset) {
    const auto &spec = *e.extraOrEmpty().window;
    if (spec.frameUnit.empty() && offset == e.operands.size()) return {};
    if (spec.frameUnit != "ROWS" && spec.frameUnit != "GROUPS" && spec.frameUnit != "RANGE")
      fail(e.origin, "invalid local window frame unit", DiagnosticCode::InvalidQueryShape);
    auto bound = [&](WindowBound kind) -> FrameBound {
      if (kind != WindowBound::Preceding && kind != WindowBound::Following)
        return {kind == WindowBound::None ? WindowBound::CurrentRow : kind};
      if (offset >= e.operands.size())
        fail(e.origin, "missing local window frame offset", DiagnosticCode::InvalidQueryShape);
      Scalar scalar;
      compileScalar(scalar, {ref.query, e.operands[offset++]}, nullptr, false);
      const auto value = eval(scalar, {});
      const auto integer = std::get_if<std::int64_t>(&value);
      if (!integer || *integer < 0)
        fail(scalar.back().origin, "local window offset requires a nonnegative exact integer");
      if (spec.frameUnit == "RANGE" && !int32(*integer))
        fail(scalar.back().origin, "local RANGE offsets require a nonnegative 32-bit integer");
      return {kind, static_cast<std::uint64_t>(*integer)};
    };
    WindowFrame frame{spec.frameUnit == "ROWS" ? FrameUnit::Rows : FrameUnit::Peers,
                      bound(spec.start), bound(spec.end), spec.exclusion};
    if (offset != e.operands.size())
      fail(e.origin, "invalid local window frame offset count", DiagnosticCode::InvalidQueryShape);
    const auto boundedOffset = [](FrameBound b) {
      return b.kind == WindowBound::Preceding || b.kind == WindowBound::Following;
    };
    if (spec.frameUnit == "RANGE" && (boundedOffset(frame.start) || boundedOffset(frame.end))) {
      if (spec.ordering.size() != 1)
        fail(e.origin, "local RANGE offsets require one ORDER BY key", DiagnosticCode::InvalidQueryShape);
      frame.unit = FrameUnit::NumericRange;
    }
    return frame;
  }
  WindowTerm windowTerm(ModelRef ref, const ModelExpression &e, const RelNode &input,
                        const ComputedBindings &bindings) {
    if (!e.extraOrEmpty().window || e.operands.size() < 1 + e.extraOrEmpty().window->partitions + e.extraOrEmpty().window->ordering.size())
      fail(e.origin, "invalid local window shape", DiagnosticCode::InvalidQueryShape);
    const auto &base = exprAt({ref.query, e.operands.front()});
    const bool filtered = base.kind == ModelExprKind::AggregateFilter && base.operands.size() == 2;
    const auto &call = filtered ? exprAt({ref.query, base.operands.front()}) : base;
    WindowTerm term{Ranking::RowNumber, e.origin, {}, {}, {}, {}, {}};
    term.ignoreNulls = e.extraOrEmpty().windowNullTreatment && e.extraOrEmpty().windowNullTreatment->mode == WindowNullTreatment::Ignore;
    const auto frameOffset = 1 + e.extraOrEmpty().window->partitions + e.extraOrEmpty().window->ordering.size();
    const bool defaultFrame = e.extraOrEmpty().window->frameUnit.empty() && e.extraOrEmpty().window->exclusion == WindowExclusion::None &&
                              frameOffset == e.operands.size();
    const auto window = !filtered && !call.distinct ? nativeOperator(call, RoutineKind::Window) : std::nullopt;
    if (window && (window->name == "ROW_NUMBER" || window->name == "RANK" ||
                   window->name == "DENSE_RANK" || window->name == "NTILE")) {
      if (!defaultFrame)
        fail(e.origin, "local ranking currently requires an implicit frame");
      if (window->name == "NTILE") {
        TileBuckets buckets;
        const ModelRef count{ref.query,call.operands.front()};
        if (sqlite) buckets.count=windowIntegerArgument(count);
        else compileWindowInteger(buckets.countExpression,count,input,bindings,"NTILE");
        term.function=std::move(buckets);
      } else
        term.function = window->name == "ROW_NUMBER" ? Ranking::RowNumber :
                        window->name == "RANK" ? Ranking::Rank : Ranking::DenseRank;
    } else if (window && (window->name == "FIRST_VALUE" || window->name == "LAST_VALUE" ||
                          window->name == "NTH_VALUE")) {
      FrameValue value;
      value.value = directWindowValue({ref.query, call.operands.front()}, input, bindings);
      if (window->name == "NTH_VALUE") {
        const ModelRef position{ref.query,call.operands[1]};
        if (sqlite) value.position=windowIntegerArgument(position);
        else compileWindowInteger(value.positionExpression,position,input,bindings,"NTH_VALUE");
      }
      value.fromEnd = window->name == "LAST_VALUE";
      term.function = std::move(value);
      term.frame = windowFrame(ref, e, frameOffset);
    } else if (window && (window->name == "LAG" || window->name == "LEAD")) {
      if (!defaultFrame)
        fail(e.origin, "local LAG and LEAD currently require an implicit frame");
      OffsetValue value;
      const ModelRef refValue{ref.query, call.operands.front()};
      value.value = directWindowValue(refValue, input, bindings);
      value.following = window->name == "LEAD";
      if (call.operands.size() >= 2) {
        const ModelRef offset{ref.query,call.operands[1]};
        if (sqlite) value.offset=windowIntegerArgument(offset,true);
        else compileWindowInteger(value.offsetExpression,offset,input,bindings,"LAG/LEAD offset");
      }
      if (call.operands.size() == 3) {
        const ModelRef refDefault{ref.query, call.operands[2]};
        const auto &argument = exprAt(refValue);
        const auto &fallback = exprAt(refDefault);
        const auto supported = [](ValueType type) {
          return type == ValueType::Null || type == ValueType::Integer || type == ValueType::Boolean;
        };
        if (!sqlite && (!supported(argument.type) || !supported(fallback.type) ||
            (argument.type != fallback.type && argument.type != ValueType::Null && fallback.type != ValueType::Null)))
          fail(fallback.origin, "local PostgreSQL LAG and LEAD need compatible exact value and default types");
        value.fallback = directWindowValue(refDefault, input, bindings);
      }
      term.function = std::move(value);
    } else {
      const auto aggregate = nativeOperator(call, RoutineKind::Aggregate);
      if (!aggregate || call.distinct ||
          (aggregate->name!="COUNT" && aggregate->name!="SUM" && aggregate->name!="AVG" &&
           aggregate->name!="MIN" && aggregate->name!="MAX"))
        fail(e.origin,"this window function is unavailable in local execution");
      const auto kind=aggregate->name=="COUNT"?AggregateKind::Count:
          aggregate->name=="AVG"?AggregateKind::Average:aggregate->name=="MIN"?AggregateKind::Min:
          aggregate->name=="MAX"?AggregateKind::Max:AggregateKind::Sum;
      if (!sqlite && (kind==AggregateKind::Min || kind==AggregateKind::Max) && call.operands.size()==1) {
        const auto &argument=exprAt({ref.query,call.operands.front()});
        if (argument.kind!=ModelExprKind::Null && !signedIntegerBits(plan.program.types.get(argument.sqlType)))
          fail(argument.origin,"local window MIN/MAX requires a signed integer input");
      }
      term.function=aggregateTerm(ref,base,call,kind,input,&bindings);
      term.frame = windowFrame(ref, e, frameOffset);
    }
    std::vector<ModelRef> partitions, ordering;
    for (std::size_t i = 0; i < e.extraOrEmpty().window->partitions; ++i)
      partitions.push_back({ref.query, e.operands[1 + i]});
    for (std::size_t i = 0; i < e.extraOrEmpty().window->ordering.size(); ++i) {
      ordering.push_back({ref.query, e.operands[1 + e.extraOrEmpty().window->partitions + i]});
      term.descending.push_back(e.extraOrEmpty().window->ordering[i].descending);
      term.nullOrdering.push_back(e.extraOrEmpty().window->ordering[i].nulls);
    }
    term.partition = compileAll(partitions, &input, false, e.origin, &bindings);
    term.order = compileAll(ordering, &input, false, e.origin, &bindings);
    return term;
  }
  WindowOrder orderWindow(const WindowTerm &term,const Rows &rows) {
    WindowOrder result{evaluateKeys(term.partition,rows,term.origin),
                       evaluateKeys(term.order,rows,term.origin),{}};
    charge(term.origin, rows.size() * sizeof(std::size_t));
    result.order.resize(rows.size());
    std::iota(result.order.begin(),result.order.end(),std::size_t{0});
    if (!term.partition.empty() || !term.order.empty()) {
      std::stable_sort(result.order.begin(),result.order.end(),[&](auto left,auto right) {
        step(term.origin,term.partition.size()+1);
        if (result.partitions[left]!=result.partitions[right])
          return result.partitions[left]<result.partitions[right];
        return orderedBefore(result.keys[left],result.keys[right],term.descending,term.nullOrdering,term.origin);
      });
    }
    return result;
  }
  void windowRows(const WindowTerm &term, const WindowOrder &layout, Rows &rows, std::size_t slot) {
    auto host = evalHost();
    interpreter_eval_detail::windowRows(host, term, layout, rows, slot);
  }
  Rows windowProjection(const RelNode &project, const RelNode &window, std::size_t depth) {
    if (window.query != project.query || window.inputs.size() != 1)
      fail(window.origin, "local window requires one independent input");
    const auto &input = plan.nodes.at(window.inputs.front());
    const auto [group, having] = groupedInput(input);
    auto data = group ? aggregateRows(project, *group, having, depth + 1 + bool(having)) :
        GroupedRows{input, {project.query, {}, std::nullopt}, execute(window.inputs.front(), depth + 1)};
    auto &bindings = data.bindings;
    auto &rows = data.rows;
    const auto width = data.schema.outputs.size() + bindings.terms.size();
    std::vector<WindowTerm> terms;
    std::vector<ModelRef> work;
    for (RexId rid : project.rexKeys) pushRexWork(rid, work);
    std::set<ExprId> visited;
    while (!work.empty()) {
      const auto ref = work.back();
      work.pop_back();
      const auto &e = exprAt(ref);
      step(e.origin);
      if (ref.query != project.query || !visited.insert(ref.expression).second) continue;
      if (e.kind == ModelExprKind::Window) {
        charge(e.origin, sizeof(WindowTerm) + 2 * sizeof(std::size_t));
        terms.push_back(windowTerm(ref, e, data.schema, bindings));
        bindings.terms.emplace(ref.expression, width + terms.size() - 1);
      } else {
        for (auto arg : e.operands) work.push_back({ref.query, arg});
      }
    }
    rowBudget(window.origin, width + terms.size(), rows.size());
    for (auto &row : rows) row.resize(width + terms.size());
    std::vector<bool> completed(terms.size());
    charge(window.origin,completed.size());
    for (const auto &group:window.windowGroups) {
      std::optional<WindowOrder> order;
      for (RexId rid:group.functions) {
        step(window.origin);
        const auto ref=refOf(rid);
        if (ref.query!=project.query) continue;
        const auto slot=bindings.terms.find(ref.expression);
        if (slot==bindings.terms.end() || slot->second<width || slot->second-width>=terms.size()) continue;
        const auto term=slot->second-width;
        if (completed[term]) continue;
        terms[term].sumZero=std::any_of(window.nonNullWindowSums.begin(),window.nonNullWindowSums.end(),
            [&](RexId proof){return rexSameRef(plan,proof,rid);});
        if (!order) order=orderWindow(terms[term],rows);
        windowRows(terms[term],*order,rows,slot->second);
        completed[term]=true;
      }
    }
    for (std::size_t i=0;i<terms.size();++i)
      if (!completed[i]) windowRows(terms[i],orderWindow(terms[i],rows),rows,width+i);
    return projection(project, data.schema, std::move(rows), &bindings);
  }
  struct Pagination {
    std::optional<std::uint64_t> limit;
    std::uint64_t offset = 0;
  };

  Pagination pagination(const RelNode &n) {
    const auto &query=modelQuery(plan,n.query);
    const auto binding=[&](ExprId id) -> std::optional<std::uint64_t> {
      if (sqlite || !parameters || !id)
        fail(n.origin,"local pagination requires nonnegative integer literals or prepared parameters");
      const auto &expression=exprAt({query.id,id});
      const auto *value=parameterBinding(expression);
      if (!value) fail(expression.origin,"local pagination requires a direct prepared parameter");
      if (isNull(*value)) return {};
      const auto *number=std::get_if<std::int64_t>(value);
      if (!number || *number<0)
        fail(expression.origin,"local pagination requires a nonnegative bound integer",DiagnosticCode::InvalidQueryShape);
      return static_cast<std::uint64_t>(*number);
    };
    Pagination page;
    page.offset=n.rowOffset ? static_cast<std::uint64_t>(*n.rowOffset) : binding(query.offset).value_or(0);
    if (n.rowLimit) page.limit=static_cast<std::uint64_t>(*n.rowLimit);
    else if (!n.rexKeys.empty()) page.limit=binding(query.limit);
    return page;
  }

  Rows limit(const RelNode &n, const RelNode &input, Rows rows, const Pagination &page) {
    const auto skip=static_cast<std::size_t>(std::min<std::uint64_t>(page.offset,rows.size()));
    rows.erase(rows.begin(),rows.begin()+skip);
    if (!page.limit || *page.limit>=rows.size()) return rows;
    auto end=static_cast<std::size_t>(*page.limit);
    if (n.withTies && end > 0) {
      if (input.kind != RelKind::Sort || input.inputs.size() != 1 || input.rexKeys.empty())
        fail(n.origin, "local WITH TIES needs an ordered input", DiagnosticCode::InvalidQueryShape);
      const auto &schema = plan.nodes.at(input.inputs.front());
      const auto keys = compileRexList(input.rexKeys, &schema, true, input.origin);
      charge(n.origin, keys.size() * sizeof(LocalValue));
      LocalRow last;
      last.reserve(keys.size());
      for (const auto &key : keys) last.push_back(eval(key, rows[end - 1]));
      auto peer = [&](const LocalRow &row) {
        for (std::size_t i = 0; i < keys.size(); ++i)
          if (last[i] != eval(keys[i], row)) return false;
        return true;
      };
      while (end < rows.size() && peer(rows[end])) ++end;
    }
    rows.resize(end);
    return rows;
  }
  void checkScalarDependencies(const RelNode &n, std::size_t primary) {
    if (n.inputs.size() < primary)
      fail(n.origin, "local operator is missing a relational input", DiagnosticCode::InvalidQueryShape);
    for (std::size_t i = primary; i < n.inputs.size(); ++i) {
      step(n.origin);
      const auto &dependency = plan.nodes.at(n.inputs[i]);
      if (dependency.kind != RelKind::Subquery || !dependency.scalar)
        fail(dependency.origin, "local operator has an unsupported dependent input");
    }
  }
  void collectScanColumns() {
    for (const auto &node : plan.nodes) {
      step(node.origin);
      if (node.kind != RelKind::Scan || !node.table) continue;
      charge(node.origin, node.outputs.size() + 96);
      const auto &bound=modelQuery(plan,node.query).tables.at(*node.table);
      scanColumns.try_emplace({node.query,*node.table},node.outputs.size(),
                              bool(bound.pivot || bound.unpivot));
    }
    const auto mark = [&](const ColumnBinding &column, SourceRange at) {
      const auto found = scanColumns.find({column.scope,column.table});
      if (found == scanColumns.end()) return;
      const auto &binding=modelQuery(plan,column.scope).tables.at(column.table);
      // Transform outputs have their own ordinal space. The scan carries
      // the full source shape for grouping, matching and NULL tests.
      if (binding.pivot || binding.unpivot) return;
      if (column.column >= found->second.size())
        fail(at, "invalid federated scan column binding", DiagnosticCode::InvalidQueryShape);
      found->second[column.column] = true;
    };
    for (const auto &query : plan.program.queries) {
      for (const auto &e : query.expressions) {
        step(e.origin);
        if (e.binding) mark(*e.binding, e.origin);
        for (const auto &column : e.extraOrEmpty().coalescedBindings) {
          step(e.origin);
          mark(column, e.origin);
        }
      }
      const bool star = query.tableQuery != TableQuerySyntax::None ||
          std::any_of(query.projections.begin(), query.projections.end(), [&](const auto &slot) {
            return exprAt({query.id,slot.expression}).kind == ModelExprKind::Star;
          });
      if (!star) continue;
      for (auto input = scanColumns.lower_bound({query.id,0});
           input != scanColumns.end() && input->first.first == query.id; ++input)
        std::fill(input->second.begin(), input->second.end(), true);
    }
  }
  std::optional<std::size_t> scanColumn(ModelRef ref,const RelNode &scan) {
    if (sqlite || scan.kind!=RelKind::Scan || !scan.table || scan.query!=ref.query) return {};
    const auto &q=modelQuery(plan,scan.query);
    if (!q.catalogChecked || *scan.table>=q.tables.size()) return {};
    const auto &binding=q.tables[*scan.table];
    if (binding.pivot || binding.unpivot || !binding.definition) return {};
    const auto &table=*binding.definition;
    const auto &e=exprAt(ref);
    if (!table.complete || table.kind!=ObjectKind::Table || e.kind!=ModelExprKind::Name ||
        !e.binding || e.localSymbol || e.outputColumn || !e.extraOrEmpty().coalescedBindings.empty() ||
        e.binding->scope!=scan.query || e.binding->table!=*scan.table ||
        e.binding->column>=table.columns.size()) return {};
    return e.binding->column;
  }
  std::optional<std::size_t> scanExactColumn(ModelRef ref,const RelNode &scan,bool allowNumeric=true) {
    const auto ordinal=scanColumn(ref,scan);
    if (!ordinal) return {};
    const auto &table=*modelQuery(plan,scan.query).tables[*scan.table].definition;
    const auto &type=table.columns[*ordinal].sqlType;
    return type && (signedIntegerBits(*type) || (allowNumeric && numericType(*type))) ? ordinal : std::nullopt;
  }
  std::optional<RelationKeySet> scanMembershipKeys(ModelRef ref,const RelNode &scan) {
    const auto &predicate=exprAt(ref);
    const bool list=predicate.kind==ModelExprKind::In && predicate.value=="IN" &&
                    predicate.operands.size()>1 && predicate.operands.size()<=257;
    const bool quantified=predicate.kind==ModelExprKind::Quantified && predicate.operands.size()==2 &&
                          (predicate.value=="= ANY" || predicate.value=="= SOME");
    if (predicate.query || (!list && !quantified)) return {};
    const auto ordinal=scanExactColumn({ref.query,predicate.operands.front()},scan,false);
    if (!ordinal) return {};
    const auto &type=modelQuery(plan,scan.query).tables[*scan.table].definition->columns[*ordinal].sqlType;
    const auto width=*signedIntegerBits(*type);
    RelationKeySet keys;
    keys.columns.push_back({*ordinal,width});
    const auto add=[&](std::int64_t value) {
      if (!fitsSignedInteger(value,width) ||
          std::any_of(keys.keys.begin(),keys.keys.end(),[&](const auto &key) {return key[0]==value;}))
        return true;
      if (keys.keys.size()==RelationKeySet::maxKeys) return false;
      keys.keys.push_back({value});
      return true;
    };
    if (list) {
      for (std::size_t i=1;i<predicate.operands.size();++i) {
        step(predicate.origin);
        const ModelRef item{ref.query,predicate.operands[i]};
        const auto &expression=exprAt(item);
        if (expression.kind==ModelExprKind::Null) continue;
        if (!signedIntegerBits(plan.program.types.get(expression.sqlType))) return {};
        auto value=exactIntLiteral(item);
        if (const auto *bound=parameterBinding(expression)) {
          if (isNull(*bound)) continue;
          const auto *integer=std::get_if<std::int64_t>(bound);
          if (!integer) return {};
          value=*integer;
        }
        if (!value || !add(*value)) return {};
      }
    } else {
      const ModelRef source{ref.query,predicate.operands.back()};
      const auto &array=exprAt(source);
      const auto &body=array.kind==ModelExprKind::Cast && array.operands.size()==1?
          exprAt({ref.query,array.operands.front()}):array;
      // Bracket arrays and typed NULL do not depend on PostgreSQL's
      // session-specific parsing of textual array values.
      if (body.kind!=ModelExprKind::ArrayConstructor && body.kind!=ModelExprKind::Null) return {};
      const auto sourceRid=arrayRexId(source,predicate.origin);
      if (!sourceRid) return {};
      const auto literal=postgresIntegerArrayLiteral(plan,sourceRid,256,[&](auto work) {step(predicate.origin,work);});
      if (literal.status!=IntegerArrayStatus::Ready) return {};
      for (const auto &value:literal.elements)
        if (value && !add(*value)) return {};
    }
    charge(predicate.origin,sizeof(RelationKeySet)+keys.keys.size()*sizeof(RelationKeySet::Key));
    return keys;
  }
  std::optional<std::int64_t> scanIntegerLiteral(ModelRef ref) {
    const auto &value=exprAt(ref);
    if (!signedIntegerBits(plan.program.types.get(value.sqlType))) return {};
    if (value.kind==ModelExprKind::Number) return exactIntegerText(value.value);
    if (value.kind==ModelExprKind::Unary && value.operands.size()==1 &&
        (value.value=="+" || value.value=="-")) {
      const auto &literal=exprAt({ref.query,value.operands.front()});
      if (literal.kind==ModelExprKind::Number && literal.value.size()<=19)
        return exactIntegerText(value.value=="-" ? "-"+literal.value : literal.value);
    }
    return {};
  }
  std::optional<LocalNumeric> scanNumericLiteral(ModelRef ref) {
    const auto &value=exprAt(ref);
    if (!numericType(plan.program.types.get(value.sqlType))) return {};
    if (value.kind==ModelExprKind::Number && value.value.size()<=128)
      return LocalNumeric::parse(value.value);
    if (value.kind==ModelExprKind::Unary && value.operands.size()==1 && (value.value=="+" || value.value=="-")) {
      const auto &literal=exprAt({ref.query,value.operands.front()});
      if (literal.kind==ModelExprKind::Number && literal.value.size()<=128)
        return LocalNumeric::parse(value.value=="-"?"-"+literal.value:literal.value);
    }
    return {};
  }
  std::optional<RelationPredicate> scanPredicate(ModelRef ref, const RelNode &scan) {
    const auto column=[&](ExprId id) { return scanExactColumn({ref.query,id},scan); };
    const auto &e=exprAt(ref);
    if (e.kind==ModelExprKind::IsNull && e.operands.size()==1 &&
        (e.value=="IS NULL" || e.value=="IS NOT NULL")) {
      const auto index=scanColumn({ref.query,e.operands.front()},scan);
      if (!index) return {};
      return RelationPredicate{*index,e.value=="IS NULL"?RelationPredicateKind::IsNull:RelationPredicateKind::IsNotNull};
    }
    if (e.kind!=ModelExprKind::Binary || e.operands.size()!=2) return {};
    auto index=column(e.operands.front());
    const bool reversed=!index;
    if (reversed) index=column(e.operands[1]);
    if (!index) return {};
    const ModelRef constant{ref.query,e.operands[reversed?0:1]};
    const auto &value=exprAt(constant);
    const auto &type=plan.program.types.get(value.sqlType);
    const auto &table=*modelQuery(plan,scan.query).tables[*scan.table].definition;
    const bool numericColumn=numericType(*table.columns[*index].sqlType);
    const auto *bound=parameterBinding(value);
    if (!bound && (signedIntegerBits(type) || (numericColumn && numericType(type))))
      bound=capturedColumn(constant);
    const auto *integer=bound?std::get_if<std::int64_t>(bound):nullptr;
    const auto number=integer?std::optional<std::int64_t>(*integer):scanIntegerLiteral(constant);
    const bool null=value.kind==ModelExprKind::Null || (bound && isNull(*bound));
    std::optional<LocalNumeric> numeric;
    if (numericColumn && !number && !null) {
      if (const auto *decimal=bound?std::get_if<LocalNumeric>(bound):nullptr) numeric=*decimal;
      else numeric=scanNumericLiteral(constant);
    }
    if (!number && !null && !numeric) return {};
    if (numeric) charge(e.origin,LocalNumeric::storageBytes);
    const auto &op = e.value;
    RelationPredicateKind kind;
    if (op == "=") kind = RelationPredicateKind::Equal;
    else if (op == "<>" || op == "!=") kind = RelationPredicateKind::NotEqual;
    else if (op == "<") kind = reversed ? RelationPredicateKind::Greater : RelationPredicateKind::Less;
    else if (op == "<=") kind = reversed ? RelationPredicateKind::GreaterEqual : RelationPredicateKind::LessEqual;
    else if (op == ">") kind = reversed ? RelationPredicateKind::Less : RelationPredicateKind::Greater;
    else if (op == ">=") kind = reversed ? RelationPredicateKind::LessEqual : RelationPredicateKind::GreaterEqual;
    else return {};
    return RelationPredicate{*index,kind,number.value_or(0),null,std::move(numeric)};
  }
  std::optional<RelationKeySet> scanDisjunctionKeys(ModelRef root,const RelNode &scan) {
    const auto &expression=exprAt(root);
    if (expression.kind!=ModelExprKind::Binary || expression.value!="OR") return {};
    std::optional<RelationKeySet> combined;
    std::vector<ModelRef> pending{root};
    charge(expression.origin,sizeof(ModelRef));
    std::size_t visited=0;
    while (!pending.empty()) {
      if (++visited>2*RelationKeySet::maxKeys-1) return {};
      const auto ref=pending.back();
      pending.pop_back();
      const auto &arm=exprAt(ref);
      step(arm.origin);
      if (arm.kind==ModelExprKind::Binary && arm.value=="OR" && arm.operands.size()==2) {
        charge(arm.origin,2*sizeof(ModelRef));
        pending.push_back({ref.query,arm.operands.back()});
        pending.push_back({ref.query,arm.operands.front()});
        continue;
      }
      auto keys=scanMembershipKeys(ref,scan);
      if (!keys) {
        const auto equal=scanPredicate(ref,scan);
        if (!equal || equal->kind!=RelationPredicateKind::Equal || equal->numericConstant) return {};
        const auto &table=*modelQuery(plan,scan.query).tables[*scan.table].definition;
        const auto &type=table.columns.at(equal->column).sqlType;
        const auto width=type?signedIntegerBits(*type):std::nullopt;
        if (!width) return {};
        keys.emplace();
        keys->columns.push_back({equal->column,*width});
        if (!equal->constantIsNull && fitsSignedInteger(equal->constant,*width))
          keys->keys.push_back({equal->constant});
        charge(arm.origin,sizeof(RelationKeySet)+sizeof(RelationKeySet::Column)+
                          keys->keys.size()*sizeof(RelationKeySet::Key));
      }
      if (!combined) {
        combined=std::move(keys);
        continue;
      }
      if (combined->columns.front().ordinal!=keys->columns.front().ordinal) return {};
      for (const auto &key:keys->keys) {
        step(arm.origin,combined->keys.size()+1);
        if (std::find(combined->keys.begin(),combined->keys.end(),key)!=combined->keys.end()) continue;
        if (combined->keys.size()==RelationKeySet::maxKeys) return {};
        charge(arm.origin,sizeof(RelationKeySet::Key));
        combined->keys.push_back(key);
      }
    }
    return combined;
  }
  struct ScanRestrictions {
    std::vector<RelationPredicate> predicates;
    std::optional<RelationKeySet> keys;
    bool coversAllPredicates = true;
  };
  std::optional<ScanRestrictions> scanRestrictions(const RelNode &filter, const RelNode &scan,
                                                   bool allowMembership = true) {
    if (filter.query != scan.query || filter.inputs.size() != 1 || filter.rexPredicates.size() > 64) return {};
    ScanRestrictions out;
    std::map<std::size_t, RelationKeySet> byColumn;
    charge(filter.origin, filter.rexPredicates.size() * sizeof(RelationPredicate));
    for (RexId rid : filter.rexPredicates) {
      step(filter.origin);
      const auto ref = refOf(rid);
      if (!ref.query || !ref.expression) return {};
      if (auto predicate = scanPredicate(ref, scan)) {
        out.predicates.push_back(std::move(*predicate));
        continue;
      }
      auto keys = allowMembership ? scanMembershipKeys(ref, scan) : std::nullopt;
      if (!keys && allowMembership) keys=scanDisjunctionKeys(ref,scan);
      // Only prefilter when every conjunct has a non-throwing supported form.
      if (!keys) return {};
      const auto ordinal = keys->columns.front().ordinal;
      auto [entry, inserted] = byColumn.try_emplace(ordinal, std::move(*keys));
      if (inserted) {
        charge(filter.origin, sizeof(decltype(byColumn)::value_type));
        continue;
      }
      auto &intersection = entry->second.keys;
      intersection.erase(std::remove_if(intersection.begin(), intersection.end(), [&](const auto &key) {
        step(filter.origin, keys->keys.size() + 1);
        return std::find(keys->keys.begin(), keys->keys.end(), key) == keys->keys.end();
      }), intersection.end());
    }
    if (!byColumn.empty()) {
      out.coversAllPredicates = byColumn.size() == 1;
      // One independent key set is enough for a scan hint. Every original
      // conjunct is still evaluated by Filter or Calc after the source read.
      const auto smallest = std::min_element(byColumn.begin(), byColumn.end(), [](const auto &left, const auto &right) {
        return left.second.keys.size() < right.second.keys.size();
      });
      out.keys = std::move(smallest->second);
    }
    return out;
  }
  using JoinPredicates = std::array<std::vector<RelationPredicate>, 2>;
  JoinPredicates joinScanPredicates(const RelNode &n, const RelNode *where) {
    if (!relations || sqlite || n.inputs.size() != 2 || n.fixedOrder || n.distinct || n.correlated ||
        n.rexPredicates.size() > 64 || (n.join != JoinKind::Inner && n.join != JoinKind::Left &&
                                     n.join != JoinKind::Right && n.join != JoinKind::Cross)) return {};
    const auto &left = plan.nodes.at(n.inputs[0]);
    const auto &right = plan.nodes.at(n.inputs[1]);
    if (left.kind != RelKind::Scan || right.kind != RelKind::Scan || !left.table || !right.table ||
        left.table == right.table || left.query != n.query || right.query != n.query) return {};
    const auto &query = modelQuery(plan, n.query);
    if (!query.catalogChecked) return {};
    const auto int32Column = [&](const ColumnBinding &binding) {
      if (binding.table >= query.tables.size()) return false;
      const auto &table = query.tables[binding.table].definition;
      if (!table || binding.column >= table->columns.size()) return false;
      const auto &type = table->columns[binding.column].sqlType;
      return type && signedIntegerBits(*type) == 32;
    };
    const auto side = [&](ModelRef ref) -> std::optional<std::pair<std::size_t, RelationPredicate>> {
      if (!ref.query || !ref.expression) return {};
      if (auto predicate = scanPredicate(ref, left)) return std::make_pair(0u, *predicate);
      if (auto predicate = scanPredicate(ref, right)) return std::make_pair(1u, *predicate);
      return {};
    };
    JoinPredicates on;
    using ColumnPair = std::array<std::size_t, 2>;
    std::vector<ColumnPair> equalityKeys;
    charge(n.origin, n.rexPredicates.size() * (sizeof(RelationPredicate) + sizeof(ColumnPair)));
    for (RexId rid : n.rexPredicates) {
      step(n.origin);
      const auto ref = refOf(rid);
      if (const auto predicate = side(ref)) {
        const auto i = predicate->first;
        // Preserved-side conditions affect whether a row matches, not
        // whether the outer join emits the preserved row.
        if ((i == 0 && n.join != JoinKind::Left) || (i == 1 && n.join != JoinKind::Right))
          on[i].push_back(predicate->second);
        continue;
      }
      const auto equal = integerEqualityColumns(plan, rid, IntegerEquality::ExactSigned);
      if (ref.query != n.query || !ref.expression || !equal ||
          !((equal->first.table == *left.table && equal->second.table == *right.table) ||
            (equal->second.table == *left.table && equal->first.table == *right.table))) return {};
      const auto &test = exprAt(ref);
      const auto &a = *exprAt({ref.query, test.operands[0]}).binding;
      const auto &b = *exprAt({ref.query, test.operands[1]}).binding;
      if (int32Column(a) && int32Column(b))
        equalityKeys.push_back(a.table == *left.table ? ColumnPair{a.column, b.column}
                                                      : ColumnPair{b.column, a.column});
    }
    JoinPredicates restriction;
    if (where && where->query == n.query && where->rexPredicates.size() <= 64) {
      charge(where->origin, where->rexPredicates.size() * sizeof(RelationPredicate));
      for (RexId rid : where->rexPredicates) {
        step(where->origin);
        const auto predicate = side(refOf(rid));
        if (!predicate) {
          restriction = {};
          break;
        }
        const auto i = predicate->first;
        // Applying WHERE on the null-extended side may manufacture a row
        // that now satisfies the original filter.
        if ((i == 0 && n.join != JoinKind::Right) || (i == 1 && n.join != JoinKind::Left))
          restriction[i].push_back(predicate->second);
      }
    }
    for (std::size_t i = 0; i < on.size(); ++i)
      on[i].insert(on[i].end(), restriction[i].begin(), restriction[i].end());
    const auto add = [&](std::size_t side, RelationPredicate predicate) {
      if (on[side].size() >= 64) return;
      const auto existing = std::any_of(on[side].begin(), on[side].end(), [&](const auto &p) {
        return p.column == predicate.column && p.kind == predicate.kind &&
               p.constant == predicate.constant && p.constantIsNull == predicate.constantIsNull &&
               p.numericConstant == predicate.numericConstant;
      });
      if (!existing) {
        charge(n.origin, sizeof(RelationPredicate));
        on[side].push_back(predicate);
      }
    };
    const std::array originalSizes{on[0].size(), on[1].size()};
    for (std::size_t from = 0; from < on.size(); ++from) {
      const auto to = 1 - from;
      if ((to == 0 && n.join == JoinKind::Left) || (to == 1 && n.join == JoinKind::Right))
        continue;
      for (const auto &key : equalityKeys) {
        for (std::size_t i = 0; i < originalSizes[from] && on[to].size() < 64; ++i) {
          step(n.origin);
          const auto source = on[from][i];
          if (source.column != key[from] || source.kind == RelationPredicateKind::IsNull ||
              source.numericConstant) continue;
          add(to, {key[to], source.kind, source.constant, source.constantIsNull});
        }
      }
    }
    for (const auto &key : equalityKeys) {
      if (n.join != JoinKind::Left) add(0, {key[0], RelationPredicateKind::IsNotNull});
      if (n.join != JoinKind::Right) add(1, {key[1], RelationPredicateKind::IsNotNull});
    }
    return on;
  }
  std::optional<RelationKeySet> lookupJoinKeys(const RelNode &join, const Rows &leftRows) {
    if (!relations || join.fixedOrder || join.correlated || join.distinct || join.rexPredicates.empty() ||
        join.rexPredicates.size()>RelationKeySet::maxWidth ||
        join.inputs.size() != 2 || (join.join != JoinKind::Inner && join.join != JoinKind::Left) ||
        leftRows.size()>RelationKeySet::maxKeys) return {};
    const auto &left = plan.nodes.at(join.inputs[0]), &right = plan.nodes.at(join.inputs[1]);
    if(left.kind!=RelKind::Scan || right.kind!=RelKind::Scan)return {};
    const auto &query=modelQuery(plan,right.query);
    std::array<std::size_t,RelationKeySet::maxWidth> sourceOrdinals{};
    RelationKeySet result;
    charge(join.origin, join.rexPredicates.size()*sizeof(RelationKeySet::Column)+
                       leftRows.size()*sizeof(RelationKeySet::Key));
    for(RexId rid:join.rexPredicates) {
      step(join.origin);
      const auto ref=refOf(rid);
      if(!ref.query || !ref.expression) return {};
      const auto &predicate=exprAt(ref);
      if(predicate.kind!=ModelExprKind::Binary || predicate.value!="=" || predicate.operands.size()!=2)
        return {};
      const ModelRef a{ref.query,predicate.operands[0]}, b{ref.query,predicate.operands[1]};
      auto source=scanExactColumn(a,left,false);
      auto target=scanExactColumn(b,right,false);
      if(!source || !target) {
        source=scanExactColumn(b,left,false);
        target=scanExactColumn(a,right,false);
      }
      if(!source || !target)return {};
      const auto &type=query.tables.at(*right.table).definition->columns.at(*target).sqlType;
      const auto width=signedIntegerBits(*type);
      sourceOrdinals[result.columns.size()]=*source;
      result.columns.push_back({*target,*width});
    }
    result.keys.reserve(leftRows.size());
    for (const auto &row : leftRows) {
      RelationKeySet::Key key{};
      bool matches=true;
      for(std::size_t i=0;i<result.columns.size();++i) {
        step(join.origin);
        const auto value=std::get_if<std::int64_t>(&row.at(sourceOrdinals[i]));
        const auto bits=result.columns[i].width;
        if(!value) {
          matches=false;
          break;
        }
        if(bits<64) {
          const auto bound=std::int64_t{1}<<(bits-1);
          if(*value< -bound || *value>=bound) {
            matches=false;
            break;
          }
        }
        key[i]=*value;
      }
      if(matches)result.keys.push_back(key);
    }
    std::sort(result.keys.begin(), result.keys.end());
    result.keys.erase(std::unique(result.keys.begin(), result.keys.end()), result.keys.end());
    return result;
  }
  struct PageAtScan {
    RelId scan;
    RelationPage page;
  };
  std::optional<PageAtScan> orderedPage(const RelNode &limit,const Pagination &counts) {
    if (!relations || sqlite || limit.withTies || limit.inputs.size() != 1 ||
        !counts.limit || counts.offset>limits.maxRows || *counts.limit>limits.maxRows-counts.offset)
      return {};
    const auto &sort = plan.nodes.at(limit.inputs.front());
    if (sort.kind != RelKind::Sort || sort.query != limit.query || sort.inputs.size() != 1 ||
        sort.rexKeys.empty() || sort.rexKeys.size() != sort.descending.size() ||
        sort.rexKeys.size() != sort.nullOrdering.size())
      return {};
    const auto &project = plan.nodes.at(sort.inputs.front());
    if (project.kind != RelKind::Project || project.query != sort.query || project.inputs.size() != 1 ||
        project.rexKeys.empty() || project.rexKeys.size() != project.outputs.size())
      return {};
    auto source = project.inputs.front();
    const auto &below = plan.nodes.at(source);
    if (below.kind == RelKind::Filter) {
      if (below.inputs.size() != 1) return {};
      source = below.inputs.front();
    }
    const auto &scan = plan.nodes.at(source);
    const auto &q = modelQuery(plan, project.query);
    if (scan.kind != RelKind::Scan || scan.query != q.id || !scan.table || *scan.table >= q.tables.size())
      return {};
    const auto &bound = q.tables.at(*scan.table);
    if (!q.catalogChecked || !bound.definition || !bound.definition->complete ||
        bound.definition->kind != ObjectKind::Table || !relations->supportsOrderedReads(*bound.definition))
      return {};
    if (below.kind == RelKind::Filter) {
      const auto filters=scanRestrictions(below,scan,relations->supportsOrderedKeyReads(*bound.definition));
      if (!filters || !filters->coversAllPredicates ||
          !relations->supportsOrderedFilters(*bound.definition,filters->predicates)) return {};
    }

    charge(limit.origin, project.rexKeys.size() * (sizeof(std::size_t) + sizeof(char)) +
                         sort.rexKeys.size() * sizeof(RelationOrderKey));
    std::vector<std::size_t> ordinals;
    for (RexId rid : project.rexKeys) {
      const auto ref = refOf(rid);
      if (!ref.query || !ref.expression) return {};
      const auto &column = exprAt(ref);
      step(column.origin);
      if (!boundScalarColumn(plan, rid) || column.binding->table != *scan.table ||
          !signedIntegerBits(plan.program.types.get(column.sqlType)))
        return {};
      ordinals.push_back(column.binding->column);
    }
    std::vector<char> ordered(ordinals.size());
    PageAtScan out{source, {static_cast<std::size_t>(*counts.limit + counts.offset), {}}};
    for (std::size_t i = 0; i < sort.rexKeys.size(); ++i) {
      const auto rid=sort.rexKeys[i];
      const auto ref=refOf(rid);
      if (!ref.query || !ref.expression) return {};
      const auto &key = exprAt(ref);
      step(key.origin);
      auto projected=key.outputColumn;
      if (!projected && boundScalarColumn(plan,rid) && key.binding->table==*scan.table) {
        const auto column=key.binding->column;
        step(key.origin,ordinals.size());
        const auto found=std::find(ordinals.begin(),ordinals.end(),column);
        if (found!=ordinals.end() && std::find(std::next(found),ordinals.end(),column)==ordinals.end())
          projected=std::size_t(std::distance(ordinals.begin(),found));
      }
      if (!projected || *projected>=ordinals.size()) return {};
      const auto output=*projected;
      ordered[output] = true;
      out.page.order.push_back({ordinals[output], sort.descending[i],
          sort.nullOrdering[i] == "FIRST" || (sort.nullOrdering[i].empty() && sort.descending[i])});
    }
    // If every visible value participates in the order, truncation at a
    // tie cannot select a different visible row from that tie group.
    if (std::find(ordered.begin(), ordered.end(), false) != ordered.end()) return {};
    return out;
  }
  Rows scan(const RelNode &n, const ModelStatement &query, const std::vector<RelationPredicate> &predicates,
            const RelationPage *page, const RelationKeySet *keySet = nullptr) {
    if (!relations)
      fail(n.origin, "table scan requires an explicit local relation provider");
    if (!query.catalogChecked || !n.table || *n.table >= query.tables.size())
      fail(n.origin, "local table scan requires complete bound catalog metadata");
    const auto &bound = query.tables.at(*n.table);
    const auto &definition=sourceDefinition(bound);
    if (!definition || !definition->complete || !definition->arityKnown ||
        definition->database.empty() || definition->name.empty() || n.outputs.empty() ||
        definition->columns.size() != n.outputs.size() || bound.pseudo || bound.query ||
        !bound.columnAliases.empty())
      fail(n.origin, "local table scan requires a verified relation and output shape");
    const auto &table = *definition;
    charge(n.origin, table.columns.size() * sizeof(std::size_t));
    std::vector<std::size_t> columns;
    columns.reserve(table.columns.size());
    const auto &needed = scanColumns.at({n.query,*n.table});
    for (std::size_t i = 0; i < table.columns.size(); ++i) {
      step(n.origin);
      const auto &column = table.columns[i];
      if (n.outputs[i].name != column.name)
        fail(n.origin, "local scan column identities do not match the catalog", DiagnosticCode::InvalidQueryShape);
      if (!needed[i]) continue;
      const auto &type = column.sqlType;
      if (!type || type->arrayDimensions || !type->opaqueName.empty())
        fail(n.origin, "local table scan requires verified scalar column types");
      columns.push_back(i);
      if (type->family == TypeFamily::Boolean || type->family == TypeFamily::Character ||
          type->family == TypeFamily::VarCharacter || type->family == TypeFamily::String ||
          (!sqlite && numericType(*type))) continue;
      if (type->family != TypeFamily::Integer ||
          !(type->unsignedInteger == false || (sqlite && type->sqliteAffinity)) ||
          (type->bits && (*type->bits < 2 || *type->bits > 64)))
        fail(n.origin, "local table scan supports signed integer, Boolean, numeric and text columns");
      if (!type->bits && !(sqlite && type->sqliteAffinity))
        fail(n.origin, "local table scan needs a known integer width");
    }
    const auto shouldStop = [end = deadline, cancelled = limits.shouldStop] {
      return Clock::now() >= end || (cancelled && cancelled());
    };
    auto cursor = relations->open({table, bound.inheritance, limits.maxRows,
        limits.maxBytes - bytes, deadline, shouldStop, columns, predicates, page, keySet});
    step(n.origin);
    if (!cursor)
      fail(n.origin, "local relation source was not found");
    Rows rows;
    for (;;) {
      step(n.origin);
      auto row = cursor->next();
      step(n.origin);
      if (!row) break;
      if (page && rows.size() == page->prefixRows)
        fail(n.origin, "ordered relation provider exceeded its requested prefix", DiagnosticCode::InvalidQueryShape);
      if (rows.size() == limits.maxRows)
        fail(n.origin, "local table scan exceeded its row budget", DiagnosticCode::ResourceLimit);
      if (row->size() != columns.size())
        fail(n.origin, "local relation provider returned an unexpected row width", DiagnosticCode::InvalidQueryShape);
      charge(n.origin, sizeof(LocalRow) + table.columns.size() * sizeof(LocalValue));
      for (std::size_t i = 0; i < columns.size(); ++i) {
        step(n.origin);
        auto &value = row->at(i);
        if (isNull(value)) continue;
        const auto &type = *table.columns[columns[i]].sqlType;
        if (type.family == TypeFamily::Boolean) {
          const auto flag = std::get_if<bool>(&value);
          if (!flag)
            fail(n.origin, "local relation provider returned a non-Boolean value", DiagnosticCode::InvalidQueryShape);
          value = boolean(*flag);
        } else if (type.family == TypeFamily::Integer) {
          const auto number = std::get_if<std::int64_t>(&value);
          if (!number)
            fail(n.origin, "local relation provider returned a non-integer value", DiagnosticCode::InvalidQueryShape);
          const auto bits = type.bits.value_or(64);
          if (bits < 64) {
            const auto range = std::int64_t{1} << (bits - 1);
            if (*number < -range || *number >= range)
              fail(n.origin, "local relation provider returned an out-of-range integer",
                   DiagnosticCode::InvalidQueryShape);
          }
        } else if (numericType(type)) {
          const auto numeric=std::get_if<LocalNumeric>(&value);
          if (!numeric || (type.scale && numeric->scale()!=std::size_t(std::max(*type.scale,0))))
            fail(n.origin,"local relation provider returned a numeric value of the wrong type or scale",
                 DiagnosticCode::InvalidQueryShape);
          charge(n.origin,LocalNumeric::storageBytes);
        } else {
          const auto text = std::get_if<LocalText>(&value);
          if (!text)
            fail(n.origin, "local relation provider returned a non-text value", DiagnosticCode::InvalidQueryShape);
          charge(n.origin, sizeof(std::string) + text->utf8().size());
        }
      }
      if (row->size() == table.columns.size()) {
        rows.push_back(std::move(*row));
      } else {
        LocalRow expanded(table.columns.size());
        for (std::size_t i = 0; i < row->size(); ++i)
          expanded[columns[i]] = std::move(row->at(i));
        rows.push_back(std::move(expanded));
      }
    }
    return rows;
  }
  std::optional<Rows> readExtremum(const RelNode &project) {
    if (!relations) return {};
    const auto lookup = matchExtremumLookup(plan, project);
    if (!lookup) return {};
    // A bounded native numeric scan can hide NaN in rows outside its prefix.
    // Local numeric execution must keep validating every scanned value.
    if (!signedIntegerBits(plan.program.types.get(exprAt(lookup->query, lookup->argExpr).sqlType)))
      return {};
    const auto &source = plan.nodes.at(lookup->scan);
    const auto &scope = modelQuery(plan, source.query);
    if (!relations->supportsOrderedReads(*scope.tables[*source.table].definition)) return {};
    const std::vector<RelationPredicate> predicates{{lookup->column, RelationPredicateKind::IsNotNull}};
    if (!relations->supportsOrderedFilters(*scope.tables[*source.table].definition,predicates)) return {};
    const RelationPage page{1, {{lookup->column, lookup->descending, false}}};
    auto input = scan(source, scope, predicates, &page);
    auto value = input.empty() ? LocalValue{} : std::move(input.front().at(lookup->column));
    if (!input.empty() && isNull(value))
      fail(project.origin, "ordered relation provider did not apply the extremum predicate", DiagnosticCode::InvalidQueryShape);
    rowBudget(project.origin, 1, 1);
    return Rows{{std::move(value)}};
  }
  Rows unpivot(const RelNode &node,const ModelStatement &query,std::size_t depth) {
    if (sqlite || !node.table || *node.table>=query.tables.size() || node.inputs.size()!=1)
      fail(node.origin,"invalid local UNPIVOT relation");
    const auto &table=query.tables[*node.table];
    const auto &shape=table.unpivot;
    if (!shape || !table.unpivotInput || !table.definition || !table.definition->complete ||
        shape->measures.empty() || shape->descriptors.empty() || shape->inputs.empty() ||
        shape->inputOrdinals.size()!=shape->inputs.size() ||
        node.outputs.size()!=shape->retainedOrdinals.size()+shape->descriptors.size()+shape->measures.size())
      fail(node.origin,"local UNPIVOT requires a resolved row input");
    const auto firstMeasure=shape->retainedOrdinals.size()+shape->descriptors.size();
    for (std::size_t i=firstMeasure;i<node.outputs.size();++i) {
      const auto &type=table.definition->columns.at(i).sqlType;
      if (!type || !signedIntegerBits(*type))
        fail(node.origin,"local UNPIVOT requires verified signed integer measures");
    }
    charge(node.origin,shape->inputs.size()*(sizeof(LocalRow)+shape->descriptors.size()*sizeof(LocalValue)));
    std::vector<LocalRow> labels;
    for (std::size_t i=0;i<shape->inputs.size();++i) {
      const auto &input=shape->inputs[i];
      if (shape->inputOrdinals[i].size()!=shape->measures.size() || input.columns.size()!=shape->measures.size() ||
          (!input.labels.empty() && input.labels.size()!=shape->descriptors.size()))
        fail(input.origin,"invalid local UNPIVOT branch",DiagnosticCode::InvalidQueryShape);
      LocalRow row;
      if (input.labels.empty()) {
        auto label=unpivotDefaultLabel(input.columns);
        charge(input.origin,sizeof(std::string)+label.size());
        row.assign(shape->descriptors.size(),LocalText(std::move(label)));
      } else {
        for (auto id:input.labels) {
          step(input.origin);
          const auto &value=exprAt({query.id,id});
          if (value.kind==ModelExprKind::String) {
            charge(value.origin,sizeof(std::string)+value.value.size());
            row.emplace_back(LocalText(value.value));
          } else if (value.kind==ModelExprKind::Null) {
            row.emplace_back();
          } else {
            fail(value.origin,"local UNPIVOT requires text or NULL labels");
          }
        }
      }
      labels.push_back(std::move(row));
    }
    auto source=execute(node.inputs.front(),depth+1);
    Rows output;
    const bool include=shape->includeNulls.value_or(false);
    for (const auto &row:source)
      for (std::size_t i=0;i<shape->inputOrdinals.size();++i) {
        const auto &measures=shape->inputOrdinals[i];
        bool anyValue=false;
        for (auto ordinal:measures) {
          step(node.origin);
          const auto &value=row.at(ordinal);
          if (isNull(value)) continue;
          if (!std::holds_alternative<std::int64_t>(value))
            fail(node.origin,"local UNPIVOT received a noninteger measure",DiagnosticCode::InvalidQueryShape);
          anyValue=true;
        }
        if (!include && !anyValue) continue;
        if (output.size()==limits.maxRows)
          fail(node.origin,"local UNPIVOT expansion exceeded the row budget",DiagnosticCode::ResourceLimit);
        rowBudget(node.origin,node.outputs.size(),1);
        LocalRow result;
        result.reserve(node.outputs.size());
        for (auto column:shape->retainedOrdinals) result.push_back(row.at(column));
        result.insert(result.end(),labels[i].begin(),labels[i].end());
        for (auto ordinal:measures) result.push_back(row.at(ordinal));
        output.push_back(std::move(result));
      }
    return output;
  }
  Rows pivot(const RelNode &node,const ModelStatement &query,std::size_t depth) {
    if (sqlite || !node.table || *node.table>=query.tables.size() || node.inputs.size()!=1)
      fail(node.origin,"invalid local PIVOT relation");
    const auto &table=query.tables[*node.table];
    const auto &shape=table.pivot;
    if (!shape || !table.definition || !table.definition->complete ||
        !table.pivotInput || shape->axisOrdinals.empty() || shape->buckets.empty() ||
        node.outputs.size()!=shape->groupingOrdinals.size()+shape->buckets.size())
      fail(node.origin,"local PIVOT needs a resolved input relation");
    const auto &fields=table.pivotInput->columns;
    for (auto axis:shape->axisOrdinals) {
      step(node.origin);
      if (axis>=fields.size() || !fields[axis].sqlType || !signedIntegerBits(*fields[axis].sqlType))
        fail(node.origin,"local PIVOT requires verified signed integer axes");
    }
    auto kind=AggregateKind::Count;
    if (shape->aggregate=="SUM") kind=AggregateKind::Sum;
    else if (shape->aggregate=="AVG") kind=AggregateKind::Average;
    else if (shape->aggregate=="MIN") kind=AggregateKind::Min;
    else if (shape->aggregate=="MAX") kind=AggregateKind::Max;
    else if (shape->aggregate!="COUNT") fail(shape->origin,"unsupported local PIVOT aggregate");
    AggregateTerm term{kind,shape->argumentOrigin,{},{},false,false,{}};
    if (shape->argumentOrdinal) {
      const auto column=*shape->argumentOrdinal;
      if (column>=fields.size())
        fail(shape->argumentOrigin,"invalid local PIVOT aggregate input",DiagnosticCode::InvalidQueryShape);
      if (kind!=AggregateKind::Count) {
        const auto &type=fields[column].sqlType;
        if (!type || (!signedIntegerBits(*type) && !numericType(*type)))
          fail(shape->argumentOrigin,"local PIVOT numeric aggregates require exact input types");
        if (kind==AggregateKind::Sum && (signedIntegerBits(*type)==64 || numericType(*type)))
          term.kind=AggregateKind::SumNumeric;
      }
      instruction(term.argument,{Op::Load,shape->argumentOrigin,{},column});
    } else if (kind!=AggregateKind::Count) {
      fail(shape->argumentOrigin,"local PIVOT aggregate input is missing",DiagnosticCode::InvalidQueryShape);
    }
    using AxisKey=std::vector<std::int64_t>;
    std::map<AxisKey,std::vector<std::size_t>> buckets;
    AxisKey axisKey(shape->axisOrdinals.size());
    charge(node.origin,axisKey.size()*sizeof(std::int64_t));
    const auto lookupKey=[&](auto valueAt) {
      bool nonNull=true;
      for (std::size_t i=0;i<axisKey.size();++i) {
        step(node.origin);
        const auto value=valueAt(i);
        if (value) axisKey[i]=*value;
        else nonNull=false;
      }
      return nonNull;
    };
    for (std::size_t i=0;i<shape->buckets.size();++i) {
      const auto &bucket=shape->buckets[i];
      if (bucket.values.size()!=axisKey.size())
        fail(bucket.origin,"invalid local PIVOT bucket width",DiagnosticCode::InvalidQueryShape);
      if (!lookupKey([&](std::size_t j)->std::optional<std::int64_t> {
            const ModelRef ref{query.id,bucket.values[j]};
            if (exprAt(ref).kind==ModelExprKind::Null) return {};
            const auto value=exactIntLiteral(ref);
            if (!value) fail(bucket.origin,"local PIVOT bucket requires an exact signed integer or NULL");
            return value;
          })) continue;
      auto [found,inserted]=buckets.try_emplace(axisKey);
      charge(bucket.origin,sizeof(std::size_t)+(inserted?sizeof(*found)+4*sizeof(void *)+
            axisKey.size()*sizeof(std::int64_t):0));
      found->second.push_back(i);
    }
    const auto source=execute(node.inputs.front(),depth+1);
    const auto width=shape->buckets.size();
    const auto &ordinals=shape->groupingOrdinals;
    std::map<LocalRow,std::vector<Accumulator>> groups;
    const auto groupValues=[&](const LocalRow &key)->std::vector<Accumulator>& {
      const auto search=groups.lower_bound(key);
      if (search!=groups.end() && !(key<search->first)) return search->second;
      if (groups.size()>=limits.maxRows)
        fail(node.origin,"local PIVOT groups exceed the row budget",DiagnosticCode::ResourceLimit);
      charge(node.origin,sizeof(LocalRow)+key.size()*sizeof(LocalValue)+width*sizeof(Accumulator)+4*sizeof(void *));
      return groups.try_emplace(search,key,width)->second;
    };
    if (ordinals.empty()) groupValues({});
    charge(node.origin,ordinals.size()*sizeof(LocalValue));
    LocalRow key(ordinals.size());
    for (const auto &row:source) {
      step(node.origin,ordinals.size()+1);
      for (std::size_t i=0;i<ordinals.size();++i) {
        key[i]=row.at(ordinals[i]);
        requireNonText(key[i],node.origin);
      }
      auto &values=groupValues(key);
      if (!lookupKey([&](std::size_t i)->std::optional<std::int64_t> {
            const auto &axisValue=row.at(shape->axisOrdinals[i]);
            if (isNull(axisValue)) return {};
            const auto number=std::get_if<std::int64_t>(&axisValue);
            if (!number)
              fail(node.origin,"local PIVOT received a noninteger axis",DiagnosticCode::InvalidQueryShape);
            return *number;
          })) continue;
      const auto found=buckets.find(axisKey);
      if (found==buckets.end()) continue;
      for (auto bucket:found->second) accumulate(term,values[bucket],row);
    }
    rowBudget(node.origin,node.outputs.size(),groups.size());
    Rows result;
    result.reserve(groups.size());
    for (const auto &[key,values]:groups) {
      step(node.origin,ordinals.size()+width+1);
      result.push_back(key);
      auto &row=result.back();
      row.reserve(node.outputs.size());
      for (const auto &value:values) row.push_back(finishAggregate(term,value));
    }
    return result;
  }
  Rows execute(RelId id, std::size_t depth = 0, const std::vector<RelationPredicate> &predicates = {},
               const PageAtScan *page = nullptr, const RelNode *whereAboveJoin = nullptr,
               const RelationKeySet *keySet = nullptr) {
    const auto &n = plan.nodes.at(id);
    step(n.origin);
    if (depth >= limits.maxDepth)
      fail(n.origin, "local relational nesting limit exceeded", DiagnosticCode::ResourceLimit);
    struct Restore { std::size_t &current, previous; ~Restore() { current = previous; } }
        restore{relationalDepth, relationalDepth};
    relationalDepth = depth;
    const auto &q = modelQuery(plan, n.query);
    if (q.kind != StatementKind::Select)
      fail(q.origin, "local interpretation requires a SELECT or VALUES query");
    if (n.kind == RelKind::Values) return values(n);
    if (n.kind == RelKind::Unnest) return unnest(n,depth);
    if (n.kind == RelKind::Unpivot) return unpivot(n,q,depth);
    if (n.kind == RelKind::Pivot) return pivot(n,q,depth);
    if (n.kind == RelKind::Series) return integerSeries(n,depth);
    if (n.kind == RelKind::Sample) {
      if (!n.sampling || n.inputs.size()!=1 ||
          (n.sampling->milliPercent!=0 && n.sampling->milliPercent!=TableSampling::full))
        fail(n.origin,"nontrivial TABLESAMPLE requires the native PostgreSQL scan");
      if (n.sampling->milliPercent==0)
        fail(n.origin,"local sampling requires provider authorization even for an empty result");
      return execute(n.inputs.front(),depth+1);
    }
    if (n.kind == RelKind::Scan)
      return scan(n, q, predicates, page && page->scan == id ? &page->page : nullptr, keySet);
    if (n.kind == RelKind::RepeatUnion) return repeatUnion(n, depth);
    if (n.kind == RelKind::WorkingTableScan) return workingRows(n);
    if (n.kind == RelKind::Correlate) return correlate(n,depth);
    if (n.kind==RelKind::SemiJoin || n.kind==RelKind::AntiJoin || n.kind==RelKind::MarkJoin) return membership(n,depth);
    if (n.kind == RelKind::SetOperation) {
      if (n.inputs.size() < 2 || n.inputs.size() > 64)
        fail(n.origin, "invalid local set input arity", DiagnosticCode::InvalidQueryShape);
      if (n.setKind == SetKind::Union) return unionRows(n, depth);
      auto rows=execute(n.inputs.front(),depth+1);
      for (std::size_t i=1; i<n.inputs.size(); ++i)
        rows=set(n,std::move(rows),execute(n.inputs[i],depth+1));
      return rows;
    }
    if (n.kind == RelKind::Join) {
      checkScalarDependencies(n, 2);
      const auto push = joinScanPredicates(n, whereAboveJoin);
      auto left = execute(n.inputs.at(0), depth + 1, push[0]);
      const auto keys = lookupJoinKeys(n, left);
      auto right = execute(n.inputs.at(1), depth + 1, push[1], nullptr, nullptr, keys ? &*keys : nullptr);
      return join(n, plan.nodes.at(n.inputs[0]), plan.nodes.at(n.inputs[1]), left, right);
    }
    switch (n.kind) {
    case RelKind::Filter: case RelKind::Project: case RelKind::Calc: case RelKind::Sort:
    case RelKind::Limit: case RelKind::Rename: case RelKind::Coerce:
      break;
    case RelKind::Aggregate:
      if (!n.distinct || !q.distinct) fail(n.origin, "local interpretation currently supports DISTINCT without aggregates");
      break;
    case RelKind::Subquery:
      if (!n.table || n.scalar || (n.correlated && capturedRows.empty()))
        fail(n.origin, "local subquery execution requires a derived input in its declared scope");
      break;
    default:
      fail(n.origin, "relational operator requires unsupported runtime semantics or a database");
    }
    checkScalarDependencies(n, 1);
    const auto &input = plan.nodes.at(n.inputs.front());
    if (n.kind == RelKind::Project) {
      if (auto extremum = readExtremum(n)) return std::move(*extremum);
      if (input.kind == RelKind::Window)
        return windowProjection(n, input, depth + 1);
      const auto [group, having] = groupedInput(input);
      if (group) {
        auto data = aggregateRows(n, *group, having, depth + 1 + bool(having));
        return projection(n, data.schema, std::move(data.rows), &data.bindings);
      }
    }
    if (n.kind == RelKind::Subquery && n.materialized) {
      if (input.outputs.size() != n.outputs.size())
        fail(n.origin, "materialized CTE column shape is incomplete");
      std::optional<SubqueryRows> uncached;
      const auto &retained = subqueryRows(n.inputs.front(), n.origin, uncached).rows;
      rowBudget(n.origin, n.outputs.size(), retained.size());
      return retained;
    }
    const bool filterScan=relations && (n.kind==RelKind::Filter || n.kind==RelKind::Calc) && input.kind==RelKind::Scan;
    const auto restrictions = filterScan ? scanRestrictions(n, input).value_or(ScanRestrictions{}) : ScanRestrictions{};
    const auto counts = n.kind==RelKind::Limit ? pagination(n) : Pagination{};
    const auto candidate = page || n.kind!=RelKind::Limit ? std::nullopt : orderedPage(n,counts);
    const auto *where = n.kind == RelKind::Filter && n.inputs.size() == 1 && input.kind == RelKind::Join ? &n : nullptr;
    auto rows=execute(n.inputs.front(),depth+1,restrictions.predicates,candidate?&*candidate:page,where,
                      restrictions.keys?&*restrictions.keys:nullptr);
    switch (n.kind) {
    case RelKind::Calc: return scalarCalc(n,input,std::move(rows));
    case RelKind::Project: return projection(n, input, std::move(rows));
    case RelKind::Filter: return filter(n, input, std::move(rows));
    case RelKind::Sort: return sort(n, input, std::move(rows));
    case RelKind::Limit: return limit(n, input, std::move(rows), counts);
    case RelKind::Aggregate: return deduplicate(n, std::move(rows));
    case RelKind::Rename: case RelKind::Coerce: case RelKind::Subquery:
      if (input.outputs.size() != n.outputs.size())
        fail(n.origin, "derived relation column shape is incomplete");
      return rows;
    default:
      fail(n.origin, "invalid local relational operator", DiagnosticCode::InvalidQueryShape);
    }
  }

public:
  Interpreter(const LogicalPlan &plan, const InterpreterLimits &limits, Clock::time_point deadline,
              RelationProvider *relations = nullptr, const LocalRow *parameters = nullptr,
              LogicalPlan *mutablePlan = nullptr)
      : plan(plan), mutablePlan(mutablePlan), limits(limits), deadline(deadline),
        sqlite(optimizerDialectPolicy(plan.program.sourceProfile()).isExactSqlite),
        relations(relations), parameters(parameters) {}

  int constantTruth(RexId ref) {
    Scalar scalar;
    if (!tryCompileRex(ref, nullptr, nullptr, plan.rex.get(ref).origin, scalar)) {
      const auto mref = refOf(ref);
      if (!mref.query || !mref.expression)
        fail(plan.rex.get(ref).origin, "non-constant Rex predicate");
      compileScalar(scalar, mref, nullptr, false);
    }
    const auto value = truth(eval(scalar, {}), scalar.back().origin);
    return value == Truth::Null ? -1 : value == Truth::True ? 1 : 0;
  }
  std::vector<std::size_t> literalFilter(const RelNode &filter, const RelNode &input,
                                         const RelNode &literal) {
    const auto predicates = compilePredicates(filter, input);
    const auto rows = values(literal);
    std::vector<std::size_t> kept;
    rowBudget(filter.origin, 1, rows.size());
    kept.reserve(rows.size());
    for (std::size_t i = 0; i < rows.size(); ++i) {
      step(filter.origin);
      if (matches(predicates, rows[i])) kept.push_back(i);
    }
    return kept;
  }

  LocalExchangeResult exchangePlan(const LocalExchangeSpec &spec) {
    const auto &root=plan.nodes.at(plan.root);
    const auto &query=modelQuery(plan,root.query);
    if (spec.partitions==0 || spec.partitions>128 || spec.keys.empty() || spec.keys.size()>32 ||
        query.setOperation || !query.groupingSets.empty() || query.projections.size()!=root.outputs.size())
      fail(root.origin,"local hash exchange needs 1–128 partitions and explicit output positions",
           DiagnosticCode::InvalidQueryShape);
    const auto literal=[&](const ModelExpression &expression) {
      if (expression.kind==ModelExprKind::Number) return exactIntegerText(expression.value).has_value();
      if (expression.kind!=ModelExprKind::Cast || expression.operands.size()!=1) return false;
      const auto &operand=exprAt({query.id,expression.operands.front()});
      return operand.kind==ModelExprKind::Null || (operand.kind==ModelExprKind::Number &&
          exactIntegerText(operand.value).has_value());
    };
    std::set<std::size_t> positions;
    LocalExchangeResult result;
    for (auto position:spec.keys) {
      step(root.origin);
      if (position>=query.projections.size() || !positions.insert(position).second)
        fail(root.origin,"local exchange keys must be distinct valid output ordinals",
             DiagnosticCode::InvalidQueryShape);
      const ModelRef projected{query.id,query.projections[position].expression};
      const auto &value=exprAt(projected);
      if (!signedIntegerBits(plan.program.types.get(value.sqlType)))
        fail(value.origin,"local hash exchange requires verified signed integer keys");
      bool constant=literal(value);
      if (const auto column=boundScalarCol(projected);column && query.where) {
        std::vector<ExprId> pending{query.where};
        while (!pending.empty() && !constant) {
          step(value.origin);
          const auto &predicate=exprAt({query.id,pending.back()});
          pending.pop_back();
          if (predicate.kind==ModelExprKind::Binary && predicate.value=="AND" && predicate.operands.size()==2) {
            pending.insert(pending.end(),predicate.operands.begin(),predicate.operands.end());
            continue;
          }
          const auto sameBinding=[&](ExprId candidate) {
            const auto field=boundScalarCol({query.id,candidate});
            return field && field->query==column->query && field->table==column->table &&
                field->name==column->name;
          };
          if (predicate.kind==ModelExprKind::IsNull && predicate.value=="IS NULL" && predicate.operands.size()==1)
            constant=sameBinding(predicate.operands.front());
          if (predicate.kind==ModelExprKind::Binary && predicate.value=="=" && predicate.operands.size()==2) {
            for (std::size_t i=0;i<2;++i) {
              const ModelRef bound{query.id,predicate.operands[i]};
              const ModelRef other{query.id,predicate.operands[1-i]};
              constant|=sameBinding(bound.expression) && sameIntType(bound,other) &&
                  literal(exprAt(other));
            }
          }
        }
      }
      if (constant) result.removedConstantKeys.push_back(position);
      else result.keys.push_back(position);
    }
    const auto partitions=result.keys.empty()?std::size_t{1}:spec.partitions;
    charge(root.origin,(partitions+1)*sizeof(std::size_t));
    result.offsets.resize(partitions+1);
    return result;
  }
  void exchangeRows(Interpretation &out,LocalExchangeResult distribution,SourceRange origin) {
    const auto partitions=distribution.offsets.size()-1;
    if (partitions==1) {
      distribution.offsets.back()=out.rows.size();
      out.exchange=std::move(distribution);
      return;
    }
    charge(origin,out.rows.size()*(sizeof(std::size_t)+sizeof(LocalRow))+
                  partitions*sizeof(std::size_t));
    std::vector<std::size_t> destinations;
    destinations.reserve(out.rows.size());
    for (const auto &row:out.rows) {
      step(origin,distribution.keys.size()+1);
      std::uint64_t hash=0xcbf29ce484222325ULL;
      for (auto position:distribution.keys) {
        const auto &value=row.at(position);
        if (const auto integer=std::get_if<std::int64_t>(&value))
          hash^=(static_cast<std::uint64_t>(*integer)*0x9e3779b97f4a7c15ULL);
        else if (isNull(value))
          hash^=0x517cc1b727220a95ULL;
        else
          fail(origin,"exchange key did not produce an integer or NULL",DiagnosticCode::InvalidQueryShape);
        hash*=0x100000001b3ULL;
        hash^=hash>>32;
      }
      const auto bucket=static_cast<std::size_t>(hash%partitions);
      destinations.push_back(bucket);
      ++distribution.offsets[bucket+1];
    }
    for (std::size_t i=1;i<distribution.offsets.size();++i)
      distribution.offsets[i]+=distribution.offsets[i-1];
    auto cursor=distribution.offsets;
    Rows arranged(out.rows.size());
    for (std::size_t i=0;i<out.rows.size();++i) {
      step(origin);
      arranged[cursor[destinations[i]]++]=std::move(out.rows[i]);
    }
    out.rows=std::move(arranged);
    out.exchange=std::move(distribution);
  }
  Interpretation run(const LocalExchangeSpec *exchange=nullptr) {
    if (relations) collectScanColumns();
    for (const auto &node : plan.nodes) {
      step(node.origin);
      if (node.kind != RelKind::Subquery || !node.scalar || node.inputs.size() != 1) continue;
      const auto child = node.inputs.front();
      const auto key = std::make_pair(node.query, plan.nodes.at(child).query);
      if (subqueries.count(key)) continue;
      charge(node.origin, sizeof(key) + sizeof(SubqueryPlan) + 3 * sizeof(void *));
      subqueries.emplace(key, SubqueryPlan{child, node.correlated});
    }
    Interpretation out;
    auto distribution=exchange?std::optional<LocalExchangeResult>(exchangePlan(*exchange)):std::nullopt;
    out.rows = execute(plan.root);
    const auto origin = plan.nodes.at(plan.root).origin;
    for (const auto &row : out.rows) {
      step(origin, row.size() + 1);
      for (const auto &value : row) {
        if (auto text = std::get_if<LocalText>(&value)) {
          // An output can repeat a shared cell many times. Budget the JSON
          // spelling separately from the backing text charged at its scan.
          const auto size = text->utf8().size();
          if (size > limits.maxBytes / 6)
            fail(origin, "local text output exceeded its byte budget", DiagnosticCode::ResourceLimit);
          charge(origin, size * 6);
        } else if (std::holds_alternative<LocalNumeric>(value)) {
          charge(origin,LocalNumeric::maxFormattedBytes+2);
        }
      }
    }
    for (const auto &column : plan.nodes.at(plan.root).outputs) {
      charge(plan.nodes.at(plan.root).origin, sizeof(column.name) + column.name.size());
      out.columns.push_back(column.name);
    }
    if (distribution) exchangeRows(out,std::move(*distribution),origin);
    return out;
  }
};
} // namespace

std::optional<int> evaluateConstantTruth(PlannerContext &context, RexId ref) {
  auto &plan = context.result.logical;
  if (!supportsLocalEvaluation(plan.program.sourceProfile()))
    return std::nullopt;
  InterpreterLimits limits; limits.maxSteps = 512;
  limits.maxBytes = std::min<std::size_t>(32 * 1024, context.options.maxBytes - context.result.accountedBytes);
  limits.maxDepth = std::min<std::size_t>(32, context.options.maxDepth);
  limits.shouldStop = [&] { context.stop(); return false; };
  try { return Interpreter(plan, limits, context.deadline, nullptr, nullptr, &plan).constantTruth(ref); }
  catch (const RuntimeFailure &) { return std::nullopt; }
  catch (const std::out_of_range &) { return std::nullopt; }
}

std::optional<std::vector<std::size_t>> evaluateLiteralFilter(
    PlannerContext &context, const RelNode &filter, const RelNode &input, const RelNode &values) {
  if (!supportsLocalEvaluation(context.result.logical.program.sourceProfile())) return std::nullopt;
  InterpreterLimits limits; limits.maxRows = 256; limits.maxSteps = 16384;
  limits.maxBytes = std::min<std::size_t>(128 * 1024, context.options.maxBytes - context.result.accountedBytes);
  limits.maxDepth = std::min<std::size_t>(32, context.options.maxDepth);
  limits.shouldStop = [&] { context.stop(); return false; };
  try { return Interpreter(context.result.logical, limits, context.deadline, nullptr, nullptr, &context.result.logical).literalFilter(filter, input, values); }
  catch (const RuntimeFailure &) { return std::nullopt; }
}

namespace {
  void normalizeLimits(InterpreterLimits &limits) {
    limits.maxRows=std::clamp<std::size_t>(limits.maxRows,1,100000); limits.maxSteps=std::clamp<std::size_t>(limits.maxSteps,1,10000000);
    limits.maxBytes=std::clamp<std::size_t>(limits.maxBytes,65536,128*1024*1024); limits.maxDepth=std::clamp<std::size_t>(limits.maxDepth,1,128);
    limits.maxTimeMs=std::clamp<std::size_t>(limits.maxTimeMs,1,10000); limits.maxIterations=std::clamp<std::size_t>(limits.maxIterations,1,4096);
  }
  template <class Run> auto guardedLocal(Run run) {
    decltype(run()) result;
    try { return run(); }
    catch (const RuntimeFailure &e) { result.diagnostics.push_back(e.diagnostic); }
    catch (const RelationScanError &e) { result.diagnostics.push_back({e.code, {}, e.message}); }
    catch (const PlannerFailure &e) { result.diagnostics.push_back(e.diagnostic); }
    catch (const PlannerBudget &) { result.diagnostics.push_back({DiagnosticCode::ResourceLimit, {}, "local interpreter lowering budget exceeded"}); }
    catch (const PlannerStopped &) { result.diagnostics.push_back({DiagnosticCode::Stopped, {}, "local interpretation cancelled"}); }
    catch (const std::bad_alloc &) { result.diagnostics.push_back({DiagnosticCode::ResourceLimit, {}, "local interpreter allocation failed"}); }
    catch (const std::exception &e) { result.diagnostics.push_back({DiagnosticCode::InvalidQueryShape, {}, e.what()}); }
    return result;
  }
  PlannerOptions localPlannerOptions(const InterpreterLimits &limits) {
    PlannerOptions o; o.maxDepth=limits.maxDepth; o.maxBytes=limits.maxBytes; o.shouldStop=limits.shouldStop;
    o.heuristic.rules={HepRule::DecorrelateExists,HepRule::RewriteInSubquery,HepRule::MarkToSemiOrAntiJoin,HepRule::FilterCorrelate,HepRule::FilterWindowTranspose,HepRule::CalcMerge,HepRule::ProjectOverSumToSum0};
    o.heuristic.maxPasses=4; o.heuristic.maxMatches=512; return o;
  }
  void rewriteLocalInputs(PlannerContext &context) {
    auto &plan=context.result.logical; const auto &root=plan.nodes.at(plan.root);
    const bool scalarPipeline=root.kind==RelKind::Project && root.inputs.size()==1 && plan.nodes.at(root.inputs.front()).kind==RelKind::Filter;
    if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql || (!scalarPipeline && std::none_of(plan.nodes.begin(),plan.nodes.end(),[](const auto &n) { return n.kind==RelKind::Correlate || n.kind==RelKind::Window || (n.kind==RelKind::Subquery && n.scalar); }))) return;
    plan.root=runHep(context);
  }

std::vector<LocalParameter> collectLocalParameters(PlannerContext &context) {
  const auto &model=context.result.logical.program;
  std::map<std::size_t,LocalParameter> positional;
  for (const auto &query:model.queries) {
    context.stop();
    for (std::size_t i=1;i<query.expressions.size();++i) {
      if ((i & 255u)==0) context.stop();
      const auto &expression=query.expressions[i];
      if (expression.kind!=ModelExprKind::Parameter) continue;
      const auto position=parameterPosition(expression.value);
      if (!position || expression.localSymbol)
        context.fail(expression.origin,"local prepare requires positional parameters from $1 through $1024");
      const auto &type=model.types.get(expression.sqlType);
      if (!plainBoolean(type) && !signedIntegerBits(type) && !numericType(type))
        context.fail(expression.origin,"local parameter needs a resolved signed integer, numeric or Boolean type");
      const auto existing=positional.find(*position);
      if (existing==positional.end()) {
        context.charge(2*sizeof(LocalParameter)+sizeof(std::size_t)+3*sizeof(void *));
        positional.emplace(*position,LocalParameter{*position,type,expression.origin});
      } else if (existing->second.type!=type) {
        context.fail(expression.origin,"local parameter has conflicting types in one query");
      }
    }
  }
  std::vector<LocalParameter> parameters;
  parameters.reserve(positional.size());
  for (auto &[position,parameter]:positional) {
    if (position!=parameters.size()+1)
      context.fail(parameter.firstUse,"local prepare needs contiguous parameter positions starting at $1");
    parameters.push_back(std::move(parameter));
  }
  return parameters;
}

void ensureArrayRex(PlannerContext &context) {
  auto &plan = context.result.logical; if (!optimizerDialectPolicy(plan.program.sourceProfile()).isExactPostgreSql) return;
  if (plan.rex.nodes.empty()) plan.rex.nodes.emplace_back();
  for (const auto &q : plan.program.queries) {
    context.stop();
    for (std::size_t i = 1; i < q.expressions.size(); ++i) {
      if ((i & 255u) == 0) context.stop();
      const auto &e = q.expressions[i];
      const ExprId c = (e.kind == ModelExprKind::Subscript && !e.operands.empty()) ? e.operands.front() : (e.kind == ModelExprKind::Quantified && e.operands.size() == 2) ? e.operands.back() : 0;
      if (!c || c >= q.expressions.size() || plan.program.types.get(q.expressions[c].sqlType).arrayDimensions < 1) continue;
      bool exists = false;
      for (std::size_t r = 1; r < plan.rex.nodes.size(); ++r) if (rexProvenance(plan, static_cast<RexId>(r)) == std::pair<QueryId, ExprId>{q.id, c}) { exists = true; break; }
      if (exists) continue;
      context.charge(sizeof(RexNode)); RexNode rn; rn.kind = RexKind::ModelRef; rn.sqlType = q.expressions[c].sqlType; rn.origin = q.expressions[c].origin;
      rn.modelRef.query = q.id; rn.modelRef.expression = c; plan.rex.nodes.push_back(std::move(rn));
    }
  }
}

Interpretation runInterpretation(const ModelProgram &model, InterpreterLimits limits,
                                 RelationProvider *relations,const LocalExchangeSpec *exchange=nullptr) {
  return guardedLocal([&] {
    if (!supportsLocalEvaluation(model.sourceProfile()))
      throw RuntimeFailure{{DiagnosticCode::UnsupportedSyntax, {},
                            "local interpretation requires native PostgreSQL or SQLite semantics"}};
    normalizeLimits(limits);
    const auto deadline=Clock::now()+std::chrono::milliseconds(limits.maxTimeMs);
    const auto options=localPlannerOptions(limits);
    OptimizationResult lowering;
    PlannerContext context{lowering,nullptr,options,deadline};
    lowerLogical(context,model);
    if (relations) rewriteLocalInputs(context);
    lowerFilterPredicatesToRex(lowering.logical, 4096, false);
    ensureArrayRex(context);
    limits.maxBytes-=lowering.accountedBytes;
    return Interpreter(lowering.logical,limits,deadline,relations).run(exchange);
  });
}

Interpretation runPrepared(const PreparedLocalQuery &query, const LocalRow &bindings,
                           InterpreterLimits limits, RelationProvider *relations) {
  return guardedLocal([&] {
    normalizeLimits(limits);
    const auto deadline=Clock::now()+std::chrono::milliseconds(limits.maxTimeMs);
    if (limits.shouldStop && limits.shouldStop())
      throw RuntimeFailure{{DiagnosticCode::Stopped,{},"local interpretation cancelled"}};
    if (bindings.size()!=query.parameters.size()) {
      const auto origin=bindings.size()<query.parameters.size()
          ?query.parameters[bindings.size()].firstUse:SourceRange{};
      throw RuntimeFailure{{DiagnosticCode::InvalidQueryShape,origin,
                            "local query requires one binding per prepared parameter"}};
    }
    auto inputBytes=bindings.size()*sizeof(LocalValue);
    for (std::size_t i=0;i<bindings.size();++i) {
      const auto &value=bindings[i];
      if (isNull(value)) continue;
      const auto &parameter=query.parameters[i];
      const auto bits=signedIntegerBits(parameter.type);
      const auto *number=std::get_if<std::int64_t>(&value);
      const bool decimal=std::holds_alternative<LocalNumeric>(value);
      const bool compatible=bits ? number && fitsSignedInteger(*number,*bits) :
          numericType(parameter.type) ? number || decimal : std::holds_alternative<bool>(value);
      if (!compatible)
        throw RuntimeFailure{{DiagnosticCode::InvalidQueryShape,parameter.firstUse,
                              "binding for $"+std::to_string(parameter.position)+" does not fit its prepared type"}};
      if (decimal) inputBytes+=LocalNumeric::storageBytes;
    }
    if (query.accountedBytes>limits.maxBytes || inputBytes>limits.maxBytes-query.accountedBytes)
      throw RuntimeFailure{{DiagnosticCode::ResourceLimit,{},"prepared plan and bindings exceed the allocation budget"}};
    limits.maxBytes-=query.accountedBytes+inputBytes;
    return Interpreter(query.plan,limits,deadline,relations,&bindings).run();
  });
}
} // namespace

LocalPreparation prepareLocalQuery(const ModelProgram &model, InterpreterLimits limits) {
  return guardedLocal([&] {
    if (!nativePostgres(model.sourceProfile()))
      throw RuntimeFailure{{DiagnosticCode::UnsupportedSyntax,{},"local prepare requires native PostgreSQL semantics"}};
    normalizeLimits(limits);
    const auto deadline=Clock::now()+std::chrono::milliseconds(limits.maxTimeMs);
    const auto options=localPlannerOptions(limits);
    OptimizationResult lowering;
    PlannerContext context{lowering,nullptr,options,deadline};
    lowerLogical(context,model);
    for (const auto &query:lowering.logical.program.queries) {
      context.stop();
      if (query.kind!=StatementKind::Select)
        context.fail(query.origin,"local prepare requires a read-only SELECT");
    }
    auto parameters=collectLocalParameters(context);
    rewriteLocalInputs(context);
    lowerFilterPredicatesToRex(lowering.logical, 4096, false);
    ensureArrayRex(context);
    context.charge(sizeof(PreparedLocalQuery)+2*sizeof(void *));
    return LocalPreparation{std::make_shared<const PreparedLocalQuery>(
        std::move(lowering.logical),std::move(parameters),lowering.accountedBytes),{}};
  });
}

const std::vector<LocalParameter> &localParameters(const PreparedLocalQuery &query) { return query.parameters; }

Interpretation executeLocalQuery(const PreparedLocalQuery &q, const LocalRow &b, InterpreterLimits l) { return runPrepared(q,b,std::move(l),nullptr); }
Interpretation executeLocalQueryWithRelations(const PreparedLocalQuery &q, const LocalRow &b, RelationProvider &r, InterpreterLimits l) { return runPrepared(q,b,std::move(l),&r); }
Interpretation interpret(const ModelProgram &m, InterpreterLimits l) { return runInterpretation(m, std::move(l), nullptr); }
Interpretation interpretWithRelations(const ModelProgram &m, RelationProvider &r, InterpreterLimits l) { return runInterpretation(m, std::move(l), &r); }
Interpretation interpretPartitioned(const ModelProgram &m, const LocalExchangeSpec &e, InterpreterLimits l) { return runInterpretation(m,std::move(l),nullptr,&e); }
Interpretation interpretPartitionedWithRelations(const ModelProgram &m, const LocalExchangeSpec &e, RelationProvider &r, InterpreterLimits l) { return runInterpretation(m,std::move(l),&r,&e); }
std::optional<LocalValue> parseLocalBinding(std::string_view text) {
  if (text=="null") return LocalValue{}; if (text=="true") return LocalValue{true}; if (text=="false") return LocalValue{false};
  const bool plus=text.size()>1 && text.front()=='+' && text[1]>='0' && text[1]<='9';
  if (const auto number=exactIntegerText(plus?text.substr(1):text)) return LocalValue{*number};
  if (auto decimal=LocalNumeric::parse(text)) return LocalValue{std::move(*decimal)};
  return {};
}} // namespace quesail::sql::optimizer
