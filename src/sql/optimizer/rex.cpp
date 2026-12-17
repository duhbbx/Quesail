#include "quesail/sql/optimizer/rex.hpp"
#include "optimizer_internal.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace quesail::sql::optimizer {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

bool parseExactInt64(const std::string &spelling, std::int64_t &out) {
  if (spelling.empty())
    return false;
  std::size_t pos = 0;
  if (spelling[0] == '+' || spelling[0] == '-')
    pos = 1;
  if (pos >= spelling.size())
    return false;
  for (std::size_t i = pos; i < spelling.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(spelling[i])))
      return false;
  }
  char *endPtr = nullptr;
  errno = 0;
  const long long val = std::strtoll(spelling.c_str(), &endPtr, 10);
  if (errno == ERANGE || endPtr != spelling.c_str() + spelling.size())
    return false;
  out = static_cast<std::int64_t>(val);
  return true;
}

bool parseDoubleLiteral(const std::string &spelling, double &out) {
  if (spelling.empty())
    return false;
  char *endPtr = nullptr;
  errno = 0;
  const double val = std::strtod(spelling.c_str(), &endPtr);
  if (errno == ERANGE || endPtr != spelling.c_str() + spelling.size() || !std::isfinite(val))
    return false;
  out = val;
  return true;
}

std::optional<std::size_t> findColumnOrdinal(const std::vector<ColumnRef> &outputs,
                                             const ColumnRef &col) {
  for (std::size_t i = 0; i < outputs.size(); ++i) {
    if (outputs[i].query == col.query && outputs[i].table == col.table &&
        outputs[i].name == col.name)
      return i;
  }
  return std::nullopt;
}

std::string escapeSqlString(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('\'');
  for (const char ch : text) {
    if (ch == '\'')
      out.push_back('\'');
    out.push_back(ch);
  }
  out.push_back('\'');
  return out;
}

bool safeAddInt64(std::int64_t a, std::int64_t b, std::int64_t &out) {
  if ((b > 0 && a > (std::numeric_limits<std::int64_t>::max)() - b) ||
      (b < 0 && a < (std::numeric_limits<std::int64_t>::min)() - b))
    return false;
  out = a + b;
  return true;
}

bool safeSubInt64(std::int64_t a, std::int64_t b, std::int64_t &out) {
  if ((b < 0 && a > (std::numeric_limits<std::int64_t>::max)() + b) ||
      (b > 0 && a < (std::numeric_limits<std::int64_t>::min)() + b))
    return false;
  out = a - b;
  return true;
}

bool safeMulInt64(std::int64_t a, std::int64_t b, std::int64_t &out) {
  if (a == 0 || b == 0) {
    out = 0;
    return true;
  }
  if ((a == -1 && b == (std::numeric_limits<std::int64_t>::min)()) ||
      (b == -1 && a == (std::numeric_limits<std::int64_t>::min)()))
    return false;
  if (a > 0) {
    if (b > 0 && a > (std::numeric_limits<std::int64_t>::max)() / b)
      return false;
    if (b < 0 && b < (std::numeric_limits<std::int64_t>::min)() / a)
      return false;
  } else {
    if (b > 0 && a < (std::numeric_limits<std::int64_t>::min)() / b)
      return false;
    if (b < 0 && a < (std::numeric_limits<std::int64_t>::max)() / b)
      return false;
  }
  out = a * b;
  return true;
}

bool isGuaranteedBooleanKind(const RexNode &node) {
  if (node.kind == RexKind::Boolean || node.kind == RexKind::IsNull ||
      node.kind == RexKind::IsNotNull || node.kind == RexKind::Not ||
      node.kind == RexKind::And || node.kind == RexKind::Or ||
      node.kind == RexKind::InList)
    return true;
  if (node.kind == RexKind::Binary) {
    const auto &op = node.text;
    return op == "=" || op == "<>" || op == "!=" || op == "<" ||
           op == "<=" || op == ">" || op == ">=";
  }
  return false;
}

bool isComparisonOp(std::string_view op) {
  return op == "=" || op == "<>" || op == "<" || op == "<=" || op == ">" || op == ">=";
}

std::string flipComparisonOp(std::string_view op) {
  if (op == "<") return ">";
  if (op == "<=") return ">=";
  if (op == ">") return "<";
  if (op == ">=") return "<=";
  return std::string(op);
}

std::string negateComparisonOp(std::string_view op) {
  if (op == "=") return "<>";
  if (op == "<>") return "=";
  if (op == "<") return ">=";
  if (op == "<=") return ">";
  if (op == ">") return "<=";
  if (op == ">=") return "<";
  return "";
}

bool isSimpleLiteral(const RexNode &node) {
  return node.kind == RexKind::Boolean || node.kind == RexKind::Int64 ||
         node.kind == RexKind::Double || node.kind == RexKind::String;
}

bool parseIsoDate(std::string_view s, int &year, int &month, int &day) {
  if (s.size() != 10 || s[4] != '-' || s[7] != '-')
    return false;
  auto parseDigits = [&](std::size_t pos, std::size_t len, int &out) {
    int val = 0;
    for (std::size_t i = 0; i < len; ++i) {
      const char ch = s[pos + i];
      if (!std::isdigit(static_cast<unsigned char>(ch)))
        return false;
      val = val * 10 + (ch - '0');
    }
    out = val;
    return true;
  };
  if (!parseDigits(0, 4, year) || !parseDigits(5, 2, month) || !parseDigits(8, 2, day))
    return false;
  if (year < 1 || year > 9998 || month < 1 || month > 12 || day < 1)
    return false;
  static const int daysInMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int maxDay = daysInMonth[month - 1];
  const bool leap = (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0);
  if (month == 2 && leap)
    maxDay = 29;
  return day <= maxDay;
}

std::string formatIsoDate(int year, int month, int day) {
  char buf[16];
  std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", year, month, day);
  return std::string(buf);
}

std::string nextIsoDate(int year, int month, int day) {
  static const int daysInMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  int maxDay = daysInMonth[month - 1];
  const bool leap = (year % 4 == 0) && (year % 100 != 0 || year % 400 == 0);
  if (month == 2 && leap)
    maxDay = 29;
  ++day;
  if (day > maxDay) {
    day = 1;
    ++month;
    if (month > 12) {
      month = 1;
      ++year;
    }
  }
  return formatIsoDate(year, month, day);
}

bool isKnownNotNullRex(const RexArena &arena, RexId id, const RexSimplifyContext &ctx) {
  const auto &n = arena.get(id);
  if (isSimpleLiteral(n) || n.kind == RexKind::IsNull || n.kind == RexKind::IsNotNull)
    return true;
  if (n.kind == RexKind::InputRef)
    return n.inputOrdinal < ctx.nonNullInputs.size() && ctx.nonNullInputs[n.inputOrdinal];
  return false;
}

bool isIntegerInputRex(const RexArena &arena, RexId id, const RexSimplifyContext &ctx) {
  const auto &n = arena.get(id);
  if (n.kind != RexKind::InputRef)
    return false;
  if (n.inputOrdinal >= ctx.inputTypes.size())
    return false;
  return ctx.inputTypes[n.inputOrdinal] == compiler::TypeFamily::Integer;
}

bool isDateOrTimestampInputRex(const RexArena &arena, RexId id, const RexSimplifyContext &ctx) {
  const auto &n = arena.get(id);
  if (n.kind != RexKind::InputRef || n.inputOrdinal >= ctx.inputTypes.size())
    return false;
  const auto f = ctx.inputTypes[n.inputOrdinal];
  return f == compiler::TypeFamily::Date || f == compiler::TypeFamily::Timestamp;
}

bool isPureForDuplication(const RexArena &arena, RexId id, std::size_t depth = 0) {
  if (id == 0 || id >= arena.nodes.size() || depth > 24)
    return false;
  const auto &n = arena.nodes[id];
  if (n.kind == RexKind::ModelRef || n.kind == RexKind::Call)
    return false;
  for (const RexId arg : n.args) {
    if (!isPureForDuplication(arena, arg, depth + 1))
      return false;
  }
  return true;
}

} // namespace

RexArena::RexArena() { nodes.emplace_back(); }

RexId RexArena::add(RexNode node) {
  if (nodes.empty())
    nodes.emplace_back();
  nodes.push_back(std::move(node));
  return static_cast<RexId>(nodes.size() - 1);
}

const RexNode &RexArena::get(RexId id) const {
  if (id == 0 || id >= nodes.size()) {
    static const RexNode invalid{};
    return invalid;
  }
  return nodes[id];
}

