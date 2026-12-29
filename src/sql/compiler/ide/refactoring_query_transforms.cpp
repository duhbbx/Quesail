#include "quesail/sql/compiler/refactoring_engine.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler::detail {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string trimAscii(std::string_view s) {
  std::size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return std::string(s.substr(b, e - b));
}

std::string unquoteName(std::string_view s) {
  std::string t = trimAscii(s);
  if (t.size() >= 2) {
    const char a = t.front(), b = t.back();
    if ((a == '"' && b == '"') || (a == '`' && b == '`') || (a == '[' && b == ']'))
      return t.substr(1, t.size() - 2);
  }
  return t;
}

std::string normalizeWhitespace(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  bool inSpace = false;
  bool inSq = false, inDq = false;
  for (std::size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (c == '\'' && !inDq) { inSq = !inSq; out.push_back(c); inSpace = false; continue; }
    if (c == '"' && !inSq) { inDq = !inDq; out.push_back(c); inSpace = false; continue; }
    if (!inSq && !inDq && std::isspace(static_cast<unsigned char>(c))) {
      if (!inSpace && !out.empty()) out.push_back(' ');
      inSpace = true;
      continue;
    }
    inSpace = false;
    out.push_back(inSq ? c : static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

bool hasBalancedOuterParens(std::string_view s) {
  std::string t = trimAscii(s);
  if (t.size() < 2 || t.front() != '(' || t.back() != ')') return false;
  std::size_t depth = 0;
  bool inSq = false, inDq = false;
  for (std::size_t i = 0; i < t.size(); ++i) {
    const char c = t[i];
    if (c == '\'' && !inDq) { inSq = !inSq; continue; }
    if (c == '"' && !inSq) { inDq = !inDq; continue; }
    if (inSq || inDq) continue;
    if (c == '(') ++depth;
    else if (c == ')') {
      if (depth == 0) return false;
      --depth;
      if (depth == 0 && i + 1 < t.size()) return false;
    }
  }
  return depth == 0;
}

std::string stripOuterParensOnce(std::string_view s) {
  std::string t = trimAscii(s);
  if (hasBalancedOuterParens(t))
    return trimAscii(std::string_view(t).substr(1, t.size() - 2));
  return t;
}

std::string stripAllOuterParens(std::string_view s) {
  std::string t = trimAscii(s);
  while (hasBalancedOuterParens(t))
    t = trimAscii(std::string_view(t).substr(1, t.size() - 2));
  return t;
}

LanguageOptions makeLanguageOptions(const RefactoringRequest &request) {
  LanguageOptions opts;
  opts.extension = request.extension;
  return opts;
}

RefactoringPlan makeBasePlan(RefactoringKind kind, std::string id, std::string title) {
  RefactoringPlan plan;
  plan.kind = kind;
  plan.id = std::move(id);
  plan.title = std::move(title);
  return plan;
}

bool hasBlockingConflict(const RefactoringPlan &plan) {
  return std::any_of(plan.conflicts.begin(), plan.conflicts.end(), [](const auto &c) {
    return c.severity == RefactoringConflictSeverity::Blocking;
  });
}

std::shared_ptr<const cst::RedNode> enclosingStatementNode(
    const std::shared_ptr<const cst::RedNode> &node) {
  for (auto cur = node; cur; cur = cur->parentNode()) {
    if (cur->kind() == cst::SyntaxKind::Statement) return cur;
  }
  return nullptr;
}

std::shared_ptr<const cst::RedNode> findSmallestNodeAt(
    const std::shared_ptr<const cst::RedNode> &root,
    SourceRange sel,
    cst::SyntaxKind wanted) {
  if (!root) return nullptr;
  auto leaf = root->deepestNodeAt(sel.begin);
  for (auto cur = leaf; cur; cur = cur->parentNode()) {
    if (cur->kind() == wanted) {
      const auto r = cur->textRange();
      if (r.begin <= sel.begin && (sel.end == 0 || sel.end <= r.end))
        return cur;
    }
  }
  std::shared_ptr<const cst::RedNode> best;
  std::size_t bestWidth = std::size_t(-1);
  std::vector<std::shared_ptr<const cst::RedNode>> stack{root};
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

bool needsIdentifierQuoting(std::string_view name) {
  if (name.empty()) return false;
  const unsigned char c0 = static_cast<unsigned char>(name.front());
  if (!std::isalpha(c0) && c0 != '_') return true;
  for (std::size_t i = 1; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (!std::isalnum(c) && c != '_') return true;
  }
  return false;
}

std::string quoteIdentForDialect(Dialect d, SqlExtension ext, const std::string &name) {
  if (!needsIdentifierQuoting(name)) return name;
  const auto desc = dialectDescriptor(DialectProfile{d, ext});
  if (desc.quoteStyle == IdentifierQuoteStyle::Backtick) return "`" + name + "`";
  if (desc.quoteStyle == IdentifierQuoteStyle::Bracket) return "[" + name + "]";
  return "\"" + name + "\"";
}

bool isClauseBoundaryWord(std::string_view w) {
  const std::string up = upperAscii(w);
  return up == "WHERE" || up == "JOIN" || up == "INNER" || up == "LEFT" || up == "RIGHT" ||
         up == "FULL" || up == "CROSS" || up == "NATURAL" || up == "ON" || up == "USING" ||
         up == "GROUP" || up == "HAVING" || up == "ORDER" || up == "LIMIT" || up == "OFFSET" ||
         up == "FETCH" || up == "WINDOW" || up == "UNION" || up == "INTERSECT" || up == "EXCEPT";
}

std::vector<std::size_t> collectSignificantTokenIndices(const std::vector<Token> &tokens,
                                                        SourceRange range) {
  std::vector<std::size_t> out;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Comment || t.kind == TokenKind::End) continue;
    if (t.range.begin >= range.begin && t.range.end <= range.end)
      out.push_back(i);
  }
  return out;
}

std::string chooseUniqueCteName(const std::optional<cst::WithClauseView> &withOpt,
                                const std::string &requested) {
  std::unordered_set<std::string> existing;
  if (withOpt) {
    for (const auto &cte : withOpt->cteDefinitions()) {
      if (const auto nt = cte.nameToken())
        existing.insert(upperAscii(unquoteName(nt->toText())));
    }
  }
  const std::string trimmed = trimAscii(requested);
  if (!trimmed.empty()) return trimmed;
  for (int i = 1; i < 1000; ++i) {
    const std::string candidate = "cte_" + std::to_string(i);
    if (existing.count(upperAscii(candidate)) == 0) return candidate;
  }
  return "cte_extracted";
}

std::vector<std::string> splitTopLevelKeyword(const std::string &src,
                                              const std::vector<Token> &tokens,
                                              SourceRange range,
                                              const char *upperKeyword) {
  std::vector<std::string> parts;
  std::size_t partBegin = range.begin;
  std::size_t depth = 0;
  for (const auto &tk : tokens) {
    if (tk.kind == TokenKind::Comment || tk.kind == TokenKind::End) continue;
    if (tk.range.begin < range.begin) continue;
    if (tk.range.end > range.end) break;
    if (tk.kind == TokenKind::Symbol) {
      if (tk.value == "(") ++depth;
      else if (tk.value == ")" && depth > 0) --depth;
    } else if (depth == 0 && tk.kind == TokenKind::Word &&
               upperAscii(tk.value) == upperKeyword) {
      if (tk.range.begin > partBegin)
        parts.push_back(trimAscii(std::string_view(src).substr(partBegin, tk.range.begin - partBegin)));
      partBegin = tk.range.end;
    }
  }
  if (range.end > partBegin)
    parts.push_back(trimAscii(std::string_view(src).substr(partBegin, range.end - partBegin)));
  return parts;
}

bool containsVolatileFunction(const std::vector<Token> &tokens, std::string_view sliceText) {
  (void)tokens;
  static const char *const kVolatile[] = {
      "RANDOM(", "RAND(", "UUID_GENERATE_V4(", "GEN_RANDOM_UUID(",
      "CLOCK_TIMESTAMP(", "NEWID(", "SYSDATE"
  };
  const std::string norm = normalizeWhitespace(sliceText);
  std::string compact;
  compact.reserve(norm.size());
  for (char c : norm) {
    if (c == ' ' && !compact.empty() && compact.back() == '(') continue;
    compact.push_back(c);
  }
  for (const char *fn : kVolatile) {
    const std::string_view needle(fn);
    std::size_t pos = 0;
    while ((pos = compact.find(needle, pos)) != std::string::npos) {
      const bool leftOk = (pos == 0) ||
                          (!std::isalnum(static_cast<unsigned char>(compact[pos - 1])) &&
                           compact[pos - 1] != '_');
      if (leftOk) return true;
      pos += needle.size();
    }
  }
  return false;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. SubqueryToCte
// ---------------------------------------------------------------------------
RefactoringPlan planSubqueryToCte(const RefactoringRequest &request,
                                  const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::SubqueryToCte, "refactor.subquery_to_cte",
                           "Convert subquery to CTE");
  const auto root = cpo.cst.redRoot();
  if (!root || !cpo.compilation) return plan;

  auto subq = findSmallestNodeAt(root, request.selection, cst::SyntaxKind::SubqueryExpression);
  if (!subq) {
    auto pg = findSmallestNodeAt(root, request.selection, cst::SyntaxKind::ParenthesizedGroup);
    if (pg) {
      const std::string inner = upperAscii(stripOuterParensOnce(pg->toText()));
      if (inner.rfind("SELECT", 0) == 0 || inner.rfind("WITH", 0) == 0)
        subq = pg;
    }
  }
  if (!subq) return plan;

  // Walk to outermost query statement so WITH sits at the root of the statement.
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

  const std::string subBody = stripOuterParensOnce(subq->toText());
  if (subBody.empty()) return plan;

  const std::string cteName = chooseUniqueCteName(withOpt, request.newName);
  const SourceRange subRange = subq->textRange();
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

  // Detect correlated outer alias qualifiers inside the subquery.
  const ModelStatement *outerModel = nullptr;
  const ModelStatement *innerModel = nullptr;
  for (const auto &q : cpo.compilation->model.queries) {
    if (q.origin.begin >= subRange.begin && q.origin.end <= subRange.end &&
        q.origin.end > q.origin.begin) {
      if (!innerModel ||
          (q.origin.end - q.origin.begin) > (innerModel->origin.end - innerModel->origin.begin)) {
        innerModel = &q;
      }
    } else if (q.origin.begin <= subRange.begin && subRange.end <= q.origin.end) {
      if (!outerModel ||
          (q.origin.end - q.origin.begin) < (outerModel->origin.end - outerModel->origin.begin)) {
        outerModel = &q;
      }
    }
  }
  std::unordered_set<std::string> innerAliases;
  if (innerModel) {
    for (const auto &t : innerModel->tables) {
      if (!t.alias.empty()) innerAliases.insert(upperAscii(t.alias));
      if (!t.name.empty()) innerAliases.insert(upperAscii(t.name.back()));
    }
  } else {
    // Lightweight token fallback for FROM/JOIN table aliases inside subBody.
    const auto subToks = collectSignificantTokenIndices(cpo.compilation->tokens, subRange);
    const auto &toks = cpo.compilation->tokens;
    for (std::size_t k = 0; k + 1 < subToks.size(); ++k) {
      const auto &tk = toks[subToks[k]];
      if (tk.kind != TokenKind::Word) continue;
      const std::string up = upperAscii(tk.value);
      if (up != "FROM" && up != "JOIN") continue;
      std::size_t nameIdx = k + 1;
      if (toks[subToks[nameIdx]].kind == TokenKind::Word ||
          toks[subToks[nameIdx]].kind == TokenKind::Identifier) {
        while (nameIdx + 2 < subToks.size() &&
               toks[subToks[nameIdx + 1]].kind == TokenKind::Symbol &&
               toks[subToks[nameIdx + 1]].value == ".") {
          nameIdx += 2;
        }
        innerAliases.insert(upperAscii(unquoteName(toks[subToks[nameIdx]].value)));
        if (nameIdx + 1 < subToks.size()) {
          const auto &next = toks[subToks[nameIdx + 1]];
          if (next.kind == TokenKind::Word && upperAscii(next.value) == "AS" &&
              nameIdx + 2 < subToks.size()) {
            innerAliases.insert(upperAscii(unquoteName(toks[subToks[nameIdx + 2]].value)));
          } else if ((next.kind == TokenKind::Word && !isClauseBoundaryWord(next.value)) ||
                     next.kind == TokenKind::Identifier) {
            innerAliases.insert(upperAscii(unquoteName(next.value)));
          }
        }
      }
    }
  }
  if (outerModel) {
    std::unordered_set<std::string> outerOnlyAliases;
    for (const auto &t : outerModel->tables) {
      const std::string alias = !t.alias.empty() ? upperAscii(t.alias)
                                                 : (!t.name.empty() ? upperAscii(t.name.back()) : "");
      if (!alias.empty() && innerAliases.count(alias) == 0)
        outerOnlyAliases.insert(alias);
    }
    const auto &toks = cpo.compilation->tokens;
    for (std::size_t i = 0; i + 2 < toks.size(); ++i) {
      if (toks[i].range.begin < subRange.begin || toks[i].range.end > subRange.end) continue;
      if (toks[i].kind != TokenKind::Word && toks[i].kind != TokenKind::Identifier) continue;
      if (toks[i + 1].kind == TokenKind::Symbol && toks[i + 1].value == ".") {
        const std::string qual = upperAscii(unquoteName(toks[i].value));
        if (outerOnlyAliases.count(qual) != 0) {
          plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                    "refactor.correlated_subquery",
                                    "Subquery references outer alias '" + toks[i].value +
                                        "' and cannot be hoisted to a standalone CTE",
                                    toks[i].range, request.uri});
          break;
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
      editor.insertAfter(*ctesVec.back().syntax(), ",\n" + cteName + " AS (\n  " + subBody + "\n)");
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
  plan.safeToApply = !hasBlockingConflict(plan);
  plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source,
                            std::move(committed.newText)});
  return plan;
}

// ---------------------------------------------------------------------------
// 2. CteToSubquery (strict single-use non-recursive CTE)
// ---------------------------------------------------------------------------
RefactoringPlan planCteToSubquery(const RefactoringRequest &request,
                                  const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::CteToSubquery, "refactor.cte_to_subquery",
                           "Inline single-use CTE to subquery");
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
  if (auto cteNode = findSmallestNodeAt(stmtNode, request.selection, cst::SyntaxKind::CteDefinition)) {
    targetCte = cst::CteDefinitionView(cteNode);
  } else if (leaf && leaf->token) {
    const std::string word = upperAscii(unquoteName(leaf->token->value));
    for (const auto &c : ctes) {
      if (c.nameToken() && upperAscii(unquoteName(c.nameToken()->toText())) == word) {
        targetCte = c;
        break;
      }
    }
  }
  if (!targetCte || !targetCte->nameToken() || !targetCte->subquery()) return plan;

  const std::string cteName = unquoteName(targetCte->nameToken()->toText());
  const std::string cteFold = upperAscii(cteName);
  const std::string bodySql = stripOuterParensOnce(targetCte->subquery()->toText());
  if (bodySql.empty()) return plan;

  plan.applicable = true;

  const auto defRange = targetCte->textRange();
  const auto stmtRange = stmtView.textRange();
  const auto &tokens = cpo.compilation->tokens;

  // Reject self-referencing recursive CTE.
  for (const auto &tok : tokens) {
    if (tok.range.begin <= targetCte->nameToken()->textRange().end || tok.range.end > defRange.end)
      continue;
    if ((tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier) &&
        upperAscii(unquoteName(tok.value)) == cteFold) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                "refactor.recursive_cte",
                                "Cannot convert recursive CTE '" + cteName + "' to subquery",
                                tok.range, request.uri});
      break;
    }
  }

  // Count relation references to the CTE after its definition.
  std::vector<std::size_t> refTokenIndices;
  for (std::size_t ti = 0; ti < tokens.size(); ++ti) {
    const auto &tok = tokens[ti];
    if (tok.range.begin <= defRange.end || tok.range.end > stmtRange.end) continue;
    if (tok.kind != TokenKind::Word && tok.kind != TokenKind::Identifier) continue;
    if (upperAscii(unquoteName(tok.value)) != cteFold) continue;
    // Skip qualified column refs (`cte.col`) and member names (`x.cte`).
    if (ti + 1 < tokens.size() && tokens[ti + 1].kind == TokenKind::Symbol &&
        tokens[ti + 1].value == ".") {
      continue;
    }
    if (ti > 0 && tokens[ti - 1].kind == TokenKind::Symbol && tokens[ti - 1].value == ".") {
      continue;
    }
    refTokenIndices.push_back(ti);
  }

  if (refTokenIndices.size() > 1) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                              "refactor.cte_multiple_uses",
                              "CTE '" + cteName + "' is referenced " +
                                  std::to_string(refTokenIndices.size()) +
                                  " times; only single-use CTEs can be safely converted to subquery",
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

  if (refTokenIndices.size() == 1) {
    const std::size_t ti = refTokenIndices.front();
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
  plan.safeToApply = !hasBlockingConflict(plan);
  plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source,
                            std::move(committed.newText)});
  return plan;
}

