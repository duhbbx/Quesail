// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include "quesail/sql/cst/direct_parser.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {

using namespace cst_model_detail;

void collectMissingDiagnostics(cst::SyntaxRef ref,
                               std::vector<Diagnostic> &diags,
                               std::size_t baseOffset,
                               std::size_t depth = 0) {
  if (!ref || depth > 96 || diags.size() >= 32) return;
  if (ref.isMissing()) {
    const auto r = ref.fullRange();
    diags.push_back({DiagnosticCode::ExpectedToken,
                     {baseOffset + r.begin, baseOffset + r.end},
                     "missing syntax in CST",
                     {},
                     {}});
    return;
  }
  if (!ref.isNode()) return;
  for (const auto child : ref.children()) {
    if (child.isNode()) collectMissingDiagnostics(child, diags, baseOffset, depth + 1);
  }
}

} // namespace

namespace cst_model_detail {

bool isSkippableRef(cst::SyntaxRef c) noexcept {
  if (!c || c.isMissing()) return true;
  if (c.kind() == cst::SyntaxKind::Semicolon || c.kind() == cst::SyntaxKind::EndOfFile) {
    return true;
  }
  if (c.isToken()) {
    const auto *gt = c.greenToken();
    return !gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End;
  }
  return false;
}

SmallRefVec<16> directChildren(cst::SyntaxRef node) {
  SmallRefVec<16> out;
  if (!node.isNode()) return out;
  for (const auto c : node.children()) {
    if (!isSkippableRef(c)) out.push_back(c);
  }
  return out;
}

bool isTableAliasCandidate(cst::SyntaxRef tok) noexcept {
  if (!isIdentRef(tok)) return false;
  const std::string_view w = tok.text();
  return !isClauseBoundaryWord(w) && !isJoinStarterWord(w) &&
         !eqUpper(w, "ON") && !eqUpper(w, "USING") && !eqUpper(w, "OUTER") &&
         !eqUpper(w, "SET");
}

bool extractSingleIdent(cst::SyntaxRef ref,
                        std::string &outName,
                        SourceRange *outRange,
                        std::size_t baseOffset) {
  cst::SyntaxRef tok = ref;
  if (auto qn = ref.as<cst::QualifiedNameRef>()) {
    tok = qn->firstToken();
  }
  if (!tok || !isIdentRef(tok)) return false;
  outName = stripIdentQuotes(tok.text());
  if (outRange) {
    const auto r = tok.textRange();
    *outRange = {baseOffset + r.begin, baseOffset + r.end};
  }
  return true;
}

} // namespace cst_model_detail

namespace {

// Detects coarse span-based Green CSTs (from legacy Parser::recordSpan) so
// compileCstDirectFromGreen can parse that single statement via zero-ASTContext
// parseSqlCstDirect without maintaining a second Pratt expression parser.
bool needsFineGrainedDirectCst(cst::StatementRef stmt) noexcept {
  const auto firstTok = stmt.firstToken();
  if (!firstTok || !firstTok.isToken()) return false;
  const auto *gt = firstTok.greenToken();
  if (!gt || gt->tokenKind != TokenKind::Word) return false;
  const std::string_view head = firstTok.text();

  if (eqUpper(head, "SELECT") || eqUpper(head, "WITH")) {
    const auto sel = stmt.selectClause();
    if (!sel || !sel->itemList()) return true;
    for (const auto c : stmt.children()) {
      if (isSkippableRef(c)) continue;
      if (c.isToken() && c.greenToken()->tokenKind == TokenKind::Word) {
        const std::string_view w = c.text();
        if (eqUpper(w, "FROM") || eqUpper(w, "WHERE") || eqUpper(w, "GROUP") ||
            eqUpper(w, "HAVING") || eqUpper(w, "ORDER") || eqUpper(w, "LIMIT") ||
            eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") || isJoinStarterWord(w) ||
            eqUpper(w, "WITH") || eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") ||
            eqUpper(w, "EXCEPT")) {
          return true;
        }
      }
    }
    return false;
  }
  if (eqUpper(head, "INSERT")) return !stmt.insertClause().has_value();
  if (eqUpper(head, "UPDATE")) return !stmt.updateClause().has_value();
  if (eqUpper(head, "DELETE")) return !stmt.deleteClause().has_value();
  if (eqUpper(head, "ALTER")) return !stmt.alterClause().has_value();
  if (eqUpper(head, "DROP")) return !stmt.dropClause().has_value();
  return false;
}

void parseTrailingLimitRef(cst::LimitClauseRef limitClause,
                           ModelLoweringCtx &ctx,
                           QueryId qid,
                           const CteMap &ctes,
                           const std::vector<ScopeFrame> &outerFrames,
                           int depth) {
  const auto kids = directChildren(limitClause);
  if (kids.empty()) return;
  std::size_t idx = 0;
  if (isWordRef(kids[idx], "LIMIT")) {
    ++idx;
    const ExprId first = idx < kids.size()
                             ? ctx.lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)
                             : 0;
    auto &q = ctx.program.queries[qid - 1];
    if (idx < kids.size() && isSymRef(kids[idx], ",")) {
      ++idx;
      const ExprId second = idx < kids.size()
                                ? ctx.lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)
                                : 0;
      auto &qm = ctx.program.queries[qid - 1];
      qm.offset = first;
      qm.limit = second;
      qm.limitSyntax = LimitSyntax::CommaLimit;
    } else {
      q.limit = first;
      q.limitSyntax = LimitSyntax::LimitOffset;
    }
    if (idx < kids.size() && isWordRef(kids[idx], "OFFSET")) {
      ++idx;
      if (idx < kids.size()) {
        const ExprId off = ctx.lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
        ctx.program.queries[qid - 1].offset = off;
      }
    }
  } else if (isWordRef(kids[idx], "OFFSET")) {
    ++idx;
    if (idx < kids.size()) {
      const ExprId off = ctx.lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
      auto &qm = ctx.program.queries[qid - 1];
      qm.offset = off;
      qm.limitSyntax = LimitSyntax::LimitOffset;
    }
    while (idx < kids.size() && (isWordRef(kids[idx], "ROW") || isWordRef(kids[idx], "ROWS"))) {
      ++idx;
    }
    if (idx < kids.size() && isWordRef(kids[idx], "FETCH")) {
      ++idx;
      if (idx < kids.size() && (isWordRef(kids[idx], "FIRST") || isWordRef(kids[idx], "NEXT"))) {
        ++idx;
      }
      if (idx < kids.size()) {
        const ExprId lim = ctx.lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
        auto &qm = ctx.program.queries[qid - 1];
        qm.limit = lim;
        qm.limitSyntax = LimitSyntax::Fetch;
      }
    }
  } else if (isWordRef(kids[idx], "FETCH")) {
    ++idx;
    if (idx < kids.size() && (isWordRef(kids[idx], "FIRST") || isWordRef(kids[idx], "NEXT"))) {
      ++idx;
    }
    if (idx < kids.size()) {
      const ExprId lim = ctx.lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
      auto &qm = ctx.program.queries[qid - 1];
      qm.limit = lim;
      qm.limitSyntax = LimitSyntax::Fetch;
    }
  }
}