std::size_t RexArena::size() const { return nodes.empty() ? 0 : nodes.size() - 1; }

std::size_t RexArena::accountedBytes() const {
  std::size_t total = nodes.size() * sizeof(RexNode);
  for (const auto &n : nodes)
    total += n.text.size() + n.args.size() * sizeof(RexId);
  return total;
}

RexId RexArena::lowerModelExpression(const LogicalPlan &plan, ExpressionRef ref,
                                     const std::vector<ColumnRef> &inputOutputs,
                                     std::size_t depth) {
  if (ref.query == 0 || ref.query > plan.program.queries.size())
    return 0;
  const auto &q = modelQuery(plan, ref.query);
  if (ref.expression == 0 || ref.expression >= q.expressions.size())
    return 0;
  const auto &e = modelExpression(plan, ref);
  const auto makeFallback = [&] {
    RexNode node;
    node.kind = RexKind::ModelRef;
    node.modelRef = ref;
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  };
  if (depth > 48)
    return makeFallback();

  using EK = compiler::ExprKind;
  switch (e.kind) {
  case EK::Null: {
    RexNode node;
    node.kind = RexKind::Null;
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Boolean: {
    if (e.extraOrEmpty().unresolvedBooleanName)
      return makeFallback();
    RexNode node;
    node.kind = RexKind::Boolean;
    node.boolValue = upperAscii(e.value) == "TRUE";
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Number: {
    RexNode node;
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    std::int64_t iVal = 0;
    double dVal = 0.0;
    if (parseExactInt64(e.value, iVal)) {
      node.kind = RexKind::Int64;
      node.intValue = iVal;
      node.text = e.value;
      return add(std::move(node));
    }
    if (parseDoubleLiteral(e.value, dVal)) {
      node.kind = RexKind::Double;
      node.doubleValue = dVal;
      node.text = e.value;
      return add(std::move(node));
    }
    return makeFallback();
  }
  case EK::String: {
    if (e.value.empty() &&
        plan.program.types.get(e.sqlType).nullability != compiler::Nullability::NotNull)
      return makeFallback();
    RexNode node;
    node.kind = RexKind::String;
    node.text = e.value;
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Name: {
    if (const auto resolved = resolveColumn(plan, ref)) {
      if (const auto ord = findColumnOrdinal(inputOutputs, *resolved)) {
        RexNode node;
        node.kind = RexKind::InputRef;
        node.inputOrdinal = *ord;
        node.column = *resolved;
        node.sqlType = e.sqlType;
        node.origin = e.origin;
        return add(std::move(node));
      }
    }
    return makeFallback();
  }
  case EK::Unary: {
    if (e.operands.size() != 1)
      return makeFallback();
    const auto op = upperAscii(e.value);
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs, depth + 1);
    if (!child)
      return makeFallback();
    RexNode node;
    node.kind = (op == "NOT") ? RexKind::Not : RexKind::Unary;
    node.text = op;
    node.args = {child};
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::IsNull: {
    if (e.operands.size() != 1)
      return makeFallback();
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs, depth + 1);
    if (!child)
      return makeFallback();
    RexNode node;
    node.kind = (upperAscii(e.value) == "IS NOT NULL") ? RexKind::IsNotNull : RexKind::IsNull;
    node.args = {child};
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Binary: {
    if (e.operands.size() != 2)
      return makeFallback();
    const RexId lhs = lowerModelExpression(plan, {ref.query, e.operands[0]}, inputOutputs, depth + 1);
    const RexId rhs = lowerModelExpression(plan, {ref.query, e.operands[1]}, inputOutputs, depth + 1);
    if (!lhs || !rhs)
      return makeFallback();
    const auto op = upperAscii(e.value);
    RexNode node;
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    if (op == "AND") {
      node.kind = RexKind::And;
      node.args = {lhs, rhs};
    } else if (op == "OR") {
      node.kind = RexKind::Or;
      node.args = {lhs, rhs};
    } else if (op == "+" || op == "-" || op == "*" || op == "/" ||
               op == "=" || op == "<>" || op == "!=" || op == "<" ||
               op == "<=" || op == ">" || op == ">=" || op == "||") {
      if (op == "+" || op == "-" || op == "*" || op == "/") {
        const auto &ln = get(lhs);
        const auto &rn = get(rhs);
        if (ln.kind == RexKind::Int64 && rn.kind == RexKind::Int64) {
          const int bits = plan.program.types.get(e.sqlType).bits.value_or(32);
          if (bits <= 32) {
            std::int64_t val = 0;
            bool ok = false;
            if (op == "+") ok = safeAddInt64(ln.intValue, rn.intValue, val);
            else if (op == "-") ok = safeSubInt64(ln.intValue, rn.intValue, val);
            else if (op == "*") ok = safeMulInt64(ln.intValue, rn.intValue, val);
            else if (op == "/" && rn.intValue != 0 &&
                     !(ln.intValue == (std::numeric_limits<std::int64_t>::min)() && rn.intValue == -1)) {
              val = ln.intValue / rn.intValue;
              ok = true;
            }
            if (!ok || val < -2147483648LL || val > 2147483647LL)
              return makeFallback();
          }
        }
      }
      node.kind = RexKind::Binary;
      node.text = (op == "!=") ? "<>" : op;
      node.args = {lhs, rhs};
    } else {
      return makeFallback();
    }
    return add(std::move(node));
  }
  case EK::Between: {
    const auto op = upperAscii(e.value);
    if (e.operands.size() != 3 || (op != "BETWEEN" && op != "NOT BETWEEN"))
      return makeFallback();
    const RexId val = lowerModelExpression(plan, {ref.query, e.operands[0]}, inputOutputs, depth + 1);
    const RexId lo = lowerModelExpression(plan, {ref.query, e.operands[1]}, inputOutputs, depth + 1);
    const RexId hi = lowerModelExpression(plan, {ref.query, e.operands[2]}, inputOutputs, depth + 1);
    if (!val || !lo || !hi || !isPureForDuplication(*this, val) || nodeCount(val) > 16)
      return makeFallback();
    RexNode ge;
    ge.kind = RexKind::Binary;
    ge.text = ">=";
    ge.args = {val, lo};
    ge.sqlType = e.sqlType;
    ge.origin = e.origin;
    const RexId geId = add(std::move(ge));
    RexNode le;
    le.kind = RexKind::Binary;
    le.text = "<=";
    le.args = {val, hi};
    le.sqlType = e.sqlType;
    le.origin = e.origin;
    const RexId leId = add(std::move(le));
    RexNode conj;
    conj.kind = RexKind::And;
    conj.args = {geId, leId};
    conj.sqlType = e.sqlType;
    conj.origin = e.origin;
    const RexId conjId = add(std::move(conj));
    if (op == "NOT BETWEEN") {
      RexNode neg;
      neg.kind = RexKind::Not;
      neg.text = "NOT";
      neg.args = {conjId};
      neg.sqlType = e.sqlType;
      neg.origin = e.origin;
      return add(std::move(neg));
    }
    return conjId;
  }
  case EK::In: {
    const auto op = upperAscii(e.value);
    if (e.query || (op != "IN" && op != "NOT IN") || e.operands.size() < 2 || e.operands.size() > 65)
      return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs, depth + 1);
      if (!a)
        return makeFallback();
      loweredArgs.push_back(a);
    }
    RexNode list;
    list.kind = RexKind::InList;
    list.args = std::move(loweredArgs);
    list.sqlType = e.sqlType;
    list.origin = e.origin;
    const RexId listId = add(std::move(list));
    if (op == "NOT IN") {
      RexNode neg;
      neg.kind = RexKind::Not;
      neg.text = "NOT";
      neg.args = {listId};
      neg.sqlType = e.sqlType;
      neg.origin = e.origin;
      return add(std::move(neg));
    }
    return listId;
  }
  case EK::Call: {
    if (e.name.size() != 1 || e.distinct || e.extraOrEmpty().window)
      return makeFallback();
    const auto fn = upperAscii(e.name.back());
    if (fn != "COALESCE" && fn != "ABS" && fn != "LOWER" && fn != "UPPER" &&
        fn != "LENGTH" && fn != "CHAR_LENGTH" && fn != "NULLIF" &&
        fn != "YEAR" && fn != "DATE")
      return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs, depth + 1);
      if (!a)
        return makeFallback();
      loweredArgs.push_back(a);
    }
    RexNode node;
    node.kind = RexKind::Call;
    node.text = fn;
    node.args = std::move(loweredArgs);
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  case EK::Case: {
    // Lower searched CASE (pairs of when/then plus optional trailing else, without CASE base value)
    if (e.operands.size() < 2)
      return makeFallback();
    // Require explicit searched CASE shape (value is empty in ModelExpression)
    if (!e.value.empty())
      return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs, depth + 1);
      if (!a)
        return makeFallback();
      loweredArgs.push_back(a);
    }
    RexNode node;
    node.kind = RexKind::Case;
    node.args = std::move(loweredArgs);
    node.sqlType = e.sqlType;
    node.origin = e.origin;
    return add(std::move(node));
  }
  default:
    return makeFallback();
  }
}

