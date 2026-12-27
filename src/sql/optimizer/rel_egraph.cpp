// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/rel_egraph.hpp"
#include "quesail/sql/compiler/model_ir.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

void hashCombine(std::size_t &seed, std::size_t value) noexcept {
  seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
}

std::string lowerAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string normalizeTableKey(const compiler::ModelTable &t,
                              const compiler::TableDefinition *def) {
  std::string schema;
  std::string name;
  if (def && !def->name.empty()) {
    schema = def->schema;
    name = def->name;
  } else if (!t.name.empty()) {
    name = t.name.back();
    if (t.name.size() >= 2) schema = t.name[t.name.size() - 2];
  } else if (!t.alias.empty()) {
    name = t.alias;
  }
  if (!schema.empty()) return lowerAscii(schema + "." + name);
  return lowerAscii(name);
}

bool isCommutativeOp(std::string_view op) {
  return op == "=" || op == "<>" || op == "+" || op == "*";
}

std::string flipInequality(std::string_view op) {
  if (op == ">") return "<";
  if (op == ">=") return "<=";
  if (op == "<") return ">";
  if (op == "<=") return ">=";
  return {};
}

bool isStrictComparisonOp(std::string_view op) {
  return op == "=" || op == "<>" || op == "!=" ||
         op == "<" || op == "<=" || op == ">" || op == ">=";
}

bool isStrictArithmeticOp(std::string_view op) {
  return op == "+" || op == "-" || op == "*" || op == "/" || op == "||";
}

bool isStrictOnTarget(const RexArena &arena,
                      RexId expr,
                      const std::vector<bool> &targetOrdinals,
                      std::size_t depth) {
  if (expr == 0 || expr >= arena.nodes.size() || depth > 48) return false;
  const RexNode &n = arena.get(expr);
  switch (n.kind) {
  case RexKind::InputRef:
    return n.inputOrdinal < targetOrdinals.size() && targetOrdinals[n.inputOrdinal];
  case RexKind::Unary:
    return n.args.size() == 1 && isStrictOnTarget(arena, n.args[0], targetOrdinals, depth + 1);
  case RexKind::Cast:
    return n.args.size() == 1 && isStrictOnTarget(arena, n.args[0], targetOrdinals, depth + 1);
  case RexKind::Binary:
    if (n.args.size() == 2 && isStrictArithmeticOp(n.text)) {
      return isStrictOnTarget(arena, n.args[0], targetOrdinals, depth + 1) ||
             isStrictOnTarget(arena, n.args[1], targetOrdinals, depth + 1);
    }
    return false;
  default:
    return false;
  }
}

bool isKeySubsumedBy(const std::vector<std::size_t> &key,
                     const std::vector<std::size_t> &available) {
  if (key.empty()) return false;
  for (std::size_t k : key) {
    if (std::find(available.begin(), available.end(), k) == available.end()) {
      return false;
    }
  }
  return true;
}

bool isPureRexKind(RexKind k) {
  return k != RexKind::ModelRef && k != RexKind::Call;
}

} // namespace

bool RelENode::operator==(const RelENode &o) const noexcept {
  return kind == o.kind &&
         join == o.join &&
         setKind == o.setKind &&
         distinct == o.distinct &&
         isDistinctAggregate == o.isDistinctAggregate &&
         tableKey == o.tableKey &&
         predicates == o.predicates &&
         keys == o.keys &&
         children == o.children;
}

std::size_t RelENodeHash::operator()(const RelENode &n) const noexcept {
  std::size_t h = static_cast<std::size_t>(n.kind);
  hashCombine(h, static_cast<std::size_t>(n.join));
  hashCombine(h, static_cast<std::size_t>(n.setKind));
  hashCombine(h, std::hash<bool>{}(n.distinct));
  hashCombine(h, std::hash<bool>{}(n.isDistinctAggregate));
  hashCombine(h, std::hash<std::string>{}(n.tableKey));
  for (RexId p : n.predicates) hashCombine(h, p);
  hashCombine(h, n.keys.size());
  for (RexId k : n.keys) hashCombine(h, k);
  for (EClassId c : n.children) hashCombine(h, c);
  return h;
}

RelDialectCostModel RelDialectCostModel::forDialect(compiler::DialectProfile target) {
  RelDialectCostModel m;
  // SQLite historically and MySQL/generic normalized plans favor LEFT JOIN over RIGHT JOIN.
  const OptimizerDialectPolicy policy = optimizerDialectPolicy(target);
  if (policy.isExactSqlite) {
    m.rightJoinCost = 120.0;
    m.fullJoinCost = 140.0;
    m.leftJoinCost = 12.0;
  } else if (policy.isExactMySql) {
    m.rightJoinCost = 28.0;
    m.leftJoinCost = 14.0;
  }
  return m;
}

RelEGraph::RelEGraph() = default;

bool RelEGraph::isNullRejectingOn(const RexArena &arena,
                                  RexId expr,
                                  const std::vector<bool> &targetOrdinals,
                                  std::size_t depth) {
  if (expr == 0 || expr >= arena.nodes.size() || depth > 48) return false;
  const RexNode &n = arena.get(expr);
  switch (n.kind) {
  case RexKind::InputRef:
    return n.inputOrdinal < targetOrdinals.size() && targetOrdinals[n.inputOrdinal];
  case RexKind::And:
    for (RexId a : n.args) {
      if (isNullRejectingOn(arena, a, targetOrdinals, depth + 1)) return true;
    }
    return false;
  case RexKind::Or:
    if (n.args.empty()) return false;
    for (RexId a : n.args) {
      if (!isNullRejectingOn(arena, a, targetOrdinals, depth + 1)) return false;
    }
    return true;
  case RexKind::IsNotNull:
    return n.args.size() == 1 &&
           isStrictOnTarget(arena, n.args[0], targetOrdinals, depth + 1);
  case RexKind::IsNull:
    return false;
  case RexKind::Not:
    if (n.args.size() == 1) {
      const RexNode &inner = arena.get(n.args[0]);
      if (inner.kind == RexKind::IsNull && inner.args.size() == 1) {
        return isStrictOnTarget(arena, inner.args[0], targetOrdinals, depth + 1);
      }
      if (inner.kind == RexKind::Binary && inner.args.size() == 2 &&
          isStrictComparisonOp(inner.text)) {
        return isStrictOnTarget(arena, inner.args[0], targetOrdinals, depth + 1) ||
               isStrictOnTarget(arena, inner.args[1], targetOrdinals, depth + 1);
      }
    }
    return false;
  case RexKind::Binary:
    if (n.args.size() == 2 && isStrictComparisonOp(n.text)) {
      return isStrictOnTarget(arena, n.args[0], targetOrdinals, depth + 1) ||
             isStrictOnTarget(arena, n.args[1], targetOrdinals, depth + 1);
    }
    return false;
  case RexKind::InList:
    return n.args.size() >= 2 &&
           isStrictOnTarget(arena, n.args[0], targetOrdinals, depth + 1);
  case RexKind::Case:
  case RexKind::Call:
  case RexKind::Null:
  case RexKind::Boolean:
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::String:
  case RexKind::Parameter:
  case RexKind::ModelRef:
  case RexKind::Unary:
  case RexKind::Cast:
    return false;
  }
  return false;
}

EClassId RelEGraph::find(EClassId id) const {
  if (id >= parent_.size()) return id;
  EClassId cur = id;
  while (parent_[cur] != cur) cur = parent_[cur];
  return cur;
}