bool hasUnsupportedClauseTokens(const TokenSlice *tokensData, std::size_t tokenCount) {
  if (tokenCount == 0 || tokensData[0].kind != TokenKind::Word) return true;
  struct SliceView {
    const TokenSlice *ptr;
    std::size_t n;
    const TokenSlice &operator[](std::size_t i) const noexcept { return ptr[i]; }
    const TokenSlice &front() const noexcept { return ptr[0]; }
    std::size_t size() const noexcept { return n; }
    bool empty() const noexcept { return n == 0; }
    const TokenSlice *begin() const noexcept { return ptr; }
    const TokenSlice *end() const noexcept { return ptr + n; }
  };
  const SliceView tokens{tokensData, tokenCount};
  const std::string_view head = tokens.front().text;
  const bool isSelect = eqUpper(head, "SELECT") || eqUpper(head, "WITH");
  const bool isInsert = eqUpper(head, "INSERT");
  const bool isMerge = eqUpper(head, "MERGE");
  const bool isCreate = eqUpper(head, "CREATE");
  const bool isDrop = eqUpper(head, "DROP");
  const bool isTruncate = eqUpper(head, "TRUNCATE");
  const bool isAlter = eqUpper(head, "ALTER");
  bool isCreateView = false;
  bool isCreateTableAs = false;
  if (isCreate) {
    bool sawTable = false;
    for (std::size_t k = 1; k < std::min<std::size_t>(tokens.size(), 10); ++k) {
      if (tokens[k].kind != TokenKind::Word) continue;
      if (eqUpper(tokens[k].text, "VIEW")) {
        isCreateView = true;
        break;
      }
      if (eqUpper(tokens[k].text, "TABLE")) {
        sawTable = true;
        continue;
      }
      if (sawTable && eqUpper(tokens[k].text, "AS") &&
          k + 1 < tokens.size() && tokens[k + 1].kind == TokenKind::Word &&
          (eqUpper(tokens[k + 1].text, "SELECT") || eqUpper(tokens[k + 1].text, "WITH"))) {
        isCreateTableAs = true;
        break;
      }
      if (eqUpper(tokens[k].text, "INDEX") || eqUpper(tokens[k].text, "SCHEMA") ||
          eqUpper(tokens[k].text, "DATABASE")) {
        break;
      }
    }
  }

  int parenDepth = 0;
  bool overPending = false;
  int overParenDepth = -1;
  bool sawValuesOrSet = false;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++parenDepth;
      if (overPending && overParenDepth < 0) {
        overParenDepth = parenDepth;
        overPending = false;
      }
      continue;
    }
    if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (parenDepth == overParenDepth) overParenDepth = -1;
      if (parenDepth > 0) --parenDepth;
      continue;
    }
    if (t.kind != TokenKind::Word) continue;
    const std::string_view w = t.text;

    if (eqUpper(w, "OVER")) { overPending = true; continue; }
    if (overParenDepth >= 0 && parenDepth >= overParenDepth && eqUpper(w, "EXCLUDE")) {
      return true;
    }
    if (eqUpper(w, "FOR") && parenDepth == 0) {
      if (!isSelect) return true;
      bool validLock = false;
      std::size_t k = i + 1;
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "UPDATE")) {
        validLock = true;
        ++k;
      } else if (k < tokens.size() && tokens[k].kind == TokenKind::Word && eqUpper(tokens[k].text, "SHARE")) {
        validLock = true;
        ++k;
      } else if (k + 2 < tokens.size() && tokens[k].kind == TokenKind::Word &&
                 eqUpper(tokens[k].text, "NO") && eqUpper(tokens[k + 1].text, "KEY") &&
                 eqUpper(tokens[k + 2].text, "UPDATE")) {
        validLock = true;
        k += 3;
      } else if (k + 1 < tokens.size() && tokens[k].kind == TokenKind::Word &&
                 eqUpper(tokens[k].text, "KEY") && eqUpper(tokens[k + 1].text, "SHARE")) {
        validLock = true;
        k += 2;
      }
      if (!validLock) return true;
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word &&
          (eqUpper(tokens[k].text, "OF") || eqUpper(tokens[k].text, "WAIT"))) {
        return true;
      }
      if (k < tokens.size() && tokens[k].kind == TokenKind::Word) {
        if (eqUpper(tokens[k].text, "NOWAIT")) ++k;
        else if (eqUpper(tokens[k].text, "SKIP") && k + 1 < tokens.size() &&
                 eqUpper(tokens[k + 1].text, "LOCKED")) k += 2;
        else return true;
      }
      // Reject FOR UPDATE/SHARE combined with DISTINCT/GROUP/HAVING/OVER.
      for (const auto &tk : tokens) {
        if (tk.kind == TokenKind::Word &&
            (eqUpper(tk.text, "DISTINCT") || eqUpper(tk.text, "GROUP") ||
             eqUpper(tk.text, "HAVING") || eqUpper(tk.text, "OVER"))) {
          return true;
        }
      }
      continue;
    }
    if (eqUpper(w, "LOCK") ||
        eqUpper(w, "QUALIFY") || eqUpper(w, "PREWHERE") ||
        eqUpper(w, "WITHIN") ||
        eqUpper(w, "TABLESAMPLE") || eqUpper(w, "SAMPLE") || eqUpper(w, "PIVOT") ||
        eqUpper(w, "UNPIVOT") || eqUpper(w, "MATCH_RECOGNIZE") || eqUpper(w, "CONNECT") ||
        eqUpper(w, "PRIOR") || (!isInsert && eqUpper(w, "CONFLICT")) ||
        (!isInsert && eqUpper(w, "DUPLICATE")) ||
        eqUpper(w, "IGNORE") || (!isCreateView && eqUpper(w, "REPLACE")) ||
        eqUpper(w, "OUTFILE") || eqUpper(w, "DUMPFILE") || eqUpper(w, "COLLATE") ||
        eqUpper(w, "ESCAPE") || eqUpper(w, "SIMILAR") || eqUpper(w, "REGEX") ||
        eqUpper(w, "REGEXP") || eqUpper(w, "RLIKE") ||
        eqUpper(w, "OVERLAY") || eqUpper(w, "POSITION") || eqUpper(w, "JSON_TABLE") ||
        eqUpper(w, "UNNEST") || eqUpper(w, "GENERATED") || eqUpper(w, "AUTO_INCREMENT") ||
        eqUpper(w, "IDENTITY") || eqUpper(w, "REFERENCES") || eqUpper(w, "FOREIGN")) {
      return true;
    }
    if (isMerge && (eqUpper(w, "OUTPUT") || eqUpper(w, "SIGNAL") || eqUpper(w, "LOG") ||
                    (eqUpper(w, "BY") && i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                     (eqUpper(tokens[i + 1].text, "SOURCE") || eqUpper(tokens[i + 1].text, "TARGET"))))) {
      return true;
    }
    if (eqUpper(w, "AT") && i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
        eqUpper(tokens[i + 1].text, "TIME")) {
      return true;
    }
    if (isSelect && (eqUpper(w, "PERCENT") || eqUpper(w, "TIES"))) return true;
    if (isSelect && eqUpper(w, "INTO")) return true;
    if (isInsert && (eqUpper(w, "VALUES") || eqUpper(w, "SET"))) sawValuesOrSet = true;
    if (isInsert && sawValuesOrSet && eqUpper(w, "ON")) {
      const bool okConflict = i + 1 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                              eqUpper(tokens[i + 1].text, "CONFLICT");
      const bool okDupKey = i + 3 < tokens.size() && tokens[i + 1].kind == TokenKind::Word &&
                            eqUpper(tokens[i + 1].text, "DUPLICATE") &&
                            tokens[i + 2].kind == TokenKind::Word &&
                            eqUpper(tokens[i + 2].text, "KEY") &&
                            tokens[i + 3].kind == TokenKind::Word &&
                            eqUpper(tokens[i + 3].text, "UPDATE");
      if (!okConflict && !okDupKey) return true;
    }
    if (isInsert && eqUpper(w, "CONFLICT") && i + 2 < tokens.size() &&
        tokens[i + 1].kind == TokenKind::Word && eqUpper(tokens[i + 1].text, "ON") &&
        tokens[i + 2].kind == TokenKind::Word && eqUpper(tokens[i + 2].text, "CONSTRAINT")) {
      return true;
    }
    if (isCreate && !isCreateView && (eqUpper(w, "CHECK") || eqUpper(w, "LIKE"))) return true;
    if (isCreate && !isCreateView && !isCreateTableAs && parenDepth == 0 && eqUpper(w, "AS")) return true;
    if (isCreateTableAs && eqUpper(w, "DATA")) return true;
    if (isCreate && !isCreateView && parenDepth == 0 && eqUpper(w, "DEFAULT")) return true;
    if ((isDrop || isTruncate || isCreate || isAlter) &&
        (eqUpper(w, "CONCURRENTLY") || eqUpper(w, "PURGE") || eqUpper(w, "ONLY"))) {
      return true;
    }
  }
  return false;
}