bool RexArena::containsModelRef(RexId id, std::size_t depth) const {
  if (id == 0 || id >= nodes.size() || depth > 48)
    return true;
  const auto &n = nodes[id];
  if (n.kind == RexKind::ModelRef)
    return true;
  for (const RexId a : n.args) {
    if (containsModelRef(a, depth + 1))
      return true;
  }
  return false;
}

std::size_t RexArena::nodeCount(RexId id, std::size_t depth) const {
  if (id == 0 || id >= nodes.size() || depth > 48)
    return 0;
  std::size_t count = 1;
  for (const RexId a : nodes[id].args)
    count += nodeCount(a, depth + 1);
  return count;
}

void RexArena::collectConjuncts(RexId id, std::vector<RexId> &out, std::size_t depth) const {
  if (id == 0 || id >= nodes.size() || depth > 48)
    return;
  const auto &n = nodes[id];
  if (n.kind == RexKind::And) {
    for (const RexId a : n.args)
      collectConjuncts(a, out, depth + 1);
    return;
  }
  out.push_back(id);
}

RexId RexArena::substituteInputs(RexId id, const std::vector<RexId> &replacements,
                                 bool skipNullTests, std::size_t depth) {
  if (id == 0 || id >= nodes.size() || depth > 48)
    return id;
  const RexNode cur = nodes[id];
  if (skipNullTests && (cur.kind == RexKind::IsNull || cur.kind == RexKind::IsNotNull ||
                        (cur.kind == RexKind::Call && (cur.text == "COALESCE" || cur.text == "NULLIF"))))
    return id;
  if (cur.kind == RexKind::InputRef) {
    if (cur.inputOrdinal < replacements.size() && replacements[cur.inputOrdinal] != 0)
      return replacements[cur.inputOrdinal];
    return id;
  }
  if (cur.args.empty())
    return id;
  bool changed = false;
  std::vector<RexId> nextArgs;
  nextArgs.reserve(cur.args.size());
  for (const RexId a : cur.args) {
    const RexId s = substituteInputs(a, replacements, skipNullTests, depth + 1);
    if (s != a)
      changed = true;
    nextArgs.push_back(s);
  }
  if (!changed)
    return id;
  RexNode rebuilt = cur;
  rebuilt.args = std::move(nextArgs);
  return add(std::move(rebuilt));
}

bool RexArena::structurallyEqual(RexId a, RexId b, std::size_t depth) const {
  if (a == b)
    return true;
  if (a == 0 || b == 0 || a >= nodes.size() || b >= nodes.size() || depth > 48)
    return false;
  const auto &na = nodes[a];
  const auto &nb = nodes[b];
  if (na.kind != nb.kind || na.boolValue != nb.boolValue ||
      na.intValue != nb.intValue || na.doubleValue != nb.doubleValue ||
      na.text != nb.text || na.inputOrdinal != nb.inputOrdinal ||
      na.modelRef.query != nb.modelRef.query ||
      na.modelRef.expression != nb.modelRef.expression ||
      na.args.size() != nb.args.size())
    return false;
  if (na.column.has_value() != nb.column.has_value())
    return false;
  if (na.column &&
      (na.column->query != nb.column->query || na.column->table != nb.column->table ||
       na.column->name != nb.column->name))
    return false;
  for (std::size_t i = 0; i < na.args.size(); ++i) {
    if (!structurallyEqual(na.args[i], nb.args[i], depth + 1))
      return false;
  }
  return true;
}

RexId RexArena::simplify(RexId id) {
  RexSimplifyContext ctx;
  return simplify(id, ctx, 0);
}

