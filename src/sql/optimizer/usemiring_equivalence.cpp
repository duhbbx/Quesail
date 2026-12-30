// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/usemiring_equivalence.hpp"
#include "quesail/sql/compiler/model_ir.hpp"
#include "quesail/sql/optimizer/rex_egraph.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <numeric>
#include <set>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

constexpr std::size_t kColStride = 1024;
constexpr std::size_t kMaxScansForBijection = 6;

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

struct ColSlot {
  std::size_t scanIdx = 0;
  std::size_t colOrd = 0;
  bool nonNull = false;
  std::string name;
};

struct ScanAtom {
  std::string tableKey;
  std::vector<std::string> colNames;
  std::vector<bool> colNonNull;
  std::vector<std::vector<std::size_t>> uniqueKeys;
  bool nullableSide = false;
};

// Lightweight symbolic expression tree independent of any single LogicalPlan's RexArena.
struct SymExpr {
  RexKind kind = RexKind::Null;
  std::int64_t intValue = 0;
  double doubleValue = 0.0;
  bool boolValue = false;
  std::string text;
  std::size_t scanIdx = 0;
  std::size_t colOrd = 0;
  bool nonNull = false;
  bool originatedFromSelfEq = false;
  std::vector<SymExpr> children;
};

struct BranchData {
  bool squashed = false;
  bool hasOuterJoin = false;
  std::vector<ScanAtom> scans;
  std::vector<SymExpr> predicates;
  std::vector<SymExpr> projections;
  std::vector<compiler::JoinKind> outerJoinKinds;

  bool isProvenDistinct() const {
    if (scans.size() != 1 || hasOuterJoin) return false;
    const ScanAtom &s = scans[0];
    if (s.uniqueKeys.empty()) return false;
    std::set<std::size_t> projectedCols;
    for (const SymExpr &p : projections) {
      if (p.kind == RexKind::InputRef && p.scanIdx == 0) {
        projectedCols.insert(p.colOrd);
      }
    }
    for (const auto &uk : s.uniqueKeys) {
      if (uk.empty()) continue;
      bool covered = true;
      for (std::size_t ord : uk) {
        if (projectedCols.find(ord) == projectedCols.end()) {
          covered = false;
          break;
        }
      }
      if (covered) return true;
    }
    return false;
  }
};

struct USemiringQuery {
  bool supported = false;
  bool isSetOp = false;
  bool squashed = false; // outer UNION (true) vs UNION ALL (false)
  std::vector<BranchData> branches;
};

bool hasUnsupportedQueryClauses(const LogicalPlan &plan) {
  for (const auto &q : plan.program.queries) {
    if (q.limit || q.offset || !q.orderBy.empty() || q.having) return true;
    if (!q.groupingSets.empty() || !q.groupBy.empty()) return true;
    if (!q.distinctOn.empty() || q.qualify || q.prewhere || q.limitBy) return true;
  }
  return false;
}

bool lowerRexToSym(const LogicalPlan &plan,
                   RexId id,
                   const std::vector<ColSlot> &env,
                   SymExpr &out,
                   std::size_t depth = 0) {
  if (id == 0 || id >= plan.rex.nodes.size() || depth > 48) return false;
  const RexNode &rn = plan.rex.get(id);
  switch (rn.kind) {
  case RexKind::Null:
    out.kind = RexKind::Null;
    return true;
  case RexKind::Boolean:
    out.kind = RexKind::Boolean;
    out.boolValue = rn.boolValue;
    out.nonNull = true;
    return true;
  case RexKind::Int64:
    out.kind = RexKind::Int64;
    out.intValue = rn.intValue;
    out.nonNull = true;
    return true;
  case RexKind::Double:
    out.kind = RexKind::Double;
    out.doubleValue = rn.doubleValue;
    out.nonNull = true;
    return true;
  case RexKind::String:
    out.kind = RexKind::String;
    out.text = rn.text;
    out.nonNull = true;
    return true;
  case RexKind::InputRef:
    if (rn.inputOrdinal >= env.size()) return false;
    out.kind = RexKind::InputRef;
    out.scanIdx = env[rn.inputOrdinal].scanIdx;
    out.colOrd = env[rn.inputOrdinal].colOrd;
    out.nonNull = env[rn.inputOrdinal].nonNull;
    out.text = env[rn.inputOrdinal].name;
    return true;
  case RexKind::IsNull:
  case RexKind::IsNotNull:
  case RexKind::Not:
  case RexKind::And:
  case RexKind::Or:
  case RexKind::Binary:
  case RexKind::Unary: {
    out.kind = rn.kind;
    out.text = (rn.kind == RexKind::Binary && rn.text == "!=") ? "<>" : rn.text;
    // Only allow pure arithmetic/comparison binary operators.
    if (rn.kind == RexKind::Binary &&
        out.text != "=" && out.text != "<>" && out.text != "<" &&
        out.text != "<=" && out.text != ">" && out.text != ">=" &&
        out.text != "+" && out.text != "-" && out.text != "*" && out.text != "/") {
      return false;
    }
    out.children.resize(rn.args.size());
    for (std::size_t i = 0; i < rn.args.size(); ++i) {
      if (!lowerRexToSym(plan, rn.args[i], env, out.children[i], depth + 1)) return false;
    }
    return true;
  }
  default:
    // ModelRef, Call, Cast, Case, InList, Parameter: decline conservatively.
    return false;
  }
}

