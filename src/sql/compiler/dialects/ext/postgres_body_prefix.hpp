#pragma once

#include "parser.hpp"

namespace quesail::sql::compiler {

// Only the literal in the body slot is SQL/PL code. Keep this recognition
// lexical so formatting and caret recovery agree even before the parser can
// close the body. A semicolon inside a string/comment is never a token here.
class PostgresBodyPrefix {
  enum class State { Start, Create, Or, Replace, Header, As, Do, Language, Ignore };
  State state = State::Start;
  std::size_t depth = 0;

public:
  bool expectsBody() const { return state == State::As || state == State::Do; }

  void consume(const Token &token) {
    if (token.kind == TokenKind::Comment || token.kind == TokenKind::End) return;
    const auto symbol = [&](std::string_view value) {
      return token.kind == TokenKind::Symbol && token.value == value;
    };
    if (symbol(";")) {
      state = State::Start;
      depth = 0;
      return;
    }
    if (state == State::Ignore) return;
    const auto word = token.kind == TokenKind::Word && token.value.size() <= 9
        ? asciiUpper(token.value) : std::string{};
    switch (state) {
    case State::Start:
      if (symbol("/")) return; // client separator after END;
      if (word == "DO") { state = State::Do; return; }
      if (word == "CREATE") { state = State::Create; return; }
      break;
    case State::Create:
      if (word == "OR") { state = State::Or; return; }
      [[fallthrough]];
    case State::Replace:
      if (word == "FUNCTION" || word == "PROCEDURE") { state = State::Header; return; }
      break;
    case State::Or:
      if (word == "REPLACE") { state = State::Replace; return; }
      break;
    case State::Header:
      // Skip defaults (including casts) and RETURNS TABLE definitions.
      if (symbol("(")) { ++depth; return; }
      if (symbol(")") && depth) { --depth; return; }
      if (depth) return;
      if (word == "AS") { state = State::As; return; }
      // Unquoted Gauss/SPL and SQL-standard bodies own their literals.
      if (word != "IS" && word != "BEGIN" && word != "RETURN") return;
      break;
    case State::Do:
      if (word == "LANGUAGE") { state = State::Language; return; }
      break;
    case State::Language:
      if (token.kind == TokenKind::Word || token.kind == TokenKind::Identifier ||
          token.kind == TokenKind::String) { state = State::As; return; }
      break;
    case State::As:
    case State::Ignore:
      break;
    }
    state = State::Ignore;
  }
};

} // namespace quesail::sql::compiler
