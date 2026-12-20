// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "frontends_postgres.hpp"

namespace quesail::sql::compiler {

std::optional<Statement> PostgreSQLParser::extendedDdlStatement() {
  if (context_.options.extension != SqlExtension::None &&
      context_.options.extension != SqlExtension::OpenGauss)
    return std::nullopt;
  if (context_.options.extension == SqlExtension::OpenGauss && at("SET") && at("ROLE", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("PASSWORD", i)) {
        Statement stmt;
        stmt.kind = StatementKind::Inspect;
        stmt.inspection.emplace().kind = InspectionKind::Databases;
        while (current().kind != TokenKind::End && !at(";")) take();
        return stmt;
      }
    }
  }
  const bool create = at("CREATE"), alter = at("ALTER");
  if (!create && !alter && !at("DROP")) return std::nullopt;
  std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
  auto wordAt = [&](std::size_t i) -> std::string {
    return (cursor_ + i < tokens_.size()) ? asciiUpper(tokens_[cursor_ + i].value) : std::string{};
  };
  auto w1 = wordAt(off);
  if (create && (w1 == "TRUSTED" || w1 == "PROCEDURAL" || w1 == "PUBLIC")) {
    ++off;
    w1 = wordAt(off);
    if (w1 == "PROCEDURAL") {
      ++off;
      w1 = wordAt(off);
    }
  }
  const auto w2 = wordAt(off + 1), w3 = wordAt(off + 2);
  const bool singleObj =
      w1 == "TABLESPACE" || w1 == "AGGREGATE" || w1 == "OPERATOR" || w1 == "COLLATION" ||
      w1 == "CONVERSION" || w1 == "DOMAIN" || w1 == "CAST" || w1 == "TRANSFORM" ||
      w1 == "LANGUAGE" || w1 == "RULE" || w1 == "SYNONYM" || w1 == "DIRECTORY" ||
      w1 == "NODE" || (context_.options.extension == SqlExtension::OpenGauss && (w1 == "EVENT" || w1 == "USER"));
  const bool doubleObj =
      (alter && w1 == "DEFAULT" && w2 == "PRIVILEGES") ||
      (w1 == "LARGE" && w2 == "OBJECT") ||
      (w1 == "ACCESS" && w2 == "METHOD") || (w1 == "DATA" && w2 == "SOURCE") ||
      (w1 == "NODE" && w2 == "GROUP") || (w1 == "RESOURCE" && w2 == "POOL") ||
      (w1 == "WORKLOAD" && w2 == "GROUP") || (w1 == "APP" && w2 == "WORKLOAD") ||
      (w1 == "AUDIT" && w2 == "POLICY") || (w1 == "MASKING" && w2 == "POLICY");
  const bool tripleObj =
      (w1 == "TEXT" && w2 == "SEARCH" &&
       (w3 == "CONFIGURATION" || w3 == "DICTIONARY" || w3 == "PARSER" || w3 == "TEMPLATE")) ||
      (w1 == "CLIENT" && w2 == "MASTER" && w3 == "KEY") ||
      (w1 == "COLUMN" && w2 == "ENCRYPTION" && w3 == "KEY");
  if (!singleObj && !doubleObj && !tripleObj) return std::nullopt;
  Statement stmt;
  stmt.kind = StatementKind::Inspect;
  auto &inspection = stmt.inspection.emplace();
  inspection.kind = InspectionKind::Tables;
  int depth = 0;
  while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
    if (at("(")) ++depth;
    else if (at(")") && depth > 0) --depth;
    take();
  }
  return stmt;
}

ExprId PostgreSQLParser::specializedValue() {
  if ((context_.options.extension == SqlExtension::None ||
       context_.options.extension == SqlExtension::OpenGauss) &&
      current().kind == TokenKind::Symbol && current().value == "?") {
    const auto tok = take();
    return node({ExprKind::Parameter, tok.range, "?", {}, {}});
  }
  return Parser::specializedValue();
}

} // namespace quesail::sql::compiler