bool symStructEqual(const SymExpr &a, const SymExpr &b) {
  if (a.kind != b.kind || a.intValue != b.intValue || a.boolValue != b.boolValue ||
      a.scanIdx != b.scanIdx || a.colOrd != b.colOrd || a.children.size() != b.children.size()) {
    return false;
  }
  if (a.kind == RexKind::Double && a.doubleValue != b.doubleValue) return false;
  if (a.kind == RexKind::String || a.kind == RexKind::Binary || a.kind == RexKind::Unary) {
    if (a.text != b.text) return false;
  }
  for (std::size_t i = 0; i < a.children.size(); ++i) {
    if (!symStructEqual(a.children[i], b.children[i])) return false;
  }
  return true;
}

bool symProvenNonNull(const SymExpr &e, const std::vector<ScanAtom> &scans) {
  switch (e.kind) {
  case RexKind::Boolean:
  case RexKind::Int64:
  case RexKind::Double:
  case RexKind::String:
    return true;
  case RexKind::InputRef:
    if (e.scanIdx >= scans.size()) return false;
    if (scans[e.scanIdx].nullableSide) return false;
    if (e.colOrd >= scans[e.scanIdx].colNonNull.size()) return false;
    return scans[e.scanIdx].colNonNull[e.colOrd];
  default:
    return false;
  }
}

SymExpr normalizeSymExpr(const SymExpr &e,
                         const std::vector<ScanAtom> &scans,
                         bool inFilterContext) {
  SymExpr cur = e;
  for (SymExpr &ch : cur.children) {
    ch = normalizeSymExpr(ch, scans, false);
  }
  if (cur.kind == RexKind::Binary && cur.children.size() == 2) {
    if (cur.text == "=") {
      if (symStructEqual(cur.children[0], cur.children[1])) {
        if (symProvenNonNull(cur.children[0], scans)) {
          SymExpr t;
          t.kind = RexKind::Boolean;
          t.boolValue = true;
          t.nonNull = true;
          return t;
        }
        // 3VL soundness: nullable `x = x` is `x IS NOT NULL`, NOT `TRUE`!
        SymExpr nn;
        nn.kind = RexKind::IsNotNull;
        nn.originatedFromSelfEq = true;
        nn.children = {cur.children[0]};
        return nn;
      }
    } else if (cur.text == "<>" && inFilterContext) {
      if (symStructEqual(cur.children[0], cur.children[1])) {
        SymExpr f;
        f.kind = RexKind::Boolean;
        f.boolValue = false;
        f.nonNull = true;
        return f;
      }
    } else if (cur.text == ">") {
      cur.text = "<";
      std::swap(cur.children[0], cur.children[1]);
    } else if (cur.text == ">=") {
      cur.text = "<=";
      std::swap(cur.children[0], cur.children[1]);
    }
  } else if (cur.kind == RexKind::Not && cur.children.size() == 1) {
    const SymExpr &in = cur.children[0];
    if (in.kind == RexKind::Binary && in.children.size() == 2) {
      if (in.text == "=") {
        SymExpr neq = in;
        neq.text = "<>";
        return neq;
      }
      if (in.text == "<>") {
        SymExpr eq = in;
        eq.text = "=";
        return eq;
      }
      if (in.text == "<") {
        SymExpr ge = in;
        ge.text = ">=";
        return normalizeSymExpr(ge, scans, inFilterContext);
      }
      if (in.text == "<=") {
        SymExpr gt = in;
        gt.text = ">";
        return normalizeSymExpr(gt, scans, inFilterContext);
      }
    }
  }
  return cur;
}

