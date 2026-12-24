// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/cst_to_rel.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cctype>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using compiler::CatalogSnapshot;
using compiler::Dialect;
using compiler::JoinKind;
using compiler::LanguageOptions;
using compiler::ModelSelect;
using compiler::ModelTable;
using compiler::NameResolutionContext;
using compiler::SourceRange;
using compiler::StatementKind;
using compiler::TokenKind;

struct TokenSlice {
  TokenKind kind = TokenKind::Word;
  std::string_view text;
  SourceRange range{};
};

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

bool isClauseBoundaryWord(std::string_view w) noexcept {
  return eqUpper(w, "SELECT") || eqUpper(w, "FROM") || eqUpper(w, "WHERE") ||
         eqUpper(w, "GROUP") || eqUpper(w, "HAVING") || eqUpper(w, "ORDER") ||
         eqUpper(w, "LIMIT") || eqUpper(w, "OFFSET") || eqUpper(w, "FETCH") ||
         eqUpper(w, "UNION") || eqUpper(w, "INTERSECT") || eqUpper(w, "EXCEPT") ||
         eqUpper(w, "WINDOW") || eqUpper(w, "QUALIFY") || eqUpper(w, "FOR");
}

bool isJoinStarterWord(std::string_view w) noexcept {
  return eqUpper(w, "JOIN") || eqUpper(w, "INNER") || eqUpper(w, "LEFT") ||
         eqUpper(w, "RIGHT") || eqUpper(w, "FULL") || eqUpper(w, "CROSS") ||
         eqUpper(w, "NATURAL");
}

void collectTokens(cst::SyntaxRef ref, std::vector<TokenSlice> &out,
                   std::unordered_set<std::size_t> *skipNodeOffsets = nullptr,
                   std::size_t depth = 0) {
  if (!ref || depth > 96) return;
  if (ref.isToken()) {
    const auto k = ref.kind();
    if (k == cst::SyntaxKind::Semicolon || k == cst::SyntaxKind::EndOfFile) return;
    const auto *gt = ref.greenToken();
    if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
    const std::string_view txt = ref.text();
    if (!txt.empty()) {
      out.push_back({gt->tokenKind, txt, ref.textRange()});
    }
    return;
  }
  if (skipNodeOffsets && skipNodeOffsets->count(ref.offset())) return;
  for (const auto child : ref.children()) {
    collectTokens(child, out, skipNodeOffsets, depth + 1);
  }
}

void collectMissingDiagnostics(cst::SyntaxRef ref, std::vector<std::string> &diags,
                               std::size_t depth = 0) {
  if (!ref || depth > 96 || diags.size() >= 32) return;
  if (ref.isMissing()) {
    diags.push_back("missing syntax at byte " + std::to_string(ref.offset()));
    return;
  }
  if (!ref.isNode()) return;
  for (const auto child : ref.children()) {
    if (child.isNode()) collectMissingDiagnostics(child, diags, depth + 1);
  }
}

struct TokenCursor {
  const std::vector<TokenSlice> &tokens;
  std::size_t pos = 0;

  bool eof() const noexcept { return pos >= tokens.size(); }
  const TokenSlice &peek(std::size_t ahead = 0) const noexcept {
    static const TokenSlice kEmpty{TokenKind::End, {}, {}};
    const std::size_t idx = pos + ahead;
    return idx < tokens.size() ? tokens[idx] : kEmpty;
  }
  const TokenSlice &take() noexcept { return tokens[pos++]; }

  bool atWord(std::string_view upperW, std::size_t ahead = 0) const noexcept {
    const auto &t = peek(ahead);
    return t.kind == TokenKind::Word && eqUpper(t.text, upperW);
  }
  bool atSym(std::string_view sym, std::size_t ahead = 0) const noexcept {
    const auto &t = peek(ahead);
    return t.kind == TokenKind::Symbol && t.text == sym;
  }
  bool eatWord(std::string_view upperW) noexcept {
    if (atWord(upperW)) {
      ++pos;
      return true;
    }
    return false;
  }
  bool eatSym(std::string_view sym) noexcept {
    if (atSym(sym)) {
      ++pos;
      return true;
    }
    return false;
  }
};

struct TableInfo {
  std::size_t index = 0;
  std::string tableName;
  std::string alias;
  bool hasCatalogSchema = false;
  std::size_t outputBase = 0;
};

