// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_model_lowering_internal.hpp"
#include <algorithm>
#include <cctype>

namespace quesail::sql::compiler::cst_model_detail {

std::string upperCopy(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i]) {
      return false;
    }
  }
  return true;
}

std::string stripIdentQuotes(std::string_view raw, bool *quoted) {
  if (quoted) *quoted = false;
  if (raw.size() >= 2) {
    const char head = raw.front();
    const char tail = raw.back();
    if ((head == '"' && tail == '"') ||
        (head == '`' && tail == '`') ||
        (head == '[' && tail == ']')) {
      if (quoted) *quoted = true;
      std::string out;
      out.reserve(raw.size() - 2);
      const std::string_view inner = raw.substr(1, raw.size() - 2);
      for (std::size_t i = 0; i < inner.size(); ++i) {
        if ((head == '"' || head == '`') && inner[i] == head &&
            i + 1 < inner.size() && inner[i + 1] == head) {
          out.push_back(head);
          ++i;
        } else {
          out.push_back(inner[i]);
        }
      }
      return out;
    }
  }
  return std::string(raw);
}

std::string unescapeStringLiteral(std::string_view raw) {
  if (raw.size() >= 2 && raw.front() == '\'' && raw.back() == '\'') {
    std::string out;
    out.reserve(raw.size() - 2);
    const std::string_view inner = raw.substr(1, raw.size() - 2);
    for (std::size_t i = 0; i < inner.size(); ++i) {
      if (inner[i] == '\'' && i + 1 < inner.size() && inner[i + 1] == '\'') {
        out.push_back('\'');
        ++i;
      } else {
        out.push_back(inner[i]);
      }
    }
    return out;
  }
  return std::string(raw);
}

bool isIdentToken(const TokenSlice &t) noexcept {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

bool isClauseBoundaryWord(std::string_view w) noexcept {
  return eqUpper(w, "SELECT") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "GROUP") || eqUpper(w, "HAVING") || eqUpper(w, "ORDER") ||
         eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") ||
         eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT") ||
         eqUpper(w, "WINDOW") || eqUpper(w, "RETURNING") || eqUpper(w, "VALUES") ||
         eqUpper(w, "SET") || eqUpper(w, "INTO");
}

bool isJoinStarterWord(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "NATURAL");
}

bool isSetOpWord(std::string_view w) noexcept {
  return eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT");
}

bool isTypeTerminatorWord(std::string_view w) noexcept {
  return eqUpper(w, "NOT") || eqUpper(w, "NULL") || eqUpper(w, "PRIMARY") ||
         eqUpper(w, "UNIQUE") || eqUpper(w, "DEFAULT") || eqUpper(w, "CHECK") ||
         eqUpper(w, "REFERENCES") || eqUpper(w, "CONSTRAINT") || eqUpper(w, "GENERATED") ||
         eqUpper(w, "COLLATE") || eqUpper(w, "AUTO_INCREMENT") || eqUpper(w, "COMMENT") ||
         eqUpper(w, "THEN") || eqUpper(w, "ELSE") || eqUpper(w, "END") ||
         eqUpper(w, "WHEN") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "AS") || eqUpper(w, "AND") || eqUpper(w, "OR") ||
         eqUpper(w, "ORDER") || eqUpper(w, "GROUP") || eqUpper(w, "HAVING") ||
         eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") ||
         eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT") ||
         eqUpper(w, "RETURNING") || eqUpper(w, "ON") || eqUpper(w, "USING");
}

std::vector<TokenSlice> extractBalancedParens(TokenCursor &cur) {
  std::vector<TokenSlice> out;
  if (!cur.eatSym("(")) return out;
  int depth = 1;
  while (!cur.eof() && depth > 0) {
    const auto tok = cur.take();
    if (tok.kind == TokenKind::Symbol && tok.text == "(") {
      ++depth;
      out.push_back(tok);
    } else if (tok.kind == TokenKind::Symbol && tok.text == ")") {
      --depth;
      if (depth > 0) out.push_back(tok);
    } else {
      out.push_back(tok);
    }
  }
  return out;
}