void flattenAndSym(const SymExpr &e, std::vector<SymExpr> &out) {
  if (e.kind == RexKind::Boolean && e.boolValue) return;
  if (e.kind == RexKind::And && e.children.size() == 2) {
    flattenAndSym(e.children[0], out);
    flattenAndSym(e.children[1], out);
    return;
  }
  out.push_back(e);
}

struct ExtractState {
  BranchData branch;
  std::vector<ColSlot> env;
};

bool extractBranch(const LogicalPlan &plan,
                   RelId relId,
                   const compiler::CatalogSnapshot *catalog,
                   ExtractState &st,
                   std::size_t depth) {
  if (relId == 0 || relId >= plan.nodes.size() || depth > 64) return false;
  const RelNode &rn = plan.nodes[relId];

  if (rn.kind == RelKind::Scan) {
    if (rn.query == 0 || rn.query > plan.program.queries.size() || !rn.table.has_value()) {
      return false;
    }
    const auto &q = plan.program.queries[rn.query - 1];
    if (*rn.table >= q.tables.size()) return false;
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

    ScanAtom sa;
    sa.tableKey = normalizeTableKey(tbl, def);
    sa.colNames.reserve(rn.outputs.size());
    sa.colNonNull.assign(rn.outputs.size(), false);
    for (std::size_t i = 0; i < rn.outputs.size(); ++i) {
      sa.colNames.push_back(lowerAscii(rn.outputs[i].name));
      if (def) {
        for (const auto &c : def->columns) {
          if (lowerAscii(c.name) == sa.colNames.back()) {
            sa.colNonNull[i] = c.nonNullKnown;
            break;
          }
        }
      }
    }
    auto resolveKey = [&](const std::vector<std::string> &cols) -> std::vector<std::size_t> {
      std::vector<std::size_t> ords;
      for (const auto &kn : cols) {
        const std::string lkn = lowerAscii(kn);
        bool found = false;
        for (std::size_t i = 0; i < sa.colNames.size(); ++i) {
          if (sa.colNames[i] == lkn) {
            ords.push_back(i);
            found = true;
            break;
          }
        }
        if (!found) return {};
      }
      return ords;
    };
    if (def && def->primaryKeyKnown && !def->primaryKey.empty()) {
      auto pk = resolveKey(def->primaryKey);
      if (!pk.empty()) {
        for (std::size_t ord : pk) {
          if (ord < sa.colNonNull.size()) sa.colNonNull[ord] = true;
        }
        sa.uniqueKeys.push_back(std::move(pk));
      }
    }
    if (def) {
      for (const auto &uk : def->strictUniqueKeys) {
        auto u = resolveKey(uk);
        if (u.empty()) continue;
        bool allNN = true;
        for (std::size_t ord : u) {
          if (ord >= sa.colNonNull.size() || !sa.colNonNull[ord]) { allNN = false; break; }
        }
        if (allNN) sa.uniqueKeys.push_back(std::move(u));
      }
    }
    if (sa.colNames.size() >= kColStride) return false;

    const std::size_t scanIdx = st.branch.scans.size();
    st.env.clear();
    for (std::size_t i = 0; i < sa.colNames.size(); ++i) {
      st.env.push_back({scanIdx, i, sa.colNonNull[i], sa.colNames[i]});
    }
    st.branch.scans.push_back(std::move(sa));
    return true;
  }

  if (rn.kind == RelKind::Filter && rn.inputs.size() == 1) {
    if (!extractBranch(plan, rn.inputs[0], catalog, st, depth + 1)) return false;
    for (RexId p : rn.rexPredicates) {
      SymExpr se;
      if (!lowerRexToSym(plan, p, st.env, se)) return false;
      st.branch.predicates.push_back(std::move(se));
    }
    return true;
  }

  if (rn.kind == RelKind::Join && rn.inputs.size() == 2) {
    ExtractState leftSt, rightSt;
    leftSt.branch.scans = st.branch.scans;
    if (!extractBranch(plan, rn.inputs[0], catalog, leftSt, depth + 1)) return false;
    rightSt.branch.scans = leftSt.branch.scans;
    const std::size_t leftScanBegin = st.branch.scans.size();
    const std::size_t leftScanEnd = leftSt.branch.scans.size();
    if (!extractBranch(plan, rn.inputs[1], catalog, rightSt, depth + 1)) return false;
    const std::size_t rightScanEnd = rightSt.branch.scans.size();

    st.branch.scans = std::move(rightSt.branch.scans);
    st.branch.hasOuterJoin = leftSt.branch.hasOuterJoin || rightSt.branch.hasOuterJoin;
    st.branch.outerJoinKinds = leftSt.branch.outerJoinKinds;
    st.branch.outerJoinKinds.insert(st.branch.outerJoinKinds.end(),
                                    rightSt.branch.outerJoinKinds.begin(),
                                    rightSt.branch.outerJoinKinds.end());

    if (rn.join == compiler::JoinKind::Left || rn.join == compiler::JoinKind::Full) {
      for (std::size_t i = leftScanEnd; i < rightScanEnd; ++i) {
        st.branch.scans[i].nullableSide = true;
      }
      st.branch.hasOuterJoin = true;
      st.branch.outerJoinKinds.push_back(rn.join);
    }
    if (rn.join == compiler::JoinKind::Right || rn.join == compiler::JoinKind::Full) {
      for (std::size_t i = leftScanBegin; i < leftScanEnd; ++i) {
        st.branch.scans[i].nullableSide = true;
      }
      st.branch.hasOuterJoin = true;
      st.branch.outerJoinKinds.push_back(rn.join);
    }

    st.env = leftSt.env;
    st.env.insert(st.env.end(), rightSt.env.begin(), rightSt.env.end());
    st.branch.predicates.insert(st.branch.predicates.end(),
                                leftSt.branch.predicates.begin(),
                                leftSt.branch.predicates.end());
    st.branch.predicates.insert(st.branch.predicates.end(),
                                rightSt.branch.predicates.begin(),
                                rightSt.branch.predicates.end());
    // For outer joins, keep join ON predicates distinct from outer WHERE (bail to Unknown).
    if (rn.join == compiler::JoinKind::Inner || rn.join == compiler::JoinKind::Cross) {
      for (RexId p : rn.rexPredicates) {
        SymExpr se;
        if (!lowerRexToSym(plan, p, st.env, se)) return false;
        st.branch.predicates.push_back(std::move(se));
      }
    } else if (!rn.rexPredicates.empty()) {
      return false;
    }
    return true;
  }

  if (rn.kind == RelKind::Project && rn.inputs.size() == 1) {
    if (!extractBranch(plan, rn.inputs[0], catalog, st, depth + 1)) return false;
    std::vector<SymExpr> projs;
    // Handle SELECT * represented as a ModelRef(Star).
    if (rn.rexKeys.size() == 1 && rn.rexKeys[0] > 0 && rn.rexKeys[0] < plan.rex.nodes.size()) {
      const RexNode &k0 = plan.rex.get(rn.rexKeys[0]);
      if (k0.kind == RexKind::ModelRef && k0.modelRef.query > 0 &&
          k0.modelRef.query <= plan.program.queries.size()) {
        const auto &q = plan.program.queries[k0.modelRef.query - 1];
        if (k0.modelRef.expression > 0 && k0.modelRef.expression < q.expressions.size() &&
            q.expressions[k0.modelRef.expression].kind == compiler::ModelExprKind::Star &&
            rn.outputs.size() == st.env.size()) {
          for (const auto &slot : st.env) {
            SymExpr ref;
            ref.kind = RexKind::InputRef;
            ref.scanIdx = slot.scanIdx;
            ref.colOrd = slot.colOrd;
            ref.nonNull = slot.nonNull;
            ref.text = slot.name;
            projs.push_back(std::move(ref));
          }
          st.branch.projections = std::move(projs);
          if (rn.distinct) st.branch.squashed = true;
          return true;
        }
      }
    }
    projs.reserve(rn.rexKeys.size());
    for (RexId k : rn.rexKeys) {
      SymExpr se;
      if (!lowerRexToSym(plan, k, st.env, se)) return false;
      projs.push_back(std::move(se));
    }
    // If an outer projection sits on top of an inner projection, compose via env.
    if (!st.branch.projections.empty()) {
      return false; // Nested projections fall through cleanly.
    }
    st.branch.projections = std::move(projs);
    if (rn.distinct) st.branch.squashed = true;
    return true;
  }

  if (rn.kind == RelKind::Aggregate && rn.distinct && rn.rexGroupingSets.empty() &&
      rn.inputs.size() == 1) {
    if (!extractBranch(plan, rn.inputs[0], catalog, st, depth + 1)) return false;
    for (RexId k : rn.rexKeys) {
      if (k > 0 && k < plan.rex.nodes.size() && plan.rex.get(k).isAggregateCall) {
        return false;
      }
    }
    st.branch.squashed = true;
    return true;
  }

  return false;
}

