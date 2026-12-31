// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "routine_internal.hpp"
#include <cmath>
#include <cstdlib>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler::routine_detail {
namespace {

constexpr unsigned kPgAttrLeakproof = 1u << 0;
constexpr unsigned kPgAttrParallel = 1u << 1;
constexpr unsigned kPgAttrCost = 1u << 2;
constexpr unsigned kPgAttrRows = 1u << 3;
constexpr unsigned kPgAttrSupport = 1u << 4;
constexpr unsigned kPgAttrFenced = 1u << 5;
constexpr unsigned kPgAttrShippable = 1u << 6;
constexpr unsigned kPgAttrPackage = 1u << 7;
constexpr unsigned kPgAttrPipelined = 1u << 8;
constexpr unsigned kPgAttrResultCache = 1u << 9;

class RoutineAttrCursor {
public:
  RoutineAttrCursor(const std::vector<Token> &tokens, std::size_t &at)
      : tokens_(tokens), at_(at) {}

  const Token &token(std::size_t offset = 0) const {
    const std::size_t idx = at_ + offset;
    return tokens_.at(idx < tokens_.size() ? idx : tokens_.size() - 1);
  }

  bool is(std::string_view word, std::size_t offset = 0) const {
    return structuralSpelling(token(offset)) == word;
  }

  bool eat(std::string_view word) {
    if (!is(word)) return false;
    ++at_;
    return true;
  }

  Token take() {
    const Token tok = token();
    if (at_ + 1 < tokens_.size()) ++at_;
    return tok;
  }

  Diagnostic error(DiagnosticCode code, SourceRange range, std::string message) const {
    return Diagnostic{code, range, std::move(message)};
  }

  Diagnostic errorHere(std::string message,
                       DiagnosticCode code = DiagnosticCode::InvalidQueryShape) const {
    return error(code, token().range, std::move(message));
  }

  std::optional<Diagnostic> parseQualifiedName() {
    const auto &first = token();
    if (first.kind != TokenKind::Word && first.kind != TokenKind::Identifier)
      return errorHere("expected an identifier", DiagnosticCode::ExpectedToken);
    take();
    std::size_t parts = 1;
    while (eat(".")) {
      if (++parts > 3)
        return errorHere("qualified name has too many parts");
      const auto &part = token();
      if (part.kind != TokenKind::Word && part.kind != TokenKind::Identifier)
        return errorHere("expected an identifier after '.'", DiagnosticCode::ExpectedToken);
      take();
    }
    return std::nullopt;
  }

  std::optional<Diagnostic> parsePositiveNumber(std::string_view label) {
    const auto &num = token();
    if (num.kind != TokenKind::Number)
      return errorHere(std::string(label) + " requires a positive number",
                       DiagnosticCode::ExpectedToken);
    char *end = nullptr;
    const double value = std::strtod(num.value.c_str(), &end);
    if (!end || *end != '\0' || !std::isfinite(value) || value <= 0.0)
      return error(DiagnosticCode::InvalidQueryShape, num.range,
                   std::string(label) + " requires a positive number");
    take();
    return std::nullopt;
  }

  bool isSetValueAtom() const {
    const auto k = token().kind;
    return k == TokenKind::Word || k == TokenKind::Identifier ||
           k == TokenKind::String || k == TokenKind::Number ||
           (k == TokenKind::Symbol && (token().value == "-" || token().value == "+"));
  }

private:
  const std::vector<Token> &tokens_;
  std::size_t &at_;
};

} // namespace