std::vector<std::vector<TokenSlice>> splitTopLevelCommas(const std::vector<TokenSlice> &tokens,
                                                         std::size_t startIdx) {
  std::vector<std::vector<TokenSlice>> parts;
  std::vector<TokenSlice> current;
  int depth = 0;
  for (std::size_t i = startIdx; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") ++depth;
    else if (t.kind == TokenKind::Symbol && t.text == ")" && depth > 0) --depth;
    else if (depth == 0 && t.kind == TokenKind::Symbol && t.text == ",") {
      if (!current.empty()) parts.push_back(std::move(current));
      current.clear();
      continue;
    }
    current.push_back(t);
  }
  if (!current.empty()) parts.push_back(std::move(current));
  return parts;
}

bool looksLikeSelectQuery(const std::vector<TokenSlice> &tokens) {
  if (tokens.empty()) return false;
  return tokens.front().kind == TokenKind::Word &&
         (eqUpper(tokens.front().text, "SELECT") || eqUpper(tokens.front().text, "WITH"));
}

std::shared_ptr<const BasicTypeSpec<std::vector<std::string>>> parseTypeSpec(TokenCursor &cur) {
  if (cur.eof() || !isIdentToken(cur.peek())) return {};
  auto spec = std::make_shared<BasicTypeSpec<std::vector<std::string>>>();
  spec->origin = cur.peek().range;

  bool quoted = false;
  spec->name.push_back(stripIdentQuotes(cur.peek().text, &quoted));
  spec->nameQuoted.push_back(quoted);
  cur.take();
  while (cur.eatSym(".") && isIdentToken(cur.peek())) {
    bool pq = false;
    spec->name.push_back(stripIdentQuotes(cur.peek().text, &pq));
    spec->nameQuoted.push_back(pq);
    spec->origin.end = cur.peek().range.end;
    cur.take();
  }

  // Handle multi-word standard SQL types like DOUBLE PRECISION, CHARACTER VARYING,
  // TIMESTAMP WITH TIME ZONE.
  if (spec->name.size() == 1 && !spec->nameQuoted.front()) {
    const std::string lead = upperCopy(spec->name.front());
    if (lead == "DOUBLE" && cur.atWord("PRECISION")) {
      spec->name.push_back("PRECISION");
      spec->nameQuoted.push_back(false);
      spec->origin.end = cur.take().range.end;
    } else if ((lead == "CHARACTER" || lead == "CHAR") && cur.atWord("VARYING")) {
      spec->name.push_back("VARYING");
      spec->nameQuoted.push_back(false);
      spec->origin.end = cur.take().range.end;
    } else if ((lead == "TIMESTAMP" || lead == "TIME") &&
               (cur.atWord("WITH") || cur.atWord("WITHOUT")) &&
               cur.atWord("TIME", 1) && cur.atWord("ZONE", 2)) {
      spec->modifiers.push_back(upperCopy(cur.take().text));
      spec->modifiers.push_back(upperCopy(cur.take().text));
      spec->modifiers.push_back(upperCopy(cur.take().text));
      spec->origin.end = cur.previous().range.end;
    }
  }

  if (cur.atSym("(")) {
    const auto args = extractBalancedParens(cur);
    for (const auto &part : splitTopLevelCommas(args)) {
      if (part.empty()) continue;
      TypeArgument arg;
      arg.kind = part.front().kind;
      arg.value = std::string(part.front().text);
      spec->arguments.push_back(std::move(arg));
    }
    spec->origin.end = cur.previous().range.end;
  }

  while (cur.eatSym("[")) {
    cur.eatSym("]");
    ++spec->arrayDimensions;
    spec->origin.end = cur.previous().range.end;
  }
  return spec;
}

ExprId ModelLoweringCtx::addExpr(ModelStatement &q, ModelExpression e) {
  if (q.expressions.empty()) q.expressions.emplace_back();
  q.expressions.push_back(std::move(e));
  return static_cast<ExprId>(q.expressions.size() - 1);
}

ExprId ModelLoweringCtx::addExpr(QueryId qid, ModelExpression e) {
  return addExpr(program.queries[qid - 1], std::move(e));
}