void appendTokensFromGreen(const cst::GreenNode &node,
                           std::size_t &off,
                           std::vector<Token> &out,
                           std::size_t depth = 0) {
  if (depth > 128) return;
  auto emitTrivia = [&](const std::vector<cst::GreenTrivia> &trivia) {
    for (const auto &tr : trivia) {
      if (tr.kind == cst::SyntaxKind::LineCommentTrivia ||
          tr.kind == cst::SyntaxKind::BlockCommentTrivia) {
        out.push_back({TokenKind::Comment, {off, off + tr.text.size()}, tr.text});
      }
      off += tr.text.size();
    }
  };
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(ch)) {
      const auto &tk = std::get<std::shared_ptr<const cst::GreenToken>>(ch);
      if (!tk) continue;
      emitTrivia(tk->leadingTrivia);
      if (tk->kind != cst::SyntaxKind::EndOfFile && !tk->text.empty()) {
        out.push_back({tk->tokenKind,
                       {off, off + tk->text.size()},
                       tk->value.empty() ? tk->text : tk->value});
        off += tk->text.size();
      }
      emitTrivia(tk->trailingTrivia);
    } else if (const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch)) {
      appendTokensFromGreen(*sub, off, out, depth + 1);
    }
  }
}

} // namespace

namespace cst_model_detail {

std::vector<std::string> parseQualifiedName(TokenCursor &cur, SourceRange &range) {
  std::vector<std::string> parts;
  if (!isIdentToken(cur.peek())) return parts;
  const auto first = cur.take();
  range = first.range;
  parts.push_back(stripIdentQuotes(first.text));
  while (cur.eatSym(".")) {
    if (!isIdentToken(cur.peek())) break;
    const auto next = cur.take();
    parts.push_back(stripIdentQuotes(next.text));
    range.end = next.range.end;
  }
  return parts;
}

ModelLoweringCtx::ModelLoweringCtx(ModelProgram &program,
                                   std::vector<QueryId> &bindingOrder,
                                   std::vector<Diagnostic> &diagnostics,
                                   Dialect dialect,
                                   const CatalogSnapshot *catalog,
                                   const NameResolutionContext &names)
    : program(program),
      bindingOrder(bindingOrder),
      diagnostics(diagnostics),
      dialect(dialect),
      catalog(catalog),
      names(names) {}

QueryId ModelLoweringCtx::allocateQuery(StatementKind kind, SourceRange origin) {
  ModelStatement q;
  q.id = static_cast<QueryId>(program.queries.size() + 1);
  q.kind = kind;
  q.origin = origin;
  q.context = names;
  q.expressions.emplace_back(); // Reserve ExprId 0.
  program.queries.push_back(std::move(q));
  return static_cast<QueryId>(program.queries.size());
}

std::vector<ScopeFrame> ModelLoweringCtx::snapshotFrames(
    const std::vector<ScopeFrame> &outerFrames,
    const ModelStatement &q) const {
  std::vector<ScopeFrame> frames = outerFrames;
  frames.push_back({q.id, q.tables});
  return frames;
}

std::shared_ptr<const TableDefinition> ModelLoweringCtx::buildOutputDefinition(QueryId queryId) const {
  if (queryId == 0 || queryId > program.queries.size()) return {};
  const auto &q = program.queries[queryId - 1];
  if (q.setOperation && q.setOperation->left != 0) {
    return buildOutputDefinition(q.setOperation->left);
  }
  auto def = std::make_shared<TableDefinition>();
  for (const auto &proj : q.projections) {
    if (proj.expression == 0 || proj.expression >= q.expressions.size()) continue;
    const auto &expr = q.expressions[proj.expression];
    if (expr.kind == ModelExprKind::Star) {
      if (expr.name.empty()) {
        for (const auto &t : q.tables) {
          if (!t.definition) {
            def->complete = false;
            def->arityKnown = false;
            continue;
          }
          for (const auto &col : t.definition->columns) {
            def->columns.push_back(col);
          }
        }
      } else {
        const std::string &qual = expr.name.back();
        for (const auto &t : q.tables) {
          const std::string_view eff = !t.alias.empty() ? std::string_view(t.alias)
                                                        : (!t.name.empty() ? std::string_view(t.name.back()) : std::string_view{});
          if (eqUpper(eff, upperCopy(qual)) && t.definition) {
            for (const auto &col : t.definition->columns) {
              def->columns.push_back(col);
            }
          }
        }
      }
      continue;
    }
    ColumnDefinition col;
    if (!proj.alias.empty()) {
      col.name = proj.alias;
    } else if (expr.kind == ModelExprKind::Name && !expr.name.empty()) {
      col.name = expr.name.back();
    } else if (expr.kind == ModelExprKind::Call && !expr.value.empty()) {
      col.name = expr.value;
    } else {
      col.name = "column_" + std::to_string(def->columns.size() + 1);
    }
    col.type = expr.type;
    if (expr.binding && expr.binding->table < q.tables.size()) {
      const auto &srcTbl = q.tables[expr.binding->table];
      if (srcTbl.definition && expr.binding->column < srcTbl.definition->columns.size()) {
        const auto &srcCol = srcTbl.definition->columns[expr.binding->column];
        if (col.type == ValueType::Unknown) col.type = srcCol.type;
        col.sqlType = srcCol.sqlType;
        col.nonNullKnown = srcCol.nonNullKnown;
      }
    }
    def->columns.push_back(std::move(col));
  }
  return def;
}

std::vector<ModelProjection> ModelLoweringCtx::lowerSelectItemListRef(
    QueryId qid,
    cst::SyntaxRef itemList,
    const CteMap &ctes,
    const std::vector<ScopeFrame> &outerFrames,
    int depth) {
  std::vector<ModelProjection> out;
  if (!itemList) return out;
  for (const auto item : itemList.childrenAs<cst::SelectItemRef>()) {
    const auto kids = directChildren(item);
    if (kids.empty()) continue;
    const ExprId eid = lowerExprRef(qid, kids[0], ctes, outerFrames, depth + 1);
    if (!eid) continue;
    ModelProjection proj;
    proj.expression = eid;
    if (kids.size() >= 3 && isWordRef(kids[1], "AS") && isIdentRef(kids[2])) {
      proj.alias = stripIdentQuotes(kids[2].text());
      proj.aliasOrigin = shiftedRange(kids[2]);
    } else if (kids.size() >= 2 && isIdentRef(kids[1])) {
      proj.alias = stripIdentQuotes(kids[1].text());
      proj.aliasOrigin = shiftedRange(kids[1]);
      proj.implicitAlias = true;
    }
    out.push_back(std::move(proj));
  }
  return out;
}

std::vector<OrderItem> ModelLoweringCtx::lowerOrderByClauseRef(
    QueryId qid,
    cst::OrderByClauseRef orderClause,
    const CteMap &ctes,
    const std::vector<ScopeFrame> &outerFrames,
    int depth) {
  std::vector<OrderItem> out;
  const auto kids = directChildren(orderClause);
  std::size_t idx = 0;
  if (idx < kids.size() && isWordRef(kids[idx], "ORDER")) ++idx;
  if (idx < kids.size() && isWordRef(kids[idx], "BY")) ++idx;
  while (idx < kids.size()) {
    if (isSymRef(kids[idx], ",")) { ++idx; continue; }
    OrderItem oi;
    oi.expression = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1);
    if (idx < kids.size()) {
      if (isWordRef(kids[idx], "DESC")) { oi.descending = true; ++idx; }
      else if (isWordRef(kids[idx], "ASC")) { oi.explicitAscending = true; ++idx; }
    }
    if (idx + 1 < kids.size() && isWordRef(kids[idx], "NULLS") &&
        (isWordRef(kids[idx + 1], "FIRST") || isWordRef(kids[idx + 1], "LAST"))) {
      oi.nulls = upperCopy(kids[idx + 1].text());
      idx += 2;
    }
    if (oi.expression) out.push_back(std::move(oi));
  }
  return out;
}

