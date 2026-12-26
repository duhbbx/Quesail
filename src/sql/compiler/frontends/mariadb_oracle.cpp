#include "frontends.hpp"

namespace quesail::sql::compiler {

std::optional<Statement> MariaDbOracleParser::dialectStatement() {
  if (at("DROP")) {
    if (at("PACKAGE", 1)) return compatiblePackageStatement();
    if (at("PROCEDURE", 1) || at("FUNCTION", 1)) return std::nullopt;
    return MariaDBParser::dialectStatement();
  }
  if (at("CREATE")) {
    std::size_t next = at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
    if (at("DEFINER", next)) {
      next += 2;
      if (at("CURRENT_USER", next) && at("(", next + 1) && at(")", next + 2)) next += 3;
      else if (at("CURRENT_USER", next) || at("CURRENT_ROLE", next)) ++next;
      else {
        ++next;
        if (at("@", next)) next += 2;
      }
    }
    if (at("PACKAGE", next) && !at("BODY", next + 1)) {
      CstSpanGuard pkgGuard(*this, cst::SyntaxKind::PackageSpec, current().range.begin);
      return compatiblePackageStatement();
    }
    if (at("PROCEDURE", next) || at("FUNCTION", next) ||
        (at("AGGREGATE", next) && at("FUNCTION", next + 1)))
      return std::nullopt;
  }
  return MariaDBParser::dialectStatement();
}

std::pair<std::string, int> MariaDbOracleParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 80}; // MariaDB Oracle mode shares the additive precedence.
  return MariaDBParser::binaryOperator();
}

ExprId MariaDbOracleParser::specializedValue() {
  if (at("SYSDATE") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    if (cstRecorder_ && token.range.end > token.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::LiteralExpression, token.range);
    return node({ExprKind::Call, token.range, "KEYWORD",
                 {{astIntern("SYSDATE"), false, token.range}}, {}});
  }
  return MariaDBParser::specializedValue();
}

void MariaDbOracleParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(astIdent(type.name.front().identifier)) != "NUMBER") return;
  for (const auto &argument : type.arguments)
    if (argument.kind != TokenKind::Number || argument.value.find_first_not_of("0123456789") != std::string::npos) {
      context_.report(DiagnosticCode::ExpectedToken, type.origin,
                      "MariaDB NUMBER precision and scale require unsigned integers");
      throw ParseFailure{};
    }
}

void MariaDbOracleParser::afterSelectFrom(SelectStatement &statement) {
  for (const auto &table : statement.tables) {
    if (table.name.size() != 1 || table.name.front().quoted ||
        asciiUpper(astIdent(table.name.front().identifier)) != "DUAL") continue;
    const auto origin = table.name.front().range;
    if (statement.tables.size() != 1 || table.range.end != origin.end) {
      context_.report(DiagnosticCode::ExpectedToken, origin,
                      "DUAL must be the sole FROM item and does not take an alias in MariaDB Oracle mode");
      throw ParseFailure{};
    }
    statement.mariaDbDual = origin;
    statement.tables.clear();
    statement.relations.clear();
    statement.from = 0;
    return;
  }
}

} // namespace quesail::sql::compiler
