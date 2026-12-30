#include "frontends_mysql.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {
bool YugabyteParser::dialectExplainAhead() const {
  return at("EXPLAIN") && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::YugabyteExplain);
}
ModelStatement YugabyteParser::dialectExplain() {
  CstSpanGuard stmtGuard(*this, cst::SyntaxKind::ExplainStatement, current().range.begin);
  return postgresExplain();
}
std::optional<ModelStatement> YugabyteParser::dialectStatement() {
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("ANALYZE") || at("ANALYSE") ||
      (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2)))
    return DialectAstParser::parseMaintenance(*this);
  if (at("PREPARE") || at("EXECUTE"))
    return DialectAstParser::parseSession(*this);
  if (at("ALTER") &&
      ((at("TABLE", 1) && at("ALL", 2) && at("IN", 3) && at("TABLESPACE", 4)) ||
       (at("INDEX", 1) && at("ALL", 2) && at("IN", 3) && at("TABLESPACE", 4)) ||
       (at("MATERIALIZED", 1) && at("VIEW", 2) && at("ALL", 3) && at("IN", 4) && at("TABLESPACE", 5))))
    return DialectAstParser::parseAdminDdl(*this);
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (create && (at("PROCEDURE", off) || at("FUNCTION", off))) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("BEGIN", i) || at("LANGUAGE", i) || at("AS", i))
          return DialectAstParser::parseRoutineBlock(*this, false);
      return DialectAstParser::parseAdminDdl(*this);
    }
    if (at("TABLESPACE", off) || at("TABLEGROUP", off) || at("PROFILE", off) ||
        at("PROCEDURE", off) || at("FUNCTION", off) || at("TRIGGER", off) ||
        at("ROLE", off) || at("USER", off) || at("GROUP", off) || at("EXTENSION", off) ||
        at("POLICY", off) || at("PUBLICATION", off) || at("SUBSCRIPTION", off) ||
        at("SERVER", off) || at("OPERATOR", off) || at("AGGREGATE", off) ||
        at("COLLATION", off) || at("CONVERSION", off) || at("LANGUAGE", off) ||
        at("STATISTICS", off) || at("CAST", off) || at("TRANSFORM", off) ||
        at("RULE", off) || at("DOMAIN", off) ||
        (at("EVENT", off) && at("TRIGGER", off + 1)) ||
        (at("USER", off) && at("MAPPING", off + 1)) ||
        (at("FOREIGN", off) && (at("DATA", off + 1) || at("TABLE", off + 1))) ||
        (at("TEXT", off) && at("SEARCH", off + 1)) ||
        (at("ACCESS", off) && at("METHOD", off + 1)))
      return DialectAstParser::parseAdminDdl(*this);
    if (alter && at("TABLE", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if ((at("SET", i) && at("TABLESPACE", i + 1)) || at("INHERIT", i) ||
            (at("USING", i) && at("INDEX", i + 1) && at("TABLESPACE", i + 2)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (create && at("INDEX", off) && at("NONCONCURRENTLY", off + 1))
      return DialectAstParser::parseAdminDdl(*this);
    if (create && at("TYPE", off)) {
      bool hasAs = false, hasRange = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("AS", i)) { hasAs = true; if (at("RANGE", i + 1)) hasRange = true; break; }
      }
      if (!hasAs || hasRange) return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && at("MATERIALIZED", off) && at("VIEW", off + 1)) {
      for (std::size_t i = off + 2; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
        if (at("TABLESPACE", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && (at("DATABASE", off) || at("SCHEMA", off))) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("COLOCATION", i) || at("LOCALE", i) || at("LC_COLLATE", i) || at("LC_CTYPE", i) || at("TEMPLATE", i))
          return DialectAstParser::parseAdminDdl(*this);
    }
    if (create) {
      std::size_t tOff = off;
      while (at("TEMP", tOff) || at("TEMPORARY", tOff) || at("UNLOGGED", tOff)) ++tOff;
      if (at("TABLE", tOff)) {
        bool hasWith = false, hasTablespace = false, hasPartBy = false, hasColocation = false, hasLike = false, hasSplitOrTablets = false;
        for (std::size_t i = tOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
          if (at("PARTITION", i) && at("OF", i + 1))
            return DialectAstParser::parseAdminDdl(*this);
          if (at("PARTITION", i) && at("BY", i + 1)) hasPartBy = true;
          if (at("WITH", i) && at("(", i + 1)) hasWith = true;
          if (at("COLOCATION", i)) hasColocation = true;
          if (at("TABLESPACE", i)) hasTablespace = true;
          if ((at("(", i) || at(",", i)) && at("LIKE", i + 1)) hasLike = true;
          if (at("SPLIT", i) || at("TABLETS", i)) hasSplitOrTablets = true;
        }
        if (((hasWith && hasTablespace) || hasPartBy || (hasWith && hasColocation) || hasLike) && !hasSplitOrTablets)
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  if ((at("SET") || at("RESET") || at("SHOW")) && !sessionStatementAhead())
    return DialectAstParser::parseSession(*this);
  return PostgreSQLParser::dialectStatement();
}
} // namespace quesail::sql::compiler
