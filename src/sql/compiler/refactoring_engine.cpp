#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/refactoring_migration.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <sstream>

namespace quesail::sql::compiler {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string trimAscii(std::string_view s) {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front())))
    s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back())))
    s.remove_suffix(1);
  return std::string(s);
}

std::string unquoteName(std::string_view s) {
  const std::string trimmed = trimAscii(s);
  if (trimmed.size() >= 2) {
    const char a = trimmed.front(), b = trimmed.back();
    if ((a == '"' && b == '"') || (a == '`' && b == '`') || (a == '[' && b == ']'))
      return trimmed.substr(1, trimmed.size() - 2);
  }
  return trimmed;
}

std::string applyTextEdits(const std::string &source, const std::vector<TextEdit> &edits) {
  std::vector<TextEdit> sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const TextEdit &a, const TextEdit &b) {
    if (a.range.begin != b.range.begin) return a.range.begin > b.range.begin;
    return a.range.end > b.range.end;
  });
  std::string out = source;
  for (const auto &ed : sorted) {
    if (ed.range.begin <= ed.range.end && ed.range.end <= out.size())
      out.replace(ed.range.begin, ed.range.end - ed.range.begin, ed.replacement);
  }
  return out;
}

std::shared_ptr<const cst::RedNode> enclosingStatementNode(const std::shared_ptr<const cst::RedNode> &node) {
  for (auto cur = node; cur; cur = cur->parentNode()) {
    if (cur->kind() == cst::SyntaxKind::Statement) return cur;
  }
  return nullptr;
}

std::shared_ptr<const cst::RedNode> findSmallestNodeAt(const std::shared_ptr<const cst::RedNode> &root,
                                                       SourceRange sel,
                                                       cst::SyntaxKind wanted) {
  if (!root) return nullptr;
  auto leaf = root->deepestNodeAt(sel.begin);
  std::shared_ptr<const cst::RedNode> best;
  for (auto cur = leaf; cur; cur = cur->parentNode()) {
    if (cur->kind() == wanted) {
      const auto r = cur->textRange();
      if (r.begin <= sel.begin && (sel.end == 0 || sel.end <= r.end)) {
        best = cur;
        break;
      }
    }
  }
  if (best) return best;
  // Fallback DFS for explicit selection span matching
  std::vector<std::shared_ptr<const cst::RedNode>> stack{root};
  std::size_t bestWidth = std::size_t(-1);
  while (!stack.empty()) {
    auto cur = std::move(stack.back());
    stack.pop_back();
    if (cur->kind() == wanted) {
      const auto r = cur->textRange();
      const bool touches = (sel.end > sel.begin)
                               ? (r.begin <= sel.begin && sel.end <= r.end)
                               : (r.begin <= sel.begin && sel.begin <= r.end);
      if (touches && (r.end - r.begin) < bestWidth) {
        bestWidth = r.end - r.begin;
        best = cur;
      }
    }
    for (const auto &ch : cur->children())
      stack.push_back(ch);
  }
  return best;
}

std::string stripParens(std::string_view text) {
  std::string t = trimAscii(text);
  if (t.size() >= 2 && t.front() == '(' && t.back() == ')')
    return trimAscii(std::string_view(t).substr(1, t.size() - 2));
  return t;
}

RefactoringPlan makeBasePlan(RefactoringKind kind, std::string id, std::string title) {
  RefactoringPlan plan;
  plan.kind = kind;
  plan.id = std::move(id);
  plan.title = std::move(title);
  return plan;
}

LanguageOptions makeLanguageOptions(const RefactoringRequest &request) {
  LanguageOptions opts;
  opts.extension = request.extension;
  return opts;
}

RefactoringPlan planExtractCte(const RefactoringRequest &request,
                               const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::ExtractCte, "refactor.extract_cte",
                           "Extract subquery to CTE");
  const auto root = cpo.cst.redRoot();
  if (!root) return plan;

  auto subq = findSmallestNodeAt(root, request.selection, cst::SyntaxKind::SubqueryExpression);
  if (!subq) {
    auto pg = findSmallestNodeAt(root, request.selection, cst::SyntaxKind::ParenthesizedGroup);
    if (pg) {
      const std::string inner = upperAscii(stripParens(pg->toText()));
      if (inner.rfind("SELECT", 0) == 0 || inner.rfind("WITH", 0) == 0)
        subq = pg;
    }
  }
  if (!subq) return plan;

  // Walk to outermost Query Statement in the current script statement so WITH sits at query root.
  std::shared_ptr<const cst::RedNode> rootStmt;
  for (auto p = subq->parentNode(); p; p = p->parentNode()) {
    if (p->kind() == cst::SyntaxKind::Statement)
      rootStmt = p;
  }
  if (!rootStmt) return plan;

  cst::StatementView stmtView(rootStmt);
  const auto selectOpt = stmtView.selectClause();
  const auto withOpt = stmtView.withClause();
  if (!selectOpt && !withOpt) return plan;

  const std::string cteName = request.newName.empty() ? "extracted_cte" : trimAscii(request.newName);
  const std::string subBody = stripParens(subq->toText());
  if (subBody.empty()) return plan;

  plan.applicable = true;
  if (withOpt) {
    for (const auto &cte : withOpt->cteDefinitions()) {
      if (const auto nt = cte.nameToken()) {
        if (upperAscii(unquoteName(nt->toText())) == upperAscii(cteName)) {
          plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                    "refactor.cte_name_collision",
                                    "CTE name '" + cteName + "' already exists in WITH clause",
                                    nt->textRange(), request.uri});
        }
      }
    }
  }

  bool inFromOrJoin = false;
  for (auto p = subq->parentNode(); p && p != rootStmt; p = p->parentNode()) {
    if (p->kind() == cst::SyntaxKind::FromClause || p->kind() == cst::SyntaxKind::JoinClause) {
      inFromOrJoin = true;
      break;
    }
    if (p->kind() == cst::SyntaxKind::WhereClause || p->kind() == cst::SyntaxKind::SelectClause ||
        p->kind() == cst::SyntaxKind::HavingClause) {
      break;
    }
  }

  cst::CstEditor editor(request.dialect, request.source, root, makeLanguageOptions(request));
  if (withOpt) {
    const auto ctesVec = withOpt->cteDefinitions();
    if (!ctesVec.empty()) {
      const auto &lastCte = ctesVec.back();
      editor.insertAfter(*lastCte.syntax(), ",\n" + cteName + " AS (\n  " + subBody + "\n)");
    } else if (selectOpt && selectOpt->selectToken()) {
      editor.insertBefore(*selectOpt->selectToken(),
                          "WITH " + cteName + " AS (\n  " + subBody + "\n)\n", true);
    } else {
      return plan;
    }
  } else if (selectOpt && selectOpt->selectToken()) {
    editor.insertBefore(*selectOpt->selectToken(),
                        "WITH " + cteName + " AS (\n  " + subBody + "\n)\n", true);
  } else {
    return plan;
  }

  const std::string replacement =
      inFromOrJoin ? cteName : ("(SELECT * FROM " + cteName + ")");
  editor.replaceNode(*subq, replacement);

  auto committed = editor.commit(false);
  if (!committed.ok) return plan;
  plan.safeToApply = std::none_of(plan.conflicts.begin(), plan.conflicts.end(), [](const auto &c) {
    return c.severity == RefactoringConflictSeverity::Blocking;
  });
  plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source, std::move(committed.newText)});
  return plan;
}