// ---------------------------------------------------------------------------
// 3. ExpandSelectStar
// ---------------------------------------------------------------------------
RefactoringPlan planExpandSelectStar(const RefactoringRequest &request,
                                     const cst::MainParserCstOutput &cpo,
                                     const CatalogSnapshot *catalog,
                                     const NameResolutionContext &names) {
  auto plan = makeBasePlan(RefactoringKind::ExpandSelectStar, "refactor.expand_select_star",
                           "Expand SELECT * to explicit columns");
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
  if (!stmt) return plan;

  const auto &tokens = cpo.compilation->tokens;
  const auto sigIdx = collectSignificantTokenIndices(tokens, stmt->origin);
  std::size_t fromPos = sigIdx.size();
  std::size_t selectPos = sigIdx.size();
  for (std::size_t k = 0; k < sigIdx.size(); ++k) {
    const auto &tk = tokens[sigIdx[k]];
    if (tk.kind == TokenKind::Word) {
      const std::string up = upperAscii(tk.value);
      if (selectPos == sigIdx.size() && up == "SELECT") selectPos = k;
      else if (selectPos != sigIdx.size() && up == "FROM") { fromPos = k; break; }
    }
  }
  if (selectPos == sigIdx.size()) return plan;

  struct StarMatch {
    SourceRange replaceRange{};
    std::string qualifier;
  };
  std::vector<StarMatch> stars;
  std::size_t depth = 0;
  for (std::size_t k = selectPos + 1; k < fromPos; ++k) {
    const auto &tk = tokens[sigIdx[k]];
    if (tk.kind == TokenKind::Symbol) {
      if (tk.value == "(") ++depth;
      else if (tk.value == ")" && depth > 0) --depth;
      else if (depth == 0 && tk.value == "*") {
        // Qualified t.*
        if (k >= selectPos + 3 &&
            tokens[sigIdx[k - 1]].kind == TokenKind::Symbol &&
            tokens[sigIdx[k - 1]].value == "." &&
            (tokens[sigIdx[k - 2]].kind == TokenKind::Word ||
             tokens[sigIdx[k - 2]].kind == TokenKind::Identifier)) {
          stars.push_back({{tokens[sigIdx[k - 2]].range.begin, tk.range.end},
                           unquoteName(tokens[sigIdx[k - 2]].value)});
        } else if (k > selectPos) {
          const auto &prev = tokens[sigIdx[k - 1]];
          const bool okPrev =
              (prev.kind == TokenKind::Symbol && prev.value == ",") ||
              (prev.kind == TokenKind::Word &&
               (upperAscii(prev.value) == "SELECT" ||
                upperAscii(prev.value) == "DISTINCT" ||
                upperAscii(prev.value) == "ALL"));
          if (okPrev) stars.push_back({tk.range, {}});
        }
      }
    }
  }
  if (stars.empty()) return plan;

  // Pick star covering/nearest cursor, or expand all top-level stars in the SELECT list.
  std::vector<StarMatch> chosen;
  for (const auto &sm : stars) {
    if (sm.replaceRange.begin <= request.selection.begin &&
        request.selection.begin <= sm.replaceRange.end) {
      chosen.push_back(sm);
      break;
    }
  }
  if (chosen.empty()) chosen = stars;

  plan.applicable = true;
  if (stmt->tables.empty()) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                              "refactor.unknown_table_columns",
                              "Cannot expand SELECT * because no FROM tables were resolved",
                              chosen.front().replaceRange, request.uri});
    return plan;
  }

  // Fallback lexical scope info from ScopeResolver for CTEs and aliases.
  const auto scopeEntries = resolveLexicalScopeAt(
      request.dialect, request.source,
      stmt->origin.begin + std::min<std::size_t>(6, stmt->origin.end - stmt->origin.begin),
      catalog, names, makeLanguageOptions(request));

  auto columnsForTable = [&](const ModelTable &tbl, const std::string &qual) {
    std::vector<std::string> cols;
    std::shared_ptr<const TableDefinition> def = tbl.definition;
    if (!def && catalog && !tbl.name.empty()) {
      if (auto found = catalog->findTable(names, tbl.name))
        def = std::make_shared<const TableDefinition>(std::move(*found));
    }
    if (def) {
      for (const auto &c : def->columns) {
        if (!c.name.empty()) cols.push_back(c.name);
      }
    }
    if (cols.empty()) {
      const std::string qFold = upperAscii(qual);
      for (const auto &se : scopeEntries) {
        if (se.kind == ScopeSymbolKind::Column &&
            (upperAscii(se.qualifier) == qFold ||
             (stmt->tables.size() == 1 && se.qualifier.empty()))) {
          cols.push_back(se.name);
        }
      }
    }
    return cols;
  };

  std::vector<TextEdit> edits;
  for (const auto &sm : chosen) {
    std::vector<std::string> expanded;
    std::map<std::string, std::size_t> seenColCounts;

    if (!sm.qualifier.empty()) {
      const std::string qFold = upperAscii(sm.qualifier);
      const ModelTable *matched = nullptr;
      for (const auto &tbl : stmt->tables) {
        const std::string alias = !tbl.alias.empty() ? tbl.alias
                                                     : (!tbl.name.empty() ? tbl.name.back() : "");
        if (upperAscii(alias) == qFold ||
            (!tbl.name.empty() && upperAscii(tbl.name.back()) == qFold)) {
          matched = &tbl;
          break;
        }
      }
      if (!matched) {
        plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                  "refactor.unknown_qualifier",
                                  "Qualifier '" + sm.qualifier + "' does not match any table in FROM",
                                  sm.replaceRange, request.uri});
        continue;
      }
      const std::string qualOut = quoteIdentForDialect(request.dialect, request.extension, sm.qualifier);
      const auto cols = columnsForTable(*matched, sm.qualifier);
      if (cols.empty()) {
        plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                  "refactor.unknown_table_columns",
                                  "Column metadata unavailable for table '" + sm.qualifier + "'",
                                  sm.replaceRange, request.uri});
        continue;
      }
      for (const auto &col : cols) {
        expanded.push_back(qualOut + "." +
                           quoteIdentForDialect(request.dialect, request.extension, col));
      }
    } else {
      bool missingAny = false;
      for (const auto &tbl : stmt->tables) {
        const std::string rawQual = !tbl.alias.empty() ? tbl.alias
                                                       : (!tbl.name.empty() ? tbl.name.back() : "");
        if (rawQual.empty()) { missingAny = true; continue; }
        const auto cols = columnsForTable(tbl, rawQual);
        if (cols.empty()) {
          plan.conflicts.push_back({RefactoringConflictSeverity::Blocking,
                                    "refactor.unknown_table_columns",
                                    "Column metadata unavailable for table '" + rawQual + "'",
                                    sm.replaceRange, request.uri});
          missingAny = true;
          continue;
        }
        const std::string qualOut = quoteIdentForDialect(request.dialect, request.extension, rawQual);
        for (const auto &col : cols) {
          ++seenColCounts[upperAscii(col)];
          expanded.push_back(qualOut + "." +
                             quoteIdentForDialect(request.dialect, request.extension, col));
        }
      }
      if (missingAny) continue;
      for (const auto &kv : seenColCounts) {
        if (kv.second > 1) {
          plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                    "refactor.duplicate_expanded_column",
                                    "Expanded SELECT list contains duplicate column name '" +
                                        kv.first + "'; consider adding column aliases",
                                    sm.replaceRange, request.uri});
          break;
        }
      }
    }

    if (!expanded.empty()) {
      std::ostringstream joined;
      for (std::size_t i = 0; i < expanded.size(); ++i) {
        if (i) joined << ", ";
        joined << expanded[i];
      }
      edits.push_back({sm.replaceRange, joined.str()});
    }
  }

  if (edits.empty()) return plan;
  const auto root = cpo.cst.redRoot();
  if (root) {
    cst::CstEditor editor(request.dialect, request.source, root, makeLanguageOptions(request));
    for (const auto &ed : edits)
      editor.replaceRange(ed.range, ed.replacement);
    auto committed = editor.commit(false);
    if (!committed.ok) return plan;
    plan.safeToApply = !hasBlockingConflict(plan);
    plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source,
                              std::move(committed.newText)});
    return plan;
  }
  return plan;
}

