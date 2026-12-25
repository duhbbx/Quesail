#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/rex_egraph.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {
namespace {

std::string upperTrimType(std::string_view s) {
  std::size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
    ++start;
  std::size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
    --end;
  std::string out;
  out.reserve(end - start);
  bool prevSpace = false;
  for (std::size_t i = start; i < end; ++i) {
    const unsigned char ch = static_cast<unsigned char>(s[i]);
    if (std::isspace(ch)) {
      if (!prevSpace) {
        out.push_back(' ');
        prevSpace = true;
      }
    } else {
      out.push_back(static_cast<char>(std::toupper(ch)));
      prevSpace = false;
    }
  }
  return out;
}

bool isOracleLikeConcat(const RexSimplifyContext &ctx) {
  return optimizerDialectPolicy(ctx.dialect).treatsEmptyStringAsNull;
}

bool isPureInputRef(const RexArena &arena, RexId id, std::size_t &ordinalOut) {
  const auto &n = arena.get(id);
  if (n.kind != RexKind::InputRef)
    return false;
  ordinalOut = n.inputOrdinal;
  return true;
}

bool isKnownNotNull(const RexArena &arena, RexId id, const RexSimplifyContext &ctx) {
  const auto &n = arena.get(id);
  if (n.kind == RexKind::Boolean || n.kind == RexKind::Int64 ||
      n.kind == RexKind::Double || n.kind == RexKind::String ||
      n.kind == RexKind::IsNull || n.kind == RexKind::IsNotNull)
    return true;
  if (n.kind == RexKind::InputRef)
    return n.inputOrdinal < ctx.nonNullInputs.size() && ctx.nonNullInputs[n.inputOrdinal];
  return false;
}

bool isGuaranteedBoolean(const RexArena &arena, RexId id) {
  const auto &n = arena.get(id);
  if (n.kind == RexKind::Boolean || n.kind == RexKind::IsNull ||
      n.kind == RexKind::IsNotNull || n.kind == RexKind::Not ||
      n.kind == RexKind::And || n.kind == RexKind::Or ||
      n.kind == RexKind::InList)
    return true;
  if (n.kind == RexKind::Binary) {
    return n.text == "=" || n.text == "<>" || n.text == "!=" ||
           n.text == "<" || n.text == "<=" || n.text == ">" || n.text == ">=" ||
           n.text == "IS NOT DISTINCT FROM" || n.text == "IS DISTINCT FROM";
  }
  return false;
}

bool isStrictBinaryOp(std::string_view op, const RexSimplifyContext &ctx) {
  if (op == "IS NOT DISTINCT FROM" || op == "IS DISTINCT FROM")
    return false;
  if (op == "||" && isOracleLikeConcat(ctx))
    return false;
  return op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" ||
         op == ">" || op == ">=" || op == "+" || op == "-" || op == "*" ||
         op == "/" || op == "%" || op == "||" || op == "LIKE" || op == "ILIKE";
}

std::string flipCmp(std::string_view op) {
  if (op == "<") return ">";
  if (op == "<=") return ">=";
  if (op == ">") return "<";
  if (op == ">=") return "<=";
  return std::string(op);
}

std::string negateCmp(std::string_view op) {
  if (op == "=") return "<>";
  if (op == "<>" || op == "!=") return "=";
  if (op == "<") return ">=";
  if (op == "<=") return ">";
  if (op == ">") return "<=";
  if (op == ">=") return "<";
  return "";
}

bool parseStrictInt64(const std::string &s, std::int64_t &out) {
  if (s.empty())
    return false;
  std::size_t start = 0;
  while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start])))
    ++start;
  std::size_t end = s.size();
  while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1])))
    --end;
  if (start >= end)
    return false;
  const std::string trimmed = s.substr(start, end - start);
  std::size_t pos = (trimmed[0] == '+' || trimmed[0] == '-') ? 1 : 0;
  if (pos >= trimmed.size())
    return false;
  for (std::size_t i = pos; i < trimmed.size(); ++i) {
    if (!std::isdigit(static_cast<unsigned char>(trimmed[i])))
      return false;
  }
  char *endPtr = nullptr;
  errno = 0;
  const long long v = std::strtoll(trimmed.c_str(), &endPtr, 10);
  if (errno == ERANGE || endPtr != trimmed.c_str() + trimmed.size())
    return false;
  out = static_cast<std::int64_t>(v);
  return true;
}

enum class TargetCastKind { Other, Int32, Int64, Boolean, UnboundedString };

TargetCastKind classifyCastTarget(std::string_view normType) {
  if (normType == "INT" || normType == "INTEGER" || normType == "INT4" || normType == "SIGNED")
    return TargetCastKind::Int32;
  if (normType == "BIGINT" || normType == "INT8")
    return TargetCastKind::Int64;
  if (normType == "BOOLEAN" || normType == "BOOL")
    return TargetCastKind::Boolean;
  if (normType == "TEXT" || normType == "VARCHAR" || normType == "NVARCHAR" ||
      normType == "VARCHAR2" || normType == "NVARCHAR2" || normType == "CHAR VARYING")
    return TargetCastKind::UnboundedString;
  return TargetCastKind::Other;
}

RexId makeNullNode(RexArena &arena, compiler::TypeId sqlType = 0, compiler::SourceRange origin = {}) {
  RexNode n;
  n.kind = RexKind::Null;
  n.sqlType = sqlType;
  n.origin = origin;
  return arena.add(std::move(n));
}

RexId makeBoolNode(RexArena &arena, bool value, compiler::TypeId sqlType = 0,
                   compiler::SourceRange origin = {}) {
  RexNode n;
  n.kind = RexKind::Boolean;
  n.boolValue = value;
  n.sqlType = sqlType;
  n.origin = origin;
  return arena.add(std::move(n));
}