RexId RexArena::simplify(RexId id, const RexSimplifyContext &ctx, std::size_t depth) {
  if (id == 0 || id >= nodes.size())
    return 0;
  if (depth > ctx.maxDepth || nodes.size() > ctx.maxNodes)
    return id;

  // At root call (depth == 0), run bounded fixpoint so multi-pass simplifications converge.
  if (depth == 0) {
    RexId curId = id;
    for (int iter = 0; iter < 3; ++iter) {
      const RexId nextId = simplify(curId, ctx, 1);
      if (structurallyEqual(curId, nextId) || nodes.size() > ctx.maxNodes)
        return nextId;
      curId = nextId;
    }
    return curId;
  }

  // Copy node before recursive calls so vector reallocation cannot invalidate references.
  const RexNode cur = nodes[id];
  auto makeBool = [&](bool v) {
    RexNode n;
    n.kind = RexKind::Boolean;
    n.boolValue = v;
    n.sqlType = cur.sqlType;
    n.origin = cur.origin;
    return add(std::move(n));
  };
  auto makeNull = [&] {
    RexNode n;
    n.kind = RexKind::Null;
    n.sqlType = cur.sqlType;
    n.origin = cur.origin;
    return add(std::move(n));
  };
  auto makeInt = [&](std::int64_t v) {
    RexNode n;
    n.kind = RexKind::Int64;
    n.intValue = v;
    n.text = std::to_string(v);
    n.sqlType = cur.sqlType;
    n.origin = cur.origin;
    return add(std::move(n));
  };
  auto makeString = [&](std::string s) {
    RexNode n;
    n.kind = RexKind::String;
    n.text = std::move(s);
    n.sqlType = cur.sqlType;
    n.origin = cur.origin;
    return add(std::move(n));
  };

  RexSimplifyContext childCtx = ctx;
  childCtx.unknownAsFalse = false;

  switch (cur.kind) {
  case RexKind::Null:
  case RexKind::Boolean:
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::String:
  case RexKind::InputRef:
  case RexKind::ModelRef:
    return id;

  case RexKind::IsNull:
  case RexKind::IsNotNull: {
    if (cur.args.size() != 1)
      return id;
    const RexId arg = simplify(cur.args.front(), childCtx, depth + 1);
    const auto &a = get(arg);
    const bool expectNull = (cur.kind == RexKind::IsNull);
    if (a.kind == RexKind::Null)
      return makeBool(expectNull);
    if (isKnownNotNullRex(*this, arg, ctx))
      return makeBool(!expectNull);
    RexNode rebuilt = cur;
    rebuilt.args = {arg};
    return add(std::move(rebuilt));
  }

  case RexKind::Not: {
    if (cur.args.size() != 1)
      return id;
    const RexId arg = simplify(cur.args.front(), childCtx, depth + 1);
    const auto a = get(arg);
    if (a.kind == RexKind::Null)
      return makeNull();
    if (a.kind == RexKind::Boolean)
      return makeBool(!a.boolValue);
    if (a.kind == RexKind::IsNull && a.args.size() == 1) {
      RexNode rebuilt = cur;
      rebuilt.kind = RexKind::IsNotNull;
      rebuilt.text.clear();
      rebuilt.args = {a.args.front()};
      return simplify(add(std::move(rebuilt)), childCtx, depth + 1);
    }
    if (a.kind == RexKind::IsNotNull && a.args.size() == 1) {
      RexNode rebuilt = cur;
      rebuilt.kind = RexKind::IsNull;
      rebuilt.text.clear();
      rebuilt.args = {a.args.front()};
      return simplify(add(std::move(rebuilt)), childCtx, depth + 1);
    }
    if (a.kind == RexKind::Not && a.args.size() == 1 &&
        isGuaranteedBooleanKind(get(a.args.front())))
      return a.args.front();
    // Pass 1: Push NOT through comparison operators (exact in 3VL).
    if (a.kind == RexKind::Binary && a.args.size() == 2) {
      const std::string negOp = negateComparisonOp(a.text);
      if (!negOp.empty()) {
        RexNode cmp = a;
        cmp.text = negOp;
        return simplify(add(std::move(cmp)), childCtx, depth + 1);
      }
    }
    // Pass 1: De Morgan pushdown for AND / OR (exact in 3VL).
    if ((a.kind == RexKind::And || a.kind == RexKind::Or) &&
        !a.args.empty() && a.args.size() <= 32) {
      std::vector<RexId> negatedArgs;
      negatedArgs.reserve(a.args.size());
      for (const RexId sub : a.args) {
        RexNode neg;
        neg.kind = RexKind::Not;
        neg.text = "NOT";
        neg.args = {sub};
        neg.sqlType = cur.sqlType;
        neg.origin = cur.origin;
        negatedArgs.push_back(add(std::move(neg)));
      }
      RexNode dm;
      dm.kind = (a.kind == RexKind::And) ? RexKind::Or : RexKind::And;
      dm.args = std::move(negatedArgs);
      dm.sqlType = cur.sqlType;
      dm.origin = cur.origin;
      return simplify(add(std::move(dm)), ctx, depth + 1);
    }
    RexNode rebuilt = cur;
    rebuilt.args = {arg};
    return add(std::move(rebuilt));
  }

  case RexKind::Unary: {
    if (cur.args.size() != 1)
      return id;
    const RexId arg = simplify(cur.args.front(), childCtx, depth + 1);
    const auto &a = get(arg);
    if (cur.text == "+" && (a.kind == RexKind::Int64 || a.kind == RexKind::Double))
      return arg;
    if (cur.text == "-" && a.kind == RexKind::Int64 &&
        a.intValue > (std::numeric_limits<std::int64_t>::min)())
      return makeInt(-a.intValue);
    RexNode rebuilt = cur;
    rebuilt.args = {arg};
    return add(std::move(rebuilt));
  }

  case RexKind::Binary: {
    if (cur.args.size() != 2)
      return id;
    RexId lhs = simplify(cur.args[0], ctx, depth + 1);
    RexId rhs = simplify(cur.args[1], ctx, depth + 1);
    std::string op = cur.text;
    const auto &l0 = get(lhs);
    const auto &r0 = get(rhs);

    // SQL three-valued null propagation on strict arithmetic and comparisons
    if (l0.kind == RexKind::Null || r0.kind == RexKind::Null) {
      if (op == "+" || op == "-" || op == "*" || op == "/" || isComparisonOp(op))
        return makeNull();
    }

    if (l0.kind == RexKind::Int64 && r0.kind == RexKind::Int64) {
      std::int64_t folded = 0;
      if (op == "+" && safeAddInt64(l0.intValue, r0.intValue, folded))
        return makeInt(folded);
      if (op == "-" && safeSubInt64(l0.intValue, r0.intValue, folded))
        return makeInt(folded);
      if (op == "*" && safeMulInt64(l0.intValue, r0.intValue, folded))
        return makeInt(folded);
      if (op == "/" && r0.intValue != 0 &&
          !(l0.intValue == (std::numeric_limits<std::int64_t>::min)() && r0.intValue == -1))
        return makeInt(l0.intValue / r0.intValue);
      if (op == "=") return makeBool(l0.intValue == r0.intValue);
      if (op == "<>") return makeBool(l0.intValue != r0.intValue);
      if (op == "<") return makeBool(l0.intValue < r0.intValue);
      if (op == "<=") return makeBool(l0.intValue <= r0.intValue);
      if (op == ">") return makeBool(l0.intValue > r0.intValue);
      if (op == ">=") return makeBool(l0.intValue >= r0.intValue);
    }

    if (l0.kind == RexKind::String && r0.kind == RexKind::String) {
      if (op == "=") return makeBool(l0.text == r0.text);
      if (op == "<>") return makeBool(l0.text != r0.text);
      if (op == "<") return makeBool(l0.text < r0.text);
      if (op == "<=") return makeBool(l0.text <= r0.text);
      if (op == ">") return makeBool(l0.text > r0.text);
      if (op == ">=") return makeBool(l0.text >= r0.text);
    }

    if (l0.kind == RexKind::Boolean && r0.kind == RexKind::Boolean) {
      if (op == "=") return makeBool(l0.boolValue == r0.boolValue);
      if (op == "<>") return makeBool(l0.boolValue != r0.boolValue);
    }

    // Pass 3a: Canonicalize Literal op Expr -> Expr flip(op) Literal.
    if (isComparisonOp(op) && isSimpleLiteral(l0) && !isSimpleLiteral(r0)) {
      std::swap(lhs, rhs);
      op = flipComparisonOp(op);
    }

    const RexNode l = get(lhs);
    const RexNode r = get(rhs);

    // Pass 3b: Integer arithmetic transposition for Sargable predicates (strict TypeFamily::Integer).
    if (isComparisonOp(op) && r.kind == RexKind::Int64) {
      if (l.kind == RexKind::Binary && l.args.size() == 2) {
        const RexNode ll = get(l.args[0]);
        const RexNode lr = get(l.args[1]);
        std::int64_t newK = 0;
        if (l.text == "+" && lr.kind == RexKind::Int64 &&
            isIntegerInputRex(*this, l.args[0], ctx) &&
            safeSubInt64(r.intValue, lr.intValue, newK)) {
          RexNode cmp = cur;
          cmp.text = op;
          cmp.args = {l.args[0], makeInt(newK)};
          return add(std::move(cmp));
        }
        if (l.text == "+" && ll.kind == RexKind::Int64 &&
            isIntegerInputRex(*this, l.args[1], ctx) &&
            safeSubInt64(r.intValue, ll.intValue, newK)) {
          RexNode cmp = cur;
          cmp.text = op;
          cmp.args = {l.args[1], makeInt(newK)};
          return add(std::move(cmp));
        }
        if (l.text == "-" && lr.kind == RexKind::Int64 &&
            isIntegerInputRex(*this, l.args[0], ctx) &&
            safeAddInt64(r.intValue, lr.intValue, newK)) {
          RexNode cmp = cur;
          cmp.text = op;
          cmp.args = {l.args[0], makeInt(newK)};
          return add(std::move(cmp));
        }
        if (l.text == "-" && ll.kind == RexKind::Int64 &&
            isIntegerInputRex(*this, l.args[1], ctx) &&
            safeSubInt64(ll.intValue, r.intValue, newK)) {
          RexNode cmp = cur;
          cmp.text = flipComparisonOp(op);
          cmp.args = {l.args[1], makeInt(newK)};
          return add(std::move(cmp));
        }
      } else if (l.kind == RexKind::Unary && l.text == "-" && l.args.size() == 1 &&
                 isIntegerInputRex(*this, l.args[0], ctx) &&
                 r.intValue > (std::numeric_limits<std::int64_t>::min)()) {
        RexNode cmp = cur;
        cmp.text = flipComparisonOp(op);
        cmp.args = {l.args[0], makeInt(-r.intValue)};
        return add(std::move(cmp));
      }
    }

    // Pass 3c: Calendar-safe YEAR(col) = Y and DATE(col) = 'YYYY-MM-DD' half-open ranges.
    if (op == "=" && l.kind == RexKind::Call && l.args.size() == 1 &&
        isDateOrTimestampInputRex(*this, l.args[0], ctx)) {
      const RexId colId = l.args[0];
      if (l.text == "YEAR" && r.kind == RexKind::Int64 &&
          r.intValue >= 1 && r.intValue <= 9998) {
        const std::string startStr = formatIsoDate(static_cast<int>(r.intValue), 1, 1);
        const std::string endStr = formatIsoDate(static_cast<int>(r.intValue + 1), 1, 1);
        RexNode loCmp;
        loCmp.kind = RexKind::Binary;
        loCmp.text = ">=";
        loCmp.args = {colId, makeString(startStr)};
        loCmp.sqlType = cur.sqlType;
        loCmp.origin = cur.origin;
        const RexId loId = add(std::move(loCmp));
        RexNode hiCmp;
        hiCmp.kind = RexKind::Binary;
        hiCmp.text = "<";
        hiCmp.args = {colId, makeString(endStr)};
        hiCmp.sqlType = cur.sqlType;
        hiCmp.origin = cur.origin;
        const RexId hiId = add(std::move(hiCmp));
        RexNode conj;
        conj.kind = RexKind::And;
        conj.args = {loId, hiId};
        conj.sqlType = cur.sqlType;
        conj.origin = cur.origin;
        return add(std::move(conj));
      }
      if (l.text == "DATE" && r.kind == RexKind::String) {
        int y = 0, m = 0, d = 0;
        if (parseIsoDate(r.text, y, m, d)) {
          const std::string endStr = nextIsoDate(y, m, d);
          RexNode loCmp;
          loCmp.kind = RexKind::Binary;
          loCmp.text = ">=";
          loCmp.args = {colId, makeString(r.text)};
          loCmp.sqlType = cur.sqlType;
          loCmp.origin = cur.origin;
          const RexId loId = add(std::move(loCmp));
          RexNode hiCmp;
          hiCmp.kind = RexKind::Binary;
          hiCmp.text = "<";
          hiCmp.args = {colId, makeString(endStr)};
          hiCmp.sqlType = cur.sqlType;
          hiCmp.origin = cur.origin;
          const RexId hiId = add(std::move(hiCmp));
          RexNode conj;
          conj.kind = RexKind::And;
          conj.args = {loId, hiId};
          conj.sqlType = cur.sqlType;
          conj.origin = cur.origin;
          return add(std::move(conj));
        }
      }
    }

    RexNode rebuilt = cur;
    rebuilt.text = std::move(op);
    rebuilt.args = {lhs, rhs};
    return add(std::move(rebuilt));
  }

  case RexKind::InList: {
    if (cur.args.size() < 2)
      return makeBool(false);
    const RexId lhs = simplify(cur.args[0], ctx, depth + 1);
    if (get(lhs).kind == RexKind::Null)
      return makeNull();
    std::vector<RexId> cands;
    bool sawNull = false;
    for (std::size_t i = 1; i < cur.args.size(); ++i) {
      const RexId s = simplify(cur.args[i], ctx, depth + 1);
      if (get(s).kind == RexKind::Null) {
        sawNull = true;
        continue;
      }
      bool dup = false;
      for (const RexId existing : cands) {
        if (structurallyEqual(existing, s)) {
          dup = true;
          break;
        }
      }
      if (!dup)
        cands.push_back(s);
    }
    if (cands.empty())
      return sawNull ? makeNull() : makeBool(false);
    if (cands.size() == 1 && !sawNull) {
      RexNode eq;
      eq.kind = RexKind::Binary;
      eq.text = "=";
      eq.args = {lhs, cands.front()};
      eq.sqlType = cur.sqlType;
      eq.origin = cur.origin;
      return simplify(add(std::move(eq)), ctx, depth + 1);
    }
    std::vector<RexId> newArgs;
    newArgs.reserve(1 + cands.size() + (sawNull ? 1 : 0));
    newArgs.push_back(lhs);
    newArgs.insert(newArgs.end(), cands.begin(), cands.end());
    if (sawNull)
      newArgs.push_back(makeNull());
    RexNode rebuilt = cur;
    rebuilt.args = std::move(newArgs);
    return add(std::move(rebuilt));
  }

  case RexKind::And: {
    std::vector<RexId> terms;
    bool sawNull = false;
    auto pushAndTerm = [&](RexId t) {
      const auto &tn = get(t);
      if (tn.kind == RexKind::Boolean) {
        if (!tn.boolValue)
          return false; // Short-circuit FALSE
        return true;      // Drop TRUE
      }
      if (tn.kind == RexKind::Null) {
        sawNull = true;
        return true;
      }
      for (const RexId existing : terms) {
        if (structurallyEqual(existing, t))
          return true;
      }
      terms.push_back(t);
      return true;
    };
    for (const RexId rawArg : cur.args) {
      const RexId sArg = simplify(rawArg, ctx, depth + 1);
      const auto &sn = get(sArg);
      if (sn.kind == RexKind::And) {
        for (const RexId nested : sn.args) {
          if (!pushAndTerm(nested))
            return makeBool(false);
        }
      } else {
        if (!pushAndTerm(sArg))
          return makeBool(false);
      }
    }

    // Pass 4: Absorption in AND: A AND (A OR B) -> A.
    for (std::size_t i = 0; i < terms.size();) {
      const auto &tn = get(terms[i]);
      bool absorbed = false;
      if (tn.kind == RexKind::Or && !containsModelRef(terms[i])) {
        for (const RexId sub : tn.args) {
          for (std::size_t j = 0; j < terms.size(); ++j) {
            if (j != i && structurallyEqual(sub, terms[j])) {
              absorbed = true;
              break;
            }
          }
          if (absorbed)
            break;
        }
      }
      if (absorbed)
        terms.erase(terms.begin() + static_cast<std::ptrdiff_t>(i));
      else
        ++i;
    }

    for (const RexId t : terms) {
      const auto &tn = get(t);
      if (tn.kind == RexKind::Not && tn.args.size() == 1) {
        for (const RexId other : terms) {
          if (structurallyEqual(other, tn.args.front())) {
            const auto &on = get(other);
            if (on.kind == RexKind::Boolean || on.kind == RexKind::IsNull ||
                on.kind == RexKind::IsNotNull)
              return makeBool(false);
          }
        }
      }
    }

    // Pass 5a: Constant equality propagation across conjuncts (skipNullTests = true).
    if (terms.size() >= 2 && !sawNull) {
      std::size_t maxOrd = 0;
      bool hasEq = false;
      for (const RexId t : terms) {
        const auto &tn = get(t);
        if (tn.kind == RexKind::Binary && tn.text == "=" && tn.args.size() == 2 &&
            get(tn.args[0]).kind == RexKind::InputRef && isSimpleLiteral(get(tn.args[1]))) {
          maxOrd = (std::max)(maxOrd, get(tn.args[0]).inputOrdinal);
          hasEq = true;
        }
      }
      if (hasEq && maxOrd < 256) {
        std::vector<RexId> replacements(maxOrd + 1, 0);
        bool conflictEq = false;
        for (const RexId t : terms) {
          const auto &tn = get(t);
          if (tn.kind == RexKind::Binary && tn.text == "=" && tn.args.size() == 2 &&
              get(tn.args[0]).kind == RexKind::InputRef && isSimpleLiteral(get(tn.args[1]))) {
            const std::size_t ord = get(tn.args[0]).inputOrdinal;
            if (replacements[ord] == 0) {
              replacements[ord] = tn.args[1];
            } else if (!structurallyEqual(replacements[ord], tn.args[1])) {
              conflictEq = true;
            }
          }
        }
        if (conflictEq && std::none_of(terms.begin(), terms.end(), [&](RexId t) {
              const auto &tn = get(t);
              return tn.kind == RexKind::Binary && tn.text == "=" && tn.args.size() == 2 &&
                     get(tn.args[0]).kind == RexKind::InputRef &&
                     get(tn.args[1]).kind == RexKind::Double;
            })) {
          // Contradictory equality on exact Int64/String/Boolean literal for known-non-null input.
          for (const RexId t : terms) {
            const auto &tn = get(t);
            if (tn.kind == RexKind::Binary && tn.text == "=" && tn.args.size() == 2 &&
                get(tn.args[0]).kind == RexKind::InputRef) {
              const std::size_t ord = get(tn.args[0]).inputOrdinal;
              const RexId r1 = replacements[ord];
              const RexId r2 = tn.args[1];
              if (r1 != 0 && r2 != r1 && !structurallyEqual(r1, r2) &&
                  get(r1).kind == get(r2).kind && get(r1).kind != RexKind::Double) {
                if (ctx.unknownAsFalse || isKnownNotNullRex(*this, tn.args[0], ctx))
                  return makeBool(false);
              }
            }
          }
        }
        bool anyPropagated = false;
        std::vector<RexId> updatedTerms;
        for (std::size_t i = 0; i < terms.size(); ++i) {
          const RexId t = terms[i];
          const auto &tn = get(t);
          // Leave the defining `col = literal` conjunct intact; propagate into other terms.
          if (tn.kind == RexKind::Binary && tn.text == "=" && tn.args.size() == 2 &&
              get(tn.args[0]).kind == RexKind::InputRef && isSimpleLiteral(get(tn.args[1])) &&
              structurallyEqual(replacements[get(tn.args[0]).inputOrdinal], tn.args[1])) {
            updatedTerms.push_back(t);
            continue;
          }
          const RexId sub = substituteInputs(t, replacements, /*skipNullTests=*/true, 0);
          if (sub != t) {
            anyPropagated = true;
            const RexId sSub = simplify(sub, ctx, depth + 1);
            const auto &sn = get(sSub);
            if (sn.kind == RexKind::Boolean && !sn.boolValue) {
              if (ctx.unknownAsFalse || isKnownNotNullRex(*this, t, ctx))
                return makeBool(false);
              updatedTerms.push_back(t);
              continue;
            }
            if (!(sn.kind == RexKind::Boolean && sn.boolValue))
              updatedTerms.push_back(sSub);
          } else {
            updatedTerms.push_back(t);
          }
        }
        if (anyPropagated) {
          terms.clear();
          for (const RexId ut : updatedTerms) {
            if (!pushAndTerm(ut))
              return makeBool(false);
          }
        }
      }
    }

    // Pass 5b: Exact Int64 RangeSet reduction per InputRef.
    if (terms.size() >= 2 && !sawNull) {
      struct IntRangeState {
        std::size_t ord = 0;
        RexId sampleRef = 0;
        bool hasLo = false;
        std::int64_t lo = 0;
        bool hasHi = false;
        std::int64_t hi = 0;
        std::vector<std::int64_t> excluded;
        std::optional<std::vector<std::int64_t>> inValues;
        std::vector<std::size_t> consumedIndices;
      };
      std::vector<IntRangeState> states;
      auto getState = [&](std::size_t ord, RexId refId) -> IntRangeState & {
        for (auto &st : states) {
          if (st.ord == ord)
            return st;
        }
        states.push_back(IntRangeState{ord, refId, false, 0, false, 0, {}, std::nullopt, {}});
        return states.back();
      };
      for (std::size_t i = 0; i < terms.size(); ++i) {
        const auto &tn = get(terms[i]);
        if (tn.kind == RexKind::Binary && tn.args.size() == 2 &&
            get(tn.args[0]).kind == RexKind::InputRef &&
            isIntegerInputRex(*this, tn.args[0], ctx) &&
            get(tn.args[1]).kind == RexKind::Int64) {
          const std::size_t ord = get(tn.args[0]).inputOrdinal;
          const std::int64_t k = get(tn.args[1]).intValue;
          if (tn.text == "=" || tn.text == "<>" || tn.text == "<" ||
              tn.text == "<=" || tn.text == ">" || tn.text == ">=") {
            auto &st = getState(ord, tn.args[0]);
            st.consumedIndices.push_back(i);
            if (tn.text == "=") {
              st.lo = st.hasLo ? (std::max)(st.lo, k) : k;
              st.hasLo = true;
              st.hi = st.hasHi ? (std::min)(st.hi, k) : k;
              st.hasHi = true;
            } else if (tn.text == ">=") {
              st.lo = st.hasLo ? (std::max)(st.lo, k) : k;
              st.hasLo = true;
            } else if (tn.text == ">") {
              if (k == (std::numeric_limits<std::int64_t>::max)()) {
                if (ctx.unknownAsFalse || isKnownNotNullRex(*this, tn.args[0], ctx))
                  return makeBool(false);
                continue;
              }
              st.lo = st.hasLo ? (std::max)(st.lo, k + 1) : (k + 1);
              st.hasLo = true;
            } else if (tn.text == "<=") {
              st.hi = st.hasHi ? (std::min)(st.hi, k) : k;
              st.hasHi = true;
            } else if (tn.text == "<") {
              if (k == (std::numeric_limits<std::int64_t>::min)()) {
                if (ctx.unknownAsFalse || isKnownNotNullRex(*this, tn.args[0], ctx))
                  return makeBool(false);
                continue;
              }
              st.hi = st.hasHi ? (std::min)(st.hi, k - 1) : (k - 1);
              st.hasHi = true;
            } else if (tn.text == "<>") {
              st.excluded.push_back(k);
            }
          }
        } else if (tn.kind == RexKind::InList && tn.args.size() >= 2 &&
                   get(tn.args[0]).kind == RexKind::InputRef &&
                   isIntegerInputRex(*this, tn.args[0], ctx)) {
          bool allInt = true;
          std::vector<std::int64_t> vals;
          vals.reserve(tn.args.size() - 1);
          for (std::size_t j = 1; j < tn.args.size(); ++j) {
            if (get(tn.args[j]).kind != RexKind::Int64) {
              allInt = false;
              break;
            }
            vals.push_back(get(tn.args[j]).intValue);
          }
          if (allInt) {
            auto &st = getState(get(tn.args[0]).inputOrdinal, tn.args[0]);
            st.consumedIndices.push_back(i);
            if (!st.inValues) {
              st.inValues = std::move(vals);
            } else {
              std::vector<std::int64_t> inter;
              for (const std::int64_t v : *st.inValues) {
                if (std::find(vals.begin(), vals.end(), v) != vals.end() &&
                    std::find(inter.begin(), inter.end(), v) == inter.end())
                  inter.push_back(v);
              }
              st.inValues = std::move(inter);
            }
          }
        }
      }

      std::vector<bool> dropIdx(terms.size(), false);
      std::vector<RexId> replacementTerms;
      bool rangeModified = false;
      for (auto &st : states) {
        if (st.consumedIndices.size() < 2)
          continue;
        if (st.hasLo && st.hasHi && st.lo > st.hi) {
          if (ctx.unknownAsFalse || isKnownNotNullRex(*this, st.sampleRef, ctx))
            return makeBool(false);
          continue;
        }
        if (st.inValues) {
          std::vector<std::int64_t> surviving;
          for (const std::int64_t v : *st.inValues) {
            if (st.hasLo && v < st.lo)
              continue;
            if (st.hasHi && v > st.hi)
              continue;
            if (std::find(st.excluded.begin(), st.excluded.end(), v) != st.excluded.end())
              continue;
            if (std::find(surviving.begin(), surviving.end(), v) == surviving.end())
              surviving.push_back(v);
          }
          if (surviving.empty()) {
            if (ctx.unknownAsFalse || isKnownNotNullRex(*this, st.sampleRef, ctx))
              return makeBool(false);
            continue;
          }
          rangeModified = true;
          for (const std::size_t idx : st.consumedIndices)
            dropIdx[idx] = true;
          if (surviving.size() == 1) {
            RexNode eq;
            eq.kind = RexKind::Binary;
            eq.text = "=";
            eq.args = {st.sampleRef, makeInt(surviving.front())};
            eq.sqlType = cur.sqlType;
            eq.origin = cur.origin;
            replacementTerms.push_back(add(std::move(eq)));
          } else {
            RexNode list;
            list.kind = RexKind::InList;
            list.args.push_back(st.sampleRef);
            for (const std::int64_t v : surviving)
              list.args.push_back(makeInt(v));
            list.sqlType = cur.sqlType;
            list.origin = cur.origin;
            replacementTerms.push_back(add(std::move(list)));
          }
          continue;
        }

        // Tighten continuous integer bounds & exclusions.
        if (st.hasLo && st.hasHi && st.lo == st.hi) {
          if (std::find(st.excluded.begin(), st.excluded.end(), st.lo) != st.excluded.end()) {
            if (ctx.unknownAsFalse || isKnownNotNullRex(*this, st.sampleRef, ctx))
              return makeBool(false);
            continue;
          }
          rangeModified = true;
          for (const std::size_t idx : st.consumedIndices)
            dropIdx[idx] = true;
          RexNode eq;
          eq.kind = RexKind::Binary;
          eq.text = "=";
          eq.args = {st.sampleRef, makeInt(st.lo)};
          eq.sqlType = cur.sqlType;
          eq.origin = cur.origin;
          replacementTerms.push_back(add(std::move(eq)));
          continue;
        }

        rangeModified = true;
        for (const std::size_t idx : st.consumedIndices)
          dropIdx[idx] = true;
        if (st.hasLo) {
          RexNode cmp;
          cmp.kind = RexKind::Binary;
          cmp.text = ">=";
          cmp.args = {st.sampleRef, makeInt(st.lo)};
          cmp.sqlType = cur.sqlType;
          cmp.origin = cur.origin;
          replacementTerms.push_back(add(std::move(cmp)));
        }
        if (st.hasHi) {
          RexNode cmp;
          cmp.kind = RexKind::Binary;
          cmp.text = "<=";
          cmp.args = {st.sampleRef, makeInt(st.hi)};
          cmp.sqlType = cur.sqlType;
          cmp.origin = cur.origin;
          replacementTerms.push_back(add(std::move(cmp)));
        }
        std::sort(st.excluded.begin(), st.excluded.end());
        st.excluded.erase(std::unique(st.excluded.begin(), st.excluded.end()), st.excluded.end());
        for (const std::int64_t ex : st.excluded) {
          if ((st.hasLo && ex < st.lo) || (st.hasHi && ex > st.hi))
            continue;
          RexNode cmp;
          cmp.kind = RexKind::Binary;
          cmp.text = "<>";
          cmp.args = {st.sampleRef, makeInt(ex)};
          cmp.sqlType = cur.sqlType;
          cmp.origin = cur.origin;
          replacementTerms.push_back(add(std::move(cmp)));
        }
      }
      if (rangeModified) {
        std::vector<RexId> nextTerms;
        for (std::size_t i = 0; i < terms.size(); ++i) {
          if (!dropIdx[i])
            nextTerms.push_back(terms[i]);
        }
        nextTerms.insert(nextTerms.end(), replacementTerms.begin(), replacementTerms.end());
        terms = std::move(nextTerms);
      }
    }

    if (sawNull)
      terms.push_back(makeNull());
    if (terms.empty())
      return makeBool(true);
    if (terms.size() == 1)
      return terms.front();
    RexNode rebuilt = cur;
    rebuilt.args = std::move(terms);
    return add(std::move(rebuilt));
  }

  case RexKind::Or: {
    std::vector<RexId> terms;
    bool sawNull = false;
    auto pushOrTerm = [&](RexId t) {
      const auto &tn = get(t);
      if (tn.kind == RexKind::Boolean) {
        if (tn.boolValue)
          return false; // Short-circuit TRUE
        return true;      // Drop FALSE
      }
      if (tn.kind == RexKind::Null) {
        sawNull = true;
        return true;
      }
      for (const RexId existing : terms) {
        if (structurallyEqual(existing, t))
          return true;
      }
      terms.push_back(t);
      return true;
    };
    for (const RexId rawArg : cur.args) {
      const RexId sArg = simplify(rawArg, ctx, depth + 1);
      const auto &sn = get(sArg);
      if (sn.kind == RexKind::Or) {
        for (const RexId nested : sn.args) {
          if (!pushOrTerm(nested))
            return makeBool(true);
        }
      } else {
        if (!pushOrTerm(sArg))
          return makeBool(true);
      }
    }

    // Pass 4: Absorption in OR: A OR (A AND B) -> A.
    for (std::size_t i = 0; i < terms.size();) {
      const auto &tn = get(terms[i]);
      bool absorbed = false;
      if (tn.kind == RexKind::And && !containsModelRef(terms[i])) {
        for (const RexId sub : tn.args) {
          for (std::size_t j = 0; j < terms.size(); ++j) {
            if (j != i && structurallyEqual(sub, terms[j])) {
              absorbed = true;
              break;
            }
          }
          if (absorbed)
            break;
        }
      }
      if (absorbed)
        terms.erase(terms.begin() + static_cast<std::ptrdiff_t>(i));
      else
        ++i;
    }

    // Pass 4: Common factor extraction: (A AND B) OR (A AND C) -> A AND (B OR C).
    if (!sawNull && terms.size() >= 2 &&
        std::all_of(terms.begin(), terms.end(), [&](RexId t) {
          return get(t).kind == RexKind::And && !containsModelRef(t);
        })) {
      std::vector<RexId> firstConjuncts;
      collectConjuncts(terms.front(), firstConjuncts);
      std::vector<RexId> commonFactors;
      for (const RexId fc : firstConjuncts) {
        bool inAll = true;
        for (std::size_t i = 1; i < terms.size(); ++i) {
          std::vector<RexId> ci;
          collectConjuncts(terms[i], ci);
          if (std::none_of(ci.begin(), ci.end(), [&](RexId x) {
                return structurallyEqual(x, fc);
              })) {
            inAll = false;
            break;
          }
        }
        if (inAll && std::none_of(commonFactors.begin(), commonFactors.end(), [&](RexId x) {
              return structurallyEqual(x, fc);
            }))
          commonFactors.push_back(fc);
      }
      if (!commonFactors.empty()) {
        std::vector<RexId> remainderDisjuncts;
        remainderDisjuncts.reserve(terms.size());
        for (const RexId t : terms) {
          std::vector<RexId> ci;
          collectConjuncts(t, ci);
          std::vector<RexId> rem;
          for (const RexId x : ci) {
            if (std::none_of(commonFactors.begin(), commonFactors.end(), [&](RexId cf) {
                  return structurallyEqual(x, cf);
                }))
              rem.push_back(x);
          }
          if (rem.empty()) {
            remainderDisjuncts.push_back(makeBool(true));
          } else if (rem.size() == 1) {
            remainderDisjuncts.push_back(rem.front());
          } else {
            RexNode andR;
            andR.kind = RexKind::And;
            andR.args = std::move(rem);
            andR.sqlType = cur.sqlType;
            andR.origin = cur.origin;
            remainderDisjuncts.push_back(add(std::move(andR)));
          }
        }
        RexNode innerOr;
        innerOr.kind = RexKind::Or;
        innerOr.args = std::move(remainderDisjuncts);
        innerOr.sqlType = cur.sqlType;
        innerOr.origin = cur.origin;
        const RexId innerOrId = simplify(add(std::move(innerOr)), ctx, depth + 1);
        std::vector<RexId> outAnd = commonFactors;
        outAnd.push_back(innerOrId);
        RexNode factored;
        factored.kind = RexKind::And;
        factored.args = std::move(outAnd);
        factored.sqlType = cur.sqlType;
        factored.origin = cur.origin;
        return simplify(add(std::move(factored)), ctx, depth + 1);
      }
    }

    // Pass 4: Merge `col = c1 OR col = c2 ...` (and existing `col IN (...)`) -> `col IN (c1, c2, ...)`.
    if (!sawNull && terms.size() >= 2) {
      auto extractColSimpleLiterals = [&](RexId tid, RexId &colOut, std::vector<RexId> &valsOut) -> bool {
        const auto &tn = get(tid);
        if (tn.kind == RexKind::Binary && tn.text == "=" && tn.args.size() == 2 &&
            get(tn.args[0]).kind == RexKind::InputRef && isSimpleLiteral(get(tn.args[1]))) {
          colOut = tn.args[0];
          valsOut.push_back(tn.args[1]);
          return true;
        }
        if (tn.kind == RexKind::InList && tn.args.size() >= 2 &&
            get(tn.args[0]).kind == RexKind::InputRef) {
          for (std::size_t k = 1; k < tn.args.size(); ++k) {
            if (!isSimpleLiteral(get(tn.args[k])))
              return false;
          }
          colOut = tn.args[0];
          valsOut.insert(valsOut.end(), tn.args.begin() + 1, tn.args.end());
          return true;
        }
        return false;
      };
      std::vector<bool> merged(terms.size(), false);
      std::vector<RexId> rebuiltTerms;
      bool didMerge = false;
      for (std::size_t i = 0; i < terms.size(); ++i) {
        if (merged[i])
          continue;
        RexId targetCol = 0;
        std::vector<RexId> values;
        if (extractColSimpleLiterals(terms[i], targetCol, values)) {
          std::vector<std::size_t> groupIdx = {i};
          for (std::size_t j = i + 1; j < terms.size(); ++j) {
            if (merged[j])
              continue;
            RexId otherCol = 0;
            std::vector<RexId> otherVals;
            if (extractColSimpleLiterals(terms[j], otherCol, otherVals) &&
                structurallyEqual(otherCol, targetCol)) {
              values.insert(values.end(), otherVals.begin(), otherVals.end());
              groupIdx.push_back(j);
            }
          }
          if (groupIdx.size() >= 2) {
            for (const std::size_t idx : groupIdx)
              merged[idx] = true;
            RexNode list;
            list.kind = RexKind::InList;
            list.args.push_back(targetCol);
            list.args.insert(list.args.end(), values.begin(), values.end());
            list.sqlType = cur.sqlType;
            list.origin = cur.origin;
            rebuiltTerms.push_back(simplify(add(std::move(list)), ctx, depth + 1));
            didMerge = true;
            continue;
          }
        }
        rebuiltTerms.push_back(terms[i]);
      }
      if (didMerge)
        terms = std::move(rebuiltTerms);
    }

    if (sawNull)
      terms.push_back(makeNull());
    if (terms.empty())
      return makeBool(false);
    if (terms.size() == 1)
      return terms.front();
    RexNode rebuilt = cur;
    rebuilt.args = std::move(terms);
    return add(std::move(rebuilt));
  }

  case RexKind::Case: {
    if (cur.args.size() < 2)
      return id;
    const std::size_t pairCount = cur.args.size() / 2;
    const bool hasElse = (cur.args.size() % 2) == 1;
    const RexId elseVal = hasElse ? simplify(cur.args.back(), ctx, depth + 1) : makeNull();
    std::vector<RexId> surviving;
    for (std::size_t i = 0; i < pairCount; ++i) {
      const RexId cond = simplify(cur.args[i * 2], ctx, depth + 1);
      const RexId val = simplify(cur.args[i * 2 + 1], ctx, depth + 1);
      const auto &cn = get(cond);
      if (cn.kind == RexKind::Boolean) {
        if (cn.boolValue) {
          if (surviving.empty())
            return val;
          surviving.push_back(cond);
          surviving.push_back(val);
          RexNode rebuilt = cur;
          rebuilt.args = std::move(surviving);
          return add(std::move(rebuilt));
        }
        continue; // Drop impossible WHEN FALSE
      }
      if (cn.kind == RexKind::Null)
        continue; // Drop WHEN NULL
      surviving.push_back(cond);
      surviving.push_back(val);
    }
    if (surviving.empty())
      return elseVal;
    surviving.push_back(elseVal);
    RexNode rebuilt = cur;
    rebuilt.args = std::move(surviving);
    return add(std::move(rebuilt));
  }

  case RexKind::Call: {
    std::vector<RexId> sArgs;
    sArgs.reserve(cur.args.size());
    for (const RexId a : cur.args)
      sArgs.push_back(simplify(a, ctx, depth + 1));
    if (cur.text == "COALESCE") {
      auto safeToDrop = [&](auto &self, RexId x, std::size_t d) -> bool {
        if (x == 0 || x >= nodes.size() || d > 24)
          return false;
        const auto &xn = get(x);
        if (xn.kind == RexKind::Null || isSimpleLiteral(xn) || xn.kind == RexKind::InputRef)
          return true;
        if (xn.kind == RexKind::Binary && xn.text != "/" && xn.args.size() == 2)
          return self(self, xn.args[0], d + 1) && self(self, xn.args[1], d + 1);
        return false;
      };
      std::vector<RexId> nonNullArgs;
      for (std::size_t i = 0; i < sArgs.size(); ++i) {
        const RexId a = sArgs[i];
        const auto &an = get(a);
        if (an.kind == RexKind::Null)
          continue;
        if (isKnownNotNullRex(*this, a, ctx)) {
          bool trailingSafe = true;
          for (std::size_t j = i + 1; j < sArgs.size(); ++j) {
            if (!safeToDrop(safeToDrop, sArgs[j], 0)) {
              trailingSafe = false;
              break;
            }
          }
          if (!trailingSafe) {
            nonNullArgs = sArgs;
            break;
          }
          if (nonNullArgs.empty())
            return a;
          nonNullArgs.push_back(a);
          break;
        }
        nonNullArgs.push_back(a);
      }
      if (nonNullArgs.empty())
        return makeNull();
      if (nonNullArgs.size() == 1)
        return nonNullArgs.front();
      RexNode rebuilt = cur;
      rebuilt.args = std::move(nonNullArgs);
      return add(std::move(rebuilt));
    }
    RexNode rebuilt = cur;
    rebuilt.args = std::move(sArgs);
    return add(std::move(rebuilt));
  }

  case RexKind::Cast: {
    if (cur.args.size() != 1)
      return id;
    RexNode rebuilt = cur;
    rebuilt.args = {simplify(cur.args.front(), ctx, depth + 1)};
    return add(std::move(rebuilt));
  }
  }
  return id;
}