RefactoringPlan planInlineCte(const RefactoringRequest &request,
                              const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::InlineCte, "refactor.inline_cte",
                           "Inline CTE definition");
  const auto root = cpo.cst.redRoot();
  if (!root || !cpo.compilation) return plan;

  const auto leaf = root->deepestTokenAt(request.selection.begin);
  const auto stmtNode = enclosingStatementNode(leaf);
  if (!stmtNode) return plan;
  cst::StatementView stmtView(stmtNode);
  const auto withOpt = stmtView.withClause();
  if (!withOpt) return plan;

  const auto ctes = withOpt->cteDefinitions();
  if (ctes.empty()) return plan;

  std::optional<cst::CteDefinitionView> targetCte;
  std::string targetWord;
  if (auto cteNode = findSmallestNodeAt(stmtNode, request.selection, cst::SyntaxKind::CteDefinition)) {
    targetCte = cst::CteDefinitionView(cteNode);
    if (const auto nt = targetCte->nameToken())
      targetWord = unquoteName(nt->toText());
  } else if (leaf && leaf->token) {
    targetWord = unquoteName(leaf->token->value);
    for (const auto &c : ctes) {
      if (c.nameToken() && upperAscii(unquoteName(c.nameToken()->toText())) == upperAscii(targetWord)) {
        targetCte = c;
        break;
      }
    }
  }
  if (!targetCte || !targetCte->nameToken() || !targetCte->subquery()) return plan;

  const std::string cteName = unquoteName(targetCte->nameToken()->toText());
  const std::string cteFold = upperAscii(cteName);
  const std::string bodySql = stripParens(targetCte->subquery()->toText());
  if (bodySql.empty()) return plan;

  plan.applicable = true;

  // Detect recursion inside CTE definition body
  const auto defRange = targetCte->textRange();
  const auto stmtRange = stmtView.textRange();
  for (const auto &tok : cpo.compilation->tokens) {
    if (tok.range.begin <= targetCte->nameToken()->textRange().end || tok.range.end > defRange.end)
      continue;
    if ((tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier) &&
        upperAscii(unquoteName(tok.value)) == cteFold) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                "refactor.recursive_cte",
                                "Cannot inline self-referencing recursive CTE '" + cteName + "'",
                                tok.range, request.uri});
      break;
    }
  }

  // Find all reference tokens in the statement after this CTE definition (not column qualifiers unless table ref)
  std::vector<std::size_t> refTokenIndices;
  const auto &tokens = cpo.compilation->tokens;
  for (std::size_t ti = 0; ti < tokens.size(); ++ti) {
    const auto &tok = tokens[ti];
    if (tok.range.begin <= defRange.end || tok.range.end > stmtRange.end) continue;
    if (tok.kind != TokenKind::Word && tok.kind != TokenKind::Identifier) continue;
    if (upperAscii(unquoteName(tok.value)) != cteFold) continue;
    // Skip `cte.col` qualifier references — we only replace relation references in FROM/JOIN or WITH body
    if (ti + 1 < tokens.size() && tokens[ti + 1].kind == TokenKind::Symbol && tokens[ti + 1].value == ".")
      continue;
    refTokenIndices.push_back(ti);
  }

  if (refTokenIndices.size() > 1) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                              "refactor.cte_multiple_uses",
                              "CTE '" + cteName + "' is referenced " +
                                  std::to_string(refTokenIndices.size()) +
                                  " times; inlining will duplicate the subquery",
                              defRange, request.uri});
  } else if (refTokenIndices.empty()) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                              "refactor.cte_unused",
                              "CTE '" + cteName + "' is unused and will be removed",
                              defRange, request.uri});
  }

  cst::CstEditor editor(request.dialect, request.source, root, makeLanguageOptions(request));
  if (ctes.size() == 1) {
    editor.removeNode(*withOpt->syntax(), true);
  } else {
    editor.removeListItem(*targetCte->syntax());
  }

  auto isClauseBoundaryWord = [](std::string_view w) {
    const std::string up = upperAscii(w);
    return up == "WHERE" || up == "JOIN" || up == "INNER" || up == "LEFT" || up == "RIGHT" ||
           up == "FULL" || up == "CROSS" || up == "ON" || up == "USING" || up == "GROUP" ||
           up == "HAVING" || up == "ORDER" || up == "LIMIT" || up == "OFFSET" || up == "UNION" ||
           up == "INTERSECT" || up == "EXCEPT";
  };

  for (const auto ti : refTokenIndices) {
    bool hasExplicitAlias = false;
    if (ti + 1 < tokens.size()) {
      const auto &nextTok = tokens[ti + 1];
      if (nextTok.kind == TokenKind::Word) {
        if (upperAscii(nextTok.value) == "AS" || !isClauseBoundaryWord(nextTok.value))
          hasExplicitAlias = true;
      } else if (nextTok.kind == TokenKind::Identifier) {
        hasExplicitAlias = true;
      }
    }
    const std::string replacement =
        hasExplicitAlias ? ("(" + bodySql + ")") : ("(" + bodySql + ") AS " + cteName);
    editor.replaceRange(tokens[ti].range, replacement);
  }

  auto committed = editor.commit(false);
  if (!committed.ok) return plan;
  plan.safeToApply = std::none_of(plan.conflicts.begin(), plan.conflicts.end(), [](const auto &c) {
    return c.severity == RefactoringConflictSeverity::Blocking;
  });
  plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source, std::move(committed.newText)});
  return plan;
}