RexId makeStringNode(RexArena &arena, std::string value, compiler::TypeId sqlType = 0,
                     compiler::SourceRange origin = {}) {
  RexNode n;
  n.kind = RexKind::String;
  n.text = std::move(value);
  n.sqlType = sqlType;
  n.origin = origin;
  return arena.add(std::move(n));
}

int compareNumeric(const NumericLit &a, const NumericLit &b) {
  if (a.isInt && b.isInt) {
    if (a.intVal < b.intVal) return -1;
    if (a.intVal > b.intVal) return 1;
    return 0;
  }
  if (a.doubleVal < b.doubleVal) return -1;
  if (a.doubleVal > b.doubleVal) return 1;
  return 0;
}

struct Bound {
  bool has = false;
  bool inclusive = false;
  NumericLit lit{};
  RexId predId = 0;
  std::size_t colOrd = 0;
  bool isUpper = false;
  bool canonicalBuilt = false;
};

struct ColumnConstraints {
  std::optional<Bound> lower;
  std::optional<Bound> upper;
  struct EqAssertion {
    RexId predId = 0;
    RexId litId = 0;
    bool isNumeric = false;
    NumericLit num{};
    bool isString = false;
    std::string strVal;
    bool isBool = false;
    bool boolVal = false;
  };
  std::optional<EqAssertion> equality;
  std::set<std::int64_t> excludedInts;
  std::set<std::string> excludedStrings;
  std::vector<RexId> neqPreds;
  bool hasInList = false;
  RexId inListPredId = 0;
  std::vector<RexId> inCandidates;
  bool assertedIsNull = false;
  RexId isNullPredId = 0;
  bool assertedIsNotNull = false;
  RexId isNotNullPredId = 0;
  bool impliedNotNull = false;
};

bool satisfiesBounds(const NumericLit &v, const std::optional<Bound> &lo,
                     const std::optional<Bound> &hi) {
  if (lo && lo->has) {
    const int c = compareNumeric(v, lo->lit);
    if (c < 0 || (c == 0 && !lo->inclusive))
      return false;
  }
  if (hi && hi->has) {
    const int c = compareNumeric(v, hi->lit);
    if (c > 0 || (c == 0 && !hi->inclusive))
      return false;
  }
  return true;
}

bool boundsContradict(const std::optional<Bound> &lo, const std::optional<Bound> &hi,
                      bool isIntegerColumn) {
  if (!lo || !lo->has || !hi || !hi->has)
    return false;
  const int c = compareNumeric(lo->lit, hi->lit);
  if (c > 0)
    return true;
  if (c == 0 && (!lo->inclusive || !hi->inclusive))
    return true;
  if (isIntegerColumn && lo->lit.isInt && hi->lit.isInt && !lo->inclusive && !hi->inclusive) {
    if (lo->lit.intVal <= (std::numeric_limits<std::int64_t>::max)() - 1 &&
        lo->lit.intVal + 1 == hi->lit.intVal)
      return true; // e.g., int_col > 5 AND int_col < 6
  }
  return false;
}

bool isStrongerLower(const Bound &cand, const Bound &cur) {
  const int c = compareNumeric(cand.lit, cur.lit);
  if (c != 0)
    return c > 0;
  return !cand.inclusive && cur.inclusive;
}

bool isStrongerUpper(const Bound &cand, const Bound &cur) {
  const int c = compareNumeric(cand.lit, cur.lit);
  if (c != 0)
    return c < 0;
  return !cand.inclusive && cur.inclusive;
}

bool extractDisjunctBound(const RexArena &arena, RexId id, std::size_t &ordOut,
                          bool &isUpperOut, Bound &boundOut) {
  const auto &n = arena.get(id);
  if (n.kind != RexKind::Binary || n.args.size() != 2)
    return false;
  std::string op = n.text;
  RexId lhs = n.args[0];
  RexId rhs = n.args[1];
  std::size_t ord = 0;
  NumericLit lit{};
  if (!isPureInputRef(arena, lhs, ord) || !extractNumericLiteral(arena, rhs, lit)) {
    if (!isPureInputRef(arena, rhs, ord) || !extractNumericLiteral(arena, lhs, lit))
      return false;
    op = flipCmp(op);
  }
  if (op != ">" && op != ">=" && op != "<" && op != "<=")
    return false;
  ordOut = ord;
  isUpperOut = (op == "<" || op == "<=");
  boundOut.has = true;
  boundOut.inclusive = (op == ">=" || op == "<=");
  boundOut.lit = lit;
  boundOut.predId = id;
  boundOut.colOrd = ord;
  boundOut.isUpper = isUpperOut;
  return true;
}

} // namespace