bool extractQuery(const LogicalPlan &plan,
                  RelId relId,
                  const compiler::CatalogSnapshot *catalog,
                  USemiringQuery &out,
                  std::optional<bool> parentUnionDistinct = std::nullopt,
                  std::size_t depth = 0) {
  if (relId == 0 || relId >= plan.nodes.size() || depth > 32) return false;
  const RelNode &rn = plan.nodes[relId];
  if (rn.kind == RelKind::Project && rn.inputs.size() == 1 &&
      rn.inputs[0] > 0 && rn.inputs[0] < plan.nodes.size() &&
      plan.nodes[rn.inputs[0]].kind == RelKind::SetOperation) {
    bool isIdentity = !rn.rexKeys.empty();
    for (std::size_t i = 0; i < rn.rexKeys.size(); ++i) {
      const RexId k = rn.rexKeys[i];
      if (k == 0 || k >= plan.rex.nodes.size() ||
          plan.rex.get(k).kind != RexKind::InputRef ||
          plan.rex.get(k).inputOrdinal != i) {
        isIdentity = false;
        break;
      }
    }
    if (isIdentity && rn.rexKeys.size() == plan.nodes[rn.inputs[0]].outputs.size()) {
      return extractQuery(plan, rn.inputs[0], catalog, out, parentUnionDistinct, depth + 1);
    }
  }
  if (rn.kind == RelKind::SetOperation) {
    if (rn.setKind != compiler::SetKind::Union || rn.inputs.size() != 2) return false;
    if (parentUnionDistinct.has_value() && *parentUnionDistinct != rn.distinct) {
      return false; // Mixed UNION / UNION ALL falls through conservatively.
    }
    out.isSetOp = true;
    out.squashed = rn.distinct;
    return extractQuery(plan, rn.inputs[0], catalog, out, rn.distinct, depth + 1) &&
           extractQuery(plan, rn.inputs[1], catalog, out, rn.distinct, depth + 1);
  }
  ExtractState st;
  if (!extractBranch(plan, relId, catalog, st, 0)) return false;
  if (st.branch.projections.empty()) {
    for (const auto &slot : st.env) {
      SymExpr ref;
      ref.kind = RexKind::InputRef;
      ref.scanIdx = slot.scanIdx;
      ref.colOrd = slot.colOrd;
      ref.nonNull = slot.nonNull;
      ref.text = slot.name;
      st.branch.projections.push_back(std::move(ref));
    }
  }
  if (!out.isSetOp) out.squashed = st.branch.squashed;
  out.branches.push_back(std::move(st.branch));
  return true;
}