std::size_t ModelLoweringCtx::addTableRefFromCst(QueryId qid,
                                                 cst::SyntaxRef tableNode,
                                                 cst::SyntaxRef aliasTok,
                                                 const CteMap &ctes,
                                                 const std::vector<ScopeFrame> &outerFrames,
                                                 int depth) {
  ModelTable mt;
  if (auto sub = tableNode.as<cst::SubqueryExprRef>()) {
    mt.sourceNameOrigin = shiftedRange(*sub);
    if (depth < 16) {
      if (auto inner = sub->innerStatement()) {
        mt.query = lowerSelectOrWithRef(*inner, ctes, outerFrames, depth + 1);
        mt.definition = buildOutputDefinition(mt.query);
      }
    }
  } else if (auto qn = tableNode.as<cst::QualifiedNameRef>()) {
    std::vector<bool> quoted;
    bool star = false;
    readQualifiedNameRef(*qn, mt.name, quoted, star);
    mt.sourceNameOrigin = shiftedRange(*qn);
    if (mt.name.size() == 1) {
      const auto it = ctes.find(upperCopy(mt.name.front()));
      if (it != ctes.end()) {
        mt.query = it->second.query;
        mt.definition = it->second.definition;
      }
    }
    if (!mt.definition && catalog && !mt.name.empty()) {
      if (auto found = catalog->findTable(names, mt.name)) {
        mt.definition = std::make_shared<TableDefinition>(*found);
      }
    }
  } else if (isIdentRef(tableNode)) {
    mt.name.push_back(stripIdentQuotes(tableNode.text()));
    mt.sourceNameOrigin = shiftedRange(tableNode);
    const auto it = ctes.find(upperCopy(mt.name.front()));
    if (it != ctes.end()) {
      mt.query = it->second.query;
      mt.definition = it->second.definition;
    }
    if (!mt.definition && catalog) {
      if (auto found = catalog->findTable(names, mt.name)) {
        mt.definition = std::make_shared<TableDefinition>(*found);
      }
    }
  }

  if (aliasTok) {
    mt.aliasOrigin = shiftedRange(aliasTok);
    mt.alias = stripIdentQuotes(aliasTok.text());
  }

  auto &q = program.queries[qid - 1];
  const std::size_t idx = q.tables.size();
  const std::string scopeName = !mt.alias.empty() ? mt.alias
                                                  : (!mt.name.empty() ? mt.name.back() : std::string{});
  if (!scopeName.empty()) {
    q.scope.tables.push_back({scopeName, idx});
  }
  q.tables.push_back(std::move(mt));
  return idx;
}

void ModelLoweringCtx::appendFromClauseRef(QueryId qid,
                                           cst::FromClauseRef fromClause,
                                           const CteMap &ctes,
                                           const std::vector<ScopeFrame> &outerFrames,
                                           int depth) {
  const auto kids = directChildren(fromClause);
  std::size_t idx = 0;
  if (idx < kids.size() && isWordRef(kids[idx], "FROM")) ++idx;
  while (idx < kids.size()) {
    if (isSymRef(kids[idx], ",")) { ++idx; continue; }
    bool isLat = false;
    if (isWordRef(kids[idx], "LATERAL")) { isLat = true; ++idx; }
    if (idx >= kids.size()) break;
    const auto tblNode = kids[idx++];
    if (isLat && tblNode.kind() != cst::SyntaxKind::SubqueryExpression) {
      hadUnsupportedFeature = true;
      return;
    }
    cst::SyntaxRef aliasTok;
    if (idx + 1 < kids.size() && isWordRef(kids[idx], "AS") && isIdentRef(kids[idx + 1])) {
      aliasTok = kids[idx + 1];
      idx += 2;
    } else if (idx < kids.size() && isTableAliasCandidate(kids[idx])) {
      aliasTok = kids[idx++];
    }
    const auto tblFrames = isLat ? snapshotFrames(outerFrames, program.queries[qid - 1]) : outerFrames;
    const std::size_t tblIdx = addTableRefFromCst(qid, tblNode, aliasTok, ctes, tblFrames, depth + 1);
    auto &q = program.queries[qid - 1];
    if (q.from == 0) {
      ModelRelation leaf;
      leaf.table = tblIdx;
      leaf.join = JoinKind::First;
      leaf.lateral = isLat;
      q.relations.push_back(std::move(leaf));
      q.from = static_cast<RelationId>(q.relations.size());
    } else {
      ModelRelation rhsLeaf;
      rhsLeaf.table = tblIdx;
      rhsLeaf.join = JoinKind::Cross;
      rhsLeaf.lateral = isLat;
      q.relations.push_back(std::move(rhsLeaf));
      const RelationId rhsRel = static_cast<RelationId>(q.relations.size());
      ModelRelation joinRel;
      joinRel.left = q.from;
      joinRel.right = rhsRel;
      joinRel.table = tblIdx;
      joinRel.join = JoinKind::Cross;
      joinRel.comma = true;
      joinRel.lateral = isLat;
      if (isLat) joinRel.sourceLateralKeyword = true;
      q.relations.push_back(std::move(joinRel));
      q.from = static_cast<RelationId>(q.relations.size());
    }
  }
}

void ModelLoweringCtx::appendJoinClauseRef(QueryId qid,
                                           cst::JoinClauseRef jc,
                                           const CteMap &ctes,
                                           const std::vector<ScopeFrame> &outerFrames,
                                           int depth) {
  const auto kids = directChildren(jc);
  std::size_t idx = 0;
  bool isNatural = false;
  bool isOuter = false;
  bool isApply = false;
  bool isLat = false;
  JoinKind jk = JoinKind::Inner;
  while (idx < kids.size() && kids[idx].isToken() &&
         kids[idx].greenToken()->tokenKind == TokenKind::Word) {
    const std::string_view w = kids[idx].text();
    if (eqUpper(w, "INNER")) { jk = JoinKind::Inner; ++idx; }
    else if (eqUpper(w, "LEFT")) { jk = JoinKind::Left; ++idx; }
    else if (eqUpper(w, "RIGHT")) { jk = JoinKind::Right; ++idx; }
    else if (eqUpper(w, "FULL")) { jk = JoinKind::Full; ++idx; }
    else if (eqUpper(w, "CROSS")) { jk = JoinKind::Cross; ++idx; }
    else if (eqUpper(w, "NATURAL")) { isNatural = true; ++idx; }
    else if (eqUpper(w, "OUTER")) { isOuter = true; ++idx; }
    else break;
  }
  if (idx < kids.size() && isWordRef(kids[idx], "APPLY")) {
    isApply = true;
    isLat = true;
    if (isOuter) jk = JoinKind::Left;
    ++idx;
  } else if (idx < kids.size() && isWordRef(kids[idx], "JOIN")) {
    ++idx;
  }
  if (idx < kids.size() && isWordRef(kids[idx], "LATERAL")) {
    isLat = true;
    ++idx;
  }
  if (idx >= kids.size()) return;

  const auto tblNode = kids[idx++];
  if (isLat && tblNode.kind() != cst::SyntaxKind::SubqueryExpression) {
    hadUnsupportedFeature = true;
    return;
  }
  cst::SyntaxRef aliasTok;
  if (idx + 1 < kids.size() && isWordRef(kids[idx], "AS") && isIdentRef(kids[idx + 1])) {
    aliasTok = kids[idx + 1];
    idx += 2;
  } else if (idx < kids.size() && isTableAliasCandidate(kids[idx])) {
    aliasTok = kids[idx++];
  }
  const auto tblFrames = isLat ? snapshotFrames(outerFrames, program.queries[qid - 1]) : outerFrames;
  const std::size_t rhsTbl = addTableRefFromCst(qid, tblNode, aliasTok, ctes, tblFrames, depth + 1);
  auto &q = program.queries[qid - 1];
  ModelRelation rhsLeaf;
  rhsLeaf.table = rhsTbl;
  rhsLeaf.join = jk;
  rhsLeaf.lateral = isLat;
  q.relations.push_back(std::move(rhsLeaf));
  const RelationId rhsRel = static_cast<RelationId>(q.relations.size());

  ModelRelation joinRel;
  joinRel.left = q.from;
  joinRel.right = rhsRel;
  joinRel.table = rhsTbl;
  joinRel.join = jk;
  joinRel.natural = isNatural;
  joinRel.lateral = isLat;
  if (isApply) joinRel.implicitLateral = true;
  else if (isLat) joinRel.sourceLateralKeyword = true;
  if (idx < kids.size() && isWordRef(kids[idx], "ON")) {
    ++idx;
    if (idx < kids.size()) {
      const ExprId cond = lowerExprRef(qid, kids[idx], ctes, outerFrames, depth + 1);
      auto &qm = program.queries[qid - 1];
      joinRel.condition = cond;
      qm.tables[rhsTbl].condition = cond;
    }
  } else if (idx + 1 < kids.size() && isWordRef(kids[idx], "USING")) {
    for (const auto u : kids[idx + 1].children()) {
      std::string col;
      if (extractSingleIdent(u, col)) {
        joinRel.usingColumns.push_back(std::move(col));
      }
    }
  }
  program.queries[qid - 1].relations.push_back(std::move(joinRel));
  program.queries[qid - 1].from = static_cast<RelationId>(program.queries[qid - 1].relations.size());
}