const RelClassData &RelEGraph::classData(EClassId id) const {
  static const RelClassData kEmpty{};
  const EClassId r = find(id);
  if (r >= classes_.size()) return kEmpty;
  return classes_[r].data;
}

RelENode RelEGraph::canonicalize(const RelENode &n) const {
  RelENode c = n;
  for (EClassId &ch : c.children) ch = find(ch);
  return c;
}

RexId RelEGraph::importRex(const LogicalPlan &plan,
                           RexId id,
                           const std::vector<ColumnRef> &childOutputs,
                           std::size_t depth) {
  if (id == 0 || id >= plan.rex.nodes.size() || depth > 48) {
    RexNode nil;
    nil.kind = RexKind::Null;
    return rex_.intern(std::move(nil));
  }
  const RexNode &src = plan.rex.get(id);
  RexNode dst;
  dst.kind = src.kind;
  dst.intValue = src.intValue;
  dst.doubleValue = src.doubleValue;
  dst.boolValue = src.boolValue;
  dst.distinct = src.distinct;
  dst.inputOrdinal = src.inputOrdinal;
  dst.nullable = (src.kind == RexKind::Boolean || src.kind == RexKind::Int64 ||
                  src.kind == RexKind::Double || src.kind == RexKind::String)
                     ? false
                     : true;
  dst.typeFamily = compiler::TypeFamily::Unknown;
  if (src.kind == RexKind::Binary) {
    dst.text = (src.text == "!=") ? "<>" : src.text;
  } else if (src.kind == RexKind::String || src.kind == RexKind::Unary ||
             src.kind == RexKind::Call || src.kind == RexKind::Cast ||
             src.kind == RexKind::Parameter) {
    dst.text = src.text;
  }
  if (src.kind == RexKind::ModelRef) {
    dst.modelRef = src.modelRef;
    if (src.column.has_value()) {
      for (std::size_t i = 0; i < childOutputs.size(); ++i) {
        if (childOutputs[i].query == src.column->query &&
            childOutputs[i].table == src.column->table &&
            childOutputs[i].name == src.column->name) {
          dst.kind = RexKind::InputRef;
          dst.inputOrdinal = i;
          dst.modelRef = {};
          break;
        }
      }
    }
    return rex_.intern(std::move(dst));
  }
  dst.args.reserve(src.args.size());
  for (RexId a : src.args) {
    dst.args.push_back(importRex(plan, a, childOutputs, depth + 1));
  }
  const RexId rawId = rex_.intern(std::move(dst));
  return canonicalizeRex(rawId);
}

RexId RelEGraph::canonicalizeRex(RexId id) {
  if (id == 0 || id >= rex_.nodes.size()) return id;
  auto it = canonCache_.find(id);
  if (it != canonCache_.end()) return it->second;

  RexNode cur = rex_.get(id);
  if (cur.kind == RexKind::ModelRef) return id;

  std::vector<RexId> newArgs;
  newArgs.reserve(cur.args.size());
  for (RexId a : cur.args) {
    newArgs.push_back(canonicalizeRex(a));
  }

  auto cacheRet = [&](RexId res) -> RexId {
    canonCache_[id] = res;
    return res;
  };
  auto makeBool = [&](bool v) -> RexId {
    RexNode b;
    b.kind = RexKind::Boolean;
    b.boolValue = v;
    b.nullable = false;
    return rex_.intern(std::move(b));
  };

  // Local 3VL-safe algebraic normalizations (no unsafe x=x -> TRUE without non-null proof).
  if (cur.kind == RexKind::Not && newArgs.size() == 1) {
    const RexNode &in = rex_.get(newArgs[0]);
    if (in.kind == RexKind::Boolean) return cacheRet(makeBool(!in.boolValue));
    if (in.kind == RexKind::Not && in.args.size() == 1) return cacheRet(in.args[0]);
    if ((in.kind == RexKind::And || in.kind == RexKind::Or) && in.args.size() == 2) {
      RexNode n0; n0.kind = RexKind::Not; n0.args = {in.args[0]};
      RexNode n1; n1.kind = RexKind::Not; n1.args = {in.args[1]};
      RexNode dm; dm.kind = (in.kind == RexKind::And) ? RexKind::Or : RexKind::And;
      dm.args = {canonicalizeRex(rex_.intern(std::move(n0))),
                 canonicalizeRex(rex_.intern(std::move(n1)))};
      return cacheRet(canonicalizeRex(rex_.intern(std::move(dm))));
    }
    if (in.kind == RexKind::Binary && in.args.size() == 2) {
      std::string neg;
      if (in.text == "=") neg = "<>";
      else if (in.text == "<>") neg = "=";
      else if (in.text == "<") neg = ">=";
      else if (in.text == "<=") neg = ">";
      else if (in.text == ">") neg = "<=";
      else if (in.text == ">=") neg = "<";
      if (!neg.empty()) {
        RexNode flipped = in;
        flipped.text = neg;
        return cacheRet(canonicalizeRex(rex_.intern(std::move(flipped))));
      }
    }
  } else if ((cur.kind == RexKind::And || cur.kind == RexKind::Or) && newArgs.size() == 2) {
    const bool isAnd = (cur.kind == RexKind::And);
    const RexNode &l = rex_.get(newArgs[0]);
    const RexNode &r = rex_.get(newArgs[1]);
    if (l.kind == RexKind::Boolean && l.boolValue == isAnd) return cacheRet(newArgs[1]);
    if (r.kind == RexKind::Boolean && r.boolValue == isAnd) return cacheRet(newArgs[0]);
    if ((l.kind == RexKind::Boolean && l.boolValue != isAnd) ||
        (r.kind == RexKind::Boolean && r.boolValue != isAnd)) {
      return cacheRet(makeBool(!isAnd));
    }
    if (newArgs[0] == newArgs[1]) return cacheRet(newArgs[0]);
    if (newArgs[0] > newArgs[1]) std::swap(newArgs[0], newArgs[1]);
  } else if (cur.kind == RexKind::Binary && newArgs.size() == 2) {
    if (cur.text == "!=") cur.text = "<>";
    const std::string flipped = flipInequality(cur.text);
    if ((cur.text == ">" || cur.text == ">=") && !flipped.empty()) {
      cur.text = flipped;
      std::swap(newArgs[0], newArgs[1]);
    } else if (isCommutativeOp(cur.text) && newArgs[0] > newArgs[1]) {
      std::swap(newArgs[0], newArgs[1]);
    }
  }

  cur.args = std::move(newArgs);
  const RexId res = rex_.intern(std::move(cur));
  canonCache_[id] = res;
  canonCache_[res] = res;
  return res;
}

RexId RelEGraph::remapRexOrdinals(RexId id,
                                  const std::vector<std::size_t> &mapping,
                                  std::size_t depth) {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return 0;
  RexNode n = rex_.get(id);
  if (n.kind == RexKind::ModelRef) return 0;
  if (n.kind == RexKind::InputRef) {
    if (n.inputOrdinal >= mapping.size()) return 0;
    n.inputOrdinal = mapping[n.inputOrdinal];
    return rex_.intern(std::move(n));
  }
  bool changed = false;
  for (RexId &a : n.args) {
    const RexId na = remapRexOrdinals(a, mapping, depth + 1);
    if (!na) return 0;
    if (na != a) changed = true;
    a = na;
  }
  if (!changed) return id;
  return canonicalizeRex(rex_.intern(std::move(n)));
}

