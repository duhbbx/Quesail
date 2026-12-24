#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/cpct_repair.hpp"
#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <vector>

namespace quesail::sql::compiler {
namespace {

std::string upperFold(std::string s) {
  for (char &c : s)
    c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
  return s;
}

bool asciiSame(std::string_view a, std::string_view b) {
  return upperFold(std::string(a)) == upperFold(std::string(b));
}

std::size_t damerauLevenshtein(std::string_view aRaw, std::string_view bRaw) {
  const std::string a = upperFold(std::string(aRaw));
  const std::string b = upperFold(std::string(bRaw));
  const std::size_t n = a.size(), m = b.size();
  if (n == 0) return m;
  if (m == 0) return n;
  if (n > 128 || m > 128) return 999;
  std::vector<std::vector<std::size_t>> d(n + 1, std::vector<std::size_t>(m + 1, 0));
  for (std::size_t i = 0; i <= n; ++i) d[i][0] = i;
  for (std::size_t j = 0; j <= m; ++j) d[0][j] = j;
  for (std::size_t i = 1; i <= n; ++i) {
    for (std::size_t j = 1; j <= m; ++j) {
      const std::size_t cost = a[i - 1] == b[j - 1] ? 0 : 1;
      std::size_t val = std::min({d[i - 1][j] + 1, d[i][j - 1] + 1, d[i - 1][j - 1] + cost});
      if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1])
        val = std::min(val, d[i - 2][j - 2] + cost);
      d[i][j] = val;
    }
  }
  return d[n][m];
}

std::string stripQuotes(std::string_view s) {
  if (s.size() >= 2) {
    const char f = s.front(), b = s.back();
    if ((f == '"' && b == '"') || (f == '`' && b == '`') || (f == '[' && b == ']'))
      return std::string(s.substr(1, s.size() - 2));
  }
  return std::string(s);
}

std::string sliceRange(const std::string &source, SourceRange r) {
  if (r.begin >= r.end || r.end > source.size()) return {};
  return source.substr(r.begin, r.end - r.begin);
}

const ModelStatement *enclosingStatement(const ModelProgram &program, SourceRange r) {
  const ModelStatement *best = nullptr;
  std::size_t bestLen = std::size_t(-1);
  for (const auto &stmt : program.queries) {
    if (stmt.origin.end <= stmt.origin.begin) continue;
    if (stmt.origin.begin <= r.begin && r.end <= stmt.origin.end) {
      const auto len = stmt.origin.end - stmt.origin.begin;
      if (len < bestLen) {
        best = &stmt;
        bestLen = len;
      }
    }
  }
  if (!best && !program.roots.empty()) {
    const auto root = program.roots.front();
    if (root >= 1 && root <= program.size()) return &program.at(root - 1);
  }
  return best;
}

bool foldsUpperIdentifiers(Dialect d) {
  switch (d) {
  case Dialect::Oracle:
  case Dialect::Db2:
  case Dialect::Firebird:
  case Dialect::Snowflake:
  case Dialect::H2:
  case Dialect::Exasol:
  case Dialect::SapHana:
  case Dialect::Derby:
  case Dialect::HsqlDb:
    return true;
  default:
    return false;
  }
}

bool foldsLowerIdentifiers(Dialect d) {
  return d == Dialect::PostgreSQL;
}

bool needsQuotingForFix(Dialect d, std::string_view name) {
  if (name.empty()) return false;
  const unsigned char c0 = static_cast<unsigned char>(name.front());
  if (!std::isalpha(c0) && c0 != '_') return true;
  for (std::size_t i = 0; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (!std::isalnum(c) && c != '_') return true;
    if (foldsUpperIdentifiers(d) && c >= 'a' && c <= 'z') return true;
    if (foldsLowerIdentifiers(d) && c >= 'A' && c <= 'Z') return true;
  }
  return false;
}

std::string formatIdent(Dialect d, const std::string &name) {
  if (!needsQuotingForFix(d, name)) return name;
  auto escapeQuote = [&](char q) {
    std::string out;
    out.reserve(name.size() + 4);
    out.push_back(q);
    for (char ch : name) {
      if (ch == q) out.push_back(q);
      out.push_back(ch);
    }
    out.push_back(q);
    return out;
  };
  if (d == Dialect::MySQL || d == Dialect::MariaDB || d == Dialect::TiDB ||
      d == Dialect::SparkSql || d == Dialect::GoogleSql) {
    return escapeQuote('`');
  }
  if (d == Dialect::SQLServer || d == Dialect::Access) {
    std::string out = "[";
    for (char ch : name) {
      if (ch == ']') out += "]]";
      else out.push_back(ch);
    }
    out.push_back(']');
    return out;
  }
  return escapeQuote('"');
}

bool hasRangeOverlap(SourceRange r, std::size_t cursor) {
  return cursor == std::string::npos || (r.begin <= cursor && cursor <= r.end);
}

std::optional<std::size_t> findGroupByInsertPoint(const Compilation &comp, const ModelStatement &stmt) {
  const auto &tokens = comp.tokens;
  const SourceRange scope = stmt.origin.end > stmt.origin.begin ? stmt.origin
                                                              : SourceRange{0, comp.source.text().size()};
  // Insert GROUP BY right before HAVING / ORDER / LIMIT / OFFSET / FETCH / QUALIFY / WINDOW / ';' / stmt end.
  std::size_t depth = 0;
  std::size_t lastSignificantEnd = scope.begin;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::End || t.range.begin >= scope.end) break;
    if (t.range.begin < scope.begin || t.kind == TokenKind::Comment) continue;
    if (t.kind == TokenKind::Symbol && t.value == "(") {
      ++depth;
    } else if (t.kind == TokenKind::Symbol && t.value == ")") {
      if (depth > 0) --depth;
    } else if (depth == 0) {
      if (t.kind == TokenKind::Word) {
        const auto w = upperFold(t.value);
        if (w == "HAVING" || w == "ORDER" || w == "LIMIT" || w == "OFFSET" ||
            w == "FETCH" || w == "QUALIFY" || w == "WINDOW" || w == "UNION" ||
            w == "INTERSECT" || w == "EXCEPT" || w == "MINUS" || w == "FOR" || w == "RETURNING")
          return lastSignificantEnd;
      } else if (t.kind == TokenKind::Symbol && t.value == ";") {
        return lastSignificantEnd;
      }
    }
    lastSignificantEnd = t.range.end;
  }
  return lastSignificantEnd;
}

} // namespace

