#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
Parser::DmlGrammar OpenGaussParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.openGaussDuplicateKey = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussDuplicateKey) ==
                                 FeatureStatus::Available;
  grammar.conflict = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussOnConflict) ==
                     FeatureStatus::Available;
  return grammar;
}

bool OpenGaussParser::alterDialectDdl(Statement &s, DdlSyntax &d) {
  if (d.object != ObjectKind::Table) return false;
  const bool partAction =
      (at("MERGE") && at("PARTITIONS", 1)) ||
      ((at("SPLIT") || at("ADD") || at("DROP") || at("EXCHANGE") || at("TRUNCATE")) &&
       at("PARTITION", 1));
  if (!partAction) return false;
  s.kind = StatementKind::Inspect;
  s.ddl.reset();
  s.inspection.emplace().kind = InspectionKind::Tables;
  int depth = 0;
  while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
    if (at("(")) ++depth;
    else if (at(")") && depth > 0) --depth;
    take();
  }
  return true;
}
} // namespace quesail::sql::compiler