RexId RelEGraph::substituteRexInputs(RexId id,
                                     const std::vector<RexId> &replacements,
                                     std::size_t depth) {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return 0;
  RexNode n = rex_.get(id);
  if (n.kind == RexKind::ModelRef) return 0;
  if (n.kind == RexKind::InputRef) {
    if (n.inputOrdinal >= replacements.size()) return 0;
    return replacements[n.inputOrdinal];
  }
  bool changed = false;
  for (RexId &a : n.args) {
    const RexId na = substituteRexInputs(a, replacements, depth + 1);
    if (!na) return 0;
    if (na != a) changed = true;
    a = na;
  }
  if (!changed) return id;
  return canonicalizeRex(rex_.intern(std::move(n)));
}

RexId RelEGraph::shiftRexOrdinals(RexId id, std::int64_t delta, std::size_t depth) {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return 0;
  RexNode n = rex_.get(id);
  if (n.kind == RexKind::ModelRef) return 0;
  if (n.kind == RexKind::InputRef) {
    const std::int64_t next = static_cast<std::int64_t>(n.inputOrdinal) + delta;
    if (next < 0) return 0;
    n.inputOrdinal = static_cast<std::size_t>(next);
    return rex_.intern(std::move(n));
  }
  bool changed = false;
  for (RexId &a : n.args) {
    const RexId na = shiftRexOrdinals(a, delta, depth + 1);
    if (!na) return 0;
    if (na != a) changed = true;
    a = na;
  }
  if (!changed) return id;
  return canonicalizeRex(rex_.intern(std::move(n)));
}

void RelEGraph::collectRexOrdinals(RexId id,
                                   std::unordered_set<std::size_t> &out,
                                   std::size_t depth) const {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return;
  const RexNode &n = rex_.get(id);
  if (n.kind == RexKind::InputRef) {
    out.insert(n.inputOrdinal);
    return;
  }
  for (RexId a : n.args) collectRexOrdinals(a, out, depth + 1);
}

void RelEGraph::splitConjuncts(RexId id, std::vector<RexId> &out, std::size_t depth) const {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return;
  const RexNode &n = rex_.get(id);
  if (n.kind == RexKind::Boolean && n.boolValue) return;
  if (n.kind == RexKind::And && n.args.size() == 2) {
    splitConjuncts(n.args[0], out, depth + 1);
    splitConjuncts(n.args[1], out, depth + 1);
    return;
  }
  out.push_back(id);
}

std::vector<RexId> RelEGraph::buildSwapProjection(std::size_t leftArity,
                                                  std::size_t rightArity) {
  // Original output: [A(0..leftArity-1), B(leftArity..leftArity+rightArity-1)]
  // Swapped child:   [B(0..rightArity-1), A(rightArity..rightArity+leftArity-1)]
  std::vector<RexId> keys;
  keys.reserve(leftArity + rightArity);
  for (std::size_t i = 0; i < leftArity; ++i) {
    RexNode ref;
    ref.kind = RexKind::InputRef;
    ref.inputOrdinal = rightArity + i;
    keys.push_back(rex_.intern(std::move(ref)));
  }
  for (std::size_t i = 0; i < rightArity; ++i) {
    RexNode ref;
    ref.kind = RexKind::InputRef;
    ref.inputOrdinal = i;
    keys.push_back(rex_.intern(std::move(ref)));
  }
  return keys;
}

bool RelEGraph::isIdentityProjection(const RelENode &proj, std::size_t childArity) const {
  if (proj.kind != RelKind::Project || proj.keys.size() != childArity) return false;
  for (std::size_t i = 0; i < childArity; ++i) {
    const RexNode &k = rex_.get(proj.keys[i]);
    if (k.kind != RexKind::InputRef || k.inputOrdinal != i) return false;
  }
  return true;
}

bool RelEGraph::rexAllPure(RexId id, std::size_t depth) const {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return false;
  const RexNode &n = rex_.get(id);
  if (!isPureRexKind(n.kind)) return false;
  for (RexId a : n.args) {
    if (!rexAllPure(a, depth + 1)) return false;
  }
  return true;
}

bool RelEGraph::rexContainsAggregate(RexId id, std::size_t depth) const {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return false;
  const RexNode &n = rex_.get(id);
  if (n.isAggregateCall) return true;
  if (n.kind == RexKind::Call &&
      (n.text == "COUNT" || n.text == "SUM" || n.text == "AVG" ||
       n.text == "MIN" || n.text == "MAX")) {
    return true;
  }
  for (RexId a : n.args) {
    if (rexContainsAggregate(a, depth + 1)) return true;
  }
  return false;
}

RelClassData RelEGraph::computeNodeData(const RelENode &n) const {
  RelClassData d;
  d.outputArity = n.outputs.size();
  if (n.kind == RelKind::Scan) {
    if (!n.tableKey.empty()) d.referencedTables.insert(n.tableKey);
    d.nonNullOutputs.assign(d.outputArity, false);
    return d;
  }
  if (n.kind == RelKind::Filter && n.children.size() == 1) {
    const RelClassData &cd = classData(n.children[0]);
    d.outputArity = cd.outputArity;
    d.nonNullOutputs = cd.nonNullOutputs;
    d.uniqueKeyOrdinals = cd.uniqueKeyOrdinals;
    d.isDistinct = cd.isDistinct;
    d.referencedTables = cd.referencedTables;
    return d;
  }
  if (n.kind == RelKind::Project && n.children.size() == 1) {
    const RelClassData &cd = classData(n.children[0]);
    d.outputArity = n.keys.size();
    d.referencedTables = cd.referencedTables;
    d.nonNullOutputs.assign(d.outputArity, false);
    std::vector<std::size_t> forwardedOrdinals;
    for (std::size_t i = 0; i < n.keys.size(); ++i) {
      const RexNode &k = rex_.get(n.keys[i]);
      if (k.kind == RexKind::InputRef) {
        forwardedOrdinals.push_back(k.inputOrdinal);
        if (k.inputOrdinal < cd.nonNullOutputs.size() && cd.nonNullOutputs[k.inputOrdinal]) {
          d.nonNullOutputs[i] = true;
        }
      } else if (!k.nullable) {
        d.nonNullOutputs[i] = true;
      }
    }
    if (!cd.uniqueKeyOrdinals.empty() &&
        isKeySubsumedBy(cd.uniqueKeyOrdinals, forwardedOrdinals)) {
      std::vector<std::size_t> mapped;
      for (std::size_t uk : cd.uniqueKeyOrdinals) {
        for (std::size_t i = 0; i < n.keys.size(); ++i) {
          const RexNode &k = rex_.get(n.keys[i]);
          if (k.kind == RexKind::InputRef && k.inputOrdinal == uk) {
            mapped.push_back(i);
            break;
          }
        }
      }
      if (mapped.size() == cd.uniqueKeyOrdinals.size()) {
        d.uniqueKeyOrdinals = std::move(mapped);
        d.isDistinct = true;
      }
    }
    return d;
  }
  if (n.kind == RelKind::Join && n.children.size() == 2) {
    const RelClassData &ld = classData(n.children[0]);
    const RelClassData &rd = classData(n.children[1]);
    d.outputArity = ld.outputArity + rd.outputArity;
    d.referencedTables = ld.referencedTables;
    d.referencedTables.insert(rd.referencedTables.begin(), rd.referencedTables.end());
    d.nonNullOutputs.assign(d.outputArity, false);
    const bool leftPreservesNullability =
        n.join == compiler::JoinKind::Inner || n.join == compiler::JoinKind::Cross ||
        n.join == compiler::JoinKind::Left;
    const bool rightPreservesNullability =
        n.join == compiler::JoinKind::Inner || n.join == compiler::JoinKind::Cross ||
        n.join == compiler::JoinKind::Right;
    if (leftPreservesNullability) {
      for (std::size_t i = 0; i < ld.nonNullOutputs.size() && i < d.outputArity; ++i) {
        d.nonNullOutputs[i] = ld.nonNullOutputs[i];
      }
    }
    if (rightPreservesNullability) {
      for (std::size_t i = 0; i < rd.nonNullOutputs.size() && ld.outputArity + i < d.outputArity; ++i) {
        d.nonNullOutputs[ld.outputArity + i] = rd.nonNullOutputs[i];
      }
    }
    d.isDistinct = false;
    return d;
  }
  if (n.kind == RelKind::Aggregate && n.children.size() == 1) {
    const RelClassData &cd = classData(n.children[0]);
    d.referencedTables = cd.referencedTables;
    d.outputArity = n.outputs.empty() ? cd.outputArity : n.outputs.size();
    d.nonNullOutputs.assign(d.outputArity, false);
    if (n.isDistinctAggregate || n.distinct) d.isDistinct = true;
    return d;
  }
  if (n.kind == RelKind::SetOperation) {
    for (EClassId ch : n.children) {
      const RelClassData &cd = classData(ch);
      if (d.outputArity == 0) d.outputArity = cd.outputArity;
      d.referencedTables.insert(cd.referencedTables.begin(), cd.referencedTables.end());
    }
    d.nonNullOutputs.assign(d.outputArity, false);
    d.isDistinct = n.distinct;
    return d;
  }
  d.nonNullOutputs.assign(d.outputArity, false);
  for (EClassId ch : n.children) {
    const RelClassData &cd = classData(ch);
    d.referencedTables.insert(cd.referencedTables.begin(), cd.referencedTables.end());
  }
  return d;
}