// Parses PostgreSQL standalone function/procedure attributes not already handled
// by RoutineParser::attributes(): LEAKPROOF, NOT LEAKPROOF, PARALLEL, COST,
// ROWS, SUPPORT, and SET configuration_parameter.
bool tryParsePostgresCorpusAttribute(const std::vector<Token> &tokens,
                                     std::size_t &at,
                                     bool isFunction,
                                     bool supportsOpenGaussAttrs,
                                     std::optional<Diagnostic> &diagnosticOut,
                                     unsigned &seenMask) {
  RoutineAttrCursor p(tokens, at);
  const auto &first = p.token();

  if (supportsOpenGaussAttrs) {
    if (p.is("FENCED") || (p.is("NOT") && p.is("FENCED", 1))) {
      if (seenMask & kPgAttrFenced) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "duplicate or conflicting FENCED attribute");
        return true;
      }
      p.eat("NOT");
      p.eat("FENCED");
      seenMask |= kPgAttrFenced;
      return true;
    }
    if (p.is("SHIPPABLE") || (p.is("NOT") && p.is("SHIPPABLE", 1))) {
      if (seenMask & kPgAttrShippable) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "duplicate or conflicting SHIPPABLE attribute");
        return true;
      }
      p.eat("NOT");
      p.eat("SHIPPABLE");
      seenMask |= kPgAttrShippable;
      return true;
    }
    if (p.eat("PACKAGE")) {
      if (seenMask & kPgAttrPackage) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "duplicate PACKAGE attribute");
        return true;
      }
      seenMask |= kPgAttrPackage;
      return true;
    }
    if (p.eat("PIPELINED")) {
      if (!isFunction) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "PIPELINED applies only to functions");
        return true;
      }
      if (seenMask & kPgAttrPipelined) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "duplicate PIPELINED attribute");
        return true;
      }
      seenMask |= kPgAttrPipelined;
      return true;
    }
    if (p.eat("RESULT_CACHE")) {
      if (!isFunction) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "RESULT_CACHE applies only to functions");
        return true;
      }
      if (seenMask & kPgAttrResultCache) {
        diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                                "duplicate RESULT_CACHE attribute");
        return true;
      }
      seenMask |= kPgAttrResultCache;
      return true;
    }
  }

  if (p.is("LEAKPROOF") || (p.is("NOT") && p.is("LEAKPROOF", 1))) {
    if (!isFunction) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "LEAKPROOF applies only to functions");
      return true;
    }
    if (seenMask & kPgAttrLeakproof) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "duplicate or conflicting LEAKPROOF attribute");
      return true;
    }
    p.eat("NOT");
    p.eat("LEAKPROOF");
    seenMask |= kPgAttrLeakproof;
    return true;
  }

  if (p.eat("PARALLEL")) {
    if (!isFunction) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "PARALLEL applies only to functions");
      return true;
    }
    if (seenMask & kPgAttrParallel) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "duplicate or conflicting PARALLEL attribute");
      return true;
    }
    if (!p.eat("UNSAFE") && !p.eat("RESTRICTED") && !p.eat("SAFE")) {
      diagnosticOut = p.errorHere("expected UNSAFE, RESTRICTED, or SAFE after PARALLEL",
                                  DiagnosticCode::ExpectedToken);
      return true;
    }
    seenMask |= kPgAttrParallel;
    return true;
  }

  if (p.is("COST") || p.is("ROWS")) {
    const std::string label = structuralSpelling(p.take());
    const unsigned bit = (label == "COST") ? kPgAttrCost : kPgAttrRows;
    if (!isFunction) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              label + " applies only to functions");
      return true;
    }
    if (seenMask & bit) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "duplicate " + label + " attribute");
      return true;
    }
    diagnosticOut = p.parsePositiveNumber(label);
    seenMask |= bit;
    return true;
  }

  if (p.eat("SUPPORT")) {
    if (!isFunction) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "SUPPORT applies only to functions");
      return true;
    }
    if (seenMask & kPgAttrSupport) {
      diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                              "duplicate SUPPORT attribute");
      return true;
    }
    diagnosticOut = p.parseQualifiedName();
    seenMask |= kPgAttrSupport;
    return true;
  }

  if (p.eat("SET")) {
    if (auto err = p.parseQualifiedName()) {
      diagnosticOut = std::move(err);
      return true;
    }
    if (p.eat("FROM")) {
      if (!p.eat("CURRENT")) {
        diagnosticOut = p.errorHere("expected CURRENT after SET parameter FROM",
                                    DiagnosticCode::ExpectedToken);
        return true;
      }
      return true;
    }
    if (!p.eat("TO") && !p.eat("=")) {
      diagnosticOut = p.errorHere("expected TO, '=', or FROM CURRENT after SET parameter",
                                  DiagnosticCode::ExpectedToken);
      return true;
    }
    if (p.eat("DEFAULT")) return true;
    if (!p.isSetValueAtom()) {
      diagnosticOut = p.errorHere("expected a configuration value after SET parameter",
                                  DiagnosticCode::ExpectedToken);
      return true;
    }
    do {
      if (p.is("-") || p.is("+")) {
        p.take();
        if (p.token().kind != TokenKind::Number) {
          diagnosticOut = p.errorHere("expected a number after sign in SET parameter value",
                                      DiagnosticCode::ExpectedToken);
          return true;
        }
        p.take();
      } else if (p.isSetValueAtom()) {
        p.take();
      } else {
        diagnosticOut = p.errorHere("expected a configuration value after ',' in SET",
                                    DiagnosticCode::ExpectedToken);
        return true;
      }
    } while (p.eat(","));
    return true;
  }

  return false;
}

