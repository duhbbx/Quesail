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

std::optional<Statement> OpenGaussParser::dialectStatement() {
  auto consumeRest = [&]() { return consumeOpaqueDialectCommand(); };
  if (at("GRANT") || at("REVOKE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("CLIENT_MASTER_KEY", i) || at("COLUMN_ENCRYPTION_KEY", i)) return consumeRest();
  }
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("PROCEDURE", off) || at("FUNCTION", off) || at("PACKAGE", off)) && !alter) {
      if (!create) return consumeRest();
      return consumeOpaqueDialectCommand(true, at("PACKAGE", off));
    }
    if (create || alter) {
      for (std::size_t i = off; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i) {
        if (at("DEFINER", i) || (at("SQL", i) && at("SECURITY", i + 1))) {
          for (std::size_t j = i; cursor_ + j < tokens_.size() && !at(";", j) && !at("AS", j); ++j)
            if (at("VIEW", j)) return consumeRest();
          break;
        }
      }
    }
    if (alter && at("INDEX", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("SET", i) && at("(", i + 1)) return consumeRest();
    }
    if (alter && at("VIEW", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("AS", i)) return consumeRest();
    }
  }
  return PostgreSQLParser::dialectStatement();
}

bool OpenGaussParser::alterDialectDdl(Statement &s, DdlSyntax &d) {
  if (d.object != ObjectKind::Table) return false;
  const bool partAction =
      at("COMMENT") ||
      (at("MERGE") && at("PARTITIONS", 1)) ||
      ((at("SPLIT") || at("ADD") || at("DROP") || at("EXCHANGE") || at("TRUNCATE")) &&
       at("PARTITION", 1));
  if (!partAction) return false;
  consumeOpaqueDialectCommandInto(s);
  return true;
}
} // namespace quesail::sql::compiler