bool RelEGraph::mergeClassData(RelClassData &dst, const RelClassData &src) {
  bool changed = false;
  if (dst.outputArity == 0 && src.outputArity > 0) {
    dst.outputArity = src.outputArity;
    changed = true;
  }
  if (dst.nonNullOutputs.size() < src.nonNullOutputs.size()) {
    dst.nonNullOutputs.resize(src.nonNullOutputs.size(), false);
    changed = true;
  }
  for (std::size_t i = 0; i < src.nonNullOutputs.size(); ++i) {
    if (src.nonNullOutputs[i] && !dst.nonNullOutputs[i]) {
      dst.nonNullOutputs[i] = true;
      changed = true;
    }
  }
  if (!src.uniqueKeyOrdinals.empty() &&
      (dst.uniqueKeyOrdinals.empty() ||
       src.uniqueKeyOrdinals.size() < dst.uniqueKeyOrdinals.size())) {
    dst.uniqueKeyOrdinals = src.uniqueKeyOrdinals;
    changed = true;
  }
  if (src.isDistinct && !dst.isDistinct) {
    dst.isDistinct = true;
    changed = true;
  }
  for (const auto &t : src.referencedTables) {
    if (dst.referencedTables.insert(t).second) changed = true;
  }
  return changed;
}

EClassId RelEGraph::addNode(RelENode node) {
  if (node.kind == RelKind::Filter || node.kind == RelKind::Join) {
    std::vector<RexId> flat;
    for (RexId p : node.predicates) splitConjuncts(canonicalizeRex(p), flat);
    std::sort(flat.begin(), flat.end());
    flat.erase(std::unique(flat.begin(), flat.end()), flat.end());
    node.predicates = std::move(flat);
  }
  RelENode canon = canonicalize(node);
  const auto it = memo_.find(canon);
  if (it != memo_.end()) {
    const EClassId existing = find(it->second);
    RelClassData incoming = computeNodeData(canon);
    mergeClassData(classes_[existing].data, incoming);
    return existing;
  }

  const EClassId id = static_cast<EClassId>(classes_.size());
  parent_.push_back(id);
  EClass cls;
  cls.data = computeNodeData(canon);
  cls.nodes.push_back(canon);
  classes_.push_back(std::move(cls));
  memo_.emplace(canon, id);
  for (EClassId ch : canon.children) {
    if (ch < classes_.size()) {
      classes_[ch].parents.emplace_back(canon, id);
    }
  }
  return id;
}

EClassId RelEGraph::merge(EClassId a, EClassId b) {
  EClassId ra = find(a);
  EClassId rb = find(b);
  if (ra == rb) return ra;
  if (classes_[ra].nodes.size() < classes_[rb].nodes.size()) {
    std::swap(ra, rb);
  }
  parent_[rb] = ra;
  auto &dst = classes_[ra];
  auto &src = classes_[rb];
  dst.nodes.insert(dst.nodes.end(), src.nodes.begin(), src.nodes.end());
  dst.parents.insert(dst.parents.end(), src.parents.begin(), src.parents.end());
  mergeClassData(dst.data, src.data);
  src.nodes.clear();
  src.parents.clear();
  worklist_.push_back(ra);
  ++unionsApplied_;
  return ra;
}

void RelEGraph::rebuild() {
  while (!worklist_.empty()) {
    std::vector<EClassId> todo;
    todo.swap(worklist_);
    for (EClassId id : todo) {
      const EClassId root = find(id);
      auto parents = std::move(classes_[root].parents);
      classes_[root].parents.clear();
      for (const auto &entry : parents) {
        memo_.erase(entry.first);
        RelENode canon = canonicalize(entry.first);
        const EClassId owner = find(entry.second);
        const auto it = memo_.find(canon);
        if (it != memo_.end()) {
          merge(owner, it->second);
        } else {
          memo_.emplace(canon, owner);
          classes_[owner].parents.emplace_back(canon, owner);
        }
      }
    }
  }
  for (std::size_t i = 0; i < classes_.size(); ++i) {
    if (find(static_cast<EClassId>(i)) != i) continue;
    auto &nodes = classes_[i].nodes;
    for (RelENode &n : nodes) n = canonicalize(n);
    std::vector<RelENode> unique;
    std::unordered_set<RelENode, RelENodeHash> seen;
    unique.reserve(nodes.size());
    for (auto &n : nodes) {
      if (seen.insert(n).second) unique.push_back(std::move(n));
    }
    nodes = std::move(unique);
  }
}

EClassId RelEGraph::addPlan(const LogicalPlan &plan,
                            RelId root,
                            const compiler::CatalogSnapshot *catalog) {
  if (root == 0 || root >= plan.nodes.size()) return kInvalidEClass;
  std::unordered_map<RelId, EClassId> visited;
  return addPlanRecursive(plan, root, catalog, visited, 0);
}