SymExpr remapSymScans(const SymExpr &e, const std::vector<std::size_t> &perm) {
  SymExpr r = e;
  if (r.kind == RexKind::InputRef && r.scanIdx < perm.size()) {
    r.scanIdx = perm[r.scanIdx];
  }
  for (SymExpr &ch : r.children) ch = remapSymScans(ch, perm);
  return r;
}

struct EncodedUF {
  std::unordered_map<std::size_t, std::size_t> parent;
  std::size_t find(std::size_t x) {
    auto it = parent.find(x);
    if (it == parent.end()) {
      parent.emplace(x, x);
      return x;
    }
    if (it->second == x) return x;
    it->second = find(it->second);
    return it->second;
  }
  void unite(std::size_t a, std::size_t b) {
    const std::size_t ra = find(a);
    const std::size_t rb = find(b);
    if (ra == rb) return;
    if (ra < rb) parent[rb] = ra;
    else parent[ra] = rb;
  }
};

RexId symToRex(const SymExpr &e, RexArena &arena, EncodedUF *uf) {
  RexNode rn;
  rn.kind = e.kind;
  rn.intValue = e.intValue;
  rn.doubleValue = e.doubleValue;
  rn.boolValue = e.boolValue;
  rn.nullable = !e.nonNull;
  if (e.kind == RexKind::InputRef) {
    std::size_t enc = e.scanIdx * kColStride + e.colOrd;
    if (uf) enc = uf->find(enc);
    rn.inputOrdinal = enc;
  } else if (e.kind == RexKind::String || e.kind == RexKind::Binary || e.kind == RexKind::Unary) {
    rn.text = e.text;
  }
  rn.args.reserve(e.children.size());
  for (const SymExpr &ch : e.children) {
    rn.args.push_back(symToRex(ch, arena, uf));
  }
  return arena.intern(std::move(rn));
}