void ModelLoweringCtx::bindColumnName(ModelStatement &q,
                                      ModelExpression &e,
                                      const std::vector<ScopeFrame> &outerFrames) const {
  if (e.name.empty()) return;
  const std::string &colName = e.name.back();
  const std::string qual = e.name.size() >= 2 ? e.name[e.name.size() - 2] : std::string{};

  auto colMatches = [&](std::string_view a, std::string_view b) -> bool {
    if (a == b) return true;
    if (catalog && catalog->columnNameEquals(a, b)) return true;
    return eqUpper(a, upperCopy(b));
  };
  auto tblMatches = [&](const ModelTable &t, std::string_view target) -> bool {
    const std::string_view eff = !t.alias.empty() ? std::string_view(t.alias)
                                                  : (!t.name.empty() ? std::string_view(t.name.back()) : std::string_view{});
    if (eff.empty()) return false;
    return eff == target || eqUpper(eff, upperCopy(target));
  };

  auto tryFrame = [&](QueryId scopeId, const std::vector<ModelTable> &tables) -> bool {
    std::optional<ColumnBinding> found;
    for (std::size_t ti = 0; ti < tables.size(); ++ti) {
      const auto &t = tables[ti];
      if (!qual.empty() && !tblMatches(t, qual)) continue;
      if (!t.definition) continue;
      for (std::size_t ci = 0; ci < t.definition->columns.size(); ++ci) {
        if (colMatches(t.definition->columns[ci].name, colName)) {
          if (found) return true; // Ambiguous — leave unbound for semantic check.
          found = ColumnBinding{ti, ci, scopeId};
        }
      }
    }
    if (found) {
      e.binding = *found;
      return true;
    }
    return false;
  };

  if (tryFrame(q.id, q.tables)) return;
  for (auto it = outerFrames.rbegin(); it != outerFrames.rend(); ++it) {
    if (tryFrame(it->queryId, it->tables)) return;
  }
}

ExprId ExprLowerer::parseExpression(TokenCursor &cur, int depth) {
  if (depth > 48 || cur.eof()) return 0;
  return parseOr(cur, depth + 1);
}

ExprId ExprLowerer::parseOr(TokenCursor &cur, int depth) {
  ExprId lhs = parseAnd(cur, depth + 1);
  while (lhs && cur.atWord("OR")) {
    const auto op = cur.take();
    const ExprId rhs = parseAnd(cur, depth + 1);
    if (!rhs) break;
    ModelExpression e;
    e.kind = ExprKind::Binary;
    e.value = "OR";
    e.origin = {q().expressions[lhs].origin.begin, q().expressions[rhs].origin.end};
    e.operands = {lhs, rhs};
    (void)op;
    lhs = ctx_.addExpr(qid_, std::move(e));
  }
  return lhs;
}

ExprId ExprLowerer::parseAnd(TokenCursor &cur, int depth) {
  ExprId lhs = parseNot(cur, depth + 1);
  while (lhs && cur.atWord("AND")) {
    cur.take();
    const ExprId rhs = parseNot(cur, depth + 1);
    if (!rhs) break;
    ModelExpression e;
    e.kind = ExprKind::Binary;
    e.value = "AND";
    e.origin = {q().expressions[lhs].origin.begin, q().expressions[rhs].origin.end};
    e.operands = {lhs, rhs};
    lhs = ctx_.addExpr(qid_, std::move(e));
  }
  return lhs;
}

ExprId ExprLowerer::parseNot(TokenCursor &cur, int depth) {
  if (cur.atWord("NOT")) {
    const auto nt = cur.take();
    if (cur.atWord("EXISTS") && cur.atSym("(", 1)) {
      cur.take();
      const auto subToks = extractBalancedParens(cur);
      const QueryId subId = ctx_.lowerSelectOrWith(
          subToks, ctes_, ctx_.snapshotFrames(outerFrames_, q()), depth_ + 1);
      ModelExpression ex;
      ex.kind = ExprKind::Exists;
      ex.origin = {nt.range.begin, cur.previous().range.end};
      ex.query = subId;
      const ExprId exId = ctx_.addExpr(qid_, std::move(ex));
      ModelExpression neg;
      neg.kind = ExprKind::Unary;
      neg.value = "NOT";
      neg.origin = {nt.range.begin, cur.previous().range.end};
      neg.operands = {exId};
      return ctx_.addExpr(qid_, std::move(neg));
    }
    const ExprId operand = parseNot(cur, depth + 1);
    if (!operand) return 0;
    ModelExpression e;
    e.kind = ExprKind::Unary;
    e.value = "NOT";
    e.origin = {nt.range.begin, q().expressions[operand].origin.end};
    e.operands = {operand};
    return ctx_.addExpr(qid_, std::move(e));
  }
  return parseComparison(cur, depth + 1);
}

