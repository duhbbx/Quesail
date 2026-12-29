#pragma once

#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace quesail::sql::optimizer::interpreter_detail {

using namespace compiler;

enum class Op {
  Literal, Load, Duplicate, Pop, Jump, JumpUnlessTrue, Positive, Negative, ExactNumeric,
  TypedNumeric, NumericToInteger, NumericNegative, Not, IsNull, IsNotNull,
  Add, Subtract, NumericAdd, NumericSubtract, NumericMultiply, NumericDivide, NumericModulo,
  Multiply, Divide, Modulo, And, Or,
  Equal, NotEqual, Less, LessEqual, Greater, GreaterEqual, Distinct, NotDistinct, NullIf, Greatest, Least,
  SqliteTruthEqual, SqliteTruthDifferent, TruthTest, Between, In, Like,
  ScalarSubquery, ExistsSubquery, InSubquery, ArrayIndex, ArrayCompare
};

struct Instruction {
  Op op;
  SourceRange origin;
  LocalValue literal = std::monostate{};
  std::size_t argument = 0;
  const RelNode *capturedInput = nullptr;
};

using Scalar = std::vector<Instruction>;

struct RuntimeFailure {
  Diagnostic diagnostic;
};

inline bool isNull(const LocalValue &value) {
  return std::holds_alternative<std::monostate>(value);
}

constexpr std::size_t maxLocalParameters = 1024;

inline std::optional<std::size_t> parameterPosition(std::string_view spelling) {
  if (spelling.size() < 2 || spelling.size() > 5 || spelling.front() != '$' || spelling[1] == '0')
    return {};
  std::size_t position = 0;
  const auto end = spelling.data() + spelling.size();
  const auto parsed = std::from_chars(spelling.data() + 1, end, position);
  if (parsed.ec != std::errc{} || parsed.ptr != end || position > maxLocalParameters) return {};
  return position;
}

inline std::optional<std::int64_t> exactIntegerText(std::string_view value) {
  if (value.empty()) return {};
  std::int64_t number = 0;
  const auto end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, number);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return number;
}

inline bool plainBoolean(const SqlType &type) {
  return type.family == TypeFamily::Boolean && type.flavor.empty() &&
         !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty();
}

inline bool numericType(const SqlType &type) {
  return type.family == TypeFamily::Decimal && !type.arrayDimensions &&
         !type.sqliteAffinity && type.opaqueName.empty() && type.flavor.empty();
}

inline bool fitsSignedInteger(std::int64_t value, int bits) {
  if (bits == 64) return true;
  const auto bound = std::int64_t(1) << (bits - 1);
  return value >= -bound && value < bound;
}

inline std::optional<Op> comparisonOperation(std::string_view name) {
  if (name == "=") return Op::Equal;
  if (name == "<>" || name == "!=") return Op::NotEqual;
  if (name == "<") return Op::Less;
  if (name == "<=") return Op::LessEqual;
  if (name == ">") return Op::Greater;
  if (name == ">=") return Op::GreaterEqual;
  return {};
}

struct RexCompileContext {
  const LogicalPlan &plan;
  const InterpreterLimits &limits;
  bool sqlite = false;
  std::function<void(SourceRange)> step;
  std::function<void(SourceRange, std::size_t)> charge;
  std::function<void(Scalar &, Instruction)> emit;
  std::function<void(SourceRange, std::string)> fail;
  std::function<void(RexId, Scalar &, std::size_t)> compileFallbackModel;
};

bool compileRexNode(RexCompileContext &ctx, RexId id, const RelNode *input,
                    SourceRange fallbackOrigin, Scalar &out, std::size_t depth = 0);

bool compileRexKeyList(RexCompileContext &ctx, const std::vector<RexId> &rexKeys,
                       const RelNode *input, SourceRange fallbackOrigin,
                       std::vector<Scalar> &out);

} // namespace quesail::sql::optimizer::interpreter_detail

#ifdef QUESAIL_INTERPRETER_IMPL
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <array>
#include <deque>
#include <map>
#include <memory>
#include <set>