EClassId RelEGraph::addPlanRecursive(const LogicalPlan &plan,
                                     RelId relId,
                                     const compiler::CatalogSnapshot *catalog,
                                     std::unordered_map<RelId, EClassId> &visited,
                                     std::size_t depth) {
  if (relId == 0 || relId >= plan.nodes.size() || depth > 64) return kInvalidEClass;
  auto it = visited.find(relId);
  if (it != visited.end()) return find(it->second);

  const RelNode &rn = plan.nodes[relId];
  RelENode en;
  en.kind = rn.kind;
  en.join = rn.join;
  en.setKind = rn.setKind;
  en.distinct = rn.distinct;
  en.query = rn.query;
  en.tableIndex = rn.table;
  en.outputs = rn.outputs;
  en.sourceRelId = relId;

  std::vector<ColumnRef> combinedInputs;
  for (RelId ch : rn.inputs) {
    const EClassId ec = addPlanRecursive(plan, ch, catalog, visited, depth + 1);
    if (ec == kInvalidEClass) return kInvalidEClass;
    en.children.push_back(ec);
    if (ch < plan.nodes.size()) {
      const auto &co = plan.nodes[ch].outputs;
      combinedInputs.insert(combinedInputs.end(), co.begin(), co.end());
    }
  }

  for (RexId p : rn.rexPredicates) {
    en.predicates.push_back(importRex(plan, p, combinedInputs));
  }

  if (rn.kind == RelKind::Project && rn.inputs.size() == 1) {
    // Expand bare SELECT * into explicit InputRefs when matching child output arity.
    bool expandedStar = false;
    if (rn.rexKeys.size() == 1 && rn.rexKeys[0] > 0 && rn.rexKeys[0] < plan.rex.nodes.size()) {
      const RexNode &k0 = plan.rex.get(rn.rexKeys[0]);
      if (k0.kind == RexKind::ModelRef && k0.modelRef.query > 0 &&
          k0.modelRef.query <= plan.program.queries.size()) {
        const auto &q = plan.program.queries[k0.modelRef.query - 1];
        if (k0.modelRef.expression > 0 && k0.modelRef.expression < q.expressions.size() &&
            q.expressions[k0.modelRef.expression].kind == compiler::ModelExprKind::Star &&
            rn.outputs.size() == combinedInputs.size()) {
          for (std::size_t i = 0; i < combinedInputs.size(); ++i) {
            RexNode ref;
            ref.kind = RexKind::InputRef;
            ref.inputOrdinal = i;
            en.keys.push_back(rex_.intern(std::move(ref)));
          }
          expandedStar = true;
        }
      }
    }
    if (!expandedStar) {
      for (RexId k : rn.rexKeys) {
        en.keys.push_back(importRex(plan, k, combinedInputs));
      }
    }
  } else {
    for (RexId k : rn.rexKeys) {
      en.keys.push_back(importRex(plan, k, combinedInputs));
    }
  }

  if (rn.kind == RelKind::Aggregate && rn.distinct && rn.rexGroupingSets.empty()) {
    bool hasAgg = false;
    for (RexId k : en.keys) {
      if (rexContainsAggregate(k)) hasAgg = true;
    }
    if (!hasAgg && !en.children.empty()) {
      en.isDistinctAggregate = true;
    }
  }

  RelClassData scanMeta;
  bool hasScanMeta = false;
  if (rn.kind == RelKind::Scan && rn.query > 0 && rn.query <= plan.program.queries.size() &&
      rn.table.has_value()) {
    const auto &q = plan.program.queries[rn.query - 1];
    if (*rn.table < q.tables.size()) {
      const auto &tbl = q.tables[*rn.table];
      std::optional<compiler::TableDefinition> catalogCopy;
      const compiler::TableDefinition *def = tbl.definition.get();
      if ((!def || !def->primaryKeyKnown) && catalog) {
        compiler::NameResolutionContext ctx;
        ctx.dialect = plan.program.sourceDialect;
        if (def) {
          ctx.database = def->database;
          ctx.schema = def->schema;
        }
        catalogCopy = catalog->findTable(ctx, tbl.name);
        if (catalogCopy) def = &(*catalogCopy);
      }
      en.tableKey = normalizeTableKey(tbl, def);
      hasScanMeta = true;
      scanMeta.outputArity = rn.outputs.size();
      scanMeta.nonNullOutputs.assign(scanMeta.outputArity, false);
      if (!en.tableKey.empty()) scanMeta.referencedTables.insert(en.tableKey);
      if (def) {
        for (std::size_t i = 0; i < rn.outputs.size(); ++i) {
          for (const auto &col : def->columns) {
            if (lowerAscii(col.name) == lowerAscii(rn.outputs[i].name)) {
              if (col.nonNullKnown) scanMeta.nonNullOutputs[i] = true;
              break;
            }
          }
        }
        auto resolveKeyOrds = [&](const std::vector<std::string> &keyCols) {
          std::vector<std::size_t> ords;
          for (const auto &kn : keyCols) {
            bool found = false;
            for (std::size_t i = 0; i < rn.outputs.size(); ++i) {
              if (lowerAscii(rn.outputs[i].name) == lowerAscii(kn)) {
                ords.push_back(i);
                found = true;
                break;
              }
            }
            if (!found) return std::vector<std::size_t>{};
          }
          return ords;
        };
        if (def->primaryKeyKnown && !def->primaryKey.empty()) {
          auto pkOrds = resolveKeyOrds(def->primaryKey);
          if (!pkOrds.empty()) {
            for (std::size_t ord : pkOrds) {
              if (ord < scanMeta.nonNullOutputs.size()) scanMeta.nonNullOutputs[ord] = true;
            }
            scanMeta.uniqueKeyOrdinals = std::move(pkOrds);
            scanMeta.isDistinct = true;
          }
        }
        if (scanMeta.uniqueKeyOrdinals.empty()) {
          for (const auto &uk : def->strictUniqueKeys) {
            auto ukOrds = resolveKeyOrds(uk);
            if (ukOrds.empty()) continue;
            bool allNotNull = true;
            for (std::size_t ord : ukOrds) {
              if (ord >= scanMeta.nonNullOutputs.size() || !scanMeta.nonNullOutputs[ord]) {
                allNotNull = false;
                break;
              }
            }
            if (allNotNull) {
              scanMeta.uniqueKeyOrdinals = std::move(ukOrds);
              scanMeta.isDistinct = true;
              break;
            }
          }
        }
      }
    }
  }

  const EClassId id = addNode(std::move(en));
  if (hasScanMeta) mergeClassData(classes_[find(id)].data, scanMeta);
  visited.emplace(relId, id);
  return id;
}