RexId simplifyCastAlgebra(RexArena &arena, RexId id, const RexSimplifyContext &ctx,
                          std::size_t *simplifiedCasts, std::size_t depth) {
  if (id == 0 || id >= arena.nodes.size() || depth > ctx.maxDepth)
    return id;
  const RexNode cur = arena.get(id);
  if (cur.kind != RexKind::Cast || cur.args.size() != 1)
    return id;

  const RexId arg = cur.args.front();
  const std::string targetNorm = upperTrimType(cur.text);
  const TargetCastKind targetKind = classifyCastTarget(targetNorm);
  const auto &an = arena.get(arg);

  auto bump = [&] {
    if (simplifiedCasts)
      ++(*simplifiedCasts);
  };

  // 1. Constant folding: CAST(NULL AS T) -> NULL (preserve sqlType)
  if (an.kind == RexKind::Null) {
    bump();
    return makeNullNode(arena, cur.sqlType, cur.origin);
  }

  // 2. Idempotent CAST(CAST(x AS T) AS T) -> CAST(x AS T)
  if (an.kind == RexKind::Cast && an.args.size() == 1 &&
      upperTrimType(an.text) == targetNorm) {
    bump();
    return arg;
  }

  // 3. Literal folding & redundant same-family casts
  if (an.kind == RexKind::Int64) {
    if (targetKind == TargetCastKind::Int64 ||
        (targetKind == TargetCastKind::Int32 &&
         an.intValue >= -2147483648LL && an.intValue <= 2147483647LL)) {
      bump();
      return arg;
    }
    if (targetKind == TargetCastKind::UnboundedString) {
      bump();
      return makeStringNode(arena, std::to_string(an.intValue), cur.sqlType, cur.origin);
    }
  }

  if (an.kind == RexKind::String) {
    if (targetKind == TargetCastKind::UnboundedString) {
      bump();
      return arg;
    }
    if (targetKind == TargetCastKind::Int32 || targetKind == TargetCastKind::Int64) {
      std::int64_t parsed = 0;
      if (parseStrictInt64(an.text, parsed)) {
        if (targetKind == TargetCastKind::Int64 ||
            (parsed >= -2147483648LL && parsed <= 2147483647LL)) {
          bump();
          return makeIntNode(arena, parsed, cur.sqlType, cur.origin);
        }
      }
    }
  }

  if (an.kind == RexKind::Boolean && targetKind == TargetCastKind::Boolean) {
    bump();
    return arg;
  }
  if (targetKind == TargetCastKind::Boolean && isGuaranteedBoolean(arena, arg)) {
    bump();
    return arg;
  }

  if (an.kind == RexKind::InputRef && an.inputOrdinal < ctx.inputTypes.size()) {
    const auto fam = ctx.inputTypes[an.inputOrdinal];
    if (fam == compiler::TypeFamily::Integer && targetKind == TargetCastKind::Int64) {
      bump();
      return arg;
    }
    if (fam == compiler::TypeFamily::Boolean && targetKind == TargetCastKind::Boolean) {
      bump();
      return arg;
    }
  }

  return id;
}

RexId simplifyThreeValuedLogic(RexArena &arena, RexId id, const RexSimplifyContext &ctx,
                               std::size_t depth) {
  if (id == 0 || id >= arena.nodes.size() || depth > ctx.maxDepth)
    return id;
  const RexNode cur = arena.get(id);

  // Strict unary/binary NULL propagation
  if (cur.kind == RexKind::Unary && cur.args.size() == 1) {
    if (arena.get(cur.args[0]).kind == RexKind::Null)
      return makeNullNode(arena, cur.sqlType, cur.origin);
    return id;
  }

  if (cur.kind == RexKind::Binary && cur.args.size() == 2) {
    const RexId lhs = cur.args[0];
    const RexId rhs = cur.args[1];
    const auto &ln = arena.get(lhs);
    const auto &rn = arena.get(rhs);

    if (isStrictBinaryOp(cur.text, ctx) &&
        (ln.kind == RexKind::Null || rn.kind == RexKind::Null)) {
      return makeNullNode(arena, cur.sqlType, cur.origin);
    }

    // Reflexive comparisons on pure InputRef
    if (ln.kind == RexKind::InputRef && rn.kind == RexKind::InputRef &&
        ln.inputOrdinal == rn.inputOrdinal) {
      const bool nonNull = isKnownNotNull(arena, lhs, ctx);
      if (cur.text == "=" || cur.text == "IS NOT DISTINCT FROM") {
        if (nonNull || cur.text == "IS NOT DISTINCT FROM")
          return makeBoolNode(arena, true, cur.sqlType, cur.origin);
        RexNode nn;
        nn.kind = RexKind::IsNotNull;
        nn.args = {lhs};
        nn.sqlType = cur.sqlType;
        nn.origin = cur.origin;
        return arena.add(std::move(nn));
      }
      if (cur.text == "<>" || cur.text == "!=" || cur.text == "IS DISTINCT FROM") {
        if (nonNull || ctx.unknownAsFalse || cur.text == "IS DISTINCT FROM")
          return makeBoolNode(arena, false, cur.sqlType, cur.origin);
      }
    }
    return id;
  }

  if (cur.kind == RexKind::Not && cur.args.size() == 1) {
    const auto &inner = arena.get(cur.args[0]);
    if (inner.kind == RexKind::Null)
      return makeNullNode(arena, cur.sqlType, cur.origin);
    if (inner.kind == RexKind::Boolean)
      return makeBoolNode(arena, !inner.boolValue, cur.sqlType, cur.origin);
    if (inner.kind == RexKind::Not && inner.args.size() == 1)
      return inner.args.front();
    if (inner.kind == RexKind::IsNull && inner.args.size() == 1) {
      RexNode nn;
      nn.kind = RexKind::IsNotNull;
      nn.args = inner.args;
      nn.sqlType = cur.sqlType;
      nn.origin = cur.origin;
      return arena.add(std::move(nn));
    }
    if (inner.kind == RexKind::IsNotNull && inner.args.size() == 1) {
      RexNode n;
      n.kind = RexKind::IsNull;
      n.args = inner.args;
      n.sqlType = cur.sqlType;
      n.origin = cur.origin;
      return arena.add(std::move(n));
    }
    if (inner.kind == RexKind::Binary && inner.args.size() == 2) {
      const std::string neg = negateCmp(inner.text);
      if (!neg.empty())
        return makeBinaryNode(arena, neg, inner.args[0], inner.args[1], cur.sqlType, cur.origin);
    }
  }

  return id;
}