QueryId ModelLoweringCtx::lowerSingleSelectClauses(const std::vector<cst::SyntaxRef> &clauses,
                                                   SourceRange origin,
                                                   const CteMap &ctes,
                                                   const std::vector<ScopeFrame> &outerFrames,
                                                   int depth) {
  const QueryId qid = allocateQuery(StatementKind::Select, origin);

  cst::SelectClauseRef selClause;
  cst::FromClauseRef fromClause;
  std::vector<cst::JoinClauseRef> joinClauses;
  cst::WhereClauseRef whereClause;
  cst::GroupByClauseRef groupClause;
  cst::HavingClauseRef havingClause;
  cst::WindowClauseRef windowClause;
  cst::OrderByClauseRef orderClause;
  cst::LimitClauseRef limitClause;

  for (const auto c : clauses) {
    switch (c.kind()) {
    case cst::SyntaxKind::SelectClause: selClause = cst::SelectClauseRef(c); break;
    case cst::SyntaxKind::FromClause: fromClause = cst::FromClauseRef(c); break;
    case cst::SyntaxKind::JoinClause: joinClauses.emplace_back(c); break;
    case cst::SyntaxKind::WhereClause: whereClause = cst::WhereClauseRef(c); break;
    case cst::SyntaxKind::GroupByClause: groupClause = cst::GroupByClauseRef(c); break;
    case cst::SyntaxKind::HavingClause: havingClause = cst::HavingClauseRef(c); break;
    case cst::SyntaxKind::WindowClause: windowClause = cst::WindowClauseRef(c); break;
    case cst::SyntaxKind::OrderByClause: orderClause = cst::OrderByClauseRef(c); break;
    case cst::SyntaxKind::LimitClause: limitClause = cst::LimitClauseRef(c); break;
    default: break;
    }
  }

  // FROM & JOIN first so column binding resolves table aliases in SELECT/WHERE/etc.
  if (fromClause) {
    appendFromClauseRef(qid, fromClause, ctes, outerFrames, depth);
  }
  for (const auto jc : joinClauses) {
    appendJoinClauseRef(qid, jc, ctes, outerFrames, depth);
  }

  // SELECT list (including DISTINCT ON (...) and TOP <n>)
  if (selClause) {
    const auto sKids = directChildren(selClause);
    for (std::size_t i = 0; i < sKids.size(); ++i) {
      const auto c = sKids[i];
      if (c.kind() == cst::SyntaxKind::SelectItemList) break;
      if (isWordRef(c, "DISTINCT")) {
        program.queries[qid - 1].distinct = true;
        if (i + 2 < sKids.size() && isWordRef(sKids[i + 1], "ON") &&
            sKids[i + 2].kind() == cst::SyntaxKind::ParenthesizedGroup) {
          for (const auto item : sKids[i + 2].children()) {
            if (isSkippableRef(item) || isSymRef(item, "(") ||
                isSymRef(item, ")") || isSymRef(item, ",")) {
              continue;
            }
            if (const ExprId eid = lowerExprRef(qid, item, ctes, outerFrames, depth + 1)) {
              program.queries[qid - 1].distinctOn.push_back(eid);
            }
          }
          i += 2;
        }
      } else if (isWordRef(c, "TOP") && i + 1 < sKids.size() &&
                 sKids[i + 1].kind() != cst::SyntaxKind::SelectItemList) {
        const ExprId lim = lowerExprRef(qid, sKids[i + 1], ctes, outerFrames, depth + 1);
        program.queries[qid - 1].limit = lim;
        program.queries[qid - 1].limitSyntax = LimitSyntax::Top;
        ++i;
      }
    }
    auto projs = lowerSelectItemListRef(qid, selClause.itemList(), ctes, outerFrames, depth + 1);
    program.queries[qid - 1].projections = std::move(projs);
  }

  // WHERE
  if (whereClause) {
    const auto kids = directChildren(whereClause);
    for (const auto c : kids) {
      if (isWordRef(c, "WHERE")) continue;
      const ExprId w = lowerExprRef(qid, c, ctes, outerFrames, depth + 1);
      program.queries[qid - 1].where = w;
      break;
    }
  }

  // GROUP BY (including ROLLUP / CUBE / GROUPING SETS)
  if (groupClause) {
    const auto kids = directChildren(groupClause);
    std::size_t idx = 0;
    if (idx < kids.size() && isWordRef(kids[idx], "GROUP")) ++idx;
    if (idx < kids.size() && isWordRef(kids[idx], "BY")) ++idx;
    if (idx < kids.size() && (isWordRef(kids[idx], "ALL") || isWordRef(kids[idx], "DISTINCT"))) {
      program.queries[qid - 1].groupQuantifier = GroupingSetQuantifier{
          isWordRef(kids[idx], "DISTINCT") ? GroupingQuantifier::Distinct : GroupingQuantifier::All,
          shiftedRange(kids[idx])};
      ++idx;
    }
    bool advanced = false;
    std::vector<std::vector<ExprId>> sets;
    while (idx < kids.size()) {
      if (isSymRef(kids[idx], ",")) { ++idx; continue; }
      if (idx + 2 < kids.size() && isWordRef(kids[idx], "GROUPING") &&
          isWordRef(kids[idx + 1], "SETS") &&
          kids[idx + 2].kind() == cst::SyntaxKind::ParenthesizedGroup) {
        advanced = true;
        for (const auto item : kids[idx + 2].children()) {
          if (isSkippableRef(item) || isSymRef(item, "(") ||
              isSymRef(item, ")") || isSymRef(item, ",")) continue;
          std::vector<ExprId> g;
          if (item.kind() == cst::SyntaxKind::ParenthesizedGroup) {
            for (const auto inner : item.children()) {
              if (isSkippableRef(inner) || isSymRef(inner, "(") ||
                  isSymRef(inner, ")") || isSymRef(inner, ",")) continue;
              if (const ExprId eid = lowerExprRef(qid, inner, ctes, outerFrames, depth + 1)) g.push_back(eid);
            }
          } else if (const ExprId eid = lowerExprRef(qid, item, ctes, outerFrames, depth + 1)) {
            g.push_back(eid);
          }
          if (sets.size() >= 64) { hadUnsupportedFeature = true; break; }
          sets.push_back(std::move(g));
        }
        idx += 3;
        continue;
      }
      if (auto fn = kids[idx].as<cst::FunctionCallRef>()) {
        const auto fnKids = directChildren(*fn);
        std::string fnName;
        if (!fnKids.empty()) {
          if (auto qn = fnKids[0].as<cst::QualifiedNameRef>()) {
            std::vector<std::string> parts;
            std::vector<bool> quoted;
            bool star = false;
            readQualifiedNameRef(*qn, parts, quoted, star);
            if (parts.size() == 1 && !quoted.front()) fnName = upperCopy(parts.front());
          } else if (isIdentRef(fnKids[0])) {
            fnName = upperCopy(fnKids[0].text());
          }
        }
        if (fnName == "ROLLUP" || fnName == "CUBE") {
          const bool isCube = (fnName == "CUBE");
          advanced = true;
          std::vector<ExprId> units;
          if (auto al = fn->argumentList()) {
            for (const auto a : directChildren(al)) {
              if (isSymRef(a, "(") || isSymRef(a, ")") || isSymRef(a, ",")) continue;
              if (const ExprId eid = lowerExprRef(qid, a, ctes, outerFrames, depth + 1)) units.push_back(eid);
            }
          }
          if (isCube) {
            sets = {{}};
            for (ExprId u : units) {
              const std::size_t n = sets.size();
              if (n * 2 > 64) { hadUnsupportedFeature = true; break; }
              for (std::size_t s = 0; s < n; ++s) {
                auto copy = sets[s];
                copy.push_back(u);
                sets.push_back(std::move(copy));
              }
            }
          } else {
            std::vector<ExprId> all = units;
            sets.push_back(all);
            while (!all.empty()) { all.pop_back(); sets.push_back(all); }
          }
          ++idx;
          continue;
        }
      }
      if (const ExprId gid = lowerExprRef(qid, kids[idx++], ctes, outerFrames, depth + 1)) {
        program.queries[qid - 1].groupBy.push_back(gid);
      }
    }
    if (advanced) {
      auto &gb = program.queries[qid - 1].groupBy;
      for (const auto &set : sets)
        for (const ExprId id : set)
          if (std::find(gb.begin(), gb.end(), id) == gb.end()) gb.push_back(id);
      program.queries[qid - 1].groupingSets = std::move(sets);
    }
  }

  // Named WINDOW w AS (...)
  if (windowClause) {
    const auto kids = directChildren(windowClause);
    std::size_t idx = 0;
    if (idx < kids.size() && isWordRef(kids[idx], "WINDOW")) ++idx;
    while (idx < kids.size()) {
      if (isSymRef(kids[idx], ",")) { ++idx; continue; }
      if (!isIdentRef(kids[idx])) break;
      ModelStatement::NamedWindow nw;
      nw.name = stripIdentQuotes(kids[idx].text());
      nw.origin = shiftedRange(kids[idx++]);
      if (idx < kids.size() && isWordRef(kids[idx], "AS")) ++idx;
      if (idx < kids.size() && isSymRef(kids[idx], "(")) {
        SmallRefVec<16> body;
        ++idx;
        int pd = 1;
        while (idx < kids.size() && pd > 0) {
          if (isSymRef(kids[idx], "(")) ++pd;
          else if (isSymRef(kids[idx], ")")) { if (--pd == 0) { ++idx; break; } }
          body.push_back(kids[idx++]);
        }
        parseWindowSpecFromKids(body, 0, nw.specification, nw.keys, qid, ctes, outerFrames, depth + 1);
      }
      program.queries[qid - 1].namedWindows.push_back(std::move(nw));
    }
    // Resolve bare OVER w references on expressions already lowered in this query.
    auto &qm = program.queries[qid - 1];
    for (auto &expr : qm.expressions) {
      if (expr.kind != ModelExprKind::Window) continue;
      if (!expr.ext || !expr.ext->windowSource || !expr.ext->windowSource->bare) continue;
      const auto &refName = expr.ext->windowSource->reference;
      for (const auto &nw : qm.namedWindows) {
        if (eqUpper(nw.name, upperCopy(refName))) {
          const ExprId base = expr.operands.empty() ? 0 : expr.operands.front();
          expr.extraMut().window = nw.specification;
          expr.operands.clear();
          if (base) expr.operands.push_back(base);
          expr.operands.insert(expr.operands.end(), nw.keys.begin(), nw.keys.end());
          break;
        }
      }
    }
  }

  // HAVING
  if (havingClause) {
    const auto kids = directChildren(havingClause);
    for (const auto c : kids) {
      if (isWordRef(c, "HAVING")) continue;
      const ExprId h = lowerExprRef(qid, c, ctes, outerFrames, depth + 1);
      program.queries[qid - 1].having = h;
      break;
    }
  }

  // ORDER BY
  if (orderClause) {
    auto orders = lowerOrderByClauseRef(qid, orderClause, ctes, outerFrames, depth + 1);
    program.queries[qid - 1].orderBy = std::move(orders);
  }

  // LIMIT / OFFSET / FETCH
  if (limitClause) {
    parseTrailingLimitRef(limitClause, *this, qid, ctes, outerFrames, depth + 1);
  }

  bindingOrder.push_back(qid);
  return qid;
}