struct ScopeBindings {
  std::vector<TableInfo> tables;
  std::vector<ColumnRef> columns;
  std::unordered_map<std::string, std::size_t> qualifiedLookup;
  std::unordered_map<std::string, std::size_t> unqualifiedLookup;

  void indexColumn(std::size_t ordinal, const ColumnRef &col) {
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

  std::size_t addColumn(std::size_t tableIdx, std::string name) {
    const std::size_t ordinal = columns.size();
    ColumnRef ref{1, tableIdx, std::move(name)};
    indexColumn(ordinal, ref);
    columns.push_back(std::move(ref));
    return ordinal;
  }

  std::size_t resolveOrRegister(std::string_view qualifier, std::string_view colName) {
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
};

class CstExprLowerer {
public:
  CstExprLowerer(RexArena &arena, ScopeBindings &scope)
      : arena_(arena), scope_(scope) {}

  bool sawAggregate = false;

  RexId parseExpression(TokenCursor &cur, int depth = 0) {
    if (depth > 48 || cur.eof()) return 0;
    return parseOr(cur, depth + 1);
  }

  std::vector<RexId> parseConjuncts(const std::vector<TokenSlice> &tokens) {
    TokenCursor cur{tokens, 0};
    const RexId root = parseExpression(cur, 0);
    std::vector<RexId> out;
    if (root) arena_.collectConjuncts(root, out);
    return out;
  }

private:
  RexArena &arena_;
  ScopeBindings &scope_;

  RexId makeBool(bool v, SourceRange r) {
    RexNode n;
    n.kind = RexKind::Boolean;
    n.boolValue = v;
    n.origin = r;
    n.nullable = false;
    return arena_.add(std::move(n));
  }

  RexId parseOr(TokenCursor &cur, int depth) {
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

  RexId parseAnd(TokenCursor &cur, int depth) {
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

  RexId parseNot(TokenCursor &cur, int depth) {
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

  RexId parseComparison(TokenCursor &cur, int depth) {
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

  RexId parseAdditive(TokenCursor &cur, int depth) {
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

  RexId parseMultiplicative(TokenCursor &cur, int depth) {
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

  RexId parseUnary(TokenCursor &cur, int depth) {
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
    return parsePrimary(cur, depth + 1);
  }

  RexId parsePrimary(TokenCursor &cur, int depth) {
    if (depth > 48 || cur.eof()) return 0;

    if (cur.eatSym("(")) {
      const RexId inner = parseExpression(cur, depth + 1);
      cur.eatSym(")");
      return inner;
    }

    const auto &tok = cur.peek();
    if (tok.kind == TokenKind::Word) {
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
        fn.isAggregateCall = isAggregateFunctionName(upperFn);
        if (fn.isAggregateCall) sawAggregate = true;
        fn.args = std::move(args);
        fn.origin = {first.range.begin, endR.end};
        return arena_.add(std::move(fn));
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
};

struct ParsedTableRef {
  std::vector<std::string> parts;
  std::string alias;
  SourceRange origin{};
};

bool parseTableRef(TokenCursor &cur, ParsedTableRef &out) {
  if (cur.eof() || !isIdentToken(cur.peek())) return false;
  const auto first = cur.take();
  out.origin = first.range;
  out.parts.push_back(stripIdentQuotes(first.text));
  while (cur.eatSym(".")) {
    if (!isIdentToken(cur.peek())) break;
    const auto part = cur.take();
    out.parts.push_back(stripIdentQuotes(part.text));
    out.origin.end = part.range.end;
  }
  if (cur.eatWord("AS") && isIdentToken(cur.peek())) {
    out.alias = stripIdentQuotes(cur.take().text);
  } else if (!cur.eof() && isIdentToken(cur.peek())) {
    const std::string_view w = cur.peek().text;
    if (!isClauseBoundaryWord(w) && !isJoinStarterWord(w) &&
        !eqUpper(w, "ON") && !eqUpper(w, "USING") && !eqUpper(w, "OUTER") &&
        !eqUpper(w, "SET")) {
      out.alias = stripIdentQuotes(cur.take().text);
    }
  }
  return true;
}

JoinKind consumeJoinKind(TokenCursor &cur) {
  JoinKind kind = JoinKind::Inner;
  bool seenPrefix = false;
  while (!cur.eof() && cur.peek().kind == TokenKind::Word) {
    const std::string_view w = cur.peek().text;
    if (eqUpper(w, "INNER")) {
      kind = JoinKind::Inner;
      seenPrefix = true;
      cur.take();
    } else if (eqUpper(w, "LEFT")) {
      kind = JoinKind::Left;
      seenPrefix = true;
      cur.take();
    } else if (eqUpper(w, "RIGHT")) {
      kind = JoinKind::Right;
      seenPrefix = true;
      cur.take();
    } else if (eqUpper(w, "FULL")) {
      kind = JoinKind::Full;
      seenPrefix = true;
      cur.take();
    } else if (eqUpper(w, "CROSS")) {
      kind = JoinKind::Cross;
      seenPrefix = true;
      cur.take();
    } else if (eqUpper(w, "OUTER") || eqUpper(w, "NATURAL")) {
      seenPrefix = true;
      cur.take();
    } else {
      break;
    }
  }
  (void)seenPrefix;
  cur.eatWord("JOIN");
  return kind;
}

std::vector<std::vector<TokenSlice>> splitTopLevelCommas(const std::vector<TokenSlice> &tokens,
                                                         std::size_t startIdx = 0) {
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

RelId appendRel(LogicalPlan &plan, RelNode node) {
  plan.nodes.push_back(std::move(node));
  return static_cast<RelId>(plan.nodes.size() - 1);
}

RelId createScanNode(LogicalPlan &plan,
                     ModelSelect &q,
                     ScopeBindings &scope,
                     std::vector<std::string> &scanTables,
                     const ParsedTableRef &tbl,
                     Dialect dialect,
                     const CatalogSnapshot *catalog) {
  const std::size_t tableIdx = q.tables.size();
  ModelTable mt;
  mt.name = tbl.parts;
  mt.alias = tbl.alias;
  mt.sourceNameOrigin = tbl.origin;

  std::shared_ptr<const compiler::TableDefinition> catalogDef;
  if (catalog) {
    NameResolutionContext names;
    names.dialect = dialect;
    if (auto found = catalog->findTable(names, tbl.parts)) {
      catalogDef = std::make_shared<compiler::TableDefinition>(*found);
      mt.definition = catalogDef;
    }
  }
  q.tables.push_back(std::move(mt));
  scanTables.push_back(tbl.parts.back());

  TableInfo info;
  info.index = tableIdx;
  info.tableName = tbl.parts.back();
  info.alias = tbl.alias;
  info.outputBase = scope.columns.size();
  info.hasCatalogSchema = (catalogDef != nullptr);
  scope.tables.push_back(info);

  RelNode scan;
  scan.kind = RelKind::Scan;
  scan.query = 1;
  scan.table = tableIdx;
  scan.origin = tbl.origin;
  if (catalogDef) {
    for (const auto &col : catalogDef->columns) {
      const std::size_t ord = scope.addColumn(tableIdx, col.name);
      scan.outputs.push_back(scope.columns[ord]);
    }
  }
  return appendRel(plan, std::move(scan));
}

bool parseUint64(std::string_view s, double &out) noexcept {
  if (s.empty()) return false;
  std::uint64_t val = 0;
  const auto res = std::from_chars(s.data(), s.data() + s.size(), val);
  if (res.ec != std::errc{} || res.ptr != s.data() + s.size()) return false;
  out = static_cast<double>(val);
  return true;
}

} // namespace

CstToRelResult lowerCstToRel(const cst::GreenNode &root,
                             std::string_view source,
                             Dialect dialect,
                             const CatalogSnapshot *catalog) {
  CstToRelResult result;
  result.plan.program.sourceDialect = dialect;
  result.plan.nodes.emplace_back(); // Reserve ID 0.

  ModelSelect q;
  q.id = 1;
  q.kind = StatementKind::Select;
  result.plan.program.queries.push_back(std::move(q));
  result.plan.program.roots = {1};

  const auto script = cst::ScriptRef::root(&root, source);
  std::optional<cst::StatementRef> targetStmt;
  for (const auto stmt : script.statements()) {
    if (stmt.selectClause()) {
      targetStmt = stmt;
      break;
    }
  }
  if (!targetStmt) {
    result.diagnostics.push_back("no SELECT statement found in CST");
    return result;
  }

  collectMissingDiagnostics(*targetStmt, result.diagnostics);

  const auto selectRef = targetStmt->selectClause();
  const auto fromRef = targetStmt->fromClause();
  const auto whereRef = targetStmt->whereClause();
  const auto groupByRef = targetStmt->groupByClause();
  const auto havingRef = targetStmt->havingClause();
  const auto orderByRef = targetStmt->orderByClause();
  const auto limitRef = targetStmt->limitClause();

  ScopeBindings scope;
  CstExprLowerer exprLowerer(result.plan.rex, scope);
  ModelSelect &queryModel = result.plan.program.queries[0];
  RelId currentRoot = 0;

  // Deduplicate JoinClause nodes gathered from FromClause and Statement.
  std::vector<cst::JoinClauseRef> joinNodes;
  std::unordered_set<std::size_t> seenJoinOffsets;
  auto addJoinNode = [&](cst::JoinClauseRef j) {
    if (seenJoinOffsets.insert(j.offset()).second) joinNodes.push_back(j);
  };
  if (fromRef) {
    for (const auto j : fromRef->joins()) addJoinNode(j);
  }
  for (const auto j : targetStmt->joinClauses()) addJoinNode(j);
  std::sort(joinNodes.begin(), joinNodes.end(),
            [](const cst::JoinClauseRef &a, const cst::JoinClauseRef &b) {
              return a.offset() < b.offset();
            });

  // Lower FROM and inline/separate JOIN clauses.
  if (fromRef) {
    std::vector<TokenSlice> fromTokens;
    collectTokens(*fromRef, fromTokens, &seenJoinOffsets);
    TokenCursor cur{fromTokens, 0};
    cur.eatWord("FROM");

    ParsedTableRef baseTable;
    if (parseTableRef(cur, baseTable)) {
      currentRoot = createScanNode(result.plan, queryModel, scope, result.scanTables,
                                   baseTable, dialect, catalog);
    }

    while (!cur.eof()) {
      if (cur.eatSym(",")) {
        ParsedTableRef nextTable;
        if (!parseTableRef(cur, nextTable)) break;
        const RelId rhs = createScanNode(result.plan, queryModel, scope, result.scanTables,
                                         nextTable, dialect, catalog);
        RelNode join;
        join.kind = RelKind::Join;
        join.query = 1;
        join.join = JoinKind::Cross;
        join.inputs = {currentRoot, rhs};
        join.outputs = scope.columns;
        join.origin = nextTable.origin;
        currentRoot = appendRel(result.plan, std::move(join));
      } else if (cur.peek().kind == TokenKind::Word && isJoinStarterWord(cur.peek().text)) {
        const JoinKind jk = consumeJoinKind(cur);
        ParsedTableRef rhsTable;
        if (!parseTableRef(cur, rhsTable)) break;
        const RelId rhs = createScanNode(result.plan, queryModel, scope, result.scanTables,
                                         rhsTable, dialect, catalog);
        std::vector<RexId> joinPreds;
        if (cur.eatWord("ON")) {
          std::vector<TokenSlice> onTokens;
          while (!cur.eof() && !(cur.peek().kind == TokenKind::Word &&
                                 (isJoinStarterWord(cur.peek().text) ||
                                  isClauseBoundaryWord(cur.peek().text)))) {
            if (cur.atSym(",")) break;
            onTokens.push_back(cur.take());
          }
          joinPreds = exprLowerer.parseConjuncts(onTokens);
        }
        RelNode join;
        join.kind = RelKind::Join;
        join.query = 1;
        join.join = jk;
        join.inputs = {currentRoot, rhs};
        join.rexPredicates = std::move(joinPreds);
        join.outputs = scope.columns;
        join.origin = rhsTable.origin;
        currentRoot = appendRel(result.plan, std::move(join));
      } else {
        cur.take();
      }
    }
  }

  for (const auto jRef : joinNodes) {
    std::vector<TokenSlice> jTokens;
    collectTokens(jRef, jTokens);
    TokenCursor cur{jTokens, 0};
    const JoinKind jk = consumeJoinKind(cur);
    ParsedTableRef rhsTable;
    if (!parseTableRef(cur, rhsTable)) continue;
    const RelId rhs = createScanNode(result.plan, queryModel, scope, result.scanTables,
                                     rhsTable, dialect, catalog);
    std::vector<RexId> joinPreds;
    if (cur.eatWord("ON")) {
      std::vector<TokenSlice> onTokens;
      while (!cur.eof() && !(cur.peek().kind == TokenKind::Word &&
                             isClauseBoundaryWord(cur.peek().text))) {
        onTokens.push_back(cur.take());
      }
      joinPreds = exprLowerer.parseConjuncts(onTokens);
    }
    if (!currentRoot) {
      currentRoot = rhs;
    } else {
      RelNode join;
      join.kind = RelKind::Join;
      join.query = 1;
      join.join = jk;
      join.inputs = {currentRoot, rhs};
      join.rexPredicates = std::move(joinPreds);
      join.outputs = scope.columns;
      join.origin = jRef.fullRange();
      currentRoot = appendRel(result.plan, std::move(join));
    }
  }

  if (!currentRoot) {
    RelNode values;
    values.kind = RelKind::Values;
    values.query = 1;
    values.valueCount = 1;
    values.origin = selectRef->fullRange();
    currentRoot = appendRel(result.plan, std::move(values));
  }

  // WHERE -> Filter
  if (whereRef) {
    std::vector<TokenSlice> wTokens;
    collectTokens(*whereRef, wTokens);
    if (!wTokens.empty() && wTokens.front().kind == TokenKind::Word &&
        eqUpper(wTokens.front().text, "WHERE")) {
      wTokens.erase(wTokens.begin());
    }
    auto preds = exprLowerer.parseConjuncts(wTokens);
    if (!preds.empty()) {
      RelNode filter;
      filter.kind = RelKind::Filter;
      filter.query = 1;
      filter.inputs = {currentRoot};
      filter.rexPredicates = std::move(preds);
      filter.outputs = scope.columns;
      filter.origin = whereRef->fullRange();
      currentRoot = appendRel(result.plan, std::move(filter));
    }
  }

  // Pre-lower SELECT items to detect aggregates and DISTINCT before building Aggregate/Project.
  bool selectDistinct = false;
  std::vector<RexId> projExprs;
  std::vector<ColumnRef> projOutputs;
  if (selectRef) {
    std::vector<TokenSlice> sTokens;
    collectTokens(*selectRef, sTokens);
    std::size_t start = 0;
    if (start < sTokens.size() && sTokens[start].kind == TokenKind::Word &&
        eqUpper(sTokens[start].text, "SELECT")) {
      ++start;
    }
    if (start < sTokens.size() && sTokens[start].kind == TokenKind::Word &&
        eqUpper(sTokens[start].text, "DISTINCT")) {
      selectDistinct = true;
      ++start;
    } else if (start < sTokens.size() && sTokens[start].kind == TokenKind::Word &&
               eqUpper(sTokens[start].text, "ALL")) {
      ++start;
    }

    const auto items = splitTopLevelCommas(sTokens, start);
    for (std::size_t i = 0; i < items.size(); ++i) {
      const auto &item = items[i];
      if (item.empty()) continue;

      std::string alias;
      std::size_t exprEnd = item.size();
      if (item.size() >= 3 && item[item.size() - 2].kind == TokenKind::Word &&
          eqUpper(item[item.size() - 2].text, "AS") && isIdentToken(item.back())) {
        alias = stripIdentQuotes(item.back().text);
        exprEnd = item.size() - 2;
      } else if (item.size() >= 2 && isIdentToken(item.back()) &&
                 !eqUpper(item.back().text, "NULL") && !eqUpper(item.back().text, "TRUE") &&
                 !eqUpper(item.back().text, "FALSE")) {
        const auto &prev = item[item.size() - 2];
        const bool prevCanEndExpr =
            isIdentToken(prev) || prev.kind == TokenKind::Number ||
            prev.kind == TokenKind::String ||
            (prev.kind == TokenKind::Symbol && prev.text == ")");
        if (prevCanEndExpr) {
          alias = stripIdentQuotes(item.back().text);
          exprEnd = item.size() - 1;
        }
      }

      std::vector<TokenSlice> exprTokens(item.begin(),
                                         item.begin() + static_cast<std::ptrdiff_t>(exprEnd));
      TokenCursor eCur{exprTokens, 0};
      const RexId eid = exprLowerer.parseExpression(eCur, 0);
      if (!eid) continue;
      projExprs.push_back(eid);

      if (!alias.empty()) {
        projOutputs.push_back({1, std::size_t(-1), std::move(alias)});
      } else {
        const auto &rn = result.plan.rex.get(eid);
        if (rn.kind == RexKind::InputRef && rn.column) {
          projOutputs.push_back(*rn.column);
        } else {
          projOutputs.push_back({1, std::size_t(-1), "expr_" + std::to_string(i)});
        }
      }
    }
  }

  // GROUP BY & implicit Aggregate + HAVING
  std::vector<RexId> groupKeys;
  if (groupByRef) {
    std::vector<TokenSlice> gTokens;
    collectTokens(*groupByRef, gTokens);
    std::size_t start = 0;
    if (start < gTokens.size() && gTokens[start].kind == TokenKind::Word &&
        eqUpper(gTokens[start].text, "GROUP")) {
      ++start;
    }
    if (start < gTokens.size() && gTokens[start].kind == TokenKind::Word &&
        eqUpper(gTokens[start].text, "BY")) {
      ++start;
    }
    for (const auto &item : splitTopLevelCommas(gTokens, start)) {
      TokenCursor gCur{item, 0};
      if (const RexId gid = exprLowerer.parseExpression(gCur, 0)) {
        groupKeys.push_back(gid);
      }
    }
  }

  std::vector<RexId> havingPreds;
  if (havingRef) {
    std::vector<TokenSlice> hTokens;
    collectTokens(*havingRef, hTokens);
    if (!hTokens.empty() && hTokens.front().kind == TokenKind::Word &&
        eqUpper(hTokens.front().text, "HAVING")) {
      hTokens.erase(hTokens.begin());
    }
    havingPreds = exprLowerer.parseConjuncts(hTokens);
  }

  if (!groupKeys.empty() || exprLowerer.sawAggregate || !havingPreds.empty()) {
    RelNode agg;
    agg.kind = RelKind::Aggregate;
    agg.query = 1;
    agg.inputs = {currentRoot};
    agg.rexKeys = std::move(groupKeys);
    agg.outputs = scope.columns;
    agg.origin = groupByRef ? groupByRef->fullRange() : selectRef->fullRange();
    currentRoot = appendRel(result.plan, std::move(agg));
  }

  if (!havingPreds.empty()) {
    RelNode having;
    having.kind = RelKind::Filter;
    having.query = 1;
    having.inputs = {currentRoot};
    having.rexPredicates = std::move(havingPreds);
    having.outputs = scope.columns;
    having.origin = havingRef->fullRange();
    currentRoot = appendRel(result.plan, std::move(having));
  }

  // SELECT -> Project
  if (selectRef) {
    RelNode proj;
    proj.kind = RelKind::Project;
    proj.query = 1;
    proj.inputs = {currentRoot};
    proj.rexKeys = projExprs;
    proj.outputs = projOutputs;
    proj.distinct = selectDistinct;
    proj.origin = selectRef->fullRange();
    currentRoot = appendRel(result.plan, std::move(proj));
  }

  if (selectDistinct) {
    RelNode dist;
    dist.kind = RelKind::Aggregate;
    dist.query = 1;
    dist.distinct = true;
    dist.inputs = {currentRoot};
    dist.rexKeys = std::move(projExprs);
    dist.outputs = std::move(projOutputs);
    dist.origin = selectRef->fullRange();
    currentRoot = appendRel(result.plan, std::move(dist));
  }

  // ORDER BY -> Sort
  if (orderByRef) {
    std::vector<TokenSlice> oTokens;
    collectTokens(*orderByRef, oTokens);
    std::size_t start = 0;
    if (start < oTokens.size() && oTokens[start].kind == TokenKind::Word &&
        eqUpper(oTokens[start].text, "ORDER")) {
      ++start;
    }
    if (start < oTokens.size() && oTokens[start].kind == TokenKind::Word &&
        eqUpper(oTokens[start].text, "BY")) {
      ++start;
    }
    RelNode sort;
    sort.kind = RelKind::Sort;
    sort.query = 1;
    sort.inputs = {currentRoot};
    sort.outputs = result.plan.nodes[currentRoot].outputs;
    sort.origin = orderByRef->fullRange();
    for (const auto &item : splitTopLevelCommas(oTokens, start)) {
      if (item.empty()) continue;
      std::size_t end = item.size();
      bool desc = false;
      std::string nulls;
      if (end >= 2 && item[end - 2].kind == TokenKind::Word &&
          eqUpper(item[end - 2].text, "NULLS") && item[end - 1].kind == TokenKind::Word &&
          (eqUpper(item[end - 1].text, "FIRST") || eqUpper(item[end - 1].text, "LAST"))) {
        nulls = upperCopy(item[end - 1].text);
        end -= 2;
      }
      if (end >= 1 && item[end - 1].kind == TokenKind::Word) {
        if (eqUpper(item[end - 1].text, "DESC")) {
          desc = true;
          --end;
        } else if (eqUpper(item[end - 1].text, "ASC")) {
          desc = false;
          --end;
        }
      }
      std::vector<TokenSlice> exprSlice(item.begin(),
                                        item.begin() + static_cast<std::ptrdiff_t>(end));
      TokenCursor oCur{exprSlice, 0};
      if (const RexId kid = exprLowerer.parseExpression(oCur, 0)) {
        sort.rexKeys.push_back(kid);
        sort.descending.push_back(desc);
        sort.nullOrdering.push_back(std::move(nulls));
      }
    }
    if (!sort.rexKeys.empty()) {
      currentRoot = appendRel(result.plan, std::move(sort));
    }
  }

  // LIMIT / OFFSET / FETCH FIRST -> Limit
  if (limitRef) {
    std::vector<TokenSlice> lTokens;
    collectTokens(*limitRef, lTokens);
    TokenCursor cur{lTokens, 0};
    std::optional<double> limitVal;
    std::optional<double> offsetVal;
    RexId limitRex = 0;

    if (cur.eatWord("LIMIT")) {
      double firstNum = 0;
      if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
          parseUint64(cur.peek().text, firstNum)) {
        const auto nt = cur.take();
        if (cur.eatSym(",")) {
          // MySQL LIMIT offset, count
          double secondNum = 0;
          if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
              parseUint64(cur.peek().text, secondNum)) {
            const auto ct = cur.take();
            offsetVal = firstNum;
            limitVal = secondNum;
            RexNode ln;
            ln.kind = RexKind::Int64;
            ln.intValue = static_cast<std::int64_t>(secondNum);
            ln.origin = ct.range;
            ln.nullable = false;
            limitRex = result.plan.rex.add(std::move(ln));
          }
        } else {
          limitVal = firstNum;
          RexNode ln;
          ln.kind = RexKind::Int64;
          ln.intValue = static_cast<std::int64_t>(firstNum);
          ln.origin = nt.range;
          ln.nullable = false;
          limitRex = result.plan.rex.add(std::move(ln));
        }
      }
      if (cur.eatWord("OFFSET")) {
        double offNum = 0;
        if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
            parseUint64(cur.peek().text, offNum)) {
          cur.take();
          offsetVal = offNum;
        }
      }
    } else if (cur.eatWord("OFFSET")) {
      double offNum = 0;
      if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
          parseUint64(cur.peek().text, offNum)) {
        cur.take();
        offsetVal = offNum;
      }
    } else if (cur.eatWord("FETCH")) {
      cur.eatWord("FIRST");
      cur.eatWord("NEXT");
      double nVal = 0;
      if (!cur.eof() && cur.peek().kind == TokenKind::Number &&
          parseUint64(cur.peek().text, nVal)) {
        const auto nt = cur.take();
        limitVal = nVal;
        RexNode ln;
        ln.kind = RexKind::Int64;
        ln.intValue = static_cast<std::int64_t>(nVal);
        ln.origin = nt.range;
        ln.nullable = false;
        limitRex = result.plan.rex.add(std::move(ln));
      }
    }

    if (limitVal || offsetVal) {
      RelNode lim;
      lim.kind = RelKind::Limit;
      lim.query = 1;
      lim.inputs = {currentRoot};
      lim.outputs = result.plan.nodes[currentRoot].outputs;
      lim.rowLimit = limitVal;
      lim.rowOffset = offsetVal ? offsetVal : std::optional<double>{0};
      lim.origin = limitRef->fullRange();
      if (limitRex) lim.rexKeys.push_back(limitRex);
      currentRoot = appendRel(result.plan, std::move(lim));
    }
  }

  result.plan.root = currentRoot;
  result.loweredFromCst = (currentRoot != 0);
  return result;
}

CstToRelResult lowerCstToRel(Dialect dialect,
                             std::string_view source,
                             const CatalogSnapshot *catalog,
                             LanguageOptions options) {
  const auto parsed = cst::parseSqlCst(dialect, source, options);
  if (!parsed.green) {
    CstToRelResult fail;
    fail.plan.program.sourceDialect = dialect;
    fail.diagnostics.push_back("failed to parse SQL CST");
    return fail;
  }
  return lowerCstToRel(*parsed.green, source, dialect, catalog);
}

} // namespace quesail::sql::optimizer