namespace {

bool isEGraphSafeSubtree(const RexArena &arena, RexId id, bool &hasSimplifiable, std::size_t depth = 0) {
  if (depth > 16 || id == 0) return false;
  const auto &n = arena.get(id);
  switch (n.kind) {
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::Boolean:
  case RexKind::String:
  case RexKind::InputRef:
    return true;
  case RexKind::Not:
  case RexKind::And:
  case RexKind::Or:
    hasSimplifiable = true;
    if (n.args.empty()) return false;
    for (RexId a : n.args) {
      if (!isEGraphSafeSubtree(arena, a, hasSimplifiable, depth + 1)) return false;
    }
    return true;
  case RexKind::Binary:
    if (n.args.size() != 2) return false;
    if (n.text == "+" || n.text == "-" || n.text == "*") {
      hasSimplifiable = true;
    } else if (n.text != "=" && n.text != "<>" && n.text != "!=" &&
               n.text != "<" && n.text != "<=" && n.text != ">" && n.text != ">=") {
      return false;
    }
    return isEGraphSafeSubtree(arena, n.args[0], hasSimplifiable, depth + 1) &&
           isEGraphSafeSubtree(arena, n.args[1], hasSimplifiable, depth + 1);
  default:
    return false;
  }
}

std::size_t rexSubtreeSize(const RexArena &arena, RexId id, std::size_t limit, std::size_t depth = 0) {
  if (depth > 16 || id == 0 || limit == 0) return limit;
  const auto &n = arena.get(id);
  std::size_t total = 1;
  for (RexId a : n.args) {
    if (total >= limit) return limit;
    total += rexSubtreeSize(arena, a, limit - total, depth + 1);
  }
  return total;
}

} // namespace