QueryId ModelLoweringCtx::lowerSelectOrWithClauses(const std::vector<cst::SyntaxRef> &allClauses,
                                                   SourceRange origin,
                                                   const CteMap &parentCtes,
                                                   const std::vector<ScopeFrame> &outerFrames,
                                                   int depth) {
  if (allClauses.empty() || depth > 16) return 0;
  CteMap ctes = parentCtes;
  std::vector<ModelStatement::CTE> loweredCtes;
  bool recursiveWith = false;

  std::size_t startIdx = 0;
  if (allClauses[0].kind() == cst::SyntaxKind::WithClause) {
    const auto withClause = cst::WithClauseRef(allClauses[0]);
    for (const auto c : withClause.children()) {
      if (isWordRef(c, "RECURSIVE")) { recursiveWith = true; break; }
    }
    for (const auto cteRef : withClause.ctes()) {
      const auto kids = directChildren(cteRef);
      if (kids.empty()) continue;
      std::size_t idx = 0;
      ModelStatement::CTE cte;
      cte.name = stripIdentQuotes(kids[idx++].text());
      if (idx < kids.size() && kids[idx].kind() == cst::SyntaxKind::ParenthesizedGroup) {
        for (const auto colTok : kids[idx++].children()) {
          std::string colName;
          SourceRange colRange{};
          if (extractSingleIdent(colTok, colName, &colRange, baseOffset)) {
            cte.columns.push_back(std::move(colName));
            cte.columnOrigins.push_back(colRange);
          }
        }
      }
      if (idx < kids.size() && isWordRef(kids[idx], "AS")) ++idx;
      if (idx < kids.size() && isWordRef(kids[idx], "MATERIALIZED")) {
        cte.materialization = CteMaterialization::Materialized;
        ++idx;
      } else if (idx + 1 < kids.size() && isWordRef(kids[idx], "NOT") &&
                 isWordRef(kids[idx + 1], "MATERIALIZED")) {
        cte.materialization = CteMaterialization::NotMaterialized;
        idx += 2;
      }
      if (idx < kids.size()) {
        if (auto sub = kids[idx].as<cst::SubqueryExprRef>()) {
          if (auto inner = sub->innerStatement()) {
            cte.query = lowerSelectOrWithRef(*inner, ctes, outerFrames, depth + 1);
          }
        }
      }
      auto def = std::make_shared<TableDefinition>();
      if (auto inferred = buildOutputDefinition(cte.query)) *def = *inferred;
      for (std::size_t i = 0; i < cte.columns.size(); ++i) {
        if (i < def->columns.size()) def->columns[i].name = cte.columns[i];
        else {
          ColumnDefinition col;
          col.name = cte.columns[i];
          col.type = ValueType::Unknown;
          def->columns.push_back(std::move(col));
        }
      }
      cte.definition = def;
      ctes[upperCopy(cte.name)] = {cte.name, cte.query, def};
      loweredCtes.push_back(std::move(cte));
    }
    startIdx = 1;
  }

  std::vector<std::vector<cst::SyntaxRef>> branches;
  std::vector<std::pair<SetKind, bool>> setKinds;
  std::vector<cst::SyntaxRef> curBranch;
  for (std::size_t i = startIdx; i < allClauses.size(); ++i) {
    const auto c = allClauses[i];
    if (c.kind() == cst::SyntaxKind::SetOperationClause) {
      branches.push_back(std::move(curBranch));
      curBranch.clear();
      const auto kids = directChildren(c);
      SetKind sk = SetKind::Union;
      bool isAll = false;
      if (!kids.empty()) {
        if (isWordRef(kids[0], "INTERSECT")) sk = SetKind::Intersect;
        else if (isWordRef(kids[0], "EXCEPT")) sk = SetKind::Except;
        if (kids.size() > 1 && isWordRef(kids[1], "ALL")) isAll = true;
      }
      setKinds.push_back({sk, isAll});
    } else {
      curBranch.push_back(c);
    }
  }
  branches.push_back(std::move(curBranch));

  if (branches.size() == 1) {
    const QueryId qid = lowerSingleSelectClauses(branches.front(), origin, ctes, outerFrames, depth);
    if (qid != 0 && !loweredCtes.empty()) {
      program.queries[qid - 1].origin.begin = origin.begin;
      program.queries[qid - 1].ctes = std::move(loweredCtes);
      program.queries[qid - 1].recursiveWith = recursiveWith;
    }
    return qid;
  }

  // Peel trailing ORDER BY / LIMIT off final branch onto outer SetOperation query.
  cst::OrderByClauseRef tailOrder;
  cst::LimitClauseRef tailLimit;
  auto &last = branches.back();
  while (!last.empty() &&
         (last.back().kind() == cst::SyntaxKind::OrderByClause ||
          last.back().kind() == cst::SyntaxKind::LimitClause)) {
    if (last.back().kind() == cst::SyntaxKind::LimitClause) {
      tailLimit = cst::LimitClauseRef(last.back());
    } else {
      tailOrder = cst::OrderByClauseRef(last.back());
    }
    last.pop_back();
  }

  auto branchRange = [&](const std::vector<cst::SyntaxRef> &br) -> SourceRange {
    if (br.empty()) return origin;
    return {shiftedRange(br.front()).begin, shiftedRange(br.back()).end};
  };

  QueryId acc = lowerSingleSelectClauses(branches[0], branchRange(branches[0]), ctes, outerFrames, depth + 1);
  for (std::size_t b = 1; b < branches.size(); ++b) {
    const QueryId rhs = lowerSingleSelectClauses(branches[b], branchRange(branches[b]), ctes, outerFrames, depth + 1);
    const SourceRange setOrigin = {origin.begin, branchRange(branches[b]).end};
    const QueryId parent = allocateQuery(StatementKind::Select, setOrigin);
    SetOperation op;
    op.kind = setKinds[b - 1].first;
    op.all = setKinds[b - 1].second;
    op.left = acc;
    op.right = rhs;
    op.origin = setOrigin;
    program.queries[parent - 1].setOperation = std::move(op);
    bindingOrder.push_back(parent);
    acc = parent;
  }

  if (!loweredCtes.empty()) {
    program.queries[acc - 1].ctes = std::move(loweredCtes);
    program.queries[acc - 1].recursiveWith = recursiveWith;
  }
  if (tailOrder) {
    auto orders = lowerOrderByClauseRef(acc, tailOrder, ctes, outerFrames, depth + 1);
    program.queries[acc - 1].orderBy = std::move(orders);
  }
  if (tailLimit) {
    parseTrailingLimitRef(tailLimit, *this, acc, ctes, outerFrames, depth + 1);
  }
  return acc;
}

