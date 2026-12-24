// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/pratt_precedence.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <array>

namespace quesail::sql::compiler {
namespace {

thread_local cst::CstEventStream *gExprEventSink = nullptr;

struct InfixRule {
  std::string_view op;
  std::string_view canonical;
  int lbp;
  bool rightAssoc;
};

constexpr PrattBindingPower makeBp(int lbp, bool rightAssoc, std::string_view canonical) noexcept {
  return {lbp, rightAssoc ? lbp : lbp + 1, rightAssoc, canonical};
}

inline constexpr std::array<InfixRule, 23> kCoreInfixRules = {{
    {"OR", "OR", 10, false},
    {"AND", "AND", 20, false},
    {"IS", "IS", 40, false},
    {"BETWEEN", "BETWEEN", 40, false},
    {"IN", "IN", 40, false},
    {"LIKE", "LIKE", 40, false},
    {"ILIKE", "ILIKE", 40, false},
    {"GLOB", "GLOB", 40, false},
    {"REGEXP", "REGEXP", 40, false},
    {"RLIKE", "RLIKE", 40, false},
    {"SIMILAR TO", "SIMILAR TO", 40, false},
    {"SOUNDS LIKE", "SOUNDS LIKE", 40, false},
    {"MEMBER OF", "MEMBER OF", 40, false},
    {"=", "=", 50, false},
    {"!=", "<>", 50, false},
    {"<>", "<>", 50, false},
    {"<", "<", 50, false},
    {">", ">", 50, false},
    {"<=", "<=", 50, false},
    {">=", ">=", 50, false},
    {"+", "+", 80, false},
    {"-", "-", 80, false},
    {"*", "*", 90, false},
}};

} // namespace

cst::CstEventStream *currentExprEventSink() noexcept {
  return gExprEventSink;
}

ScopedExprEventSink::ScopedExprEventSink(cst::CstEventStream *sink) noexcept
    : previous_(gExprEventSink) {
  gExprEventSink = sink;
}

ScopedExprEventSink::~ScopedExprEventSink() {
  gExprEventSink = previous_;
}

PrattBindingPower lookupInfixBindingPower(DialectProfile profile,
                                          PrattSessionFlags flags,
                                          std::string_view opUpper) noexcept {
  const auto &spec = dialectSpecFor(profile);
  const auto &lexerTraits = lexerDialectTraits(profile);
  const auto &parserTraits = dialectParserTraits(profile.dialect);

  // Dynamic session-mode handling for `||`.
  if (opUpper == "||") {
    if (spec.isFamily(DialectFamily::MySql) && profile.extension != SqlExtension::MariaDbOracle) {
      return flags.pipesAsConcat ? makeBp(80, false, "||") : makeBp(10, false, "OR");
    }
    if (lexerTraits.isSparkSql || parserTraits.hasSnowflakeParserRules ||
        spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::Oracle) ||
        spec.isFamily(DialectFamily::Sqlite) || profile.extension == SqlExtension::MariaDbOracle) {
      return makeBp(80, false, "||");
    }
    return {};
  }

  // Extension-specific operators checked before base family defaults.
  if (profile.extension == SqlExtension::ClickHouse && opUpper == "->") {
    return makeBp(5, true, "->");
  }
  // Dialect-specific binary operators.
  if (spec.isFamily(DialectFamily::MySql)) {
    if (opUpper == "<=>") return makeBp(50, false, "NULL_SAFE_EQUAL");
    if (opUpper == "XOR") return makeBp(15, false, "XOR");
    if (opUpper == "DIV" || opUpper == "MOD") return makeBp(90, false, opUpper);
  }
  if (spec.isFamily(DialectFamily::Postgres)) {
    if (opUpper == "::") return makeBp(105, false, "::");
    if (opUpper == "->" || opUpper == "->>" || opUpper == "#>" || opUpper == "#>>") {
      return makeBp(80, false, opUpper);
    }
    if (opUpper == "@>" || opUpper == "<@" || opUpper == "~" || opUpper == "~*" ||
        opUpper == "!~" || opUpper == "!~*") {
      return makeBp(50, false, opUpper);
    }
  }
  if (lexerTraits.isSparkSql && (opUpper == "->" || opUpper == "->>")) {
    return makeBp(80, false, opUpper);
  }
  if (lexerTraits.isGoogleSql && (opUpper == "|" || opUpper == "&" || opUpper == "^")) {
    return makeBp(80, false, opUpper);
  }
  if (opUpper == "/") return makeBp(90, false, "/");
  if (opUpper == "%" && (parserTraits.hasSnowflakeParserRules || spec.isFamily(DialectFamily::MySql) ||
                         spec.isFamily(DialectFamily::Postgres) || spec.isFamily(DialectFamily::SqlServer) ||
                         spec.isFamily(DialectFamily::Sqlite))) {
    return makeBp(90, false, "%");
  }

  // Core SQL table lookup.
  for (const auto &rule : kCoreInfixRules) {
    if (rule.op == opUpper) {
      return makeBp(rule.lbp, rule.rightAssoc, rule.canonical);
    }
  }
  return {};
}

int lookupPrefixBindingPower(DialectProfile /*profile*/,
                             std::string_view opUpper) noexcept {
  if (opUpper == "NOT") return 30;
  if (opUpper == "UNARY" || opUpper == "+" || opUpper == "-" || opUpper == "~" ||
      opUpper == "!" || opUpper == "PRIOR" || opUpper == "CONNECT_BY_ROOT") {
    return 110;
  }
  return -1;
}

} // namespace quesail::sql::compiler
