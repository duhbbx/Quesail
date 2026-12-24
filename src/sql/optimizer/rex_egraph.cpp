// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/rex_egraph.hpp"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

void hashCombine(std::size_t &seed, std::size_t value) noexcept {
  seed ^= value + 0x9e3779b97f4a7c15ULL + (seed << 6) + (seed >> 2);
}

std::string negatedComparisonOp(std::string_view op) {
  if (op == "=") return "<>";
  if (op == "<>" || op == "!=") return "=";
  if (op == "<") return ">=";
  if (op == "<=") return ">";
  if (op == ">") return "<=";
  if (op == ">=") return "<";
  return {};
}

bool isCommutativeBinaryOp(std::string_view op) {
  return op == "+" || op == "*" || op == "=" || op == "<>" || op == "!=";
}

} // namespace

bool ENode::operator==(const ENode &o) const noexcept {
  if (kind != o.kind || intValue != o.intValue || boolValue != o.boolValue ||
      text != o.text || inputOrdinal != o.inputOrdinal || children != o.children) {
    return false;
  }
  if (kind == RexKind::Double) {
    std::uint64_t a = 0, b = 0;
    std::memcpy(&a, &doubleValue, sizeof(a));
    std::memcpy(&b, &o.doubleValue, sizeof(b));
    return a == b;
  }
  return true;
}

std::size_t ENodeHash::operator()(const ENode &n) const noexcept {
  std::size_t h = static_cast<std::size_t>(n.kind);
  hashCombine(h, std::hash<std::int64_t>{}(n.intValue));
  hashCombine(h, std::hash<bool>{}(n.boolValue));
  hashCombine(h, std::hash<std::string>{}(n.text));
  hashCombine(h, std::hash<std::size_t>{}(n.inputOrdinal));
  if (n.kind == RexKind::Double) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &n.doubleValue, sizeof(bits));
    hashCombine(h, std::hash<std::uint64_t>{}(bits));
  }
  for (EClassId ch : n.children) hashCombine(h, ch);
  return h;
}

ENode RexEGraph::canonicalize(const ENode &n) const {
  ENode c = n;
  for (EClassId &ch : c.children) ch = find(ch);
  return c;
}

EClassId RexEGraph::find(EClassId id) const {
  if (id >= parent_.size()) return id;
  EClassId cur = id;
  while (parent_[cur] != cur) cur = parent_[cur];
  return cur;
}

