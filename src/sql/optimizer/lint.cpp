#include "lint_internal.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
using namespace lint_detail;
using namespace compiler;


std::vector<compiler::Diagnostic> lintSql(compiler::Dialect dialect,
                                          const std::string &source,
                                          const compiler::Compilation &compilation,
                                          const compiler::CatalogSnapshot *catalog,
                                          const compiler::NameResolutionContext &names,
                                          const LintOptions &options) {
  std::vector<Diagnostic> out;
  if (!options.enabled || source.empty()) return out;
  if (!compilation.syntaxValid) { std::vector<Diagnostic> traps; collectSemanticTrapDiagnostics(dialect, source, compilation, traps); collectExtendedDdlTokenDiagnostics(dialect, source, compilation, traps); for (auto &t : traps) if (options.disabledRules.count(t.ruleId) == 0 && out.size() < options.maxDiagnostics) out.push_back(std::move(t)); return out; }
  const auto &registry = LintRuleRegistry::instance();
  std::unordered_map<std::string, LintSeverity> normalizedSeverities;
  for (const auto &[k, sev] : options.ruleSeverities) {
    if (const auto ruleDesc = registry.findRule(k)) {
      normalizedSeverities[lowerFold(ruleDesc->id)] = sev;
    } else {
      normalizedSeverities[lowerFold(k)] = sev;
    }
  }
  std::unordered_set<std::string> normalizedDisabled;
  for (const auto &k : options.disabledRules) {
    if (const auto ruleDesc = registry.findRule(k)) {
      normalizedDisabled.insert(lowerFold(ruleDesc->id));
    } else {
      normalizedDisabled.insert(lowerFold(k));
    }
  }

  const auto lineStarts = buildLineStarts(source);
  const auto suppressionInfo = options.respectInlineSuppressions
      ? buildSuppressionInfo(compilation, source, lineStarts)
      : SuppressionInfo{};

  const auto allow = [&](const std::string &ruleId) {
    if (out.size() >= options.maxDiagnostics) return false;
    const std::string lowId = lowerFold(ruleId);
    if (normalizedDisabled.count(lowId) != 0) return false;
    const auto sevIt = normalizedSeverities.find(lowId);
    if (sevIt != normalizedSeverities.end() && sevIt->second == LintSeverity::Off) return false;
    return true;
  };

  std::set<std::string> dedup;
  auto emit = [&](Diagnostic d) {
    if (!allow(d.ruleId)) return;
    if (!validRange(source, d.range)) return;
    const std::string lowId = lowerFold(d.ruleId);
    const auto ruleDesc = registry.findRule(d.ruleId);
    const std::string lowCode = ruleDesc ? lowerFold(ruleDesc->code) : std::string{};

    if (const auto sevIt = normalizedSeverities.find(lowId); sevIt != normalizedSeverities.end()) {
      d.severity = toDiagnosticSeverity(sevIt->second);
    }

    if (options.respectInlineSuppressions) {
      const std::size_t line = lineOfOffset(lineStarts, d.range.begin);
      if (const auto it = suppressionInfo.lines.find(line); it != suppressionInfo.lines.end()) {
        if (it->second.count("*") || it->second.count(lowId) ||
            (!lowCode.empty() && it->second.count(lowCode))) {
          return;
        }
      }
      for (const auto &blk : suppressionInfo.blocks) {
        if (d.range.begin >= blk.begin && d.range.begin < blk.end) {
          if (blk.rules.count("*") || blk.rules.count(lowId) ||
              (!lowCode.empty() && blk.rules.count(lowCode))) {
            return;
          }
        }
      }
    }

    // Attach inline line suppression Quick Fix (appended after domain fixes).
    const std::size_t line = lineOfOffset(lineStarts, d.range.begin);
    std::size_t lineEnd = (line + 1 < lineStarts.size()) ? (lineStarts[line + 1] - 1) : source.size();
    while (lineEnd > lineStarts[line] && source[lineEnd - 1] == '\r') --lineEnd;
    d.quickFixes.push_back(QuickFix{
        "fix.suppress_lint_line",
        "Suppress " + d.ruleId + " on this line",
        false,
        {TextEdit{SourceRange{lineEnd, lineEnd}, " -- quesail-disable-line " + d.ruleId}}});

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
      SourceRange r = firstTokenRange(compilation.tokens, stmt.origin);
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
        if (e.kind == ModelExprKind::Star && validRange(source, e.origin)) {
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

    // 5. lint.constant_filter on WHERE (backed by shared Rex conjunct algebra)
    if (stmt.where && stmt.where < stmt.expressions.size() && allow("lint.constant_filter")) {
      const auto &wExpr = stmt.expressions[stmt.where];
      if (validRange(source, wExpr.origin)) {
        if (const RexId wRex = env.lowerWithFallback(stmt, stmt.where, source)) {
          std::vector<RexId> wTerms; env.arena.collectConjuncts(wRex, wTerms);
          const auto eqRes = deriveEquivalentPredicates(env.arena, wTerms, env.ctx);
          for (const RexId dp : eqRes.derivedPredicates) wTerms.push_back(dp);
          auto alg = simplifyConjunctsAlgebra(env.arena, wTerms, env.ctx);
          if (eqRes.contradiction) alg.contradiction = true;
          if (alg.contradiction || alg.tautology) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, wExpr.origin,
                         alg.tautology ? "WHERE predicate always evaluates to TRUE"
                                       : "WHERE predicate always evaluates to FALSE (contradictory conditions)",
                         {}, {}, DiagnosticSeverity::Warning, "lint.constant_filter"};
            if (alg.tautology) {
              if (const auto fullWhere = findWhereKeywordAndExprRange(compilation, wExpr.origin)) {
                SourceRange delRange = *fullWhere;
                if (delRange.begin > 0 && source[delRange.begin - 1] == ' ') --delRange.begin;
                d.quickFixes.push_back({"fix.remove_constant_where", "Remove redundant always-true WHERE clause",
                                        true, {{delRange, ""}}});
              }
            }
            emit(std::move(d));
          } else if (alg.removedRedundantCount > 0 || alg.narrowedInListCount > 0) {
            std::string rewritten;
            for (std::size_t k = 0; k < alg.conjuncts.size(); ++k) {
              if (k) rewritten += " AND ";
              rewritten += env.renderRex(alg.conjuncts[k]);
            }
            Diagnostic d{DiagnosticCode::InvalidQueryShape, wExpr.origin,
                         "WHERE predicate contains redundant or narrowable conditions",
                         {}, {}, DiagnosticSeverity::Info, "lint.constant_filter"};
            if (!rewritten.empty()) d.quickFixes.push_back({"fix.simplify_redundant_where", "Simplify to '" + rewritten + "'", true, {{wExpr.origin, rewritten}}});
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
        if (ne.kind == ModelExprKind::Binary && upperFold(ne.value) == "OR" && ne.operands.size() == 2) {
          childOrNodes.insert(ne.operands[0]);
          childOrNodes.insert(ne.operands[1]);
        }
      }
      for (const ExprId eid : nodes) {
        if (eid >= stmt.expressions.size()) continue;
        const auto &e = stmt.expressions[eid];
        if (!validRange(source, e.origin)) continue;

        // 4. lint.or_chain_to_in (3+ equalities chained with OR on same column, simplified via RexArena)
        if (e.kind == ModelExprKind::Binary && upperFold(e.value) == "OR" &&
            childOrNodes.count(eid) == 0) {
          std::vector<ExprId> orTerms;
          flattenOrTerms(stmt, eid, orTerms);
          if (orTerms.size() >= 3 && allow("lint.or_chain_to_in")) {
            // Check homogeneous `col = lit` on same column and verify via RexArena::simplify -> InList.
            std::string firstCol;
            bool sameCol = true;
            for (const ExprId tid : orTerms) {
              const auto &t = stmt.expressions[tid];
              if (t.kind != ModelExprKind::Binary || t.value != "=" || t.operands.size() != 2) {
                sameCol = false;
                break;
              }
              const auto &tl = stmt.expressions[t.operands[0]];
              const auto &tr = stmt.expressions[t.operands[1]];
              if (tl.kind != ModelExprKind::Name || !isLiteralLike(tr.kind)) {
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
        if (e.kind == ModelExprKind::Binary && isComparisonOp(e.value) && e.operands.size() == 2 &&
            allow("lint.non_sargable_predicate")) {
          const auto &lhs = stmt.expressions[e.operands[0]];
          const auto &rhs = stmt.expressions[e.operands[1]];
          const bool arithWrap = lhs.kind == ModelExprKind::Binary &&
              (lhs.value == "+" || lhs.value == "-") && lhs.operands.size() == 2 &&
              containsNonPureScalarCallOrColumn(stmt, e.operands[0]) && rhs.kind == ModelExprKind::Number;
          const bool fnWrap = lhs.kind == ModelExprKind::Call && !lhs.name.empty() &&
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
        if (e.kind == ModelExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=") &&
            e.operands.size() == 2 && allow("lint.null_comparison")) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          const bool rNull = r.kind == ModelExprKind::Null;
          const bool lNull = l.kind == ModelExprKind::Null;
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
        if ((e.kind == ModelExprKind::Binary &&
             (upperFold(e.value) == "LIKE" || upperFold(e.value) == "ILIKE") &&
             e.operands.size() == 2) ||
            (e.kind == ModelExprKind::LikeEscape && e.operands.size() >= 2)) {
          const auto &pat = stmt.expressions[e.operands[1]];
          if (pat.kind == ModelExprKind::String && !pat.value.empty() && pat.value.front() == '%' &&
              validRange(source, pat.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "Leading wildcard '%' in LIKE pattern prevents B-tree index prefix lookup",
                  {}, {}, DiagnosticSeverity::Info, "lint.leading_wildcard_like"});
          }
        }

        // 11. lint.implicit_type_conversion (`str_col = 123` or `int_col = '123'` or `date_col = 20260101`)
        if (e.kind == ModelExprKind::Binary && isComparisonOp(e.value) && e.operands.size() == 2 &&
            allow("lint.implicit_type_conversion")) {
          const ExprId lId = e.operands[0];
          const ExprId rId = e.operands[1];
          const auto &l = stmt.expressions[lId];
          const auto &r = stmt.expressions[rId];
          const auto checkConv = [&](ExprId colId, const ModelExpression &litExpr) {
            if (colId >= stmt.expressions.size() || stmt.expressions[colId].kind != ModelExprKind::Name) return;
            if (!validRange(source, litExpr.origin)) return;
            const TypeFamily fam = resolveExprTypeFamily(stmt, compilation.model, colId);
            const bool isStringFam =
                fam == TypeFamily::String || fam == TypeFamily::Character || fam == TypeFamily::VarCharacter;
            const bool isNumericFam =
                fam == TypeFamily::Integer || fam == TypeFamily::Numeric ||
                fam == TypeFamily::Decimal || fam == TypeFamily::Floating;
            const bool isTemporalFam =
                fam == TypeFamily::Date || fam == TypeFamily::Timestamp;
            if (isStringFam && litExpr.kind == ModelExprKind::Number) {
              const std::string rawLit = sliceSource(source, litExpr.origin);
              Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                           "Comparing string column with numeric literal causes implicit conversion and may prevent index usage",
                           {}, {}, DiagnosticSeverity::Warning, "lint.implicit_type_conversion"};
              if (!rawLit.empty()) {
                d.quickFixes.push_back({"fix.quote_literal",
                                        "Quote literal as '" + rawLit + "'",
                                        true, {{litExpr.origin, "'" + rawLit + "'"}}});
              }
              emit(std::move(d));
            } else if (isNumericFam && litExpr.kind == ModelExprKind::String) {
              Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                           "Comparing numeric column with string literal causes implicit conversion and may prevent index usage",
                           {}, {}, DiagnosticSeverity::Warning, "lint.implicit_type_conversion"};
              if (isCleanNumericLiteral(litExpr.value)) {
                d.quickFixes.push_back({"fix.unquote_numeric_literal",
                                        "Use unquoted numeric literal " + litExpr.value,
                                        true, {{litExpr.origin, litExpr.value}}});
              }
              emit(std::move(d));
            } else if (isTemporalFam && litExpr.kind == ModelExprKind::Number) {
              emit({DiagnosticCode::InvalidQueryShape, e.origin,
                    "Comparing date/timestamp column with numeric literal causes implicit conversion",
                    {}, {}, DiagnosticSeverity::Warning, "lint.implicit_type_conversion"});
            }
          };
          checkConv(lId, r);
          checkConv(rId, l);
        }
      }
    }

    // 12. lint.index_prefix_mismatch (composite index constrained on non-leading column without leading key in WHERE)
    if (stmt.where && allow("lint.index_prefix_mismatch")) {
      std::vector<ExprId> whereNodes;
      collectExprsInTree(stmt, stmt.where, whereNodes);
      struct ConstrainedCol {
        std::string nameUpper;
        std::string nameOrig;
        SourceRange origin;
      };
      std::unordered_map<std::size_t, std::vector<ConstrainedCol>> constrainedByTable;
      for (const ExprId wid : whereNodes) {
        if (wid >= stmt.expressions.size()) continue;
        const auto &we = stmt.expressions[wid];
        if (!validRange(source, we.origin)) continue;
        ExprId colExprId = 0;
        if (we.kind == ModelExprKind::Binary && isComparisonOp(we.value) && we.operands.size() == 2) {
          if (stmt.expressions[we.operands[0]].kind == ModelExprKind::Name) colExprId = we.operands[0];
          else if (stmt.expressions[we.operands[1]].kind == ModelExprKind::Name) colExprId = we.operands[1];
        } else if ((we.kind == ModelExprKind::In || we.kind == ModelExprKind::Between) && !we.operands.empty()) {
          if (stmt.expressions[we.operands[0]].kind == ModelExprKind::Name) colExprId = we.operands[0];
        }
        if (!colExprId) continue;
        const auto &ce = stmt.expressions[colExprId];
        if (!ce.binding || ce.binding->scope != stmt.id || ce.binding->table >= stmt.tables.size()) continue;
        const auto &tbl = stmt.tables[ce.binding->table];
        if (!tbl.definition || ce.binding->column >= tbl.definition->columns.size()) continue;
        const std::string &cName = tbl.definition->columns[ce.binding->column].name;
        constrainedByTable[ce.binding->table].push_back({upperFold(cName), cName, we.origin});
      }
      for (const auto &[tIdx, cols] : constrainedByTable) {
        const auto &tbl = stmt.tables[tIdx];
        if (!tbl.definition || tbl.definition->indexPrefixes.empty()) continue;
        std::unordered_set<std::string> constrainedSet;
        for (const auto &c : cols) constrainedSet.insert(c.nameUpper);
        std::unordered_set<std::string> warnedCols;
        for (const auto &c : cols) {
          if (!warnedCols.insert(c.nameUpper).second) continue;
          bool hasLeadingIndex = false;
          for (const auto &idx : tbl.definition->indexPrefixes) {
            if (!idx.empty() && asciiSame(idx.front(), c.nameUpper)) {
              hasLeadingIndex = true;
              break;
            }
          }
          if (hasLeadingIndex) continue;
          for (const auto &idx : tbl.definition->indexPrefixes) {
            if (idx.size() < 2) continue;
            if (constrainedSet.count(upperFold(idx.front()))) continue;
            std::size_t foundPos = idx.size();
            for (std::size_t k = 1; k < idx.size(); ++k) {
              if (asciiSame(idx[k], c.nameUpper)) {
                foundPos = k;
                break;
              }
            }
            if (foundPos < idx.size()) {
              std::string idxDesc;
              for (std::size_t k = 0; k < idx.size(); ++k) {
                if (k > 0) idxDesc += ", ";
                idxDesc += idx[k];
              }
              emit({DiagnosticCode::InvalidQueryShape, c.origin,
                    "Column '" + c.nameOrig + "' is at position " + std::to_string(foundPos + 1) +
                        " of composite index (" + idxDesc + "); missing leading column '" +
                        idx.front() + "' may prevent index seek",
                    {}, {}, DiagnosticSeverity::Info, "lint.index_prefix_mismatch"});
              break;
            }
          }
        }
      }
    }

    // 13. lint.deep_offset_pagination (`OFFSET >= 1000`)
    if (stmt.offset && stmt.offset < stmt.expressions.size() && allow("lint.deep_offset_pagination")) {
      const auto &oe = stmt.expressions[stmt.offset];
      if (oe.kind == ModelExprKind::Number && validRange(source, oe.origin)) {
        const bool allDigits = !oe.value.empty() && std::all_of(oe.value.begin(), oe.value.end(),
            [](unsigned char ch) { return std::isdigit(ch); });
        if (allDigits) {
          const auto offVal = std::strtoull(oe.value.c_str(), nullptr, 10);
          if (offVal >= 1000ULL) {
            emit({DiagnosticCode::InvalidQueryShape, oe.origin,
                  "Large OFFSET (" + oe.value + ") scans and discards skipped rows; consider keyset/cursor pagination",
                  {}, {}, DiagnosticSeverity::Info, "lint.deep_offset_pagination"});
          }
        }
      }
    }

    // 14. lint.group_by_non_aggregated (SELECT projection column / wildcard omitted from GROUP BY)
    if (stmt.kind == StatementKind::Select && !stmt.groupBy.empty() &&
        !stmt.groupByAll && stmt.groupingSets.empty() &&
        allow("lint.group_by_non_aggregated")) {
      struct BindingKey {
        std::size_t table = 0;
        std::size_t col = 0;
        bool operator==(const BindingKey &o) const { return table == o.table && col == o.col; }
      };
      std::vector<BindingKey> groupedBindings;
      std::unordered_set<std::string> groupedQualifiedNames;
      std::unordered_set<std::string> groupedUnqualifiedNames;
      std::unordered_set<std::string> groupedRawTexts;
      bool hasPositionalGroupBy = false;
      for (const ExprId gid : stmt.groupBy) {
        if (!gid || gid >= stmt.expressions.size()) continue;
        const auto &ge = stmt.expressions[gid];
        if (ge.kind == ModelExprKind::Number && !ge.outputColumn) {
          hasPositionalGroupBy = true;
        }
        if (validRange(source, ge.origin)) {
          const std::string foldedRaw = upperFold(sliceSource(source, ge.origin));
          groupedRawTexts.insert(foldedRaw);
          if (foldedRaw.find('.') != std::string::npos)
            groupedQualifiedNames.insert(foldedRaw);
        }
        if (ge.kind == ModelExprKind::Name) {
          if (ge.binding && ge.binding->scope == stmt.id)
            groupedBindings.push_back({ge.binding->table, ge.binding->column});
          if (ge.name.size() >= 2) {
            groupedQualifiedNames.insert(upperFold(ge.name[ge.name.size() - 2]) + "." +
                                         upperFold(ge.name.back()));
          } else if (ge.name.size() == 1) {
            groupedUnqualifiedNames.insert(upperFold(ge.name.back()));
          }
        }
      }

      const auto tableQualifierUpper = [&](const ModelTable &tbl) -> std::string {
        if (!tbl.alias.empty()) return upperFold(tbl.alias);
        if (!tbl.name.empty()) return upperFold(tbl.name.back());
        return {};
      };
      const auto tableDisplayQualifier = [&](const ModelTable &tbl) -> std::string {
        if (!tbl.alias.empty()) return tbl.alias;
        if (!tbl.name.empty()) return tbl.name.back();
        return {};
      };
      const auto isTableColGrouped = [&](std::size_t tIdx, std::size_t colIdx,
                                         const std::string &colName) -> bool {
        for (const auto &gb : groupedBindings) {
          if (gb.table == tIdx && gb.col == colIdx)
            return true;
        }
        const auto &tbl = stmt.tables[tIdx];
        const std::string colUp = upperFold(colName);
        const std::string qualUp = tableQualifierUpper(tbl);
        if (!qualUp.empty() && groupedQualifiedNames.count(qualUp + "." + colUp) > 0)
          return true;
        if (stmt.tables.size() == 1 && groupedUnqualifiedNames.count(colUp) > 0)
          return true;
        return false;
      };

      // Tables whose complete primary key is grouped functionally determine all their columns.
      std::unordered_set<std::size_t> pkCoveredTables;
      for (std::size_t tIdx = 0; tIdx < stmt.tables.size(); ++tIdx) {
        const auto &tbl = stmt.tables[tIdx];
        if (!tbl.definition || !tbl.definition->primaryKeyKnown || tbl.definition->primaryKey.empty()) continue;
        bool allPk = true;
        for (const auto &pkCol : tbl.definition->primaryKey) {
          bool matched = false;
          for (std::size_t cIdx = 0; cIdx < tbl.definition->columns.size(); ++cIdx) {
            if (asciiSame(tbl.definition->columns[cIdx].name, pkCol) &&
                isTableColGrouped(tIdx, cIdx, pkCol)) {
              matched = true;
              break;
            }
          }
          if (!matched) { allPk = false; break; }
        }
        if (allPk) pkCoveredTables.insert(tIdx);
      }

      const ExprId lastGroupId = stmt.groupBy.back();
      const bool canAppendGroupBy = lastGroupId && lastGroupId < stmt.expressions.size() &&
                                    validRange(source, stmt.expressions[lastGroupId].origin);
      const std::size_t insertPos = canAppendGroupBy ? stmt.expressions[lastGroupId].origin.end : 0;

      std::vector<std::string> groupByTexts;
      for (const ExprId gid : stmt.groupBy) {
        if (gid && gid < stmt.expressions.size() && validRange(source, stmt.expressions[gid].origin))
          groupByTexts.push_back(sliceSource(source, stmt.expressions[gid].origin));
      }

      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind == ModelExprKind::Star && !hasPositionalGroupBy &&
            proj.excludedColumns.empty() && proj.replacements.empty() &&
            !stmt.tables.empty() && validRange(source, pe.origin)) {
          std::vector<std::size_t> targets;
          if (pe.name.empty()) {
            for (std::size_t tIdx = 0; tIdx < stmt.tables.size(); ++tIdx)
              targets.push_back(tIdx);
          } else {
            const std::string qualUp = upperFold(pe.name.back());
            for (std::size_t tIdx = 0; tIdx < stmt.tables.size(); ++tIdx) {
              if (tableQualifierUpper(stmt.tables[tIdx]) == qualUp)
                targets.push_back(tIdx);
            }
          }
          std::vector<std::string> missingCols;
          bool unknownSchemaRisk = false;
          for (const std::size_t tIdx : targets) {
            if (pkCoveredTables.count(tIdx)) continue;
            const auto &tbl = stmt.tables[tIdx];
            if (tbl.definition && !tbl.definition->columns.empty()) {
              const std::string qPrefix =
                  stmt.tables.size() > 1 ? tableDisplayQualifier(tbl) : std::string{};
              for (std::size_t cIdx = 0; cIdx < tbl.definition->columns.size(); ++cIdx) {
                const auto &col = tbl.definition->columns[cIdx];
                if (col.hidden) continue;
                if (!isTableColGrouped(tIdx, cIdx, col.name)) {
                  missingCols.push_back(qPrefix.empty() ? col.name : (qPrefix + "." + col.name));
                }
              }
            } else {
              unknownSchemaRisk = true;
            }
          }
          if (!missingCols.empty() || unknownSchemaRisk) {
            std::string msg;
            if (!missingCols.empty()) {
              msg = "SELECT * with GROUP BY includes ungrouped column(s): ";
              const std::size_t previewCount = std::min<std::size_t>(missingCols.size(), 4);
              for (std::size_t i = 0; i < previewCount; ++i) {
                if (i > 0) msg += ", ";
                msg += missingCols[i];
              }
              if (missingCols.size() > previewCount)
                msg += " (+" + std::to_string(missingCols.size() - previewCount) + " more)";
            } else {
              msg = "SELECT * with GROUP BY may project ungrouped or non-aggregated columns";
            }
            Diagnostic d{DiagnosticCode::InvalidQueryShape, pe.origin, std::move(msg),
                         {}, {}, DiagnosticSeverity::Warning, "lint.group_by_non_aggregated"};
            if (!groupByTexts.empty()) {
              std::string joined;
              for (std::size_t i = 0; i < groupByTexts.size(); ++i) {
                if (i > 0) joined += ", ";
                joined += groupByTexts[i];
              }
              d.quickFixes.push_back({"fix.replace_star_with_group_by",
                                      "Replace '*' with GROUP BY columns",
                                      true, {{pe.origin, std::move(joined)}}});
            }
            emit(std::move(d));
          }
          continue;
        }

        const std::string aliasUp = !proj.alias.empty() ? upperFold(proj.alias) : std::string{};
        if (!aliasUp.empty() &&
            (groupedUnqualifiedNames.count(aliasUp) || groupedRawTexts.count(aliasUp))) {
          continue;
        }
        std::vector<ExprId> ungrouped;
        collectUngroupedColumns(stmt, proj.expression, ungrouped);
        for (const ExprId uid : ungrouped) {
          const auto &ue = stmt.expressions[uid];
          if (!validRange(source, ue.origin) || ue.localSymbol) continue;
          const std::string rawText = sliceSource(source, ue.origin);
          const std::string rawUp = upperFold(rawText);
          if (ue.binding && ue.binding->scope == stmt.id) {
            if (pkCoveredTables.count(ue.binding->table)) continue;
            const bool bound = std::any_of(groupedBindings.begin(), groupedBindings.end(), [&](const BindingKey &k) {
              return k.table == ue.binding->table && k.col == ue.binding->column;
            });
            if (bound) continue;
            if (groupedRawTexts.count(rawUp)) continue;
          } else {
            if (!ue.binding && stmt.tables.empty()) continue;
            if (groupedRawTexts.count(rawUp)) continue;
            if (ue.name.size() >= 2) {
              const std::string qualCol = upperFold(ue.name[ue.name.size() - 2]) + "." +
                                          upperFold(ue.name.back());
              if (groupedQualifiedNames.count(qualCol)) continue;
            } else if (ue.name.size() == 1 && stmt.tables.size() <= 1 &&
                       groupedUnqualifiedNames.count(upperFold(ue.name.back()))) {
              continue;
            }
          }
          Diagnostic d{DiagnosticCode::InvalidQueryShape, ue.origin,
                       "Column '" + rawText + "' is neither aggregated nor listed in GROUP BY",
                       {}, {}, DiagnosticSeverity::Warning, "lint.group_by_non_aggregated"};
          if (canAppendGroupBy && insertPos <= source.size()) {
            d.quickFixes.push_back({"fix.add_to_group_by",
                                    "Add '" + rawText + "' to GROUP BY",
                                    true, {{{insertPos, insertPos}, ", " + rawText}}});
          }
          emit(std::move(d));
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
      for (std::size_t cteIdx = 0; cteIdx < stmt.ctes.size(); ++cteIdx) {
        const auto &cte = stmt.ctes[cteIdx];
        if (referenced.count(upperFold(cte.name))) continue;
        if (const auto r = findCteNameToken(compilation, stmt, cte)) {
          Diagnostic d{DiagnosticCode::InvalidQueryShape, *r,
                       "CTE '" + cte.name + "' is defined but never referenced",
                       {}, {}, DiagnosticSeverity::Hint, "lint.unused_cte"};
          if (const auto delRange = findCteRemovalRange(compilation, stmt, stmt.ctes, cteIdx, source)) {
            d.quickFixes.push_back({"fix.remove_unused_cte",
                                    "Remove unused CTE '" + cte.name + "'",
                                    true, {{*delRange, ""}}});
          }
          emit(std::move(d));
        }
      }
    }

    // 10. lint.order_by_ordinal
    if (!stmt.orderBy.empty() && allow("lint.order_by_ordinal")) {
      for (const auto &item : stmt.orderBy) {
        if (!item.expression || item.expression >= stmt.expressions.size()) continue;
        const auto &oe = stmt.expressions[item.expression];
        if (oe.kind != ModelExprKind::Number || !validRange(source, oe.origin)) continue;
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
            if (pe.kind != ModelExprKind::Star && validRange(source, pe.origin))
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

    // 11. lint.insert_without_column_list + 12. lint.insert_column_value_mismatch
    if (stmt.kind == StatementKind::Insert && !stmt.rows.empty()) {
      std::shared_ptr<const TableDefinition> targetDef;
      if (stmt.target) {
        if (stmt.target->definition) targetDef = stmt.target->definition;
        else if (catalog && !stmt.target->name.empty()) {
          if (auto found = catalog->findTable(stmt.context, stmt.target->name))
            targetDef = std::make_shared<const TableDefinition>(std::move(*found));
        }
      }
      auto formatLintIdent = [&](const std::string &name) -> std::string {
        if (name.empty()) return name;
        const unsigned char c0 = static_cast<unsigned char>(name.front());
        bool simple = (std::isalpha(c0) || c0 == '_');
        for (std::size_t idx = 1; simple && idx < name.size(); ++idx) {
          const unsigned char ch = static_cast<unsigned char>(name[idx]);
          if (!std::isalnum(ch) && ch != '_') simple = false;
        }
        if (simple) return name;
        return optimizerDialectPolicy({dialect, compiler::SqlExtension::None}).quoteIdentifier(name);
      };

      std::size_t visibleTargetCols = 0;
      if (targetDef && targetDef->complete) {
        for (const auto &col : targetDef->columns)
          if (!col.hidden) ++visibleTargetCols;
      }

      if (stmt.columns.empty() && stmt.target && validRange(source, stmt.target->sourceNameOrigin) &&
          allow("lint.insert_without_column_list")) {
        Diagnostic d{DiagnosticCode::InvalidQueryShape, stmt.target->sourceNameOrigin,
                     "INSERT without explicit column list is fragile; specify target columns",
                     {}, {}, DiagnosticSeverity::Hint, "lint.insert_without_column_list"};
        if (targetDef && targetDef->complete && visibleTargetCols > 0) {
          std::string colList = " (";
          bool first = true;
          for (const auto &col : targetDef->columns) {
            if (col.hidden) continue;
            if (!first) colList += ", ";
            first = false;
            colList += formatLintIdent(col.name);
          }
          colList += ")";
          const std::size_t insAt = stmt.target->sourceNameOrigin.end;
          d.quickFixes.push_back({"fix.insert_add_column_list",
                                  "Add explicit column list",
                                  true,
                                  {{{insAt, insAt}, colList}}});
        }
        emit(std::move(d));
      }

      if (allow("lint.insert_column_value_mismatch")) {
        const std::size_t expectedArity = !stmt.columns.empty() ? stmt.columns.size() : visibleTargetCols;
        if (expectedArity > 0) {
          for (const auto &row : stmt.rows) {
            if (row.empty() || row.size() == expectedArity) continue;
            SourceRange rowRange = stmt.origin;
            if (row.front() < stmt.expressions.size() && row.back() < stmt.expressions.size()) {
              const auto r0 = stmt.expressions[row.front()].origin;
              const auto r1 = stmt.expressions[row.back()].origin;
              if (validRange(source, r0) && validRange(source, r1) && r0.begin <= r1.end)
                rowRange = {r0.begin, r1.end};
            }
            emit(Diagnostic{DiagnosticCode::InvalidQueryShape, rowRange,
                            "INSERT VALUES row has " + std::to_string(row.size()) +
                                " value(s), expected " + std::to_string(expectedArity),
                            {}, {}, DiagnosticSeverity::Warning, "lint.insert_column_value_mismatch"});
          }
        }
      }
    }

    // 13. lint.distinct_order_by_mismatch
    if (stmt.kind == StatementKind::Select && stmt.distinct && !stmt.orderBy.empty() &&
        !stmt.projections.empty() && allow("lint.distinct_order_by_mismatch")) {
      bool hasStar = false;
      std::unordered_set<std::string> projKeys;
      auto trimUpper = [&](std::string s) {
        std::size_t b = 0, e = s.size();
        while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        return upperFold(s.substr(b, e - b));
      };
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind == ModelExprKind::Star) {
          hasStar = true;
          break;
        }
        if (!proj.alias.empty()) projKeys.insert(upperFold(proj.alias));
        if (pe.kind == ModelExprKind::Name && !pe.name.empty())
          projKeys.insert(upperFold(pe.name.back()));
        if (validRange(source, pe.origin))
          projKeys.insert(trimUpper(sliceSource(source, pe.origin)));
      }
      if (!hasStar) {
        for (const auto &item : stmt.orderBy) {
          if (!item.expression || item.expression >= stmt.expressions.size()) continue;
          const auto &oe = stmt.expressions[item.expression];
          if (oe.kind == ModelExprKind::Number) continue;
          bool matched = false;
          if (oe.kind == ModelExprKind::Name && !oe.name.empty() &&
              projKeys.count(upperFold(oe.name.back())) > 0) {
            matched = true;
          }
          if (!matched && validRange(source, oe.origin) &&
              projKeys.count(trimUpper(sliceSource(source, oe.origin))) > 0) {
            matched = true;
          }
          if (!matched) {
            SourceRange r = validRange(source, oe.origin) ? oe.origin : stmt.origin;
            emit(Diagnostic{DiagnosticCode::InvalidQueryShape, r,
                            "ORDER BY expression is not present in SELECT DISTINCT projection list",
                            {}, {}, DiagnosticSeverity::Warning, "lint.distinct_order_by_mismatch"});
          }
        }
      }
    }

    // 14. lint.duplicate_projection_alias
    if (stmt.kind == StatementKind::Select && stmt.projections.size() >= 2 &&
        allow("lint.duplicate_projection_alias")) {
      std::unordered_set<std::string> seenNames;
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind == ModelExprKind::Star) continue;
        std::string outName;
        if (!proj.alias.empty()) outName = upperFold(proj.alias);
        else if (pe.kind == ModelExprKind::Name && !pe.name.empty()) outName = upperFold(pe.name.back());
        if (outName.empty()) continue;
        if (!seenNames.insert(outName).second) {
          SourceRange r = validRange(source, pe.origin) ? pe.origin : stmt.origin;
          emit(Diagnostic{DiagnosticCode::InvalidQueryShape, r,
                          "Duplicate output column name '" +
                              (!proj.alias.empty() ? proj.alias : pe.name.back()) + "' in SELECT list",
                          {}, {}, DiagnosticSeverity::Warning, "lint.duplicate_projection_alias"});
        }
      }
    }

    // 15. lint.union_branch_arity_mismatch
    if (stmt.setOperation && stmt.setOperation->left && stmt.setOperation->right &&
        allow("lint.union_branch_arity_mismatch")) {
      const auto leftId = stmt.setOperation->left;
      const auto rightId = stmt.setOperation->right;
      if (leftId >= 1 && leftId <= compilation.model.queries.size() &&
          rightId >= 1 && rightId <= compilation.model.queries.size()) {
        const auto &leftQ = compilation.model.queries[leftId - 1];
        const auto &rightQ = compilation.model.queries[rightId - 1];
        auto explicitArity = [](const ModelStatement &q) -> std::optional<std::size_t> {
          if (q.setOperation || q.valuesQuery || q.projections.empty()) return std::nullopt;
          for (const auto &p : q.projections) {
            if (p.expression && p.expression < q.expressions.size() &&
                q.expressions[p.expression].kind == ModelExprKind::Star)
              return std::nullopt;
          }
          return q.projections.size();
        };
        const auto lArity = explicitArity(leftQ);
        const auto rArity = explicitArity(rightQ);
        if (lArity && rArity && *lArity != *rArity) {
          SourceRange r = validRange(source, stmt.setOperation->origin)
                              ? stmt.setOperation->origin
                              : (validRange(source, rightQ.origin) ? rightQ.origin : stmt.origin);
          emit(Diagnostic{DiagnosticCode::InvalidQueryShape, r,
                          "Set operation branches return different column counts (" +
                              std::to_string(*lArity) + " vs " + std::to_string(*rArity) + ")",
                          {}, {}, DiagnosticSeverity::Warning, "lint.union_branch_arity_mismatch"});
        }
      }
    }

    // 16. Phase 32 rules (QSQL020 - QSQL040)
    // QSQL020: lint.not_in_subquery
    if (allow("lint.not_in_subquery")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        const bool isSubq = e.kind == ModelExprKind::In &&
                            (e.query != 0 ||
                             (e.operands.size() >= 2 &&
                              stmt.expressions[e.operands[1]].kind == ModelExprKind::Subquery));
        if (isSubq && upperFold(e.value).find("NOT") != std::string::npos &&
            validRange(source, e.origin)) {
          emit({DiagnosticCode::InvalidQueryShape, e.origin,
                "NOT IN (SELECT ...) returns no rows if the subquery yields NULL; prefer NOT EXISTS",
                {}, {}, DiagnosticSeverity::Warning, "lint.not_in_subquery"});
        }
      }
    }

    // QSQL021: lint.implicit_comma_join
    if (allow("lint.implicit_comma_join") && stmt.tables.size() >= 2 &&
        std::any_of(stmt.relations.begin(), stmt.relations.end(),
                    [](const ModelRelation &r) { return r.comma; })) {
      SourceRange r = validRange(source, stmt.tables[1].sourceNameOrigin)
                          ? stmt.tables[1].sourceNameOrigin : stmt.origin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            "Prefer explicit JOIN ... ON syntax over comma-separated FROM tables",
            {}, {}, DiagnosticSeverity::Info, "lint.implicit_comma_join"});
    }

    // QSQL022: lint.self_comparison
    if (allow("lint.self_comparison")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ModelExprKind::Binary &&
            (e.value == "=" || e.value == "<>" || e.value == "!=" || e.value == "<" || e.value == ">") &&
            e.operands.size() == 2) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          if (l.kind == ModelExprKind::Name && r.kind == ModelExprKind::Name && !l.name.empty() &&
              l.name.size() == r.name.size()) {
            bool same = true;
            for (std::size_t k = 0; k < l.name.size(); ++k) {
              if (!asciiSame(l.name[k], r.name[k])) { same = false; break; }
            }
            if (same && validRange(source, e.origin)) {
              emit({DiagnosticCode::InvalidQueryShape, e.origin,
                    "Column compared against itself is always trivially true/false or a typo",
                    {}, {}, DiagnosticSeverity::Warning, "lint.self_comparison"});
            }
          }
        }
      }
    }

    // QSQL023: lint.group_by_ordinal
    if (allow("lint.group_by_ordinal")) {
      for (const ExprId gid : stmt.groupBy) {
        if (gid && gid < stmt.expressions.size() &&
            stmt.expressions[gid].kind == ModelExprKind::Number &&
            validRange(source, stmt.expressions[gid].origin)) {
          emit({DiagnosticCode::InvalidQueryShape, stmt.expressions[gid].origin,
                "Prefer explicit column names over ordinal positions in GROUP BY",
                {}, {}, DiagnosticSeverity::Info, "lint.group_by_ordinal"});
        }
      }
    }

    // QSQL024: lint.large_in_list (>= 10 items)
    if (allow("lint.large_in_list")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ModelExprKind::In && e.query == 0 && e.operands.size() >= 11 &&
            validRange(source, e.origin)) {
          emit({DiagnosticCode::InvalidQueryShape, e.origin,
                "Large IN (...) list with " + std::to_string(e.operands.size() - 1) +
                    " items; consider a JOIN or temporary table",
                {}, {}, DiagnosticSeverity::Info, "lint.large_in_list"});
        }
      }
    }

    // QSQL025: lint.union_without_all
    if (stmt.setOperation && allow("lint.union_without_all")) {
      SourceRange opRange = stmt.setOperation->origin;
      if (validRange(source, opRange)) {
        const std::string up = upperFold(sliceSource(source, opRange));
        if (up.find("UNION") != std::string::npos &&
            up.find("ALL") == std::string::npos &&
            up.find("DISTINCT") == std::string::npos) {
          emit({DiagnosticCode::InvalidQueryShape, opRange,
                "UNION deduplicates rows implicitly; prefer UNION ALL if duplicates are impossible or acceptable",
                {}, {}, DiagnosticSeverity::Hint, "lint.union_without_all"});
        }
      }
    }

    // QSQL026: lint.count_const_literal
    if (allow("lint.count_const_literal")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ModelExprKind::Call && !e.distinct && !e.name.empty() &&
            asciiSame(e.name.back(), "COUNT") && e.operands.size() == 1 &&
            e.operands[0] && e.operands[0] < stmt.expressions.size()) {
          const auto &arg = stmt.expressions[e.operands[0]];
          if ((arg.kind == ModelExprKind::Number || arg.kind == ModelExprKind::String) &&
              validRange(source, e.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "COUNT(<constant>) behaves identically to COUNT(*); prefer COUNT(*)",
                  {}, {}, DiagnosticSeverity::Hint, "lint.count_const_literal"});
          }
        }
      }
    }

    // QSQL027: lint.unbounded_order_by (subquery/CTE ORDER BY without LIMIT/FETCH)
    if (allow("lint.unbounded_order_by") && !stmt.orderBy.empty() &&
        stmt.limit == 0 && !stmt.offset && stmt.origin.end > stmt.origin.begin) {
      const bool isRoot = std::find(compilation.model.roots.begin(),
                                    compilation.model.roots.end(),
                                    stmt.id) != compilation.model.roots.end();
      if (!isRoot && validRange(source, stmt.orderBy.front().expression
                                            ? stmt.expressions[stmt.orderBy.front().expression].origin
                                            : stmt.origin)) {
        emit({DiagnosticCode::InvalidQueryShape,
              validRange(source, stmt.expressions[stmt.orderBy.front().expression].origin)
                  ? stmt.expressions[stmt.orderBy.front().expression].origin
                  : stmt.origin,
              "ORDER BY in a derived table or CTE without LIMIT/FETCH may be ignored by the optimizer",
              {}, {}, DiagnosticSeverity::Hint, "lint.unbounded_order_by"});
      }
    }

    // QSQL028: lint.missing_table_alias_multi_join
    if (allow("lint.missing_table_alias_multi_join") && stmt.tables.size() >= 2) {
      for (const auto &tbl : stmt.tables) {
        if (!tbl.pseudo && !tbl.query && tbl.alias.empty() &&
            validRange(source, tbl.sourceNameOrigin)) {
          emit({DiagnosticCode::InvalidQueryShape, tbl.sourceNameOrigin,
                "Multi-table query has an unaliased table; add a short alias for clarity",
                {}, {}, DiagnosticSeverity::Hint, "lint.missing_table_alias_multi_join"});
          break;
        }
      }
    }

    // QSQL030: lint.case_without_else
    if (allow("lint.case_without_else")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ModelExprKind::Case && validRange(source, e.origin)) {
          bool hasElse = false;
          for (const auto &tk : compilation.tokens) {
            if (tk.range.begin >= e.origin.begin && tk.range.end <= e.origin.end &&
                tk.kind == TokenKind::Word && asciiSame(tk.value, "ELSE")) {
              hasElse = true;
              break;
            }
          }
          if (!hasElse) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "CASE expression omits ELSE and implicitly returns NULL on unmatched branches",
                  {}, {}, DiagnosticSeverity::Hint, "lint.case_without_else"});
          }
        }
      }
    }

    // QSQL031: lint.having_without_group_by
    if (allow("lint.having_without_group_by") && stmt.having != 0 &&
        stmt.groupBy.empty() && !stmt.groupByAll &&
        validRange(source, stmt.expressions[stmt.having].origin)) {
      emit({DiagnosticCode::InvalidQueryShape, stmt.expressions[stmt.having].origin,
            "HAVING clause used without GROUP BY; consider moving row filters to WHERE",
            {}, {}, DiagnosticSeverity::Warning, "lint.having_without_group_by"});
    }

    // QSQL032: lint.redundant_distinct_with_group_by
    if (allow("lint.redundant_distinct_with_group_by") && stmt.distinct &&
        (!stmt.groupBy.empty() || stmt.groupByAll)) {
      emit({DiagnosticCode::InvalidQueryShape, firstTokenRange(compilation.tokens, stmt.origin),
            "SELECT DISTINCT is usually redundant when GROUP BY already deduplicates groups",
            {}, {}, DiagnosticSeverity::Info, "lint.redundant_distinct_with_group_by"});
    }

    // QSQL033: lint.mixed_order_by_direction
    if (allow("lint.mixed_order_by_direction") && stmt.orderBy.size() >= 2) {
      bool hasDesc = false;
      bool hasOmitted = false;
      for (const auto &ord : stmt.orderBy) {
        if (ord.descending) hasDesc = true;
        else if (!ord.explicitAscending) hasOmitted = true;
      }
      if (hasDesc && hasOmitted && stmt.orderBy.back().expression &&
          validRange(source, stmt.expressions[stmt.orderBy.back().expression].origin)) {
        emit({DiagnosticCode::InvalidQueryShape,
              stmt.expressions[stmt.orderBy.back().expression].origin,
              "ORDER BY mixes explicit DESC with implicit ascending; specify ASC explicitly for clarity",
              {}, {}, DiagnosticSeverity::Hint, "lint.mixed_order_by_direction"});
      }
    }

    // QSQL034: lint.negated_like_pattern
    if (allow("lint.negated_like_pattern")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if ((e.kind == ModelExprKind::Binary || e.kind == ModelExprKind::LikeEscape) &&
            upperFold(e.value).find("NOT") != std::string::npos &&
            upperFold(e.value).find("LIKE") != std::string::npos &&
            validRange(source, e.origin)) {
          emit({DiagnosticCode::InvalidQueryShape, e.origin,
                "Negated LIKE prevents index range scans",
                {}, {}, DiagnosticSeverity::Hint, "lint.negated_like_pattern"});
        }
      }
    }

    // QSQL035: lint.empty_string_comparison
    if (allow("lint.empty_string_comparison")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ModelExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=") &&
            e.operands.size() == 2) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          if (((l.kind == ModelExprKind::String && l.value.empty()) ||
               (r.kind == ModelExprKind::String && r.value.empty())) &&
              validRange(source, e.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "Comparing against empty string '' has dialect portability differences (Oracle treats '' as NULL)",
                  {}, {}, DiagnosticSeverity::Info, "lint.empty_string_comparison"});
          }
        }
      }
    }

    // QSQL036: lint.select_for_update_without_where
    if (allow("lint.select_for_update_without_where") && stmt.kind == StatementKind::Select &&
        !stmt.rowLocks.empty() && stmt.where == 0 && stmt.limit == 0) {
      emit({DiagnosticCode::InvalidQueryShape, firstTokenRange(compilation.tokens, stmt.origin),
            "SELECT ... FOR UPDATE/SHARE without WHERE locks all rows in the table",
            {}, {}, DiagnosticSeverity::Warning, "lint.select_for_update_without_where"});
    }

    // QSQL038: lint.delete_all_via_where_true
    if (allow("lint.delete_all_via_where_true") &&
        (stmt.kind == StatementKind::Delete || stmt.kind == StatementKind::Update) &&
        stmt.where != 0) {
      StatementRexEnv env(compilation.model.sourceProfile(stmt), compilation.model, stmt, source);
      if (const RexId whereRex = env.lowerWithFallback(stmt, stmt.where, source)) {
        const RexId simp = env.arena.simplify(whereRex, env.ctx);
        const auto &sn = env.arena.get(simp);
        if (sn.kind == RexKind::Boolean && sn.boolValue) {
          const auto &we = stmt.expressions[stmt.where];
          emit({DiagnosticCode::InvalidQueryShape,
                validRange(source, we.origin) ? we.origin : stmt.origin,
                "UPDATE/DELETE WHERE condition is trivially true and modifies every row",
                {}, {}, DiagnosticSeverity::Warning, "lint.delete_all_via_where_true"});
        }
      }
    }

    // QSQL040: lint.offset_without_order_by
    if (allow("lint.offset_without_order_by") &&
        (stmt.limit != 0 || stmt.offset != 0) && stmt.orderBy.empty() &&
        stmt.kind == StatementKind::Select && !stmt.tables.empty()) {
      const SourceRange r = (stmt.limit && validRange(source, stmt.expressions[stmt.limit].origin))
                                ? stmt.expressions[stmt.limit].origin
                                : stmt.origin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            "LIMIT/OFFSET without ORDER BY yields nondeterministic pagination order",
            {}, {}, DiagnosticSeverity::Info, "lint.offset_without_order_by"});
    }
  }

  // Script-level Phase 32 rules: QSQL029 (deep nesting), QSQL037 (TRUNCATE TABLE), QSQL039 (double parens)
  if (allow("lint.deep_subquery_nesting")) {
    std::unordered_map<QueryId, int> depthCache;
    std::function<int(QueryId, int)> computeDepth = [&](QueryId qid, int seen) -> int {
      if (qid == 0 || qid > compilation.model.queries.size() || seen > 16) return 0;
      if (const auto it = depthCache.find(qid); it != depthCache.end()) return it->second;
      int maxChild = 0;
      const auto &q = compilation.model.queries[qid - 1];
      for (const auto &t : q.tables) {
        if (t.query) maxChild = std::max(maxChild, 1 + computeDepth(t.query, seen + 1));
      }
      for (const auto &e : q.expressions) {
        if (e.query) maxChild = std::max(maxChild, 1 + computeDepth(e.query, seen + 1));
      }
      depthCache[qid] = maxChild;
      return maxChild;
    };
    for (const auto rId : compilation.model.roots) {
      if (rId >= 1 && rId <= compilation.model.queries.size() && computeDepth(rId, 0) >= 3) {
        emit({DiagnosticCode::InvalidQueryShape,
              firstTokenRange(compilation.tokens, compilation.model.queries[rId - 1].origin),
              "Query nests subqueries >= 3 levels deep; consider extracting intermediate CTEs",
              {}, {}, DiagnosticSeverity::Info, "lint.deep_subquery_nesting"});
      }
    }
  }

  if (allow("lint.missing_statement_semicolon") && compilation.model.roots.size() >= 2) {
    std::vector<const ModelStatement *> roots;
    roots.reserve(compilation.model.roots.size());
    for (const auto rId : compilation.model.roots) {
      if (rId >= 1 && rId <= compilation.model.queries.size()) {
        const auto &q = compilation.model.queries[rId - 1];
        if (validRange(source, q.origin) && q.origin.begin < q.origin.end)
          roots.push_back(&q);
      }
    }
    std::sort(roots.begin(), roots.end(), [](const ModelStatement *a, const ModelStatement *b) {
      if (a->origin.begin != b->origin.begin) return a->origin.begin < b->origin.begin;
      return a->origin.end < b->origin.end;
    });
    for (std::size_t i = 0; i + 1 < roots.size(); ++i) {
      const ModelStatement *prev = roots[i];
      const ModelStatement *next = roots[i + 1];
      if (prev->origin.end > next->origin.begin) continue;
      if (source[prev->origin.end - 1] == ';') continue;
      bool separated = false;
      auto it = std::lower_bound(
          compilation.tokens.begin(), compilation.tokens.end(), prev->origin.end,
          [](const Token &tk, std::size_t off) { return tk.range.begin < off; });
      for (; it != compilation.tokens.end() && it->range.begin < next->origin.begin; ++it) {
        if (it->kind == TokenKind::Comment || it->kind == TokenKind::End) continue;
        separated = true;
        break;
      }
      if (separated) continue;
      const SourceRange r = firstTokenRange(compilation.tokens, next->origin);
      if (!validRange(source, r)) continue;
      Diagnostic d{DiagnosticCode::InvalidQueryShape, r,
                   "Missing ';' separator before this statement; it will execute in the same batch as the preceding statement",
                   {}, {}, DiagnosticSeverity::Hint, "lint.missing_statement_semicolon"};
      d.quickFixes.push_back(QuickFix{
          "fix.insert_statement_semicolon",
          "Insert ';' after preceding statement",
          true,
          {TextEdit{SourceRange{prev->origin.end, prev->origin.end}, ";"}}});
      emit(std::move(d));
    }
  }

  if (allow("lint.truncate_table_statement")) {
    for (std::size_t ti = 0; ti + 1 < compilation.tokens.size(); ++ti) {
      const auto &tk = compilation.tokens[ti];
      if (tk.kind == TokenKind::Word && asciiSame(tk.value, "TRUNCATE") &&
          validRange(source, tk.range)) {
        const bool isStmtStart = (ti == 0 || (compilation.tokens[ti - 1].kind == TokenKind::Symbol &&
                                              compilation.tokens[ti - 1].value == ";"));
        if (isStmtStart) {
          emit({DiagnosticCode::InvalidQueryShape, tk.range,
                "TRUNCATE TABLE irreversibly removes all table rows and resets storage",
                {}, {}, DiagnosticSeverity::Info, "lint.truncate_table_statement"});
        }
      }
    }
  }

  if (allow("lint.redundant_parentheses_predicate")) {
    for (std::size_t ti = 0; ti + 3 < compilation.tokens.size(); ++ti) {
      if (compilation.tokens[ti].kind == TokenKind::Symbol && compilation.tokens[ti].value == "(" &&
          compilation.tokens[ti + 1].kind == TokenKind::Symbol && compilation.tokens[ti + 1].value == "(") {
        // Match outer paren and inner paren to check if exact double-wrap `((...))`
        int outerDepth = 1;
        int innerCloseIdx = -1;
        int innerDepth = 1;
        for (std::size_t j = ti + 2; j < compilation.tokens.size() && outerDepth > 0; ++j) {
          const auto &tk = compilation.tokens[j];
          if (tk.kind == TokenKind::Symbol && tk.value == "(") {
            ++outerDepth;
            if (innerCloseIdx < 0) ++innerDepth;
          } else if (tk.kind == TokenKind::Symbol && tk.value == ")") {
            --outerDepth;
            if (innerCloseIdx < 0) {
              --innerDepth;
              if (innerDepth == 0) innerCloseIdx = static_cast<int>(j);
            } else if (outerDepth == 0 && static_cast<int>(j) == innerCloseIdx + 1) {
              const SourceRange r{compilation.tokens[ti].range.begin, tk.range.end};
              if (validRange(source, r)) {
                emit({DiagnosticCode::InvalidQueryShape, r,
                      "Redundant double parentheses '((...))' can be simplified",
                      {}, {}, DiagnosticSeverity::Hint, "lint.redundant_parentheses_predicate"});
              }
            }
          }
        }
      }
    }
  }

  // QSQL041-QSQL044: Procedural CFG / dataflow rules for PL/pgSQL, PL/SQL, T-SQL, MySQL, DMPL
  {
    std::vector<Token> headTokens; headTokens.reserve(16);
    for (const auto &tk : compilation.tokens) {
      if (tk.kind == TokenKind::Comment) continue;
      headTokens.push_back(tk);
      if (tk.kind == TokenKind::End || headTokens.size() >= 16) break;
    }
    if (!headTokens.empty() && compiler::isRoutineStart(dialect, headTokens, 0, compilation.options))
      for (auto &pd : analyzeProceduralSql(dialect, source, compilation.options, catalog, names, options)) emit(std::move(pd));
  }
  {std::vector<Diagnostic> optDiags; collectOptimizerRewriteQuickFixes(dialect, source, compilation, catalog, names, optDiags); collectSemanticTrapDiagnostics(dialect, source, compilation, optDiags); collectExtendedDdlTokenDiagnostics(dialect, source, compilation, optDiags); collectDorisOptimizerDiagnostics(dialect, source, compilation, catalog, names, options, optDiags); for (auto &od : optDiags) emit(std::move(od));}
  collectExtendedLintDiagnostics(dialect, source, compilation, catalog, names, options, emit, allow);
  for (auto &cd : evaluateCustomLintRules(dialect, source, compilation, options)) emit(std::move(cd));
  return out;
}

} // namespace quesail::sql::optimizer
