#include "ir_rel_to_sql_advanced.hpp"
#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"
#include "quesail/sql/optimizer/rex_semantic.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace quesail::sql::optimizer::ir_advanced {
namespace {

std::string upperCopy(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string aliasSuffix(const OptimizerDialectPolicy &policy, const std::string &alias) {
  if (alias.empty()) return {};
  return (policy.supportsAsOnDerivedTable ? " AS " : " ") + policy.quoteIdentifier(alias);
}

std::string slotIdent(std::size_t ord) {
  return "c" + std::to_string(ord + 1);
}

bool hasUniqueNonEmptyNames(const std::vector<ColumnRef> &cols) {
  if (cols.empty()) return false;
  std::unordered_set<std::string> seen;
  for (const auto &c : cols) {
    if (c.name.empty()) return false;
    if (!seen.insert(upperCopy(c.name)).second) return false;
  }
  return true;
}

bool matchesTableQualifier(const compiler::ModelStatement *q,
                           const ColumnRef &col,
                           std::string_view qualifierUpper) {
  if (!q || col.query != q->id || col.table >= q->tables.size()) return false;
  const auto &tbl = q->tables[col.table];
  if (!tbl.alias.empty() && upperCopy(tbl.alias) == qualifierUpper) return true;
  if (!tbl.name.empty() && upperCopy(tbl.name.back()) == qualifierUpper) return true;
  return false;
}

void markMatchingColumn(const std::vector<ColumnRef> &scopeOutputs,
                        compiler::QueryId qid,
                        std::size_t table,
                        std::string_view colName,
                        DemandMask &mask) {
  const std::string targetUp = upperCopy(colName);
  for (std::size_t i = 0; i < scopeOutputs.size() && i < mask.size(); ++i) {
    const auto &c = scopeOutputs[i];
    if (c.query == qid && c.table == table && upperCopy(c.name) == targetUp)
      mask[i] = true;
  }
}

void markByNameAndQual(const compiler::ModelStatement *q,
                       const std::vector<ColumnRef> &scopeOutputs,
                       const std::vector<std::string> &nameParts,
                       DemandMask &mask) {
  if (nameParts.empty()) return;
  const std::string colUp = upperCopy(nameParts.back());
  const bool hasQual = nameParts.size() >= 2;
  const std::string qualUp = hasQual ? upperCopy(nameParts[nameParts.size() - 2]) : std::string{};
  bool matched = false;
  for (std::size_t i = 0; i < scopeOutputs.size() && i < mask.size(); ++i) {
    if (upperCopy(scopeOutputs[i].name) != colUp) continue;
    if (hasQual && !matchesTableQualifier(q, scopeOutputs[i], qualUp)) continue;
    mask[i] = true;
    matched = true;
  }
  if (!matched && hasQual) {
    for (std::size_t i = 0; i < scopeOutputs.size() && i < mask.size(); ++i) {
      if (upperCopy(scopeOutputs[i].name) == colUp) mask[i] = true;
    }
  }
}

void scanSubqueryOuterRefs(const LogicalPlan &plan,
                           compiler::QueryId subQid,
                           compiler::QueryId outerQid,
                           const std::vector<ColumnRef> &outerScope,
                           DemandMask &mask,
                           std::unordered_set<compiler::QueryId> &seenQueries,
                           std::size_t depth) {
  if (depth > 16 || !subQid || subQid > plan.program.queries.size()) return;
  if (!seenQueries.insert(subQid).second) return;
  const auto &sq = plan.program.queries[subQid - 1];
  for (const auto &e : sq.expressions) {
    if (e.kind == compiler::ModelExprKind::Name && e.binding && e.binding->scope == outerQid) {
      std::string colName = e.name.empty() ? std::string{} : e.name.back();
      if (outerQid > 0 && outerQid <= plan.program.queries.size()) {
        const auto &oq = plan.program.queries[outerQid - 1];
        if (e.binding->table < oq.tables.size()) {
          const auto &def = oq.tables[e.binding->table].definition;
          if (def && e.binding->column < def->columns.size())
            colName = def->columns[e.binding->column].name;
        }
      }
      if (!colName.empty())
        markMatchingColumn(outerScope, outerQid, e.binding->table, colName, mask);
    }
    if (e.query && e.query != subQid)
      scanSubqueryOuterRefs(plan, e.query, outerQid, outerScope, mask, seenQueries, depth + 1);
  }
}

void markAstExprDemand(const LogicalPlan &plan,
                       const compiler::ModelStatement &q,
                       compiler::ExprId eid,
                       const std::vector<ColumnRef> &scopeOutputs,
                       DemandMask &mask,
                       std::unordered_set<compiler::ExprId> &seenExprs,
                       std::size_t depth) {
  if (depth > 48 || !eid || eid >= q.expressions.size()) return;
  if (!seenExprs.insert(eid).second) return;
  const auto &e = q.expressions[eid];

  if (e.query != 0) {
    std::unordered_set<compiler::QueryId> seenQueries;
    scanSubqueryOuterRefs(plan, e.query, q.id, scopeOutputs, mask, seenQueries, 0);
  }

  if (e.outputColumn) {
    if (*e.outputColumn < mask.size()) mask[*e.outputColumn] = true;
    if (*e.outputColumn < q.projections.size()) {
      markAstExprDemand(plan, q, q.projections[*e.outputColumn].expression,
                        scopeOutputs, mask, seenExprs, depth + 1);
    }
    return;
  }

  // COUNT(*) does not require any table column; avoid forcing unreferenced columns like private_text.
  if (e.kind == compiler::ModelExprKind::Call && !e.name.empty() &&
      upperCopy(e.name.back()) == "COUNT" && e.operands.size() == 1 &&
      e.operands[0] && e.operands[0] < q.expressions.size() &&
      q.expressions[e.operands[0]].kind == compiler::ModelExprKind::Star) {
    return;
  }

  if (e.kind == compiler::ModelExprKind::Star) {
    if (e.name.size() >= 2) {
      const std::string qualUp = upperCopy(e.name[e.name.size() - 2]);
      for (std::size_t i = 0; i < scopeOutputs.size() && i < mask.size(); ++i) {
        if (matchesTableQualifier(&q, scopeOutputs[i], qualUp)) mask[i] = true;
      }
    } else {
      std::fill(mask.begin(), mask.end(), true);
    }
    return;
  }

  if (e.kind == compiler::ModelExprKind::Name) {
    if (e.binding) {
      std::string colName = e.name.empty() ? std::string{} : e.name.back();
      if (e.binding->scope > 0 && e.binding->scope <= plan.program.queries.size()) {
        const auto &sq = plan.program.queries[e.binding->scope - 1];
        if (e.binding->table < sq.tables.size()) {
          const auto &def = sq.tables[e.binding->table].definition;
          if (def && e.binding->column < def->columns.size())
            colName = def->columns[e.binding->column].name;
        }
      }
      if (!colName.empty()) {
        const std::size_t beforeCount =
            static_cast<std::size_t>(std::count(mask.begin(), mask.end(), true));
        markMatchingColumn(scopeOutputs, e.binding->scope, e.binding->table, colName, mask);
        const std::size_t afterCount =
            static_cast<std::size_t>(std::count(mask.begin(), mask.end(), true));
        if (afterCount == beforeCount) {
          // Derived or rewritten scope where query/table IDs shifted: match by column name.
          markByNameAndQual(&q, scopeOutputs, e.name, mask);
        }
      }
    } else {
      markByNameAndQual(&q, scopeOutputs, e.name, mask);
    }
    return;
  }

  for (const auto opId : e.operands)
    markAstExprDemand(plan, q, opId, scopeOutputs, mask, seenExprs, depth + 1);
}

void markRexDemand(const LogicalPlan &plan,
                   RexId rid,
                   const compiler::ModelStatement *q,
                   const std::vector<ColumnRef> &scopeOutputs,
                   DemandMask &mask,
                   std::unordered_set<RexId> &seenRex,
                   std::size_t depth) {
  if (depth > 48 || !rid || rid >= plan.rex.nodes.size()) return;
  if (!seenRex.insert(rid).second) return;

  const auto [rQid, rEid] = rexProvenance(plan, rid);
  if (rQid && rEid && rQid <= plan.program.queries.size()) {
    std::unordered_set<compiler::ExprId> seenExprs;
    markAstExprDemand(plan, plan.program.queries[rQid - 1], rEid, scopeOutputs, mask, seenExprs, 0);
  }

  const auto &rn = plan.rex.nodes[rid];
  if (rn.kind == RexKind::InputRef) {
    bool matched = false;
    if (rn.column && !rn.column->name.empty()) {
      const std::string colUp = upperCopy(rn.column->name);
      for (std::size_t i = 0; i < scopeOutputs.size() && i < mask.size(); ++i) {
        const auto &c = scopeOutputs[i];
        if (c.query == rn.column->query && c.table == rn.column->table &&
            upperCopy(c.name) == colUp) {
          mask[i] = true;
          matched = true;
        }
      }
      if (!matched && q && rn.column->query != q->id) {
        // Outer correlated reference; do not mark an unrelated inner slot by ordinal.
        return;
      }
    }
    if (!matched && rn.inputOrdinal < mask.size())
      mask[rn.inputOrdinal] = true;
    return;
  }

  for (const RexId a : rn.args)
    markRexDemand(plan, a, q, scopeOutputs, mask, seenRex, depth + 1);
}

void markKeyPairDemand(const LogicalPlan &plan,
                       const JoinKeyPair &pair,
                       const compiler::ModelStatement *q,
                       const std::vector<ColumnRef> &scopeOutputs,
                       DemandMask &mask) {
  std::unordered_set<RexId> seen;
  markRexDemand(plan, pair.left, q, scopeOutputs, mask, seen, 0);
  markRexDemand(plan, pair.right, q, scopeOutputs, mask, seen, 0);
}

std::string uniqueAutoCteName(std::string base, std::unordered_set<std::string> &usedUpper) {
  if (base.empty()) base = "quesail_cte";
  if (usedUpper.insert(upperCopy(base)).second) return base;
  for (std::size_t suffix = 2;; ++suffix) {
    const std::string candidate = base + "_" + std::to_string(suffix);
    if (usedUpper.insert(upperCopy(candidate)).second) return candidate;
  }
}

RelId fallbackFindCteRoot(const LogicalPlan &plan, compiler::QueryId cteQueryId) {
  for (std::size_t i = plan.nodes.size(); i > 1;) {
    --i;
    const auto &n = plan.nodes[i];
    if (n.kind == RelKind::Subquery && n.inputs.size() == 1 && n.table) {
      if (n.query > 0 && n.query <= plan.program.queries.size()) {
        const auto &parentQ = plan.program.queries[n.query - 1];
        if (*n.table < parentQ.tables.size() && parentQ.tables[*n.table].query == cteQueryId)
          return n.inputs.front();
      }
    }
  }
  for (std::size_t i = plan.nodes.size(); i > 1;) {
    --i;
    const auto &n = plan.nodes[i];
    if (n.query == cteQueryId && n.kind != RelKind::WorkingTableScan)
      return static_cast<RelId>(i);
  }
  return 0;
}

bool isRecursiveBody(const LogicalPlan &plan, RelId bodyRoot) {
  std::vector<RelId> stack{bodyRoot};
  std::unordered_set<RelId> seen;
  while (!stack.empty()) {
    const RelId cur = stack.back();
    stack.pop_back();
    if (!cur || cur >= plan.nodes.size() || !seen.insert(cur).second) continue;
    const auto &n = plan.nodes[cur];
    if (n.kind == RelKind::RepeatUnion || n.kind == RelKind::WorkingTableScan) return true;
    for (const RelId ch : n.inputs) stack.push_back(ch);
  }
  return false;
}

std::string formatScalarTypeForDialect(const compiler::SqlType &type,
                                       const OptimizerDialectPolicy &policy,
                                       bool pgStrict) {
  const auto family = compiler::dialectSpecFor(policy.profile).family;
  if (pgStrict) {
    if (type.sqliteAffinity || !type.opaqueName.empty()) return {};
    if (const auto bits = signedIntegerBits(type))
      return *bits == 16 ? "smallint" : (*bits == 32 ? "integer" : "bigint");
    switch (type.family) {
    case compiler::TypeFamily::Boolean:
      return "boolean";
    case compiler::TypeFamily::Decimal: {
      if (type.scale && !type.precision) return {};
      std::string out = "numeric";
      if (type.precision) {
        out += "(" + std::to_string(*type.precision);
        if (type.scale) out += "," + std::to_string(*type.scale);
        out.push_back(')');
      }
      return out;
    }
    case compiler::TypeFamily::Floating:
      if (type.bits == 32) return "real";
      if (type.bits == 64) return "double precision";
      return {};
    case compiler::TypeFamily::Date:
      return "date";
    default:
      return {};
    }
  }

  switch (type.family) {
  case compiler::TypeFamily::Integer: {
    const auto bits = signedIntegerBits(type);
    if (family == compiler::DialectFamily::MySql) return "SIGNED";
    if (family == compiler::DialectFamily::Oracle) {
      if (bits && *bits == 16) return "NUMBER(5)";
      if (bits && *bits == 32) return "NUMBER(10)";
      if (bits && *bits == 64) return "NUMBER(19)";
      return "NUMBER";
    }
    if (family == compiler::DialectFamily::SqlServer) {
      if (bits && *bits == 16) return "SMALLINT";
      if (bits && *bits == 64) return "BIGINT";
      return "INT";
    }
    if (family == compiler::DialectFamily::Sqlite) return "INTEGER";
    if (bits && *bits == 16) return "SMALLINT";
    if (bits && *bits == 64) return "BIGINT";
    return "INTEGER";
  }
  case compiler::TypeFamily::Boolean:
    if (family == compiler::DialectFamily::MySql) return "SIGNED";
    if (family == compiler::DialectFamily::Oracle) return "NUMBER(1)";
    if (family == compiler::DialectFamily::SqlServer) return "BIT";
    if (family == compiler::DialectFamily::Sqlite) return "INTEGER";
    return "BOOLEAN";
  case compiler::TypeFamily::Decimal: {
    if (type.scale && !type.precision) return {};
    std::string base = (family == compiler::DialectFamily::Oracle) ? "NUMBER"
                                                                   : (family == compiler::DialectFamily::Sqlite ? "NUMERIC" : "DECIMAL");
    if (type.precision) {
      base += "(" + std::to_string(*type.precision);
      if (type.scale) base += "," + std::to_string(*type.scale);
      base.push_back(')');
    }
    return base;
  }
  case compiler::TypeFamily::Floating:
    if (family == compiler::DialectFamily::MySql) return "DOUBLE";
    if (family == compiler::DialectFamily::Oracle)
      return type.bits == 32 ? "BINARY_FLOAT" : "BINARY_DOUBLE";
    if (family == compiler::DialectFamily::SqlServer)
      return type.bits == 32 ? "REAL" : "FLOAT";
    if (family == compiler::DialectFamily::Sqlite) return "REAL";
    return type.bits == 32 ? "REAL" : "DOUBLE PRECISION";
  case compiler::TypeFamily::Date:
    return "DATE";
  case compiler::TypeFamily::Character:
  case compiler::TypeFamily::VarCharacter:
    if (family == compiler::DialectFamily::MySql) return "CHAR";
    if (family == compiler::DialectFamily::Oracle) return "VARCHAR2(4000)";
    if (family == compiler::DialectFamily::SqlServer) return "NVARCHAR(MAX)";
    if (family == compiler::DialectFamily::Sqlite) return "TEXT";
    return "TEXT";
  default:
    return {};
  }
}

compiler::CteMaterialization mergeMaterialization(compiler::CteMaterialization a,
                                                  compiler::CteMaterialization b,
                                                  bool &conflict) {
  conflict = false;
  if (a == compiler::CteMaterialization::Default) return b;
  if (b == compiler::CteMaterialization::Default) return a;
  if (a == b) return a;
  conflict = true;
  return a;
}

bool supportsFilterWhere(const OptimizerDialectPolicy &policy) {
  const auto family = compiler::dialectSpecFor(policy.profile).family;
  return family == compiler::DialectFamily::Postgres ||
         family == compiler::DialectFamily::Sqlite;
}

// Wraps a rendered arm query so each column has a deterministic accessible name in the outer scope.
struct ArmBinding {
  std::string fromSql;
  std::string alias;
  std::vector<std::string> colNames;
};

bool bindSetArm(const LogicalPlan &plan,
                RelId armId,
                const OptimizerDialectPolicy &policy,
                const RenderCallbacks &cb,
                ArmBinding &out,
                std::string &err) {
  const auto &armNode = plan.nodes.at(armId);
  const std::string armSql = cb.renderBlock(armId, err);
  if (armSql.empty()) return false;

  const std::string alias = cb.nextAlias();
  out.alias = alias;
  out.colNames.clear();
  out.colNames.reserve(armNode.outputs.size());

  const auto family = compiler::dialectSpecFor(policy.profile).family;
  const bool canUseDerivedColList =
      family == compiler::DialectFamily::Postgres ||
      family == compiler::DialectFamily::SqlServer ||
      family == compiler::DialectFamily::Sqlite;

  if (hasUniqueNonEmptyNames(armNode.outputs)) {
    for (const auto &c : armNode.outputs) out.colNames.push_back(c.name);
    out.fromSql = "(" + armSql + ")" + aliasSuffix(policy, alias);
    return true;
  }

  if (canUseDerivedColList) {
    out.fromSql = "(" + armSql + ")" + aliasSuffix(policy, alias) + "(";
    for (std::size_t i = 0; i < armNode.outputs.size(); ++i) {
      if (i) out.fromSql += ", ";
      const std::string slot = slotIdent(i);
      out.colNames.push_back(slot);
      out.fromSql += policy.quoteIdentifier(slot);
    }
    out.fromSql.push_back(')');
    return true;
  }

  err = "set operation arm lacks unique column names for target dialect";
  return false;
}

bool isNarrowed(const DemandMask *demand, std::size_t width) {
  if (!demand || demand->size() != width) return false;
  return std::find(demand->begin(), demand->end(), false) != demand->end();
}

std::string renderNullSafeMembership(const LogicalPlan &plan,
                                     const RelNode &node,
                                     const OptimizerDialectPolicy &policy,
                                     const DemandMask *demand,
                                     bool topLevel,
                                     const RenderCallbacks &cb,
                                     std::string &err) {
  const std::size_t width = node.outputs.size();
  const bool narrow = !topLevel && isNarrowed(demand, width);
  if (narrow) {
    const std::string inner = renderNullSafeMembership(plan, node, policy, nullptr, false, cb, err);
    if (inner.empty()) return {};
    const std::string outerAlias = cb.nextAlias();
    const bool uniqueOut = hasUniqueNonEmptyNames(node.outputs);
    std::string out = "SELECT ";
    bool any = false;
    for (std::size_t i = 0; i < width; ++i) {
      if (!(*demand)[i]) continue;
      if (any) out += ", ";
      const std::string col = uniqueOut ? node.outputs[i].name : slotIdent(i);
      out += policy.quoteIdentifier(outerAlias) + "." + policy.quoteIdentifier(col);
      any = true;
    }
    if (!any) out += "1";
    out += " FROM (" + inner + ")" + aliasSuffix(policy, outerAlias);
    return out;
  }

  ArmBinding left;
  if (!bindSetArm(plan, node.inputs.front(), policy, cb, left, err)) return {};

  std::string out = "SELECT DISTINCT ";
  const bool uniqueOut = hasUniqueNonEmptyNames(node.outputs);
  for (std::size_t i = 0; i < width; ++i) {
    if (i) out += ", ";
    out += policy.quoteIdentifier(left.alias) + "." + policy.quoteIdentifier(left.colNames[i]);
    if (uniqueOut && node.outputs[i].name != left.colNames[i])
      out += " AS " + policy.quoteIdentifier(node.outputs[i].name);
  }
  out += " FROM " + left.fromSql;

  for (std::size_t arm = 1; arm < node.inputs.size(); ++arm) {
    if (cb.checkBudget && !cb.checkBudget(out.size(), err)) return {};
    ArmBinding right;
    if (!bindSetArm(plan, node.inputs[arm], policy, cb, right, err)) return {};
    out += (arm == 1) ? " WHERE " : " AND ";
    if (node.setKind == compiler::SetKind::Except) out += "NOT ";
    out += "EXISTS (SELECT 1 FROM " + right.fromSql + " WHERE ";
    for (std::size_t i = 0; i < width; ++i) {
      if (i) out += " AND ";
      const std::string lhs = policy.quoteIdentifier(left.alias) + "." + policy.quoteIdentifier(left.colNames[i]);
      const std::string rhs = policy.quoteIdentifier(right.alias) + "." + policy.quoteIdentifier(right.colNames[i]);
      out += formatNullSafeEq(lhs, rhs, policy);
    }
    out.push_back(')');
  }
  return out;
}

std::string renderBranchAggregate(const LogicalPlan &plan,
                                  const RelNode &node,
                                  const OptimizerDialectPolicy &policy,
                                  const DemandMask *demand,
                                  bool topLevel,
                                  const RenderCallbacks &cb,
                                  std::string &err) {
  constexpr const char *kBranchCol = "quesail_branch";
  const std::size_t width = node.outputs.size();
  const bool uniqueOut = hasUniqueNonEmptyNames(node.outputs);
  const std::string combinedAlias = cb.nextAlias();

  std::vector<std::string> canonCols;
  canonCols.reserve(width);
  for (std::size_t i = 0; i < width; ++i)
    canonCols.push_back(uniqueOut ? node.outputs[i].name : slotIdent(i));

  std::string out = "SELECT ";
  bool any = false;
  for (std::size_t i = 0; i < width; ++i) {
    if (!topLevel && demand && demand->size() == width && !(*demand)[i]) continue;
    if (any) out += ", ";
    out += policy.quoteIdentifier(combinedAlias) + "." + policy.quoteIdentifier(canonCols[i]);
    if (topLevel && !node.outputs[i].name.empty() && node.outputs[i].name != canonCols[i])
      out += " AS " + policy.quoteIdentifier(node.outputs[i].name);
    any = true;
  }
  if (!any) out += "1";

  out += " FROM (";
  for (std::size_t arm = 0; arm < node.inputs.size(); ++arm) {
    if (cb.checkBudget && !cb.checkBudget(out.size(), err)) return {};
    ArmBinding src;
    if (!bindSetArm(plan, node.inputs[arm], policy, cb, src, err)) return {};
    if (arm) out += " UNION ALL ";
    out += "SELECT ";
    for (std::size_t i = 0; i < width; ++i) {
      if (i) out += ", ";
      out += policy.quoteIdentifier(src.alias) + "." + policy.quoteIdentifier(src.colNames[i]);
      if (src.colNames[i] != canonCols[i])
        out += " AS " + policy.quoteIdentifier(canonCols[i]);
    }
    out += ", " + std::to_string(arm) + " AS " + policy.quoteIdentifier(kBranchCol);
    out += " FROM " + src.fromSql;
  }
  out += ")" + aliasSuffix(policy, combinedAlias) + " GROUP BY ";
  for (std::size_t i = 0; i < width; ++i) {
    if (i) out += ", ";
    out += policy.quoteIdentifier(combinedAlias) + "." + policy.quoteIdentifier(canonCols[i]);
  }
  out += " HAVING ";
  const bool useFilter = supportsFilterWhere(policy);
  const std::string branchRef =
      policy.quoteIdentifier(combinedAlias) + "." + policy.quoteIdentifier(kBranchCol);
  for (std::size_t arm = 0; arm < node.inputs.size(); ++arm) {
    if (arm) out += " AND ";
    const bool negated = (node.setKind == compiler::SetKind::Except && arm > 0);
    if (useFilter) {
      out += "COUNT(*) FILTER (WHERE " + branchRef + " = " + std::to_string(arm) + ")";
    } else {
      out += "SUM(CASE WHEN " + branchRef + " = " + std::to_string(arm) + " THEN 1 ELSE 0 END)";
    }
    out += negated ? " = 0" : " > 0";
  }
  return out;
}

} // namespace

bool discoverCtes(const LogicalPlan &plan,
                  RelId root,
                  const compiler::GenerationOptions &options,
                  CtePlan &out,
                  std::string &err) {
  out = CtePlan{};
  if (root == 0 || root >= plan.nodes.size() || plan.program.queries.empty()) {
    err = "CTE discovery requires a valid plan";
    return false;
  }
  if (options.shouldStop && options.shouldStop()) {
    err = "relational SQL generation cancelled";
    return false;
  }

  const auto &rootNode = plan.nodes[root];
  if (!rootNode.query || rootNode.query > plan.program.queries.size()) {
    err = "root relation missing query binding";
    return false;
  }
  const auto &rootQuery = plan.program.queries[rootNode.query - 1];

  struct ExplicitMeta {
    std::string name;
    std::vector<std::string> columns;
    compiler::CteMaterialization materialization = compiler::CteMaterialization::Default;
    bool recursive = false;
  };
  std::unordered_map<compiler::QueryId, ExplicitMeta> explicitByQuery;
  std::unordered_set<std::string> usedNames;

  for (const auto &cte : rootQuery.ctes) {
    if (!cte.query || cte.name.empty()) {
      err = "CTE lacks query body or name";
      return false;
    }
    ExplicitMeta meta;
    meta.name = cte.name;
    meta.columns = cte.columns;
    meta.materialization = cte.materialization;
    if (cte.query <= plan.program.queries.size()) {
      const auto &cq = plan.program.queries[cte.query - 1];
      if (cq.setOperation && cq.setOperation->recursive) meta.recursive = true;
    }
    usedNames.insert(upperCopy(meta.name));
    explicitByQuery[cte.query] = std::move(meta);
    if (rootQuery.recursiveWith) out.hasRecursive = true;
  }

  std::unordered_map<compiler::QueryId, std::size_t> indexByQuery;
  std::unordered_map<RelId, std::size_t> indexByRel;
  std::vector<bool> done(plan.nodes.size(), false);
  std::vector<bool> active(plan.nodes.size(), false);
  std::size_t visits = 0;
  const std::size_t maxDepth = std::min<std::size_t>(128, options.maxNesting);

  auto registerCte = [&](compiler::QueryId qid,
                         RelId bodyRoot,
                         const std::string &preferredName,
                         const std::vector<std::string> &columns,
                         compiler::CteMaterialization mat,
                         bool recursive) -> bool {
    if (qid != 0) {
      auto qIt = indexByQuery.find(qid);
      if (qIt != indexByQuery.end()) {
        auto &existing = out.ctes[qIt->second];
        if (existing.bodyRoot != bodyRoot) {
          err = "inconsistent CTE definitions";
          return false;
        }
        bool conflict = false;
        existing.materialization = mergeMaterialization(existing.materialization, mat, conflict);
        if (conflict) {
          err = "conflicting CTE materialization hints";
          return false;
        }
        existing.recursive = existing.recursive || recursive;
        out.hasRecursive = out.hasRecursive || existing.recursive;
        return true;
      }
    }
    auto rIt = indexByRel.find(bodyRoot);
    if (rIt != indexByRel.end()) {
      auto &existing = out.ctes[rIt->second];
      bool conflict = false;
      existing.materialization = mergeMaterialization(existing.materialization, mat, conflict);
      if (conflict) {
        err = "conflicting CTE materialization hints";
        return false;
      }
      if (qid != 0 && existing.queryId == 0) {
        existing.queryId = qid;
        indexByQuery[qid] = rIt->second;
        out.nameByQuery[qid] = existing.name;
      }
      existing.recursive = existing.recursive || recursive;
      out.hasRecursive = out.hasRecursive || existing.recursive;
      return true;
    }

    DiscoveredCte entry;
    if (qid != 0) {
      auto expIt = explicitByQuery.find(qid);
      if (expIt != explicitByQuery.end()) {
        entry.name = expIt->second.name;
        entry.columns = expIt->second.columns;
        bool conflict = false;
        entry.materialization = mergeMaterialization(expIt->second.materialization, mat, conflict);
        if (conflict) {
          err = "conflicting explicit and node CTE materialization hints";
          return false;
        }
        entry.recursive = expIt->second.recursive || recursive;
      }
    }
    if (entry.name.empty()) {
      std::string base = preferredName.empty()
                             ? ("quesail_cte_" + std::to_string(qid ? qid : static_cast<compiler::QueryId>(bodyRoot)))
                             : preferredName;
      entry.name = uniqueAutoCteName(std::move(base), usedNames);
      entry.columns = columns;
      entry.materialization = mat;
      entry.recursive = recursive;
    }
    entry.queryId = qid;
    entry.bodyRoot = bodyRoot;
    entry.recursive = entry.recursive || isRecursiveBody(plan, bodyRoot);
    if (entry.recursive) out.hasRecursive = true;

    const std::size_t idx = out.ctes.size();
    if (qid != 0) {
      indexByQuery[qid] = idx;
      out.nameByQuery[qid] = entry.name;
    }
    indexByRel[bodyRoot] = idx;
    out.nameByRel[bodyRoot] = entry.name;
    out.ctes.push_back(std::move(entry));
    return true;
  };

  std::function<bool(RelId, std::size_t)> dfs = [&](RelId id, std::size_t depth) -> bool {
    if (id == 0 || id >= plan.nodes.size()) {
      err = "invalid RelId during CTE discovery";
      return false;
    }
    if (done[id]) return true;
    if (options.shouldStop && options.shouldStop()) {
      err = "relational SQL generation cancelled";
      return false;
    }
    if (++visits > options.maxVisits) {
      err = "relational SQL visit limit exceeded";
      return false;
    }
    if (active[id] || depth >= maxDepth) {
      err = "cyclic or excessive CTE dependency depth";
      return false;
    }
    active[id] = true;
    const auto &n = plan.nodes[id];
    for (const RelId ch : n.inputs) {
      if (!dfs(ch, depth + 1)) return false;
    }
    if (id != root && n.kind == RelKind::Subquery && !n.inputs.empty() && !n.scalar) {
      compiler::QueryId tblQuery = 0;
      std::string tblName;
      compiler::CteMaterialization mat = compiler::CteMaterialization::Default;
      bool isNamedCte = false;
      std::vector<std::string> tblCols;
      if (n.table && n.query > 0 && n.query <= plan.program.queries.size()) {
        const auto &parentQ = plan.program.queries[n.query - 1];
        if (*n.table < parentQ.tables.size()) {
          const auto &tbl = parentQ.tables[*n.table];
          tblQuery = tbl.query;
          mat = tbl.cteMaterialization;
          if (!tbl.name.empty()) {
            tblName = tbl.name.back();
            isNamedCte = true;
          }
          if (tblQuery != 0 && explicitByQuery.find(tblQuery) != explicitByQuery.end())
            isNamedCte = true;
          if (tblName.rfind("quesail_shared_", 0) == 0 && tbl.definition &&
              !tbl.definition->columns.empty()) {
            for (const auto &col : tbl.definition->columns) tblCols.push_back(col.name);
          }
        }
      }
      const bool shouldHoist = isNamedCte || n.materialized || n.cteReferenceCount >= 2;
      if (shouldHoist) {
        if (mat == compiler::CteMaterialization::Default && n.materialized)
          mat = compiler::CteMaterialization::Materialized;
        bool recursive = false;
        if (tblQuery != 0 && tblQuery <= plan.program.queries.size()) {
          const auto &cq = plan.program.queries[tblQuery - 1];
          if (cq.setOperation && cq.setOperation->recursive) recursive = true;
        }
        if (!registerCte(tblQuery, n.inputs.front(), tblName, tblCols, mat, recursive))
          return false;
      }
    }
    active[id] = false;
    done[id] = true;
    return true;
  };

  if (!dfs(root, 0)) return false;

  // Ensure all explicitly declared CTEs on the root query have lowered bodies.
  for (const auto &cte : rootQuery.ctes) {
    if (indexByQuery.find(cte.query) != indexByQuery.end()) continue;
    const RelId body = fallbackFindCteRoot(plan, cte.query);
    if (!body) {
      err = "unreferenced or unlowered CTE requires canonical renderer";
      return false;
    }
    if (!registerCte(cte.query, body, cte.name, cte.columns, cte.materialization,
                     rootQuery.recursiveWith && isRecursiveBody(plan, body))) {
      return false;
    }
  }
  if (!rootQuery.ctes.empty() && out.ctes.size() > 1) {
    std::unordered_map<compiler::QueryId, std::size_t> declOrder;
    for (std::size_t i = 0; i < rootQuery.ctes.size(); ++i)
      declOrder[rootQuery.ctes[i].query] = i;
    std::stable_sort(out.ctes.begin(), out.ctes.end(),
                     [&](const DiscoveredCte &a, const DiscoveredCte &b) {
                       const auto ia = declOrder.find(a.queryId);
                       const auto ib = declOrder.find(b.queryId);
                       const std::size_t oa = ia != declOrder.end() ? ia->second : rootQuery.ctes.size();
                       const std::size_t ob = ib != declOrder.end() ? ib->second : rootQuery.ctes.size();
                       return oa < ob;
                     });
  }
  return true;
}

bool emitWithPrefix(const LogicalPlan &plan,
                    const CtePlan &ctePlan,
                    const OptimizerDialectPolicy &policy,
                    const RenderCallbacks &cb,
                    std::string &out,
                    std::string &err) {
  (void)plan;
  out.clear();
  if (ctePlan.ctes.empty()) return true;
  if (cb.checkBudget && !cb.checkBudget(0, err)) return false;

  out = (ctePlan.hasRecursive && policy.supportsRecursiveKeyword)
            ? "WITH RECURSIVE "
            : "WITH ";
  for (std::size_t i = 0; i < ctePlan.ctes.size(); ++i) {
    if (cb.checkBudget && !cb.checkBudget(out.size(), err)) return false;
    const auto &cte = ctePlan.ctes[i];
    if (!cte.bodyRoot || cte.name.empty()) {
      err = "CTE lacks body or name";
      return false;
    }
    const std::string bodySql = cb.renderBlock(cte.bodyRoot, err);
    if (bodySql.empty()) return false;
    if (i) out += ", ";
    out += policy.quoteIdentifier(cte.name);
    if (!cte.columns.empty()) {
      out.push_back('(');
      for (std::size_t ci = 0; ci < cte.columns.size(); ++ci) {
        if (ci) out += ", ";
        out += policy.quoteIdentifier(cte.columns[ci]);
      }
      out.push_back(')');
    }
    out += " AS ";
    if (policy.supportsCteMaterializedHint) {
      if (cte.materialization == compiler::CteMaterialization::Materialized)
        out += "MATERIALIZED ";
      else if (cte.materialization == compiler::CteMaterialization::NotMaterialized)
        out += "NOT MATERIALIZED ";
    }
    out += "(" + bodySql + ")";
    if (cb.checkBudget && !cb.checkBudget(out.size(), err)) return false;
  }
  out.push_back(' ');
  return true;
}

DemandMap computeColumnDemand(const LogicalPlan &plan,
                              RelId root,
                              const CtePlan &ctePlan) {
  DemandMap map;
  if (root == 0 || root >= plan.nodes.size()) return map;

  std::unordered_map<compiler::QueryId, RelId> cteBodyByQuery;
  for (const auto &cte : ctePlan.ctes) {
    if (cte.queryId != 0) cteBodyByQuery[cte.queryId] = cte.bodyRoot;
  }

  std::vector<RelId> worklist;
  std::unordered_set<RelId> queued;

  auto merge = [&](RelId target, const DemandMask &bits) {
    if (target == 0 || target >= plan.nodes.size()) return;
    const std::size_t width = plan.nodes[target].outputs.size();
    auto it = map.find(target);
    bool changed = false;
    if (it == map.end()) {
      it = map.emplace(target, DemandMask(width, false)).first;
      changed = true;
    }
    auto &dest = it->second;
    const std::size_t n = std::min(dest.size(), bits.size());
    for (std::size_t i = 0; i < n; ++i) {
      if (bits[i] && !dest[i]) {
        dest[i] = true;
        changed = true;
      }
    }
    if (changed && queued.insert(target).second)
      worklist.push_back(target);
  };

  auto mergeAll = [&](RelId target) {
    if (target == 0 || target >= plan.nodes.size()) return;
    merge(target, DemandMask(plan.nodes[target].outputs.size(), true));
  };

  // Root always demands all its visible output columns.
  mergeAll(root);
  // Recursive CTEs and CTEs with explicit column alias lists preserve full column width.
  for (const auto &cte : ctePlan.ctes) {
    if (cte.recursive || !cte.columns.empty())
      mergeAll(cte.bodyRoot);
  }

  const std::size_t maxIter = plan.nodes.size() * 16 + 256;
  std::size_t iter = 0;

  while (!worklist.empty() && iter++ < maxIter) {
    const RelId id = worklist.back();
    worklist.pop_back();
    queued.erase(id);

    const auto &n = plan.nodes[id];
    const auto &parentMask = map[id];
    const compiler::ModelStatement *q =
        (n.query > 0 && n.query <= plan.program.queries.size())
            ? &plan.program.queries[n.query - 1]
            : nullptr;

    // Propagate demand from Scan/Subquery CTE reference sites into the shared CTE definition body.
    if ((n.kind == RelKind::Scan || n.kind == RelKind::Subquery) && n.table && q &&
        *n.table < q->tables.size()) {
      const auto cteQ = q->tables[*n.table].query;
      auto bodyIt = cteBodyByQuery.find(cteQ);
      if (bodyIt != cteBodyByQuery.end() && bodyIt->second != id)
        merge(bodyIt->second, parentMask);
    }

    if (n.inputs.empty()) continue;

    switch (n.kind) {
    case RelKind::Project:
    case RelKind::Calc: {
      const RelId childId = n.inputs[0];
      const auto &childOuts = plan.nodes[childId].outputs;
      DemandMask childMask(childOuts.size(), false);
      if (n.kind == RelKind::Calc && !n.rexPredicates.empty()) {
        std::unordered_set<RexId> seen;
        for (const RexId pred : n.rexPredicates)
          markRexDemand(plan, pred, q, childOuts, childMask, seen, 0);
      }
      if (!n.rexKeys.empty() && n.rexKeys.size() == n.outputs.size()) {
        std::unordered_set<RexId> seen;
        for (std::size_t i = 0; i < n.rexKeys.size(); ++i) {
          if (i < parentMask.size() && parentMask[i])
            markRexDemand(plan, n.rexKeys[i], q, childOuts, childMask, seen, 0);
        }
      } else if (n.kind == RelKind::Calc && n.rexKeys.empty() &&
                 childOuts.size() == n.outputs.size()) {
        childMask = parentMask;
      } else if (q && !q->projections.empty() && q->projections.size() == n.outputs.size()) {
        std::unordered_set<compiler::ExprId> seenExprs;
        for (std::size_t i = 0; i < q->projections.size(); ++i) {
          if (i < parentMask.size() && parentMask[i])
            markAstExprDemand(plan, *q, q->projections[i].expression, childOuts, childMask, seenExprs, 0);
        }
      } else {
        std::fill(childMask.begin(), childMask.end(), true);
      }
      merge(childId, childMask);
      for (std::size_t k = 1; k < n.inputs.size(); ++k) mergeAll(n.inputs[k]);
      break;
    }
    case RelKind::Filter: {
      const RelId childId = n.inputs[0];
      const auto &childOuts = plan.nodes[childId].outputs;
      DemandMask childMask =
          (childOuts.size() == parentMask.size()) ? parentMask : DemandMask(childOuts.size(), true);
      std::unordered_set<RexId> seen;
      for (const RexId pred : n.rexPredicates)
        markRexDemand(plan, pred, q, childOuts, childMask, seen, 0);
      merge(childId, childMask);
      for (std::size_t k = 1; k < n.inputs.size(); ++k) mergeAll(n.inputs[k]);
      break;
    }
    case RelKind::Join:
    case RelKind::Correlate: {
      if (n.inputs.size() != 2) {
        for (const RelId ch : n.inputs) mergeAll(ch);
        break;
      }
      const RelId lId = n.inputs[0];
      const RelId rId = n.inputs[1];
      const auto &lOuts = plan.nodes[lId].outputs;
      const auto &rOuts = plan.nodes[rId].outputs;
      std::vector<ColumnRef> combined;
      combined.reserve(lOuts.size() + rOuts.size());
      combined.insert(combined.end(), lOuts.begin(), lOuts.end());
      combined.insert(combined.end(), rOuts.begin(), rOuts.end());
      DemandMask combinedMask(combined.size(), false);
      if (parentMask.size() == combined.size()) {
        combinedMask = parentMask;
      } else {
        std::fill(combinedMask.begin(), combinedMask.end(), true);
      }
      std::unordered_set<RexId> seen;
      for (const RexId pred : n.rexPredicates)
        markRexDemand(plan, pred, q, combined, combinedMask, seen, 0);
      if (n.membershipKeys) markKeyPairDemand(plan, *n.membershipKeys, q, combined, combinedMask);
      if (n.correlationKeys) markKeyPairDemand(plan, *n.correlationKeys, q, combined, combinedMask);
      DemandMask lMask(combinedMask.begin(), combinedMask.begin() + lOuts.size());
      DemandMask rMask(combinedMask.begin() + lOuts.size(), combinedMask.end());
      if (n.kind == RelKind::Correlate && !n.correlationKeys && q) {
        std::unordered_set<compiler::QueryId> seenQueries;
        const auto rQid = plan.nodes[rId].query;
        if (rQid != 0 && rQid != q->id)
          scanSubqueryOuterRefs(plan, rQid, q->id, lOuts, lMask, seenQueries, 0);
      }
      merge(lId, lMask);
      merge(rId, rMask);
      break;
    }
    case RelKind::SemiJoin:
    case RelKind::AntiJoin:
    case RelKind::MarkJoin: {
      if (n.inputs.size() != 2) {
        for (const RelId ch : n.inputs) mergeAll(ch);
        break;
      }
      const RelId lId = n.inputs[0];
      const RelId rId = n.inputs[1];
      const auto &lOuts = plan.nodes[lId].outputs;
      const auto &rOuts = plan.nodes[rId].outputs;
      std::vector<ColumnRef> combined;
      combined.reserve(lOuts.size() + rOuts.size());
      combined.insert(combined.end(), lOuts.begin(), lOuts.end());
      combined.insert(combined.end(), rOuts.begin(), rOuts.end());
      DemandMask combinedMask(combined.size(), false);
      const std::size_t copyN = std::min(parentMask.size(), lOuts.size());
      for (std::size_t i = 0; i < copyN; ++i) combinedMask[i] = parentMask[i];
      std::unordered_set<RexId> seen;
      for (const RexId pred : n.rexPredicates)
        markRexDemand(plan, pred, q, combined, combinedMask, seen, 0);
      if (n.membershipKeys) markKeyPairDemand(plan, *n.membershipKeys, q, combined, combinedMask);
      DemandMask lMask(combinedMask.begin(), combinedMask.begin() + lOuts.size());
      DemandMask rMask(combinedMask.begin() + lOuts.size(), combinedMask.end());
      if (std::find(rMask.begin(), rMask.end(), true) == rMask.end() &&
          n.rexPredicates.empty() && !n.membershipKeys) {
        std::fill(rMask.begin(), rMask.end(), true);
      }
      merge(lId, lMask);
      merge(rId, rMask);
      break;
    }
    case RelKind::Aggregate: {
      const RelId childId = n.inputs[0];
      const auto &childOuts = plan.nodes[childId].outputs;
      if (n.distinct) {
        // SELECT DISTINCT deduplicates across all output columns.
        mergeAll(childId);
        break;
      }
      DemandMask childMask =
          (childOuts.size() == parentMask.size()) ? parentMask : DemandMask(childOuts.size(), true);
      std::unordered_set<RexId> seen;
      for (const RexId gk : n.rexKeys)
        markRexDemand(plan, gk, q, childOuts, childMask, seen, 0);
      for (const auto &gs : n.rexGroupingSets) {
        for (const RexId gk : gs)
          markRexDemand(plan, gk, q, childOuts, childMask, seen, 0);
      }
      merge(childId, childMask);
      break;
    }
    case RelKind::Sort:
    case RelKind::Limit: {
      const RelId childId = n.inputs[0];
      const auto &childOuts = plan.nodes[childId].outputs;
      DemandMask childMask =
          (childOuts.size() == parentMask.size()) ? parentMask : DemandMask(childOuts.size(), true);
      std::unordered_set<RexId> seen;
      for (const RexId sk : n.rexKeys)
        markRexDemand(plan, sk, q, childOuts, childMask, seen, 0);
      merge(childId, childMask);
      break;
    }
    case RelKind::SetOperation: {
      const bool unionAll =
          (n.setKind == compiler::SetKind::Union && !n.distinct &&
           n.setAlgorithm == SetAlgorithm::Native);
      for (const RelId arm : n.inputs) {
        if (unionAll && plan.nodes[arm].outputs.size() == parentMask.size())
          merge(arm, parentMask);
        else
          mergeAll(arm);
      }
      break;
    }
    case RelKind::RepeatUnion:
      for (const RelId arm : n.inputs) mergeAll(arm);
      break;
    case RelKind::Window:
    case RelKind::Subquery:
    case RelKind::Rename:
    case RelKind::Coerce:
    case RelKind::Sample: {
      const RelId childId = n.inputs[0];
      if (plan.nodes[childId].outputs.size() == parentMask.size())
        merge(childId, parentMask);
      else
        mergeAll(childId);
      break;
    }
    default:
      for (const RelId ch : n.inputs) mergeAll(ch);
      break;
    }
  }
  return map;
}

const DemandMask *demandForNode(const DemandMap &map, RelId id, std::size_t width) {
  auto it = map.find(id);
  if (it == map.end() || it->second.size() != width) return nullptr;
  return &it->second;
}

std::string formatValueTypeSql(const LogicalPlan &plan,
                               compiler::TypeId typeId,
                               const OptimizerDialectPolicy &policy) {
  const auto &type = plan.program.types.get(typeId);
  const bool pgStrict = nativePostgres(policy.profile);
  if (!type.arrayDimensions)
    return formatScalarTypeForDialect(type, policy, pgStrict);
  auto elem = type;
  elem.arrayDimensions = 0;
  const std::string elemSql = formatScalarTypeForDialect(elem, policy, pgStrict);
  if (elemSql.empty()) return {};
  return elemSql + "[]";
}

std::string renderTypedValuesSql(const LogicalPlan &plan,
                                 const RelNode &node,
                                 const compiler::ModelStatement &q,
                                 const OptimizerDialectPolicy &policy,
                                 const DemandMask *demand,
                                 bool topLevel,
                                 const RenderCallbacks &cb,
                                 std::string &err) {
  if (cb.checkBudget && !cb.checkBudget(0, err)) return {};
  const std::size_t width = node.outputs.size();
  const bool typed = (node.valueTypes.size() == width);

  // Empty relation (valueCount == 0): SELECT CAST(NULL AS <type>) ... [FROM DUAL] WHERE FALSE|1 = 0
  if (node.valueCount == 0) {
    if (!node.rexKeys.empty() || (!typed && width > 0)) {
      err = "empty relation requires resolved output types";
      return {};
    }
    std::string out = "SELECT ";
    if (width == 0) {
      out += "1";
    } else {
      bool any = false;
      for (std::size_t i = 0; i < width; ++i) {
        if (!topLevel && demand && demand->size() == width && !(*demand)[i]) continue;
        const std::string typeSql = formatValueTypeSql(plan, node.valueTypes[i], policy);
        if (typeSql.empty()) {
          err = "VALUES output type is unsupported for target dialect";
          return {};
        }
        if (any) out += ", ";
        out += "CAST(NULL AS " + typeSql + ")";
        if (!node.outputs[i].name.empty())
          out += " AS " + policy.quoteIdentifier(node.outputs[i].name);
        any = true;
      }
      if (!any) out += "1";
    }
    if (policy.requiresDualForTablelessSelect) out += " FROM DUAL";
    out += policy.supportsBooleanLiterals ? " WHERE FALSE" : " WHERE 1 = 0";
    return out;
  }

  // Unit empty-arity single row.
  if (node.valueCount == 1 && width == 0 && node.rexKeys.empty()) {
    std::string out = "SELECT 1";
    if (policy.requiresDualForTablelessSelect) out += " FROM DUAL";
    return out;
  }

  if (width == 0 || node.valueCount > 65536 ||
      node.rexKeys.size() != width * node.valueCount) {
    err = "typed VALUES requires complete row matrix";
    return {};
  }

  std::vector<std::string> formattedTypes(width);
  if (typed) {
    for (std::size_t i = 0; i < width; ++i) {
      formattedTypes[i] = formatValueTypeSql(plan, node.valueTypes[i], policy);
      if (formattedTypes[i].empty()) {
        err = "VALUES output type is unsupported for target dialect";
        return {};
      }
    }
  }

  const std::string alias = cb.nextAlias();
  std::string out = "SELECT ";
  bool any = false;
  for (std::size_t i = 0; i < width; ++i) {
    if (!topLevel && demand && demand->size() == width && !(*demand)[i]) continue;
    if (any) out += ", ";
    out += policy.quoteIdentifier(alias) + "." + policy.quoteIdentifier(slotIdent(i));
    if (!node.outputs[i].name.empty())
      out += " AS " + policy.quoteIdentifier(node.outputs[i].name);
    any = true;
  }
  if (!any) out += "1";

  const bool pgCast = typed && nativePostgres(policy.profile);
  if (!policy.supportsNativeValues) {
    out += " FROM (";
    for (std::size_t row = 0; row < node.valueCount; ++row) {
      if (cb.checkBudget && !cb.checkBudget(out.size(), err)) return {};
      if (row) out += " UNION ALL ";
      out += "SELECT ";
      for (std::size_t i = 0; i < width; ++i) {
        if (i) out += ", ";
        const std::string cell = cb.renderValueCell(q, node.rexKeys[row * width + i]);
        if (cell.empty()) {
          err = "VALUES cell expression unsupported in RelToSql";
          return {};
        }
        if (typed && pgCast)
          out += "CAST(" + cell + " AS " + formattedTypes[i] + ")";
        else
          out += cell;
        if (row == 0) out += " AS " + policy.quoteIdentifier(slotIdent(i));
      }
      if (policy.requiresDualForTablelessSelect) out += " FROM DUAL";
    }
    out += ")" + aliasSuffix(policy, alias);
    return out;
  }

  out += " FROM (VALUES ";
  for (std::size_t row = 0; row < node.valueCount; ++row) {
    if (cb.checkBudget && !cb.checkBudget(out.size(), err)) return {};
    if (row) out += ", ";
    out.push_back('(');
    for (std::size_t i = 0; i < width; ++i) {
      if (i) out += ", ";
      const std::string cell = cb.renderValueCell(q, node.rexKeys[row * width + i]);
      if (cell.empty()) {
        err = "VALUES cell expression unsupported in RelToSql";
        return {};
      }
      if (typed)
        out += "CAST(" + cell + " AS " + formattedTypes[i] + ")";
      else
        out += cell;
    }
    out.push_back(')');
  }
  out += ")" + aliasSuffix(policy, alias) + "(";
  for (std::size_t i = 0; i < width; ++i) {
    if (i) out += ", ";
    out += policy.quoteIdentifier(slotIdent(i));
  }
  out.push_back(')');
  return out;
}

std::string formatNullSafeEq(const std::string &lhs,
                             const std::string &rhs,
                             const OptimizerDialectPolicy &policy) {
  const auto &spec = compiler::dialectSpecFor(policy.profile);
  if (spec.distinctFromSupported) {
    if (spec.distinctFromOperator == "<=>")
      return lhs + " <=> " + rhs;
    return lhs + " IS NOT DISTINCT FROM " + rhs;
  }
  return "(" + lhs + " = " + rhs + " OR (" + lhs + " IS NULL AND " + rhs + " IS NULL))";
}

std::string renderAlternateSetOpSql(const LogicalPlan &plan,
                                    const RelNode &node,
                                    const OptimizerDialectPolicy &policy,
                                    const DemandMask *demand,
                                    bool topLevel,
                                    const RenderCallbacks &cb,
                                    std::string &err) {
  if (node.inputs.size() < 2 || node.inputs.size() > 64) {
    err = "alternate set operation needs 2..64 explicit inputs";
    return {};
  }
  if (!node.distinct || node.setKind == compiler::SetKind::Union || node.outputs.empty()) {
    err = "alternate set algorithm requires distinct INTERSECT or EXCEPT";
    return {};
  }
  if (node.setAlgorithm == SetAlgorithm::CorrelatedExists &&
      node.setKind != compiler::SetKind::Intersect) {
    err = "CorrelatedExists algorithm is only valid for distinct INTERSECT";
    return {};
  }
  for (const RelId arm : node.inputs) {
    if (arm == 0 || arm >= plan.nodes.size() ||
        plan.nodes[arm].outputs.size() != node.outputs.size()) {
      err = "set operation input width mismatch";
      return {};
    }
  }
  if (cb.checkBudget && !cb.checkBudget(0, err)) return {};

  if (node.setAlgorithm == SetAlgorithm::BranchAggregate)
    return renderBranchAggregate(plan, node, policy, demand, topLevel, cb, err);
  if (node.setAlgorithm == SetAlgorithm::NullSafeMembership ||
      node.setAlgorithm == SetAlgorithm::CorrelatedExists) {
    return renderNullSafeMembership(plan, node, policy, demand, topLevel, cb, err);
  }
  err = "unsupported set operation algorithm";
  return {};
}

} // namespace quesail::sql::optimizer::ir_advanced
