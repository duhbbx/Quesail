#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using namespace compiler;

std::string upperFold(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool asciiSame(std::string_view a, std::string_view b) {
  return upperFold(std::string(a)) == upperFold(std::string(b));
}

std::string sliceSource(const std::string &source, SourceRange r) {
  if (r.begin >= r.end || r.end > source.size()) return {};
  return source.substr(r.begin, r.end - r.begin);
}

bool validRange(const std::string &source, SourceRange r) {
  return r.begin < r.end && r.end <= source.size();
}

struct StatementRexEnv {
  LogicalPlan plan;
  RexArena arena;
  RexSimplifyContext ctx;
  std::vector<ColumnRef> inputs;
  std::vector<std::string> inputTexts;
  std::unordered_map<std::string, std::size_t> fallbackOrdinals;
  OptimizerDialectPolicy policy;

  StatementRexEnv(DialectProfile profile, const ModelProgram &prog, const ModelStatement &stmt,
                  const std::string &source)
      : policy(optimizerDialectPolicy(profile)) {
    plan.program = prog;
    ctx.dialect = profile;
    for (std::size_t t = 0; t < stmt.tables.size(); ++t) {
      const auto &tbl = stmt.tables[t];
      if (!tbl.definition) continue;
      const std::string qual = !tbl.alias.empty()
          ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : std::string{});
      for (const auto &col : tbl.definition->columns) {
        inputs.push_back({stmt.id, t, col.name});
        ctx.nonNullInputs.push_back(col.nonNullKnown);
        ctx.inputTypes.push_back(col.sqlType ? col.sqlType->family : TypeFamily::Unknown);
        const std::string disp = (stmt.tables.size() > 1 && !qual.empty())
            ? (qual + "." + col.name) : col.name;
        inputTexts.push_back(disp);
      }
    }
    // Harvest source spelling overrides from written Name expressions inside stmt.
    for (std::size_t i = 1; i < stmt.expressions.size(); ++i) {
      const auto &e = stmt.expressions[i];
      if (e.kind != ExprKind::Name || !validRange(source, e.origin)) continue;
      if (e.binding && e.binding->scope == stmt.id && e.binding->table < stmt.tables.size()) {
        const auto &tbl = stmt.tables[e.binding->table];
        if (tbl.definition && e.binding->column < tbl.definition->columns.size()) {
          const auto &colName = tbl.definition->columns[e.binding->column].name;
          for (std::size_t k = 0; k < inputs.size(); ++k) {
            if (inputs[k].table == e.binding->table && inputs[k].name == colName) {
              inputTexts[k] = sliceSource(source, e.origin);
              break;
            }
          }
        }
      }
    }
  }

  // Build RexId either via official lowerModelExpression or lossless syntactic fallback when schema is absent.
  RexId lowerWithFallback(const ModelStatement &stmt, ExprId id, const std::string &source,
                          std::size_t depth = 0) {
    if (!id || id >= stmt.expressions.size() || depth > 32) return 0;
    const RexId modelAttempt = arena.lowerModelExpression(plan, {stmt.id, id}, inputs);
    if (modelAttempt && !arena.containsModelRef(modelAttempt)) return modelAttempt;

    const auto &e = stmt.expressions[id];
    auto internFallbackCol = [&](const ModelExpression &ne) -> RexId {
      std::string text = validRange(source, ne.origin) ? sliceSource(source, ne.origin)
                                                       : (ne.name.empty() ? std::string{"col"} : ne.name.back());
      const auto key = upperFold(text);
      auto it = fallbackOrdinals.find(key);
      std::size_t ord = 0;
      if (it == fallbackOrdinals.end()) {
        ord = inputs.size();
        ColumnRef cr{stmt.id, 0, text};
        inputs.push_back(cr);
        inputTexts.push_back(text);
        ctx.nonNullInputs.push_back(false);
        ctx.inputTypes.push_back(plan.program.types.get(ne.sqlType).family);
        fallbackOrdinals.emplace(key, ord);
      } else {
        ord = it->second;
      }
      RexNode n;
      n.kind = RexKind::InputRef;
      n.inputOrdinal = ord;
      n.column = inputs[ord];
      n.sqlType = ne.sqlType;
      n.origin = ne.origin;
      return arena.add(std::move(n));
    };

    switch (e.kind) {
    case ExprKind::Name:
      return internFallbackCol(e);
    case ExprKind::Number: {
      RexNode n;
      try {
        std::size_t parsed = 0;
        const auto v = std::stoll(e.value, &parsed, 10);
        if (parsed == e.value.size()) {
          n.kind = RexKind::Int64;
          n.intValue = v;
        } else {
          n.kind = RexKind::Double;
          n.doubleValue = std::stod(e.value);
        }
      } catch (...) {
        return 0;
      }
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::String: {
      RexNode n;
      n.kind = RexKind::String;
      n.text = e.value;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Boolean: {
      RexNode n;
      n.kind = RexKind::Boolean;
      n.boolValue = upperFold(e.value) == "TRUE";
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Null: {
      RexNode n;
      n.kind = RexKind::Null;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Binary: {
      if (e.operands.size() != 2) return 0;
      const RexId lhs = lowerWithFallback(stmt, e.operands[0], source, depth + 1);
      const RexId rhs = lowerWithFallback(stmt, e.operands[1], source, depth + 1);
      if (!lhs || !rhs) return 0;
      const auto op = upperFold(e.value);
      RexNode n;
      if (op == "AND") { n.kind = RexKind::And; n.args = {lhs, rhs}; }
      else if (op == "OR") { n.kind = RexKind::Or; n.args = {lhs, rhs}; }
      else if (op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" ||
               op == ">" || op == ">=" || op == "+" || op == "-") {
        n.kind = RexKind::Binary;
        n.text = (op == "!=") ? "<>" : op;
        n.args = {lhs, rhs};
      } else {
        return 0;
      }
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Call: {
      if (e.name.empty() || e.operands.size() != 1) return 0;
      const auto fn = upperFold(e.name.back());
      if (fn != "YEAR" && fn != "ABS" && fn != "LOWER" && fn != "UPPER" && fn != "COALESCE")
        return 0;
      const RexId arg = lowerWithFallback(stmt, e.operands.front(), source, depth + 1);
      if (!arg) return 0;
      if (fn == "YEAR") {
        // Ensure DATE/TIMESTAMP type is marked on InputRef so RexSimplify::simplify can prove YEAR range rewrite.
        const auto &argNode = arena.get(arg);
        if (argNode.kind == RexKind::InputRef && argNode.inputOrdinal < ctx.inputTypes.size() &&
            ctx.inputTypes[argNode.inputOrdinal] == TypeFamily::Unknown) {
          ctx.inputTypes[argNode.inputOrdinal] = TypeFamily::Date;
        }
      }
      RexNode n;
      n.kind = RexKind::Call;
      n.text = fn;
      n.args = {arg};
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    default:
      return 0;
    }
  }

  std::string renderRex(RexId id) const {
    return arena.renderSql(
        id, policy,
        [&](std::size_t ord) -> std::string {
          return ord < inputTexts.size() ? inputTexts[ord] : ("col_" + std::to_string(ord));
        },
        [](ExpressionRef) -> std::string { return {}; });
  }
};

bool isComparisonOp(const std::string &op) {
  return op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
}

void collectExprsInTree(const ModelStatement &stmt, ExprId root, std::vector<ExprId> &out,
                        std::size_t depth = 0) {
  if (!root || root >= stmt.expressions.size() || depth > 64) return;
  out.push_back(root);
  for (const auto child : stmt.expressions[root].operands)
    collectExprsInTree(stmt, child, out, depth + 1);
}

void flattenOrTerms(const ModelStatement &stmt, ExprId id, std::vector<ExprId> &terms, std::size_t depth = 0) {
  if (!id || id >= stmt.expressions.size() || depth > 64) return;
  const auto &e = stmt.expressions[id];
  if (e.kind == ExprKind::Binary && upperFold(e.value) == "OR" && e.operands.size() == 2) {
    flattenOrTerms(stmt, e.operands[0], terms, depth + 1);
    flattenOrTerms(stmt, e.operands[1], terms, depth + 1);
    return;
  }
  terms.push_back(id);
}

bool isLiteralLike(ExprKind k) {
  return k == ExprKind::Number || k == ExprKind::String || k == ExprKind::Boolean;
}

bool containsNonPureScalarCallOrColumn(const ModelStatement &stmt, ExprId id, std::size_t depth = 0) {
  if (!id || id >= stmt.expressions.size() || depth > 32) return false;
  const auto &e = stmt.expressions[id];
  if (e.kind == ExprKind::Name) return true;
  for (const auto c : e.operands)
    if (containsNonPureScalarCallOrColumn(stmt, c, depth + 1)) return true;
  return false;
}

std::optional<SourceRange> findWhereKeywordAndExprRange(const Compilation &comp, SourceRange exprOrigin) {
  for (auto it = comp.tokens.rbegin(); it != comp.tokens.rend(); ++it) {
    if (it->range.end > exprOrigin.begin) continue;
    if (it->kind == TokenKind::Comment) continue;
    if (it->kind == TokenKind::Word && upperFold(it->value) == "WHERE")
      return SourceRange{it->range.begin, exprOrigin.end};
    break;
  }
  return std::nullopt;
}

std::optional<SourceRange> findCteNameToken(const Compilation &comp,
                                            const ModelStatement &stmt,
                                            const ModelStatement::CTE &cte) {
  std::size_t limitEnd = comp.source.text().size();
  if (cte.query >= 1 && cte.query <= comp.model.size()) {
    const auto &cq = comp.model.at(cte.query - 1);
    if (cq.origin.end > cq.origin.begin) limitEnd = std::min(limitEnd, cq.origin.begin);
  }
  for (std::size_t i = 0; i < comp.tokens.size(); ++i) {
    const auto &t = comp.tokens[i];
    if (t.range.end > limitEnd) break;
    if (t.range.begin < stmt.origin.begin || (t.kind != TokenKind::Word && t.kind != TokenKind::Identifier))
      continue;
    if (asciiSame(t.value, cte.name)) {
      for (std::size_t j = i + 1; j < comp.tokens.size(); ++j) {
        if (comp.tokens[j].kind == TokenKind::Comment) continue;
        if ((comp.tokens[j].kind == TokenKind::Symbol && comp.tokens[j].value == "(") ||
            (comp.tokens[j].kind == TokenKind::Word && upperFold(comp.tokens[j].value) == "AS"))
          return t.range;
        break;
      }
    }
  }
  return std::nullopt;
}

} // namespace

std::vector<compiler::Diagnostic> lintSql(compiler::Dialect dialect,
                                          const std::string &source,
                                          const compiler::Compilation &compilation,
                                          const compiler::CatalogSnapshot *catalog,
                                          const compiler::NameResolutionContext &names,
                                          const LintOptions &options) {
  std::vector<Diagnostic> out;
  if (!options.enabled || !compilation.syntaxValid || source.empty()) return out;

  const auto allow = [&](const std::string &ruleId) {
    return options.disabledRules.count(ruleId) == 0 && out.size() < options.maxDiagnostics;
  };

  std::set<std::string> dedup;
  auto emit = [&](Diagnostic d) {
    if (!allow(d.ruleId)) return;
    if (!validRange(source, d.range)) return;
    const std::string sig = d.ruleId + "|" + std::to_string(d.range.begin) + ":" + std::to_string(d.range.end);
    if (dedup.insert(sig).second) out.push_back(std::move(d));
  };

  // Precompute SELECT * expansions once if needed for lint.select_star.
  std::vector<QuickFix> starFixes;
  if (allow("lint.select_star")) {
    for (auto &qf : computeSqlQuickFixes(dialect, source, compilation, catalog, names)) {
      if (qf.id == "fix.expand_star") starFixes.push_back(std::move(qf));
    }
  }

  for (const auto &stmt : compilation.model.queries) {
    if (out.size() >= options.maxDiagnostics) break;

    // 1. lint.dml_without_where
    if ((stmt.kind == StatementKind::Update || stmt.kind == StatementKind::Delete) && stmt.where == 0) {
      SourceRange r = stmt.origin;
      if (!validRange(source, r)) r = {0, std::min<std::size_t>(source.size(), 6)};
      Diagnostic d{DiagnosticCode::InvalidQueryShape, r,
                   "UPDATE/DELETE statement has no WHERE clause; all rows may be modified",
                   {}, {}, DiagnosticSeverity::Warning, "lint.dml_without_where"};
      emit(std::move(d));
    }

    // 2. lint.select_star
    if (stmt.kind == StatementKind::Select) {
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &e = stmt.expressions[proj.expression];
        if (e.kind == ExprKind::Star && validRange(source, e.origin)) {
          Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                       "Avoid SELECT * in persistent queries; enumerate explicit columns",
                       {}, {}, DiagnosticSeverity::Hint, "lint.select_star"};
          for (const auto &sf : starFixes) {
            if (!sf.edits.empty() && sf.edits.front().range.begin == e.origin.begin &&
                sf.edits.front().range.end == e.origin.end) {
              d.quickFixes.push_back(sf);
            }
          }
          emit(std::move(d));
        }
      }
    }

    // Prepare StatementRexEnv for RexSimplify-backed predicate checks (#3, #4, #5)
    StatementRexEnv env(compilation.model.sourceProfile(stmt), compilation.model, stmt, source);
    env.ctx.unknownAsFalse = true;

    // 5. lint.constant_filter on WHERE
    if (stmt.where && stmt.where < stmt.expressions.size() && allow("lint.constant_filter")) {
      const auto &wExpr = stmt.expressions[stmt.where];
      if (validRange(source, wExpr.origin)) {
        if (const RexId wRex = env.lowerWithFallback(stmt, stmt.where, source)) {
          const RexId simp = env.arena.simplify(wRex, env.ctx);
          const auto &sn = env.arena.get(simp);
          if (sn.kind == RexKind::Boolean) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, wExpr.origin,
                         sn.boolValue
                             ? "WHERE predicate always evaluates to TRUE"
                             : "WHERE predicate always evaluates to FALSE (contradictory conditions)",
                         {}, {}, DiagnosticSeverity::Warning, "lint.constant_filter"};
            if (sn.boolValue) {
              if (const auto fullWhere = findWhereKeywordAndExprRange(compilation, wExpr.origin)) {
                // Include leading space if present so deleting leaves clean whitespace.
                SourceRange delRange = *fullWhere;
                if (delRange.begin > 0 && source[delRange.begin - 1] == ' ') --delRange.begin;
                d.quickFixes.push_back({"fix.remove_constant_where", "Remove redundant always-true WHERE clause",
                                        true, {{delRange, ""}}});
              }
            }
            emit(std::move(d));
          }
        }
      }
    }

    // Gather predicates in WHERE, HAVING, and JOIN ON for expression rules (#3, #4, #6, #8).
    std::vector<ExprId> roots;
    if (stmt.where) roots.push_back(stmt.where);
    if (stmt.having) roots.push_back(stmt.having);
    for (const auto &rel : stmt.relations)
      if (rel.condition) roots.push_back(rel.condition);

    for (const ExprId root : roots) {
      std::vector<ExprId> nodes;
      collectExprsInTree(stmt, root, nodes);
      std::unordered_set<ExprId> childOrNodes;
      for (const ExprId nid : nodes) {
        if (nid >= stmt.expressions.size()) continue;
        const auto &ne = stmt.expressions[nid];
        if (ne.kind == ExprKind::Binary && upperFold(ne.value) == "OR" && ne.operands.size() == 2) {
          childOrNodes.insert(ne.operands[0]);
          childOrNodes.insert(ne.operands[1]);
        }
      }
      for (const ExprId eid : nodes) {
        if (eid >= stmt.expressions.size()) continue;
        const auto &e = stmt.expressions[eid];
        if (!validRange(source, e.origin)) continue;

        // 4. lint.or_chain_to_in (3+ equalities chained with OR on same column, simplified via RexArena)
        if (e.kind == ExprKind::Binary && upperFold(e.value) == "OR" &&
            childOrNodes.count(eid) == 0) {
          std::vector<ExprId> orTerms;
          flattenOrTerms(stmt, eid, orTerms);
          if (orTerms.size() >= 3 && allow("lint.or_chain_to_in")) {
            // Check homogeneous `col = lit` on same column and verify via RexArena::simplify -> InList.
            std::string firstCol;
            bool sameCol = true;
            for (const ExprId tid : orTerms) {
              const auto &t = stmt.expressions[tid];
              if (t.kind != ExprKind::Binary || t.value != "=" || t.operands.size() != 2) {
                sameCol = false;
                break;
              }
              const auto &tl = stmt.expressions[t.operands[0]];
              const auto &tr = stmt.expressions[t.operands[1]];
              if (tl.kind != ExprKind::Name || !isLiteralLike(tr.kind)) {
                sameCol = false;
                break;
              }
              const std::string c = upperFold(sliceSource(source, tl.origin));
              if (firstCol.empty()) firstCol = c;
              else if (firstCol != c) { sameCol = false; break; }
            }
            if (sameCol) {
              if (const RexId orRex = env.lowerWithFallback(stmt, eid, source)) {
                const RexId simp = env.arena.simplify(orRex, env.ctx);
                if (env.arena.get(simp).kind == RexKind::InList) {
                  std::string rendered = env.renderRex(simp);
                  if (!rendered.empty()) {
                    Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                                 "Repeated OR equalities can be simplified to an IN list",
                                 {}, {}, DiagnosticSeverity::Info, "lint.or_chain_to_in"};
                    d.quickFixes.push_back({"fix.or_to_in", "Rewrite OR chain as '" + rendered + "'",
                                            true, {{e.origin, rendered}}});
                    emit(std::move(d));
                  }
                }
              }
            }
          }
        }

        // 3. lint.non_sargable_predicate (arithmetic on column OR YEAR(col) = YYYY, simplified via RexArena)
        if (e.kind == ExprKind::Binary && isComparisonOp(e.value) && e.operands.size() == 2 &&
            allow("lint.non_sargable_predicate")) {
          const auto &lhs = stmt.expressions[e.operands[0]];
          const auto &rhs = stmt.expressions[e.operands[1]];
          const bool arithWrap = lhs.kind == ExprKind::Binary &&
              (lhs.value == "+" || lhs.value == "-") && lhs.operands.size() == 2 &&
              containsNonPureScalarCallOrColumn(stmt, e.operands[0]) && rhs.kind == ExprKind::Number;
          const bool fnWrap = lhs.kind == ExprKind::Call && !lhs.name.empty() &&
              containsNonPureScalarCallOrColumn(stmt, e.operands[0]) && isLiteralLike(rhs.kind);
          if (arithWrap || fnWrap) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                         "Predicate wraps column in an expression and may prevent index usage",
                         {}, {}, DiagnosticSeverity::Warning, "lint.non_sargable_predicate"};
            // For arithmetic or YEAR(dt) = YYYY, use RexArena::simplify under dialect policy for rewrite.
            if (const RexId predRex = env.lowerWithFallback(stmt, eid, source)) {
              const auto &pn = env.arena.get(predRex);
              if (pn.kind == RexKind::Binary && pn.args.size() == 2 && arithWrap) {
                // Ensure integer type hint if unbound so simplify rewrites col + k = c -> col = c - k cleanly.
                const auto &ln = env.arena.get(pn.args[0]);
                if (ln.kind == RexKind::Binary && ln.args.size() == 2) {
                  for (const RexId a : ln.args) {
                    const auto &an = env.arena.get(a);
                    if (an.kind == RexKind::InputRef && an.inputOrdinal < env.ctx.inputTypes.size() &&
                        env.ctx.inputTypes[an.inputOrdinal] == TypeFamily::Unknown) {
                      env.ctx.inputTypes[an.inputOrdinal] = TypeFamily::Integer;
                    }
                  }
                }
              }
              const RexId simp = env.arena.simplify(predRex, env.ctx);
              if (!env.arena.structurallyEqual(predRex, simp)) {
                const auto &sn = env.arena.get(simp);
                if (sn.kind == RexKind::Binary || sn.kind == RexKind::And) {
                  std::string rewritten = env.renderRex(simp);
                  if (!rewritten.empty()) {
                    d.quickFixes.push_back({"fix.sargable_predicate", "Rewrite as '" + rewritten + "'",
                                            true, {{e.origin, rewritten}}});
                  }
                }
              }
            }
            emit(std::move(d));
          }
        }

        // 6. lint.null_comparison (`expr = NULL` / `expr != NULL` / `expr <> NULL`)
        if (e.kind == ExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=") &&
            e.operands.size() == 2 && allow("lint.null_comparison")) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          const bool rNull = r.kind == ExprKind::Null;
          const bool lNull = l.kind == ExprKind::Null;
          if (rNull || lNull) {
            const auto &targetExpr = rNull ? l : r;
            const bool isEq = e.value == "=";
            const std::string targetSql = sliceSource(source, targetExpr.origin);
            const std::string replacement = targetSql.empty()
                ? std::string{} : (targetSql + (isEq ? " IS NULL" : " IS NOT NULL"));
            Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                         isEq ? "Comparison with NULL using '=' always evaluates to UNKNOWN; use IS NULL"
                              : "Comparison with NULL using '<>'/'!=' always evaluates to UNKNOWN; use IS NOT NULL",
                         {}, {}, DiagnosticSeverity::Warning, "lint.null_comparison"};
            if (!replacement.empty()) {
              d.quickFixes.push_back({"fix.null_comparison", "Replace with '" + replacement + "'",
                                      true, {{e.origin, replacement}}});
            }
            emit(std::move(d));
          }
        }

        // 8. lint.leading_wildcard_like (`LIKE '%...'` / `ILIKE '%...'`)
        if ((e.kind == ExprKind::Binary &&
             (upperFold(e.value) == "LIKE" || upperFold(e.value) == "ILIKE") &&
             e.operands.size() == 2) ||
            (e.kind == ExprKind::LikeEscape && e.operands.size() >= 2)) {
          const auto &pat = stmt.expressions[e.operands[1]];
          if (pat.kind == ExprKind::String && !pat.value.empty() && pat.value.front() == '%' &&
              validRange(source, pat.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "Leading wildcard '%' in LIKE pattern prevents B-tree index prefix lookup",
                  {}, {}, DiagnosticSeverity::Info, "lint.leading_wildcard_like"});
          }
        }
      }
    }

    // 7. lint.cross_join_implicit
    for (const auto &rel : stmt.relations) {
      if (rel.left == 0 || rel.right == 0) continue; // Leaf scan
      const bool implicitComma = rel.comma;
      const bool missingJoinCond = rel.join != JoinKind::Cross && !rel.natural &&
                                   rel.usingColumns.empty() && rel.condition == 0;
      if (!implicitComma && !missingJoinCond) continue;
      std::size_t tblIdx = rel.table;
      if (rel.right >= 1 && rel.right <= stmt.relations.size()) {
        const auto &rightRel = stmt.relations[rel.right - 1];
        if (!rightRel.left) tblIdx = rightRel.table;
      }
      SourceRange r = stmt.origin;
      if (tblIdx < stmt.tables.size() && validRange(source, stmt.tables[tblIdx].sourceNameOrigin))
        r = stmt.tables[tblIdx].sourceNameOrigin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            implicitComma
                ? "Implicit comma join produces a Cartesian product; prefer explicit JOIN ... ON"
                : "JOIN clause is missing ON or USING condition",
            {}, {}, DiagnosticSeverity::Warning, "lint.cross_join_implicit"});
    }

    // 9. lint.unused_cte
    if (!stmt.ctes.empty() && allow("lint.unused_cte")) {
      std::set<std::string> referenced;
      for (const auto &other : compilation.model.queries) {
        for (const auto &t : other.tables) {
          if (t.query > 0 && !t.name.empty())
            referenced.insert(upperFold(t.name.back()));
          else if (t.name.size() == 1)
            referenced.insert(upperFold(t.name.front()));
        }
      }
      for (const auto &cte : stmt.ctes) {
        if (referenced.count(upperFold(cte.name))) continue;
        if (const auto r = findCteNameToken(compilation, stmt, cte)) {
          emit({DiagnosticCode::InvalidQueryShape, *r,
                "CTE '" + cte.name + "' is defined but never referenced",
                {}, {}, DiagnosticSeverity::Hint, "lint.unused_cte"});
        }
      }
    }

    // 10. lint.order_by_ordinal
    if (!stmt.orderBy.empty() && allow("lint.order_by_ordinal")) {
      for (const auto &item : stmt.orderBy) {
        if (!item.expression || item.expression >= stmt.expressions.size()) continue;
        const auto &oe = stmt.expressions[item.expression];
        if (oe.kind != ExprKind::Number || !validRange(source, oe.origin)) continue;
        bool allDigits = !oe.value.empty() && std::all_of(oe.value.begin(), oe.value.end(),
                                                          [](unsigned char c) { return std::isdigit(c); });
        if (!allDigits) continue;
        const std::size_t ord = static_cast<std::size_t>(std::strtoull(oe.value.c_str(), nullptr, 10));
        Diagnostic d{DiagnosticCode::InvalidQueryShape, oe.origin,
                     "ORDER BY ordinal position (" + oe.value + ") is fragile; prefer an explicit column or alias",
                     {}, {}, DiagnosticSeverity::Hint, "lint.order_by_ordinal"};
        if (ord >= 1 && ord <= stmt.projections.size()) {
          const auto &proj = stmt.projections[ord - 1];
          std::string rep;
          if (!proj.alias.empty() && !proj.implicitAlias) {
            rep = proj.alias;
          } else if (proj.expression && proj.expression < stmt.expressions.size()) {
            const auto &pe = stmt.expressions[proj.expression];
            if (pe.kind != ExprKind::Star && validRange(source, pe.origin))
              rep = sliceSource(source, pe.origin);
          }
          if (!rep.empty()) {
            d.quickFixes.push_back({"fix.order_by_ordinal", "Replace ordinal with '" + rep + "'",
                                    true, {{oe.origin, rep}}});
          }
        }
        emit(std::move(d));
      }
    }
  }

  return out;
}

std::optional<std::string> formatColumnLineage(const compiler::ModelStatement &stmt,
                                               std::size_t projectionIndex,
                                               const compiler::ModelProgram &program) {
  if (projectionIndex >= stmt.projections.size()) return std::nullopt;
  const auto plan = buildLogicalPlan(program);
  if (!plan.root || plan.nodes.empty()) return std::nullopt;

  RelId targetRel = plan.root;
  for (std::size_t i = plan.nodes.size(); i > 1;) {
    --i;
    if (plan.nodes[i].query == stmt.id && plan.nodes[i].kind != RelKind::Scan) {
      targetRel = static_cast<RelId>(i);
      break;
    }
  }

  RelMetadataQuery mq(plan);
  const auto *lineage = mq.columnOrigins(targetRel, projectionIndex);
  if (!lineage || lineage->origins.empty()) return std::nullopt;

  std::string out = "source: ";
  for (std::size_t i = 0; i < lineage->origins.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &o = lineage->origins[i];
    if (!o.schema.empty()) out += o.schema + ".";
    if (!o.table.empty()) out += o.table + ".";
    out += o.column;
    if (o.derived) out += " (derived)";
  }
  return out;
}

} // namespace quesail::sql::optimizer