bool compareBranchWithPerm(const BranchData &lhs,
                           const BranchData &rhs,
                           const std::vector<std::size_t> &perm,
                           bool &nullableSelfEqDivergence,
                           std::string &divergenceDetail) {
  if (lhs.projections.size() != rhs.projections.size()) return false;
  if (lhs.hasOuterJoin || rhs.hasOuterJoin) return false;

  std::vector<SymExpr> lConj, rConj;
  for (const auto &p : lhs.predicates) {
    flattenAndSym(normalizeSymExpr(p, lhs.scans, true), lConj);
  }
  for (const auto &p : rhs.predicates) {
    const SymExpr remapped = remapSymScans(p, perm);
    flattenAndSym(normalizeSymExpr(remapped, lhs.scans, true), rConj);
  }

  // Add all conjuncts into a single RexEGraph for 3VL algebraic equivalence.
  RexArena arena;
  RexEGraph eg;
  EGraphLimits lim;
  lim.maxIterations = 6;
  lim.maxENodes = 1024;
  lim.maxEClasses = 512;

  std::vector<EClassId> lClasses, rClasses;
  lClasses.reserve(lConj.size());
  rClasses.reserve(rConj.size());
  for (const auto &c : lConj) lClasses.push_back(eg.addRex(arena, symToRex(c, arena, nullptr)));
  for (const auto &c : rConj) rClasses.push_back(eg.addRex(arena, symToRex(c, arena, nullptr)));

  eg.saturate(lim);

  bool lInR = true;
  bool lAllUnmatchedSelfEq = true;
  std::size_t lUnmatchedCount = 0;
  for (std::size_t i = 0; i < lClasses.size(); ++i) {
    bool matched = false;
    for (std::size_t j = 0; j < rClasses.size(); ++j) {
      if (eg.areEquivalent(lClasses[i], rClasses[j])) { matched = true; break; }
    }
    if (!matched) {
      lInR = false;
      ++lUnmatchedCount;
      if (!(lConj[i].kind == RexKind::IsNotNull && lConj[i].originatedFromSelfEq)) {
        lAllUnmatchedSelfEq = false;
      }
    }
  }
  bool rInL = true;
  bool rAllUnmatchedSelfEq = true;
  std::size_t rUnmatchedCount = 0;
  for (std::size_t j = 0; j < rClasses.size(); ++j) {
    bool matched = false;
    for (std::size_t i = 0; i < lClasses.size(); ++i) {
      if (eg.areEquivalent(rClasses[j], lClasses[i])) { matched = true; break; }
    }
    if (!matched) {
      rInL = false;
      ++rUnmatchedCount;
      if (!(rConj[j].kind == RexKind::IsNotNull && rConj[j].originatedFromSelfEq)) {
        rAllUnmatchedSelfEq = false;
      }
    }
  }
  const bool onlySelfEqDiff =
      (rInL && lUnmatchedCount > 0 && lAllUnmatchedSelfEq) ||
      (lInR && rUnmatchedCount > 0 && rAllUnmatchedSelfEq);
  if ((!lInR || !rInL) && !onlySelfEqDiff) return false;

  // Build equijoin equivalence classes from validated filter conjuncts.
  EncodedUF uf;
  for (const auto &c : lConj) {
    if (c.kind == RexKind::Binary && c.text == "=" && c.children.size() == 2 &&
        c.children[0].kind == RexKind::InputRef && c.children[1].kind == RexKind::InputRef) {
      uf.unite(c.children[0].scanIdx * kColStride + c.children[0].colOrd,
               c.children[1].scanIdx * kColStride + c.children[1].colOrd);
    }
  }

  // Compare projected expressions modulo equijoin equivalence classes & RexEGraph.
  RexArena projArena;
  RexEGraph projEg;
  std::vector<EClassId> lp, rp;
  for (std::size_t i = 0; i < lhs.projections.size(); ++i) {
    const SymExpr le = normalizeSymExpr(lhs.projections[i], lhs.scans, false);
    const SymExpr re = normalizeSymExpr(remapSymScans(rhs.projections[i], perm), lhs.scans, false);
    lp.push_back(projEg.addRex(projArena, symToRex(le, projArena, &uf)));
    rp.push_back(projEg.addRex(projArena, symToRex(re, projArena, &uf)));
  }
  projEg.saturate(lim);
  for (std::size_t i = 0; i < lp.size(); ++i) {
    if (!projEg.areEquivalent(lp[i], rp[i])) return false;
  }
  if (onlySelfEqDiff) {
    nullableSelfEqDivergence = true;
    divergenceDetail =
        "nullable self-equality filters out NULL rows (equivalent to IS NOT NULL, not TRUE)";
    return false;
  }
  return true;
}