// ---------------------------------------------------------------------------
// 4. ExtractCommonPredicate: (a AND b) OR (a AND c) -> a AND (b OR c)
// ---------------------------------------------------------------------------
RefactoringPlan planExtractCommonPredicate(const RefactoringRequest &request,
                                           const cst::MainParserCstOutput &cpo) {
  auto plan = makeBasePlan(RefactoringKind::ExtractCommonPredicate,
                           "refactor.extract_common_predicate",
                           "Factor common predicate from OR branches");
  const auto root = cpo.cst.redRoot();
  if (!root || !cpo.compilation) return plan;

  const auto &tokens = cpo.compilation->tokens;
  const auto leaf = root->deepestNodeAt(request.selection.begin);
  const auto stmtNode = enclosingStatementNode(leaf);
  if (!stmtNode) return plan;
  cst::StatementView stmtView(stmtNode);

  // Locate target boolean expression range: explicit selection, parenthesized OR group, or WHERE/HAVING body.
  SourceRange exprRange{};
  bool wrapInParens = false;

  if (request.selection.end > request.selection.begin &&
      request.selection.end <= request.source.size()) {
    exprRange = request.selection;
  } else {
    // Walk up enclosing ParenthesizedGroup nodes looking for one with a top-level OR.
    for (auto cur = leaf; cur && cur != stmtNode; cur = cur->parentNode()) {
      if (cur->kind() == cst::SyntaxKind::ParenthesizedGroup) {
        const auto pr = cur->textRange();
        if (pr.end > pr.begin + 2) {
          const auto testBranches =
              splitTopLevelKeyword(request.source, tokens, {pr.begin + 1, pr.end - 1}, "OR");
          if (testBranches.size() >= 2) {
            exprRange = pr;
            break;
          }
        }
      }
    }
  }
  if (exprRange.end <= exprRange.begin) {
    if (const auto whereOpt = stmtView.whereClause(); whereOpt && whereOpt->whereToken()) {
      const auto wr = whereOpt->textRange();
      const auto wtr = whereOpt->whereToken()->textRange();
      if (wtr.end < wr.end && wtr.end <= request.source.size() && wr.end <= request.source.size()) {
        // Prefer WHERE when cursor is inside or selection is empty.
        if (wr.begin <= request.selection.begin && request.selection.begin <= wr.end)
          exprRange = {wtr.end, wr.end};
      }
    }
    if (exprRange.end <= exprRange.begin) {
      if (const auto havingOpt = stmtView.havingClause(); havingOpt && havingOpt->havingToken()) {
        const auto hr = havingOpt->textRange();
        const auto htr = havingOpt->havingToken()->textRange();
        if (htr.end < hr.end && htr.end <= request.source.size() && hr.end <= request.source.size())
          exprRange = {htr.end, hr.end};
      }
    }
    if (exprRange.end <= exprRange.begin) {
      if (const auto whereOpt = stmtView.whereClause(); whereOpt && whereOpt->whereToken()) {
        const auto wr = whereOpt->textRange();
        const auto wtr = whereOpt->whereToken()->textRange();
        if (wtr.end < wr.end) exprRange = {wtr.end, wr.end};
      }
    }
  }
  if (exprRange.end <= exprRange.begin) return plan;

  // Trim outer whitespace from exprRange while keeping original offsets.
  while (exprRange.begin < exprRange.end &&
         std::isspace(static_cast<unsigned char>(request.source[exprRange.begin]))) {
    ++exprRange.begin;
  }
  while (exprRange.end > exprRange.begin &&
         std::isspace(static_cast<unsigned char>(request.source[exprRange.end - 1]))) {
    --exprRange.end;
  }
  if (exprRange.end <= exprRange.begin) return plan;

  const std::string rawExpr = request.source.substr(exprRange.begin, exprRange.end - exprRange.begin);
  std::string innerExpr = rawExpr;
  SourceRange innerRange = exprRange;
  if (hasBalancedOuterParens(innerExpr)) {
    const std::size_t openPos = request.source.find('(', innerRange.begin);
    const std::size_t closePos = request.source.rfind(')', innerRange.end - 1);
    if (openPos != std::string::npos && closePos != std::string::npos && closePos > openPos) {
      innerRange = {openPos + 1, closePos};
      innerExpr = request.source.substr(innerRange.begin, innerRange.end - innerRange.begin);
    }
  }

  auto orBranches = splitTopLevelKeyword(request.source, tokens, innerRange, "OR");
  if (orBranches.size() < 2) return plan;

  // Split each OR branch into top-level AND conjuncts using a fresh lex/compile on the branch slice.
  struct Conjunct {
    std::string raw;
    std::string norm;
  };
  std::vector<std::vector<Conjunct>> branchConjuncts;
  branchConjuncts.reserve(orBranches.size());
  for (const auto &br : orBranches) {
    const std::string stripped = stripAllOuterParens(br);
    if (stripped.empty()) return plan;
    const auto brComp = compile(request.dialect, "SELECT 1 WHERE " + stripped,
                                makeLanguageOptions(request), nullptr, {}, request.uri);
    std::vector<std::string> rawParts;
    if (brComp) {
      const std::string wrapped = "SELECT 1 WHERE " + stripped;
      const SourceRange r{15, wrapped.size()};
      rawParts = splitTopLevelKeyword(wrapped, brComp->tokens, r, "AND");
    } else {
      rawParts.push_back(stripped);
    }
    std::vector<Conjunct> conjs;
    for (const auto &p : rawParts) {
      const std::string cleaned = stripAllOuterParens(p);
      if (cleaned.empty()) continue;
      conjs.push_back({cleaned, normalizeWhitespace(cleaned)});
    }
    if (conjs.empty()) return plan;
    branchConjuncts.push_back(std::move(conjs));
  }

  // Find conjuncts present in every OR branch (preserving order from branch 0).
  std::vector<Conjunct> common;
  std::unordered_set<std::string> commonSet;
  for (const auto &c : branchConjuncts.front()) {
    if (commonSet.count(c.norm) != 0) continue;
    bool inAll = true;
    for (std::size_t bi = 1; bi < branchConjuncts.size(); ++bi) {
      const bool found = std::any_of(branchConjuncts[bi].begin(), branchConjuncts[bi].end(),
                                     [&](const Conjunct &bc) { return bc.norm == c.norm; });
      if (!found) { inAll = false; break; }
    }
    if (inAll) {
      commonSet.insert(c.norm);
      common.push_back(c);
    }
  }
  if (common.empty()) return plan;

  plan.applicable = true;

  std::vector<std::string> remainders;
  bool redundantBranch = false;
  for (const auto &conjs : branchConjuncts) {
    std::vector<std::string> rem;
    for (const auto &c : conjs) {
      if (commonSet.count(c.norm) == 0)
        rem.push_back(c.raw);
    }
    if (rem.empty()) {
      redundantBranch = true;
      continue;
    }
    if (rem.size() == 1) {
      remainders.push_back(rem.front());
    } else {
      std::ostringstream joined;
      joined << "(";
      for (std::size_t i = 0; i < rem.size(); ++i) {
        if (i) joined << " AND ";
        joined << rem[i];
      }
      joined << ")";
      remainders.push_back(joined.str());
    }
  }

  for (const auto &c : common) {
    if (containsVolatileFunction(tokens, c.raw)) {
      plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                                "refactor.nondeterministic_predicate",
                                "Common predicate '" + c.raw +
                                    "' calls a volatile function; factoring may change evaluation count",
                                exprRange, request.uri});
      break;
    }
  }

  // Check surrounding context for operator precedence (wrap in parens if preceded by NOT/AND or followed by AND).
  std::size_t beforePos = exprRange.begin;
  while (beforePos > 0 && std::isspace(static_cast<unsigned char>(request.source[beforePos - 1])))
    --beforePos;
  if (beforePos >= 3 &&
      (upperAscii(std::string_view(request.source).substr(beforePos - 3, 3)) == "NOT" ||
       upperAscii(std::string_view(request.source).substr(beforePos - 3, 3)) == "AND")) {
    wrapInParens = true;
  }
  std::size_t afterPos = exprRange.end;
  while (afterPos < request.source.size() &&
         std::isspace(static_cast<unsigned char>(request.source[afterPos]))) {
    ++afterPos;
  }
  if (afterPos + 3 <= request.source.size() &&
      upperAscii(std::string_view(request.source).substr(afterPos, 3)) == "AND" &&
      (afterPos + 3 == request.source.size() ||
       std::isspace(static_cast<unsigned char>(request.source[afterPos + 3])))) {
    wrapInParens = true;
  }
  if (exprRange.begin == 0) wrapInParens = false;

  std::ostringstream out;
  if (wrapInParens) out << "(";
  for (std::size_t i = 0; i < common.size(); ++i) {
    if (i) out << " AND ";
    out << common[i].raw;
  }
  if (redundantBranch) {
    plan.conflicts.push_back({RefactoringConflictSeverity::Warning,
                              "refactor.predicate_redundant_branch",
                              "One OR branch is subsumed by the common predicate and will be simplified",
                              exprRange, request.uri});
  } else if (!remainders.empty()) {
    out << " AND (";
    for (std::size_t i = 0; i < remainders.size(); ++i) {
      if (i) out << " OR ";
      out << remainders[i];
    }
    out << ")";
  }
  if (wrapInParens) out << ")";

  cst::CstEditor editor(request.dialect, request.source, root, makeLanguageOptions(request));
  editor.replaceRange(exprRange, out.str());
  auto committed = editor.commit(false);
  if (!committed.ok) return plan;
  plan.safeToApply = !hasBlockingConflict(plan);
  plan.fileEdits.push_back({request.uri, std::move(committed.edits), request.source,
                            std::move(committed.newText)});
  return plan;
}

} // namespace quesail::sql::compiler::detail