// Parses Oracle RESULT_CACHE [RELIES_ON (table_name [, ...])] on routines and
// package members.
bool tryParseOracleResultCacheAttribute(const std::vector<Token> &tokens,
                                        std::size_t &at,
                                        std::optional<Diagnostic> &diagnosticOut,
                                        bool &alreadyWritten) {
  RoutineAttrCursor p(tokens, at);
  const auto &first = p.token();
  if (!p.eat("RESULT_CACHE")) return false;
  if (alreadyWritten) {
    diagnosticOut = p.error(DiagnosticCode::InvalidQueryShape, first.range,
                            "duplicate RESULT_CACHE attribute");
    return true;
  }
  alreadyWritten = true;
  if (p.eat("RELIES_ON")) {
    if (!p.eat("(")) {
      diagnosticOut = p.errorHere("expected '(' after RELIES_ON",
                                  DiagnosticCode::ExpectedToken);
      return true;
    }
    do {
      if (auto err = p.parseQualifiedName()) {
        diagnosticOut = std::move(err);
        return true;
      }
    } while (p.eat(","));
    if (!p.eat(")")) {
      diagnosticOut = p.errorHere("expected ')' to close RELIES_ON list",
                                  DiagnosticCode::ExpectedToken);
      return true;
    }
  }
  return true;
}

std::string formatPostgresExternalLanguage(const PostgresExternalRoutine &external) {
  bool simpleIdent = !external.language.empty();
  for (std::size_t i = 0; i < external.language.size() && simpleIdent; ++i) {
    const unsigned char ch = static_cast<unsigned char>(external.language[i]);
    const bool alpha = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_';
    const bool digit = ch >= '0' && ch <= '9';
    if (i == 0 ? !alpha : (!alpha && !digit)) simpleIdent = false;
  }
  if (simpleIdent) return "LANGUAGE " + external.language;
  std::string quoted;
  quoted.reserve(external.language.size() + 2);
  quoted.push_back('"');
  for (char ch : external.language) {
    if (ch == '"') quoted.push_back('"');
    quoted.push_back(ch);
  }
  quoted.push_back('"');
  return "LANGUAGE " + quoted;
}

std::string formatPostgresExternalAsClause(const PostgresExternalRoutine &external) {
  const auto quoteSingle = [](std::string_view text) {
    std::string out;
    out.reserve(text.size() + 2);
    out.push_back('\'');
    for (char ch : text) {
      if (ch == '\'') out.push_back('\'');
      out.push_back(ch);
    }
    out.push_back('\'');
    return out;
  };
  std::string result = "AS " + quoteSingle(external.definition);
  if (external.linkSymbol) result += ", " + quoteSingle(*external.linkSymbol);
  return result;
}

} // namespace quesail::sql::compiler::routine_detail