EClassId RexEGraph::addNode(ENode node) {
  ENode canon = canonicalize(node);
  const auto it = memo_.find(canon);
  if (it != memo_.end()) return find(it->second);

  const EClassId id = static_cast<EClassId>(classes_.size());
  parent_.push_back(id);
  EClass cls;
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

EClassId RexEGraph::addRex(const RexArena &arena, RexId id) {
  if (id == 0 || id >= arena.nodes.size()) {
    ENode nullNode;
    nullNode.kind = RexKind::Null;
    return addNode(std::move(nullNode));
  }
  const RexNode &rn = arena.get(id);
  ENode n;
  n.kind = rn.kind;
  n.intValue = rn.intValue;
  n.doubleValue = rn.doubleValue;
  n.boolValue = rn.boolValue;
  n.text = rn.text;
  n.inputOrdinal = rn.inputOrdinal;
  n.nullable = rn.nullable;
  n.typeFamily = rn.typeFamily;
  n.children.reserve(rn.args.size());
  for (RexId arg : rn.args) {
    n.children.push_back(addRex(arena, arg));
  }
  return addNode(std::move(n));
}

EClassId RexEGraph::merge(EClassId a, EClassId b) {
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
  src.nodes.clear();
  src.parents.clear();
  worklist_.push_back(ra);
  ++unionsApplied_;
  return ra;
}

void RexEGraph::rebuild() {
  while (!worklist_.empty()) {
    std::vector<EClassId> todo;
    todo.swap(worklist_);
    for (EClassId id : todo) {
      const EClassId root = find(id);
      auto parents = std::move(classes_[root].parents);
      classes_[root].parents.clear();
      for (const auto &entry : parents) {
        memo_.erase(entry.first);
        ENode canon = canonicalize(entry.first);
        const auto it = memo_.find(canon);
        if (it != memo_.end()) {
          merge(entry.second, it->second);
        } else {
          memo_.emplace(canon, find(entry.second));
          classes_[find(entry.second)].parents.emplace_back(canon, find(entry.second));
        }
      }
    }
  }
  // Canonicalize node vectors inside every root class & deduplicate.
  for (std::size_t i = 0; i < classes_.size(); ++i) {
    if (find(static_cast<EClassId>(i)) != i) continue;
    auto &nodes = classes_[i].nodes;
    for (ENode &n : nodes) n = canonicalize(n);
    std::vector<ENode> unique;
    std::unordered_set<ENode, ENodeHash> seen;
    unique.reserve(nodes.size());
    for (auto &n : nodes) {
      if (seen.insert(n).second) unique.push_back(std::move(n));
    }
    nodes = std::move(unique);
  }
}

bool RexEGraph::isIntZero(EClassId id) const {
  std::int64_t v = 0;
  return getIntConst(id, v) && v == 0;
}

bool RexEGraph::isIntOne(EClassId id) const {
  std::int64_t v = 0;
  return getIntConst(id, v) && v == 1;
}

bool RexEGraph::getIntConst(EClassId id, std::int64_t &out) const {
  const EClassId r = find(id);
  for (const auto &n : classes_[r].nodes) {
    if (n.kind == RexKind::Int64) {
      out = n.intValue;
      return true;
    }
  }
  return false;
}

bool RexEGraph::isBoolConst(EClassId id, bool value) const {
  const EClassId r = find(id);
  for (const auto &n : classes_[r].nodes) {
    if (n.kind == RexKind::Boolean && n.boolValue == value) return true;
  }
  return false;
}

EGraphStats RexEGraph::saturate(const EGraphLimits &limits) {
  EGraphStats stats;
  const std::size_t startUnions = unionsApplied_;

  auto makeBool = [&](bool val) {
    ENode b;
    b.kind = RexKind::Boolean;
    b.boolValue = val;
    b.nullable = false;
    b.typeFamily = compiler::TypeFamily::Boolean;
    return addNode(std::move(b));
  };
  auto makeInt = [&](std::int64_t val) {
    ENode i;
    i.kind = RexKind::Int64;
    i.intValue = val;
    i.nullable = false;
    i.typeFamily = compiler::TypeFamily::Integer;
    return addNode(std::move(i));
  };
  auto makeNot = [&](EClassId arg) {
    ENode n;
    n.kind = RexKind::Not;
    n.children = {arg};
    return addNode(std::move(n));
  };

  for (std::size_t iter = 0; iter < limits.maxIterations; ++iter) {
    stats.iterations = iter + 1;
    const std::size_t beforeUnions = unionsApplied_;
    const std::size_t beforeNodes = memo_.size();
    std::vector<std::pair<EClassId, EClassId>> pendingMerges;

    const std::size_t classCount = classes_.size();
    for (std::size_t cid = 0; cid < classCount; ++cid) {
      if (memo_.size() >= limits.maxENodes || classes_.size() >= limits.maxEClasses) break;
      if (find(static_cast<EClassId>(cid)) != cid) continue;
      const auto snapshot = classes_[cid].nodes;
      for (const auto &n : snapshot) {
        if (memo_.size() >= limits.maxENodes || classes_.size() >= limits.maxEClasses) break;
        const EClassId cRoot = static_cast<EClassId>(cid);

        if (n.kind == RexKind::Binary && n.children.size() == 2) {
          const EClassId l = find(n.children[0]);
          const EClassId r = find(n.children[1]);

          // Commutativity
          if (isCommutativeBinaryOp(n.text)) {
            ENode swapped = n;
            swapped.children = {r, l};
            pendingMerges.emplace_back(cRoot, addNode(std::move(swapped)));
          }
          // Arithmetic identities / annihilators
          if (n.text == "+") {
            if (isIntZero(r)) pendingMerges.emplace_back(cRoot, l);
            if (isIntZero(l)) pendingMerges.emplace_back(cRoot, r);
          } else if (n.text == "-") {
            if (isIntZero(r)) pendingMerges.emplace_back(cRoot, l);
          } else if (n.text == "*") {
            if (isIntOne(r)) pendingMerges.emplace_back(cRoot, l);
            if (isIntOne(l)) pendingMerges.emplace_back(cRoot, r);
            if (isIntZero(r) || isIntZero(l)) pendingMerges.emplace_back(cRoot, makeInt(0));
          }
          // Constant folding (Int64)
          std::int64_t lv = 0, rv = 0;
          if (getIntConst(l, lv) && getIntConst(r, rv)) {
            if (n.text == "+" && ((rv > 0 && lv <= std::numeric_limits<std::int64_t>::max() - rv) ||
                                  (rv <= 0 && lv >= std::numeric_limits<std::int64_t>::min() - rv))) {
              pendingMerges.emplace_back(cRoot, makeInt(lv + rv));
            } else if (n.text == "-" && ((rv < 0 && lv <= std::numeric_limits<std::int64_t>::max() + rv) ||
                                         (rv >= 0 && lv >= std::numeric_limits<std::int64_t>::min() + rv))) {
              pendingMerges.emplace_back(cRoot, makeInt(lv - rv));
            } else if (n.text == "*" && (lv == 0 || rv == 0 ||
                       (lv != -1 && rv != -1 &&
                        std::llabs(lv) <= std::numeric_limits<std::int64_t>::max() / std::llabs(rv)))) {
              pendingMerges.emplace_back(cRoot, makeInt(lv * rv));
            } else if (n.text == "=") {
              pendingMerges.emplace_back(cRoot, makeBool(lv == rv));
            } else if (n.text == "<>" || n.text == "!=") {
              pendingMerges.emplace_back(cRoot, makeBool(lv != rv));
            } else if (n.text == "<") {
              pendingMerges.emplace_back(cRoot, makeBool(lv < rv));
            } else if (n.text == "<=") {
              pendingMerges.emplace_back(cRoot, makeBool(lv <= rv));
            } else if (n.text == ">") {
              pendingMerges.emplace_back(cRoot, makeBool(lv > rv));
            } else if (n.text == ">=") {
              pendingMerges.emplace_back(cRoot, makeBool(lv >= rv));
            }
          }
        } else if (n.kind == RexKind::Not && n.children.size() == 1) {
          const EClassId inner = find(n.children[0]);
          if (isBoolConst(inner, true)) pendingMerges.emplace_back(cRoot, makeBool(false));
          if (isBoolConst(inner, false)) pendingMerges.emplace_back(cRoot, makeBool(true));

          const auto innerSnap = classes_[inner].nodes;
          for (const auto &in : innerSnap) {
            if (in.kind == RexKind::Not && in.children.size() == 1) {
              // NOT (NOT x) -> x
              pendingMerges.emplace_back(cRoot, in.children[0]);
            } else if (in.kind == RexKind::And && in.children.size() == 2) {
              // De Morgan: NOT (a AND b) -> (NOT a) OR (NOT b)
              ENode dm;
              dm.kind = RexKind::Or;
              dm.children = {makeNot(in.children[0]), makeNot(in.children[1])};
              pendingMerges.emplace_back(cRoot, addNode(std::move(dm)));
            } else if (in.kind == RexKind::Or && in.children.size() == 2) {
              // De Morgan: NOT (a OR b) -> (NOT a) AND (NOT b)
              ENode dm;
              dm.kind = RexKind::And;
              dm.children = {makeNot(in.children[0]), makeNot(in.children[1])};
              pendingMerges.emplace_back(cRoot, addNode(std::move(dm)));
            } else if (in.kind == RexKind::Binary && in.children.size() == 2) {
              const std::string neg = negatedComparisonOp(in.text);
              if (!neg.empty()) {
                ENode flipped = in;
                flipped.text = neg;
                pendingMerges.emplace_back(cRoot, addNode(std::move(flipped)));
              }
            }
          }
        } else if (n.kind == RexKind::And && n.children.size() == 2) {
          const EClassId l = find(n.children[0]);
          const EClassId r = find(n.children[1]);
          ENode swapped = n;
          swapped.children = {r, l};
          pendingMerges.emplace_back(cRoot, addNode(std::move(swapped)));
          if (l == r) pendingMerges.emplace_back(cRoot, l);
          if (isBoolConst(r, true)) pendingMerges.emplace_back(cRoot, l);
          if (isBoolConst(l, true)) pendingMerges.emplace_back(cRoot, r);
          if (isBoolConst(r, false) || isBoolConst(l, false)) {
            pendingMerges.emplace_back(cRoot, makeBool(false));
          }
          // Absorption: a AND (a OR b) -> a
          for (const auto &rn : classes_[r].nodes) {
            if (rn.kind == RexKind::Or && rn.children.size() == 2 &&
                (find(rn.children[0]) == l || find(rn.children[1]) == l)) {
              pendingMerges.emplace_back(cRoot, l);
            }
          }
          for (const auto &ln : classes_[l].nodes) {
            if (ln.kind == RexKind::Or && ln.children.size() == 2 &&
                (find(ln.children[0]) == r || find(ln.children[1]) == r)) {
              pendingMerges.emplace_back(cRoot, r);
            }
          }
        } else if (n.kind == RexKind::Or && n.children.size() == 2) {
          const EClassId l = find(n.children[0]);
          const EClassId r = find(n.children[1]);
          ENode swapped = n;
          swapped.children = {r, l};
          pendingMerges.emplace_back(cRoot, addNode(std::move(swapped)));
          if (l == r) pendingMerges.emplace_back(cRoot, l);
          if (isBoolConst(r, false)) pendingMerges.emplace_back(cRoot, l);
          if (isBoolConst(l, false)) pendingMerges.emplace_back(cRoot, r);
          if (isBoolConst(r, true) || isBoolConst(l, true)) {
            pendingMerges.emplace_back(cRoot, makeBool(true));
          }
          // Absorption: a OR (a AND b) -> a
          for (const auto &rn : classes_[r].nodes) {
            if (rn.kind == RexKind::And && rn.children.size() == 2 &&
                (find(rn.children[0]) == l || find(rn.children[1]) == l)) {
              pendingMerges.emplace_back(cRoot, l);
            }
          }
          for (const auto &ln : classes_[l].nodes) {
            if (ln.kind == RexKind::And && ln.children.size() == 2 &&
                (find(ln.children[0]) == r || find(ln.children[1]) == r)) {
              pendingMerges.emplace_back(cRoot, r);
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

bool RexEGraph::areEquivalent(EClassId a, EClassId b) const {
  return find(a) == find(b);
}

std::size_t RexEGraph::eClassCount() const {
  std::size_t count = 0;
  for (std::size_t i = 0; i < classes_.size(); ++i) {
    if (find(static_cast<EClassId>(i)) == i) ++count;
  }
  return count;
}

std::uint64_t RexEGraph::nodeCost(const ENode &n) const {
  switch (n.kind) {
  case RexKind::Null:
  case RexKind::Boolean:
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::String:
    return 1;
  case RexKind::InputRef:
  case RexKind::Parameter:
    return 2;
  case RexKind::Not:
  case RexKind::Unary:
  case RexKind::IsNull:
  case RexKind::IsNotNull:
    return 3;
  case RexKind::Binary:
  case RexKind::And:
  case RexKind::Or:
    return 4;
  case RexKind::Cast:
  case RexKind::Call:
    return 6;
  case RexKind::Case:
  case RexKind::InList:
    return 8;
  case RexKind::ModelRef:
    return 10;
  }
  return 10;
}

RexId RexEGraph::extractBest(EClassId root, RexArena &outArena) const {
  const std::size_t nClasses = classes_.size();
  constexpr std::uint64_t kInf = std::numeric_limits<std::uint64_t>::max() / 4;
  std::vector<std::uint64_t> bestCost(nClasses, kInf);
  std::vector<const ENode *> bestNode(nClasses, nullptr);

  // Iterative fixed-point Bellman-Ford extraction avoids cycles in E-Graphs.
  for (std::size_t round = 0; round < nClasses + 1; ++round) {
    bool changed = false;
    for (std::size_t cid = 0; cid < nClasses; ++cid) {
      if (find(static_cast<EClassId>(cid)) != cid) continue;
      for (const auto &node : classes_[cid].nodes) {
        std::uint64_t c = nodeCost(node);
        bool valid = true;
        for (EClassId ch : node.children) {
          const EClassId rc = find(ch);
          if (rc >= nClasses || bestCost[rc] >= kInf) {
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

  std::unordered_map<EClassId, RexId> built;
  std::function<RexId(EClassId, std::size_t)> emit = [&](EClassId cid, std::size_t depth) -> RexId {
    const EClassId r = find(cid);
    const auto it = built.find(r);
    if (it != built.end()) return it->second;
    if (depth > 64 || r >= nClasses || !bestNode[r]) {
      RexNode fallback;
      fallback.kind = RexKind::Null;
      return outArena.intern(std::move(fallback));
    }
    const ENode &chosen = *bestNode[r];
    RexNode out;
    out.kind = chosen.kind;
    out.intValue = chosen.intValue;
    out.doubleValue = chosen.doubleValue;
    out.boolValue = chosen.boolValue;
    out.text = chosen.text;
    out.inputOrdinal = chosen.inputOrdinal;
    out.nullable = chosen.nullable;
    out.typeFamily = chosen.typeFamily;
    out.args.reserve(chosen.children.size());
    for (EClassId ch : chosen.children) {
      out.args.push_back(emit(ch, depth + 1));
    }
    const RexId res = outArena.intern(std::move(out));
    built[r] = res;
    return res;
  };
  return emit(root, 0);
}

RexId simplifyRexWithEGraph(RexArena &arena,
                            RexId root,
                            const EGraphLimits &limits,
                            EGraphStats *statsOut) {
  RexEGraph graph;
  const EClassId rootClass = graph.addRex(arena, root);
  const EGraphStats st = graph.saturate(limits);
  if (statsOut) *statsOut = st;
  return graph.extractBest(rootClass, arena);
}

} // namespace quesail::sql::optimizer