RefactoringPlan planQualifyColumns(const RefactoringRequest &request,
                                   const cst::MainParserCstOutput &cpo,
                                   const CatalogSnapshot *catalog,
                                   const NameResolutionContext &names) {
  auto plan = makeBasePlan(RefactoringKind::QualifyColumns, "refactor.qualify_columns",
                           "Qualify all columns with table aliases");
  if (!cpo.compilation || cpo.compilation->model.empty()) return plan;

  const ModelStatement *stmt = nullptr;
  std::size_t bestSpan = std::size_t(-1);
  for (const auto &q : cpo.compilation->model.queries) {
    if (q.origin.begin <= request.selection.begin && request.selection.begin <= q.origin.end) {
      if ((q.origin.end - q.origin.begin) < bestSpan) {
        bestSpan = q.origin.end - q.origin.begin;
        stmt = &q;
      }
    }
  }
  if (!stmt && !cpo.compilation->model.queries.empty())
    stmt = &cpo.compilation->model.queries.front();
  if (!stmt || stmt->tables.empty()) return plan;

  std::map<std::string, std::set<std::string>> colOwners;
  std::vector<std::string> tableQualifiers;
  for (const auto &tbl : stmt->tables) {
    std::string qual = !tbl.alias.empty() ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : "");
    if (qual.empty()) continue;
    tableQualifiers.push_back(qual);
    std::shared_ptr<const TableDefinition> def = tbl.definition;
    if (!def && catalog && !tbl.name.empty()) {
      if (auto found = catalog->findTable(names, tbl.name))
        def = std::make_shared<const TableDefinition>(std::move(*found));
    }
    if (def) {
      for (const auto &c : def->columns)
        colOwners[upperAscii(c.name)].insert(qual);
    }
  }

  std::set<std::string> projectionAliases;
  for (const auto &p : stmt->projections) {
    if (!p.alias.empty()) projectionAliases.insert(upperAscii(p.alias));
  }

  std::vector<TextEdit> edits;
  std::set<std::pair<std::size_t, std::size_t>> seenRanges;
  for (const auto &ex : stmt->expressions) {
    if (!isModelNameExpr(ex) || ex.name.size() != 1) continue;
    if (ex.origin.end <= ex.origin.begin || ex.origin.end > request.source.size()) continue;
    if (!seenRanges.insert({ex.origin.begin, ex.origin.end}).second) continue;

    const std::string raw = request.source.substr(ex.origin.begin, ex.origin.end - ex.origin.begin);
    const std::string folded = upperAscii(unquoteName(raw));
    if (projectionAliases.count(folded) && ex.origin.begin >= stmt->origin.begin) {
      // Skip bare projection alias references inside ORDER BY when unambiguous unless bound to table
      if (!ex.binding) continue;
    }

    std::string owner;
    if (ex.binding && ex.binding->table < stmt->tables.size()) {
      const auto &t = stmt->tables[ex.binding->table];
      owner = !t.alias.empty() ? t.alias : (!t.name.empty() ? t.name.back() : "");
    } else {
      const auto it = colOwners.find(folded);
      if (it != colOwners.end()) {
        if (it->second.size() == 1) {
          owner = *it->second.begin();
        } else if (it->second.size() > 1) {
          plan.applicable = true;
          plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                    "refactor.ambiguous_column",
                                    "Column '" + raw + "' matches multiple joined tables and cannot be qualified unambiguously",
                                    ex.origin, request.uri});
          continue;
        }
      } else if (tableQualifiers.size() == 1) {
        owner = tableQualifiers.front();
      }
    }
    if (!owner.empty()) {
      edits.push_back({ex.origin, owner + "." + raw});
    }
  }

  if (edits.empty() && plan.conflicts.empty()) return plan;
  plan.applicable = true;
  plan.safeToApply = std::none_of(plan.conflicts.begin(), plan.conflicts.end(), [](const auto &c) {
    return c.severity == RefactoringConflictSeverity::Blocking;
  });
  if (!edits.empty()) {
    std::string previewAfter = applyTextEdits(request.source, edits);
    plan.fileEdits.push_back({request.uri, std::move(edits), request.source, std::move(previewAfter)});
  }
  return plan;
}

std::vector<std::string> splitTopLevelAnd(std::string_view expr) {
  std::vector<std::string> parts;
  std::size_t depth = 0;
  bool inSq = false, inDq = false;
  std::size_t start = 0;
  for (std::size_t i = 0; i < expr.size(); ++i) {
    const char c = expr[i];
    if (c == '\'' && !inDq) { inSq = !inSq; continue; }
    if (c == '"' && !inSq) { inDq = !inDq; continue; }
    if (inSq || inDq) continue;
    if (c == '(') { ++depth; continue; }
    if (c == ')' && depth > 0) { --depth; continue; }
    if (depth == 0 && i + 5 <= expr.size()) {
      const bool leftSpace = i == 0 || std::isspace(static_cast<unsigned char>(expr[i - 1]));
      if (leftSpace && upperAscii(expr.substr(i, 3)) == "AND" &&
          (i + 3 == expr.size() || std::isspace(static_cast<unsigned char>(expr[i + 3])))) {
        parts.push_back(trimAscii(expr.substr(start, i - start)));
        i += 3;
        start = i;
      }
    }
  }
  if (start < expr.size()) parts.push_back(trimAscii(expr.substr(start)));
  return parts;
}

