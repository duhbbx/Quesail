#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_dialect_render.hpp"
#include "optimizer_internal.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>

namespace quesail::sql::optimizer {
namespace {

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

inline void fnvMix(std::uint64_t &h, std::uint64_t v) {
  h ^= v;
  h *= 1099511628211ULL;
}

inline void fnvMixStr(std::uint64_t &h, std::string_view s) {
  fnvMix(h, s.size());
  for (unsigned char c : s)
    fnvMix(h, c);
}

std::uint64_t hashRexNode(const RexNode &n) {
  std::uint64_t h = 14695981039346656037ULL;
  fnvMix(h, static_cast<std::uint64_t>(n.kind));
  fnvMix(h, static_cast<std::uint64_t>(n.intValue));
  const double canonicalD = (n.doubleValue == 0.0) ? 0.0 : n.doubleValue;
  std::uint64_t dBits = 0;
  std::memcpy(&dBits, &canonicalD, sizeof(dBits));
  fnvMix(h, dBits);
  fnvMix(h, static_cast<std::uint64_t>(n.boolValue));
  fnvMix(h, static_cast<std::uint64_t>(n.distinct));
  fnvMixStr(h, n.text);
  fnvMix(h, n.inputOrdinal);
  fnvMix(h, n.column.has_value() ? 1ULL : 0ULL);
  if (n.column) {
    fnvMix(h, n.column->query);
    fnvMix(h, n.column->table);
    fnvMixStr(h, n.column->name);
  }
  fnvMix(h, n.args.size());
  for (const RexId a : n.args)
    fnvMix(h, a);
  fnvMix(h, n.sqlType);
  fnvMix(h, static_cast<std::uint64_t>(n.typeFamily));
  fnvMix(h, static_cast<std::uint64_t>(n.nullable));
  fnvMix(h, n.signedIntBits.has_value() ? 1ULL : 0ULL);
  fnvMix(h, n.signedIntBits.value_or(0));
  fnvMix(h, static_cast<std::uint64_t>(n.isUnsignedInt));
  fnvMix(h, static_cast<std::uint64_t>(n.isAggregateCall));
  fnvMix(h, static_cast<std::uint64_t>(n.isWindowCall));
  fnvMix(h, static_cast<std::uint64_t>(n.hasSubquery));
  fnvMix(h, static_cast<std::uint64_t>(n.isVolatile));
  fnvMix(h, n.outputColumn.has_value() ? 1ULL : 0ULL);
  fnvMix(h, static_cast<std::uint64_t>(n.outputColumn.value_or(0)));
  return h;
}

bool exactRexEqual(const RexNode &a, const RexNode &b) {
  const double ad = (a.doubleValue == 0.0) ? 0.0 : a.doubleValue;
  const double bd = (b.doubleValue == 0.0) ? 0.0 : b.doubleValue;
  std::uint64_t ab = 0, bb = 0;
  std::memcpy(&ab, &ad, sizeof(ab));
  std::memcpy(&bb, &bd, sizeof(bb));
  if (a.kind != b.kind || a.intValue != b.intValue || ab != bb ||
      a.boolValue != b.boolValue || a.distinct != b.distinct ||
      a.text != b.text || a.inputOrdinal != b.inputOrdinal ||
      a.sqlType != b.sqlType || a.typeFamily != b.typeFamily ||
      a.nullable != b.nullable || a.signedIntBits != b.signedIntBits ||
      a.isUnsignedInt != b.isUnsignedInt || a.isAggregateCall != b.isAggregateCall ||
      a.isWindowCall != b.isWindowCall || a.hasSubquery != b.hasSubquery ||
      a.isVolatile != b.isVolatile || a.outputColumn != b.outputColumn ||
      a.args != b.args)
    return false;
  if (a.column.has_value() != b.column.has_value())
    return false;
  if (a.column &&
      (a.column->query != b.column->query || a.column->table != b.column->table ||
       a.column->name != b.column->name))
    return false;
  return true;
}

} // namespace

RexArena::RexArena() { nodes.emplace_back(); }

RexId RexArena::add(RexNode node) {
  return intern(std::move(node));
}

RexId RexArena::intern(RexNode node) {
  if (nodes.empty())
    nodes.emplace_back();
  if (node.kind == RexKind::ModelRef || node.kind == RexKind::Null) {
    if (node.kind == RexKind::ModelRef) {
      nodes.push_back(std::move(node));
      return static_cast<RexId>(nodes.size() - 1);
    }
  }
  const std::uint64_t h = hashRexNode(node);
  auto &bucket = internBuckets_[h];
  for (const RexId cand : bucket) {
    if (cand < nodes.size() && exactRexEqual(nodes[cand], node)) {
      ++dedupHits_;
      return cand;
    }
  }
  nodes.push_back(std::move(node));
  const RexId id = static_cast<RexId>(nodes.size() - 1);
  bucket.push_back(id);
  return id;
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
      na.distinct != nb.distinct || na.text != nb.text ||
      na.inputOrdinal != nb.inputOrdinal ||
      na.signedIntBits != nb.signedIntBits ||
      na.isUnsignedInt != nb.isUnsignedInt ||
      na.isAggregateCall != nb.isAggregateCall ||
      na.isWindowCall != nb.isWindowCall ||
      na.hasSubquery != nb.hasSubquery ||
      na.isVolatile != nb.isVolatile ||
      na.outputColumn != nb.outputColumn ||
      (na.kind == RexKind::ModelRef &&
       (na.modelRef.query != nb.modelRef.query ||
        na.modelRef.expression != nb.modelRef.expression)) ||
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

bool RexArena::sameShapeIgnoringMeta(RexId a, RexId b, std::size_t depth) const {
  if (a == b)
    return true;
  if (a == 0 || b == 0 || a >= nodes.size() || b >= nodes.size() || depth > 48)
    return false;
  const auto &na = nodes[a];
  const auto &nb = nodes[b];
  if (na.kind != nb.kind || na.boolValue != nb.boolValue ||
      na.intValue != nb.intValue || na.doubleValue != nb.doubleValue ||
      na.distinct != nb.distinct || na.text != nb.text ||
      na.inputOrdinal != nb.inputOrdinal ||
      (na.kind == RexKind::ModelRef &&
       (na.modelRef.query != nb.modelRef.query ||
        na.modelRef.expression != nb.modelRef.expression)) ||
      na.args.size() != nb.args.size())
    return false;
  if (na.column.has_value() != nb.column.has_value())
    return false;
  if (na.column &&
      (na.column->query != nb.column->query || na.column->table != nb.column->table ||
       na.column->name != nb.column->name))
    return false;
  for (std::size_t i = 0; i < na.args.size(); ++i) {
    if (!sameShapeIgnoringMeta(na.args[i], nb.args[i], depth + 1))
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
  case RexKind::Parameter:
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
    if (get(lhs).kind == RexKind::Null) {
      bool sawInt = false, sawBool = false, sawStr = false, unsafe = false;
      for (std::size_t i = 1; i < cur.args.size(); ++i) {
        const auto &cn = get(simplify(cur.args[i], ctx, depth + 1));
        if (cn.kind == RexKind::Null) continue;
        if (cn.kind == RexKind::Int64 || cn.kind == RexKind::Double) sawInt = true;
        else if (cn.kind == RexKind::Boolean) sawBool = true;
        else if (cn.kind == RexKind::String) sawStr = true;
        else { unsafe = true; break; }
      }
      if (!unsafe && (int(sawInt) + int(sawBool) + int(sawStr)) <= 1) return makeNull();
    }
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

    // Pass 5b: Unified cross-conjunct RangeSet, point-set, and equality reduction.
    if (terms.size() >= 2 && !sawNull && depth < 12) {
      const auto alg = simplifyConjunctsAlgebra(*this, terms, ctx, false, true);
      if (alg.contradiction)
        return makeBool(false);
      if (alg.tautology)
        return makeBool(true);
      terms = alg.conjuncts;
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

    // Pass 4: Unified disjunct bound absorption, tautology, and OR-to-IN collapsing.
    if (!sawNull && terms.size() >= 2 && depth < 12) {
      const RexId orRes = simplifyDisjunctsAlgebra(*this, terms, ctx, false);
      const auto &orn = get(orRes);
      if (orn.kind == RexKind::Boolean && orn.boolValue)
        return makeBool(true);
      if (orn.kind == RexKind::Or)
        terms = orn.args;
      else
        terms = {orRes};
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
    const RexId loweredCast = add(std::move(rebuilt));
    return simplifyCastAlgebra(*this, loweredCast, ctx, nullptr, depth + 1);
  }
  }
  return id;
}

std::string RexArena::renderSql(
    RexId id, const OptimizerDialectPolicy &policy,
    const std::function<std::string(std::size_t)> &resolveInput,
    const std::function<std::string(ExpressionRef)> &renderModelFallback) const {
  return renderRexDialectSql(*this, id, policy, resolveInput, renderModelFallback);
}

} // namespace quesail::sql::optimizer
