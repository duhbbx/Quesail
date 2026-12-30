// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/speculative_fork.hpp"

#include <cctype>

namespace quesail::sql::compiler {
namespace {

bool eqUpper(std::string_view text, std::string_view upper) noexcept {
  if (text.size() != upper.size()) return false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(text[i])) !=
        static_cast<unsigned char>(upper[i])) {
      return false;
    }
  }
  return true;
}

bool isTSqlStatementStarter(const Token &tok) noexcept {
  if (tok.kind != TokenKind::Word) return false;
  const std::string_view v = tok.value;
  return eqUpper(v, "SELECT") || eqUpper(v, "INSERT") || eqUpper(v, "UPDATE") ||
         eqUpper(v, "DELETE") || eqUpper(v, "MERGE") || eqUpper(v, "DECLARE") ||
         eqUpper(v, "SET") || eqUpper(v, "CREATE") || eqUpper(v, "ALTER") ||
         eqUpper(v, "DROP") || eqUpper(v, "TRUNCATE") || eqUpper(v, "EXEC") ||
         eqUpper(v, "EXECUTE") || eqUpper(v, "PRINT") || eqUpper(v, "BEGIN") ||
         eqUpper(v, "IF") || eqUpper(v, "WHILE") || eqUpper(v, "RETURN") ||
         eqUpper(v, "WITH") || eqUpper(v, "GRANT") || eqUpper(v, "REVOKE");
}

bool isOperatorContinuation(const Token &tok) noexcept {
  if (tok.kind == TokenKind::Symbol) {
    return tok.value == "=" || tok.value == "+" || tok.value == "-" ||
           tok.value == "*" || tok.value == "/" || tok.value == "," ||
           tok.value == "(" || tok.value == "==" || tok.value == "<>" ||
           tok.value == "!=" || tok.value == "<" || tok.value == ">" ||
           tok.value == "<=" || tok.value == ">=";
  }
  if (tok.kind == TokenKind::Word) {
    return eqUpper(tok.value, "AND") || eqUpper(tok.value, "OR") ||
           eqUpper(tok.value, "UNION") || eqUpper(tok.value, "INTERSECT") ||
           eqUpper(tok.value, "EXCEPT") || eqUpper(tok.value, "AS") ||
           eqUpper(tok.value, "FROM") || eqUpper(tok.value, "INTO") ||
           eqUpper(tok.value, "IN") || eqUpper(tok.value, "EXISTS") ||
           eqUpper(tok.value, "ON") || eqUpper(tok.value, "SET") ||
           eqUpper(tok.value, "WHERE") || eqUpper(tok.value, "WHEN") ||
           eqUpper(tok.value, "THEN") || eqUpper(tok.value, "ELSE") ||
           eqUpper(tok.value, "BEGIN") || eqUpper(tok.value, "GO");
  }
  return false;
}

} // namespace

void SpeculativeForkEngine::clear() noexcept {
  memo_.clear();
  stats_ = SpeculativeForkStats{};
}

std::uint64_t SpeculativeForkEngine::makeKey(std::size_t cursor,
                                             SpeculativeForkKind kind) const noexcept {
  return (static_cast<std::uint64_t>(cursor) << 8) |
         static_cast<std::uint64_t>(static_cast<std::uint8_t>(kind));
}

SpeculativeForkDecision SpeculativeForkEngine::probe(Dialect dialect,
                                                     const std::vector<Token> &tokens,
                                                     std::size_t cursor,
                                                     SpeculativeForkKind kind) {
  ++stats_.probes;
  const std::uint64_t key = makeKey(cursor, kind);
  const auto it = memo_.find(key);
  if (it != memo_.end()) {
    ++stats_.memoHits;
    SpeculativeForkDecision d = it->second;
    d.memoHit = true;
    return d;
  }
  SpeculativeForkDecision dec = runProbeUncached(dialect, tokens, cursor, kind);
  stats_.totalTokensInspected += dec.tokensInspected;
  if (dec.budgetExhausted) ++stats_.budgetStops;
  memo_.emplace(key, dec);
  return dec;
}