ConjunctAlgebraResult simplifyConjunctsAlgebra(RexArena &arena,
                                               const std::vector<RexId> &rawConjuncts,
                                               const RexSimplifyContext &ctx,
                                               bool runInnerSimplify,
                                               bool normalizeIntegerStrictBounds) {
  ConjunctAlgebraResult out;
  std::vector<RexId> flattened;
  for (const RexId r : rawConjuncts)
    arena.collectConjuncts(r, flattened);

  std::vector<RexId> simplified;
  simplified.reserve(flattened.size());
  for (const RexId raw : flattened) {
    const RexId s1 = runInnerSimplify ? arena.simplify(raw, ctx) : raw;
    RexId s2 = simplifyThreeValuedLogic(arena, s1, ctx);
    if (runInnerSimplify) {
      bool hasSimplifiable = false;
      if (isEGraphSafeSubtree(arena, s2, hasSimplifiable) && hasSimplifiable) {
        const std::size_t beforeSz = rexSubtreeSize(arena, s2, 64);
        const RexId eg = simplifyRexWithEGraph(arena, s2, EGraphLimits{4, 256, 128});
        const std::size_t afterSz = rexSubtreeSize(arena, eg, 64);
        const auto &ek = arena.get(eg).kind;
        if (afterSz < beforeSz || ek == RexKind::Boolean || ek == RexKind::Int64)
          s2 = eg;
      }
    }
    const RexId s3 = simplifyCastAlgebra(arena, s2, ctx, &out.simplifiedCastCount);
    if (s3 != raw)
      out.changed = true;
    arena.collectConjuncts(s3, simplified);
  }

  std::map<std::size_t, ColumnConstraints> colMap;
  std::vector<RexId> otherConjuncts;

  auto isIntCol = [&](std::size_t ord) {
    return ord < ctx.inputTypes.size() && ctx.inputTypes[ord] == compiler::TypeFamily::Integer;
  };

  for (const RexId cid : simplified) {
    const auto &cn = arena.get(cid);
    if (cn.kind == RexKind::Boolean) {
      if (!cn.boolValue) {
        out.contradiction = true;
        out.conjuncts = {makeBoolNode(arena, false, cn.sqlType, cn.origin)};
        out.changed = true;
        return out;
      }
      ++out.removedRedundantCount;
      out.changed = true;
      continue;
    }
    if (cn.kind == RexKind::Null) {
      otherConjuncts.push_back(cid);
      continue;
    }

    if (cn.kind == RexKind::IsNull && cn.args.size() == 1) {
      std::size_t ord = 0;
      if (isPureInputRef(arena, cn.args[0], ord)) {
        auto &cc = colMap[ord];
        cc.assertedIsNull = true;
        if (!cc.isNullPredId) cc.isNullPredId = cid;
        else { ++out.removedRedundantCount; out.changed = true; }
        continue;
      }
    }
    if (cn.kind == RexKind::IsNotNull && cn.args.size() == 1) {
      std::size_t ord = 0;
      if (isPureInputRef(arena, cn.args[0], ord)) {
        auto &cc = colMap[ord];
        if (ord < ctx.nonNullInputs.size() && ctx.nonNullInputs[ord]) {
          ++out.removedRedundantCount;
          out.changed = true;
          continue;
        }
        cc.assertedIsNotNull = true;
        if (!cc.isNotNullPredId) cc.isNotNullPredId = cid;
        else { ++out.removedRedundantCount; out.changed = true; }
        continue;
      }
    }

    if (cn.kind == RexKind::InList && cn.args.size() >= 2) {
      std::size_t ord = 0;
      if (isPureInputRef(arena, cn.args[0], ord)) {
        auto &cc = colMap[ord];
        cc.impliedNotNull = true;
        std::vector<RexId> nonNullCands;
        bool hasNullOnly = false;
        for (std::size_t i = 1; i < cn.args.size(); ++i) {
          if (arena.get(cn.args[i]).kind == RexKind::Null) {
            hasNullOnly = true;
            continue;
          }
          bool dup = false;
          for (const RexId e : nonNullCands) {
            if (arena.structurallyEqual(e, cn.args[i])) {
              dup = true;
              break;
            }
          }
          if (!dup)
            nonNullCands.push_back(cn.args[i]);
        }
        if (hasNullOnly)
          out.changed = true;
        if (nonNullCands.empty() && ctx.unknownAsFalse) {
          out.contradiction = true;
          out.conjuncts = {makeBoolNode(arena, false, cn.sqlType, cn.origin)};
          out.changed = true;
          return out;
        }
        if (!cc.hasInList) {
          cc.hasInList = true;
          cc.inListPredId = cid;
          cc.inCandidates = std::move(nonNullCands);
        } else {
          // Intersect two IN lists on the same column
          std::vector<RexId> inter;
          for (const RexId prev : cc.inCandidates) {
            for (const RexId curCand : nonNullCands) {
              if (arena.structurallyEqual(prev, curCand)) {
                inter.push_back(prev);
                break;
              }
            }
          }
          cc.inCandidates = std::move(inter);
          out.changed = true;
          ++out.removedRedundantCount;
        }
        continue;
      }
    }

    if (cn.kind == RexKind::Binary && cn.args.size() == 2) {
      std::string op = cn.text;
      if (op == "!=") op = "<>";
      RexId lhs = cn.args[0];
      RexId rhs = cn.args[1];
      std::size_t ord = 0;
      bool matchedCol = true;
      if (!isPureInputRef(arena, lhs, ord)) {
        if (isPureInputRef(arena, rhs, ord)) {
          std::swap(lhs, rhs);
          op = flipCmp(op);
        } else {
          matchedCol = false;
        }
      }
      if (matchedCol) {
        const auto &rn = arena.get(rhs);
        NumericLit numLit{};
        const bool isNum = extractNumericLiteral(arena, rhs, numLit);
        const bool isStr = rn.kind == RexKind::String;
        const bool isBool = rn.kind == RexKind::Boolean;
        if (isNum || isStr || isBool) {
          auto &cc = colMap[ord];
          cc.impliedNotNull = true;
          if (op == "=") {
            ColumnConstraints::EqAssertion eq{cid, rhs, isNum, numLit, isStr, rn.text, isBool, rn.boolValue};
            if (!cc.equality) {
              cc.equality = eq;
            } else {
              bool conflict = false;
              if (cc.equality->isNumeric && eq.isNumeric)
                conflict = compareNumeric(cc.equality->num, eq.num) != 0;
              else if (cc.equality->isString && eq.isString)
                conflict = cc.equality->strVal != eq.strVal;
              else if (cc.equality->isBool && eq.isBool)
                conflict = cc.equality->boolVal != eq.boolVal;
              else
                conflict = !arena.structurallyEqual(cc.equality->litId, eq.litId);
              if (conflict) {
                out.contradiction = true;
                out.conjuncts = {makeBoolNode(arena, false, cn.sqlType, cn.origin)};
                out.changed = true;
                return out;
              }
              ++out.removedRedundantCount;
              out.changed = true;
            }
            continue;
          }
          if (op == "<>") {
            if (isNum && numLit.isInt)
              cc.excludedInts.insert(numLit.intVal);
            else if (isStr)
              cc.excludedStrings.insert(rn.text);
            cc.neqPreds.push_back(cid);
            continue;
          }
          if (isNum && (op == ">" || op == ">=" || op == "<" || op == "<=")) {
            Bound b{true, (op == ">=" || op == "<="), numLit, cid, ord, (op == "<" || op == "<="), false};
            if (!b.isUpper) {
              if (!cc.lower) cc.lower = b;
              else if (isStrongerLower(b, *cc.lower)) { cc.lower = b; ++out.removedRedundantCount; out.changed = true; }
              else { ++out.removedRedundantCount; out.changed = true; }
            } else {
              if (!cc.upper) cc.upper = b;
              else if (isStrongerUpper(b, *cc.upper)) { cc.upper = b; ++out.removedRedundantCount; out.changed = true; }
              else { ++out.removedRedundantCount; out.changed = true; }
            }
            continue;
          }
        }
      }
    }

    otherConjuncts.push_back(cid);
  }

  // Solve per-column algebraic constraints
  std::vector<RexId> result;
  for (auto &[ord, cc] : colMap) {
    const bool intCol = isIntCol(ord);
    const bool knownStrict = ctx.unknownAsFalse ||
                             (ord < ctx.nonNullInputs.size() && ctx.nonNullInputs[ord]);
    const int colTermCount = (cc.lower ? 1 : 0) + (cc.upper ? 1 : 0) +
                             static_cast<int>(cc.neqPreds.size()) +
                             (cc.hasInList ? 1 : 0) + (cc.equality ? 1 : 0);

    // Tighten boundary when `col >= k AND col <> k` (or `<= k AND <> k`)
    if (cc.lower && cc.lower->inclusive && cc.lower->lit.isInt &&
        cc.excludedInts.count(cc.lower->lit.intVal) > 0) {
      cc.lower->inclusive = false;
      cc.lower->canonicalBuilt = false;
      out.changed = true;
    }
    if (cc.upper && cc.upper->inclusive && cc.upper->lit.isInt &&
        cc.excludedInts.count(cc.upper->lit.intVal) > 0) {
      cc.upper->inclusive = false;
      cc.upper->canonicalBuilt = false;
      out.changed = true;
    }

    if (normalizeIntegerStrictBounds && intCol && colTermCount >= 2) {
      if (cc.lower && !cc.lower->inclusive && cc.lower->lit.isInt) {
        if (cc.lower->lit.intVal == (std::numeric_limits<std::int64_t>::max)()) {
          if (knownStrict) {
            out.contradiction = true;
            out.conjuncts = {makeBoolNode(arena, false)};
            out.changed = true;
            return out;
          }
        } else {
          cc.lower->lit.intVal += 1;
          cc.lower->lit.doubleVal = static_cast<double>(cc.lower->lit.intVal);
          cc.lower->inclusive = true;
          cc.lower->canonicalBuilt = false;
          out.changed = true;
        }
      }
      if (cc.upper && !cc.upper->inclusive && cc.upper->lit.isInt) {
        if (cc.upper->lit.intVal == (std::numeric_limits<std::int64_t>::min)()) {
          if (knownStrict) {
            out.contradiction = true;
            out.conjuncts = {makeBoolNode(arena, false)};
            out.changed = true;
            return out;
          }
        } else {
          cc.upper->lit.intVal -= 1;
          cc.upper->lit.doubleVal = static_cast<double>(cc.upper->lit.intVal);
          cc.upper->inclusive = true;
          cc.upper->canonicalBuilt = false;
          out.changed = true;
        }
      }
    }

    if (cc.assertedIsNull && (cc.assertedIsNotNull || cc.impliedNotNull) && knownStrict) {
      out.contradiction = true;
      out.conjuncts = {makeBoolNode(arena, false)};
      out.changed = true;
      return out;
    }
    if (cc.assertedIsNull) {
      result.push_back(cc.isNullPredId);
      continue;
    }
    if (boundsContradict(cc.lower, cc.upper, intCol) && knownStrict) {
      out.contradiction = true;
      out.conjuncts = {makeBoolNode(arena, false)};
      out.changed = true;
      return out;
    }
    if (cc.equality) {
      const auto &eq = *cc.equality;
      if (eq.isNumeric && !satisfiesBounds(eq.num, cc.lower, cc.upper)) {
        out.contradiction = true;
        out.conjuncts = {makeBoolNode(arena, false)};
        out.changed = true;
        return out;
      }
      if ((eq.isNumeric && eq.num.isInt && cc.excludedInts.count(eq.num.intVal) > 0) ||
          (eq.isString && cc.excludedStrings.count(eq.strVal) > 0)) {
        out.contradiction = true;
        out.conjuncts = {makeBoolNode(arena, false)};
        out.changed = true;
        return out;
      }
      if (cc.lower || cc.upper || cc.assertedIsNotNull || !cc.neqPreds.empty()) {
        out.removedRedundantCount += (cc.lower ? 1 : 0) + (cc.upper ? 1 : 0) +
                                     (cc.assertedIsNotNull ? 1 : 0) + cc.neqPreds.size();
        out.changed = true;
      }
      if (cc.hasInList) {
        bool inMatches = false;
        for (const RexId cand : cc.inCandidates) {
          if (arena.structurallyEqual(cand, eq.litId)) {
            inMatches = true;
            break;
          }
        }
        if (!inMatches && !cc.inCandidates.empty()) {
          // Mixed literals could differ in representation; check numeric equivalence too
          for (const RexId cand : cc.inCandidates) {
            NumericLit cl{};
            if (eq.isNumeric && extractNumericLiteral(arena, cand, cl) &&
                compareNumeric(eq.num, cl) == 0) {
              inMatches = true;
              break;
            }
          }
        }
        if (!inMatches) {
          out.contradiction = true;
          out.conjuncts = {makeBoolNode(arena, false)};
          out.changed = true;
          return out;
        }
        ++out.removedRedundantCount;
        out.changed = true;
      }
      result.push_back(eq.predId);
      continue;
    }

    // Filter IN-list candidates against bounds and excluded sets
    if (cc.hasInList) {
      std::vector<RexId> narrowed;
      for (const RexId cand : cc.inCandidates) {
        NumericLit nl{};
        const bool candNum = extractNumericLiteral(arena, cand, nl);
        if (candNum && !satisfiesBounds(nl, cc.lower, cc.upper))
          continue;
        if (candNum && nl.isInt && cc.excludedInts.count(nl.intVal) > 0)
          continue;
        const auto &cn = arena.get(cand);
        if (cn.kind == RexKind::String && cc.excludedStrings.count(cn.text) > 0)
          continue;
        narrowed.push_back(cand);
      }
      if (narrowed.empty() && ctx.unknownAsFalse) {
        out.contradiction = true;
        out.conjuncts = {makeBoolNode(arena, false)};
        out.changed = true;
        return out;
      }
      if (narrowed.size() < cc.inCandidates.size()) {
        out.narrowedInListCount += (cc.inCandidates.size() - narrowed.size());
        out.changed = true;
      }
      const auto &origIn = arena.get(cc.inListPredId);
      if (narrowed.size() == 1) {
        result.push_back(makeBinaryNode(arena, "=", origIn.args[0], narrowed.front(),
                                        origIn.sqlType, origIn.origin));
        out.changed = true;
      } else if (narrowed.size() != cc.inCandidates.size()) {
        RexNode rebuilt = origIn;
        rebuilt.args = {origIn.args[0]};
        rebuilt.args.insert(rebuilt.args.end(), narrowed.begin(), narrowed.end());
        result.push_back(arena.add(std::move(rebuilt)));
      } else {
        result.push_back(cc.inListPredId);
      }
      // If all IN candidates were numeric literals already validated against bounds, skip redundant bounds
      const bool allNumericIn = std::all_of(narrowed.begin(), narrowed.end(), [&](RexId c) {
        NumericLit dummy{};
        return extractNumericLiteral(arena, c, dummy);
      });
      if (allNumericIn) {
        if (cc.lower) { ++out.removedRedundantCount; out.changed = true; }
        if (cc.upper) { ++out.removedRedundantCount; out.changed = true; }
        if (cc.assertedIsNotNull && ctx.unknownAsFalse) { ++out.removedRedundantCount; out.changed = true; }
        continue;
      }
    }

    // Collapse tight closed integer/numeric singleton: a >= k AND a <= k -> a = k
    if (cc.lower && cc.upper && cc.lower->inclusive && cc.upper->inclusive &&
        compareNumeric(cc.lower->lit, cc.upper->lit) == 0) {
      const RexNode ln = arena.get(cc.lower->predId);
      std::size_t argOrd = 0;
      RexId colArg = (isPureInputRef(arena, ln.args[0], argOrd) && argOrd == ord)
                         ? ln.args[0]
                         : ln.args[1];
      RexId litArg = (!cc.lower->canonicalBuilt && cc.lower->lit.isInt)
          ? makeIntNode(arena, cc.lower->lit.intVal)
          : (colArg == ln.args[0] ? ln.args[1] : ln.args[0]);
      result.push_back(makeBinaryNode(arena, "=", colArg, litArg, ln.sqlType, ln.origin));
      out.changed = true;
      if (cc.assertedIsNotNull && ctx.unknownAsFalse)
        ++out.removedRedundantCount;
      continue;
    }

    const std::size_t colOrd = ord;
    auto emitBoundRex = [&, colOrd](const Bound &b) -> RexId {
      if (!b.canonicalBuilt) {
        const RexNode orig = arena.get(b.predId);
        std::size_t argOrd = 0;
        RexId colArg = (orig.args.size() == 2 && isPureInputRef(arena, orig.args[0], argOrd) && argOrd == colOrd)
                           ? orig.args[0]
                           : (orig.args.size() == 2 ? orig.args[1] : 0);
        if (colArg && b.lit.isInt) {
          const std::string op = b.isUpper ? (b.inclusive ? "<=" : "<") : (b.inclusive ? ">=" : ">");
          return makeBinaryNode(arena, op, colArg, makeIntNode(arena, b.lit.intVal), orig.sqlType, orig.origin);
        }
      }
      return b.predId;
    };

    if (cc.lower) result.push_back(emitBoundRex(*cc.lower));
    if (cc.upper) result.push_back(emitBoundRex(*cc.upper));
    std::vector<RexId> emittedNeqs;
    for (const RexId neq : cc.neqPreds) {
      const auto &nn = arena.get(neq);
      if (nn.kind == RexKind::Binary && nn.args.size() == 2) {
        std::size_t argOrd = 0;
        const RexId litArg = (isPureInputRef(arena, nn.args[0], argOrd) && argOrd == ord) ? nn.args[1] : nn.args[0];
        NumericLit nl{};
        if (extractNumericLiteral(arena, litArg, nl) && !satisfiesBounds(nl, cc.lower, cc.upper)) {
          ++out.removedRedundantCount;
          out.changed = true;
          continue; // Redundant <> outside [lo, hi]
        }
      }
      bool dup = false;
      for (const RexId e : emittedNeqs) {
        if (arena.structurallyEqual(e, neq)) { dup = true; break; }
      }
      if (!dup) {
        emittedNeqs.push_back(neq);
        result.push_back(neq);
      } else {
        ++out.removedRedundantCount;
        out.changed = true;
      }
    }
    if (cc.assertedIsNotNull) {
      if (ctx.unknownAsFalse && cc.impliedNotNull) {
        ++out.removedRedundantCount;
        out.changed = true;
      } else {
        result.push_back(cc.isNotNullPredId);
      }
    }
  }

  for (const RexId other : otherConjuncts) {
    bool dup = false;
    for (const RexId existing : result) {
      if (arena.structurallyEqual(existing, other)) {
        dup = true;
        break;
      }
    }
    if (dup) {
      ++out.removedRedundantCount;
      out.changed = true;
      continue;
    }
    result.push_back(other);
  }

  if (result.empty()) {
    out.tautology = true;
    out.conjuncts = {makeBoolNode(arena, true)};
    out.changed = true;
    return out;
  }

  out.conjuncts = std::move(result);
  if (out.conjuncts.size() != flattened.size())
    out.changed = true;
  return out;
}