QueryId ModelLoweringCtx::lowerSelectOrWithRef(cst::StatementRef stmt,
                                               const CteMap &parentCtes,
                                               const std::vector<ScopeFrame> &outerFrames,
                                               int depth) {
  std::vector<cst::SyntaxRef> clauses;
  std::vector<cst::SyntaxRef> trailingToks;
  for (const auto c : stmt.children()) {
    if (c.isNode()) clauses.push_back(c);
    else if (!isSkippableRef(c)) trailingToks.push_back(c);
  }
  const auto firstTok = stmt.firstToken();
  const auto lastTok = stmt.lastToken();
  const SourceRange origin = firstTok && lastTok
                                 ? shiftedSpan(firstTok.textRange().begin, lastTok.textRange().end)
                                 : shiftedRange(stmt);
  const QueryId qid = lowerSelectOrWithClauses(clauses, origin, parentCtes, outerFrames, depth);
  if (qid != 0 && !trailingToks.empty()) {
    for (std::size_t i = 0; i < trailingToks.size(); ++i) {
      if (!isWordRef(trailingToks[i], "FOR")) continue;
      ModelRowLock lock;
      lock.origin = shiftedRange(trailingToks[i]);
      std::size_t k = i + 1;
      if (k < trailingToks.size() && isWordRef(trailingToks[k], "UPDATE")) {
        lock.strength = RowLockStrength::Update;
        ++k;
      } else if (k < trailingToks.size() && isWordRef(trailingToks[k], "SHARE")) {
        lock.strength = RowLockStrength::Share;
        ++k;
      } else if (k + 2 < trailingToks.size() && isWordRef(trailingToks[k], "NO") &&
                 isWordRef(trailingToks[k + 1], "KEY") && isWordRef(trailingToks[k + 2], "UPDATE")) {
        lock.strength = RowLockStrength::NoKeyUpdate;
        k += 3;
      } else if (k + 1 < trailingToks.size() && isWordRef(trailingToks[k], "KEY") &&
                 isWordRef(trailingToks[k + 1], "SHARE")) {
        lock.strength = RowLockStrength::KeyShare;
        k += 2;
      } else {
        continue;
      }
      if (k < trailingToks.size() && isWordRef(trailingToks[k], "NOWAIT")) {
        lock.wait = RowLockWait::NoWait;
        ++k;
      } else if (k + 1 < trailingToks.size() && isWordRef(trailingToks[k], "SKIP") &&
                 isWordRef(trailingToks[k + 1], "LOCKED")) {
        lock.wait = RowLockWait::SkipLocked;
        k += 2;
      }
      if (k > 0) lock.origin.end = shiftedRange(trailingToks[k - 1]).end;
      program.queries[qid - 1].rowLocks.push_back(std::move(lock));
      i = k - 1;
    }
  }
  return qid;
}

QueryId ModelLoweringCtx::lowerSelectOrWith(const std::vector<TokenSlice> &tokens,
                                            const CteMap &parentCtes,
                                            const std::vector<ScopeFrame> &outerFrames,
                                            int depth) {
  if (tokens.empty() || depth > 16) return 0;
  std::string rebuilt;
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (i > 0) rebuilt.push_back(' ');
    rebuilt.append(tokens[i].text);
  }
  const auto parsed = cst::parseSqlCstDirect(dialect, rebuilt, {}, nullptr);
  if (!parsed.green) return 0;
  const auto script = cst::ScriptRef::root(parsed.green.get(), rebuilt);
  for (const auto st : script.statements()) {
    const std::size_t savedOffset = baseOffset;
    baseOffset = tokens.front().range.begin;
    const QueryId qid = lowerSelectOrWithRef(st, parentCtes, outerFrames, depth);
    baseOffset = savedOffset;
    return qid;
  }
  return 0;
}

