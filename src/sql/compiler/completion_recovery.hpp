#pragma once
#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::compiler::detail {
// Repair only the analysis copy. Let normal lowering decide which outer
// relations are visible (scalar subqueries, LATERAL/APPLY, CTEs, shadowing).
// Never import aliases by scanning the parent text.
inline std::optional<std::string> recoverQueryTail(const Compilation &attempt, std::size_t cursor) {
  const auto &tokens = attempt.tokens;
  const auto &input = attempt.source.text();
  if (attempt.syntaxValid || input.size() > 128 * 1024 || tokens.size() > 8192 ||
      std::any_of(attempt.diagnostics.begin(), attempt.diagnostics.end(), [](const Diagnostic &d) {
        return d.code != DiagnosticCode::ExpectedToken && d.code != DiagnosticCode::UnsupportedSyntax;
      }))
    return {};
  struct Frame {
    bool query = false;
    bool derived = false;
    bool needsOn = false;
  };
  std::vector<Frame> stack;
  std::vector<const Token *> significant;
  auto word = [&](std::size_t back, std::string_view value) {
    if (back >= significant.size()) return false;
    const auto &t = *significant[significant.size() - 1 - back];
    return t.kind == TokenKind::Word && asciiUpper(t.value) == value;
  };
  std::size_t end = input.size();
  bool select = false;
  for (const auto &token : tokens) {
    if (token.kind == TokenKind::Comment || token.kind == TokenKind::End) continue;
    if (token.kind == TokenKind::Symbol && token.value == ";") {
      if (token.range.begin > cursor) {
        end = token.range.begin;
        break;
      }
      significant.clear();
      stack.clear();
      select = false;
      continue;
    }
    if (token.kind == TokenKind::Symbol && token.value == "(") {
      if (stack.size() >= std::min<std::size_t>(32, attempt.options.limits.nesting)) return {};
      const auto skip = word(0, "LATERAL") ? 1u : 0u;
      const bool join = word(skip, "JOIN");
      const bool derived = join || word(skip, "FROM") || word(skip, "APPLY") || skip;
      stack.push_back({false, derived, join && !word(skip + 1, "CROSS") && !word(skip + 1, "NATURAL")});
    } else if (token.kind == TokenKind::Symbol && token.value == ")") {
      if (stack.empty()) return {};
      stack.pop_back();
    } else if (token.kind == TokenKind::Word && asciiUpper(token.value) == "SELECT") {
      select = true;
      if (!stack.empty()) stack.back().query = true;
    }
    significant.push_back(&token);
  }
  if (!select || significant.empty() || cursor >= end) return {};
  std::string suffix;
  if (significant.back()->range.begin > cursor &&
      (word(0, "WHERE") || word(0, "HAVING") || word(0, "ON") || word(0, "AND") || word(0, "OR")))
    suffix = " 1=1";
  if (suffix.empty() && std::none_of(stack.begin(), stack.end(), [](const Frame &f) { return f.query; }))
    return {};
  // A line break also closes any trailing single-line comment.
  suffix.insert(0, 1, '\n');
  for (std::size_t i = stack.size(); i > 0; --i) {
    const auto &frame = stack[i - 1];
    suffix += ')';
    if (frame.query && frame.derived) {
      suffix += " qs_pending_" + std::to_string(i);
      if (frame.needsOn) suffix += attempt.dialect == Dialect::PostgreSQL ? " ON TRUE" : " ON 1=1";
    }
  }
  return input.substr(0, end) + suffix;
}
} // namespace quesail::sql::compiler::detail