ExprId ExprLowerer::parseComparison(TokenCursor &cur, int depth) {
  ExprId lhs = parseAdditive(cur, depth + 1);
  if (!lhs || cur.eof()) return lhs;

  // IS [NOT] NULL / IS [NOT] TRUE|FALSE
  if (cur.atWord("IS")) {
    const auto start = q().expressions[lhs].origin.begin;
    cur.take();
    const bool neg = cur.eatWord("NOT");
    if (cur.eatWord("NULL")) {
      ModelExpression e;
      e.kind = ExprKind::IsNull;
      e.value = neg ? "IS NOT NULL" : "IS NULL";
      e.origin = {start, cur.previous().range.end};
      e.operands = {lhs};
      return ctx_.addExpr(qid_, std::move(e));
    }
    if (cur.eatWord("TRUE") || cur.eatWord("FALSE")) {
      const bool val = eqUpper(cur.previous().text, "TRUE");
      ModelExpression e;
      e.kind = ExprKind::TruthTest;
      e.value = std::string(neg ? "IS NOT " : "IS ") + (val ? "TRUE" : "FALSE");
      e.origin = {start, cur.previous().range.end};
      e.operands = {lhs};
      return ctx_.addExpr(qid_, std::move(e));
    }
    if (cur.eatWord("DISTINCT")) {
      cur.eatWord("FROM");
      const ExprId rhs = parseAdditive(cur, depth + 1);
      if (rhs) {
        ModelExpression e;
        e.kind = ExprKind::Binary;
        e.value = neg ? "IS NOT DISTINCT FROM" : "IS DISTINCT FROM";
        e.origin = {start, q().expressions[rhs].origin.end};
        e.operands = {lhs, rhs};
        return ctx_.addExpr(qid_, std::move(e));
      }
    }
    return lhs;
  }

  bool negated = false;
  if (cur.atWord("NOT") &&
      (cur.atWord("IN", 1) || cur.atWord("BETWEEN", 1) ||
       cur.atWord("LIKE", 1) || cur.atWord("ILIKE", 1))) {
    negated = true;
    cur.take();
  }

  if (cur.eatWord("IN")) {
    const auto start = q().expressions[lhs].origin.begin;
    ModelExpression e;
    e.kind = ExprKind::In;
    e.value = negated ? "NOT IN" : "IN";
    e.operands.push_back(lhs);
    if (cur.atSym("(")) {
      const auto inner = extractBalancedParens(cur);
      if (looksLikeSelectQuery(inner)) {
        e.query = ctx_.lowerSelectOrWith(
            inner, ctes_, ctx_.snapshotFrames(outerFrames_, q()), depth_ + 1);
      } else {
        for (const auto &item : splitTopLevelCommas(inner)) {
          TokenCursor ic{item, 0};
          if (const ExprId aid = parseExpression(ic, depth + 1)) {
            e.operands.push_back(aid);
          }
        }
      }
    }
    e.origin = {start, cur.previous().range.end};
    return ctx_.addExpr(qid_, std::move(e));
  }

  if (cur.eatWord("BETWEEN")) {
    const auto start = q().expressions[lhs].origin.begin;
    const ExprId low = parseAdditive(cur, depth + 1);
    cur.eatWord("AND");
    const ExprId high = parseAdditive(cur, depth + 1);
    if (low && high) {
      ModelExpression e;
      e.kind = ExprKind::Between;
      e.value = negated ? "NOT BETWEEN" : "BETWEEN";
      e.origin = {start, q().expressions[high].origin.end};
      e.operands = {lhs, low, high};
      return ctx_.addExpr(qid_, std::move(e));
    }
    return lhs;
  }

  if (cur.atWord("LIKE") || cur.atWord("ILIKE")) {
    const std::string op = std::string(negated ? "NOT " : "") + upperCopy(cur.take().text);
    const ExprId rhs = parseAdditive(cur, depth + 1);
    if (!rhs) return lhs;
    ModelExpression e;
    e.kind = ExprKind::Binary;
    e.value = op;
    e.origin = {q().expressions[lhs].origin.begin, q().expressions[rhs].origin.end};
    e.operands = {lhs, rhs};
    return ctx_.addExpr(qid_, std::move(e));
  }

  if (!negated && cur.peek().kind == TokenKind::Symbol) {
    const std::string_view sym = cur.peek().text;
    if (sym == "=" || sym == "!=" || sym == "<>" || sym == "<" ||
        sym == "<=" || sym == ">" || sym == ">=") {
      const std::string op(cur.take().text);
      const ExprId rhs = parseAdditive(cur, depth + 1);
      if (!rhs) return lhs;
      ModelExpression e;
      e.kind = ExprKind::Binary;
      e.value = op;
      e.origin = {q().expressions[lhs].origin.begin, q().expressions[rhs].origin.end};
      e.operands = {lhs, rhs};
      return ctx_.addExpr(qid_, std::move(e));
    }
  }
  return lhs;
}