RelEGraphStats RelEGraph::saturate(const RelEGraphLimits &limits) {
  RelEGraphStats stats;
  const std::size_t startUnions = unionsApplied_;

  auto atBudget = [&]() {
    return memo_.size() >= limits.maxENodes || classes_.size() >= limits.maxEClasses;
  };
  auto makeFilter = [&](EClassId child, std::vector<RexId> preds,
                        compiler::QueryId query,
                        std::vector<ColumnRef> outputs = {}) -> EClassId {
    if (preds.empty()) return child;
    RelENode f;
    f.kind = RelKind::Filter;
    f.children = {child};
    f.predicates = std::move(preds);
    f.query = query;
    f.outputs = std::move(outputs);
    return addNode(std::move(f));
  };

  for (std::size_t iter = 0; iter < limits.maxIterations; ++iter) {
    stats.iterations = iter + 1;
    const std::size_t beforeUnions = unionsApplied_;
    const std::size_t beforeNodes = memo_.size();
    std::vector<std::pair<EClassId, EClassId>> pendingMerges;

    const std::size_t classCount = classes_.size();
    for (std::size_t cid = 0; cid < classCount; ++cid) {
      if (atBudget()) break;
      const EClassId cRoot = static_cast<EClassId>(cid);
      if (find(cRoot) != cRoot) continue;
      const auto snapshot = classes_[cRoot].nodes;
      for (const auto &n : snapshot) {
        if (atBudget()) break;

        // 1. Inner/Cross Join Commutativity & 2. Right Join <-> Left Join Normalization
        if (n.kind == RelKind::Join && n.children.size() == 2 &&
            (n.join == compiler::JoinKind::Inner ||
             n.join == compiler::JoinKind::Cross ||
             n.join == compiler::JoinKind::Right ||
             n.join == compiler::JoinKind::Left)) {
          const EClassId leftId = find(n.children[0]);
          const EClassId rightId = find(n.children[1]);
          const std::size_t leftArity = classData(leftId).outputArity;
          const std::size_t rightArity = classData(rightId).outputArity;
          if (leftArity > 0 && rightArity > 0 &&
              (n.join == compiler::JoinKind::Inner ||
               n.join == compiler::JoinKind::Cross ||
               n.join == compiler::JoinKind::Right)) {
            std::vector<std::size_t> swapMap(leftArity + rightArity, 0);
            for (std::size_t i = 0; i < leftArity; ++i) swapMap[i] = rightArity + i;
            for (std::size_t i = 0; i < rightArity; ++i) swapMap[leftArity + i] = i;
            bool ok = true;
            std::vector<RexId> swappedPreds;
            swappedPreds.reserve(n.predicates.size());
            for (RexId p : n.predicates) {
              const RexId sp = remapRexOrdinals(p, swapMap);
              if (!sp) { ok = false; break; }
              swappedPreds.push_back(sp);
            }
            if (ok) {
              RelENode swapped;
              swapped.kind = RelKind::Join;
              swapped.join = (n.join == compiler::JoinKind::Right)
                                 ? compiler::JoinKind::Left
                                 : n.join;
              swapped.children = {rightId, leftId};
              swapped.predicates = std::move(swappedPreds);
              swapped.query = n.query;
              const EClassId jSwapped = addNode(std::move(swapped));
              RelENode comp;
              comp.kind = RelKind::Project;
              comp.children = {jSwapped};
              comp.keys = buildSwapProjection(leftArity, rightArity);
              comp.outputs = n.outputs;
              comp.query = n.query;
              pendingMerges.emplace_back(cRoot, addNode(std::move(comp)));
            }
          }

          // 3. Inner Join Associativity: (A ⋈_p1 B) ⋈_p2 C <-> A ⋈_p1' (B ⋈_p2' C)
          if (n.join == compiler::JoinKind::Inner && leftArity > 0 && rightArity > 0) {
            const auto leftSnap = classes_[leftId].nodes;
            for (const auto &ln : leftSnap) {
              if (atBudget()) break;
              if (ln.kind != RelKind::Join || ln.join != compiler::JoinKind::Inner ||
                  ln.children.size() != 2) {
                continue;
              }
              const EClassId aId = find(ln.children[0]);
              const EClassId bId = find(ln.children[1]);
              const EClassId cId = rightId;
              const std::size_t aArity = classData(aId).outputArity;
              const std::size_t bArity = classData(bId).outputArity;
              if (aArity == 0 || bArity == 0 || aArity + bArity != leftArity) continue;

              std::vector<RexId> pBC;
              std::vector<RexId> pOuter;
              for (RexId p : ln.predicates) pOuter.push_back(p);
              bool ok = true;
              for (RexId p : n.predicates) {
                std::unordered_set<std::size_t> ords;
                collectRexOrdinals(p, ords);
                bool onlyBC = !ords.empty();
                for (std::size_t o : ords) {
                  if (o < aArity) { onlyBC = false; break; }
                }
                if (onlyBC && rexAllPure(p)) {
                  const RexId shifted = shiftRexOrdinals(p, -static_cast<std::int64_t>(aArity));
                  if (!shifted) { ok = false; break; }
                  pBC.push_back(shifted);
                } else {
                  pOuter.push_back(p);
                }
              }
              if (ok) {
                RelENode inner;
                inner.kind = RelKind::Join;
                inner.join = compiler::JoinKind::Inner;
                inner.children = {bId, cId};
                inner.predicates = std::move(pBC);
                inner.query = n.query;
                const EClassId bcId = addNode(std::move(inner));
                RelENode outer;
                outer.kind = RelKind::Join;
                outer.join = compiler::JoinKind::Inner;
                outer.children = {aId, bcId};
                outer.predicates = std::move(pOuter);
                outer.outputs = n.outputs;
                outer.query = n.query;
                pendingMerges.emplace_back(cRoot, addNode(std::move(outer)));
              }
            }
          }
        }

        // 4, 5, 6. Filter Merge, Pushdown, and Outer-to-Inner Strengthening
        if (n.kind == RelKind::Filter && n.children.size() == 1) {
          const EClassId childId = find(n.children[0]);
          const auto childSnap = classes_[childId].nodes;
          for (const auto &cn : childSnap) {
            if (atBudget()) break;
            // 4. Filter Merge: Filter(P1, Filter(P2, X)) -> Filter(P1 AND P2, X)
            if (cn.kind == RelKind::Filter && cn.children.size() == 1) {
              RelENode merged;
              merged.kind = RelKind::Filter;
              merged.children = {find(cn.children[0])};
              merged.predicates = n.predicates;
              merged.predicates.insert(merged.predicates.end(),
                                       cn.predicates.begin(), cn.predicates.end());
              merged.outputs = n.outputs;
              merged.query = n.query;
              pendingMerges.emplace_back(cRoot, addNode(std::move(merged)));
            }
            // Filter pushdown through Project (supports compensating swap projections).
            if (cn.kind == RelKind::Project && cn.children.size() == 1 && !cn.keys.empty()) {
              bool ok = true;
              std::vector<RexId> pushed;
              pushed.reserve(n.predicates.size());
              for (RexId p : n.predicates) {
                if (!rexAllPure(p)) { ok = false; break; }
                const RexId sub = substituteRexInputs(p, cn.keys);
                if (!sub) { ok = false; break; }
                pushed.push_back(sub);
              }
              if (ok) {
                RelENode fBelow;
                fBelow.kind = RelKind::Filter;
                fBelow.children = {find(cn.children[0])};
                fBelow.predicates = std::move(pushed);
                fBelow.query = n.query;
                const EClassId fId = addNode(std::move(fBelow));
                RelENode pAbove = cn;
                pAbove.children = {fId};
                pAbove.outputs = n.outputs;
                pendingMerges.emplace_back(cRoot, addNode(std::move(pAbove)));
              }
            }
            // 5 & 6. Filter over Join
            if (cn.kind == RelKind::Join && cn.children.size() == 2) {
              const EClassId leftId = find(cn.children[0]);
              const EClassId rightId = find(cn.children[1]);
              const std::size_t leftArity = classData(leftId).outputArity;
              const std::size_t rightArity = classData(rightId).outputArity;
              const std::size_t totalArity = leftArity + rightArity;

              // 6. Outer-to-Inner Join Strengthening (sound NULL-rejection proof ONLY)
              if (cn.join == compiler::JoinKind::Left && leftArity > 0 && rightArity > 0) {
                std::vector<bool> rightMask(totalArity, false);
                for (std::size_t i = leftArity; i < totalArity; ++i) rightMask[i] = true;
                bool nullRejecting = false;
                for (RexId p : n.predicates) {
                  if (isNullRejectingOn(rex_, p, rightMask)) {
                    nullRejecting = true;
                    break;
                  }
                }
                if (nullRejecting) {
                  RelENode inner = cn;
                  inner.join = compiler::JoinKind::Inner;
                  const EClassId innerId = addNode(std::move(inner));
                  RelENode fNew = n;
                  fNew.children = {innerId};
                  pendingMerges.emplace_back(cRoot, addNode(std::move(fNew)));
                }
              }

              // 5a/5b. Push single-side conjuncts past Inner/Cross (both sides) or Left (LEFT side only).
              const bool canPushRight =
                  cn.join == compiler::JoinKind::Inner || cn.join == compiler::JoinKind::Cross;
              if ((canPushRight || cn.join == compiler::JoinKind::Left) &&
                  leftArity > 0 && (!canPushRight || rightArity > 0)) {
                std::vector<RexId> pushL, pushR, stay;
                for (RexId p : n.predicates) {
                  if (!rexAllPure(p)) { stay.push_back(p); continue; }
                  std::unordered_set<std::size_t> ords;
                  collectRexOrdinals(p, ords);
                  bool inL = false, inR = false;
                  for (std::size_t o : ords) (o < leftArity ? inL : inR) = true;
                  if (inL && !inR) {
                    pushL.push_back(p);
                  } else if (canPushRight && inR && !inL) {
                    const RexId shifted = shiftRexOrdinals(p, -static_cast<std::int64_t>(leftArity));
                    if (shifted) pushR.push_back(shifted);
                    else stay.push_back(p);
                  } else {
                    stay.push_back(p);
                  }
                }
                if (!pushL.empty() || !pushR.empty()) {
                  RelENode newJ = cn;
                  newJ.children = {makeFilter(leftId, std::move(pushL), n.query),
                                   makeFilter(rightId, std::move(pushR), n.query)};
                  const EClassId jId = addNode(std::move(newJ));
                  pendingMerges.emplace_back(
                      cRoot, makeFilter(jId, std::move(stay), n.query, n.outputs));
                }
              }
            }
            // 5c. Push Filter into both branches of UnionAll
            if (cn.kind == RelKind::SetOperation &&
                cn.setKind == compiler::SetKind::Union && !cn.distinct &&
                cn.children.size() == 2) {
              RelENode newU = cn;
              newU.children = {makeFilter(find(cn.children[0]), n.predicates, n.query),
                               makeFilter(find(cn.children[1]), n.predicates, n.query)};
              pendingMerges.emplace_back(cRoot, addNode(std::move(newU)));
            }
          }
        }

        // 7. Redundant DISTINCT / Group-by-Key Elimination
        if (n.kind == RelKind::Aggregate && n.isDistinctAggregate && n.children.size() == 1) {
          const EClassId childId = find(n.children[0]);
          const RelClassData &cd = classData(childId);
          if (cd.isDistinct &&
              (n.outputs.empty() || n.outputs.size() == cd.outputArity)) {
            bool allNonAgg = true;
            for (RexId k : n.keys) {
              if (rexContainsAggregate(k)) { allNonAgg = false; break; }
            }
            if (allNonAgg) {
              pendingMerges.emplace_back(cRoot, childId);
            }
          }
        }

        // 8. Identity / Double Project Merge
        if (n.kind == RelKind::Project && n.children.size() == 1) {
          const EClassId childId = find(n.children[0]);
          const std::size_t childArity = classData(childId).outputArity;
          if (childArity > 0 && isIdentityProjection(n, childArity)) {
            pendingMerges.emplace_back(cRoot, childId);
          }
          const auto childSnap = classes_[childId].nodes;
          for (const auto &cn : childSnap) {
            if (atBudget()) break;
            if (cn.kind == RelKind::Project && cn.children.size() == 1 && !cn.keys.empty()) {
              bool ok = true;
              std::vector<RexId> composed;
              composed.reserve(n.keys.size());
              for (RexId k : n.keys) {
                if (!rexAllPure(k)) { ok = false; break; }
                const RexId sub = substituteRexInputs(k, cn.keys);
                if (!sub) { ok = false; break; }
                composed.push_back(sub);
              }
              if (ok) {
                RelENode merged;
                merged.kind = RelKind::Project;
                merged.children = {find(cn.children[0])};
                merged.keys = std::move(composed);
                merged.outputs = n.outputs;
                merged.query = n.query;
                pendingMerges.emplace_back(cRoot, addNode(std::move(merged)));
              }
            }
          }
        }
      }
    }

    for (const auto &m : pendingMerges) merge(m.first, m.second);
    rebuild();
    if (unionsApplied_ == beforeUnions && memo_.size() == beforeNodes) {
      stats.saturated = true;
      break;
    }
  }

  stats.eClasses = eClassCount();
  stats.eNodes = eNodeCount();
  stats.unionsApplied = unionsApplied_ - startUnions;
  return stats;
}

