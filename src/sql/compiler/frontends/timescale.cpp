#include "frontends.hpp"
#include "../dialect_ast_parser.hpp"

namespace quesail::sql::compiler {
std::optional<Statement> TimescaleDbParser::dialectStatement() {
  if (at("ANALYZE") || at("ANALYSE")) return DialectAstParser::parseMaintenance(*this);
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
      if ((at("SET", i) && at("ACCESS", i + 1) && at("METHOD", i + 2)) ||
          ((at("SET", i) || at("RESET", i)) && at("(", i + 1)) ||
          ((at("ATTACH", i) || at("DETACH", i)) && at("PARTITION", i + 1)))
        return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("CREATE") || at("DROP") || at("ALTER")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("CREATE") && (at("FUNCTION", off) || at("PROCEDURE", off))) ||
        at("OPERATOR", off) || at("TABLESPACE", off) || at("EXTENSION", off) ||
        at("ROLE", off) || at("USER", off) || at("POLICY", off) || at("TRIGGER", off) ||
        (at("EVENT", off) && at("TRIGGER", off + 1)) || at("AGGREGATE", off) ||
        at("DOMAIN", off) || at("TYPE", off) || at("CAST", off) || at("RULE", off) ||
        (at("ACCESS", off) && at("METHOD", off + 1)) || at("SERVER", off) ||
        (at("FOREIGN", off) && at("DATA", off + 1) && at("WRAPPER", off + 2)) ||
        (at("USER", off) && at("MAPPING", off + 1)) ||
        at("PUBLICATION", off) || at("SUBSCRIPTION", off))
      return DialectAstParser::parseAdminDdl(*this);
  }
  return PostgreSQLParser::dialectStatement();
}

void TimescaleDbParser::materializedViewOptions(DdlSyntax &ddl) {
  if (!at("WITH") || !at("(", 1)) return;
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
      return canonicalIdentifier(context_.dialect, std::string(context_.ast.identifier(part.identifier)), part.quoted);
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
