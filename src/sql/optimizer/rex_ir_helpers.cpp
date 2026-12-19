#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <functional>

namespace quesail::sql::optimizer {
namespace {

bool sameCol(const ColumnRef &a, const ColumnRef &b) {
  return a.query == b.query && a.table == b.table && a.name == b.name;
}

bool inList(const std::vector<ColumnRef> &cols, const ColumnRef &target) {
  return std::any_of(cols.begin(), cols.end(), [&](const ColumnRef &c) { return sameCol(c, target); });
}

bool isSignedExactInt(const compiler::SqlType &type) {
  return type.family == compiler::TypeFamily::Integer && type.unsignedInteger == false &&
         (type.bits == 16 || type.bits == 32 || type.bits == 64) &&
         type.flavor.empty() && type.opaqueName.empty() &&
         !type.arrayDimensions && !type.sqliteAffinity;
}

} // namespace

std::optional<ColumnRef> rexResolveColumn(
    const RexArena &arena, RexId id, const std::vector<ColumnRef> &inputs) {
  if (id == 0 || id >= arena.nodes.size()) return std::nullopt;
  const RexNode &n = arena.get(id);
  if (n.kind == RexKind::InputRef) {
    if (n.column && !n.column->name.empty()) return n.column;
    if (n.inputOrdinal < inputs.size()) return inputs[n.inputOrdinal];
  }
  return std::nullopt;
}

std::vector<ColumnRef> rexReferencedColumns(
    const RexArena &arena, RexId id, const std::vector<ColumnRef> &inputs,
    std::size_t maxDepth) {
  std::vector<ColumnRef> out;
  std::function<void(RexId, std::size_t)> walk = [&](RexId cur, std::size_t depth) {
    if (cur == 0 || cur >= arena.nodes.size() || depth > maxDepth) return;
    const RexNode &n = arena.get(cur);
    if (n.kind == RexKind::InputRef) {
      ColumnRef col;
      bool valid = false;
      if (n.inputOrdinal < inputs.size()) {
        col = inputs[n.inputOrdinal];
        valid = true;
      } else if (n.column) {
        col = *n.column;
        valid = true;
      }
      if (valid && !inList(out, col)) out.push_back(std::move(col));
      return;
    }
    for (const RexId a : n.args) walk(a, depth + 1);
  };
  walk(id, 0);
  return out;
}

std::optional<std::int64_t> rexExactIntegerLiteral(const RexArena &arena, RexId id) {
  if (id == 0 || id >= arena.nodes.size()) return std::nullopt;
  const RexNode &n = arena.get(id);
  if (n.kind == RexKind::Int64) return n.intValue;
  if (n.kind == RexKind::Unary && n.args.size() == 1 && (n.text == "+" || n.text == "-")) {
    const auto inner = rexExactIntegerLiteral(arena, n.args.front());
    if (!inner) return std::nullopt;
    if (n.text == "-") {
      if (*inner == INT64_MIN) return std::nullopt;
      return -(*inner);
    }
    return *inner;
  }
  return std::nullopt;
}

std::optional<RexNullTest> rexScalarNullTest(const RexArena &arena, RexId id) {
  if (id == 0 || id >= arena.nodes.size()) return std::nullopt;
  const RexNode &n = arena.get(id);
  if (n.kind == RexKind::IsNull && n.args.size() == 1) {
    return RexNullTest{n.args.front(), true};
  }
  if (n.kind == RexKind::IsNotNull && n.args.size() == 1) {
    return RexNullTest{n.args.front(), false};
  }
  if (n.kind == RexKind::Not && n.args.size() == 1) {
    if (auto inner = rexScalarNullTest(arena, n.args.front())) {
      inner->testsNull = !inner->testsNull;
      return inner;
    }
  }
  return std::nullopt;
}

namespace {

std::optional<std::pair<ColumnRef, ColumnRef>> matchSideEquality(
    const LogicalPlan &plan, RexId id,
    const std::vector<ColumnRef> &leftInputs,
    const std::vector<ColumnRef> &rightInputs,
    bool nullSafe, bool requireExactSignedInt) {
  const RexArena &arena = plan.rex;
  if (id == 0 || id >= arena.nodes.size()) return std::nullopt;
  const RexNode &n = arena.get(id);
  if (n.kind != RexKind::Binary || n.args.size() != 2) return std::nullopt;
  const bool opMatch = nullSafe ? (n.text == "IS NOT DISTINCT FROM" || n.text == "<=>")
                                : (n.text == "=");
  if (!opMatch) return std::nullopt;

  const auto &ln = arena.get(n.args[0]);
  const auto &rn = arena.get(n.args[1]);
  if (requireExactSignedInt) {
    const auto &lt = plan.program.types.get(ln.sqlType);
    const auto &rt = plan.program.types.get(rn.sqlType);
    if (!isSignedExactInt(lt) || !isSignedExactInt(rt)) return std::nullopt;
  }

  std::vector<ColumnRef> combined;
  combined.reserve(leftInputs.size() + rightInputs.size());
  combined.insert(combined.end(), leftInputs.begin(), leftInputs.end());
  combined.insert(combined.end(), rightInputs.begin(), rightInputs.end());

  auto resolveArg = [&](RexId argId) -> std::optional<ColumnRef> {
    if (auto c = rexResolveColumn(arena, argId, combined)) return c;
    if (argId && argId < arena.nodes.size() && arena.get(argId).kind == RexKind::ModelRef)
      return resolveColumn(plan, argId);
    return std::nullopt;
  };
  auto a = resolveArg(n.args[0]);
  auto b = resolveArg(n.args[1]);
  if (!a || !b) return std::nullopt;

  const bool aLeft = inList(leftInputs, *a);
  const bool aRight = inList(rightInputs, *a);
  const bool bLeft = inList(leftInputs, *b);
  const bool bRight = inList(rightInputs, *b);
  if (aLeft && bRight && !aRight && !bLeft) return std::make_pair(*a, *b);
  if (aRight && bLeft && !aLeft && !bRight) return std::make_pair(*b, *a);
  return std::nullopt;
}

} // namespace

std::optional<std::pair<ColumnRef, ColumnRef>> rexEqualityColumns(
    const LogicalPlan &plan, RexId id,
    const std::vector<ColumnRef> &leftInputs,
    const std::vector<ColumnRef> &rightInputs,
    bool requireExactSignedInt) {
  return matchSideEquality(plan, id, leftInputs, rightInputs, false, requireExactSignedInt);
}

std::optional<std::pair<ColumnRef, ColumnRef>> rexNullSafeEqualityColumns(
    const LogicalPlan &plan, RexId id,
    const std::vector<ColumnRef> &leftInputs,
    const std::vector<ColumnRef> &rightInputs) {
  return matchSideEquality(plan, id, leftInputs, rightInputs, true, false);
}

bool rexIsMovable(const RexArena &arena, RexId id, std::size_t maxDepth) {
  std::function<bool(RexId, std::size_t)> walk = [&](RexId cur, std::size_t depth) -> bool {
    if (cur == 0 || cur >= arena.nodes.size() || depth > maxDepth) return false;
    const RexNode &n = arena.get(cur);
    switch (n.kind) {
    case RexKind::Null:
    case RexKind::Boolean:
    case RexKind::Int64:
    case RexKind::Double:
    case RexKind::String:
    case RexKind::InputRef:
    case RexKind::Parameter:
      return true;
    case RexKind::ModelRef:
      return false;
    case RexKind::Call:
      if (n.text != "ABS" && n.text != "LOWER" && n.text != "UPPER" &&
          n.text != "LENGTH" && n.text != "CHAR_LENGTH" && n.text != "LEN" &&
          n.text != "COALESCE" && n.text != "NULLIF" && n.text != "TRIM" &&
          n.text != "LTRIM" && n.text != "RTRIM" && n.text != "CEIL" &&
          n.text != "CEILING" && n.text != "FLOOR" && n.text != "ROUND" &&
          n.text != "SUBSTR" && n.text != "SUBSTRING") {
        return false;
      }
      break;
    default:
      break;
    }
    for (const RexId a : n.args) {
      if (!walk(a, depth + 1)) return false;
    }
    return true;
  };
  return walk(id, 0);
}

namespace {

bool evalNullPropagation(const RexArena &arena, RexId id, std::size_t targetOrdinal,
                         std::size_t depth, bool &guaranteedNull) {
  guaranteedNull = false;
  if (id == 0 || id >= arena.nodes.size() || depth > 32) return false;
  const RexNode &n = arena.get(id);
  switch (n.kind) {
  case RexKind::Null:
    guaranteedNull = true;
    return true;
  case RexKind::InputRef:
    guaranteedNull = (n.inputOrdinal == targetOrdinal);
    return true;
  case RexKind::Boolean:
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::String:
  case RexKind::Parameter:
    return true;
  case RexKind::IsNotNull: {
    if (n.args.size() != 1) return false;
    bool childNull = false;
    if (!evalNullPropagation(arena, n.args[0], targetOrdinal, depth + 1, childNull)) return false;
    return childNull; // Evaluates to FALSE when child is NULL => rejects NULL.
  }
  case RexKind::Unary:
  case RexKind::Cast:
    if (n.args.size() != 1) return false;
    return evalNullPropagation(arena, n.args[0], targetOrdinal, depth + 1, guaranteedNull);
  case RexKind::Binary: {
    if (n.args.size() != 2) return false;
    if (n.text == "IS DISTINCT FROM" || n.text == "IS NOT DISTINCT FROM" || n.text == "<=>") {
      return false;
    }
    bool lNull = false, rNull = false;
    evalNullPropagation(arena, n.args[0], targetOrdinal, depth + 1, lNull);
    evalNullPropagation(arena, n.args[1], targetOrdinal, depth + 1, rNull);
    guaranteedNull = (lNull || rNull);
    return guaranteedNull;
  }
  case RexKind::And: {
    for (const RexId a : n.args) {
      bool sub = false;
      if (rexIsNullRejecting(arena, a, targetOrdinal, depth + 1) ||
          (evalNullPropagation(arena, a, targetOrdinal, depth + 1, sub) && sub)) {
        return true;
      }
    }
    return false;
  }
  case RexKind::Or: {
    if (n.args.empty()) return false;
    for (const RexId a : n.args) {
      if (!rexIsNullRejecting(arena, a, targetOrdinal, depth + 1)) return false;
    }
    return true;
  }
  case RexKind::Not: {
    if (n.args.size() != 1) return false;
    bool childNull = false;
    if (evalNullPropagation(arena, n.args[0], targetOrdinal, depth + 1, childNull) && childNull) {
      guaranteedNull = true;
      return true;
    }
    return false;
  }
  default:
    return false;
  }
}

} // namespace

bool rexIsNullRejecting(const RexArena &arena, RexId id, std::size_t inputOrdinal,
                        std::size_t maxDepth) {
  if (id == 0 || id >= arena.nodes.size() || maxDepth == 0) return false;
  const RexNode &n = arena.get(id);
  if (n.kind == RexKind::IsNotNull && n.args.size() == 1) {
    bool childNull = false;
    return evalNullPropagation(arena, n.args[0], inputOrdinal, 0, childNull) && childNull;
  }
  if (n.kind == RexKind::And) {
    for (const RexId a : n.args) {
      if (rexIsNullRejecting(arena, a, inputOrdinal, maxDepth - 1)) return true;
    }
    return false;
  }
  if (n.kind == RexKind::Or) {
    if (n.args.empty()) return false;
    for (const RexId a : n.args) {
      if (!rexIsNullRejecting(arena, a, inputOrdinal, maxDepth - 1)) return false;
    }
    return true;
  }
  bool guaranteedNull = false;
  return evalNullPropagation(arena, id, inputOrdinal, 0, guaranteedNull) && guaranteedNull;
}

std::optional<int> rexEvaluateConstantTruth(const RexArena &arena, RexId id,
                                            const RexSimplifyContext &ctx) {
  if (id == 0 || id >= arena.nodes.size()) return std::nullopt;
  RexArena scratch = arena;
  const RexId folded = scratch.simplify(id, ctx);
  if (folded == 0 || folded >= scratch.nodes.size()) return std::nullopt;
  const RexNode &n = scratch.get(folded);
  if (n.kind == RexKind::Boolean) return n.boolValue ? 1 : 0;
  if (n.kind == RexKind::Null) return ctx.unknownAsFalse ? 0 : -1;
  return std::nullopt;
}

std::size_t syncMissingRexOnPlan(LogicalPlan &plan, std::size_t maxNodes) {
  const auto summary = lowerAllRelExpressionsToRex(plan, maxNodes, false, true);
  return summary.loweredNodes;
}

bool rexFlattenConjuncts(const RexArena &arena, RexId id,
                         std::vector<RexId> &out, std::size_t maxTerms) {
  if (!id || id >= arena.nodes.size()) return false;
  std::vector<RexId> work{id};
  while (!work.empty() && work.size() + out.size() <= maxTerms) {
    const RexId cur = work.back();
    work.pop_back();
    if (!cur || cur >= arena.nodes.size()) return false;
    const RexNode &n = arena.get(cur);
    if (n.kind == RexKind::And && !n.args.empty()) {
      for (auto it = n.args.rbegin(); it != n.args.rend(); ++it) {
        work.push_back(*it);
      }
    } else {
      out.push_back(cur);
    }
  }
  return work.empty();
}

bool rexScalarTypeValid(const LogicalPlan &plan, RexId id) {
  if (!id || id >= plan.rex.nodes.size()) return false;
  const auto &rn = plan.rex.get(id);
  const auto &type = plan.program.types.get(rn.sqlType);
  return type.family != compiler::TypeFamily::Unknown &&
         type.family != compiler::TypeFamily::Null &&
         !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty();
}

bool rexCollectInputOrdinals(const RexArena &arena, RexId id,
                             std::vector<std::size_t> &out,
                             std::size_t maxDepth) {
  if (!id || id >= arena.nodes.size() || maxDepth == 0) return false;
  const RexNode &n = arena.get(id);
  switch (n.kind) {
  case RexKind::Null:
  case RexKind::Boolean:
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::String:
  case RexKind::Parameter:
    return true;
  case RexKind::InputRef:
    if (std::find(out.begin(), out.end(), n.inputOrdinal) == out.end())
      out.push_back(n.inputOrdinal);
    return true;
  case RexKind::ModelRef:
    return false;
  default:
    for (const RexId a : n.args) {
      if (!rexCollectInputOrdinals(arena, a, out, maxDepth - 1)) return false;
    }
    return true;
  }
}

RexId rexRemapInputRefs(RexArena &arena, RexId id,
                        const std::vector<RexId> &substitutions,
                        std::size_t maxDepth) {
  if (!id || id >= arena.nodes.size() || maxDepth == 0) return 0;
  const RexNode orig = arena.get(id);
  if (orig.kind == RexKind::InputRef) {
    if (orig.inputOrdinal >= substitutions.size()) return 0;
    return substitutions[orig.inputOrdinal];
  }
  if (orig.kind == RexKind::ModelRef) return 0;
  if (orig.args.empty()) return id;
  std::vector<RexId> remapped;
  remapped.reserve(orig.args.size());
  bool changed = false;
  for (const RexId a : orig.args) {
    const RexId ra = rexRemapInputRefs(arena, a, substitutions, maxDepth - 1);
    if (!ra) return 0;
    if (ra != a) changed = true;
    remapped.push_back(ra);
  }
  if (!changed) return id;
  RexNode copy = orig;
  copy.args = std::move(remapped);
  return arena.intern(std::move(copy));
}

namespace {

void mergeUniqueCol(std::vector<ColumnRef> &dst, const ColumnRef &col) {
  if (!inList(dst, col)) dst.push_back(col);
}

RexNullFacts intersectCols(const RexNullFacts &a, const RexNullFacts &b) {
  if (a.impossible) return b;
  if (b.impossible) return a;
  RexNullFacts out;
  for (const auto &c : a.nonNull) if (inList(b.nonNull, c)) out.nonNull.push_back(c);
  for (const auto &c : a.isNull) if (inList(b.isNull, c)) out.isNull.push_back(c);
  return out;
}

RexNullFacts extractFactsImpl(const RexArena &arena, RexId id,
                              const std::vector<ColumnRef> &inputs,
                              std::size_t depth, std::size_t maxDepth) {
  RexNullFacts out;
  if (!id || id >= arena.nodes.size() || depth >= maxDepth) return out;
  const RexNode &n = arena.get(id);
  if (n.kind == RexKind::And && !n.args.empty()) {
    for (const RexId a : n.args) {
      const auto sub = extractFactsImpl(arena, a, inputs, depth + 1, maxDepth);
      if (sub.impossible) { out.impossible = true; return out; }
      for (const auto &c : sub.nonNull) mergeUniqueCol(out.nonNull, c);
      for (const auto &c : sub.isNull) mergeUniqueCol(out.isNull, c);
    }
    for (const auto &c : out.isNull) if (inList(out.nonNull, c)) { out.impossible = true; break; }
    return out;
  }
  if (n.kind == RexKind::Or && !n.args.empty()) {
    RexNullFacts acc = extractFactsImpl(arena, n.args[0], inputs, depth + 1, maxDepth);
    for (std::size_t i = 1; i < n.args.size(); ++i)
      acc = intersectCols(acc, extractFactsImpl(arena, n.args[i], inputs, depth + 1, maxDepth));
    return acc;
  }
  if (const auto nt = rexScalarNullTest(arena, id)) {
    if (const auto col = rexResolveColumn(arena, nt->argument, inputs)) {
      if (nt->testsNull) out.isNull.push_back(*col);
      else out.nonNull.push_back(*col);
    }
    return out;
  }
  if (n.kind == RexKind::Boolean && !n.boolValue) out.impossible = true;
  return out;
}

} // namespace

RexNullFacts rexExtractNullFacts(const RexArena &arena, RexId id,
                                 const std::vector<ColumnRef> &inputs,
                                 std::size_t maxDepth) {
  return extractFactsImpl(arena, id, inputs, 0, maxDepth);
}

bool rexAllSignedIntEquiJoin(const LogicalPlan &plan, const RelNode &join,
                             const RelNode &left, const RelNode &right) {
  if (join.rexPredicates.empty()) return false;
  for (const RexId rid : join.rexPredicates) {
    const auto keys = rexEqualityColumns(plan, rid, left.outputs, right.outputs, true);
    if (!keys || keys->first.table == keys->second.table) return false;
  }
  return true;
}

bool rexOuterJoinNullRejection(const LogicalPlan &plan, const RelNode &filter,
                               const RelNode &join, const RelNode &left, const RelNode &right,
                               bool &rejectsNullLeft, bool &rejectsNullRight) {
  rejectsNullLeft = false;
  rejectsNullRight = false;
  if (filter.rexPredicates.empty()) return false;
  for (const RexId rid : filter.rexPredicates) {
    const auto test = rexScalarNullTest(plan.rex, rid);
    if (!test) return false;
    const auto column = rexResolveColumn(plan.rex, test->argument, join.outputs);
    if (!column || (column->table != left.table && column->table != right.table)) return false;
    if (!test->testsNull) {
      rejectsNullLeft |= column->table == left.table;
      rejectsNullRight |= column->table == right.table;
    }
  }
  return true;
}

} // namespace quesail::sql::optimizer