namespace quesail::sql::optimizer {
namespace interpreter_eval_detail {
using namespace compiler;
using namespace interpreter_detail;
using Rows = std::vector<LocalRow>;

enum class Truth { Null, False, True };
enum class AggregateKind { Count, Sum, SumNumeric, Average, Min, Max, Mode, PercentileDisc };
struct AggregateTerm {
  AggregateKind kind; SourceRange origin; Scalar argument, filter;
  bool distinct; bool descending = false; std::optional<double> fraction;
};
struct OrderedCounts { std::map<std::int64_t, std::size_t> frequencies; std::size_t rows = 0, modeFrequency = 0; };
struct Accumulator {
  LocalValue value; std::set<LocalValue> seen; std::uint32_t averageCount = 0; std::unique_ptr<OrderedCounts> ordered;
};
enum class Ranking { RowNumber, Rank, DenseRank };
enum class FrameUnit { Rows, Peers, NumericRange };
struct FrameBound { WindowBound kind; std::uint64_t offset = 0; };
struct WindowFrame {
  FrameUnit unit = FrameUnit::Peers;
  FrameBound start{WindowBound::UnboundedPreceding};
  FrameBound end{WindowBound::CurrentRow};
  WindowExclusion exclusion = WindowExclusion::None;
};
struct TileBuckets { std::size_t count = 0; Scalar countExpression; };
struct FrameValue { Scalar value, positionExpression; std::size_t position = 1; bool fromEnd = false; };
struct OffsetValue { Scalar value, fallback, offsetExpression; std::size_t offset = 1; bool following = false; };
struct WindowTerm {
  std::variant<Ranking, TileBuckets, FrameValue, OffsetValue, AggregateTerm> function;
  SourceRange origin; std::vector<Scalar> partition, order;
  std::vector<bool> descending; std::vector<std::string> nullOrdering;
  WindowFrame frame; bool sumZero = false; bool ignoreNulls = false;
};
struct WindowOrder { Rows partitions, keys; std::vector<std::size_t> order; };
struct EvalHost {
  bool sqlite = false; bool binaryTextComparison = false; std::size_t maxDepth = 0;
  std::size_t &evaluationDepth; std::deque<LocalRow> &evaluationStacks;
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

namespace interpreter_detail {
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
  struct SubqueryPlan { RelId root; bool correlated; };
  struct SubqueryRows { Rows rows; std::optional<std::set<LocalValue>> membership; };
  struct CapturedRow { const RelNode &schema; const LocalRow &row; std::map<RelId, SubqueryRows> subqueries; };
  struct WorkingRows { const Rows &rows; RelId seed; std::size_t width; };
  struct ComputedBindings { QueryId query; std::map<ExprId, std::size_t> terms; std::optional<std::set<std::size_t>> groupedColumns; };
  struct GroupedRows { const RelNode &schema; ComputedBindings bindings; Rows rows; };
  struct Pagination { std::optional<std::uint64_t> limit; std::uint64_t offset = 0; };
  struct ScanRestrictions { std::vector<RelationPredicate> predicates; std::optional<RelationKeySet> keys; bool coversAllPredicates = true; };
  using JoinPredicates = std::array<std::vector<RelationPredicate>, 2>;
  struct PageAtScan { RelId scan; RelationPage page; };

  std::map<std::pair<QueryId, std::size_t>, std::vector<bool>> scanColumns;
  std::size_t steps = 0, bytes = 0;
  std::size_t relationalDepth = 0, evaluationDepth = 0;
  std::deque<LocalRow> evaluationStacks;
  std::vector<IntegerArrayLiteral> arrayLiterals;
  std::map<std::pair<QueryId, QueryId>, SubqueryPlan> subqueries;
  std::map<RelId, SubqueryRows> subqueryCache;
  std::deque<CapturedRow> capturedRows;
  std::map<QueryId, WorkingRows> working;

  const ModelExpression &exprAt(ModelRef ref) const { return modelQuery(plan, ref.query).expressions.at(ref.expression); }
  const ModelExpression &exprAt(QueryId q, ExprId e) const { return modelQuery(plan, q).expressions.at(e); }
  ModelRef refOf(RexId id) const { const auto [q, e] = rexProvenance(plan, id); return {q, e}; }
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
  LocalValue boolean(bool value) const { return sqlite ? LocalValue{std::int64_t(value)} : LocalValue{value}; }
  LocalValue truthValue(Truth value) const { return value == Truth::Null ? LocalValue{std::monostate{}} : boolean(value == Truth::True); }
  static bool int32(std::int64_t value);
  void instruction(Scalar &out, Instruction entry) { charge(entry.origin, sizeof(entry)); out.push_back(std::move(entry)); }

