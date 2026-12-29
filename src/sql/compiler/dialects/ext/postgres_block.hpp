#pragma once

#include "parser.hpp"

namespace quesail::sql::compiler::routine_detail {

// Recognize an unquoted anonymous block only for a profile that supports
// it. Look at significant words, never at string contents or quoted names.
inline bool postgresAnonymousStart(const std::vector<Token> &tokens, std::size_t at) {
  if (at >= tokens.size() || tokens.size() - at < 2) return false;
  const auto word = [&](std::size_t offset, std::string_view value) {
    if (offset >= tokens.size() - at) return false;
    const auto &token = tokens[at + offset];
    return token.kind == TokenKind::Word && token.value.size() == value.size() &&
           asciiUpper(token.value) == value;
  };
  const auto &next = tokens[at + 1];
  if (next.kind == TokenKind::End || (next.kind == TokenKind::Symbol && next.value == ";")) return false;
  if (word(0, "DECLARE")) {
    // A client cursor is a complete SQL command. Never let it capture the
    // following statements as a variable declaration section.
    return !word(2, "BINARY") && !word(2, "SCROLL") && !word(2, "NO") &&
           !word(2, "ASENSITIVE") && !word(2, "INSENSITIVE") && !word(2, "CURSOR");
  }
  return word(0, "BEGIN") && !word(1, "WORK") && !word(1, "TRANSACTION") &&
         !word(1, "ISOLATION") && !word(1, "READ") && !word(1, "DEFERRABLE") &&
         !word(1, "NOT") && !word(1, "ATOMIC") && !word(1, "TRAN");
}
} // namespace quesail::sql::compiler::routine_detail