std::string RexArena::renderSql(
    RexId id, const OptimizerDialectPolicy &policy,
    const std::function<std::string(std::size_t)> &resolveInput,
    const std::function<std::string(ExpressionRef)> &renderModelFallback) const {
  if (id == 0 || id >= nodes.size())
    return "NULL";
  const auto &n = nodes[id];
  switch (n.kind) {
  case RexKind::Null:
    return "NULL";
  case RexKind::Boolean:
    if (policy.supportsBooleanLiterals)
      return n.boolValue ? "TRUE" : "FALSE";
    return n.boolValue ? "(1 = 1)" : "(1 = 0)";
  case RexKind::Int64:
    return n.text.empty() ? std::to_string(n.intValue) : n.text;
  case RexKind::Double:
    if (!n.text.empty())
      return n.text;
    {
      std::ostringstream ss;
      ss << n.doubleValue;
      return ss.str();
    }
  case RexKind::String:
    return escapeSqlString(n.text);
  case RexKind::InputRef:
    return resolveInput ? resolveInput(n.inputOrdinal)
                        : policy.quoteIdentifier(n.column ? n.column->name : "col");
  case RexKind::ModelRef:
    return renderModelFallback ? renderModelFallback(n.modelRef) : "NULL";
  case RexKind::Unary:
    if (n.args.size() != 1)
      return "NULL";
    return "(" + n.text + " " +
           renderSql(n.args[0], policy, resolveInput, renderModelFallback) + ")";
  case RexKind::Not:
    if (n.args.size() != 1)
      return "NULL";
    return "(NOT " + renderSql(n.args[0], policy, resolveInput, renderModelFallback) + ")";
  case RexKind::IsNull:
    if (n.args.size() != 1)
      return "NULL";
    return "(" + renderSql(n.args[0], policy, resolveInput, renderModelFallback) + " IS NULL)";
  case RexKind::IsNotNull:
    if (n.args.size() != 1)
      return "NULL";
    return "(" + renderSql(n.args[0], policy, resolveInput, renderModelFallback) + " IS NOT NULL)";
  case RexKind::Binary:
    if (n.args.size() != 2)
      return "NULL";
    return "(" + renderSql(n.args[0], policy, resolveInput, renderModelFallback) +
           " " + n.text + " " +
           renderSql(n.args[1], policy, resolveInput, renderModelFallback) + ")";
  case RexKind::And:
  case RexKind::Or: {
    if (n.args.empty())
      return n.kind == RexKind::And ? (policy.supportsBooleanLiterals ? "TRUE" : "(1 = 1)")
                                    : (policy.supportsBooleanLiterals ? "FALSE" : "(1 = 0)");
    const char *sep = (n.kind == RexKind::And) ? " AND " : " OR ";
    std::string out = "(";
    for (std::size_t i = 0; i < n.args.size(); ++i) {
      if (i)
        out += sep;
      out += renderSql(n.args[i], policy, resolveInput, renderModelFallback);
    }
    out.push_back(')');
    return out;
  }
  case RexKind::Call: {
    std::string fn = n.text;
    if (fn == "CHAR_LENGTH" && policy.profile.dialect == compiler::Dialect::SQLServer)
      fn = "LEN";
    else if (fn == "CHAR_LENGTH" &&
             (policy.profile.dialect == compiler::Dialect::Oracle ||
              policy.profile.dialect == compiler::Dialect::SQLite))
      fn = "LENGTH";
    std::string out = fn + "(";
    for (std::size_t i = 0; i < n.args.size(); ++i) {
      if (i)
        out += ", ";
      out += renderSql(n.args[i], policy, resolveInput, renderModelFallback);
    }
    out.push_back(')');
    return out;
  }
  case RexKind::Cast: {
    if (n.args.size() != 1)
      return "NULL";
    return "CAST(" + renderSql(n.args[0], policy, resolveInput, renderModelFallback) +
           " AS " + n.text + ")";
  }
  case RexKind::InList: {
    if (n.args.size() < 2)
      return policy.supportsBooleanLiterals ? "FALSE" : "(1 = 0)";
    std::string out = "(" + renderSql(n.args[0], policy, resolveInput, renderModelFallback) + " IN (";
    for (std::size_t i = 1; i < n.args.size(); ++i) {
      if (i > 1)
        out += ", ";
      out += renderSql(n.args[i], policy, resolveInput, renderModelFallback);
    }
    out += "))";
    return out;
  }
  case RexKind::Case: {
    if (n.args.size() < 2)
      return "NULL";
    const std::size_t pairCount = n.args.size() / 2;
    const bool hasElse = (n.args.size() % 2) == 1;
    std::string out = "CASE";
    for (std::size_t i = 0; i < pairCount; ++i) {
      out += " WHEN " + renderSql(n.args[i * 2], policy, resolveInput, renderModelFallback);
      out += " THEN " + renderSql(n.args[i * 2 + 1], policy, resolveInput, renderModelFallback);
    }
    if (hasElse)
      out += " ELSE " + renderSql(n.args.back(), policy, resolveInput, renderModelFallback);
    out += " END";
    return out;
  }
  }
  return "NULL";
}

} // namespace quesail::sql::optimizer