struct ParsedJoinEq {
  std::string leftAlias;
  std::string rightAlias;
  std::string normalizedPredicate;
  bool leftOuterPlus = false;
  bool rightOuterPlus = false;
};

std::optional<ParsedJoinEq> parseJoinEqualityPredicate(std::string_view pred) {
  const auto eqPos = pred.find('=');
  if (eqPos == std::string::npos || pred.find("<=") != std::string::npos ||
      pred.find(">=") != std::string::npos || pred.find("!=") != std::string::npos ||
      pred.find("<>") != std::string::npos)
    return std::nullopt;
  std::string lhs = trimAscii(pred.substr(0, eqPos));
  std::string rhs = trimAscii(pred.substr(eqPos + 1));
  if (lhs.empty() || rhs.empty()) return std::nullopt;
  auto stripOraclePlus = [](std::string &side) {
    const std::string t = trimAscii(side);
    if (t.size() >= 3 && t.substr(t.size() - 3) == "(+)") {
      side = trimAscii(std::string_view(t).substr(0, t.size() - 3));
      return true;
    }
    return false;
  };
  const bool lPlus = stripOraclePlus(lhs);
  const bool rPlus = stripOraclePlus(rhs);
  const auto lDot = lhs.rfind('.');
  const auto rDot = rhs.rfind('.');
  if (lDot == std::string::npos || rDot == std::string::npos) return std::nullopt;
  const std::string lAlias = unquoteName(lhs.substr(0, lDot));
  const std::string rAlias = unquoteName(rhs.substr(0, rDot));
  if (lAlias.empty() || rAlias.empty() || upperAscii(lAlias) == upperAscii(rAlias))
    return std::nullopt;
  return ParsedJoinEq{lAlias, rAlias, lhs + " = " + rhs, lPlus, rPlus};
}

RefactoringPlan planImplicitJoinToExplicitJoin(const RefactoringRequest &request,
                                               const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::ImplicitJoinToExplicitJoin,
                           "refactor.implicit_join_to_explicit",
                           "Convert comma join to explicit JOIN ... ON");
  const auto root = cpo.cst.redRoot();
  if (!root || !cpo.compilation) return plan;

  const auto leaf = root->deepestNodeAt(request.selection.begin);
  const auto stmtNode = enclosingStatementNode(leaf);
  if (!stmtNode) return plan;
  cst::StatementView stmtView(stmtNode);
  const auto fromOpt = stmtView.fromClause();
  if (!fromOpt || fromOpt->commaTokens().empty()) return plan;

  // Extract comma-separated FROM items cleanly (requires no mixed explicit JOINs for now)
  if (!fromOpt->joins().empty()) return plan;
  const auto fromRange = fromOpt->textRange();
  const auto fromTokRange = fromOpt->fromToken() ? fromOpt->fromToken()->textRange() : SourceRange{};
  if (fromTokRange.end == 0 || fromTokRange.end > fromRange.end) return plan;
  const std::string itemsText = trimAscii(request.source.substr(fromTokRange.end, fromRange.end - fromTokRange.end));

  std::vector<std::string> tables;
  {
    std::size_t depth = 0, start = 0;
    bool inSq = false, inDq = false;
    for (std::size_t i = 0; i < itemsText.size(); ++i) {
      const char c = itemsText[i];
      if (c == '\'' && !inDq) { inSq = !inSq; continue; }
      if (c == '"' && !inSq) { inDq = !inDq; continue; }
      if (inSq || inDq) continue;
      if (c == '(') ++depth;
      else if (c == ')' && depth > 0) --depth;
      else if (c == ',' && depth == 0) {
        tables.push_back(trimAscii(std::string_view(itemsText).substr(start, i - start)));
        start = i + 1;
      }
    }
    if (start < itemsText.size())
      tables.push_back(trimAscii(std::string_view(itemsText).substr(start)));
  }
  if (tables.size() < 2) return plan;

  auto aliasOfItem = [](std::string_view item) -> std::string {
    std::string t = trimAscii(item);
    // Split tokens at spaces outside quotes: last word is alias (or single table name)
    std::vector<std::string> words;
    std::size_t i = 0;
    while (i < t.size()) {
      while (i < t.size() && std::isspace(static_cast<unsigned char>(t[i]))) ++i;
      if (i >= t.size()) break;
      const std::size_t start = i;
      if (t[i] == '"' || t[i] == '`' || t[i] == '[') {
        const char endCh = t[i] == '[' ? ']' : t[i];
        ++i;
        while (i < t.size() && t[i] != endCh) ++i;
        if (i < t.size()) ++i;
      } else {
        while (i < t.size() && !std::isspace(static_cast<unsigned char>(t[i])) && t[i] != '.') ++i;
        while (i < t.size() && t[i] == '.') {
          ++i;
          while (i < t.size() && !std::isspace(static_cast<unsigned char>(t[i]))) ++i;
        }
      }
      words.push_back(t.substr(start, i - start));
    }
    if (words.empty()) return {};
    std::string last = unquoteName(words.back());
    if (words.size() == 1) {
      const auto dot = last.rfind('.');
      if (dot != std::string::npos) return unquoteName(last.substr(dot + 1));
    }
    return last;
  };

  std::vector<std::string> tableAliases;
  for (const auto &t : tables) tableAliases.push_back(upperAscii(aliasOfItem(t)));

  plan.applicable = true;

  std::vector<std::string> filterPreds;
  std::vector<ParsedJoinEq> joinPreds;
  const auto whereOpt = stmtView.whereClause();
  if (whereOpt && whereOpt->whereToken()) {
    const auto wr = whereOpt->textRange();
    const auto wtr = whereOpt->whereToken()->textRange();
    if (wtr.end <= wr.end) {
      const std::string wBody = trimAscii(request.source.substr(wtr.end, wr.end - wtr.end));
      for (const auto &conj : splitTopLevelAnd(wBody)) {
        if (auto parsed = parseJoinEqualityPredicate(conj)) {
          joinPreds.push_back(std::move(*parsed));
        } else if (!conj.empty()) {
          filterPreds.push_back(conj);
        }
      }
    }
  }

  std::ostringstream joinedFrom;
  joinedFrom << "FROM " << tables[0];
  std::set<std::string> boundAliases{tableAliases[0]};
  std::vector<bool> usedPred(joinPreds.size(), false);
  bool missingPredicate = false;

  for (std::size_t ti = 1; ti < tables.size(); ++ti) {
    const std::string &curAlias = tableAliases[ti];
    std::vector<std::string> onTerms;
    std::string joinKw = "INNER JOIN";
    for (std::size_t pi = 0; pi < joinPreds.size(); ++pi) {
      if (usedPred[pi]) continue;
      const auto &jp = joinPreds[pi];
      const std::string la = upperAscii(jp.leftAlias);
      const std::string ra = upperAscii(jp.rightAlias);
      if ((la == curAlias && boundAliases.count(ra)) || (ra == curAlias && boundAliases.count(la))) {
        usedPred[pi] = true;
        onTerms.push_back(jp.normalizedPredicate);
        if ((la == curAlias && jp.leftOuterPlus) || (ra == curAlias && jp.rightOuterPlus))
          joinKw = "LEFT JOIN";
        else if ((ra == curAlias && jp.leftOuterPlus) || (la == curAlias && jp.rightOuterPlus))
          joinKw = "RIGHT JOIN";
      }
    }
    if (onTerms.empty()) {
      missingPredicate = true;
      break;
    }
    boundAliases.insert(curAlias);
    joinedFrom << "\n" << joinKw << " " << tables[ti] << " ON ";
    for (std::size_t oi = 0; oi < onTerms.size(); ++oi) {
      if (oi) joinedFrom << " AND ";
      joinedFrom << onTerms[oi];
    }
  }

  if (missingPredicate) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                              "refactor.cross_join_no_predicate",
                              "No equality join predicate found in WHERE for comma-joined table",
                              fromRange, request.uri});
    return plan;
  }

  for (std::size_t pi = 0; pi < joinPreds.size(); ++pi) {
    if (!usedPred[pi]) filterPreds.push_back(joinPreds[pi].normalizedPredicate);
  }

  cst::CstEditor editor(request.dialect, request.source, root, makeLanguageOptions(request));
  editor.replaceNode(*fromOpt->syntax(), joinedFrom.str());
  if (whereOpt) {
    if (filterPreds.empty()) {
      editor.removeNode(*whereOpt->syntax(), true);
    } else {
      std::ostringstream rebuiltWhere;
      rebuiltWhere << "WHERE ";
      for (std::size_t fi = 0; fi < filterPreds.size(); ++fi) {
        if (fi) rebuiltWhere << " AND ";
        rebuiltWhere << filterPreds[fi];
      }
      editor.replaceNode(*whereOpt->syntax(), rebuiltWhere.str());
    }
  }

  auto committed = editor.commit(false);
  if (!committed.ok) return plan;
  plan.safeToApply = true;
  plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source, std::move(committed.newText)});
  return plan;
}

