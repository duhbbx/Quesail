#include "frontends_mysql.hpp"

namespace quesail::sql::compiler {

std::optional<ModelStatement> HighGoMySqlParser::dialectStatement() {
  if (!at("USE")) return {};
  CstSpanGuard cstGuard(*this, cst::SyntaxKind::UseSchemaStatement, current().range.begin);
  return parseSimpleUseSchemaStatement("HighGo USE requires one schema name");
}

void HighGoMySqlParser::validateDialectStatement(const ModelStatement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl ||
      (statement.ddl->object != ObjectKind::Table && statement.ddl->object != ObjectKind::Index)) return;
  if (const auto &version = context_.options.nativeProductVersion; version && !version->couldMeet(9, 0, 5)) {
    context_.report(DiagnosticCode::UnsupportedVersion, statement.origin,
                    "HighGo MySQL-compatible CREATE TABLE and CREATE INDEX require V9.0.5 or later");
    throw ParseFailure{};
  }
}
} // namespace quesail::sql::compiler