ExprId ExprLowerer::parseAdditive(TokenCursor &cur, int depth) {
  ExprId lhs = parseMultiplicative(cur, depth + 1);
  while (lhs && cur.peek().kind == TokenKind::Symbol) {
    const std::string_view sym = cur.peek().text;
    if (sym != "+" && sym != "-" && sym != "||") break;
    const std::string op(cur.take().text);
    const ExprId rhs = parseMultiplicative(cur, depth + 1);
    if (!rhs) break;
    ModelExpression e;
    e.kind = ExprKind::Binary;
    e.value = op;
    e.origin = {q().expressions[lhs].origin.begin, q().expressions[rhs].origin.end};
    e.operands = {lhs, rhs};
    lhs = ctx_.addExpr(qid_, std::move(e));
  }
  return lhs;
}

ExprId ExprLowerer::parseMultiplicative(TokenCursor &cur, int depth) {
  ExprId lhs = parseUnary(cur, depth + 1);
  while (lhs && cur.peek().kind == TokenKind::Symbol) {
    const std::string_view sym = cur.peek().text;
    if (sym != "*" && sym != "/" && sym != "%") break;
    const std::string op(cur.take().text);
    const ExprId rhs = parseUnary(cur, depth + 1);
    if (!rhs) break;
    ModelExpression e;
    e.kind = ExprKind::Binary;
    e.value = op;
    e.origin = {q().expressions[lhs].origin.begin, q().expressions[rhs].origin.end};
    e.operands = {lhs, rhs};
    lhs = ctx_.addExpr(qid_, std::move(e));
  }
  return lhs;
}

ExprId ExprLowerer::parseUnary(TokenCursor &cur, int depth) {
  if (cur.peek().kind == TokenKind::Symbol) {
    const std::string_view sym = cur.peek().text;
    if (sym == "-" || sym == "+" || sym == "~") {
      const auto tok = cur.take();
      const ExprId operand = parseUnary(cur, depth + 1);
      if (!operand) return 0;
      ModelExpression e;
      e.kind = ExprKind::Unary;
      e.value = std::string(tok.text);
      e.origin = {tok.range.begin, q().expressions[operand].origin.end};
      e.operands = {operand};
      return ctx_.addExpr(qid_, std::move(e));
    }
  }
  return parsePostfixCast(cur, depth + 1);
}

