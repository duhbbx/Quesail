#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

namespace quesail::sql::optimizer {
namespace {

bool isConstantScalarLit(const RexArena &arena, RexId id) {
  if (id == 0 || id >= arena.nodes.size()) return false;
  const auto &n = arena.get(id);
  return n.kind == RexKind::Int64 || n.kind == RexKind::Double ||
         n.kind == RexKind::Boolean || n.kind == RexKind::String;
}

std::string flipCmpOp(std::string_view op) {
  if (op == "<") return ">";
  if (op == "<=") return ">=";
  if (op == ">") return "<";
  if (op == ">=") return "<=";
  return std::string(op);
}

bool isInequalityOp(std::string_view op) {
  return op == "<" || op == "<=" || op == ">" || op == ">=";
}

bool collectReferencedOrdinals(const RexArena &arena, RexId id,
                               std::vector<std::size_t> &out,
                               std::size_t depth = 0) {
  if (id == 0 || id >= arena.nodes.size() || depth > 40) return false;
  const auto &n = arena.get(id);
  if (n.kind == RexKind::ModelRef) return false;
  if (n.kind == RexKind::InputRef) {
    out.push_back(n.inputOrdinal);
    return true;
  }
  for (const RexId a : n.args) {
    if (!collectReferencedOrdinals(arena, a, out, depth + 1)) return false;
  }
  return true;
}

RexId shiftOrdinals(RexArena &arena, RexId id, std::size_t delta, std::size_t depth = 0) {
  if (id == 0 || id >= arena.nodes.size() || depth > 40) return id;
  RexNode cur = arena.get(id);
  if (cur.kind == RexKind::InputRef) {
    if (cur.inputOrdinal < delta) return 0;
    cur.inputOrdinal -= delta;
    return arena.add(std::move(cur));
  }
  if (cur.args.empty()) return id;
  bool changed = false;
  for (RexId &a : cur.args) {
    const RexId na = shiftOrdinals(arena, a, delta, depth + 1);
    if (!na) return 0;
    if (na != a) changed = true;
    a = na;
  }
  return changed ? arena.add(std::move(cur)) : id;
}

} // namespace

RexEquivalenceSet::RexEquivalenceSet(RexArena &arena, const RexSimplifyContext &ctx)
    : arena_(arena), ctx_(ctx) {}

void RexEquivalenceSet::ensureOrdinal(std::size_t ord) {
  if (parent_.find(ord) == parent_.end()) parent_.emplace(ord, ord);
}

std::size_t RexEquivalenceSet::findRoot(std::size_t ord) {
  ensureOrdinal(ord);
  std::size_t r = ord;
  while (parent_[r] != r) r = parent_[r];
  std::size_t cur = ord;
  while (parent_[cur] != r) {
    const std::size_t nxt = parent_[cur];
    parent_[cur] = r;
    cur = nxt;
  }
  return r;
}

bool RexEquivalenceSet::literalsEqual(RexId a, RexId b) const {
  if (a == b) return true;
  if (a == 0 || b == 0) return false;
  const auto &na = arena_.get(a);
  const auto &nb = arena_.get(b);
  if (na.kind == RexKind::Boolean && nb.kind == RexKind::Boolean)
    return na.boolValue == nb.boolValue;
  if (na.kind == RexKind::String && nb.kind == RexKind::String)
    return na.text == nb.text;
  NumericLit va, vb;
  if (extractNumericLiteral(arena_, a, va) && extractNumericLiteral(arena_, b, vb)) {
    if (va.isInt && vb.isInt) return va.intVal == vb.intVal;
    const double da = va.isInt ? static_cast<double>(va.intVal) : va.doubleVal;
    const double db = vb.isInt ? static_cast<double>(vb.intVal) : vb.doubleVal;
    return da == db;
  }
  return false;
}

void RexEquivalenceSet::unite(std::size_t a, std::size_t b) {
  const std::size_t ra = findRoot(a);
  const std::size_t rb = findRoot(b);
  if (ra == rb) return;
  const std::size_t keep = std::min(ra, rb);
  const std::size_t drop = std::max(ra, rb);
  parent_[drop] = keep;
  auto itDrop = rootConst_.find(drop);
  if (itDrop != rootConst_.end()) {
    auto itKeep = rootConst_.find(keep);
    if (itKeep == rootConst_.end()) {
      rootConst_.emplace(keep, itDrop->second);
    } else if (!literalsEqual(itKeep->second, itDrop->second)) {
      contradiction_ = true;
    }
    rootConst_.erase(itDrop);
  }
}

void RexEquivalenceSet::addConjunct(RexId id) {
  if (id == 0 || id >= arena_.nodes.size() || contradiction_) return;
  const auto &n = arena_.get(id);
  if (n.kind == RexKind::And) {
    for (const RexId a : n.args) addConjunct(a);
    return;
  }
  existingConjuncts_.push_back(id);
  if (n.kind != RexKind::Binary || n.args.size() != 2) return;

  const auto &lhs = arena_.get(n.args[0]);
  const auto &rhs = arena_.get(n.args[1]);
  if (n.text == "=") {
    if (lhs.kind == RexKind::InputRef && rhs.kind == RexKind::InputRef) {
      unite(lhs.inputOrdinal, rhs.inputOrdinal);
      return;
    }
    if (lhs.kind == RexKind::InputRef && isConstantScalarLit(arena_, n.args[1])) {
      const std::size_t r = findRoot(lhs.inputOrdinal);
      auto it = rootConst_.find(r);
      if (it == rootConst_.end()) rootConst_.emplace(r, n.args[1]);
      else if (!literalsEqual(it->second, n.args[1])) contradiction_ = true;
      return;
    }
    if (rhs.kind == RexKind::InputRef && isConstantScalarLit(arena_, n.args[0])) {
      const std::size_t r = findRoot(rhs.inputOrdinal);
      auto it = rootConst_.find(r);
      if (it == rootConst_.end()) rootConst_.emplace(r, n.args[0]);
      else if (!literalsEqual(it->second, n.args[0])) contradiction_ = true;
      return;
    }
  } else if (isInequalityOp(n.text)) {
    if (lhs.kind == RexKind::InputRef && isConstantScalarLit(arena_, n.args[1])) {
      ensureOrdinal(lhs.inputOrdinal);
      bounds_.push_back({lhs.inputOrdinal, n.text, n.args[1]});
    } else if (rhs.kind == RexKind::InputRef && isConstantScalarLit(arena_, n.args[0])) {
      ensureOrdinal(rhs.inputOrdinal);
      bounds_.push_back({rhs.inputOrdinal, flipCmpOp(n.text), n.args[0]});
    }
  }
}

std::vector<std::size_t> RexEquivalenceSet::classMembers(std::size_t ord) {
  const std::size_t r = findRoot(ord);
  std::vector<std::size_t> members;
  for (const auto &kv : parent_) {
    if (findRoot(kv.first) == r) members.push_back(kv.first);
  }
  std::sort(members.begin(), members.end());
  return members;
}

bool RexEquivalenceSet::alreadyContains(RexId candidate) const {
  for (const RexId ex : existingConjuncts_) {
    if (arena_.structurallyEqual(ex, candidate)) return true;
  }
  return false;
}

RexEquivalenceResult RexEquivalenceSet::finalizeResult() {
  RexEquivalenceResult res;
  res.contradiction = contradiction_;
  if (contradiction_) return res;

  auto findRefTemplate = [&](std::size_t ord) -> RexNode {
    for (const RexId ex : existingConjuncts_) {
      const auto &en = arena_.get(ex);
      for (const RexId arg : en.args) {
        const auto &an = arena_.get(arg);
        if (an.kind == RexKind::InputRef && an.inputOrdinal == ord) return an;
      }
    }
    RexNode ref;
    ref.kind = RexKind::InputRef;
    ref.inputOrdinal = ord;
    return ref;
  };

  std::vector<std::size_t> allOrds;
  allOrds.reserve(parent_.size());
  for (const auto &kv : parent_) allOrds.push_back(kv.first);
  std::sort(allOrds.begin(), allOrds.end());

  // 1. Propagate constant bindings across equivalence classes
  for (const std::size_t ord : allOrds) {
    const std::size_t r = findRoot(ord);
    auto it = rootConst_.find(r);
    if (it == rootConst_.end()) continue;
    res.constantBindings[ord] = it->second;
    const RexId lhsRef = arena_.add(findRefTemplate(ord));
    const RexId eqPred = makeBinaryNode(arena_, "=", lhsRef, it->second);
    if (!alreadyContains(eqPred)) {
      res.derivedPredicates.push_back(eqPred);
      existingConjuncts_.push_back(eqPred);
    }
  }

  // 2. Propagate inequality bounds across sibling class members (e.g. a = b AND b > 10 => a > 10)
  for (const auto &b : bounds_) {
    const auto members = classMembers(b.srcOrdinal);
    for (const std::size_t targetOrd : members) {
      if (targetOrd == b.srcOrdinal) continue;
      const RexId lhsRef = arena_.add(findRefTemplate(targetOrd));
      const RexId derived = makeBinaryNode(arena_, b.op, lhsRef, b.litId);
      if (!alreadyContains(derived)) {
        res.derivedPredicates.push_back(derived);
        existingConjuncts_.push_back(derived);
      }
    }
  }

  // Check if propagated constants + bounds conflict via simplifyConjunctsAlgebra
  if (!res.derivedPredicates.empty() || !bounds_.empty()) {
    std::vector<RexId> probe = existingConjuncts_;
    const auto alg = simplifyConjunctsAlgebra(arena_, probe, ctx_, false, false);
    if (alg.contradiction) res.contradiction = true;
  }

  return res;
}

RexEquivalenceResult deriveEquivalentPredicates(RexArena &arena,
                                                const std::vector<RexId> &conjuncts,
                                                const RexSimplifyContext &ctx) {
  RexEquivalenceSet eq(arena, ctx);
  for (const RexId id : conjuncts) eq.addConjunct(id);
  return eq.finalizeResult();
}

std::pair<std::vector<RexId>, std::vector<RexId>> extractPushableJoinPredicates(
    RexArena &arena, const std::vector<RexId> &conjuncts, std::size_t leftOutputCount,
    const RexSimplifyContext &ctx) {
  std::pair<std::vector<RexId>, std::vector<RexId>> out;
  const auto eqRes = deriveEquivalentPredicates(arena, conjuncts, ctx);
  if (eqRes.contradiction) return out;

  std::vector<RexId> all;
  for (const RexId id : conjuncts) arena.collectConjuncts(id, all);
  for (const RexId d : eqRes.derivedPredicates) all.push_back(d);

  for (const RexId pred : all) {
    std::vector<std::size_t> ords;
    if (!collectReferencedOrdinals(arena, pred, ords) || ords.empty()) continue;
    bool onlyLeft = true;
    bool onlyRight = true;
    for (const std::size_t o : ords) {
      if (o >= leftOutputCount) onlyLeft = false;
      if (o < leftOutputCount) onlyRight = false;
    }
    if (onlyLeft) {
      out.first.push_back(pred);
    } else if (onlyRight) {
      if (const RexId shifted = shiftOrdinals(arena, pred, leftOutputCount))
        out.second.push_back(shifted);
    }
  }
  return out;
}

} // namespace quesail::sql::optimizer