std::optional<QueryId> ModelLoweringCtx::lowerStatementRef(cst::StatementRef stmt) {
  // Fast zero-alloc token scan for <= 64 tokens (covers nearly all DML/queries).
  struct FastTokenBuf {
    std::array<TokenSlice, 64> inlineBuf{};
    std::size_t count = 0;
    std::vector<TokenSlice> heapBuf;
    const TokenSlice *data() const noexcept { return heapBuf.empty() ? inlineBuf.data() : heapBuf.data(); }
    std::size_t size() const noexcept { return heapBuf.empty() ? count : heapBuf.size(); }
    bool empty() const noexcept { return size() == 0; }
    void push(TokenSlice t) {
      if (!heapBuf.empty()) { heapBuf.push_back(t); return; }
      if (count < inlineBuf.size()) { inlineBuf[count++] = t; return; }
      heapBuf.reserve(128);
      heapBuf.insert(heapBuf.end(), inlineBuf.begin(), inlineBuf.end());
      heapBuf.push_back(t);
    }
  };
  auto scanGreen = [](auto &&self, const cst::GreenNode &node, std::size_t &offset,
                      FastTokenBuf &out, std::size_t depth) -> void {
    if (depth > 96) return;
    for (const auto &ch : node.children) {
      if (std::holds_alternative<std::shared_ptr<const cst::GreenNode>>(ch)) {
        if (const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(ch)) {
          self(self, *sub, offset, out, depth + 1);
        }
      } else if (const auto &gt = std::get<std::shared_ptr<const cst::GreenToken>>(ch)) {
        if (!gt) continue;
        const std::size_t lead = gt->leadingWidthBytes();
        const std::size_t w = gt->widthBytes();
        if (gt->kind != cst::SyntaxKind::Semicolon &&
            gt->kind != cst::SyntaxKind::EndOfFile &&
            gt->tokenKind != TokenKind::Comment &&
            gt->tokenKind != TokenKind::End &&
            !gt->text.empty()) {
          const std::size_t tBegin = offset + lead;
          out.push({gt->tokenKind, gt->text, {tBegin, tBegin + gt->text.size()}});
        }
        offset += w;
      }
    }
  };

  const auto *green = stmt.greenNode();
  if (!green) return std::nullopt;
  FastTokenBuf fast;
  std::size_t off = baseOffset + stmt.offset();
  scanGreen(scanGreen, *green, off, fast, 0);
  if (fast.empty() || fast.data()[0].kind != TokenKind::Word) return std::nullopt;

  int parenDepth = 0;
  for (std::size_t i = 0; i < fast.size(); ++i) {
    const auto &t = fast.data()[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++parenDepth;
    else if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (--parenDepth < 0) return std::nullopt;
    }
  }
  if (parenDepth != 0) return std::nullopt;
  if (hasUnsupportedClauseTokens(fast.data(), fast.size())) return std::nullopt;

  const SourceRange origin = {fast.data()[0].range.begin, fast.data()[fast.size() - 1].range.end};
  const std::string_view head = fast.data()[0].text;
  hadUnsupportedFeature = false;
  auto finish = [&](std::optional<QueryId> r) -> std::optional<QueryId> {
    if (hadUnsupportedFeature) return std::nullopt;
    return r;
  };
  if (eqUpper(head, "SELECT") || eqUpper(head, "WITH")) {
    return finish(lowerSelectOrWithRef(stmt, {}, {}, 0));
  }
  if (eqUpper(head, "INSERT")) {
    if (auto ins = stmt.insertClause()) return finish(lowerInsertRef(*ins, origin));
    return std::nullopt;
  }
  if (eqUpper(head, "UPDATE")) {
    if (auto upd = stmt.updateClause()) return finish(lowerUpdateRef(*upd, origin));
    return std::nullopt;
  }
  if (eqUpper(head, "DELETE")) {
    if (auto del = stmt.deleteClause()) return finish(lowerDeleteRef(*del, origin));
    return std::nullopt;
  }
  if (eqUpper(head, "MERGE")) {
    if (auto mrg = stmt.mergeClause()) return finish(lowerMergeRef(*mrg, origin));
    return std::nullopt;
  }
  // DDL and transaction statements take TokenSlice vector.
  std::vector<TokenSlice> toks;
  toks.assign(fast.data(), fast.data() + fast.size());
  if (eqUpper(head, "CREATE")) return lowerCreateDdl(toks);
  if (eqUpper(head, "DROP")) return lowerDrop(toks);
  if (eqUpper(head, "TRUNCATE")) return lowerTruncate(toks);
  if (eqUpper(head, "ALTER")) return lowerAlterTable(toks);
  if (eqUpper(head, "BEGIN") || eqUpper(head, "START") || eqUpper(head, "COMMIT") ||
      eqUpper(head, "ROLLBACK") || eqUpper(head, "SAVEPOINT") || eqUpper(head, "RELEASE")) {
    return lowerTransaction(toks);
  }
  return std::nullopt;
}

} // namespace cst_model_detail

void populateCompilationFromGreen(const cst::GreenNode &green, Compilation &comp) {
  comp.tokens.clear();
  std::size_t off = 0;
  appendTokensFromGreen(green, off, comp.tokens);
  comp.tokens.push_back({TokenKind::End, {off, off}, ""});

  comp.statements.clear();
  comp.statements.reserve(comp.model.roots.size());
  for (const QueryId qid : comp.model.roots) {
    if (qid >= 1 && qid <= comp.model.queries.size()) {
      SelectStatement st;
      st.kind = comp.model.queries[qid - 1].kind;
      st.range = comp.model.queries[qid - 1].origin;
      comp.statements.push_back(std::move(st));
    }
  }
}

CstModelLoweringResult lowerCstToModel(const cst::GreenNode &root,
                                       std::string_view source,
                                       Dialect dialect,
                                       const CatalogSnapshot *catalog,
                                       NameResolutionContext names,
                                       LanguageOptions options) {
  CstModelLoweringResult out;
  out.program.sourceDialect = dialect;
  out.program.sourceExtension = options.extension;
  names.dialect = dialect;

  ModelLoweringCtx ctx(out.program, out.bindingOrder, out.diagnostics, dialect, catalog, names);
  bool allSupported = true;
  std::size_t stmtCount = 0;
  auto lowerOneStmt = [&](cst::StatementRef stmt) {
    const auto firstTok = stmt.firstToken();
    if (!firstTok) return;
    ++stmtCount;
    if (needsFineGrainedDirectCst(stmt)) {
      const std::string_view slice = stmt.fullText();
      const auto reparsed = cst::parseSqlCstDirect(dialect, slice, options, nullptr);
      if (!reparsed.green) {
        allSupported = false;
        return;
      }
      const auto script = cst::ScriptRef::root(reparsed.green.get(), slice);
      bool loweredAny = false;
      ctx.baseOffset = stmt.offset();
      for (const auto fineStmt : script.statements()) {
        if (!fineStmt.firstToken()) continue;
        loweredAny = true;
        collectMissingDiagnostics(fineStmt, out.diagnostics, ctx.baseOffset);
        if (auto rootId = ctx.lowerStatementRef(fineStmt)) {
          out.program.roots.push_back(*rootId);
        } else {
          allSupported = false;
        }
      }
      ctx.baseOffset = 0;
      if (!loweredAny) allSupported = false;
      return;
    }
    collectMissingDiagnostics(stmt, out.diagnostics, 0);
    if (auto rootId = ctx.lowerStatementRef(stmt)) {
      out.program.roots.push_back(*rootId);
    } else {
      allSupported = false;
    }
  };
  if (root.kind == cst::SyntaxKind::Statement) {
    lowerOneStmt(cst::StatementRef(cst::SyntaxRef::root(&root, source)));
  } else {
    const auto script = cst::ScriptRef::root(&root, source);
    for (const auto stmt : script.statements()) {
      lowerOneStmt(stmt);
    }
  }
  out.supported = (stmtCount > 0) && allSupported;
  return out;
}

CstModelLoweringResult lowerSqlCstToModel(Dialect dialect,
                                          std::string_view source,
                                          const CatalogSnapshot *catalog,
                                          NameResolutionContext names,
                                          LanguageOptions options) {
  const auto parsed = cst::parseSqlCst(dialect, source, options, /*cache=*/nullptr,
                                       /*preferMainParserEvents=*/false);
  if (!parsed.green) {
    CstModelLoweringResult empty;
    empty.program.sourceDialect = dialect;
    empty.diagnostics = parsed.diagnostics;
    return empty;
  }
  auto res = lowerCstToModel(*parsed.green, source, dialect, catalog, std::move(names), options);
  res.diagnostics.insert(res.diagnostics.begin(),
                         parsed.diagnostics.begin(),
                         parsed.diagnostics.end());
  return res;
}

std::unique_ptr<Compilation> compileCstDirectToAnalyzedModel(Dialect dialect,
                                                             std::string source,
                                                             LanguageOptions options,
                                                             const CatalogSnapshot *catalog,
                                                             NameResolutionContext names) {
  const auto parsed = cst::parseSqlCst(dialect, source, options, /*cache=*/nullptr,
                                       /*preferMainParserEvents=*/false);
  if (parsed.green && parsed.diagnostics.empty()) {
    return compileCstDirectFromGreen(dialect, std::move(source), *parsed.green, options, catalog,
                                     std::move(names));
  }
  names.dialect = dialect;
  auto comp = std::make_unique<Compilation>(dialect, std::move(source), options, "<cst-direct>");
  comp->names = names;
  comp->diagnostics = parsed.diagnostics;
  comp->syntaxValid = false;
  return comp;
}

std::unique_ptr<Compilation> compileCstDirectFromGreen(Dialect dialect,
                                                       std::string source,
                                                       const cst::GreenNode &green,
                                                       LanguageOptions options,
                                                       const CatalogSnapshot *catalog,
                                                       NameResolutionContext names) {
  names.dialect = dialect;
  auto comp = std::make_unique<Compilation>(dialect, std::move(source), options, "<cst-direct>");
  comp->names = names;
  auto lowered = lowerCstToModel(green, comp->source.text(), dialect, catalog, names, options);
  comp->model = std::move(lowered.program);
  comp->diagnostics = std::move(lowered.diagnostics);
  comp->syntaxValid = lowered.supported && comp->diagnostics.empty();
  if (comp->syntaxValid) {
    populateCompilationFromGreen(green, *comp);
    inferSqlTypes(*comp, lowered.bindingOrder, 0, 0);
    validateModelSemantics(*comp, lowered.bindingOrder);
  }
  return comp;
}

} // namespace quesail::sql::compiler