bool RelEGraph::areEquivalent(EClassId a, EClassId b) const {
  return find(a) == find(b);
}

std::size_t RelEGraph::eClassCount() const {
  std::size_t count = 0;
  for (std::size_t i = 0; i < classes_.size(); ++i) {
    if (find(static_cast<EClassId>(i)) == i) ++count;
  }
  return count;
}

double RelEGraph::nodeCost(const RelENode &n, const RelDialectCostModel &model) const {
  switch (n.kind) {
  case RelKind::Scan:
    return model.scanCost;
  case RelKind::Filter:
    return model.filterCost;
  case RelKind::Project:
    return model.projectCost;
  case RelKind::Join:
    switch (n.join) {
    case compiler::JoinKind::Cross: return model.crossJoinCost;
    case compiler::JoinKind::Left: return model.leftJoinCost;
    case compiler::JoinKind::Right: return model.rightJoinCost;
    case compiler::JoinKind::Full: return model.fullJoinCost;
    default: return model.innerJoinCost;
    }
  case RelKind::Aggregate:
    return n.isDistinctAggregate ? model.distinctCost : model.aggregateCost;
  case RelKind::SetOperation:
    return model.setOperationCost;
  default:
    return model.otherCost;
  }
}

bool RelEGraph::nodeSupportsExtraction(const RelENode &n) const {
  switch (n.kind) {
  case RelKind::Scan:
  case RelKind::Filter:
  case RelKind::Project:
  case RelKind::Join:
  case RelKind::Aggregate:
  case RelKind::SetOperation:
    return true;
  default:
    return false;
  }
}

RexId RelEGraph::exportRex(RexId id,
                           RexArena &outArena,
                           const std::vector<ColumnRef> &childOutputs,
                           std::unordered_map<RexId, RexId> &cache,
                           std::size_t depth) const {
  if (id == 0 || id >= rex_.nodes.size() || depth > 48) return 0;
  auto it = cache.find(id);
  if (it != cache.end()) return it->second;
  RexNode out = rex_.get(id);
  if (out.kind == RexKind::InputRef && out.inputOrdinal < childOutputs.size()) {
    out.column = childOutputs[out.inputOrdinal];
  }
  out.args.clear();
  const RexNode &src = rex_.get(id);
  out.args.reserve(src.args.size());
  for (RexId a : src.args) {
    const RexId ea = exportRex(a, outArena, childOutputs, cache, depth + 1);
    if (!ea) return 0;
    out.args.push_back(ea);
  }
  const RexId res = outArena.intern(std::move(out));
  cache[id] = res;
  return res;
}

