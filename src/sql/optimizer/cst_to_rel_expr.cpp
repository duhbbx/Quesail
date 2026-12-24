// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cst_to_rel_internal.hpp"
#include <cctype>
#include <charconv>
#include <cstdlib>

namespace quesail::sql::optimizer::cst_rel_detail {

using compiler::SourceRange;
using compiler::TokenKind;

std::string upperCopy(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

bool eqUpper(std::string_view a, std::string_view upperB) noexcept {
  if (a.size() != upperB.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (static_cast<char>(std::toupper(static_cast<unsigned char>(a[i]))) != upperB[i])
      return false;
  }
  return true;
}

std::string stripIdentQuotes(std::string_view raw) {
  if (raw.size() >= 2) {
    const char f = raw.front();
    const char b = raw.back();
    if ((f == '"' && b == '"') || (f == '`' && b == '`') || (f == '[' && b == ']')) {
      std::string out;
      out.reserve(raw.size() - 2);
      for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
        if ((f == '"' && raw[i] == '"' && i + 2 < raw.size() && raw[i + 1] == '"') ||
            (f == '`' && raw[i] == '`' && i + 2 < raw.size() && raw[i + 1] == '`')) {
          out.push_back(raw[i]);
          ++i;
        } else {
          out.push_back(raw[i]);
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
    for (std::size_t i = 1; i + 1 < raw.size(); ++i) {
      if (raw[i] == '\'' && i + 2 < raw.size() && raw[i + 1] == '\'') {
        out.push_back('\'');
        ++i;
      } else {
        out.push_back(raw[i]);
      }
    }
    return out;
  }
  return std::string(raw);
}

bool isIdentToken(const TokenSlice &t) noexcept {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

bool isAggregateFunctionName(std::string_view upperName) noexcept {
  return upperName == "COUNT" || upperName == "SUM" || upperName == "AVG" ||
         upperName == "MIN" || upperName == "MAX" || upperName == "GROUP_CONCAT" ||
         upperName == "STRING_AGG" || upperName == "ARRAY_AGG";
}

bool isSetOpWord(std::string_view w) noexcept {
  return eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT");
}

bool isClauseBoundaryWord(std::string_view w) noexcept {
  return eqUpper(w, "SELECT") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "GROUP") || eqUpper(w, "HAVING") || eqUpper(w, "ORDER") ||
         eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") ||
         isSetOpWord(w) || eqUpper(w, "WINDOW") || eqUpper(w, "QUALIFY") ||
         eqUpper(w, "FOR");
}

bool isJoinStarterWord(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "NATURAL");
}

void ScopeBindings::indexColumn(std::size_t ordinal, const ColumnRef &col) {
  const std::string colUpper = upperCopy(col.name);
  if (unqualifiedLookup.find(colUpper) == unqualifiedLookup.end()) {
    unqualifiedLookup.emplace(colUpper, ordinal);
  }
  if (col.table < tables.size()) {
    const auto &t = tables[col.table];
    if (!t.alias.empty()) {
      qualifiedLookup[upperCopy(t.alias) + "." + colUpper] = ordinal;
    }
    if (!t.tableName.empty()) {
      qualifiedLookup[upperCopy(t.tableName) + "." + colUpper] = ordinal;
    }
  }
}

std::size_t ScopeBindings::addColumn(std::size_t tableIdx, std::string name) {
  const std::size_t ordinal = columns.size();
  ColumnRef ref{1, tableIdx, std::move(name)};
  indexColumn(ordinal, ref);
  columns.push_back(std::move(ref));
  return ordinal;
}

std::size_t ScopeBindings::resolveOrRegister(std::string_view qualifier,
                                             std::string_view colName) {
  const std::string colU = upperCopy(colName);
  if (!qualifier.empty()) {
    const std::string qualU = upperCopy(qualifier);
    const std::string key = qualU + "." + colU;
    const auto it = qualifiedLookup.find(key);
    if (it != qualifiedLookup.end()) return it->second;

    std::size_t tableIdx = 0;
    for (const auto &t : tables) {
      if (upperCopy(t.alias) == qualU || upperCopy(t.tableName) == qualU) {
        tableIdx = t.index;
        break;
      }
    }
    return addColumn(tableIdx, std::string(colName));
  }

  const auto it = unqualifiedLookup.find(colU);
  if (it != unqualifiedLookup.end()) return it->second;
  const std::size_t tableIdx = tables.empty() ? std::size_t(-1) : 0;
  return addColumn(tableIdx, std::string(colName));
}

std::vector<TokenSlice> extractBalancedParens(TokenCursor &cur) {
  std::vector<TokenSlice> inner;
  if (!cur.eatSym("(")) return inner;
  int depth = 1;
  while (!cur.eof() && depth > 0) {
    const auto &t = cur.take();
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++depth;
      inner.push_back(t);
    } else if (t.kind == TokenKind::Symbol && t.text == ")") {
      --depth;
      if (depth > 0) inner.push_back(t);
    } else {
      inner.push_back(t);
    }
  }
  return inner;
}

std::vector<std::vector<TokenSlice>> splitTopLevelCommas(const std::vector<TokenSlice> &tokens,
                                                         std::size_t startIdx) {
  std::vector<std::vector<TokenSlice>> items;
  std::vector<TokenSlice> current;
  int parenDepth = 0;
  for (std::size_t i = startIdx; i < tokens.size(); ++i) {
    const auto &t = tokens[i];
    if (t.kind == TokenKind::Symbol && t.text == "(") {
      ++parenDepth;
      current.push_back(t);
    } else if (t.kind == TokenKind::Symbol && t.text == ")") {
      if (parenDepth > 0) --parenDepth;
      current.push_back(t);
    } else if (t.kind == TokenKind::Symbol && t.text == "," && parenDepth == 0) {
      if (!current.empty()) {
        items.push_back(std::move(current));
        current.clear();
      }
    } else {
      current.push_back(t);
    }
  }
  if (!current.empty()) items.push_back(std::move(current));
  return items;
}

RexId CstExprLowerer::parseExpression(TokenCursor &cur, int depth) {
  if (depth > 48 || cur.eof()) return 0;
  return parseOr(cur, depth + 1);
}

std::vector<RexId> CstExprLowerer::parseConjuncts(const std::vector<TokenSlice> &tokens) {
  TokenCursor cur{tokens, 0};
  const RexId root = parseExpression(cur, 0);
  std::vector<RexId> out;
  if (root) arena_.collectConjuncts(root, out);
  return out;
}

RexId CstExprLowerer::makeBool(bool v, SourceRange r) {
  RexNode n;
  n.kind = RexKind::Boolean;
  n.boolValue = v;
  n.origin = r;
  n.nullable = false;
  return arena_.add(std::move(n));
}

RexId CstExprLowerer::parseOr(TokenCursor &cur, int depth) {
  RexId lhs = parseAnd(cur, depth + 1);
  if (!lhs) return 0;
  while (cur.eatWord("OR")) {
    RexId rhs = parseAnd(cur, depth + 1);
    if (!rhs) break;
    RexNode n;
    n.kind = RexKind::Or;
    n.text = "OR";
    n.args = {lhs, rhs};
    n.origin = {arena_.get(lhs).origin.begin, arena_.get(rhs).origin.end};
    lhs = arena_.add(std::move(n));
  }
  return lhs;
}

RexId CstExprLowerer::parseAnd(TokenCursor &cur, int depth) {
  RexId lhs = parseNot(cur, depth + 1);
  if (!lhs) return 0;
  while (cur.eatWord("AND")) {
    RexId rhs = parseNot(cur, depth + 1);
    if (!rhs) break;
    RexNode n;
    n.kind = RexKind::And;
    n.text = "AND";
    n.args = {lhs, rhs};
    n.origin = {arena_.get(lhs).origin.begin, arena_.get(rhs).origin.end};
    lhs = arena_.add(std::move(n));
  }
  return lhs;
}

RexId CstExprLowerer::parseNot(TokenCursor &cur, int depth) {
  if (cur.atWord("NOT")) {
    const auto kw = cur.take();
    RexId inner = parseNot(cur, depth + 1);
    if (!inner) return 0;
    RexNode n;
    n.kind = RexKind::Not;
    n.text = "NOT";
    n.args = {inner};
    n.origin = {kw.range.begin, arena_.get(inner).origin.end};
    return arena_.add(std::move(n));
  }
  return parseComparison(cur, depth + 1);
}

RexId CstExprLowerer::parseComparison(TokenCursor &cur, int depth) {
  RexId lhs = parseAdditive(cur, depth + 1);
  if (!lhs || cur.eof()) return lhs;

  if (cur.eatWord("IS")) {
    const bool negated = cur.eatWord("NOT");
    if (cur.atWord("NULL")) {
      const auto nt = cur.take();
      RexNode n;
      n.kind = negated ? RexKind::IsNotNull : RexKind::IsNull;
      n.text = negated ? "IS NOT NULL" : "IS NULL";
      n.args = {lhs};
      n.origin = {arena_.get(lhs).origin.begin, nt.range.end};
      n.nullable = false;
      return arena_.add(std::move(n));
    }
    if (cur.atWord("TRUE") || cur.atWord("FALSE")) {
      const bool target = eqUpper(cur.take().text, "TRUE");
      return makeBool(negated ? !target : target, arena_.get(lhs).origin);
    }
    return lhs;
  }

  bool negated = false;
  if (cur.atWord("NOT") &&
      (cur.atWord("IN", 1) || cur.atWord("BETWEEN", 1) ||
       cur.atWord("LIKE", 1) || cur.atWord("ILIKE", 1))) {
    cur.take();
    negated = true;
  }

  if (cur.eatWord("IN")) {
    if (cur.eatSym("(")) {
      std::vector<RexId> args;
      args.push_back(lhs);
      while (!cur.eof() && !cur.atSym(")")) {
        const RexId item = parseExpression(cur, depth + 1);
        if (item) args.push_back(item);
        if (!cur.eatSym(",")) break;
      }
      const SourceRange endR = cur.atSym(")") ? cur.take().range : arena_.get(lhs).origin;
      RexNode n;
      n.kind = RexKind::InList;
      n.text = "IN";
      n.args = std::move(args);
      n.origin = {arena_.get(lhs).origin.begin, endR.end};
      RexId inId = arena_.add(std::move(n));
      if (negated) {
        RexNode neg;
        neg.kind = RexKind::Not;
        neg.text = "NOT";
        neg.args = {inId};
        neg.origin = arena_.get(inId).origin;
        return arena_.add(std::move(neg));
      }
      return inId;
    }
    return lhs;
  }

  if (cur.eatWord("BETWEEN")) {
    const RexId lo = parseAdditive(cur, depth + 1);
    if (lo && cur.eatWord("AND")) {
      const RexId hi = parseAdditive(cur, depth + 1);
      if (hi) {
        RexNode ge;
        ge.kind = RexKind::Binary;
        ge.text = negated ? "<" : ">=";
        ge.args = {lhs, lo};
        ge.origin = {arena_.get(lhs).origin.begin, arena_.get(lo).origin.end};
        const RexId geId = arena_.add(std::move(ge));

        RexNode le;
        le.kind = RexKind::Binary;
        le.text = negated ? ">" : "<=";
        le.args = {lhs, hi};
        le.origin = {arena_.get(lhs).origin.begin, arena_.get(hi).origin.end};
        const RexId leId = arena_.add(std::move(le));

        RexNode comb;
        comb.kind = negated ? RexKind::Or : RexKind::And;
        comb.text = negated ? "OR" : "AND";
        comb.args = {geId, leId};
        comb.origin = {arena_.get(lhs).origin.begin, arena_.get(hi).origin.end};
        return arena_.add(std::move(comb));
      }
    }
    return lhs;
  }

  if (cur.atWord("LIKE") || cur.atWord("ILIKE")) {
    const std::string op = upperCopy(cur.take().text);
    const RexId rhs = parseAdditive(cur, depth + 1);
    if (!rhs) return lhs;
    RexNode n;
    n.kind = RexKind::Binary;
    n.text = op;
    n.args = {lhs, rhs};
    n.origin = {arena_.get(lhs).origin.begin, arena_.get(rhs).origin.end};
    const RexId id = arena_.add(std::move(n));
    if (negated) {
      RexNode neg;
      neg.kind = RexKind::Not;
      neg.text = "NOT";
      neg.args = {id};
      neg.origin = arena_.get(id).origin;
      return arena_.add(std::move(neg));
    }
    return id;
  }

  if (cur.peek().kind == TokenKind::Symbol) {
    std::string op;
    const std::string_view s = cur.peek().text;
    if (s == "=" || s == "<" || s == "<=" || s == ">" || s == ">=" || s == "<>" || s == "!=") {
      op = (s == "!=") ? "<>" : std::string(s);
      cur.take();
    } else if ((s == "<" && cur.atSym(">", 1)) || (s == "!" && cur.atSym("=", 1))) {
      op = "<>";
      cur.take();
      cur.take();
    } else if ((s == "<" || s == ">") && cur.atSym("=", 1)) {
      op = std::string(s) + "=";
      cur.take();
      cur.take();
    }
    if (!op.empty()) {
      const RexId rhs = parseAdditive(cur, depth + 1);
      if (!rhs) return lhs;
      RexNode n;
      n.kind = RexKind::Binary;
      n.text = std::move(op);
      n.args = {lhs, rhs};
      n.origin = {arena_.get(lhs).origin.begin, arena_.get(rhs).origin.end};
      return arena_.add(std::move(n));
    }
  }
  return lhs;
}

RexId CstExprLowerer::parseAdditive(TokenCursor &cur, int depth) {
  RexId lhs = parseMultiplicative(cur, depth + 1);
  if (!lhs) return 0;
  while (cur.atSym("+") || cur.atSym("-") || cur.atSym("||")) {
    const std::string op(cur.take().text);
    const RexId rhs = parseMultiplicative(cur, depth + 1);
    if (!rhs) break;
    RexNode n;
    n.kind = RexKind::Binary;
    n.text = op;
    n.args = {lhs, rhs};
    n.origin = {arena_.get(lhs).origin.begin, arena_.get(rhs).origin.end};
    lhs = arena_.add(std::move(n));
  }
  return lhs;
}

RexId CstExprLowerer::parseMultiplicative(TokenCursor &cur, int depth) {
  RexId lhs = parseUnary(cur, depth + 1);
  if (!lhs) return 0;
  while (cur.atSym("*") || cur.atSym("/") || cur.atSym("%")) {
    const std::string op(cur.take().text);
    const RexId rhs = parseUnary(cur, depth + 1);
    if (!rhs) break;
    RexNode n;
    n.kind = RexKind::Binary;
    n.text = op;
    n.args = {lhs, rhs};
    n.origin = {arena_.get(lhs).origin.begin, arena_.get(rhs).origin.end};
    lhs = arena_.add(std::move(n));
  }
  return lhs;
}

RexId CstExprLowerer::parseUnary(TokenCursor &cur, int depth) {
  if (cur.atSym("+") || cur.atSym("-")) {
    const auto op = cur.take();
    const RexId operand = parseUnary(cur, depth + 1);
    if (!operand) return 0;
    const auto &on = arena_.get(operand);
    if (op.text == "-" && on.kind == RexKind::Int64) {
      RexNode n;
      n.kind = RexKind::Int64;
      n.intValue = -on.intValue;
      n.origin = {op.range.begin, on.origin.end};
      n.nullable = false;
      return arena_.add(std::move(n));
    }
    if (op.text == "-" && on.kind == RexKind::Double) {
      RexNode n;
      n.kind = RexKind::Double;
      n.doubleValue = -on.doubleValue;
      n.origin = {op.range.begin, on.origin.end};
      n.nullable = false;
      return arena_.add(std::move(n));
    }
    RexNode n;
    n.kind = RexKind::Unary;
    n.text = std::string(op.text);
    n.args = {operand};
    n.origin = {op.range.begin, on.origin.end};
    return arena_.add(std::move(n));
  }
  return parsePostfixCast(cur, depth + 1);
}

std::string consumeTypeName(TokenCursor &cur, SourceRange &endRange) {
  std::string typeName;
  while (!cur.eof()) {
    const auto &t = cur.peek();
    if (isIdentToken(t)) {
      if (!typeName.empty()) typeName.push_back(' ');
      typeName += upperCopy(t.text);
      endRange = t.range;
      cur.take();
      if (cur.atSym("(")) {
        const auto args = extractBalancedParens(cur);
        typeName.push_back('(');
        for (std::size_t i = 0; i < args.size(); ++i) {
          if (i > 0) typeName.push_back(' ');
          typeName += std::string(args[i].text);
        }
        typeName.push_back(')');
      }
      if (cur.atWord("VARYING") || cur.atWord("WITH") || cur.atWord("WITHOUT") ||
          cur.atWord("TIME") || cur.atWord("ZONE") || cur.atWord("PRECISION")) {
        continue;
      }
      break;
    }
    break;
  }
  return typeName;
}

RexId CstExprLowerer::parsePostfixCast(TokenCursor &cur, int depth) {
  RexId expr = parsePrimary(cur, depth + 1);
  if (!expr) return 0;
  while (!cur.eof()) {
    const bool doubleColon = cur.atSym("::") || (cur.atSym(":") && cur.atSym(":", 1));
    if (!doubleColon) break;
    if (cur.atSym("::")) cur.take();
    else {
      cur.take();
      cur.take();
    }
    SourceRange endR = arena_.get(expr).origin;
    std::string typeName = consumeTypeName(cur, endR);
    if (typeName.empty()) break;
    RexNode cast;
    cast.kind = RexKind::Cast;
    cast.text = std::move(typeName);
    cast.args = {expr};
    cast.origin = {arena_.get(expr).origin.begin, endR.end};
    expr = arena_.add(std::move(cast));
  }
  return expr;
}

RexId CstExprLowerer::parseCaseExpr(TokenCursor &cur, int depth) {
  const auto caseTok = cur.take(); // consume CASE
  RexId subject = 0;
  if (!cur.eof() && !cur.atWord("WHEN") && !cur.atWord("END")) {
    subject = parseExpression(cur, depth + 1);
  }
  std::vector<RexId> args;
  while (!cur.eof() && cur.eatWord("WHEN")) {
    RexId cond = parseExpression(cur, depth + 1);
    if (!cond) break;
    if (subject) {
      RexNode eq;
      eq.kind = RexKind::Binary;
      eq.text = "=";
      eq.args = {subject, cond};
      eq.origin = {arena_.get(subject).origin.begin, arena_.get(cond).origin.end};
      cond = arena_.add(std::move(eq));
    }
    cur.eatWord("THEN");
    const RexId thenVal = parseExpression(cur, depth + 1);
    if (!thenVal) break;
    args.push_back(cond);
    args.push_back(thenVal);
  }
  if (cur.eatWord("ELSE")) {
    if (const RexId elseVal = parseExpression(cur, depth + 1)) {
      args.push_back(elseVal);
    }
  }
  const SourceRange endR = cur.atWord("END") ? cur.take().range : caseTok.range;
  RexNode n;
  n.kind = RexKind::Case;
  n.text = "CASE";
  n.args = std::move(args);
  n.origin = {caseTok.range.begin, endR.end};
  return arena_.add(std::move(n));
}

RexId CstExprLowerer::parseCastExpr(TokenCursor &cur, int depth) {
  const auto castTok = cur.take(); // consume CAST
  const auto innerToks = extractBalancedParens(cur);
  TokenCursor ic{innerToks, 0};
  const RexId operand = parseExpression(ic, depth + 1);
  std::string typeName;
  if (ic.eatWord("AS")) {
    SourceRange dummy{};
    typeName = consumeTypeName(ic, dummy);
  }
  if (!operand) return 0;
  RexNode n;
  n.kind = RexKind::Cast;
  n.text = std::move(typeName);
  n.args = {operand};
  n.origin = {castTok.range.begin, cur.eof() ? castTok.range.end : cur.peek().range.begin};
  return arena_.add(std::move(n));
}

void CstExprLowerer::parseWindowOverClause(TokenCursor &cur,
                                           RexNode &fn,
                                           RexId fnId,
                                           int depth) {
  if (!cur.eatWord("OVER")) return;
  sawWindow = true;
  fn.isWindowCall = true;
  bool ordered = false;
  if (cur.atSym("(")) {
    const auto specToks = extractBalancedParens(cur);
    TokenCursor sc{specToks, 0};
    while (!sc.eof()) {
      if (sc.atWord("ORDER") && sc.atWord("BY", 1)) {
        ordered = true;
        sc.take();
        sc.take();
      } else {
        (void)depth;
        sc.take();
      }
    }
  }
  windowGroups.push_back(WindowGroup{ordered, {fnId}});
}

RexId CstExprLowerer::parsePrimary(TokenCursor &cur, int depth) {
  if (depth > 48 || cur.eof()) return 0;

  if (cur.eatSym("(")) {
    const RexId inner = parseExpression(cur, depth + 1);
    cur.eatSym(")");
    return inner;
  }

  const auto &tok = cur.peek();
  if (tok.kind == TokenKind::Word) {
    if (eqUpper(tok.text, "CASE")) return parseCaseExpr(cur, depth + 1);
    if (eqUpper(tok.text, "CAST") && cur.atSym("(", 1)) return parseCastExpr(cur, depth + 1);
    if (eqUpper(tok.text, "NULL")) {
      cur.take();
      RexNode n;
      n.kind = RexKind::Null;
      n.text = "NULL";
      n.origin = tok.range;
      return arena_.add(std::move(n));
    }
    if (eqUpper(tok.text, "TRUE") || eqUpper(tok.text, "FALSE")) {
      cur.take();
      return makeBool(eqUpper(tok.text, "TRUE"), tok.range);
    }
  }

  if (tok.kind == TokenKind::Number) {
    cur.take();
    RexNode n;
    n.origin = tok.range;
    n.nullable = false;
    std::int64_t iv = 0;
    const auto res = std::from_chars(tok.text.data(), tok.text.data() + tok.text.size(), iv);
    if (res.ec == std::errc{} && res.ptr == tok.text.data() + tok.text.size()) {
      n.kind = RexKind::Int64;
      n.intValue = iv;
    } else {
      std::string numStr(tok.text);
      char *endPtr = nullptr;
      n.kind = RexKind::Double;
      n.doubleValue = std::strtod(numStr.c_str(), &endPtr);
    }
    return arena_.add(std::move(n));
  }

  if (tok.kind == TokenKind::String) {
    cur.take();
    RexNode n;
    n.kind = RexKind::String;
    n.text = unescapeStringLiteral(tok.text);
    n.origin = tok.range;
    n.nullable = false;
    return arena_.add(std::move(n));
  }

  if (tok.kind == TokenKind::Symbol && tok.text == "*") {
    cur.take();
    RexNode n;
    n.kind = RexKind::Call;
    n.text = "*";
    n.origin = tok.range;
    return arena_.add(std::move(n));
  }

  if (isIdentToken(tok)) {
    const auto first = cur.take();
    const std::string firstName = stripIdentQuotes(first.text);
    if (cur.atSym("(")) {
      cur.take();
      bool isDistinct = cur.eatWord("DISTINCT");
      std::vector<RexId> args;
      while (!cur.eof() && !cur.atSym(")")) {
        if (cur.atSym("*")) {
          const auto star = cur.take();
          RexNode sn;
          sn.kind = RexKind::String;
          sn.text = "*";
          sn.origin = star.range;
          args.push_back(arena_.add(std::move(sn)));
        } else {
          const RexId arg = parseExpression(cur, depth + 1);
          if (arg) args.push_back(arg);
        }
        if (!cur.eatSym(",")) break;
      }
      const SourceRange endR = cur.atSym(")") ? cur.take().range : first.range;
      const std::string upperFn = upperCopy(firstName);
      RexNode fn;
      fn.kind = RexKind::Call;
      fn.text = upperFn;
      fn.distinct = isDistinct;
      fn.args = std::move(args);
      fn.origin = {first.range.begin, endR.end};
      const bool hasOver = cur.atWord("OVER");
      if (hasOver) {
        fn.isWindowCall = true;
      } else {
        fn.isAggregateCall = isAggregateFunctionName(upperFn);
        if (fn.isAggregateCall) sawAggregate = true;
      }
      const RexId fnId = arena_.add(fn);
      if (hasOver) {
        parseWindowOverClause(cur, arena_.nodes[fnId], fnId, depth + 1);
      }
      return fnId;
    }

    std::string qualifier;
    std::string colName = firstName;
    SourceRange range = first.range;
    while (cur.eatSym(".")) {
      if (cur.atSym("*")) {
        const auto star = cur.take();
        RexNode n;
        n.kind = RexKind::Call;
        n.text = firstName + ".*";
        n.origin = {range.begin, star.range.end};
        return arena_.add(std::move(n));
      }
      if (!isIdentToken(cur.peek())) break;
      const auto next = cur.take();
      qualifier = colName;
      colName = stripIdentQuotes(next.text);
      range.end = next.range.end;
    }

    const std::size_t ord = scope_.resolveOrRegister(qualifier, colName);
    RexNode ref;
    ref.kind = RexKind::InputRef;
    ref.inputOrdinal = ord;
    ref.column = scope_.columns[ord];
    ref.origin = range;
    return arena_.add(std::move(ref));
  }

  if (tok.kind == TokenKind::Symbol && (tok.text == "?" || tok.text == ":")) {
    cur.take();
    std::string ptext(tok.text);
    SourceRange r = tok.range;
    if (tok.text == ":" && isIdentToken(cur.peek())) {
      const auto nm = cur.take();
      ptext += std::string(nm.text);
      r.end = nm.range.end;
    }
    RexNode n;
    n.kind = RexKind::Parameter;
    n.text = std::move(ptext);
    n.origin = r;
    return arena_.add(std::move(n));
  }

  return 0;
}

} // namespace quesail::sql::optimizer::cst_rel_detail