USemiringVerdict compareBranch(const BranchData &lhs,
                               const BranchData &rhs,
                               bool ignoreBranchSquash = false) {
  USemiringVerdict v;
  if (lhs.projections.size() != rhs.projections.size()) {
    v.status = USemiringStatus::ProvenNotEquivalent;
    v.divergenceReason = "output projection arity mismatch (" +
                         std::to_string(lhs.projections.size()) + " vs " +
                         std::to_string(rhs.projections.size()) + ")";
    return v;
  }
  if (lhs.scans.size() != rhs.scans.size() || lhs.scans.size() > kMaxScansForBijection) {
    v.status = USemiringStatus::Unknown;
    return v;
  }
  if (lhs.hasOuterJoin || rhs.hasOuterJoin) {
    v.status = USemiringStatus::Unknown;
    return v;
  }

  // Verify scan multisets match before searching bijections.
  std::vector<std::string> lKeys, rKeys;
  for (const auto &s : lhs.scans) lKeys.push_back(s.tableKey);
  for (const auto &s : rhs.scans) rKeys.push_back(s.tableKey);
  std::sort(lKeys.begin(), lKeys.end());
  std::sort(rKeys.begin(), rKeys.end());
  if (lKeys != rKeys) {
    if (lhs.predicates.empty() && rhs.predicates.empty() &&
        !lKeys.empty() && !rKeys.empty()) {
      v.status = USemiringStatus::ProvenNotEquivalent;
      v.divergenceReason = "distinct unfiltered base table scans";
      return v;
    }
    v.status = USemiringStatus::Unknown;
    return v;
  }

  const std::size_t n = lhs.scans.size();
  std::vector<std::size_t> perm(n);
  std::iota(perm.begin(), perm.end(), 0);
  bool matched = false;
  bool nullableSelfEqDiv = false;
  std::string divDetail;
  do {
    bool tableMatch = true;
    for (std::size_t i = 0; i < n; ++i) {
      if (rhs.scans[i].tableKey != lhs.scans[perm[i]].tableKey) {
        tableMatch = false;
        break;
      }
    }
    if (!tableMatch) continue;
    if (compareBranchWithPerm(lhs, rhs, perm, nullableSelfEqDiv, divDetail)) {
      matched = true;
      break;
    }
  } while (std::next_permutation(perm.begin(), perm.end()));

  if (!matched) {
    if (nullableSelfEqDiv) {
      v.status = USemiringStatus::ProvenNotEquivalent;
      v.divergenceReason = std::move(divDetail);
      return v;
    }
    v.status = USemiringStatus::Unknown;
    return v;
  }

  if (!ignoreBranchSquash && lhs.squashed != rhs.squashed) {
    const bool unsquashedDistinct =
        lhs.squashed ? rhs.isProvenDistinct() : lhs.isProvenDistinct();
    if (!unsquashedDistinct) {
      v.status = USemiringStatus::ProvenNotEquivalent;
      v.divergenceReason =
          "DISTINCT (set squashing) vs bag semantics on non-unique projection";
      return v;
    }
  }

  v.status = USemiringStatus::ProvenEquivalent;
  v.proofSummary = "U-Semiring proved equivalence over " + std::to_string(n) +
                   " scan(s) with 3VL RexEGraph normalization" +
                   (lhs.squashed != rhs.squashed ? " and proven unique-key distinctness" : "");
  return v;
}

} // namespace