RefactoringPlan planInToExists(const RefactoringRequest &request,
                               const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::InToExists, "refactor.in_to_exists",
                           "Convert IN (SELECT ...) to EXISTS");
  if (!cpo.compilation) return plan;

  const auto root = cpo.cst.redRoot();
  const auto &tokens = cpo.compilation->tokens;
  const std::size_t pos = request.selection.begin;

  // Locate `[lhs] [NOT] IN ( SELECT ... )` enclosing or nearest cursor
  std::optional<std::size_t> inIdx, openParenIdx, closeParenIdx;
  bool isNotIn = false;
  for (std::size_t i = 1; i + 4 < tokens.size(); ++i) {
    if (tokens[i].kind != TokenKind::Word || upperAscii(tokens[i].value) != "IN") continue;
    if (tokens[i + 1].kind != TokenKind::Symbol || tokens[i + 1].value != "(") continue;
    std::size_t firstInner = i + 2;
    while (firstInner < tokens.size() && tokens[firstInner].kind == TokenKind::Comment) ++firstInner;
    if (firstInner >= tokens.size() || tokens[firstInner].kind != TokenKind::Word ||
        upperAscii(tokens[firstInner].value) != "SELECT")
      continue;
    std::size_t depth = 1;
    std::size_t closeIdx = i + 2;
    while (closeIdx < tokens.size() && depth > 0) {
      if (tokens[closeIdx].kind == TokenKind::Symbol) {
        if (tokens[closeIdx].value == "(") ++depth;
        else if (tokens[closeIdx].value == ")") --depth;
      }
      if (depth == 0) break;
      ++closeIdx;
    }
    if (closeIdx >= tokens.size()) continue;
    const std::size_t lhsStart = (i >= 2 && tokens[i - 1].kind == TokenKind::Word &&
                                  upperAscii(tokens[i - 1].value) == "NOT")
                                     ? (i - 2)
                                     : (i - 1);
    // Walk back across qualified lhs like `c.customer_id`
    std::size_t spanBeginIdx = lhsStart;
    while (spanBeginIdx >= 2 && tokens[spanBeginIdx - 1].kind == TokenKind::Symbol &&
           tokens[spanBeginIdx - 1].value == ".") {
      spanBeginIdx -= 2;
    }
    if (tokens[spanBeginIdx].range.begin <= pos && pos <= tokens[closeIdx].range.end) {
      inIdx = i;
      openParenIdx = i + 1;
      closeParenIdx = closeIdx;
      isNotIn = (i >= 1 && tokens[i - 1].kind == TokenKind::Word &&
                 upperAscii(tokens[i - 1].value) == "NOT");
      break;
    }
  }
  if (!inIdx || !openParenIdx || !closeParenIdx) return plan;

  std::size_t lhsTokenEnd = isNotIn ? (*inIdx - 1) : *inIdx;
  std::size_t lhsTokenBegin = lhsTokenEnd - 1;
  while (lhsTokenBegin >= 2 && tokens[lhsTokenBegin - 1].kind == TokenKind::Symbol &&
         tokens[lhsTokenBegin - 1].value == ".") {
    lhsTokenBegin -= 2;
  }
  const SourceRange fullRange{tokens[lhsTokenBegin].range.begin, tokens[*closeParenIdx].range.end};
  const std::string lhsText = trimAscii(request.source.substr(
      tokens[lhsTokenBegin].range.begin, tokens[lhsTokenEnd - 1].range.end - tokens[lhsTokenBegin].range.begin));
  const std::string subBody = trimAscii(request.source.substr(
      tokens[*openParenIdx].range.end, tokens[*closeParenIdx].range.begin - tokens[*openParenIdx].range.end));

  // Extract single projection from subquery `SELECT <proj> FROM <rest>`
  const std::string upSub = upperAscii(subBody);
  const std::size_t fromPos = upSub.find(" FROM ");
  if (fromPos == std::string::npos || upSub.rfind("SELECT ", 0) != 0) return plan;
  const std::string projText = trimAscii(subBody.substr(7, fromPos - 7));
  if (projText.empty() || projText.find(',') != std::string::npos || projText == "*") return plan;

  plan.applicable = true;
  if (isNotIn) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                              "refactor.not_in_null_semantics",
                              "NOT IN returns UNKNOWN if the subquery produces NULL, whereas NOT EXISTS treats NULL rows cleanly",
                              fullRange, request.uri});
  }

  const std::string restAfterSelect = trimAscii(subBody.substr(fromPos + 1));
  const std::string upRest = upperAscii(restAfterSelect);
  std::string rewritten;
  if (isNotIn) rewritten = "NOT ";
  const auto wherePos = upRest.find(" WHERE ");
  if (wherePos != std::string::npos) {
    const std::string beforeWhere = trimAscii(restAfterSelect.substr(0, wherePos));
    const std::string afterWhere = trimAscii(restAfterSelect.substr(wherePos + 7));
    rewritten += "EXISTS (SELECT 1 " + beforeWhere + " WHERE (" + afterWhere + ") AND " +
                 projText + " = " + lhsText + ")";
  } else {
    rewritten += "EXISTS (SELECT 1 " + restAfterSelect + " WHERE " + projText + " = " + lhsText + ")";
  }

  if (root) {
    cst::CstEditor editor(request.dialect, request.source, root, makeLanguageOptions(request));
    editor.replaceRange(fullRange, rewritten);
    auto committed = editor.commit(false);
    if (committed.ok) {
      plan.safeToApply = true;
      plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source, std::move(committed.newText)});
      return plan;
    }
  }
  return plan;
}