std::vector<QuickFix> computeSqlQuickFixes(Dialect dialect,
                                           const std::string &source,
                                           const Compilation &compilation,
                                           const CatalogSnapshot *catalog,
                                           const NameResolutionContext &names,
                                           std::size_t cursor) {
  std::vector<QuickFix> fixes;
  std::set<std::string> dedup;
  auto pushFix = [&](QuickFix fix) {
    if (fix.edits.empty()) return;
    std::string sig = fix.id + "|" + fix.title;
    for (const auto &e : fix.edits)
      sig += "|" + std::to_string(e.range.begin) + ":" + std::to_string(e.range.end) + "=" + e.replacement;
    if (dedup.insert(sig).second) fixes.push_back(std::move(fix));
  };

  std::shared_ptr<const cst::RedNode> cstRoot;
  auto getCstRoot = [&]() -> const std::shared_ptr<const cst::RedNode> & {
    if (!cstRoot) {
      cstRoot = cst::parseSqlCst(dialect, source).redRoot();
    }
    return cstRoot;
  };
  auto commitSingleEdit = [&](SourceRange range, const std::string &repl,
                              std::optional<cst::SyntaxKind> kind = std::nullopt) {
    cst::CstEditor editor(dialect, source, getCstRoot());
    bool queued = false;
    if (kind.has_value()) {
      if (auto node = editor.findNodeCovering(range, *kind);
          node && node->textRange().begin == range.begin && node->textRange().end == range.end) {
        queued = editor.replaceNode(*node, repl);
      }
    } else if (auto tok = editor.findExactToken(range)) {
      queued = editor.replaceTokenText(*tok, repl);
    }
    if (!queued) editor.replaceRange(range, repl);
    auto res = editor.commit(false);
    return res.ok ? std::move(res.edits) : std::vector<TextEdit>{};
  };
  auto commitBatchEdits = [&](const std::vector<TextEdit> &batch) {
    cst::CstEditor editor(dialect, source, getCstRoot());
    for (const auto &e : batch) {
      if (!editor.replaceRange(e.range, e.replacement)) return std::vector<TextEdit>{};
    }
    auto res = editor.commit(false);
    return res.ok ? std::move(res.edits) : std::vector<TextEdit>{};
  };

  // Fullwidth punctuation cleanup outside string/comment/quoted-identifier tokens.
  {
    std::vector<SourceRange> opaqueRanges;
    opaqueRanges.reserve(compilation.tokens.size());
    for (const auto &tok : compilation.tokens) {
      if (tok.range.end <= tok.range.begin) continue;
      if (tok.kind == TokenKind::String || tok.kind == TokenKind::BinaryLiteral ||
          tok.kind == TokenKind::Comment || tok.kind == TokenKind::Identifier ||
          tok.kind == TokenKind::AccessDateTime || tok.kind == TokenKind::IoTDbTreeDateTime) {
        opaqueRanges.push_back(tok.range);
      }
    }
    std::sort(opaqueRanges.begin(), opaqueRanges.end(), [](const SourceRange &a, const SourceRange &b) {
      return a.begin < b.begin;
    });

    std::vector<TextEdit> fullwidthEdits;
    std::size_t opaqueIdx = 0;
    bool inCurvedSingle = false;
    bool inCurvedDouble = false;
    for (std::size_t i = 0; i < source.size();) {
      while (opaqueIdx < opaqueRanges.size() && opaqueRanges[opaqueIdx].end <= i)
        ++opaqueIdx;
      if (opaqueIdx < opaqueRanges.size() && opaqueRanges[opaqueIdx].begin <= i) {
        i = opaqueRanges[opaqueIdx].end;
        continue;
      }
      if (i + 3 <= source.size()) {
        const std::string_view tri(source.data() + i, 3);
        const char *repl = nullptr;
        if (tri == "\xE2\x80\x98" || tri == "\xE2\x80\x99") { // ‘ or ’
          repl = "'";
          inCurvedSingle = !inCurvedSingle;
        } else if (tri == "\xE2\x80\x9C" || tri == "\xE2\x80\x9D") { // “ or ”
          repl = "\"";
          inCurvedDouble = !inCurvedDouble;
        } else if (!inCurvedSingle && !inCurvedDouble) {
          if (tri == "\xEF\xBC\x9B") repl = ";";      // ；
          else if (tri == "\xEF\xBC\x8C") repl = ","; // ，
          else if (tri == "\xEF\xBC\x88") repl = "("; // （
          else if (tri == "\xEF\xBC\x89") repl = ")"; // ）
          else if (tri == "\xEF\xBC\x9D") repl = "="; // ＝
          else if (tri == "\xEF\xBC\x9C") repl = "<"; // ＜
          else if (tri == "\xEF\xBC\x9E") repl = ">"; // ＞
          else if (tri == "\xEF\xBC\x9A") repl = ":"; // ：
        }
        if (repl) {
          fullwidthEdits.push_back({{i, i + 3}, repl});
          i += 3;
          continue;
        }
      }
      ++i;
    }

    if (!fullwidthEdits.empty()) {
      const bool cursorRelevant =
          cursor == std::string::npos ||
          std::any_of(fullwidthEdits.begin(), fullwidthEdits.end(), [&](const TextEdit &e) {
            return hasRangeOverlap(e.range, cursor);
          }) ||
          std::any_of(compilation.diagnostics.begin(), compilation.diagnostics.end(), [&](const Diagnostic &d) {
            return hasRangeOverlap(d.range, cursor);
          });
      if (cursorRelevant) {
        pushFix({"fix.replace_fullwidth_punctuation",
                 "Replace fullwidth punctuation with ASCII equivalents",
                 true,
                 commitBatchEdits(fullwidthEdits)});
      }
    }
  }

  for (const auto &diag : compilation.diagnostics) {
    if (!hasRangeOverlap(diag.range, cursor)) continue;
    const auto *stmt = enclosingStatement(compilation.model, diag.range);

    // 1. Did-you-mean for UnknownColumn & UnknownTable
    if (diag.code == DiagnosticCode::UnknownColumn && diag.range.end > diag.range.begin &&
        diag.range.end <= source.size()) {
      const std::string rawToken = stripQuotes(sliceRange(source, diag.range));
      std::vector<std::pair<std::size_t, std::string>> ranked;
      std::set<std::string> seenCols;
      auto considerTables = [&](const ModelStatement &q) {
        for (const auto &tbl : q.tables) {
          if (!tbl.definition) continue;
          for (const auto &col : tbl.definition->columns) {
            if (!seenCols.insert(upperFold(col.name)).second) continue;
            const auto dist = damerauLevenshtein(rawToken, col.name);
            if (dist > 0 && dist <= 2) ranked.emplace_back(dist, col.name);
          }
        }
      };
      if (stmt) considerTables(*stmt);
      for (const auto &q : compilation.model.queries) considerTables(q);
      std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
      });
      for (std::size_t i = 0; i < ranked.size() && i < 3; ++i) {
        const auto &cand = ranked[i].second;
        pushFix({"fix.did_you_mean",
                 "Replace with '" + cand + "'",
                 i == 0,
                 commitSingleEdit(diag.range, formatIdent(dialect, cand))});
      }
    }

    if (diag.code == DiagnosticCode::UnknownTable && diag.range.end > diag.range.begin &&
        diag.range.end <= source.size()) {
      const std::string rawToken = stripQuotes(sliceRange(source, diag.range));
      std::vector<std::pair<std::size_t, std::string>> ranked;
      std::set<std::string> seenTables;
      if (stmt) {
        for (const auto &cte : stmt->ctes) {
          if (seenTables.insert(upperFold(cte.name)).second) {
            const auto dist = damerauLevenshtein(rawToken, cte.name);
            if (dist > 0 && dist <= 2) ranked.emplace_back(dist, cte.name);
          }
        }
      }
      if (catalog) {
        for (const auto kind : {CatalogObjectKind::Table, CatalogObjectKind::View}) {
          for (const auto &obj : catalog->matchingObjects(names, kind, 256, {})) {
            if (!seenTables.insert(upperFold(obj.name)).second) continue;
            const auto dist = damerauLevenshtein(rawToken, obj.name);
            if (dist > 0 && dist <= 2) ranked.emplace_back(dist, obj.name);
          }
        }
      }
      std::sort(ranked.begin(), ranked.end(), [](const auto &a, const auto &b) {
        return a.first != b.first ? a.first < b.first : a.second < b.second;
      });
      for (std::size_t i = 0; i < ranked.size() && i < 3; ++i) {
        const auto &cand = ranked[i].second;
        pushFix({"fix.did_you_mean",
                 "Replace with '" + cand + "'",
                 i == 0,
                 commitSingleEdit(diag.range, formatIdent(dialect, cand))});
      }
    }

    // 2. AmbiguousColumn -> qualify with table alias/name
    if (diag.code == DiagnosticCode::AmbiguousColumn && stmt &&
        diag.range.end > diag.range.begin && diag.range.end <= source.size()) {
      const std::string rawText = sliceRange(source, diag.range);
      const std::string rawCol = stripQuotes(rawText);
      bool first = true;
      for (const auto &tbl : stmt->tables) {
        if (!tbl.definition) continue;
        const bool hasCol = std::any_of(tbl.definition->columns.begin(), tbl.definition->columns.end(),
                                        [&](const ColumnDefinition &c) { return asciiSame(c.name, rawCol); });
        if (!hasCol) continue;
        const std::string qual = !tbl.alias.empty() ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : std::string{});
        if (qual.empty()) continue;
        const std::string qualified = formatIdent(dialect, qual) + "." + rawText;
        pushFix({"fix.qualify_column",
                 "Qualify as '" + qualified + "'",
                 first,
                 commitSingleEdit(diag.range, qualified)});
        first = false;
      }
    }

    // 4. Missing GROUP BY column
    if ((diag.code == DiagnosticCode::InvalidQueryShape ||
         diag.message.find("GROUP BY") != std::string::npos ||
         diag.message.find("group") != std::string::npos ||
         diag.message.find("分组") != std::string::npos) &&
        stmt && diag.range.end > diag.range.begin && diag.range.end <= source.size()) {
      const std::string colExpr = sliceRange(source, diag.range);
      if (!colExpr.empty() && colExpr.find('\n') == std::string::npos) {
        cst::CstEditor editor(dialect, source, getCstRoot());
        const auto stmtRed = editor.findNodeCovering(stmt->origin, cst::SyntaxKind::Statement);
        const auto stmtView = cst::SyntaxNodeView::cast<cst::StatementView>(stmtRed);
        if (!stmt->groupBy.empty()) {
          bool handledByCst = false;
          if (stmtView) {
            if (auto gb = stmtView->groupByClause(); gb && gb->syntax()) {
              if (editor.insertAfter(*gb->syntax(), ", " + colExpr)) {
                if (auto res = editor.commit(false); res.ok && !res.edits.empty()) {
                  pushFix({"fix.add_group_by",
                           "Add '" + colExpr + "' to GROUP BY",
                           true,
                           std::move(res.edits)});
                  handledByCst = true;
                }
              }
            }
          }
          if (!handledByCst) {
            const auto lastGroupId = stmt->groupBy.back();
            if (lastGroupId < stmt->expressions.size()) {
              const auto endPos = stmt->expressions[lastGroupId].origin.end;
              if (endPos <= source.size()) {
                pushFix({"fix.add_group_by",
                         "Add '" + colExpr + "' to GROUP BY",
                         true,
                         commitSingleEdit({endPos, endPos}, ", " + colExpr)});
              }
            }
          }
        } else {
          std::shared_ptr<const cst::RedNode> anchorNode;
          if (stmtView && stmt->origin.begin == stmtView->textRange().begin &&
              stmt->origin.end <= stmtView->textRange().end) {
            if (auto w = stmtView->whereClause()) anchorNode = w->syntax();
            else if (auto f = stmtView->fromClause()) anchorNode = f->syntax();
            else if (auto s = stmtView->selectClause()) anchorNode = s->syntax();
            if (anchorNode) {
              std::size_t earliestFollower = source.size() + 1;
              auto checkFollower = [&](const std::shared_ptr<const cst::RedNode> &n) {
                if (n) earliestFollower = std::min(earliestFollower, n->textRange().begin);
              };
              if (auto h = stmtView->havingClause()) checkFollower(h->syntax());
              if (auto win = stmtView->windowClause()) checkFollower(win->syntax());
              if (auto o = stmtView->orderByClause()) checkFollower(o->syntax());
              if (auto l = stmtView->limitClause()) checkFollower(l->syntax());
              if (auto ret = stmtView->returningClause()) checkFollower(ret->syntax());
              checkFollower(stmtView->semicolonToken());
              if (anchorNode->textRange().end > earliestFollower) anchorNode.reset();
            }
          }
          const auto ins = findGroupByInsertPoint(compilation, *stmt);
          if (anchorNode && ins && anchorNode->textRange().end == *ins &&
              editor.insertAfter(*anchorNode, " GROUP BY " + colExpr)) {
            if (auto res = editor.commit(false); res.ok && !res.edits.empty()) {
              pushFix({"fix.add_group_by",
                       "Add GROUP BY " + colExpr,
                       true,
                       std::move(res.edits)});
            }
          } else if (ins) {
            pushFix({"fix.add_group_by",
                     "Add GROUP BY " + colExpr,
                     true,
                     commitSingleEdit({*ins, *ins}, " GROUP BY " + colExpr)});
          }
        }
      }
    }

    // 5. DuplicateAlias -> rename duplicate to alias_2
    if (diag.code == DiagnosticCode::DuplicateAlias && diag.range.end > diag.range.begin &&
        diag.range.end <= source.size()) {
      const std::string rawAlias = stripQuotes(sliceRange(source, diag.range));
      if (!rawAlias.empty()) {
        std::set<std::string> usedAliases;
        if (stmt) {
          for (const auto &tbl : stmt->tables)
            if (!tbl.alias.empty()) usedAliases.insert(upperFold(tbl.alias));
          for (const auto &proj : stmt->projections)
            if (!proj.alias.empty()) usedAliases.insert(upperFold(proj.alias));
        }
        int suffix = 2;
        std::string candidate = rawAlias + "_" + std::to_string(suffix);
        while (usedAliases.count(upperFold(candidate)) && suffix < 100) {
          ++suffix;
          candidate = rawAlias + "_" + std::to_string(suffix);
        }
        pushFix({"fix.rename_duplicate_alias",
                 "Rename duplicate alias to '" + candidate + "'",
                 true,
                 commitSingleEdit(diag.range, formatIdent(dialect, candidate))});
      }
    }
  }

  // 3. SELECT * / alias.* expand
  for (const auto &stmt : compilation.model.queries) {
    if (stmt.kind != StatementKind::Select) continue;
    for (const auto &proj : stmt.projections) {
      if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
      const auto &expr = stmt.expressions[proj.expression];
      if (expr.kind != ExprKind::Star || expr.origin.end <= expr.origin.begin) continue;
      if (!hasRangeOverlap(expr.origin, cursor)) continue;

      std::vector<const ModelTable *> targetTables;
      if (!expr.name.empty()) {
        const std::string &qual = expr.name.back();
        for (const auto &tbl : stmt.tables) {
          const auto &label = !tbl.alias.empty() ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : std::string{});
          if (asciiSame(label, qual)) {
            targetTables.push_back(&tbl);
            break;
          }
        }
      } else {
        for (const auto &tbl : stmt.tables) targetTables.push_back(&tbl);
      }

      if (targetTables.empty()) continue;
      bool allComplete = true;
      std::vector<std::string> expanded;
      const bool qualify = stmt.tables.size() > 1 || !expr.name.empty();
      for (const auto *tbl : targetTables) {
        if (!tbl->definition || !tbl->definition->complete || tbl->definition->columns.empty()) {
          allComplete = false;
          break;
        }
        const std::string qual = !tbl->alias.empty() ? tbl->alias
                                                     : (!tbl->name.empty() ? tbl->name.back() : std::string{});
        for (const auto &col : tbl->definition->columns) {
          if (col.hidden) continue;
          const std::string colStr = formatIdent(dialect, col.name);
          expanded.push_back((qualify && !qual.empty()) ? (formatIdent(dialect, qual) + "." + colStr) : colStr);
        }
      }
      if (!allComplete || expanded.empty()) continue;

      std::string replacement;
      for (std::size_t i = 0; i < expanded.size(); ++i) {
        if (i > 0) replacement += ", ";
        replacement += expanded[i];
      }
      pushFix({"fix.expand_star",
               "Expand * to explicit columns",
               false,
               commitSingleEdit(expr.origin, replacement)});
    }
  }

  // 4. Cursor-context AST refactorings
  if (cursor != std::string::npos) {
    // 4a. Extract derived table subquery to CTE
    for (const auto &parentStmt : compilation.model.queries) {
      if (parentStmt.kind != StatementKind::Select) continue;
      for (const auto &tbl : parentStmt.tables) {
        if (!tbl.query || tbl.alias.empty() || tbl.query > compilation.model.queries.size()) continue;
        const auto &sub = compilation.model.queries[tbl.query - 1];
        if (sub.origin.end <= sub.origin.begin || sub.origin.end > source.size()) continue;
        if (!hasRangeOverlap(sub.origin, cursor)) continue;

        const auto &toks = compilation.tokens;
        std::optional<std::size_t> openParenIdx;
        for (std::size_t i = toks.size(); i > 0;) {
          --i;
          if (toks[i].kind == TokenKind::Comment || toks[i].kind == TokenKind::End) continue;
          if (toks[i].range.end <= sub.origin.begin &&
              toks[i].kind == TokenKind::Symbol && toks[i].value == "(") {
            openParenIdx = i;
            break;
          }
        }
        std::optional<std::size_t> closeParenIdx;
        for (std::size_t i = 0; i < toks.size(); ++i) {
          if (toks[i].kind == TokenKind::Comment || toks[i].kind == TokenKind::End) continue;
          if (toks[i].range.begin >= sub.origin.end &&
              toks[i].kind == TokenKind::Symbol && toks[i].value == ")") {
            closeParenIdx = i;
            break;
          }
        }
        if (!openParenIdx || !closeParenIdx) continue;

        std::size_t aliasTokIdx = *closeParenIdx + 1;
        while (aliasTokIdx < toks.size() && toks[aliasTokIdx].kind == TokenKind::Comment)
          ++aliasTokIdx;
        if (aliasTokIdx < toks.size() && toks[aliasTokIdx].kind == TokenKind::Word &&
            asciiSame(toks[aliasTokIdx].value, "AS")) {
          ++aliasTokIdx;
          while (aliasTokIdx < toks.size() && toks[aliasTokIdx].kind == TokenKind::Comment)
            ++aliasTokIdx;
        }
        if (aliasTokIdx >= toks.size() ||
            (toks[aliasTokIdx].kind != TokenKind::Word && toks[aliasTokIdx].kind != TokenKind::Identifier))
          continue;
        if (!asciiSame(stripQuotes(toks[aliasTokIdx].value), tbl.alias)) continue;

        const std::size_t derivedBegin = toks[*openParenIdx].range.begin;
        const std::size_t derivedEnd = toks[aliasTokIdx].range.end;
        const ModelStatement *rootStmt = &parentStmt;
        for (const auto rId : compilation.model.roots) {
          if (rId >= 1 && rId <= compilation.model.queries.size()) {
            const auto &cand = compilation.model.queries[rId - 1];
            if (cand.origin.begin <= parentStmt.origin.begin &&
                parentStmt.origin.end <= cand.origin.end) {
              rootStmt = &cand;
              break;
            }
          }
        }
        if (rootStmt->origin.begin > derivedBegin) continue;

        const std::string cteIdent = formatIdent(dialect, tbl.alias);
        const std::string subSql = sliceRange(source, sub.origin);
        if (subSql.empty()) continue;

        std::optional<TextEdit> cteInsert;
        if (rootStmt->ctes.empty()) {
          cteInsert = TextEdit{{rootStmt->origin.begin, rootStmt->origin.begin},
                               "WITH " + cteIdent + " AS (" + subSql + ")\n"};
        } else {
          const auto lastCteQ = rootStmt->ctes.back().query;
          if (lastCteQ >= 1 && lastCteQ <= compilation.model.queries.size()) {
            const auto &lastCte = compilation.model.queries[lastCteQ - 1];
            for (const auto &tk : toks) {
              if (tk.kind == TokenKind::Symbol && tk.value == ")" &&
                  tk.range.begin >= lastCte.origin.end && tk.range.end <= derivedBegin) {
                cteInsert = TextEdit{{tk.range.end, tk.range.end},
                                     ",\n" + cteIdent + " AS (" + subSql + ")"};
                break;
              }
            }
          }
        }
        if (!cteInsert) continue;

        pushFix({"fix.extract_subquery_to_cte",
                 "Extract subquery as CTE '" + tbl.alias + "'",
                 false,
                 commitBatchEdits({*cteInsert, TextEdit{{derivedBegin, derivedEnd}, cteIdent}})});
      }
    }

    // 4b. Convert IN / NOT IN list to OR / AND chain
    for (const auto &stmt : compilation.model.queries) {
      for (const auto &e : stmt.expressions) {
        if (e.kind != ExprKind::In || e.query != 0 ||
            e.operands.size() < 3 || e.operands.size() > 9 ||
            e.origin.end <= e.origin.begin || e.origin.end > source.size() ||
            !hasRangeOverlap(e.origin, cursor))
          continue;
        const std::string lhs = sliceRange(source, stmt.expressions[e.operands.front()].origin);
        if (lhs.empty()) continue;
        const bool neg = upperFold(e.value).find("NOT") != std::string::npos;
        const std::string op = neg ? " <> " : " = ";
        const std::string joiner = neg ? " AND " : " OR ";
        std::string replacement = "(";
        bool validItems = true;
        for (std::size_t idx = 1; idx < e.operands.size(); ++idx) {
          const auto rhsId = e.operands[idx];
          if (rhsId >= stmt.expressions.size()) {
            validItems = false;
            break;
          }
          const std::string item = sliceRange(source, stmt.expressions[rhsId].origin);
          if (item.empty()) {
            validItems = false;
            break;
          }
          if (idx > 1) replacement += joiner;
          replacement += lhs + op + item;
        }
        if (!validItems) continue;
        replacement += ")";
        pushFix({"fix.in_list_to_or_chain",
                 neg ? "Convert NOT IN list to AND chain" : "Convert IN list to OR chain",
                 false,
                 commitSingleEdit(e.origin, replacement)});
      }
    }

    // 4c. Qualify unqualified column references in the active statement scope
    for (const auto &stmt : compilation.model.queries) {
      if (stmt.tables.empty() || !hasRangeOverlap(stmt.origin, cursor)) continue;
      auto tableQualifier = [&](std::size_t idx) -> std::string {
        if (idx >= stmt.tables.size() || stmt.tables[idx].pseudo) return {};
        const auto &t = stmt.tables[idx];
        if (!t.alias.empty()) return t.alias;
        if (!t.name.empty()) return t.name.back();
        return {};
      };

      std::vector<TextEdit> edits;
      std::set<std::size_t> seenPos;
      for (const auto &e : stmt.expressions) {
        if (e.kind != ExprKind::Name || e.name.size() != 1 || e.outputColumn.has_value())
          continue;
        if (e.origin.end <= e.origin.begin || e.origin.end > source.size()) continue;
        if (!seenPos.insert(e.origin.begin).second) continue;

        std::optional<std::size_t> targetTbl;
        if (e.binding && e.binding->scope == stmt.id && e.binding->table < stmt.tables.size()) {
          targetTbl = e.binding->table;
        } else if (stmt.tables.size() == 1 && !stmt.tables[0].pseudo) {
          targetTbl = 0;
        } else {
          std::optional<std::size_t> uniqueMatch;
          bool ambiguous = false;
          for (std::size_t ti = 0; ti < stmt.tables.size(); ++ti) {
            const auto &def = stmt.tables[ti].definition;
            if (!def) continue;
            for (const auto &col : def->columns) {
              if (asciiSame(col.name, e.name.front())) {
                if (!uniqueMatch) uniqueMatch = ti;
                else if (*uniqueMatch != ti) {
                  ambiguous = true;
                  break;
                }
              }
            }
            if (ambiguous) break;
          }
          if (!ambiguous && uniqueMatch) targetTbl = uniqueMatch;
        }
        if (!targetTbl) continue;
        const std::string q = tableQualifier(*targetTbl);
        if (q.empty()) continue;
        edits.push_back({{e.origin.begin, e.origin.begin}, formatIdent(dialect, q) + "."});
      }
      if (!edits.empty()) {
        std::sort(edits.begin(), edits.end(), [](const TextEdit &a, const TextEdit &b) {
          return a.range.begin < b.range.begin;
        });
        pushFix({"fix.qualify_columns",
                 "Qualify unqualified column references",
                 false,
                 commitBatchEdits(edits)});
      }
    }

    // 4d. Convert comma join in FROM to explicit INNER JOIN ... ON ...
    for (const auto &stmt : compilation.model.queries) {
      const bool hasCommaRel =
          std::any_of(stmt.relations.begin(), stmt.relations.end(),
                      [](const ModelRelation &r) { return r.comma; });
      if (stmt.tables.size() != 2 || !hasCommaRel ||
          stmt.where == 0 || !hasRangeOverlap(stmt.origin, cursor)) {
        continue;
      }
      auto tableRange = [&](const ModelTable &t) -> SourceRange {
        SourceRange r = t.sourceNameOrigin;
        if (t.aliasOrigin.end > t.aliasOrigin.begin) {
          if (r.begin == 0 && r.end == 0) r = t.aliasOrigin;
          r.end = std::max(r.end, t.aliasOrigin.end);
        }
        return r;
      };
      const SourceRange t0 = tableRange(stmt.tables[0]);
      const SourceRange t1 = tableRange(stmt.tables[1]);
      if (t0.end <= t0.begin || t1.end <= t1.begin || t1.begin <= t0.end) continue;

      std::optional<SourceRange> commaRange;
      for (const auto &tk : compilation.tokens) {
        if (tk.kind == TokenKind::Symbol && tk.value == "," &&
            tk.range.begin >= t0.end && tk.range.end <= t1.begin) {
          commaRange = tk.range;
          break;
        }
      }
      if (!commaRange) continue;

      // Collect top-level AND conjuncts from WHERE
      std::vector<ExprId> conjuncts;
      std::function<void(ExprId)> collectAnd = [&](ExprId id) {
        if (id == 0 || id >= stmt.expressions.size()) return;
        const auto &e = stmt.expressions[id];
        if (e.kind == ExprKind::Binary && asciiSame(e.value, "AND") && e.operands.size() == 2) {
          collectAnd(e.operands[0]);
          collectAnd(e.operands[1]);
          return;
        }
        conjuncts.push_back(id);
      };
      collectAnd(stmt.where);

      auto tableRefIndex = [&](ExprId id) -> std::optional<std::size_t> {
        if (id == 0 || id >= stmt.expressions.size()) return std::nullopt;
        const auto &e = stmt.expressions[id];
        if (e.kind != ExprKind::Name) return std::nullopt;
        if (e.binding && e.binding->scope == stmt.id && e.binding->table < 2) {
          return e.binding->table;
        }
        if (e.name.size() >= 2) {
          const std::string &qual = e.name[e.name.size() - 2];
          for (std::size_t ti = 0; ti < 2; ++ti) {
            const std::string tAlias = stmt.tables[ti].alias;
            const std::string tName =
                stmt.tables[ti].name.empty() ? std::string{} : stmt.tables[ti].name.back();
            if ((!tAlias.empty() && asciiSame(qual, tAlias)) ||
                (!tName.empty() && asciiSame(qual, tName))) {
              return ti;
            }
          }
        }
        return std::nullopt;
      };

      std::optional<std::size_t> joinCondIdx;
      for (std::size_t ci = 0; ci < conjuncts.size(); ++ci) {
        const auto &ce = stmt.expressions[conjuncts[ci]];
        if (ce.kind != ExprKind::Binary || ce.value != "=" || ce.operands.size() != 2) continue;
        const auto lhsT = tableRefIndex(ce.operands[0]);
        const auto rhsT = tableRefIndex(ce.operands[1]);
        if (lhsT && rhsT && *lhsT != *rhsT) {
          joinCondIdx = ci;
          break;
        }
      }
      if (!joinCondIdx) continue;

      const SourceRange condOrigin = stmt.expressions[conjuncts[*joinCondIdx]].origin;
      const std::string condSql = sliceRange(source, condOrigin);
      if (condSql.empty()) continue;

      std::optional<SourceRange> removeRange;
      if (conjuncts.size() == 1) {
        for (const auto &tk : compilation.tokens) {
          if (tk.kind == TokenKind::Word && asciiSame(tk.value, "WHERE") &&
              tk.range.begin >= t1.end && tk.range.end <= condOrigin.begin) {
            std::size_t delBegin = tk.range.begin;
            if (delBegin > t1.end && source[delBegin - 1] == ' ') --delBegin;
            removeRange = SourceRange{delBegin, condOrigin.end};
            break;
          }
        }
      } else if (*joinCondIdx == 0) {
        const SourceRange nextOrigin = stmt.expressions[conjuncts[1]].origin;
        if (nextOrigin.begin > condOrigin.end) {
          removeRange = SourceRange{condOrigin.begin, nextOrigin.begin};
        }
      } else {
        const SourceRange prevOrigin = stmt.expressions[conjuncts[*joinCondIdx - 1]].origin;
        if (condOrigin.begin > prevOrigin.end) {
          removeRange = SourceRange{prevOrigin.end, condOrigin.end};
        }
      }
      if (!removeRange || removeRange->begin < t1.end) continue;

      std::vector<TextEdit> edits;
      const bool needTrailingSpace = commaRange->end < t1.begin && source[commaRange->end] != ' ';
      edits.push_back({*commaRange, needTrailingSpace ? " INNER JOIN " : " INNER JOIN"});
      edits.push_back({{t1.end, t1.end}, " ON " + condSql});
      edits.push_back({*removeRange, ""});
      pushFix({"fix.comma_join_to_inner_join",
               "Convert comma join to explicit INNER JOIN",
               false,
               commitBatchEdits(edits)});
    }

    // 4e. Phase 32: Expand SELECT * / SELECT alias.* from catalog metadata
    for (const auto &stmt : compilation.model.queries) {
      if (stmt.kind != StatementKind::Select || stmt.tables.empty() ||
          !hasRangeOverlap(stmt.origin, cursor)) {
        continue;
      }
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind != ExprKind::Star || pe.origin.end <= pe.origin.begin ||
            pe.origin.end > source.size()) {
          continue;
        }
        std::vector<std::string> expanded;
        const bool wantQualifier = stmt.tables.size() > 1 || !pe.name.empty();
        for (std::size_t ti = 0; ti < stmt.tables.size(); ++ti) {
          const auto &tbl = stmt.tables[ti];
          if (tbl.pseudo) continue;
          const std::string qName =
              !tbl.alias.empty() ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : std::string{});
          if (!pe.name.empty() && !asciiSame(pe.name.back(), qName)) continue;

          std::shared_ptr<const TableDefinition> def = tbl.definition;
          if (!def && catalog && !tbl.name.empty()) {
            if (auto found = catalog->findTable(stmt.context, tbl.name)) {
              def = std::make_shared<const TableDefinition>(std::move(*found));
            }
          }
          if (!def) continue;
          for (const auto &col : def->columns) {
            if (col.hidden) continue;
            expanded.push_back(wantQualifier && !qName.empty()
                                   ? (formatIdent(dialect, qName) + "." + formatIdent(dialect, col.name))
                                   : formatIdent(dialect, col.name));
          }
        }
        if (!expanded.empty()) {
          std::string joined;
          for (std::size_t i = 0; i < expanded.size(); ++i) {
            if (i > 0) joined += ", ";
            joined += expanded[i];
          }
          pushFix({"fix.expand_star_from_catalog",
                   "Expand '*' using table columns",
                   false,
                   commitSingleEdit(pe.origin, joined)});
        }
      }
    }

    // 4f. Phase 32: Rewrite YEAR(col) = YYYY to index-friendly range predicate
    for (const auto &stmt : compilation.model.queries) {
      if (!hasRangeOverlap(stmt.origin, cursor)) continue;
      for (const auto &e : stmt.expressions) {
        if (e.kind != ExprKind::Binary || e.value != "=" || e.operands.size() != 2 ||
            e.origin.end <= e.origin.begin || e.origin.end > source.size() ||
            !hasRangeOverlap(e.origin, cursor)) {
          continue;
        }
        auto extractYearPair = [&](ExprId lhsId, ExprId rhsId)
            -> std::optional<std::pair<std::string, int>> {
          if (!lhsId || !rhsId || lhsId >= stmt.expressions.size() ||
              rhsId >= stmt.expressions.size()) {
            return std::nullopt;
          }
          const auto &call = stmt.expressions[lhsId];
          const auto &num = stmt.expressions[rhsId];
          if (call.kind != ExprKind::Call || call.name.empty() ||
              !asciiSame(call.name.back(), "YEAR") || call.operands.size() != 1 ||
              num.kind != ExprKind::Number) {
            return std::nullopt;
          }
          const ExprId colId = call.operands[0];
          if (!colId || colId >= stmt.expressions.size() ||
              stmt.expressions[colId].kind != ExprKind::Name) {
            return std::nullopt;
          }
          const std::string colSql = sliceRange(source, stmt.expressions[colId].origin);
          if (colSql.empty() || num.value.size() != 4) return std::nullopt;
          for (unsigned char ch : num.value) {
            if (!std::isdigit(ch)) return std::nullopt;
          }
          const int yr = std::stoi(num.value);
          if (yr < 1900 || yr > 9998) return std::nullopt;
          return std::make_pair(colSql, yr);
        };
        auto parsed = extractYearPair(e.operands[0], e.operands[1]);
        if (!parsed) parsed = extractYearPair(e.operands[1], e.operands[0]);
        if (!parsed) continue;
        const std::string repl = parsed->first + " >= '" + std::to_string(parsed->second) +
                                 "-01-01' AND " + parsed->first + " < '" +
                                 std::to_string(parsed->second + 1) + "-01-01'";
        pushFix({"fix.sargable_year_predicate",
                 "Rewrite YEAR(...) comparison as SARGable date range",
                 false,
                 commitSingleEdit(e.origin, repl, cst::SyntaxKind::BinaryExpression)});
      }
    }

    // 4g. Phase 32: Rewrite `expr NOT IN (SELECT col FROM tbl [WHERE cond])` to NOT EXISTS
    for (const auto &stmt : compilation.model.queries) {
      if (!hasRangeOverlap(stmt.origin, cursor)) continue;
      for (const auto &e : stmt.expressions) {
        if (e.kind != ExprKind::In || e.query == 0 || e.operands.empty() ||
            upperFold(e.value).find("NOT") == std::string::npos ||
            e.origin.end <= e.origin.begin || e.origin.end > source.size() ||
            !hasRangeOverlap(e.origin, cursor)) {
          continue;
        }
        if (e.query > compilation.model.queries.size()) continue;
        const auto &subQ = compilation.model.queries[e.query - 1];
        if (subQ.distinct || !subQ.groupBy.empty() || subQ.projections.size() != 1 ||
            subQ.tables.size() != 1 || subQ.tables.front().query != 0) {
          continue;
        }
        const std::string lhsSql = sliceRange(source, stmt.expressions[e.operands[0]].origin);
        const auto &subProj = subQ.projections.front();
        if (!subProj.expression || subProj.expression >= subQ.expressions.size()) continue;
        const std::string subColSql = sliceRange(source, subQ.expressions[subProj.expression].origin);
        const auto &subTbl = subQ.tables.front();
        const std::string tblRaw = sliceRange(source, subTbl.sourceNameOrigin);
        const std::string tblAlias = !subTbl.alias.empty()
                                         ? sliceRange(source, subTbl.aliasOrigin)
                                         : std::string{};
        const std::string qual = !tblAlias.empty() ? tblAlias : tblRaw;
        if (lhsSql.empty() || subColSql.empty() || tblRaw.empty()) continue;

        std::string corrCol = subColSql;
        if (subQ.expressions[subProj.expression].name.size() == 1 && !qual.empty()) {
          corrCol = qual + "." + subColSql;
        }
        std::string fromClause = tblRaw;
        if (!tblAlias.empty()) fromClause += " " + tblAlias;
        std::string cond = corrCol + " = " + lhsSql;
        if (subQ.where != 0 && subQ.where < subQ.expressions.size()) {
          const std::string extraWhere = sliceRange(source, subQ.expressions[subQ.where].origin);
          if (!extraWhere.empty()) cond += " AND (" + extraWhere + ")";
        }
        pushFix({"fix.not_in_to_not_exists",
                 "Rewrite NOT IN subquery to NULL-safe NOT EXISTS",
                 false,
                 commitSingleEdit(e.origin,
                                  "NOT EXISTS (SELECT 1 FROM " + fromClause + " WHERE " + cond + ")")});
      }
    }

    // 4h. Phase 32: Inline single-use non-recursive CTE into consumer FROM reference
    for (const auto &stmt : compilation.model.queries) {
      if (stmt.ctes.empty() || stmt.recursiveWith) continue;
      for (std::size_t ci = 0; ci < stmt.ctes.size(); ++ci) {
        const auto &cte = stmt.ctes[ci];
        if (!cte.columns.empty() || !cte.query || cte.query > compilation.model.queries.size()) continue;
        const auto &cteQuery = compilation.model.queries[cte.query - 1];
        const std::string subSql = sliceRange(source, cteQuery.origin);
        if (subSql.empty()) continue;

        std::vector<const ModelTable *> consumers;
        for (const auto &q : compilation.model.queries) {
          for (const auto &t : q.tables) {
            if (t.query == cte.query) consumers.push_back(&t);
          }
        }
        if (consumers.size() != 1) continue;
        const ModelTable *consumer = consumers.front();
        if (consumer->sourceNameOrigin.end <= consumer->sourceNameOrigin.begin) continue;

        // Locate CTE name token strictly before CTE body origin
        std::size_t limitEnd = source.size();
        if (cteQuery.origin.end > cteQuery.origin.begin) limitEnd = std::min(limitEnd, cteQuery.origin.begin);
        std::size_t nameTokIdx = compilation.tokens.size();
        for (std::size_t ti = 0; ti < compilation.tokens.size(); ++ti) {
          const auto &tk = compilation.tokens[ti];
          if (tk.range.end > limitEnd) break;
          if (tk.range.begin < stmt.origin.begin ||
              (tk.kind != TokenKind::Word && tk.kind != TokenKind::Identifier)) {
            continue;
          }
          if (asciiSame(stripQuotes(tk.value), cte.name)) {
            nameTokIdx = ti;
            break;
          }
        }
        if (nameTokIdx >= compilation.tokens.size()) continue;
        const SourceRange cteNameRange = compilation.tokens[nameTokIdx].range;
        const bool cursorInDecl = hasRangeOverlap(cteNameRange, cursor) ||
                                  hasRangeOverlap(cteQuery.origin, cursor);
        const bool cursorInUse = hasRangeOverlap(consumer->sourceNameOrigin, cursor);
        if (!cursorInDecl && !cursorInUse) continue;

        std::size_t i = nameTokIdx + 1;
        while (i < compilation.tokens.size() && compilation.tokens[i].kind == TokenKind::Comment) ++i;
        if (i < compilation.tokens.size() && compilation.tokens[i].kind == TokenKind::Symbol &&
            compilation.tokens[i].value == "(") {
          int depth = 1;
          ++i;
          while (i < compilation.tokens.size() && depth > 0) {
            if (compilation.tokens[i].kind == TokenKind::Symbol) {
              if (compilation.tokens[i].value == "(") ++depth;
              else if (compilation.tokens[i].value == ")") --depth;
            }
            ++i;
          }
        }
        while (i < compilation.tokens.size() &&
               !(compilation.tokens[i].kind == TokenKind::Symbol && compilation.tokens[i].value == "(")) {
          ++i;
        }
        if (i >= compilation.tokens.size()) continue;
        int bodyDepth = 1;
        ++i;
        std::size_t closeTokIdx = compilation.tokens.size();
        while (i < compilation.tokens.size() && bodyDepth > 0) {
          if (compilation.tokens[i].kind == TokenKind::Symbol) {
            if (compilation.tokens[i].value == "(") ++bodyDepth;
            else if (compilation.tokens[i].value == ")") {
              --bodyDepth;
              if (bodyDepth == 0) {
                closeTokIdx = i;
                break;
              }
            }
          }
          ++i;
        }
        if (closeTokIdx >= compilation.tokens.size()) continue;

        std::optional<SourceRange> delRange;
        if (stmt.ctes.size() == 1) {
          std::size_t withPos = cteNameRange.begin;
          for (std::size_t j = nameTokIdx; j > 0;) {
            --j;
            const auto &tk = compilation.tokens[j];
            if (tk.kind == TokenKind::Symbol && tk.value == ";") break;
            if (tk.kind == TokenKind::Word && asciiSame(tk.value, "WITH")) {
              withPos = tk.range.begin;
              break;
            }
          }
          std::size_t endPos = compilation.tokens[closeTokIdx].range.end;
          while (endPos < source.size() &&
                 (source[endPos] == ' ' || source[endPos] == '\t' ||
                  source[endPos] == '\r' || source[endPos] == '\n')) {
            ++endPos;
          }
          delRange = SourceRange{withPos, endPos};
        } else if (ci + 1 < stmt.ctes.size()) {
          std::size_t j = closeTokIdx + 1;
          while (j < compilation.tokens.size() && compilation.tokens[j].kind == TokenKind::Comment) ++j;
          if (j < compilation.tokens.size() && compilation.tokens[j].kind == TokenKind::Symbol &&
              compilation.tokens[j].value == ",") {
            std::size_t endPos = compilation.tokens[j].range.end;
            while (endPos < source.size() &&
                   (source[endPos] == ' ' || source[endPos] == '\t' ||
                    source[endPos] == '\r' || source[endPos] == '\n')) {
              ++endPos;
            }
            delRange = SourceRange{cteNameRange.begin, endPos};
          }
        } else {
          for (std::size_t j = nameTokIdx; j > 0;) {
            --j;
            const auto &tk = compilation.tokens[j];
            if (tk.kind == TokenKind::Comment) continue;
            if (tk.kind == TokenKind::Symbol && tk.value == ",") {
              delRange = SourceRange{tk.range.begin, compilation.tokens[closeTokIdx].range.end};
            }
            break;
          }
        }
        if (!delRange || delRange->end > consumer->sourceNameOrigin.begin) continue;

        const std::string repRef =
            consumer->alias.empty()
                ? ("(" + subSql + ") AS " + formatIdent(dialect, cte.name))
                : ("(" + subSql + ")");
        bool queuedViaCst = false;
        cst::CstEditor cteEditor(dialect, source, getCstRoot());
        const auto stmtRed =
            cteEditor.findNodeCovering(stmt.origin, cst::SyntaxKind::Statement);
        if (auto stmtView = cst::SyntaxNodeView::cast<cst::StatementView>(stmtRed)) {
          if (auto withView = stmtView->withClause()) {
            const auto cteDefs = withView->cteDefinitions();
            for (const auto &defView : cteDefs) {
              const auto nameTok = defView.nameToken();
              if (!nameTok) continue;
              const std::string cand =
                  stripQuotes(sliceRange(source, nameTok->textRange()));
              if (!asciiSame(cand, cte.name)) continue;
              bool delQueued = false;
              if (cteDefs.size() == 1 && withView->syntax()) {
                delQueued =
                    cteEditor.removeNode(*withView->syntax(), /*trimTrailingWhitespace=*/true);
              } else if (defView.syntax()) {
                delQueued = cteEditor.removeListItem(*defView.syntax());
              }
              if (delQueued && cteEditor.replaceRange(consumer->sourceNameOrigin, repRef)) {
                auto editRes = cteEditor.commit(false);
                if (editRes.ok && !editRes.edits.empty()) {
                  pushFix({"fix.inline_cte",
                           "Inline single-use CTE '" + cte.name + "'",
                           false,
                           std::move(editRes.edits)});
                  queuedViaCst = true;
                }
              }
              break;
            }
          }
        }
        if (!queuedViaCst) {
          pushFix({"fix.inline_cte",
                   "Inline single-use CTE '" + cte.name + "'",
                   false,
                   commitBatchEdits({{*delRange, ""}, {consumer->sourceNameOrigin, repRef}})});
        }
      }
    }

    auto trimAscii = [](std::string_view sv) {
      while (!sv.empty() &&
             (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
        sv.remove_prefix(1);
      while (!sv.empty() &&
             (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
        sv.remove_suffix(1);
      return std::string(sv);
    };

    // 4h. Collapse OR equality chain (`col = v1 OR col = v2 OR col = v3`) into IN list
    for (const auto &stmt : compilation.model.queries) {
      std::vector<bool> isOrChild(stmt.expressions.size(), false);
      for (const auto &e : stmt.expressions) {
        if (e.kind == ExprKind::Binary && asciiSame(e.value, "OR") && e.operands.size() == 2) {
          for (const auto opId : e.operands) {
            if (opId < isOrChild.size())
              isOrChild[opId] = true;
          }
        }
      }
      for (std::size_t ei = 0; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (isOrChild[ei] || e.kind != ExprKind::Binary || !asciiSame(e.value, "OR") ||
            e.operands.size() != 2)
          continue;
        if (e.origin.end <= e.origin.begin || e.origin.end > source.size() ||
            !hasRangeOverlap(e.origin, cursor))
          continue;

        std::vector<const ModelExpression *> eqArms;
        auto collectOrArms = [&](auto &&self, ExprId id) -> bool {
          if (id >= stmt.expressions.size() || eqArms.size() > 32)
            return false;
          const auto &cur = stmt.expressions[id];
          if (cur.kind == ExprKind::Binary && asciiSame(cur.value, "OR") &&
              cur.operands.size() == 2) {
            return self(self, cur.operands[0]) && self(self, cur.operands[1]);
          }
          if (cur.kind == ExprKind::Binary && cur.value == "=" && cur.operands.size() == 2) {
            eqArms.push_back(&cur);
            return true;
          }
          return false;
        };
        if (!collectOrArms(collectOrArms, static_cast<ExprId>(ei)) || eqArms.size() < 3)
          continue;

        std::string commonLhs;
        std::vector<std::string> rhsItems;
        bool validChain = true;
        for (const auto *arm : eqArms) {
          const auto lhsId = arm->operands[0];
          const auto rhsId = arm->operands[1];
          if (lhsId >= stmt.expressions.size() || rhsId >= stmt.expressions.size()) {
            validChain = false;
            break;
          }
          const auto &lhsExpr = stmt.expressions[lhsId];
          const auto &rhsExpr = stmt.expressions[rhsId];
          if (lhsExpr.kind != ExprKind::Name || rhsExpr.kind == ExprKind::Null ||
              lhsExpr.origin.end <= lhsExpr.origin.begin || lhsExpr.origin.end > source.size() ||
              rhsExpr.origin.end <= rhsExpr.origin.begin || rhsExpr.origin.end > source.size()) {
            validChain = false;
            break;
          }
          const std::string lhsText = trimAscii(sliceRange(source, lhsExpr.origin));
          const std::string rhsText = trimAscii(sliceRange(source, rhsExpr.origin));
          if (lhsText.empty() || rhsText.empty()) {
            validChain = false;
            break;
          }
          if (commonLhs.empty())
            commonLhs = lhsText;
          else if (!asciiSame(commonLhs, lhsText)) {
            validChain = false;
            break;
          }
          rhsItems.push_back(rhsText);
        }
        if (!validChain || commonLhs.empty() || rhsItems.size() < 3)
          continue;

        std::string replacement = commonLhs + " IN (";
        for (std::size_t ri = 0; ri < rhsItems.size(); ++ri) {
          if (ri > 0)
            replacement += ", ";
          replacement += rhsItems[ri];
        }
        replacement += ")";
        pushFix({"fix.or_chain_to_in_list",
                 "Collapse OR chain to IN list",
                 false,
                 commitSingleEdit(e.origin, replacement)});
      }
    }

    // 4i. Simplify `CASE WHEN x IS NULL THEN fallback ELSE x END` (or IS NOT NULL) to `COALESCE(x, fallback)`
    for (const auto &stmt : compilation.model.queries) {
      for (const auto &e : stmt.expressions) {
        if (e.kind != ExprKind::Case || e.value != "searched" || e.operands.size() != 3)
          continue;
        if (e.origin.end <= e.origin.begin || e.origin.end > source.size() ||
            !hasRangeOverlap(e.origin, cursor))
          continue;
        const std::string caseText = sliceRange(source, e.origin);
        if (caseText.size() < 4 || !asciiSame(caseText.substr(0, 4), "CASE"))
          continue;

        const auto condId = e.operands[0];
        const auto thenId = e.operands[1];
        const auto elseId = e.operands[2];
        if (condId >= stmt.expressions.size() || thenId >= stmt.expressions.size() ||
            elseId >= stmt.expressions.size())
          continue;
        const auto &cond = stmt.expressions[condId];
        if (cond.kind != ExprKind::IsNull || cond.operands.size() != 1 ||
            cond.operands[0] >= stmt.expressions.size())
          continue;

        const std::string targetText =
            trimAscii(sliceRange(source, stmt.expressions[cond.operands[0]].origin));
        const std::string thenText = trimAscii(sliceRange(source, stmt.expressions[thenId].origin));
        const std::string elseText = trimAscii(sliceRange(source, stmt.expressions[elseId].origin));
        if (targetText.empty() || thenText.empty() || elseText.empty())
          continue;

        const bool isNotNull = asciiSame(cond.value, "IS NOT NULL");
        std::string fallbackText;
        if (!isNotNull && asciiSame(targetText, elseText)) {
          fallbackText = thenText;
        } else if (isNotNull && asciiSame(targetText, thenText)) {
          fallbackText = elseText;
        } else {
          continue;
        }

        pushFix({"fix.case_is_null_to_coalesce",
                 "Convert CASE IS NULL check to COALESCE",
                 false,
                 commitSingleEdit(e.origin, "COALESCE(" + targetText + ", " + fallbackText + ")")});
      }
    }

    // 4j. Convert `SELECT DISTINCT ...` (no GROUP BY / HAVING / aggregates / *) to `SELECT ... GROUP BY ...`
    for (const auto &stmt : compilation.model.queries) {
      if (stmt.kind != StatementKind::Select || !stmt.distinct ||
          !stmt.distinctOn.empty() || !stmt.groupBy.empty() || !stmt.groupingSets.empty() ||
          stmt.having != 0 || stmt.projections.empty() ||
          stmt.origin.end <= stmt.origin.begin || stmt.origin.end > source.size() ||
          !hasRangeOverlap(stmt.origin, cursor))
        continue;

      std::function<bool(ExprId)> hasStarOrAggregate = [&](ExprId id) -> bool {
        if (id >= stmt.expressions.size())
          return true;
        const auto &expr = stmt.expressions[id];
        if (expr.kind == ExprKind::Star || expr.kind == ExprKind::Window)
          return true;
        if (expr.kind == ExprKind::Call && !expr.name.empty()) {
          const std::string up = upperFold(expr.name.back());
          if (up == "COUNT" || up == "SUM" || up == "AVG" || up == "MIN" || up == "MAX")
            return true;
        }
        for (const auto opId : expr.operands) {
          if (hasStarOrAggregate(opId))
            return true;
        }
        return false;
      };

      bool allSimple = true;
      std::vector<std::string> groupExprs;
      for (const auto &proj : stmt.projections) {
        if (proj.expression >= stmt.expressions.size() || hasStarOrAggregate(proj.expression)) {
          allSimple = false;
          break;
        }
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.origin.end <= pe.origin.begin || pe.origin.end > source.size()) {
          allSimple = false;
          break;
        }
        const std::string text = trimAscii(sliceRange(source, pe.origin));
        if (text.empty()) {
          allSimple = false;
          break;
        }
        groupExprs.push_back(text);
      }
      if (!allSimple || groupExprs.empty())
        continue;

      std::optional<SourceRange> distinctDelRange;
      for (std::size_t ti = 0; ti < compilation.tokens.size(); ++ti) {
        const auto &tk = compilation.tokens[ti];
        if (tk.range.begin < stmt.origin.begin || tk.range.end > stmt.origin.end)
          continue;
        if (tk.kind == TokenKind::Word && asciiSame(tk.value, "DISTINCT")) {
          std::size_t delEnd = tk.range.end;
          if (delEnd < source.size() && (source[delEnd] == ' ' || source[delEnd] == '\t'))
            ++delEnd;
          distinctDelRange = SourceRange{tk.range.begin, delEnd};
          break;
        }
      }
      const auto groupIns = findGroupByInsertPoint(compilation, stmt);
      if (!distinctDelRange || !groupIns || *groupIns < distinctDelRange->end)
        continue;

      std::string groupClause = " GROUP BY ";
      for (std::size_t gi = 0; gi < groupExprs.size(); ++gi) {
        if (gi > 0)
          groupClause += ", ";
        groupClause += groupExprs[gi];
      }
      pushFix({"fix.distinct_to_group_by",
               "Convert SELECT DISTINCT to GROUP BY",
               false,
               commitBatchEdits({{*distinctDelRange, ""}, {{*groupIns, *groupIns}, groupClause}})});
    }
  }

  if (cursor != std::string::npos && !source.empty()) {
    RefactoringRequest req;
    req.dialect = dialect;
    req.extension = compilation.options.extension;
    req.source = source;
    req.selection = {cursor, cursor};
    for (const auto &plan : discoverRefactorings(req, catalog, nullptr, names)) {
      if (!plan.safeToApply || plan.fileEdits.empty() || plan.fileEdits.front().edits.empty())
        continue;
      if (plan.kind == RefactoringKind::SafeRenameSymbol) continue;
      pushFix({plan.id, plan.title, false, plan.fileEdits.front().edits});
    }
  }

  if (!compilation.syntaxValid || !compilation.diagnostics.empty()) {
    std::size_t errCount = 0;
    for (const auto &d : compilation.diagnostics) {
      if (d.severity == DiagnosticSeverity::Error) ++errCount;
    }
    std::size_t probed = 0;
    for (const auto &d : compilation.diagnostics) {
      if (d.severity != DiagnosticSeverity::Error || probed >= 2) continue;
      ++probed;
      for (auto &fix : suggestLocalSyntaxRepairs(dialect, source, compilation.tokens, d,
                                                 errCount, compilation.options, catalog, names)) {
        pushFix(std::move(fix));
      }
    }
  }

  return fixes;
}

} // namespace quesail::sql::compiler