SpeculativeForkDecision SpeculativeForkEngine::runProbeUncached(
    Dialect,
    const std::vector<Token> &tokens,
    std::size_t cursor,
    SpeculativeForkKind kind) {
  SpeculativeForkDecision d;
  const std::size_t n = tokens.size();
  if (cursor >= n) return d;

  switch (kind) {
  case SpeculativeForkKind::TSqlStatementBoundary: {
    d.tokensInspected = 1;
    if (cursor == 0) return d;
    const Token &cur = tokens[cursor];
    const Token &prev = tokens[cursor - 1];
    if (cur.kind == TokenKind::End || !isTSqlStatementStarter(cur)) return d;
    if (prev.kind == TokenKind::Symbol && prev.value == ";") {
      d.matched = true;
      d.endToken = cursor;
      return d;
    }
    if (isOperatorContinuation(prev)) return d;
    // Check that we are not inside open parentheses (bounded backward check).
    int depth = 0;
    const std::size_t backLimit = cursor > budget_.maxLookaheadTokens ? cursor - budget_.maxLookaheadTokens : 0;
    for (std::size_t i = cursor; i > backLimit; --i) {
      ++d.tokensInspected;
      const Token &t = tokens[i - 1];
      if (t.value == ")") ++depth;
      else if (t.value == "(") {
        if (depth == 0) return d;
        --depth;
      } else if (t.value == ";") {
        break;
      }
    }
    // `UPDATE t SET ...` has SET as a clause, not a standalone statement starter.
    if (eqUpper(cur.value, "SET")) {
      std::size_t look = cursor;
      while (look > backLimit && look > 0) {
        --look;
        const Token &t = tokens[look];
        if (t.value == ";") break;
        if (t.kind == TokenKind::Word) {
          if (eqUpper(t.value, "UPDATE")) return d;
          if (eqUpper(t.value, "SELECT") || eqUpper(t.value, "INSERT") ||
              eqUpper(t.value, "DELETE") || eqUpper(t.value, "DECLARE") ||
              eqUpper(t.value, "CREATE") || eqUpper(t.value, "ALTER")) break;
        }
      }
    }
    // `INSERT INTO t SELECT ...` is a single statement, not a boundary.
    if (eqUpper(cur.value, "SELECT")) {
      std::size_t look = cursor;
      while (look > backLimit && look > 0) {
        --look;
        const Token &t = tokens[look];
        if (t.value == ";") break;
        if (t.kind == TokenKind::Word &&
            (eqUpper(t.value, "INSERT") || eqUpper(t.value, "DECLARE") ||
             eqUpper(t.value, "UPDATE") || eqUpper(t.value, "DELETE") ||
             eqUpper(t.value, "WITH"))) {
          if (eqUpper(t.value, "INSERT") || eqUpper(t.value, "WITH")) return d;
          break;
        }
      }
    }
    d.matched = true;
    d.endToken = cursor;
    return d;
  }

  case SpeculativeForkKind::PostgresTypeCastVsOperator: {
    // Recognizes `::type_name` (including multi-word / array `[]` / precision `(n,m)`).
    if (tokens[cursor].value != "::" || cursor + 1 >= n) return d;
    std::size_t p = cursor + 1;
    std::size_t steps = 1;
    if (tokens[p].kind != TokenKind::Word) return d;
    ++p;
    ++steps;
    while (p < n && steps < budget_.maxLookaheadTokens) {
      if (tokens[p].value == "." && p + 1 < n && tokens[p + 1].kind == TokenKind::Word) {
        p += 2;
        steps += 2;
        continue;
      }
      if (tokens[p].value == "[" && p + 1 < n && tokens[p + 1].value == "]") {
        p += 2;
        steps += 2;
        continue;
      }
      if (tokens[p].value == "(") {
        int pd = 1;
        ++p;
        ++steps;
        while (p < n && pd > 0 && steps < budget_.maxLookaheadTokens) {
          if (tokens[p].value == "(") ++pd;
          else if (tokens[p].value == ")") --pd;
          ++p;
          ++steps;
        }
        if (pd != 0) {
          d.budgetExhausted = true;
          d.tokensInspected = steps;
          return d;
        }
        continue;
      }
      if (tokens[p].kind == TokenKind::Word &&
          (eqUpper(tokens[p].value, "VARYING") || eqUpper(tokens[p].value, "PRECISION") ||
           eqUpper(tokens[p].value, "WITH") || eqUpper(tokens[p].value, "WITHOUT") ||
           eqUpper(tokens[p].value, "TIME") || eqUpper(tokens[p].value, "ZONE"))) {
        ++p;
        ++steps;
        continue;
      }
      break;
    }
    d.matched = true;
    d.endToken = p;
    d.tokensInspected = steps;
    return d;
  }

  case SpeculativeForkKind::SemiStructuredPathChain: {
    // Recognizes Snowflake/BigQuery chains: `col:a.b[0]:c::NUMBER`
    if (tokens[cursor].kind != TokenKind::Word) return d;
    std::size_t p = cursor + 1;
    std::size_t steps = 1;
    bool sawPathOp = false;
    while (p < n && steps < budget_.maxLookaheadTokens) {
      const std::string_view v = tokens[p].value;
      if ((v == ":" || v == ".") && p + 1 < n &&
          (tokens[p + 1].kind == TokenKind::Word || tokens[p + 1].kind == TokenKind::String)) {
        if (v == ":") sawPathOp = true;
        p += 2;
        steps += 2;
        continue;
      }
      if (v == "[" && p + 2 < n && tokens[p + 2].value == "]") {
        sawPathOp = true;
        p += 3;
        steps += 3;
        continue;
      }
      if (sawPathOp && v == "::" && p + 1 < n && tokens[p + 1].kind == TokenKind::Word) {
        p += 2;
        steps += 2;
        break;
      }
      break;
    }
    d.budgetExhausted = (steps >= budget_.maxLookaheadTokens);
    d.matched = sawPathOp;
    d.endToken = p;
    d.tokensInspected = steps;
    return d;
  }

  case SpeculativeForkKind::RowVsSubqueryParen: {
    if (tokens[cursor].value != "(") return d;
    std::size_t p = cursor + 1;
    std::size_t steps = 1;
    while (p < n && tokens[p].value == "(" && steps < budget_.maxLookaheadTokens) {
      ++p;
      ++steps;
    }
    d.tokensInspected = steps;
    if (p < n && tokens[p].kind == TokenKind::Word &&
        (eqUpper(tokens[p].value, "SELECT") || eqUpper(tokens[p].value, "WITH") ||
         eqUpper(tokens[p].value, "VALUES") || eqUpper(tokens[p].value, "TABLE"))) {
      d.matched = true;
      d.endToken = p;
    }
    return d;
  }
  }
  return d;
}

std::vector<std::size_t> SpeculativeForkEngine::findTSqlImplicitBoundaries(
    const std::vector<Token> &tokens) {
  std::vector<std::size_t> starts;
  if (tokens.empty()) return starts;
  if (tokens[0].kind != TokenKind::End) starts.push_back(0);
  for (std::size_t i = 1; i < tokens.size(); ++i) {
    if (tokens[i].kind == TokenKind::End) break;
    const auto dec = probe(Dialect{}, tokens, i, SpeculativeForkKind::TSqlStatementBoundary);
    if (dec.matched) starts.push_back(i);
  }
  return starts;
}

} // namespace quesail::sql::compiler
