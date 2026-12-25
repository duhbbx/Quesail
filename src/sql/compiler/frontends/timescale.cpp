#include "frontends.hpp"
#include "../dialect_ast_parser.hpp"

namespace quesail::sql::compiler {
std::optional<Statement> TimescaleDbParser::dialectStatement() {
  CstSpanGuard dialectGuard(*this, cst::SyntaxKind::DialectStatement, current().range.begin);
  if (at("ANALYZE") || at("ANALYSE")) return DialectAstParser::parseMaintenance(*this);
  if (at("ALTER") && at("INDEX", 1)) return DialectAstParser::parseAdminDdl(*this);
  if (at("SELECT") || at("WITH")) {
    int pd = 0;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pd;
      else if (at(")", i) && pd > 0) --pd;
      else if (pd == 0 && at("INTO", i)) return DialectAstParser::parseSession(*this);
      else if (pd == 0 && at("FROM", i)) break;
    }
  }
  if (at("COPY")) {
    bool hasWithParen = false;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("WITH", i) && at("(", i + 1)) { hasWithParen = true; break; }
      if (at("DELIMITER", i) || at("CSV", i) || at("HEADER", i) || at("ESCAPE", i) ||
          at("QUOTE", i) || at("BINARY", i) || at("ENCODING", i) || at("PROGRAM", i))
        return DialectAstParser::parseDataTransfer(*this);
    }
    (void)hasWithParen;
  }
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
      if ((at("SET", i) && at("ACCESS", i + 1) && at("METHOD", i + 2)) ||
          ((at("SET", i) || at("RESET", i)) && at("(", i + 1)) ||
          ((at("ATTACH", i) || at("DETACH", i)) && at("PARTITION", i + 1)) ||
          (at("OWNER", i) && at("TO", i + 1)) ||
          (at("SET", i) && (at("STORAGE", i + 1) || at("COMPRESSION", i + 1) || at("STATISTICS", i + 1) ||
                            at("UNLOGGED", i + 1) || at("LOGGED", i + 1) || at("SCHEMA", i + 1) ||
                            (at("WITHOUT", i + 1) && at("CLUSTER", i + 2)))) ||
          (at("VALIDATE", i) && at("CONSTRAINT", i + 1)) ||
          (at("NOT", i) && at("VALID", i + 1)) ||
          (at("EXCLUDE", i) && at("USING", i + 1)) ||
          (at("CLUSTER", i) && at("ON", i + 1)) ||
          at("INHERIT", i) || at("OF", i) ||
          ((at("ENABLE", i) || at("DISABLE", i)) &&
           (at("TRIGGER", i + 1) || at("RULE", i + 1) ||
            (at("ROW", i + 1) && at("LEVEL", i + 2) && at("SECURITY", i + 3)))))
        return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("CREATE") || at("DROP") || at("ALTER")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("CREATE") && (at("FUNCTION", off) || at("PROCEDURE", off))) ||
        at("OPERATOR", off) || at("TABLESPACE", off) || at("EXTENSION", off) ||
        at("ROLE", off) || at("USER", off) || at("GROUP", off) || at("POLICY", off) ||
        at("TRIGGER", off) || (at("EVENT", off) && at("TRIGGER", off + 1)) ||
        at("AGGREGATE", off) || at("DOMAIN", off) || at("TYPE", off) || at("CAST", off) ||
        at("RULE", off) || (at("ACCESS", off) && at("METHOD", off + 1)) || at("SERVER", off) ||
        (at("FOREIGN", off) && ((at("DATA", off + 1) && at("WRAPPER", off + 2)) || at("TABLE", off + 1))) ||
        (at("USER", off) && at("MAPPING", off + 1)) ||
        at("PUBLICATION", off) || at("SUBSCRIPTION", off) ||
        at("COLLATION", off) || at("CONVERSION", off) ||
        (at("TEXT", off) && at("SEARCH", off + 1)) ||
        at("LANGUAGE", off) || at("STATISTICS", off) || at("TRANSFORM", off))
      return DialectAstParser::parseAdminDdl(*this);
    if (at("CREATE")) {
      for (std::size_t i = off; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
        if ((at("INHERITS", i) && at("(", i + 1)) || (at("(", i) && at("LIKE", i + 1)) ||
            (at("TABLE", off) && at("OF", i)) ||
            (at("USING", i) && at("INDEX", i + 1) && at("TABLESPACE", i + 2)))
          return DialectAstParser::parseAdminDdl(*this);
    }
  }
  return PostgreSQLParser::dialectStatement();
}

void TimescaleDbParser::materializedViewOptions(DdlSyntax &ddl) {
  if (!at("WITH") || !at("(", 1)) return;
  CstSpanGuard optGuard(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  auto options = std::make_shared<TimescaleContinuousAggregate>();
  options->origin.begin = take().range.begin;
  expect("(");
  bool continuous = false;
  const auto booleanOption = [&] {
    if (!eat("=")) return true;
    const auto &token = current();
    if (token.kind != TokenKind::Word && token.kind != TokenKind::String &&
        token.kind != TokenKind::Number)
      fail("TimescaleDB continuous aggregate option requires a boolean");
    const auto value = asciiUpper(token.value);
    const auto prefixOf = [&](std::string_view spelling) {
      return !value.empty() && spelling.substr(0, value.size()) == value;
    };
    const bool on = value == "1" || prefixOf("TRUE") || prefixOf("YES") || prefixOf("ON");
    const bool off = value == "0" || prefixOf("FALSE") || prefixOf("NO") || prefixOf("OFF");
    if (on == off) fail("TimescaleDB continuous aggregate option requires a boolean");
    take();
    return on;
  };
  do {
    const auto name = qualifiedName();
    const auto spelling = [&](const auto &part) {
      return canonicalIdentifier(context_.dialect, std::string(astIdent(part.identifier)), part.quoted);
    };
    if (name.size() != 2 || spelling(name.front()) != "timescaledb")
      fail("expected a timescaledb-qualified continuous aggregate option", DiagnosticCode::UnsupportedSyntax);
    const auto option = spelling(name.back());
    if (option == "continuous") {
      if (continuous || !booleanOption())
        fail("timescaledb.continuous must be enabled exactly once", DiagnosticCode::InvalidQueryShape);
      continuous = true;
    } else if (option == "materialized_only" || option == "create_group_indexes") {
      auto &slot = option == "materialized_only" ? options->materializedOnly : options->createGroupIndexes;
      if (slot) fail("duplicate TimescaleDB continuous aggregate option", DiagnosticCode::InvalidQueryShape);
      slot = booleanOption();
    } else {
      fail("unmodeled TimescaleDB continuous aggregate option: " + option, DiagnosticCode::UnsupportedSyntax);
    }
  } while (eat(","));
  expect(")");
  if (!continuous)
    fail("TimescaleDB options require timescaledb.continuous", DiagnosticCode::InvalidQueryShape);
  options->origin.end = previous().range.end;
  ddl.timescaleContinuousAggregate = std::move(options);
}
} // namespace quesail::sql::compiler