RefactoringPlan planSafeRenameSymbol(const RefactoringRequest &request,
                                     const cst::MainParserCstOutput &cpo,
                                     const CatalogSnapshot *catalog,
                                     const SqlWorkspaceStubIndex *workspaceIndex,
                                     const NameResolutionContext &names) {
  auto plan = makeBasePlan(RefactoringKind::SafeRenameSymbol, "refactor.safe_rename",
                           "Safe rename SQL symbol");
  if (!cpo.compilation) return plan;

  const std::string newName = trimAscii(request.newName);
  std::string oldName = trimAscii(request.objectName);
  std::string oldCol = trimAscii(request.columnName);
  const auto root = cpo.cst.redRoot();
  const auto leaf = root ? root->deepestTokenAt(request.selection.begin) : nullptr;
  std::string tokenSpelling;
  if (leaf && leaf->token &&
      (leaf->token->tokenKind == TokenKind::Word || leaf->token->tokenKind == TokenKind::Identifier ||
       leaf->token->tokenKind == TokenKind::Parameter)) {
    tokenSpelling = unquoteName(leaf->token->value);
  }
  if (oldName.empty() && !tokenSpelling.empty()) oldName = tokenSpelling;
  if (oldName.empty()) return plan;

  plan.applicable = true;
  if (newName.empty()) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                              "refactor.empty_new_name",
                              "Replacement identifier name cannot be empty",
                              request.selection, request.uri});
    return plan;
  }

  // Handle routine / package / procedural variable safe rename directly via script analyzer.
  {
    const auto opts = makeLanguageOptions(request);
    const auto symInfo = inspectSqlSymbolInScript(
        request.dialect, request.source, opts, catalog, names, request.selection.begin);
    using SK = SqlSymbolKind;
    if (symInfo.kind == SK::Variable || symInfo.kind == SK::Constant ||
        symInfo.kind == SK::Parameter || symInfo.kind == SK::Cursor ||
        symInfo.kind == SK::Function || symInfo.kind == SK::Procedure ||
        symInfo.kind == SK::Package) {
      const auto rPlan = computeSqlRenameEditsInScript(
          request.dialect, request.source, opts, catalog, names, request.selection.begin, newName);
      if (rPlan.ok && !rPlan.edits.empty()) {
        std::string after = applyTextEdits(request.source, rPlan.edits);
        plan.fileEdits.push_back({request.uri, rPlan.edits, request.source, std::move(after)});
        plan.safeToApply = true;
        return plan;
      }
      if (!rPlan.ok && !rPlan.error.empty()) {
        plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                  "refactor.safe_rename_conflict",
                                  rPlan.error,
                                  request.selection, request.uri});
        return plan;
      }
    }
  }

  RenameTargetKind kind = request.renameTarget;
  const auto scopeSymbols = resolveLexicalScopeAt(
      request.dialect, request.source, request.selection.begin, catalog, names, makeLanguageOptions(request));

  if (kind == RenameTargetKind::Auto) {
    if (!oldCol.empty()) {
      kind = RenameTargetKind::Column;
    } else {
      for (const auto &sym : scopeSymbols) {
        if (upperAscii(sym.name) != upperAscii(oldName)) continue;
        if (sym.kind == ScopeSymbolKind::Cte) { kind = RenameTargetKind::Cte; break; }
        if (sym.kind == ScopeSymbolKind::TableAlias) { kind = RenameTargetKind::Alias; break; }
        if (sym.kind == ScopeSymbolKind::Parameter) { kind = RenameTargetKind::Parameter; break; }
        if (sym.kind == ScopeSymbolKind::Column) { kind = RenameTargetKind::Column; oldCol = oldName; break; }
      }
      if (kind == RenameTargetKind::Auto) kind = RenameTargetKind::Table;
    }
  }

  const bool isLocal = (kind == RenameTargetKind::Cte || kind == RenameTargetKind::Alias ||
                        kind == RenameTargetKind::Parameter);

  // Check local collision in scope
  for (const auto &sym : scopeSymbols) {
    if (upperAscii(sym.name) == upperAscii(newName)) {
      const bool sameKindGroup =
          (isLocal && (sym.kind == ScopeSymbolKind::Cte || sym.kind == ScopeSymbolKind::TableAlias ||
                       sym.kind == ScopeSymbolKind::Parameter || sym.kind == ScopeSymbolKind::LocalVariable)) ||
          (!isLocal && sym.kind == ScopeSymbolKind::Column && kind == RenameTargetKind::Column);
      if (sameKindGroup) {
        plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                  "refactor.name_collision",
                                  "Identifier '" + newName + "' collides with an existing symbol in the same scope",
                                  sym.declaration, request.uri});
      }
    }
  }

  // Check SELECT * impact for column renames
  if (kind == RenameTargetKind::Column) {
    for (const auto &tok : cpo.compilation->tokens) {
      if (tok.kind == TokenKind::Symbol && tok.value == "*") {
        plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                  "refactor.select_star_impact",
                                  "Query contains wildcard '*'; verify dependent projection names",
                                  tok.range, request.uri});
        break;
      }
    }
  }

  const std::string targetSymbol = (kind == RenameTargetKind::Column && !oldCol.empty()) ? oldCol : oldName;
  const std::string targetFold = upperAscii(targetSymbol);

  std::vector<TextEdit> currentEdits;
  for (const auto &tok : cpo.compilation->tokens) {
    if (tok.kind != TokenKind::Word && tok.kind != TokenKind::Identifier &&
        tok.kind != TokenKind::Parameter)
      continue;
    if (upperAscii(unquoteName(tok.value)) == targetFold) {
      const bool preserveQuotes = tok.kind == TokenKind::Identifier && tok.value.size() >= 2;
      std::string replacement = newName;
      if (preserveQuotes) {
        const char q = tok.value.front();
        const char qEnd = q == '[' ? ']' : q;
        replacement = std::string(1, q) + newName + std::string(1, qEnd);
      }
      currentEdits.push_back({tok.range, std::move(replacement)});
    }
  }
  if (!currentEdits.empty()) {
    std::string after = applyTextEdits(request.source, currentEdits);
    plan.fileEdits.push_back({request.uri, std::move(currentEdits), request.source, std::move(after)});
  }

  if (!isLocal && workspaceIndex) {
    const auto wsRename =
        (kind == RenameTargetKind::Column && !oldCol.empty())
            ? workspaceIndex->computeWorkspaceColumnRename(oldName, oldCol, newName)
            : workspaceIndex->computeWorkspaceRename(targetSymbol, newName);
    for (const auto &fe : wsRename.fileEdits) {
      if (fe.uri == request.uri || fe.edits.empty()) continue;
      plan.fileEdits.push_back({fe.uri, fe.edits, {}, {}});
    }
    for (const auto &cmsg : wsRename.conflicts) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                "refactor.workspace_conflict", cmsg, {}, {}});
    }
  }

  SchemaMigrationPlan migPlan;
  bool hasMigration = false;
  if (!isLocal && (kind == RenameTargetKind::Table || kind == RenameTargetKind::Column)) {
    SchemaMigrationRequest migReq;
    migReq.dialect = request.dialect;
    migReq.extension = request.extension;
    migReq.kind = (kind == RenameTargetKind::Column) ? SchemaMigrationKind::RenameColumn
                                                     : SchemaMigrationKind::RenameTable;
    migReq.schemaName = request.schemaName.empty() ? names.schema : request.schemaName;
    migReq.tableName = oldName;
    migReq.columnName = oldCol;
    migReq.newName = newName;
    migPlan = planSchemaMigration(migReq, catalog, workspaceIndex, names);
    hasMigration = true;
    if (!migPlan.migrationSql.empty())
      plan.ddlStatements.push_back(migPlan.migrationSql);
    plan.orderedMigrationSteps = migPlan.orderedSteps;
    for (const auto &b : migPlan.blockingErrors) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                "refactor.migration_blocked", b, {}, {}});
    }
    for (const auto &w : migPlan.warnings) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                "refactor.migration_warning", w, {}, {}});
    }
  }

  // Build unified cross-object impact summary & grouped affected targets.
  std::map<std::string, RefactoringAffectedTarget> targetMap;
  auto ensureTarget = [&](const std::string &uri, std::size_t editCount) {
    auto &t = targetMap[uri];
    if (t.uri.empty()) {
      t.uri = uri;
      t.docKind = WorkspaceDocKind::QueryTab;
      if (workspaceIndex) {
        WorkspaceStubRecord rec;
        if (workspaceIndex->getRecord(uri, rec)) {
          t.docKind = rec.docKind;
          t.schemaName = rec.metadata.schemaName;
          t.objectName = rec.metadata.objectName;
          t.objectKind = rec.metadata.objectKind;
        }
      }
      if (t.objectName.empty()) {
        const auto slash = uri.rfind('/');
        t.objectName = (slash != std::string::npos) ? uri.substr(slash + 1) : uri;
      }
      if (t.docKind == WorkspaceDocKind::QueryTab && uri.rfind("file://", 0) == 0 &&
          uri != request.uri) {
        t.docKind = WorkspaceDocKind::ScriptFile;
      }
    }
    t.editCount += editCount;
  };
  for (const auto &fe : plan.fileEdits) {
    ensureTarget(fe.uri, fe.edits.size());
  }
  if (hasMigration) {
    for (const auto &step : migPlan.orderedSteps) {
      if (step.uri.empty()) continue;
      ensureTarget(step.uri, 0);
      auto &t = targetMap[step.uri];
      if (t.objectKind.empty()) t.objectKind = step.objectKind;
      if (step.severity == MigrationConflictSeverity::Blocking) t.hasBlockingConflict = true;
      else if (step.severity == MigrationConflictSeverity::Warning) t.hasWarning = true;
    }
  }
  for (const auto &c : plan.conflicts) {
    if (c.uri.empty()) continue;
    auto it = targetMap.find(c.uri);
    if (it == targetMap.end()) continue;
    if (c.severity == RefactoringConflictSeverity::Blocking) it->second.hasBlockingConflict = true;
    else it->second.hasWarning = true;
  }
  for (auto &kv : targetMap) {
    switch (kv.second.docKind) {
    case WorkspaceDocKind::ScriptFile: ++plan.impactSummary.scriptFileCount; break;
    case WorkspaceDocKind::QueryTab: ++plan.impactSummary.queryTabCount; break;
    case WorkspaceDocKind::DatabaseView: ++plan.impactSummary.viewCount; break;
    case WorkspaceDocKind::DatabaseRoutine: ++plan.impactSummary.routineCount; break;
    case WorkspaceDocKind::DatabaseTrigger: ++plan.impactSummary.triggerCount; break;
    }
    plan.affectedTargets.push_back(std::move(kv.second));
  }
  if (hasMigration) {
    plan.impactSummary.scriptFileCount =
        std::max(plan.impactSummary.scriptFileCount, migPlan.impactSummary.scriptFileCount);
    plan.impactSummary.queryTabCount =
        std::max(plan.impactSummary.queryTabCount, migPlan.impactSummary.queryTabCount);
    plan.impactSummary.viewCount =
        std::max(plan.impactSummary.viewCount, migPlan.impactSummary.viewCount);
    plan.impactSummary.routineCount =
        std::max(plan.impactSummary.routineCount, migPlan.impactSummary.routineCount);
    plan.impactSummary.triggerCount =
        std::max(plan.impactSummary.triggerCount, migPlan.impactSummary.triggerCount);
  }

  plan.safeToApply = std::none_of(plan.conflicts.begin(), plan.conflicts.end(), [](const auto &c) {
    return c.severity == RefactoringConflictSeverity::Blocking;
  });
  return plan;
}

} // namespace