RexId simplifyDisjunctsAlgebra(RexArena &arena,
                               const std::vector<RexId> &rawDisjuncts,
                               const RexSimplifyContext &ctx,
                               bool runInnerSimplify) {
  std::vector<RexId> flat;
  for (const RexId d : rawDisjuncts) {
    const auto &dn = arena.get(d);
    if (dn.kind == RexKind::Or)
      flat.insert(flat.end(), dn.args.begin(), dn.args.end());
    else
      flat.push_back(d);
  }

  std::vector<RexId> unique;
  for (const RexId d : flat) {
    const RexId s = runInnerSimplify
                        ? simplifyCastAlgebra(arena, simplifyThreeValuedLogic(arena, d, ctx), ctx)
                        : d;
    const auto &sn = arena.get(s);
    if (sn.kind == RexKind::Boolean) {
      if (sn.boolValue)
        return makeBoolNode(arena, true, sn.sqlType, sn.origin);
      continue;
    }
    if (sn.kind == RexKind::Null && ctx.unknownAsFalse)
      continue;
    bool dup = false;
    for (const RexId u : unique) {
      if (arena.structurallyEqual(u, s)) {
        dup = true;
        break;
      }
    }
    if (!dup)
      unique.push_back(s);
  }

  if (unique.empty())
    return makeBoolNode(arena, false);

  // Detect `x IS NULL OR x IS NOT NULL` -> TRUE
  for (std::size_t i = 0; i < unique.size(); ++i) {
    const auto &a = arena.get(unique[i]);
    if (a.kind != RexKind::IsNull || a.args.size() != 1) continue;
    for (std::size_t j = 0; j < unique.size(); ++j) {
      if (i == j) continue;
      const auto &b = arena.get(unique[j]);
      if (b.kind == RexKind::IsNotNull && b.args.size() == 1 &&
          arena.structurallyEqual(a.args[0], b.args[0]))
        return makeBoolNode(arena, true);
    }
  }

  // Absorb stronger bounds in OR (`a > 5 OR a > 10` -> keep weaker `a > 5`)
  struct OrBoundEntry {
    std::size_t idx = 0;
    std::size_t ord = 0;
    bool isUpper = false;
    Bound b{};
  };
  std::vector<OrBoundEntry> orBounds;
  for (std::size_t i = 0; i < unique.size(); ++i) {
    std::size_t ord = 0;
    bool isUp = false;
    Bound b{};
    if (extractDisjunctBound(arena, unique[i], ord, isUp, b))
      orBounds.push_back({i, ord, isUp, b});
  }
  std::vector<bool> drop(unique.size(), false);
  for (std::size_t i = 0; i < orBounds.size(); ++i) {
    for (std::size_t j = 0; j < orBounds.size(); ++j) {
      if (i == j || orBounds[i].ord != orBounds[j].ord ||
          orBounds[i].isUpper != orBounds[j].isUpper)
        continue;
      if (!orBounds[i].isUpper && isStrongerLower(orBounds[j].b, orBounds[i].b))
        drop[orBounds[j].idx] = true; // OR keeps weaker lower bound
      if (orBounds[i].isUpper && isStrongerUpper(orBounds[j].b, orBounds[i].b))
        drop[orBounds[j].idx] = true; // OR keeps weaker upper bound
    }
  }

  // Merge 2+ equalities / IN lists on same pure InputRef into IN list
  struct EqGroup {
    RexId inputRex = 0;
    std::vector<std::size_t> termIndices;
    std::vector<RexId> lits;
  };
  std::map<std::size_t, EqGroup> eqGroups;
  auto pushUniqueLit = [&](EqGroup &g, RexId lit) {
    for (const RexId ex : g.lits) {
      if (arena.structurallyEqual(ex, lit)) return;
    }
    g.lits.push_back(lit);
  };
  for (std::size_t i = 0; i < unique.size(); ++i) {
    if (drop[i]) continue;
    const auto &un = arena.get(unique[i]);
    std::size_t ord = 0;
    if (un.kind == RexKind::InList && un.args.size() >= 2 &&
        isPureInputRef(arena, un.args[0], ord)) {
      bool allSimple = true;
      for (std::size_t k = 1; k < un.args.size(); ++k) {
        const auto &ln = arena.get(un.args[k]);
        if (ln.kind != RexKind::Int64 && ln.kind != RexKind::Double &&
            ln.kind != RexKind::String && ln.kind != RexKind::Boolean) {
          allSimple = false;
          break;
        }
      }
      if (!allSimple) continue;
      auto &g = eqGroups[ord];
      if (!g.inputRex) g.inputRex = un.args[0];
      g.termIndices.push_back(i);
      for (std::size_t k = 1; k < un.args.size(); ++k) pushUniqueLit(g, un.args[k]);
      continue;
    }
    if (un.kind != RexKind::Binary || un.text != "=" || un.args.size() != 2) continue;
    RexId inArg = 0, litArg = 0;
    if (isPureInputRef(arena, un.args[0], ord)) { inArg = un.args[0]; litArg = un.args[1]; }
    else if (isPureInputRef(arena, un.args[1], ord)) { inArg = un.args[1]; litArg = un.args[0]; }
    else continue;
    const auto &ln = arena.get(litArg);
    if (ln.kind != RexKind::Int64 && ln.kind != RexKind::Double &&
        ln.kind != RexKind::String && ln.kind != RexKind::Boolean)
      continue;
    auto &g = eqGroups[ord];
    if (!g.inputRex) g.inputRex = inArg;
    g.termIndices.push_back(i);
    pushUniqueLit(g, litArg);
  }
  std::vector<RexId> mergedInTerms;
  for (const auto &[ord, grp] : eqGroups) {
    if (grp.termIndices.size() >= 2 && grp.lits.size() >= 2) {
      for (const std::size_t idx : grp.termIndices)
        drop[idx] = true;
      RexNode inNode;
      inNode.kind = RexKind::InList;
      inNode.args = {grp.inputRex};
      inNode.args.insert(inNode.args.end(), grp.lits.begin(), grp.lits.end());
      mergedInTerms.push_back(arena.add(std::move(inNode)));
    }
  }

  std::vector<RexId> finalTerms;
  for (std::size_t i = 0; i < unique.size(); ++i) {
    if (!drop[i])
      finalTerms.push_back(unique[i]);
  }
  finalTerms.insert(finalTerms.end(), mergedInTerms.begin(), mergedInTerms.end());
  if (finalTerms.size() == 1)
    return finalTerms.front();
  RexNode rebuilt;
  rebuilt.kind = RexKind::Or;
  rebuilt.args = std::move(finalTerms);
  return arena.add(std::move(rebuilt));
}

