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
  auto consumeRest = [&]() {
    Statement stmt;
    stmt.kind = StatementKind::Inspect;
    stmt.inspection.emplace().kind = InspectionKind::Tables;
    int depth = 0;
    while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
      if (at("(")) ++depth;
      else if (at(")") && depth > 0) --depth;
      take();
    }
    return stmt;
  };
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("PROCEDURE", off) || at("FUNCTION", off) || at("PACKAGE", off)) && !alter) {
      if (!create) return consumeRest();
      const bool isPackage = at("PACKAGE", off);
      bool hasBegin = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size(); ++i) {
        if (at("BEGIN", i)) { hasBegin = true; break; }
        if (at("CREATE", i) || at("DROP", i)) break;
      }
      Statement stmt;
      stmt.kind = StatementKind::Inspect;
      stmt.inspection.emplace().kind = InspectionKind::Tables;
      int parenDepth = 0;
      int blockDepth = 0;
      bool sawEnd = false;
      while (current().kind != TokenKind::End) {
        if (at("(")) ++parenDepth;
        else if (at(")") && parenDepth > 0) --parenDepth;
        else if (parenDepth == 0) {
          if (at("BEGIN")) ++blockDepth;
          else if (at("END") && !at("IF", 1) && !at("LOOP", 1) && !at("WHILE", 1) &&
                   !at("CASE", 1) && !at("FOR", 1)) {
            if (blockDepth > 0) --blockDepth;
            if (blockDepth == 0) sawEnd = true;
          } else if (at(";") && blockDepth == 0 && ((!hasBegin && !isPackage) || sawEnd)) {
            break;
          }
        }
        take();
      }
      return stmt;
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