RefactoringPlan planRefactoring(const RefactoringRequest &request,
                                const CatalogSnapshot *catalog,
                                const SqlWorkspaceStubIndex *workspaceIndex,
                                const NameResolutionContext &names) {
  const auto opts = makeLanguageOptions(request);
  const cst::MainParserCstOutput cpo =
      cst::parseSqlCstWithMainParser(request.dialect, request.source, opts, catalog, names);
  switch (request.kind) {
  case RefactoringKind::ExtractCte:
    return planExtractCte(request, cpo);
  case RefactoringKind::InlineCte:
    return planInlineCte(request, cpo);
  case RefactoringKind::QualifyColumns:
    return planQualifyColumns(request, cpo, catalog, names);
  case RefactoringKind::ImplicitJoinToExplicitJoin:
    return planImplicitJoinToExplicitJoin(request, cpo);
  case RefactoringKind::InToExists:
    return planInToExists(request, cpo);
  case RefactoringKind::SafeRenameSymbol:
    return planSafeRenameSymbol(request, cpo, catalog, workspaceIndex, names);
  case RefactoringKind::SubqueryToCte:
    return detail::planSubqueryToCte(request, cpo);
  case RefactoringKind::CteToSubquery:
    return detail::planCteToSubquery(request, cpo);
  case RefactoringKind::ExpandSelectStar:
    return detail::planExpandSelectStar(request, cpo, catalog, names);
  case RefactoringKind::ExtractCommonPredicate:
    return detail::planExtractCommonPredicate(request, cpo);
  }
  return {};
}