ExprId ExprLowerer::parsePostfixCast(TokenCursor &cur, int depth) {
  ExprId lhs = parsePrimary(cur, depth + 1);
  while (lhs && cur.eatSym("::")) {
    auto spec = parseTypeSpec(cur);
    if (!spec) break;
    ModelExpression e;
    e.kind = ExprKind::Cast;
    e.origin = {q().expressions[lhs].origin.begin, spec->origin.end};
    e.operands = {lhs};
    e.castType = std::move(spec);
    lhs = ctx_.addExpr(qid_, std::move(e));
  }
  return lhs;
}

ExprId ExprLowerer::parseCase(TokenCursor &cur, int depth) {
  const auto startTok = cur.take(); // CASE
  ModelExpression e;
  e.kind = ExprKind::Case;
  const bool simple = !cur.atWord("WHEN");
  e.value = simple ? "simple" : "searched";
  if (simple) {
    if (const ExprId sw = parseExpression(cur, depth + 1)) {
      e.operands.push_back(sw);
    }
  }
  while (cur.eatWord("WHEN")) {
    const ExprId whenExpr = parseExpression(cur, depth + 1);
    cur.eatWord("THEN");
    const ExprId thenExpr = parseExpression(cur, depth + 1);
    if (whenExpr) e.operands.push_back(whenExpr);
    if (thenExpr) e.operands.push_back(thenExpr);
  }
  const bool hasElse = cur.eatWord("ELSE");
  if (hasElse) {
    if (const ExprId elseExpr = parseExpression(cur, depth + 1)) {
      e.operands.push_back(elseExpr);
    }
  } else {
    ModelExpression nullElse;
    nullElse.kind = ExprKind::Null;
    nullElse.type = ValueType::Null;
    nullElse.origin = cur.peek().range;
    e.operands.push_back(ctx_.addExpr(qid_, std::move(nullElse)));
    e.extraMut().implicitCaseElse = true;
  }
  cur.eatWord("END");
  e.origin = {startTok.range.begin, cur.previous().range.end};
  return ctx_.addExpr(qid_, std::move(e));
}

ExprId ExprLowerer::parseCast(TokenCursor &cur, int depth) {
  const auto startTok = cur.take(); // CAST
  if (!cur.atSym("(")) return 0;
  const auto inner = extractBalancedParens(cur);
  TokenCursor ic{inner, 0};
  const ExprId valId = parseExpression(ic, depth + 1);
  ic.eatWord("AS");
  auto spec = parseTypeSpec(ic);
  if (!valId || !spec) return 0;
  ModelExpression e;
  e.kind = ExprKind::Cast;
  e.origin = {startTok.range.begin, cur.previous().range.end};
  e.operands = {valId};
  e.castType = std::move(spec);
  return ctx_.addExpr(qid_, std::move(e));
}

ExprId ExprLowerer::maybeWrapWindowOver(ExprId callId, TokenCursor &cur, int depth) {
  if (!callId || !cur.eatWord("OVER")) return callId;
  std::vector<ExprId> operands;
  operands.push_back(callId);
  WindowSpec spec;
  if (cur.atSym("(")) {
    const auto inner = extractBalancedParens(cur);
    TokenCursor wc{inner, 0};
    if (wc.eatWord("PARTITION")) {
      wc.eatWord("BY");
      std::vector<TokenSlice> partToks;
      int pd = 0;
      while (!wc.eof()) {
        if (pd == 0 && (wc.atWord("ORDER") || wc.atWord("ROWS") ||
                        wc.atWord("RANGE") || wc.atWord("GROUPS"))) {
          break;
        }
        if (wc.atSym("(")) ++pd;
        else if (wc.atSym(")") && pd > 0) --pd;
        partToks.push_back(wc.take());
      }
      for (const auto &item : splitTopLevelCommas(partToks)) {
        TokenCursor pc{item, 0};
        if (const ExprId pid = parseExpression(pc, depth + 1)) {
          operands.push_back(pid);
          ++spec.partitions;
        }
      }
    }
    if (wc.eatWord("ORDER")) {
      wc.eatWord("BY");
      std::vector<TokenSlice> ordToks;
      int pd = 0;
      while (!wc.eof()) {
        if (pd == 0 && (wc.atWord("ROWS") || wc.atWord("RANGE") || wc.atWord("GROUPS"))) {
          break;
        }
        if (wc.atSym("(")) ++pd;
        else if (wc.atSym(")") && pd > 0) --pd;
        ordToks.push_back(wc.take());
      }
      for (const auto &item : splitTopLevelCommas(ordToks)) {
        if (item.empty()) continue;
        std::size_t end = item.size();
        WindowOrdering ord;
        if (end >= 2 && item[end - 2].kind == TokenKind::Word &&
            eqUpper(item[end - 2].text, "NULLS") && item[end - 1].kind == TokenKind::Word) {
          ord.nulls = upperCopy(item[end - 1].text);
          end -= 2;
        }
        if (end >= 1 && item[end - 1].kind == TokenKind::Word) {
          if (eqUpper(item[end - 1].text, "DESC")) { ord.descending = true; --end; }
          else if (eqUpper(item[end - 1].text, "ASC")) { ord.explicitAscending = true; --end; }
        }
        std::vector<TokenSlice> exprSlice(item.begin(),
                                          item.begin() + static_cast<std::ptrdiff_t>(end));
        TokenCursor oc{exprSlice, 0};
        if (const ExprId oid = parseExpression(oc, depth + 1)) {
          operands.push_back(oid);
          spec.ordering.push_back(std::move(ord));
        }
      }
    }
  }
  ModelExpression win;
  win.kind = ExprKind::Window;
  win.origin = {q().expressions[callId].origin.begin, cur.previous().range.end};
  win.operands = std::move(operands);
  win.extraMut().window = std::move(spec);
  return ctx_.addExpr(qid_, std::move(win));
}