RexId makeIntNode(RexArena &arena, std::int64_t value, compiler::TypeId sqlType,
                  compiler::SourceRange origin) {
  RexNode n;
  n.kind = RexKind::Int64;
  n.intValue = value;
  n.text = std::to_string(value);
  n.sqlType = sqlType;
  n.origin = origin;
  return arena.add(std::move(n));
}

RexId makeBinaryNode(RexArena &arena, std::string op, RexId lhs, RexId rhs,
                     compiler::TypeId sqlType, compiler::SourceRange origin) {
  RexNode n;
  n.kind = RexKind::Binary;
  n.text = std::move(op);
  n.args = {lhs, rhs};
  n.sqlType = sqlType;
  n.origin = origin;
  return arena.add(std::move(n));
}

bool extractNumericLiteral(const RexArena &arena, RexId id, NumericLit &out) {
  const auto &n = arena.get(id);
  if (n.kind == RexKind::Int64) {
    out.isInt = true;
    out.intVal = n.intValue;
    out.doubleVal = static_cast<double>(n.intValue);
    return true;
  }
  if (n.kind == RexKind::Double && std::isfinite(n.doubleValue)) {
    out.isInt = false;
    out.doubleVal = n.doubleValue;
    return true;
  }
  return false;
}

} // namespace quesail::sql::optimizer
