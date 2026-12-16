#include "quesail/sql/optimizer/rex.hpp"
#include "optimizer_internal.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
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
      node.kind == RexKind::And || node.kind == RexKind::Or)
    return true;
  if (node.kind == RexKind::Binary) {
    const auto &op = node.text;
    return op == "=" || op == "<>" || op == "!=" || op == "<" ||
           op == "<=" || op == ">" || op == ">=";
  }
  return false;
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
                                     const std::vector<ColumnRef> &inputOutputs) {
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
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs);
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
    const RexId child = lowerModelExpression(plan, {ref.query, e.operands.front()}, inputOutputs);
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
    const RexId lhs = lowerModelExpression(plan, {ref.query, e.operands[0]}, inputOutputs);
    const RexId rhs = lowerModelExpression(plan, {ref.query, e.operands[1]}, inputOutputs);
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
      node.kind = RexKind::Binary;
      node.text = (op == "!=") ? "<>" : op;
      node.args = {lhs, rhs};
    } else {
      return makeFallback();
    }
    return add(std::move(node));
  }
  case EK::Call: {
    if (e.name.empty() || e.distinct || e.extraOrEmpty().window)
      return makeFallback();
    const auto fn = upperAscii(e.name.back());
    if (fn != "COALESCE" && fn != "ABS" && fn != "LOWER" && fn != "UPPER" &&
        fn != "LENGTH" && fn != "CHAR_LENGTH" && fn != "NULLIF")
      return makeFallback();
    std::vector<RexId> loweredArgs;
    loweredArgs.reserve(e.operands.size());
    for (const auto argExpr : e.operands) {
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs);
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
      const RexId a = lowerModelExpression(plan, {ref.query, argExpr}, inputOutputs);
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

bool RexArena::structurallyEqual(RexId a, RexId b) const {
  if (a == b)
    return true;
  if (a == 0 || b == 0 || a >= nodes.size() || b >= nodes.size())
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
    if (!structurallyEqual(na.args[i], nb.args[i]))
      return false;
  }
  return true;
}

RexId RexArena::simplify(RexId id) {
  if (id == 0 || id >= nodes.size())
    return 0;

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
    const RexId arg = simplify(cur.args.front());
    const auto &a = get(arg);
    const bool expectNull = (cur.kind == RexKind::IsNull);
    if (a.kind == RexKind::Null)
      return makeBool(expectNull);
    if (a.kind == RexKind::Boolean || a.kind == RexKind::Int64 ||
        a.kind == RexKind::Double || a.kind == RexKind::String)
      return makeBool(!expectNull);
    RexNode rebuilt = cur;
    rebuilt.args = {arg};
    return add(std::move(rebuilt));
  }

  case RexKind::Not: {
    if (cur.args.size() != 1)
      return id;
    const RexId arg = simplify(cur.args.front());
    const auto &a = get(arg);
    if (a.kind == RexKind::Null)
      return makeNull();
    if (a.kind == RexKind::Boolean)
      return makeBool(!a.boolValue);
    if (a.kind == RexKind::Not && a.args.size() == 1 &&
        isGuaranteedBooleanKind(get(a.args.front())))
      return a.args.front();
    RexNode rebuilt = cur;
    rebuilt.args = {arg};
    return add(std::move(rebuilt));
  }

  case RexKind::Unary: {
    if (cur.args.size() != 1)
      return id;
    const RexId arg = simplify(cur.args.front());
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
    const RexId lhs = simplify(cur.args[0]);
    const RexId rhs = simplify(cur.args[1]);
    const auto &l = get(lhs);
    const auto &r = get(rhs);

    // SQL three-valued null propagation on strict arithmetic and comparisons
    if (l.kind == RexKind::Null || r.kind == RexKind::Null) {
      if (cur.text == "+" || cur.text == "-" || cur.text == "*" || cur.text == "/" ||
          cur.text == "=" || cur.text == "<>" || cur.text == "<" ||
          cur.text == "<=" || cur.text == ">" || cur.text == ">=")
        return makeNull();
    }

    if (l.kind == RexKind::Int64 && r.kind == RexKind::Int64) {
      std::int64_t folded = 0;
      if (cur.text == "+" && safeAddInt64(l.intValue, r.intValue, folded))
        return makeInt(folded);
      if (cur.text == "-" && safeSubInt64(l.intValue, r.intValue, folded))
        return makeInt(folded);
      if (cur.text == "*" && safeMulInt64(l.intValue, r.intValue, folded))
        return makeInt(folded);
      if (cur.text == "/" && r.intValue != 0 &&
          !(l.intValue == (std::numeric_limits<std::int64_t>::min)() && r.intValue == -1))
        return makeInt(l.intValue / r.intValue);
      if (cur.text == "=")
        return makeBool(l.intValue == r.intValue);
      if (cur.text == "<>")
        return makeBool(l.intValue != r.intValue);
      if (cur.text == "<")
        return makeBool(l.intValue < r.intValue);
      if (cur.text == "<=")
        return makeBool(l.intValue <= r.intValue);
      if (cur.text == ">")
        return makeBool(l.intValue > r.intValue);
      if (cur.text == ">=")
        return makeBool(l.intValue >= r.intValue);
    }

    if (l.kind == RexKind::String && r.kind == RexKind::String) {
      if (cur.text == "=")
        return makeBool(l.text == r.text);
      if (cur.text == "<>")
        return makeBool(l.text != r.text);
      if (cur.text == "<")
        return makeBool(l.text < r.text);
      if (cur.text == "<=")
        return makeBool(l.text <= r.text);
      if (cur.text == ">")
        return makeBool(l.text > r.text);
      if (cur.text == ">=")
        return makeBool(l.text >= r.text);
    }

    if (l.kind == RexKind::Boolean && r.kind == RexKind::Boolean) {
      if (cur.text == "=")
        return makeBool(l.boolValue == r.boolValue);
      if (cur.text == "<>")
        return makeBool(l.boolValue != r.boolValue);
    }

    RexNode rebuilt = cur;
    rebuilt.args = {lhs, rhs};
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
      const RexId sArg = simplify(rawArg);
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
      const RexId sArg = simplify(rawArg);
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
    const RexId elseVal = hasElse ? simplify(cur.args.back()) : makeNull();
    std::vector<RexId> surviving;
    for (std::size_t i = 0; i < pairCount; ++i) {
      const RexId cond = simplify(cur.args[i * 2]);
      const RexId val = simplify(cur.args[i * 2 + 1]);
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
      sArgs.push_back(simplify(a));
    if (cur.text == "COALESCE") {
      std::vector<RexId> nonNullArgs;
      for (const RexId a : sArgs) {
        const auto &an = get(a);
        if (an.kind == RexKind::Null)
          continue;
        if (an.kind == RexKind::Boolean || an.kind == RexKind::Int64 ||
            an.kind == RexKind::Double || an.kind == RexKind::String) {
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
    rebuilt.args = {simplify(cur.args.front())};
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