ExprId ExprLowerer::parsePrimary(TokenCursor &cur, int depth) {
  if (cur.eof()) return 0;
  const auto &tok = cur.peek();

  if (tok.kind == TokenKind::Symbol && tok.text == "*") {
    const auto st = cur.take();
    ModelExpression e;
    e.kind = ExprKind::Star;
    e.value = "*";
    e.origin = st.range;
    return ctx_.addExpr(qid_, std::move(e));
  }

  if (tok.kind == TokenKind::Symbol && tok.text == "(") {
    const auto start = tok.range.begin;
    const auto inner = extractBalancedParens(cur);
    if (looksLikeSelectQuery(inner)) {
      const QueryId subId = ctx_.lowerSelectOrWith(
          inner, ctes_, ctx_.snapshotFrames(outerFrames_, q()), depth_ + 1);
      ModelExpression e;
      e.kind = ExprKind::Subquery;
      e.origin = {start, cur.previous().range.end};
      e.query = subId;
      return ctx_.addExpr(qid_, std::move(e));
    }
    TokenCursor ic{inner, 0};
    return parseExpression(ic, depth + 1);
  }

  if (tok.kind == TokenKind::Number) {
    const auto nt = cur.take();
    ModelExpression e;
    e.kind = ExprKind::Number;
    e.value = std::string(nt.text);
    const bool isFrac = nt.text.find('.') != std::string_view::npos ||
                        nt.text.find('e') != std::string_view::npos ||
                        nt.text.find('E') != std::string_view::npos;
    e.type = isFrac ? ValueType::Decimal : ValueType::Integer;
    e.origin = nt.range;
    return ctx_.addExpr(qid_, std::move(e));
  }

  if (tok.kind == TokenKind::String) {
    const auto st = cur.take();
    ModelExpression e;
    e.kind = ExprKind::String;
    e.value = unescapeStringLiteral(st.text);
    e.type = ValueType::String;
    e.origin = st.range;
    return ctx_.addExpr(qid_, std::move(e));
  }

  if (tok.kind == TokenKind::Parameter ||
      (tok.kind == TokenKind::Symbol && tok.text == "?")) {
    const auto pt = cur.take();
    ModelExpression e;
    e.kind = ExprKind::Parameter;
    e.value = std::string(pt.text);
    e.origin = pt.range;
    return ctx_.addExpr(qid_, std::move(e));
  }

  if (tok.kind == TokenKind::Word) {
    if (eqUpper(tok.text, "NULL")) {
      const auto t = cur.take();
      ModelExpression e;
      e.kind = ExprKind::Null;
      e.value = "NULL";
      e.type = ValueType::Null;
      e.origin = t.range;
      return ctx_.addExpr(qid_, std::move(e));
    }
    if (eqUpper(tok.text, "DEFAULT")) {
      const auto t = cur.take();
      ModelExpression e;
      e.kind = ExprKind::Default;
      e.value = "DEFAULT";
      e.origin = t.range;
      return ctx_.addExpr(qid_, std::move(e));
    }
    if (eqUpper(tok.text, "TRUE") || eqUpper(tok.text, "FALSE")) {
      const auto t = cur.take();
      ModelExpression e;
      e.kind = ExprKind::Boolean;
      e.value = eqUpper(t.text, "TRUE") ? "true" : "false";
      e.type = ValueType::Boolean;
      e.origin = t.range;
      return ctx_.addExpr(qid_, std::move(e));
    }
    if (eqUpper(tok.text, "CASE")) {
      return parseCase(cur, depth + 1);
    }
    if (eqUpper(tok.text, "CAST") && cur.atSym("(", 1)) {
      return parseCast(cur, depth + 1);
    }
    if (eqUpper(tok.text, "EXISTS") && cur.atSym("(", 1)) {
      const auto t = cur.take();
      const auto inner = extractBalancedParens(cur);
      const QueryId subId = ctx_.lowerSelectOrWith(
          inner, ctes_, ctx_.snapshotFrames(outerFrames_, q()), depth_ + 1);
      ModelExpression e;
      e.kind = ExprKind::Exists;
      e.origin = {t.range.begin, cur.previous().range.end};
      e.query = subId;
      return ctx_.addExpr(qid_, std::move(e));
    }
  }

  if (isIdentToken(tok)) {
    const auto first = cur.take();
    bool quoted = false;
    std::vector<std::string> parts;
    std::vector<bool> partQuoted;
    parts.push_back(stripIdentQuotes(first.text, &quoted));
    partQuoted.push_back(quoted);
    SourceRange range = first.range;
    while (cur.eatSym(".")) {
      if (cur.eatSym("*")) {
        range.end = cur.previous().range.end;
        ModelExpression star;
        star.kind = ExprKind::Star;
        star.value = "*";
        star.name = std::move(parts);
        star.nameQuoted = std::move(partQuoted);
        star.origin = range;
        return ctx_.addExpr(qid_, std::move(star));
      }
      if (!isIdentToken(cur.peek())) break;
      const auto next = cur.take();
      bool nq = false;
      parts.push_back(stripIdentQuotes(next.text, &nq));
      partQuoted.push_back(nq);
      range.end = next.range.end;
    }

    if (cur.atSym("(")) {
      const auto argToks = extractBalancedParens(cur);
      range.end = cur.previous().range.end;
      ModelExpression call;
      call.kind = ExprKind::Call;
      call.name = parts;
      call.nameQuoted = partQuoted;
      call.value = parts.back();
      call.origin = range;
      std::size_t startIdx = 0;
      if (!argToks.empty() && argToks.front().kind == TokenKind::Word &&
          eqUpper(argToks.front().text, "DISTINCT")) {
        call.distinct = true;
        startIdx = 1;
      } else if (!argToks.empty() && argToks.front().kind == TokenKind::Word &&
                 eqUpper(argToks.front().text, "ALL")) {
        startIdx = 1;
      }
      for (const auto &argItem : splitTopLevelCommas(argToks, startIdx)) {
        TokenCursor ac{argItem, 0};
        if (const ExprId aid = parseExpression(ac, depth + 1)) {
          call.operands.push_back(aid);
        }
      }
      const ExprId callId = ctx_.addExpr(qid_, std::move(call));
      return maybeWrapWindowOver(callId, cur, depth + 1);
    }

    ModelExpression name;
    name.kind = ExprKind::Name;
    name.name = std::move(parts);
    name.nameQuoted = std::move(partQuoted);
    name.value = name.name.back();
    name.origin = range;
    ctx_.bindColumnName(q(), name, outerFrames_);
    return ctx_.addExpr(qid_, std::move(name));
  }

  cur.take();
  return 0;
}

} // namespace quesail::sql::compiler::cst_model_detail