std::vector<RefactoringPlan> discoverRefactorings(const RefactoringRequest &request,
                                                  const CatalogSnapshot *catalog,
                                                  const SqlWorkspaceStubIndex *workspaceIndex,
                                                  const NameResolutionContext &names) {
  const auto opts = makeLanguageOptions(request);
  const cst::MainParserCstOutput cpo =
      cst::parseSqlCstWithMainParser(request.dialect, request.source, opts, catalog, names);
  std::vector<RefactoringPlan> plans;
  auto pushIfApplicable = [&](RefactoringPlan p) {
    if (p.applicable) plans.push_back(std::move(p));
  };
  pushIfApplicable(planExtractCte(request, cpo));
  pushIfApplicable(planInlineCte(request, cpo));
  pushIfApplicable(planQualifyColumns(request, cpo, catalog, names));
  pushIfApplicable(planImplicitJoinToExplicitJoin(request, cpo));
  pushIfApplicable(planInToExists(request, cpo));
  pushIfApplicable(detail::planSubqueryToCte(request, cpo));
  pushIfApplicable(detail::planCteToSubquery(request, cpo));
  pushIfApplicable(detail::planExpandSelectStar(request, cpo, catalog, names));
  pushIfApplicable(detail::planExtractCommonPredicate(request, cpo));
  if (!request.newName.empty())
    pushIfApplicable(planSafeRenameSymbol(request, cpo, catalog, workspaceIndex, names));
  return plans;
}

} // namespace quesail::sql::compiler