const char *uSemiringStatusName(USemiringStatus status) noexcept {
  switch (status) {
  case USemiringStatus::ProvenEquivalent: return "proven_equivalent";
  case USemiringStatus::ProvenNotEquivalent: return "proven_not_equivalent";
  case USemiringStatus::Unknown: return "unknown";
  }
  return "unknown";
}

USemiringVerdict verifyUSemiringEquivalence(const LogicalPlan &lhs,
                                            const LogicalPlan &rhs,
                                            const compiler::CatalogSnapshot *catalog) {
  USemiringVerdict v;
  if (lhs.root == 0 || rhs.root == 0) return v;
  if (hasUnsupportedQueryClauses(lhs) || hasUnsupportedQueryClauses(rhs)) return v;

  USemiringQuery ql, qr;
  if (!extractQuery(lhs, lhs.root, catalog, ql) ||
      !extractQuery(rhs, rhs.root, catalog, qr)) {
    return v;
  }
  if (ql.branches.empty() || qr.branches.empty()) return v;

  // Check output arity first.
  const std::size_t lArity = ql.branches.front().projections.size();
  const std::size_t rArity = qr.branches.front().projections.size();
  if (lArity != rArity) {
    v.status = USemiringStatus::ProvenNotEquivalent;
    v.divergenceReason = "output projection arity mismatch (" +
                         std::to_string(lArity) + " vs " +
                         std::to_string(rArity) + ")";
    return v;
  }

  // Bag vs Set squashing on UNION vs UNION ALL.
  if (ql.isSetOp || qr.isSetOp) {
    if (ql.branches.size() != qr.branches.size()) {
      v.status = USemiringStatus::Unknown;
      return v;
    }
    if (ql.squashed != qr.squashed) {
      v.status = USemiringStatus::ProvenNotEquivalent;
      v.divergenceReason =
          "UNION (set squashing) vs UNION ALL (bag semantics) mismatch";
      return v;
    }
    // Check ordered match first, then commutative swap for 2-branch unions.
    bool allEq = true;
    for (std::size_t i = 0; i < ql.branches.size(); ++i) {
      if (!compareBranch(ql.branches[i], qr.branches[i], true).provenEquivalent()) {
        allEq = false;
        break;
      }
    }
    if (!allEq && ql.branches.size() == 2) {
      allEq = compareBranch(ql.branches[0], qr.branches[1], true).provenEquivalent() &&
              compareBranch(ql.branches[1], qr.branches[0], true).provenEquivalent();
    }
    if (allEq) {
      v.status = USemiringStatus::ProvenEquivalent;
      v.proofSummary = std::string("U-Semiring proved ") +
                       (ql.squashed ? "UNION" : "UNION ALL") +
                       " equivalence across " + std::to_string(ql.branches.size()) +
                       " branches";
      return v;
    }
    return v;
  }

  return compareBranch(ql.branches[0], qr.branches[0], false);
}

} // namespace quesail::sql::optimizer