LogicalPlan RelEGraph::extractBestPlan(EClassId root,
                                       const LogicalPlan &basePlan,
                                       compiler::DialectProfile target,
                                       const RelDialectCostModel *customCost) const {
  LogicalPlan out;
  out.program = basePlan.program;
  out.nodes.emplace_back(); // Reserve ID 0.
  out.rex = basePlan.rex;
  if (root == kInvalidEClass || root >= classes_.size()) {
    return basePlan;
  }

  const RelDialectCostModel model =
      customCost ? *customCost : RelDialectCostModel::forDialect(target);
  const std::size_t nClasses = classes_.size();
  constexpr double kInf = std::numeric_limits<double>::infinity();
  std::vector<double> bestCost(nClasses, kInf);
  std::vector<const RelENode *> bestNode(nClasses, nullptr);

  // Iterative fixed-point extraction safely breaks cycles inside e-classes.
  for (std::size_t round = 0; round < nClasses + 1; ++round) {
    bool changed = false;
    for (std::size_t cid = 0; cid < nClasses; ++cid) {
      if (find(static_cast<EClassId>(cid)) != cid) continue;
      for (const auto &node : classes_[cid].nodes) {
        double c = nodeCost(node, model);
        bool valid = true;
        for (EClassId ch : node.children) {
          const EClassId rc = find(ch);
          if (rc >= nClasses || !std::isfinite(bestCost[rc])) {
            valid = false;
            break;
          }
          c += bestCost[rc];
        }
        if (valid && c < bestCost[cid]) {
          bestCost[cid] = c;
          bestNode[cid] = &node;
          changed = true;
        }
      }
    }
    if (!changed) break;
  }

  const EClassId rootCls = find(root);
  if (rootCls >= nClasses || !bestNode[rootCls]) {
    return basePlan;
  }

  std::unordered_map<EClassId, RelId> built;
  std::unordered_map<RexId, RexId> rexCache;

  std::function<RelId(EClassId, std::size_t)> emit =
      [&](EClassId cid, std::size_t depth) -> RelId {
    const EClassId r = find(cid);
    auto it = built.find(r);
    if (it != built.end()) return it->second;
    if (depth > 64 || r >= nClasses || !bestNode[r]) return 0;

    const RelENode &chosen = *bestNode[r];
    RelNode rn;
    if (chosen.sourceRelId > 0 && chosen.sourceRelId < basePlan.nodes.size() &&
        !nodeSupportsExtraction(chosen)) {
      rn = basePlan.nodes[chosen.sourceRelId];
      rn.inputs.clear();
      for (EClassId ch : chosen.children) {
        const RelId cidOut = emit(ch, depth + 1);
        if (!cidOut) return 0;
        rn.inputs.push_back(cidOut);
      }
      out.nodes.push_back(std::move(rn));
      const RelId id = static_cast<RelId>(out.nodes.size() - 1);
      built[r] = id;
      return id;
    }

    rn.kind = chosen.kind;
    rn.join = chosen.join;
    rn.setKind = chosen.setKind;
    rn.distinct = chosen.distinct;
    rn.query = chosen.query;
    rn.table = chosen.tableIndex;

    std::vector<ColumnRef> combinedInputs;
    for (EClassId ch : chosen.children) {
      const RelId cidOut = emit(ch, depth + 1);
      if (!cidOut) return 0;
      rn.inputs.push_back(cidOut);
      const auto &co = out.nodes[cidOut].outputs;
      combinedInputs.insert(combinedInputs.end(), co.begin(), co.end());
    }

    if (chosen.kind == RelKind::Scan) {
      if (chosen.sourceRelId > 0 && chosen.sourceRelId < basePlan.nodes.size()) {
        rn.scanSource = basePlan.nodes[chosen.sourceRelId].scanSource;
        rn.origin = basePlan.nodes[chosen.sourceRelId].origin;
      }
      rn.outputs = chosen.outputs;
    } else if (chosen.kind == RelKind::Filter || chosen.kind == RelKind::Join) {
      rn.outputs = combinedInputs;
      for (RexId p : chosen.predicates) {
        const RexId ep = exportRex(p, out.rex, combinedInputs, rexCache);
        if (!ep) return 0;
        rn.rexPredicates.push_back(ep);
      }
    } else if (chosen.kind == RelKind::Project) {
      for (RexId k : chosen.keys) {
        const RexId ek = exportRex(k, out.rex, combinedInputs, rexCache);
        if (!ek) return 0;
        rn.rexKeys.push_back(ek);
      }
      if (!chosen.outputs.empty() && chosen.outputs.size() == chosen.keys.size()) {
        rn.outputs = chosen.outputs;
      } else {
        for (std::size_t i = 0; i < chosen.keys.size(); ++i) {
          const RexNode &kn = rex_.get(chosen.keys[i]);
          if (kn.kind == RexKind::InputRef && kn.inputOrdinal < combinedInputs.size()) {
            rn.outputs.push_back(combinedInputs[kn.inputOrdinal]);
          } else {
            rn.outputs.push_back({chosen.query, 0, "c" + std::to_string(i)});
          }
        }
      }
    } else if (chosen.kind == RelKind::Aggregate) {
      if (chosen.sourceRelId > 0 && chosen.sourceRelId < basePlan.nodes.size()) {
        rn.rexGroupingSets = basePlan.nodes[chosen.sourceRelId].rexGroupingSets;
        rn.origin = basePlan.nodes[chosen.sourceRelId].origin;
      }
      rn.outputs = chosen.outputs.empty() ? combinedInputs : chosen.outputs;
      for (RexId k : chosen.keys) {
        const RexId ek = exportRex(k, out.rex, combinedInputs, rexCache);
        if (!ek) return 0;
        rn.rexKeys.push_back(ek);
      }
    } else if (chosen.kind == RelKind::SetOperation) {
      rn.outputs = chosen.outputs;
    }

    out.nodes.push_back(std::move(rn));
    const RelId id = static_cast<RelId>(out.nodes.size() - 1);
    built[r] = id;
    return id;
  };

  out.root = emit(rootCls, 0);
  if (out.root == 0) return basePlan;
  return out;
}

bool arePlansEquivalentInRelEGraph(const LogicalPlan &a,
                                   const LogicalPlan &b,
                                   const compiler::CatalogSnapshot *catalog,
                                   const RelEGraphLimits &limits,
                                   std::string *summaryOut) {
  if (a.root == 0 || b.root == 0) return false;
  RelEGraph eg;
  const EClassId ca = eg.addPlan(a, a.root, catalog);
  const EClassId cb = eg.addPlan(b, b.root, catalog);
  if (ca == kInvalidEClass || cb == kInvalidEClass) return false;
  if (eg.areEquivalent(ca, cb)) {
    if (summaryOut) {
      *summaryOut = "RelEGraph matched structurally after canonicalization";
    }
    return true;
  }
  const RelEGraphStats st = eg.saturate(limits);
  const bool eq = eg.areEquivalent(ca, cb);
  if (eq && summaryOut) {
    *summaryOut = "RelEGraph proved equivalence in " +
                  std::to_string(st.iterations) + " iteration(s) (" +
                  std::to_string(st.unionsApplied) + " union(s), " +
                  std::to_string(st.eClasses) + " e-classes)";
  }
  return eq;
}

} // namespace quesail::sql::optimizer