  interpreter_eval_detail::EvalHost evalHost();
  RexId arrayRexId(ModelRef ref, SourceRange at);
  std::optional<std::int64_t> exactIntLiteral(ModelRef ref) const;
  std::optional<ColumnRef> boundScalarCol(ModelRef ref) const;
  bool sameIntType(ModelRef a, ModelRef b) const;
  void pushRexWork(RexId rid, std::vector<ModelRef> &work) const;
  Truth truth(const LocalValue &value, SourceRange at) const;
  static std::int64_t integer(const std::string &text, SourceRange at);
  LocalValue integerLiteral(const ModelExpression &expression, const std::string &text);
  static LocalNumeric numericValue(const LocalValue &value, SourceRange origin);
  std::size_t registerIntegerArray(ModelRef ref, SourceRange at);
  std::size_t binding(const ModelExpression &expression, const RelNode *input) const;
  const LocalValue *parameterBinding(const ModelExpression &e) const;
  const LocalValue *capturedColumn(ModelRef ref);
  void compileScalar(Scalar &out, ModelRef ref, const RelNode *input,
                     bool projected, std::size_t depth = 0, const ComputedBindings *aggregate = nullptr);
  void compileCase(Scalar &out, QueryId query, const ModelExpression &e,
                   const RelNode *input, bool projected, std::size_t depth,
                   const ComputedBindings *aggregate);
  static bool arithmetic(Op op);
  static std::optional<Op> scalarOperation(const ModelExpression &e);
  SubqueryRows &subqueryRows(RelId root, SourceRange origin, std::optional<SubqueryRows> &uncached);
  LocalValue subqueryValue(const Instruction &op, const LocalValue &value, const LocalRow &input);
  LocalValue eval(const Scalar &scalar, const LocalRow &row);
  void foldConstant(Scalar &e);
  std::vector<Scalar> compileAll(const std::vector<ModelRef> &keys, const RelNode *input,
                                 bool projected, SourceRange at, const ComputedBindings *aggregate = nullptr);
  std::vector<Scalar> compileRexList(const std::vector<RexId> &rexKeys, const RelNode *input,
                                     bool projected, SourceRange at, const ComputedBindings *agg = nullptr);
  void compatible(const Rows &rows, std::vector<std::size_t> &types, SourceRange at);
  std::vector<std::size_t> numericColumns(const RelNode &n);
  void normalizeNumericRows(Rows &rows, const std::vector<std::size_t> &positions, SourceRange origin);
  Rows values(const RelNode &n);
  void emitExpansionRow(Rows &rows, const RelNode &n, const LocalRow &input, LocalValue value, std::size_t ordinal);
  Rows integerSeries(const RelNode &n, std::size_t depth);
  Rows unnest(const RelNode &n, std::size_t depth);
  Rows projection(const RelNode &n, const RelNode &input, Rows rows, const ComputedBindings *computed = nullptr);
  RexCompileContext makeRexCtx(const RelNode *input, bool projected, const ComputedBindings *agg);
  bool tryCompileRex(RexId id, const RelNode *input, const ComputedBindings *agg, SourceRange origin, Scalar &out, std::size_t depth = 0);
  std::vector<Scalar> compileKeys(const RelNode &n, const RelNode &input, bool projected, const ComputedBindings *agg = nullptr);
  std::vector<Scalar> compilePredicates(const RelNode &n, const RelNode &input, const ComputedBindings *aggregate = nullptr);
  bool matches(const std::vector<Scalar> &expressions, const LocalRow &row);
  Rows filter(const RelNode &n, const RelNode &input, Rows rows);
  Rows scalarCalc(const RelNode &n, const RelNode &input, Rows rows);
  std::optional<OperatorInfo> nativeOperator(const ModelExpression &call, RoutineKind kind) const;
  std::optional<double> literalFraction(ModelRef ref);
  AggregateTerm aggregateTerm(ModelRef ref, const ModelExpression &expression, const ModelExpression &call,
                              AggregateKind kind, const RelNode &input, const ComputedBindings *bindings = nullptr);
  std::vector<AggregateTerm> aggregateTerms(const RelNode &project, const RelNode *having,
                                            const RelNode &input, ComputedBindings &bindings, std::vector<ModelRef> &grouping);
  void accumulate(const AggregateTerm &term, Accumulator &result, const LocalRow &row);
  LocalValue finishAggregate(const AggregateTerm &term, const Accumulator &state);
  std::pair<const RelNode *, const RelNode *> groupedInput(const RelNode &input) const;
  std::size_t groupingSlot(ModelRef ref, const RelNode &input);
  GroupedRows aggregateRows(const RelNode &project, const RelNode &aggregate, const RelNode *having, std::size_t depth);
  Rows join(const RelNode &n, const RelNode &lhs, const RelNode &rhs, const Rows &left, const Rows &right);
  Rows executeDependent(RelId id, std::size_t depth, const RelNode &schema, const LocalRow &row);
  Rows correlate(const RelNode &join, std::size_t depth);
  Rows membership(const RelNode &join, std::size_t depth);
  Rows deduplicate(const RelNode &n, Rows rows);
  Rows set(const RelNode &n, Rows left, Rows right);
  Rows unionRows(const RelNode &n, std::size_t depth);
  Rows repeatUnion(const RelNode &n, std::size_t depth);
  Rows workingRows(const RelNode &n);
  Rows evaluateKeys(const std::vector<Scalar> &expressions, const Rows &rows, SourceRange origin);
  bool orderedBefore(const LocalRow &a, const LocalRow &b, const std::vector<bool> &descending,
                     const std::vector<std::string> &nullOrdering, SourceRange origin);
  Rows sort(const RelNode &n, const RelNode &input, Rows rows);
  std::size_t windowIntegerArgument(ModelRef ref, bool allowZero = false);
  void compileWindowInteger(Scalar &output, ModelRef ref, const RelNode &input,
                            const ComputedBindings &bindings, std::string_view operation);
  std::optional<std::int64_t> windowIntegerValue(const Scalar &expression, const LocalRow &row, std::string_view operation);
  Scalar directWindowValue(ModelRef ref, const RelNode &input, const ComputedBindings &bindings);
  WindowFrame windowFrame(ModelRef ref, const ModelExpression &e, std::size_t offset);
  WindowTerm windowTerm(ModelRef ref, const ModelExpression &e, const RelNode &input, const ComputedBindings &bindings);
  WindowOrder orderWindow(const WindowTerm &term, const Rows &rows);
  void windowRows(const WindowTerm &term, const WindowOrder &layout, Rows &rows, std::size_t slot);
  Rows windowProjection(const RelNode &project, const RelNode &window, std::size_t depth);
  Pagination pagination(const RelNode &n);
  Rows limit(const RelNode &n, const RelNode &input, Rows rows, const Pagination &page);
  void checkScalarDependencies(const RelNode &n, std::size_t primary);
  void collectScanColumns();
  std::optional<std::size_t> scanColumn(ModelRef ref, const RelNode &scan);
  std::optional<std::size_t> scanExactColumn(ModelRef ref, const RelNode &scan, bool allowNumeric = true);
  std::optional<RelationKeySet> scanMembershipKeys(ModelRef ref, const RelNode &scan);
  std::optional<std::int64_t> scanIntegerLiteral(ModelRef ref);
  std::optional<LocalNumeric> scanNumericLiteral(ModelRef ref);
  std::optional<RelationPredicate> scanPredicate(ModelRef ref, const RelNode &scan);
  std::optional<RelationKeySet> scanDisjunctionKeys(ModelRef root, const RelNode &scan);
  std::optional<ScanRestrictions> scanRestrictions(const RelNode &filter, const RelNode &scan, bool allowMembership = true);
  JoinPredicates joinScanPredicates(const RelNode &n, const RelNode *where);
  std::optional<RelationKeySet> lookupJoinKeys(const RelNode &join, const Rows &leftRows);
  std::optional<PageAtScan> orderedPage(const RelNode &limit, const Pagination &counts);
  Rows scan(const RelNode &n, const ModelStatement &query, const std::vector<RelationPredicate> &predicates,
            const RelationPage *page, const RelationKeySet *keySet = nullptr);
  std::optional<Rows> readExtremum(const RelNode &project);
  Rows unpivot(const RelNode &node, const ModelStatement &query, std::size_t depth);
  Rows pivot(const RelNode &node, const ModelStatement &query, std::size_t depth);
  Rows execute(RelId id, std::size_t depth = 0, const std::vector<RelationPredicate> &predicates = {},
               const PageAtScan *page = nullptr, const RelNode *whereAboveJoin = nullptr,
               const RelationKeySet *keySet = nullptr);

public:
  Interpreter(const LogicalPlan &plan, const InterpreterLimits &limits, Clock::time_point deadline,
              RelationProvider *relations = nullptr, const LocalRow *parameters = nullptr,
              LogicalPlan *mutablePlan = nullptr)
      : plan(plan), mutablePlan(mutablePlan), limits(limits), deadline(deadline),
        sqlite(optimizerDialectPolicy(plan.program.sourceProfile()).isExactSqlite),
        relations(relations), parameters(parameters) {}

  int constantTruth(RexId ref);
  std::vector<std::size_t> literalFilter(const RelNode &filter, const RelNode &input, const RelNode &literal);
  LocalExchangeResult exchangePlan(const LocalExchangeSpec &spec);
  void exchangeRows(Interpretation &out, LocalExchangeResult distribution, SourceRange origin);
  Interpretation run(const LocalExchangeSpec *exchange = nullptr);
};

} // namespace interpreter_detail
} // namespace quesail::sql::optimizer
#endif // QUESAIL_INTERPRETER_IMPL
