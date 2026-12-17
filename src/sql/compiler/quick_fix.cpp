#include "quesail/sql/compiler/quick_fix.hpp"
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

bool needsQuotingForFix(std::string_view name) {
  if (name.empty()) return false;
  const unsigned char c0 = static_cast<unsigned char>(name.front());
  if (!std::isalpha(c0) && c0 != '_') return true;
  for (std::size_t i = 1; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (!std::isalnum(c) && c != '_') return true;
  }
  return false;
}

std::string formatIdent(Dialect d, const std::string &name) {
  if (!needsQuotingForFix(name)) return name;
  if (d == Dialect::MySQL || d == Dialect::MariaDB || d == Dialect::TiDB ||
      d == Dialect::SparkSql || d == Dialect::GoogleSql)
    return "`" + name + "`";
  if (d == Dialect::SQLServer || d == Dialect::Access) return "[" + name + "]";
  return "\"" + name + "\"";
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
                 std::move(fullwidthEdits)});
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
                 {{diag.range, formatIdent(dialect, cand)}}});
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
                 {{diag.range, formatIdent(dialect, cand)}}});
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
                 {{diag.range, qualified}}});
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
        if (!stmt->groupBy.empty()) {
          const auto lastGroupId = stmt->groupBy.back();
          if (lastGroupId < stmt->expressions.size()) {
            const auto endPos = stmt->expressions[lastGroupId].origin.end;
            if (endPos <= source.size()) {
              pushFix({"fix.add_group_by",
                       "Add '" + colExpr + "' to GROUP BY",
                       true,
                       {{{endPos, endPos}, ", " + colExpr}}});
            }
          }
        } else if (const auto ins = findGroupByInsertPoint(compilation, *stmt)) {
          pushFix({"fix.add_group_by",
                   "Add GROUP BY " + colExpr,
                   true,
                   {{{*ins, *ins}, " GROUP BY " + colExpr}}});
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
                 {{diag.range, formatIdent(dialect, candidate)}}});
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
               {{expr.origin, replacement}}});
    }
  }

  return fixes;
}

} // namespace quesail::sql::compiler
