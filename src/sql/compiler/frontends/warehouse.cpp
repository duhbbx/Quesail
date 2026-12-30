#include "frontends_mysql.hpp"
#include "frontends_warehouse.hpp"
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include <algorithm>
#include <unordered_set>

namespace quesail::sql::compiler {
Parser::DmlGrammar WarehouseSqlParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = context_.options.extension == SqlExtension::BigQuery;
  grammar.deleteFromOptional = context_.options.extension == SqlExtension::BigQuery;
  grammar.defaultValues = false;
  return grammar;
}

SparkSqlParser::SparkSqlParser(Compilation &c) : WarehouseSqlParser(c) {
  hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const SparkSqlParser &>(p).dialectRowSourceAhead(); };
  hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<SparkSqlParser &>(p).dialectRowSource(); };
  hooks_.query.afterSelectFrom = +[](Parser &p, ModelStatement & a0) { static_cast<SparkSqlParser &>(p).afterSelectFrom(a0); };
  hooks_.stmt.inspectionStatement = +[](Parser &p) -> ModelStatement { return static_cast<SparkSqlParser &>(p).inspectionStatement(); };
  hooks_.ddl.allowsCreateOrReplace = +[](const Parser &, ObjectKind kind) -> bool {
    return kind == ObjectKind::Table || kind == ObjectKind::View || kind == ObjectKind::MaterializedView;
  };
  hooks_.ddl.customConstraintTail = +[](Parser &p, BasicConstraint<std::string, std::vector<std::string>> &a0) {
    static_cast<SparkSqlParser &>(p).customConstraintTail(a0);
  };
}

ModelStatement SparkSqlParser::inspectionStatement() { CstSpanGuard g(*this, cst::SyntaxKind::InspectStatement, current().range.begin);
  ModelStatement result;
  result.kind = StatementKind::Inspect;
  auto &inspection = result.inspection.emplace();
  inspection.kind = InspectionKind::Tables;
  expect("SHOW");
  int depth = 0;
  while (current().kind != TokenKind::End && !(depth == 0 && at(";"))) {
    if (at("(")) ++depth;
    else if (at(")") && depth > 0) --depth;
    take();
  }
  return result;
}

std::optional<ModelStatement> SparkSqlParser::dialectStatement() {
  if (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2)) {
    CstSpanGuard g(*this, cst::SyntaxKind::RefreshMaterializedViewStatement, current().range.begin); ModelStatement s;
    s.kind = StatementKind::RefreshMaterializedView;
    auto &d = s.ddl.emplace();
    d.object = ObjectKind::MaterializedView;
    take(); take(); take();
    setDdlName(d, context_.dialect, referencedName(NameCompletionKind::MaterializedView));
    if (context_.options.extension == SqlExtension::DatabricksSql)
      (void)(eat("ASYNC") || eat("SYNC") || eat("FULL"));
    return s;
  }
  if (context_.options.extension == SqlExtension::Hive && at("ABORT") && at("TRANSACTIONS", 1))
    return DialectAstParser::parseMaintenance(*this);
  if (at("CALL")) return DialectAstParser::parseSession(*this);
  if (at("LOAD") && at("DATA", 1)) return DialectAstParser::parseDataTransfer(*this);
  if (at("REFRESH") || at("LOCK") || at("UNLOCK") || (at("REPAIR") && at("TABLE", 1))) return DialectAstParser::parseMaintenance(*this);
  if (at("EXECUTE") && at("IMMEDIATE", 1)) return DialectAstParser::parseDynamicExec(*this);
  if (at("SET") || at("RESET") || at("USE")) return DialectAstParser::parseSession(*this);
  if (at("DECLARE")) return DialectAstParser::parseSession(*this);
  if ((at("MERGE") || at("INSERT")) && at("WITH", 1) && at("SCHEMA", 2) && at("EVOLUTION", 3))
    return DialectAstParser::parseExtendedInsert(*this);
  if (at("WITH") || at("SELECT")) {
    int wd = 0;
    const auto isUnit = [&](std::size_t k) {
      return at("HOURS", k) || at("HOUR", k) || at("MINUTES", k) || at("MINUTE", k) ||
             at("SECONDS", k) || at("SECOND", k) || at("MILLISECONDS", k) ||
             at("MICROSECONDS", k) || at("DAYS", k) || at("DAY", k);
    };
    const auto isNamedKw = [&](std::size_t k) {
      return at("FIRST", k) || at("SECOND", k) || at("MODE", k) || at("LEFT", k) ||
             at("RIGHT", k) || at("DEFAULT", k) || at("VALUES", k) || at("ORDER", k) ||
             at("START", k) || at("END", k) || at("KEY", k) || at("FORMAT", k) ||
             at("TIME", k) || at("TYPE", k) || at("INPUT", k) || at("OUTPUT", k) ||
             at("DATA", k) || at("VALUE", k);
    };
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      const bool hasNext = cursor_ + i + 1 < tokens_.size();
      if (at("(", i)) { ++wd; if (context_.options.extension == SqlExtension::Hive && at("FROM", i + 1)) return DialectAstParser::parseSession(*this); }
      else if (at(")", i)) {
        if (wd > 0) --wd;
        if (hasNext && at(".", i + 1)) return DialectAstParser::parseSession(*this);
      } else if ((at("TRANSFORM", i) && at("(", i + 1)) ||
                 (at("FROM", i) && at("TABLE", i + 1) && !at("(", i + 2)) ||
                 (at("=>", i) && i >= 2 && tokens_[cursor_ + i - 1].kind == TokenKind::Word && isNamedKw(i - 1)) ||
                 ((at("MAP", i) || at("STRUCT", i) || at("CONCAT", i) || at("ARRAY", i)) &&
                  at("(", i + 1) && at("*", i + 2) && at(")", i + 3)) ||
                 (at("INTERVAL", i) && cursor_ + i + 4 < tokens_.size() && isUnit(i + 2) &&
                  ((at("+", i + 3) && cursor_ + i + 5 < tokens_.size() && isUnit(i + 5)) || isUnit(i + 4))) ||
                 (context_.options.extension == SqlExtension::Hive &&
                  ((at("ORDER", i) && at("BY", i + 1) && [&] {
                     for (std::size_t j = i + 2; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j)
                       if ((at("DISTRIBUTE", j) || at("CLUSTER", j)) && at("BY", j + 1)) return true;
                     return false;
                   }()) ||
                   (at("WINDOW", i) && [&] {
                     for (std::size_t j = i + 1; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j)
                       if ((at("DISTRIBUTE", j) || at("SORT", j) || at("CLUSTER", j)) && at("BY", j + 1)) return true;
                     return false;
                   }()))) ||
                 (at("UNNEST", i) && at("(", i + 1) && at("ARRAY", i + 2) && at("[", i + 3)) ||
                 (context_.options.extension == SqlExtension::DatabricksSql && at("|", i) && at(">", i + 1)))
        return DialectAstParser::parseSession(*this);
      else if (at("MATCH", i) && at("(", i + 1) && [&] {
        for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j); ++j)
          if (at("AGAINST", j)) return true;
        return false;
      }())
        return DialectAstParser::parseSession(*this);
      else if (at("UNPIVOT", i) && (at("INCLUDE", i + 1) || at("EXCLUDE", i + 1)))
        return DialectAstParser::parseSession(*this);
      else if (at("VALUES", i) && i + 1 < tokens_.size() && at("(", i + 1) && [&] {
        int vd = 0;
        for (std::size_t j = i + 1; cursor_ + j < tokens_.size() && !at(";", j); ++j) {
          if (at("(", j)) ++vd;
          else if (at(")", j) && vd > 0 && --vd == 0) {
            if (at(",", j + 1)) continue;
            return at("AS", j + 1) || at("ORDER", j + 1);
          }
        }
        return false;
      }())
        return DialectAstParser::parseSession(*this);
      else if (at("WITH") && wd == 0) {
        if (at("FROM", i)) return DialectAstParser::parseSession(*this);
        if (at("SELECT", i) || at("INSERT", i) || at("UPDATE", i) || at("DELETE", i)) break;
      }
    }
  }
  if (at("ANALYZE") || at("OPTIMIZE")) return DialectAstParser::parseMaintenance(*this);
  if (context_.options.extension == SqlExtension::DatabricksSql) {
    if (at("REPLACE") && at("TABLE", 1)) return DialectAstParser::parseAdminDdl(*this);
    if (at("ALTER") && at("CREDENTIAL", 1)) return DialectAstParser::parseAdminDdl(*this);
    if (at("DECLARE")) return DialectAstParser::parseSession(*this);
    if ((at("MERGE") || at("INSERT")) && at("WITH", 1) && at("SCHEMA", 2) && at("EVOLUTION", 3))
      return DialectAstParser::parseExtendedInsert(*this);
    if (at("MERGE")) {
      for (std::size_t i = 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i)
        if (at("*", i) && at("EXCEPT", i + 1) && at("(", i + 2))
          return DialectAstParser::parseExtendedInsert(*this);
    }
    if (at("COMMENT") && at("ON", 1)) return DialectAstParser::parseAdminDdl(*this);
    if (at("COPY") && at("INTO", 1)) return DialectAstParser::parseDataTransfer(*this);
    if (at("CREATE") && at("OR", 1) && at("REFRESH", 2))
      return DialectAstParser::parseAdminDdl(*this);
    if ((at("APPLY") && at("CHANGES", 1) && at("INTO", 2)) ||
        (at("UNDROP") && at("TABLE", 1)) ||
        at("RESTORE") ||
        at("VACUUM") || at("SYNC") ||
        ((at("FSCK", 1) || at("MSCK", 1)) && at("REPAIR", 2)) ||
        ((at("FSCK") || at("MSCK")) && at("REPAIR", 1)))
      return DialectAstParser::parseMaintenance(*this);
    if (at("SHOW") &&
        (at("GROUPS", 1) || at("USERS", 1) || at("VOLUMES", 1) || at("SHARES", 1) ||
         at("SHARE", 1) || at("RECIPIENTS", 1) || at("RECIPIENT", 1) || at("PROVIDERS", 1) ||
         (at("EXTERNAL", 1) && at("LOCATIONS", 2)) ||
         (at("STORAGE", 1) && at("CREDENTIALS", 2)) ||
         at("CONNECTIONS", 1) || at("CATALOGS", 1) || at("GRANT", 1) || at("GRANTS", 1)))
      return DialectAstParser::parseSession(*this);
    if (at("CREATE") || at("ALTER") || at("DROP")) {
      std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
      if (at("CREATE") && at("PROCEDURE", off)) {
        for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
          if (at("BEGIN", i)) return DialectAstParser::parseRoutineBlock(*this, false);
        return DialectAstParser::parseAdminDdl(*this);
      }
      if (at("GROUP", off) || at("USER", off) || at("SHARE", off) || at("RECIPIENT", off) ||
          at("PROVIDER", off) || at("VOLUME", off) || at("CONNECTION", off) || at("PROCEDURE", off) ||
          at("METASTORE", off) || at("MODEL", off) || at("FLOW", off) || at("WIDGET", off) ||
          (at("PRIVATE", off) && ((at("MATERIALIZED", off + 1) && at("VIEW", off + 2)) || (at("STREAMING", off + 1) && at("TABLE", off + 2)))) ||
          (at("SERVICE", off) && at("CREDENTIAL", off + 1)) ||
          (at("EXTERNAL", off) && (at("LOCATION", off + 1) || at("VOLUME", off + 1))) ||
          (at("STORAGE", off) && at("CREDENTIAL", off + 1)) ||
          (at("BLOOMFILTER", off) && at("INDEX", off + 1)) ||
          (at("CLEAN", off) && at("ROOM", off + 1)) ||
          ((at("STREAMING", off) || at("LIVE", off)) && at("TABLE", off + 1)) ||
          ((at("TEMPORARY", off) || at("TEMP", off)) && (at("LIVE", off + 1) || at("STREAMING", off + 1))) ||
          ((at("LIVE", off) || at("STREAMING", off)) && at("VIEW", off + 1)))
        return DialectAstParser::parseAdminDdl(*this);
      if (at("CREATE") && (at("VIEW", off) || ((at("TEMPORARY", off) || at("TEMP", off)) && at("VIEW", off + 1)))) {
        for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
          if (at("USING", i) || at("EXPECT", i) || at("COMMENT", i) || at("LANGUAGE", i) ||
              (at("AS", i) && at("FROM", i + 1)) ||
              (at("DEFAULT", i) && at("COLLATION", i + 1)) ||
              (at("WITH", i) && (at("METRICS", i + 1) || (at("SCHEMA", i + 1) && (at("EVOLUTION", i + 2) || at("COMPENSATION", i + 2) || at("BINDING", i + 2) || (at("TYPE", i + 2) && at("EVOLUTION", i + 3)))) || (at("(", i + 1) && at("SCHEMA", i + 2)))))
            return DialectAstParser::parseAdminDdl(*this);
      }
      if (at("ALTER") && at("TABLE", 1)) {
        for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
          if ((at("CLUSTER", i) && at("BY", i + 1)) ||
              (at("DEFAULT", i) && at("COLLATION", i + 1)) ||
              ((at("SET", i) || at("DROP", i)) && at("MASK", i + 1)) ||
              (at("DROP", i) && at("FEATURE", i + 1)) ||
              (at("DROP", i) && ((at("ROW", i + 1) && at("FILTER", i + 2)) ||
                                 (at("COLUMN", i + 1) && at("(", i + 2)) ||
                                 (at("PRIMARY", i + 1) && at("KEY", i + 2)) ||
                                 (at("CONSTRAINT", i + 1) && cursor_ + i + 3 < tokens_.size() && (at("RESTRICT", i + 3) || at("CASCADE", i + 3))))) ||
              (at("ENABLE", i) && at("PREDICTIVE", i + 1)) || at("DEFERRABLE", i) ||
              (at("ADD", i) && at("COLUMN", i + 1) && [&]{ for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j); ++j) if (at("AFTER", j) || at("FIRST", j)) return true; return false; }()) ||
              (at("ALTER", i) && at("COLUMN", i + 1) && cursor_ + i + 3 < tokens_.size() &&
               (at("COMMENT", i + 3) || ((at("SET", i + 3) || at("UNSET", i + 3)) && at("TAGS", i + 4)) ||
                ((at("SET", i + 3) || at("DROP", i + 3)) && at("NOT", i + 4) && at("NULL", i + 5)) ||
                at("TYPE", i + 3))) ||
              (at("DROP", i) && at("COLUMN", i + 1) && cursor_ + i + 3 < tokens_.size() && (at(",", i + 3) || (at("IF", i + 2) && at("EXISTS", i + 3)))) ||
              (at("DROP", i) && at("FOREIGN", i + 1) && at("KEY", i + 2) && at("IF", i + 3) && at("EXISTS", i + 4)))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
      if (at("CREATE") && at("TABLE", off)) {
        for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
          if (at("FLOW", i) || at("CLONE", i) ||
              (at("IDENTIFIER", i) && at("(", i + 1)) ||
              (at("CLUSTER", i) && at("BY", i + 1)) ||
              at("TIMESERIES", i) ||
              (at("MATCH", i) && at("FULL", i + 1)) ||
              (at("GENERATED", i) && (at("ALWAYS", i + 1) || at("BY", i + 1))))
            return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (at("WITH")) {
      int wDepth = 0;
      for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("(", i)) ++wDepth;
        else if (at(")", i) && wDepth > 0) --wDepth;
        else if (wDepth == 0) {
          if (at("MERGE", i) && at("WITH", i + 1) && at("SCHEMA", i + 2) && at("EVOLUTION", i + 3))
            return DialectAstParser::parseExtendedInsert(*this);
          if (at("INSERT", i) && at("INTO", i + 1)) {
            for (std::size_t j = i + 2; cursor_ + j < tokens_.size() && !at(";", j) && !at("VALUES", j) && !at("SELECT", j); ++j)
              if (at("REPLACE", j) && (at("WHERE", j + 1) || at("USING", j + 1) || at("ON", j + 1)))
                return DialectAstParser::parseExtendedInsert(*this);
            break;
          }
          if (at("SELECT", i) || at("UPDATE", i) || at("DELETE", i)) break;
        }
      }
    }
    if (at("REMOVE") && at("WIDGET", 1))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("DESCRIBE") || at("DESC") || at("EXPLAIN")) return DialectAstParser::parseDialectExplain(*this);
  if (at("GRANT") || at("REVOKE")) return DialectAstParser::parseGrantRevoke(*this);
  if (at("INSERT")) {
    if (at("OVERWRITE", 1)) return DialectAstParser::parseExtendedInsert(*this);
    if (at("INTO", 1)) {
      std::size_t off = 2;
      if (at("TABLE", off)) ++off;
      while (cursor_ + off < tokens_.size()) {
        if (at("PARTITION", off) || at("FROM", off) ||
            (at("REPLACE", off) && (at("WHERE", off + 1) || at("ON", off + 1) || at("USING", off + 1))) ||
            (at("BY", off) && at("NAME", off + 1)))
          return DialectAstParser::parseExtendedInsert(*this);
        if (at(";", off) || at("VALUES", off) || at("SELECT", off) || at("WITH", off) || at("(", off)) break;
        ++off;
      }
    }
  }
  if (at("DROP") && at("INDEX", 1)) return DialectAstParser::parseAdminDdl(*this);
  if (at("DROP") && at("MATERIALIZED", 1) && at("VIEW", 2)) return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && at("MATERIALIZED", 1) && at("VIEW", 2)) return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("CATALOG", 1) || at("NAMESPACE", 1) || at("TRIGGER", 1) || at("POOL", 1) || at("MAPPING", 1) ||
       (at("RESOURCE", 1) && at("PLAN", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("CONNECTOR", 1) || (at("SCHEDULED", 1) && at("QUERY", 2)) ||
       (at("USER", 1) && at("MAPPING", 2))))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("CREATE") || at("DROP")) && at("ROLE", 1)) return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && (at("SCHEMA", 1) || at("DATABASE", 1) || at("INDEX", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("ALTER") && at("TABLE", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("SKEWED", i) && at("BY", i + 1)) ||
          ((at("ENABLE", i) || at("DISABLE", i)) && (at("OFFLINE", i + 1) || at("NO_DROP", i + 1))) ||
          (at("ADD", i) && (at("COLUMN", i + 1) || at("COLUMNS", i + 1)) &&
           cursor_ + i + 3 < tokens_.size() && (at(".", i + 3) || at("COMMENT", i + 2))) ||
          (at("PARTITION", i) && at("(", i + 1)) ||
          (at("DROP", i) && at("STATISTICS", i + 1)) ||
          (at("DROP", i) && at("COLUMN", i + 1) && at("IF", i + 2) && at("EXISTS", i + 3)) ||
          (at("ALTER", i) && at("COLUMN", i + 1) && cursor_ + i + 3 < tokens_.size() && at("TYPE", i + 3)) ||
          (at("INTO", i) && cursor_ + i + 2 < tokens_.size() && at("BUCKETS", i + 2)) ||
          (at("CONVERT", i) && at("TO", i + 1) && at("ACID", i + 2)) ||
          at("ARCHIVE", i) || at("UNARCHIVE", i) || at("COMPACT", i) ||
          at("CONCATENATE", i) || at("TOUCH", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("TRUNCATE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("PARTITION", i)) return DialectAstParser::parseMaintenance(*this);
  }
  if (context_.options.extension != SqlExtension::Hive && at("BEGIN"))
    return DialectAstParser::parseRoutineBlock(*this, false);
  if (at("DROP") && (at("FUNCTION", 1) || (at("TEMPORARY", 1) &&
      (at("FUNCTION", 2) || at("VARIABLE", 2) || at("MACRO", 2)))))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("CREATE")) {
    std::size_t off = 1;
    if (at("OR", off) && at("REPLACE", off + 1)) off += 2;
    if (at("INDEX", off)) {
      if (context_.options.extension == SqlExtension::Hive)
        return DialectAstParser::parseAdminDdl(*this);
      for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if (at("ON", i) && at("TABLE", i + 1))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (at("MATERIALIZED", off) && at("VIEW", off + 1)) return DialectAstParser::parseAdminDdl(*this);
    if (at("FUNCTION", off) || (at("TEMPORARY", off) &&
        (at("FUNCTION", off + 1) || at("VARIABLE", off + 1) || at("MACRO", off + 1))))
      return DialectAstParser::parseAdminDdl(*this);
    const std::size_t sOff = (at("REMOTE", 1) || at("EXTERNAL", 1)) ? 2 : 1;
    if (at("SCHEMA", sOff) || at("DATABASE", sOff)) return DialectAstParser::parseAdminDdl(*this);
    std::size_t tOff = off;
    while (at("TEMPORARY", tOff) || at("TEMP", tOff) || at("EXTERNAL", tOff)) ++tOff;
    if (at("TABLE", tOff)) {
      for (std::size_t i = tOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if ((at("SKEWED", i) && at("BY", i + 1)) ||
            (at("LIKE", i) && at("FILE", i + 1)) ||
            (at("ENFORCED", i)) ||
            (at("CONSTRAINT", i) && cursor_ + i + 2 < tokens_.size() && at("DEFAULT", i + 2)) ||
            (at("NOT", i) && at("NULL", i + 1) && (at("ENABLE", i + 2) || at("DISABLE", i + 2) || at("NOVALIDATE", i + 2) || at("VALIDATE", i + 2))) ||
            (at("NULL", i) && at("DEFINED", i + 1) && at("AS", i + 2)) ||
            (context_.options.extension == SqlExtension::Hive &&
             ((at("WITH", i) && at("LOCAL", i + 1) && at("TIME", i + 2) && at("ZONE", i + 3)) ||
              (at("CONSTRAINT", i) && [&] { for (std::size_t j = i + 1; cursor_ + j + 1 < tokens_.size() && !at(";", j); ++j) if (at("PARTITIONED", j) && at("BY", j + 1)) return true; return false; }()) ||
              (at("DEFAULT", i) && at("DOUBLE", i + 1) && at("(", i + 2)) ||
              (at("DEFAULT", i) && cursor_ + i + 2 < tokens_.size() &&
               tokens_[cursor_ + i + 1].kind == TokenKind::Number &&
               (at("Y", i + 2) || at("S", i + 2) || at("L", i + 2))))) ||
            (at("AS", i) && at("VALUES", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (at("VIEW", tOff)) {
      bool sawSelect = false;
      for (std::size_t i = tOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("AS", i) && at("VALUES", i + 1)) return DialectAstParser::parseAdminDdl(*this);
        if (at("SELECT", i)) sawSelect = true;
        if (sawSelect) {
          if (context_.options.extension == SqlExtension::Hive && at("AS", i) && at("(", i + 1))
            return DialectAstParser::parseAdminDdl(*this);
          continue;
        }
        if (at("AS", i)) continue;
        if (at("TBLPROPERTIES", i) || at("COMMENT", i) ||
            (at("WITH", i) && at("SCHEMA", i + 1) &&
             (at("EVOLUTION", i + 2) || at("COMPENSATION", i + 2) || at("BINDING", i + 2) ||
              (at("TYPE", i + 2) && at("EVOLUTION", i + 3)))))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  return WarehouseSqlParser::dialectStatement();
}

ExprId SparkSqlParser::postfix(ExprId base) {
  for (;;) {
    const auto begin = astExpr(base).origin.begin;
    if (context_.options.extension != SqlExtension::Hive &&
        current().kind == TokenKind::Parameter && current().value == "?") {
      take();
      if (eat(".")) {
        auto field = namePart(true);
        if (asciiUpper(field.text) == "IDENTIFIER" && eat("(")) {
          int depth = 1;
          while (depth > 0 && current().kind != TokenKind::End) {
            if (at("(")) ++depth;
            else if (at(")")) { if (--depth == 0) break; }
            take();
          }
          expect(")");
        }
        base = node(ExprKind::Name, {begin, previous().range.end}, {}, {field}, {base});
      }
    } else if (context_.options.extension != SqlExtension::Hive && eat("::")) {
      auto target = typeSpec(); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::CastExpression, {begin, previous().range.end});
      auto cast = makeExpr(ExprKind::Cast, {begin, target.origin.end}, {}, typeNameAsQualified(target), {base});
      cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(target));
      base = node(std::move(cast));
    } else if (context_.options.extension != SqlExtension::Hive &&
               astExpr(base).kind != ExprKind::String &&
               astExpr(base).kind != ExprKind::Number &&
               eat(":")) {
      if (eat("[")) {
        const auto key = expression();
        requireScalar(key);
        expect("]");
        base = node(ExprKind::Subscript, {begin, previous().range.end}, ":", {}, {base, key});
      } else {
        auto field = namePart(true);
        const auto key = node(ExprKind::String, field.range, field.text, {}, {});
        base = node(ExprKind::Subscript, {begin, field.range.end}, ":", {}, {base, key});
      }
    } else if (eat(".")) {
      auto field = namePart(true);
      if (astExpr(base).kind == ExprKind::Subscript) {
        const auto key = node(ExprKind::String, field.range, field.text, {}, {});
        base = node(ExprKind::Subscript, {begin, field.range.end}, ".", {}, {base, key});
      } else {
        base = node(ExprKind::Name, {begin, field.range.end}, {}, {field}, {base});
      }
    } else if (eat("[")) {
      if (eat("*")) {
        expect("]");
        const auto star = node(ExprKind::Star, previous().range, "*", {}, {});
        base = node(ExprKind::Subscript, {begin, previous().range.end}, "[*]", {}, {base, star});
        continue;
      }
      const auto idx = expression();
      requireScalar(idx);
      expect("]");
      base = node(ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, idx}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::SubscriptExpr, {begin, previous().range.end});
      while (eat(".")) {
        auto field = namePart(true);
        const auto key = node(ExprKind::String, field.range, field.text, {}, {});
        base = node(ExprKind::Subscript, {begin, field.range.end}, ".", {}, {base, key});
      }
    } else {
      return base;
    }
  }
}

ExprId SparkSqlParser::specializedValue() {
  if (clickHouseLambdaAhead()) {
    return lambdaExpression();
  }
  if (context_.options.extension != SqlExtension::Hive && at("!")) {
    const auto tok = take();
    const auto operand = expression(80);
    return node(ExprKind::Unary, {tok.range.begin, previous().range.end}, "NOT", {}, {operand});
  }
  if (context_.options.extension != SqlExtension::Hive && at("TRY_CAST") && at("(", 1)) {
    const auto begin = take().range.begin;
    expect("(");
    const auto val = expression();
    expect("AS");
    auto t = typeSpec();
    expect(")"); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::CastExpression, {begin, previous().range.end});
    auto cast = makeExpr(ExprKind::Cast, {begin, previous().range.end}, {}, typeNameAsQualified(t), {val});
    cast.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(t));
    return node(std::move(cast));
  }
  if (context_.options.extension == SqlExtension::DatabricksSql && at("TABLE") && at("(", 1) && queryAhead(2)) {
    const auto tok = take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"TABLE", false, tok.range}}, {});
  }
  if ((at("SUBSTR") || at("SUBSTRING")) && at("(", 1)) {
    std::size_t depth = 1;
    bool hasFrom = false;
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && depth > 0; ++i) {
      if (at("(", i)) ++depth;
      else if (at(")", i)) --depth;
      else if (depth == 1 && at("FROM", i)) { hasFrom = true; break; }
    }
    if (hasFrom) {
      const auto tok = take();
      expect("(");
      std::vector<ExprId> args;
      args.push_back(expression());
      if (eat("FROM")) args.push_back(expression());
      if (eat("FOR")) args.push_back(expression());
      expect(")");
      return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
    }
  }
  if (at("EXISTS") && at("(", 1) && !queryAhead(2)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"EXISTS", false, tok.range}}, std::move(args));
  }
  if ((at("FIRST") || at("LAST")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    {
      struct WindowArgGuard { bool &a; bool p; ~WindowArgGuard() { a = p; } } g{oracleWindowValueArgument_, oracleWindowValueArgument_};
      oracleWindowValueArgument_ = true;
      args.push_back(expression());
      if (eat(",")) args.push_back(expression());
    }
    auto call = makeExpr(ExprKind::Call, {tok.range.begin, tok.range.end}, {},
              {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
    if (eat("IGNORE")) { expect("NULLS"); call.extraMut().windowNullTreatment = WindowNullTreatmentSyntax{WindowNullTreatment::Ignore, {tok.range.begin, previous().range.end}}; }
    else if (eat("RESPECT")) { expect("NULLS"); call.extraMut().windowNullTreatment = WindowNullTreatmentSyntax{WindowNullTreatment::Respect, {tok.range.begin, previous().range.end}}; }
    expect(")");
    call.origin.end = previous().range.end;
    return node(std::move(call));
  }
  if (at("JSON_OBJECT") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    while (!at(")") && current().kind != TokenKind::End) {
      if ((at("NULL") || at("ABSENT")) && at("ON", 1) && at("NULL", 2)) {
        take(); take(); take();
        continue;
      }
      if (eat("RETURNING")) { (void)typeSpec(); continue; }
      args.push_back(expression());
      if (eat("VALUE") || eat(":")) {
        args.push_back(expression());
        if (eat("FORMAT")) eat("JSON");
      }
      eat(",");
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"JSON_OBJECT", false, tok.range}}, std::move(args));
  }
  if ((at("JSON_ARRAY") || at("JSON_OBJECT")) && at("(", 1)) {
    const auto tok = take();
    const auto fnName = asciiUpper(tok.value);
    expect("(");
    std::vector<ExprId> args;
    while (!at(")") && current().kind != TokenKind::End) {
      if (eat("KEY")) { args.push_back(expression()); (void)(eat("VALUE") || eat(":")); }
      else if (eat("FORMAT")) { eat("JSON"); continue; }
      else if (eat("RETURNING")) { (void)typeSpec(); continue; }
      else if ((eat("NULL") || eat("ABSENT")) && eat("ON")) { eat("NULL"); continue; }
      else if (eat("STRICT") || eat("WITH") || eat("WITHOUT")) { (void)(eat("UNIQUE") || eat("KEYS")); continue; }
      if (!at(")") && !at(",")) {
        args.push_back(expression());
        if (eat("FORMAT")) eat("JSON");
        if (fnName == "JSON_OBJECT" && (eat(":") || eat("VALUE") || eat("IS"))) args.push_back(expression());
        if ((eat("NULL") || eat("ABSENT")) && eat("ON")) eat("NULL");
      }
      if (!eat(",")) continue;
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{fnName, false, tok.range}}, std::move(args));
  }
  if (context_.options.extension != SqlExtension::Hive && at("DEFAULT") && at(".", 1)) {
    const auto tok = take();
    expect(".");
    auto field = namePart(true);
    const SourceRange fieldRange{tok.range.begin, field.range.end};
    return node(ExprKind::Name, fieldRange, {},
                 {{"default", false, tok.range}, std::move(field)}, {});
  }
  if ((at("JSON_QUERY") || at("JSON_VALUE") || at("JSON_EXISTS")) && at("(", 1)) {
    const auto tok = take();
    const auto fnName = asciiUpper(tok.value);
    expect("(");
    std::vector<ExprId> args;
    args.push_back(expression());
    if (eat("FORMAT")) eat("JSON");
    expect(",");
    args.push_back(expression());
    while (!at(")") && current().kind != TokenKind::End) {
      if (eat("PASSING")) {
        do {
          (void)expression();
          eat("AS");
          if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) take();
        } while (eat(","));
      } else if (eat("RETURNING")) {
        (void)typeSpec();
      } else if (eat("FORMAT")) {
        eat("JSON");
      } else if ((eat("OMIT") || eat("KEEP")) && eat("QUOTES")) {
      } else if (eat("WITH") || eat("WITHOUT")) {
        (void)(eat("CONDITIONAL") || eat("UNCONDITIONAL"));
        eat("ARRAY");
        eat("WRAPPER");
      } else if (eat("DEFAULT")) {
        args.push_back(expression());
        if (eat("ON")) (void)(eat("EMPTY") || eat("ERROR"));
      } else if (eat("NULL") || eat("ERROR") || eat("TRUE") || eat("FALSE") || eat("UNKNOWN")) {
        if (eat("ON")) (void)(eat("EMPTY") || eat("ERROR"));
      } else if (eat("EMPTY")) {
        (void)(eat("ARRAY") || eat("OBJECT"));
        if (eat("ON")) (void)(eat("EMPTY") || eat("ERROR"));
      } else {
        break;
      }
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{fnName, false, tok.range}}, std::move(args));
  }
  if ((at("STACK") || at("INLINE") || at("EXPLODE") || at("POSEXPLODE") ||
       at("EXPLODE_OUTER") || at("POSEXPLODE_OUTER") || at("JSON_TUPLE") ||
       at("PARSE_URL_TUPLE")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    if (at("AS") && at("(", 1)) {
      take();
      expect("(");
      do { (void)namePart(true); } while (eat(","));
      expect(")");
    }
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if ((at("LEFT") || at("RIGHT")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if ((at("TIMESTAMP_NTZ") || at("TIMESTAMP_LTZ")) &&
      cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String) {
    const auto kw = take(); const auto lit = take(); if (cstRecorder_ && lit.range.end > kw.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypedLiteralExpr, {kw.range.begin, lit.range.end});
    return node(ExprKind::String, {kw.range.begin, lit.range.end}, std::move(lit.value), {}, {});
  }
  if (at("TRANSFORM") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    if (at("ROW") && at("FORMAT", 1)) {
      take();
      take();
      while (current().kind != TokenKind::End && !at(";") && !at("USING") && !at("AS")) {
        if (at("(")) {
          take();
          int rd = 1;
          while (rd > 0 && current().kind != TokenKind::End) {
            if (at("(")) ++rd;
            else if (at(")")) { if (--rd == 0) break; }
            take();
          }
          eat(")");
        } else {
          take();
        }
      }
    }
    if (eat("USING") && current().kind == TokenKind::String) take();
    if (at("AS") && at("(", 1)) {
      take();
      expect("(");
      int ad = 1;
      while (ad > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++ad;
        else if (at(")")) { if (--ad == 0) break; }
        take();
      }
      expect(")");
    }
    if (at("ROW") && at("FORMAT", 1)) {
      take(); take();
      while (current().kind != TokenKind::End && !at(";") && !at(",") && !at("FROM") && !at("WHERE") && !at(")"))
        take();
    }
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"TRANSFORM", false, tok.range}}, {});
  }
  if (at("~")) {
    const auto tok = take();
    return node(ExprKind::Unary, {tok.range.begin, previous().range.end}, "~", {}, {expression(100)});
  }
  if ((at("RLIKE") || at("ILIKE") || at("LIKE") || at("ISNULL") || at("MOD")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if ((at("TIMESTAMPDIFF") || at("TIMESTAMPADD")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (current().kind == TokenKind::Word) {
      const auto u = take();
      args.push_back(node(ExprKind::String, u.range, asciiUpper(u.value), {}, {}));
    } else if (!at(")")) args.push_back(expression());
    while (eat(",")) args.push_back(expression());
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if (at("POSITION") && at("(", 1)) {
    const auto begin = take().range.begin;
    auto name = QualifiedName{{"POSITION", false, {begin, previous().range.end}}};
    expect("(");
    return postgresKeywordFunction(std::move(name), begin, "POSITION");
  }
  return WarehouseSqlParser::specializedValue();
}

bool SparkSqlParser::alterDialectDdl(ModelStatement &s, ModelDdl &d) {
  if (d.object == ObjectKind::View) {
    DialectAstParser::parseAlterDialectDdl(*this, s, d);
    return true;
  }
  if (d.object != ObjectKind::Table) return false;
  auto action = [&]() -> std::string {
    return current().kind != TokenKind::End ? asciiUpper(current().value) : std::string{};
  };
  const auto w = action();
  const bool handled =
      w == "EXECUTE" || w == "RECOVER" || w == "EXCHANGE" || w == "TOUCH" ||
      w == "ARCHIVE" || w == "UNARCHIVE" || w == "SET" || w == "UNSET" ||
      w == "CLUSTERED" || w == "NOT" || w == "COMPACT" || w == "CONCATENATE" ||
      w == "UPDATE" || w == "REPLACE" || w == "CHANGE" || w == "CREATE" ||
      w == "WRITE" || w == "PARTITION" ||
      ((w == "ADD" || w == "DROP" || w == "RENAME") &&
       (at("PARTITION", 1) || at("BRANCH", 1) || at("TAG", 1) || at("IF", 1) ||
        (w == "ADD" && at("COLUMNS", 1)) ||
        (w == "DROP" && at("COLUMNS", 1)) ||
        (w == "DROP" && at("COLUMN", 1) && at(".", 3)) ||
        (w == "RENAME" && at("TO", 1) && at(".", 3))));
  if (!handled) return false;
  CstSpanGuard actGuard(*this, cst::SyntaxKind::AlterAction, current().range.begin); DialectAstParser::parseAlterDialectDdl(*this, s, d); return true;
}

void SparkSqlParser::tableStorePrefix(ModelDdl &d) { CstSpanGuard g(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  while (eat("EXTERNAL") || eat("MANAGED") || eat("TRANSACTIONAL") ||
         eat("TEMPORARY") || eat("TEMP")) {
    if (asciiUpper(previous().value) == "TEMPORARY" || asciiUpper(previous().value) == "TEMP")
      d.temporary = true;
  }
}

void SparkSqlParser::customConstraintTail(BasicConstraint<std::string, std::vector<std::string>> &) { CstSpanGuard g(*this, cst::SyntaxKind::OptionClause, current().range.begin);
  while (eat("ENABLE") || eat("DISABLE") || eat("VALIDATE") ||
         eat("NOVALIDATE") || eat("RELY") || eat("NORELY") || eat("ENFORCED") ||
         (at("NOT") && at("ENFORCED", 1))) {
    if (at("NOT") && at("ENFORCED", 1)) { take(); take(); }
  }
}

bool SparkSqlParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (!at("<") && !(at("(") && type.name.size() == 1 && !type.isQuoted(0) &&
      (asciiUpper(type.name.front()) == "GEOMETRY" ||
       asciiUpper(type.name.front()) == "GEOGRAPHY" ||
       asciiUpper(type.name.front()) == "ROW")))
    return WarehouseSqlParser::specializedTypeArguments(type);
  if (type.name.size() != 1 || type.isQuoted(0))
    return WarehouseSqlParser::specializedTypeArguments(type);
  const auto name = asciiUpper(type.name.front());
  if (at("(") && name == "ROW") {
    expect("(");
    auto complex = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
    complex->kind = StructuredTypeKind::Row;
    if (!at(")")) do {
      { const auto p = namePart(true); complex->names.push_back({canonicalIdentifier(context_.dialect, p.text, p.quoted)}); }
      complex->fields.push_back(typeSpec());
    } while (eat(","));
    expect(")");
    type.origin.end = previous().range.end; if (cstRecorder_ && type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin);
    type.structured = std::move(complex);
    return true;
  }
  if (at("(") && (name == "GEOMETRY" || name == "GEOGRAPHY")) {
    expect("(");
    while (current().kind != TokenKind::End && !at(")")) take();
    expect(")");
    type.origin.end = previous().range.end;
    return true;
  }
  if (name != "ARRAY" && name != "MAP" && name != "STRUCT" && name != "UNIONTYPE")
    return WarehouseSqlParser::specializedTypeArguments(type);
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Spark/Hive complex type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  auto complex = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
  expect("<");
  const auto expectCloseAngle = [&]() {
    if (eat(">")) return;
    if (at(">>")) {
      auto &tok = tokens_[cursor_];
      tok.value = ">";
      tok.range.begin += 1;
      tokenIndex_.updateToken(cursor_, tok);
      return;
    }
    expect(">");
  };
  if (name == "ARRAY") {
    const auto begin = type.origin.begin;
    type = typeSpec();
    if (eat("COLLATE")) (void)namePart(true);
    type.origin.begin = begin;
    if (++type.arrayDimensions > 32)
      fail("Spark/Hive array type nesting limit exceeded", DiagnosticCode::ResourceLimit);
    expectCloseAngle();
    type.origin.end = previous().range.end; if (cstRecorder_ && type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin);
    return true;
  } else if (name == "MAP") {
    complex->kind = StructuredTypeKind::Map;
    complex->fields.push_back(typeSpec());
    if (eat("COLLATE")) (void)namePart(true);
    expect(",");
    complex->fields.push_back(typeSpec());
    if (eat("COLLATE")) (void)namePart(true);
  } else if (name == "UNIONTYPE") {
    complex->kind = StructuredTypeKind::Row;
    do {
      complex->names.push_back({canonicalIdentifier(context_.dialect, "u" + std::to_string(complex->names.size()), false)});
      complex->fields.push_back(typeSpec());
    } while (eat(","));
  } else {
    complex->kind = StructuredTypeKind::Row;
    do {
      if (complex->names.size() >= context_.options.limits.columnsPerQuery)
        fail("Spark/Hive STRUCT field count exceeds the limit", DiagnosticCode::ResourceLimit);
      if (context_.dialect == Dialect::SparkSql && current().kind == TokenKind::Word) {
        const auto ft = take();
        complex->names.push_back({canonicalIdentifier(context_.dialect, ft.value, false)});
      } else {
        const auto p = namePart(); complex->names.push_back({canonicalIdentifier(context_.dialect, p.text, p.quoted)});
      }
      if (context_.options.extension == SqlExtension::Hive || context_.options.extension == SqlExtension::DatabricksSql) eat(":");
      else expect(":");
      complex->fields.push_back(typeSpec());
      for (;;) {
        if (at("NOT") && at("NULL", 1)) { take(); take(); }
        else if (eat("COLLATE")) { (void)namePart(true); }
        else if (eat("COMMENT")) { if (current().kind == TokenKind::String) take(); }
        else break;
      }
    } while (eat(","));
  }
  expectCloseAngle();
  type.origin.end = previous().range.end; if (cstRecorder_ && type.origin.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, type.origin);
  type.structured = std::move(complex);
  return true;
}

bool SparkSqlParser::nameToken() const {
  if ((at("CLUSTER") || at("DISTRIBUTE") || at("SORT")) && at("BY", 1)) return false;
  if (at("FILTER") && (at("(", 1) || (context_.options.extension == SqlExtension::Hive && !at("WHERE", 2)))) return true;
  if (cursor_ > 0 && tokens_[cursor_ - 1].value == "." &&
      (at("TABLE") || at("SYSTEM") || at("VALUES") || at("CHANGES") ||
       at("PARTITIONS") || at("MANIFESTS") || at("SNAPSHOTS") || at("FILES") || at("HISTORY") || at("MODEL") || at("ORDER") || at("FROM"))) return true;
  if ((at("LEFT") || at("RIGHT")) && !at("JOIN", 1) && !at("OUTER", 1) && !at("SEMI", 1) && !at("ANTI", 1)) return true;
  if (at("KEY") || at("VALUE") || at("RANGE") || at("SCHEMA") || at("INSERT") ||
      (context_.options.extension == SqlExtension::Hive && (at("ADD") || at("INDEX"))) ||
      (at("DEFAULT") && at(".", 1)) ||
      (at("OUTER") && !at("JOIN", 1) && !at("APPLY", 1)) ||
      ((at("INNER") || at("CROSS")) && !at("JOIN", 1)) ||
      (at("OFFSET") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind != TokenKind::Number && !at("(", 1)) ||
      ((at("TYPE") || at("MAP") || at("STRUCT")) && !at("<", 1) && !at("(", 1)) ||
      (at("ROW") && !at("<", 1)) ||
      (at("VALUES") && !at("(", 1)) ||
      (at("TIME") && !(cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String))) return true;
  return Parser::nameToken();
}

std::pair<std::string, int> SparkSqlParser::binaryOperator() const {
  if (at("==")) return {"=", Parser::precedence("=")};
  if (at("<=>")) return {"<=>", Parser::precedence("=")};
  if (at("RLIKE") || at("REGEXP") || at("IREGEXP")) return {"REGEXP", Parser::precedence("LIKE")};
  if (at("ILIKE")) return {"ILIKE", Parser::precedence("LIKE")};
  if (context_.options.extension == SqlExtension::Hive && at("SOUNDS") && at("LIKE", 1)) return {"SOUNDS LIKE", 50};
  if (context_.options.extension == SqlExtension::Hive && at("XOR")) return {"XOR", 15};
  if (at("&") || at("|") || at("^")) return {current().value, 75};
  if (at("%") || at("DIV")) return {asciiUpper(current().value), 90};
  return Parser::binaryOperator();
}

void SparkSqlParser::queryTail(ModelStatement &query) {
  if (at("DISTRIBUTE") || at("SORT") || at("CLUSTER")) { CstSpanGuard partGuard(*this, cst::SyntaxKind::SparkPartitioningClause, current().range.begin);
    if (!query.orderBy.empty() || query.ext().sparkPartitioning)
      fail("ORDER BY and partition ordering cannot share one query tail", DiagnosticCode::InvalidQueryShape);
    const auto begin = current().range.begin;
    auto partition = std::make_shared<SparkPartitioning>();
    partition->cluster = eat("CLUSTER");
    if (partition->cluster || eat("DISTRIBUTE")) {
      expect("BY");
      do {
        if (partition->keys.size() >= context_.options.limits.columnsPerQuery)
          fail("partition key limit exceeded", DiagnosticCode::ResourceLimit);
        const auto key = expression();
        requireScalar(key);
        partition->keys.push_back(key);
      } while (eat(","));
    }
    if (!partition->cluster && eat("SORT")) {
      expect("BY");
      do {
        if (partition->localOrder.size() >= context_.options.limits.columnsPerQuery)
          fail("local sort key limit exceeded", DiagnosticCode::ResourceLimit);
        partition->localOrder.push_back(orderItem());
      } while (eat(","));
    }
    if (at("CLUSTER") || at("DISTRIBUTE") || at("SORT") || at("ORDER"))
      fail("conflicting query distribution or sorting clauses", DiagnosticCode::InvalidQueryShape);
    partition->origin = {begin, previous().range.end};
    query.mutExt().sparkPartitioning = std::move(partition);
  }
  limitOffset(query, context_.options.extension == SqlExtension::Hive, true);
  if (context_.options.extension == SqlExtension::DatabricksSql) {
    while (at("|") && at(">", 1)) {
      take();
      take();
      int depth = 0;
      while (current().kind != TokenKind::End && !(depth == 0 && (at(";") || at(")") || (at("|") && at(">", 1))))) {
        if (at("(")) ++depth;
        else if (at(")") && depth > 0) --depth;
        take();
      }
    }
  }
}

GoogleSqlParser::GoogleSqlParser(Compilation &c) : WarehouseSqlParser(c) {
  hooks_.query.tableRevision = +[](Parser &p, ModelTable &a0, bool a1) { static_cast<GoogleSqlParser &>(p).tableRevision(a0, a1); };
  hooks_.query.tableRevisionAfterAlias = +[](Parser &p, ModelTable &a0, bool a1) { static_cast<GoogleSqlParser &>(p).tableRevisionAfterAlias(a0, a1); };
  hooks_.query.dialectRowSourceAhead = +[](const Parser &p) -> bool { return static_cast<const GoogleSqlParser &>(p).dialectRowSourceAhead(); };
  hooks_.query.dialectRowSource = +[](Parser &p) -> ModelTable { return static_cast<GoogleSqlParser &>(p).dialectRowSource(); };
  hooks_.query.implicitRowSource = +[](Parser &p, ModelTable &a0, const std::unordered_set<std::string> &a1) { static_cast<GoogleSqlParser &>(p).implicitRowSource(a0, a1); };
  hooks_.query.namedTableReference = +[](Parser &p, ModelTable &a0, bool a1, NameCompletionKind a2) { static_cast<GoogleSqlParser &>(p).namedTableReference(a0, a1, a2); };
  hooks_.ddl.allowsCreateOrReplace = +[](const Parser &p, ObjectKind kind) -> bool {
    return static_cast<const GoogleSqlParser &>(p).context_.options.extension == SqlExtension::BigQuery &&
           (kind == ObjectKind::Table || kind == ObjectKind::View || kind == ObjectKind::MaterializedView);
  };
}

void GoogleSqlParser::namedTableReference(ModelTable &source, bool allowDeleteWildcard, NameCompletionKind nameRole) {
  Parser::defaultNamedTableReference(source, allowDeleteWildcard, nameRole);
  if (context_.options.extension != SqlExtension::BigQuery || source.name.empty()) return;
  while ((at("-") || at(".")) && current().range.begin == previous().range.end) {
    if (eat("-")) {
      std::string joined(source.name.back());
      joined += "-";
      while (current().kind != TokenKind::End && current().range.begin == previous().range.end &&
             (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier || current().kind == TokenKind::Number || at("-"))) {
        joined += take().value;
      }
      source.name.back() = std::move(joined);
      source.sourceNameOrigin.end = previous().range.end;
    } else if (eat(".")) {
      if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier || current().kind == TokenKind::Number) {
        const auto part = take();
        source.name.push_back(canonicalIdentifier(context_.dialect, part.value, part.kind == TokenKind::Identifier));
        source.sourceNameOrigin.end = part.range.end;
      } else {
        break;
      }
    }
    source.sourceRange.end = previous().range.end;
  }
}

bool GoogleSqlParser::nameToken() const {
  return at("VALUE") || at("OFFSET") || at("TABLE") || at("MODEL") || at("TRUNCATE") || at("KEY") ||
         at("INPUT") || at("OUTPUT") || at("ZONE") ||
         (at("AT") && !(at("TIME", 1) && at("ZONE", 2))) || (at("VALUES") && !at("(", 1)) ||
         (context_.options.extension == SqlExtension::BigQuery && cursor_ > 0 && tokens_[cursor_ - 1].value == "." && current().kind == TokenKind::Word) ||
         (at("TIME") && !(cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)) ||
         Parser::nameToken();
}

bool GoogleSqlParser::dialectRowSourceAhead() const {
  if (at("UNNEST") && at("(", 1)) return true;
  if (context_.options.extension != SqlExtension::BigQuery) return false;
  if (at("EXTERNAL_QUERY") && at("(", 1)) return true;
  if (at("ML") && at(".", 1) && cursor_ + 3 < tokens_.size() && at("(", 3)) return true;
  std::size_t off = 0;
  while (cursor_ + off + 1 < tokens_.size() &&
         (tokens_[cursor_ + off].kind == TokenKind::Word || tokens_[cursor_ + off].kind == TokenKind::Identifier) &&
         at(".", off + 1))
    off += 2;
  if (cursor_ + off + 1 < tokens_.size() &&
      (tokens_[cursor_ + off].kind == TokenKind::Word || tokens_[cursor_ + off].kind == TokenKind::Identifier) &&
      at("(", off + 1)) {
    const auto w = asciiUpper(tokens_[cursor_].value);
    if (w != "SELECT" && w != "VALUES" && w != "WITH" && w != "TABLE") return true;
  }
  return false;
}

ExprId Parser::googleSqlUnnestArgument() {
  expect("UNNEST");
  expect("(");
  if (at(")")) fail("GoogleSQL UNNEST requires one array expression");
  const auto argument = expression();
  requireScalar(argument);
  if (at(",")) fail("GoogleSQL UNNEST takes exactly one array expression");
  expect(")");
  return argument;
}

void GoogleSqlParser::unnestOffset(BasicGoogleSqlUnnest<NamePart> &unnest) {
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH OFFSET"};
  if (at("WITH") && at("OFFSET", 1)) {
    take();
    take();
    unnest.withOffset = true;
    unnest.offsetAlias = alias(true);
  }
}

ModelTable GoogleSqlParser::dialectRowSource() { CstSpanGuard srcGuard(*this, at("UNNEST") ? cst::SyntaxKind::GoogleSqlUnnestClause : cst::SyntaxKind::TableSourceNode, current().range.begin);
  if (context_.options.extension == SqlExtension::BigQuery && !at("UNNEST")) {
    ModelTable source;
    const auto begin = current().range.begin;
    auto fn = take();
    std::string label = asciiUpper(fn.value);
    if (eat(".")) {
      const auto sub = take();
      label += "." + asciiUpper(sub.value);
      while (eat(".")) label += "." + asciiUpper(take().value);
    }
    setTableName(source, context_.dialect, {{label, false, {begin, previous().range.end}}});
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
    if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
    source.sourceRange = {begin, previous().range.end};
    return source;
  }
  const auto begin = current().range.begin;
  BasicGoogleSqlUnnest<NamePart> unnest; unnest.expression = googleSqlUnnestArgument();
  ModelTable source;
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  unnestOffset(unnest);
  source.sourceRange = unnest.origin = {begin, previous().range.end};
  auto mu = std::make_shared<ModelGoogleSqlUnnest>();
  mu->syntax = {unnest.expression, unnest.withOffset, unnest.implicit, unnest.offsetAlias ? std::optional<std::string>(canonicalIdentifier(context_.dialect, unnest.offsetAlias->text, unnest.offsetAlias->quoted)) : std::nullopt, unnest.origin};
  source.googleSqlUnnest = std::move(mu);
  return source;
}

void GoogleSqlParser::implicitRowSource(ModelTable &source, const std::unordered_set<std::string> &aliases) {
  if (source.googleSqlUnnest) return;
  const bool offset = at("WITH") && at("OFFSET", 1);
  if (source.name.size() >= 2) {
    const auto &first = source.name.front();
    const auto spelling = context_.source.slice(source.sourceNameOrigin);
    // Splitting a quoted BigQuery table path does not make its first component a range variable.
    const bool quotedTablePath = source.nameFrontQuoted && !spelling.empty() && spelling.front() != '`';
    if (!quotedTablePath && aliases.count(asciiUpper(first))) {
      BasicGoogleSqlUnnest<NamePart> unnest; unnest.implicit = true;
      const SourceRange path = source.sourceNameOrigin;
      if (source.alias.empty()) { source.alias = source.name.back(); source.aliasOrigin = {}; }
      ModelExpression ne; ne.kind = ExprKind::Name; ne.origin = path; ne.name = std::move(source.name); ne.nameQuoted.assign(ne.name.size(), false); ne.nameQuoted.front() = source.nameFrontQuoted;
      unnest.expression = node(std::move(ne));
      source.name.clear(); source.nameFrontQuoted = false; source.sourceNameOrigin = {};
      unnestOffset(unnest);
      source.sourceRange.end = previous().range.end;
      unnest.origin = source.sourceRange;
      auto mu = std::make_shared<ModelGoogleSqlUnnest>();
      mu->syntax = {unnest.expression, unnest.withOffset, unnest.implicit, unnest.offsetAlias ? std::optional<std::string>(canonicalIdentifier(context_.dialect, unnest.offsetAlias->text, unnest.offsetAlias->quoted)) : std::nullopt, unnest.origin};
      source.googleSqlUnnest = std::move(mu);
      return;
    }
  }
  if (offset)
    fail("WITH OFFSET requires UNNEST or an array path beginning with a visible range variable",
         DiagnosticCode::InvalidQueryShape);
}

void GoogleSqlParser::selectPrefix(ModelStatement &query) {
  if (!eat("AS")) return;
  const auto start = previous().range.begin; CstSpanGuard preGuard(*this, cst::SyntaxKind::DialectClause, start);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"STRUCT", "VALUE"};
  const auto mode = eat("STRUCT") ? GoogleSqlSelectAs::Struct : GoogleSqlSelectAs::Value;
  if (mode == GoogleSqlSelectAs::Value) expect("VALUE");
  if (at("DISTINCT") || at("ALL")) fail("GoogleSQL SELECT quantifiers precede AS STRUCT or AS VALUE");
  auto vt = std::make_shared<ModelGoogleSqlValueTable>(); vt->syntax = GoogleSqlValueTableSyntax{mode, {start, previous().range.end}}; query.mutExt().googleSqlValueTable = std::move(vt);
}

void GoogleSqlParser::pagination(ModelStatement &query) {
  limitOffset(query, context_.options.extension == SqlExtension::Hive, true);
  if (context_.options.extension == SqlExtension::BigQuery) {
    while (at("|") && at(">", 1)) {
      take();
      take();
      int depth = 0;
      while (current().kind != TokenKind::End && !(depth == 0 && (at(";") || at(")") || (at("|") && at(">", 1))))) {
        if (at("(")) ++depth;
        else if (at(")") && depth > 0) --depth;
        take();
      }
    }
  }
}

void GoogleSqlParser::tableRevisionAfterAlias(ModelTable &, bool rowSource) {
  if (!rowSource || context_.options.extension != SqlExtension::BigQuery) return;
  if (at("FOR") && (at("SYSTEM_TIME", 1) || (at("SYSTEM", 1) && at("TIME", 2)))) { CstSpanGuard revGuard(*this, cst::SyntaxKind::DialectClause, current().range.begin);
    take();
    if (eat("SYSTEM_TIME")) {} else { expect("SYSTEM"); expect("TIME"); }
    expect("AS");
    expect("OF");
    (void)expression();
  }
  while (eat("TABLESAMPLE")) { CstSpanGuard tsGuard(*this, cst::SyntaxKind::TableSamplingClause, previous().range.begin);
    (void)(eat("SYSTEM") || eat("RESERVOIR") || eat("BERNOULLI"));
    if (eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
    if (eat("REPEATABLE") && eat("(")) { int d = 1; while (d > 0 && current().kind != TokenKind::End) { if (at("(")) ++d; else if (at(")")) --d; take(); } }
  }
}

void GoogleSqlParser::tableRevision(ModelTable &source, bool rowSource) {
  if (context_.options.extension == SqlExtension::BigQuery && rowSource &&
      at("FOR") && (at("SYSTEM_TIME", 1) || (at("SYSTEM", 1) && at("TIME", 2)))) {
    tableRevisionAfterAlias(source, rowSource);
    return;
  }
  if (context_.options.extension != SqlExtension::BigQuery || source.name.size() != 1 ||
      !source.nameFrontQuoted) return;
  const std::string spelling = source.name.front();
  const auto raw = context_.source.slice(source.sourceNameOrigin);
  if (raw.size() != spelling.size() + 2 || spelling.find_first_not_of(
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string_view::npos ||
      spelling.find('.') == std::string_view::npos) return;
  QualifiedName path;
  std::size_t start = 0;
  do {
    auto end = spelling.find('.', start);
    if (end == std::string_view::npos) end = spelling.size();
    if (start == end || path.size() == 3)
      fail("a quoted BigQuery table path must contain up to three nonempty components");
    path.push_back({spelling.substr(start, end - start), true,
                    {source.sourceNameOrigin.begin + start + 1, source.sourceNameOrigin.begin + end + 1}});
    start = end + 1;
  } while (start <= spelling.size());
  setTableName(source, context_.dialect, path);
}

bool WarehouseSqlParser::specializedTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  return (isWarehouseSql(context_.dialect) || context_.dialect == Dialect::Impala) &&
      warehouseAngleTypeArguments(type);
}

bool Parser::warehouseAngleTypeArguments(BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.size() != 1 || type.isQuoted(0)) return false;
  const bool google = context_.dialect == Dialect::GoogleSql;
  const auto name = asciiUpper(type.name.front());
  const bool doris = isDorisGrammar(context_.options.extension);
  const bool starRocks = context_.options.extension == SqlExtension::StarRocks;
  if (google && name == "STRUCT" && eat("<>")) {
    auto fields = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
    fields->kind = StructuredTypeKind::Row;
    type.structured = std::move(fields);
    return true;
  }
  if (!at("<")) return false;
  if (name != "ARRAY" && name != "STRUCT" && (name != "MAP" || google)) return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("structured type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting {
    std::size_t &depth;
    ~Nesting() { --depth; }
  } nesting{depth_};
  ++depth_;
  const auto expectCloseAngle = [&]() {
    if (eat(">")) return;
    if (at(">>")) {
      auto &tok = tokens_[cursor_];
      tok.value = ">";
      tok.range.begin += 1;
      tokenIndex_.updateToken(cursor_, tok);
      return;
    }
    expect(">");
  };
  expect("<");
  if (name == "ARRAY") {
    auto element = typeSpec();
    expectCloseAngle();
    if (google && element.arrayDimensions)
      fail("GoogleSQL ARRAY elements cannot be arrays", DiagnosticCode::InvalidQueryShape);
    ++element.arrayDimensions;
    element.origin.begin = type.origin.begin; if (cstRecorder_ && previous().range.end > element.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, {element.origin.begin, previous().range.end});
    type = std::move(element);
    return true;
  }
  auto fields = std::make_shared<BasicTypeSpec<std::vector<std::string>>::Structured>();
  if (starRocks || doris) fields->olapDialect = context_.options.extension;
  fields->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
  if (name == "MAP") {
    fields->fields.push_back(typeSpec());
    if (doris && (fields->fields.front().arrayDimensions || fields->fields.front().structured))
      fail("Doris MAP 的键必须是标量类型", DiagnosticCode::InvalidQueryShape);
    if (starRocks && (fields->fields.front().arrayDimensions || fields->fields.front().structured))
      fail("StarRocks MAP keys must be scalar", DiagnosticCode::InvalidQueryShape);
    expect(",");
    fields->fields.push_back(typeSpec());
  } else if (!google || !at(">")) {
    std::unordered_set<std::string> fieldNames;
    do {
      if (fields->fields.size() >= context_.options.limits.columnsPerQuery)
        fail("STRUCT field limit exceeded", DiagnosticCode::ResourceLimit);
      auto &field = fields->names.emplace_back(); SourceRange partRange;
      const auto next = tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).kind;
      if (!google || (nameToken() && (next == TokenKind::Word || next == TokenKind::Identifier || (context_.options.extension == SqlExtension::BigQuery && at(":", 1)))))
        { const auto p = namePart(context_.dialect == Dialect::SparkSql); partRange = p.range; field.push_back(canonicalIdentifier(context_.dialect, p.text, p.quoted)); }
      if (starRocks || doris) {
        const auto key = asciiUpper(field.front());
        if (!fieldNames.insert(key).second)
          context_.report(DiagnosticCode::DuplicateAlias, partRange, "STRUCT 中存在重名字段");
      }
      if (!starRocks && !google) expect(":");
      else if (google) (void)eat(":");
      fields->fields.push_back(typeSpec());
      if (context_.dialect == Dialect::SparkSql) {
        for (;;) {
          if (at("NOT") && at("NULL", 1)) { take(); take(); }
          else if (eat("COLLATE")) { (void)namePart(true); }
          else if (eat("COMMENT")) {
            if (current().kind == TokenKind::String) take();
          } else break;
        }
      }
      if (doris && eat("COMMENT")) {
        if (current().kind != TokenKind::String) fail("STRUCT 字段注释需要字符串");
        fields->fieldComments.resize(fields->fields.size());
        fields->fieldComments.back() = take().value;
      }
    } while (eat(","));
  }
  expectCloseAngle(); if (cstRecorder_ && previous().range.end > type.origin.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypeSpec, {type.origin.begin, previous().range.end});
  type.structured = std::move(fields);
  return true;
}

Token Parser::googleSqlLiteralChunks(bool typed) {
  auto literal = take();
  while (current().kind == TokenKind::String || current().kind == TokenKind::BinaryLiteral) {
    if (literal.range.end == current().range.begin)
      fail("GoogleSQL literal chunks require whitespace or a comment separator");
    if (literal.kind != current().kind)
      fail("GoogleSQL string and bytes literal chunks cannot be mixed");
    if (!typed && context_.options.extension == SqlExtension::Spanner)
      fail("Spanner requires an explicit operator to concatenate string or bytes literals");
    auto chunk = take();
    literal.value += chunk.value;
    literal.range.end = chunk.range.end;
  }
  return literal;
}

ExprId Parser::googleSqlArrayConstructor() {
  if (at("[") || at("[", 1)) return arrayConstructor(!at("["));
  if (at("<", 1)) {
    const auto start = current().range.begin;
    auto type = typeSpec(true);
    const auto rejectParameters = [&](const auto &visit, const auto &item) -> void {
      if (!item.arguments.empty()) fail("GoogleSQL array literals cannot specify type parameters");
      if (item.structured)
        for (const auto &field : item.structured->fields) visit(visit, field);
    };
    rejectParameters(rejectParameters, type);
    const auto id = arrayConstructor(false);
    auto &literal = astExprMut(id);
    literal.value = "ARRAY";
    literal.origin.begin = start;
    literal.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(type));
    return id;
  }
  const auto start = take().range.begin;
  expect("(");
  if (!queryAhead()) fail("GoogleSQL ARRAY(...) requires a subquery");
  const auto query = nestedQuery();
  expect(")");
  auto array = makeExpr(ExprKind::ArrayConstructor, {start, previous().range.end}, "ARRAY", {}, {});
  array.query = query;
  return node(std::move(array));
}

ExprId Parser::warehouseStructConstructor() {
  const auto start = current().range.begin;
  const bool spark = context_.dialect == Dialect::SparkSql;
  const bool hive = context_.options.extension == SqlExtension::Hive;
  auto structure = makeExpr(ExprKind::Row, {start, start}, "STRUCT", {}, {});
  if (!spark && (at("<", 1) || at("<>", 1)))
    structure.castType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(typeSpec(true));
  else if (!eat("ROW"))
    expect("STRUCT");
  expect("(");
  if (!at(")")) do {
    if (structure.operands.size() >= context_.options.limits.columnsPerQuery)
      fail("STRUCT field count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    const auto field = expression();
    if (!spark || astExpr(field).kind != ExprKind::Star) requireScalar(field);
    structure.operands.push_back(field);
    if (eat("AS")) {
      if (structure.castType) fail("typed GoogleSQL STRUCT fields cannot use AS aliases");
      if (hive) fail("Hive STRUCT uses NAMED_STRUCT for explicit field names");
      auto p = namePart(); structure.name.push_back(std::move(p.text)); structure.nameQuoted.push_back(p.quoted);
    } else if (!structure.castType) {
      const auto &value = astExpr(field);
      if (spark && !hive && value.kind == ExprKind::Name && !value.name.empty()) {
        const auto i = value.name.size() - 1; structure.name.push_back(value.name[i]); structure.nameQuoted.push_back(i < value.nameQuoted.size() && value.nameQuoted[i]);
      } else {
        const auto name = spark ? "col" + std::to_string(structure.operands.size()) : std::string{};
        structure.name.push_back(name); structure.nameQuoted.push_back(false);
      }
    }
  } while (eat(","));
  expect(")");
  structure.origin.end = previous().range.end; if (cstRecorder_ && structure.origin.end > start) cstRecorder_->recordSpan(cst::SyntaxKind::RowExpr, {start, structure.origin.end});
  return node(std::move(structure));
}

ExprId GoogleSqlParser::postfix(ExprId base) {
  std::size_t depth = 0;
  for (;;) {
    if (++depth >= context_.options.limits.nesting)
      fail("GoogleSQL postfix expression nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = astExpr(base).origin.begin;
    if (eat("[")) {
      const auto idx = expression();
      requireScalar(idx);
      expect("]");
      base = node(ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, idx}); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::SubscriptExpr, {begin, previous().range.end});
    } else if (at(".") && (at("*", 1) || (cursor_ + 1 < tokens_.size() &&
               (tokens_[cursor_ + 1].kind == TokenKind::Word || tokens_[cursor_ + 1].kind == TokenKind::Identifier)))) {
      take();
      if (at("*")) {
        take();
        base = node(ExprKind::Star, {begin, previous().range.end}, {}, {}, {base});
      } else {
        auto field = namePart(true);
        if (eat("(")) {
          std::vector<ExprId> args;
          args.push_back(base);
          if (!at(")")) do { args.push_back(expression()); } while (eat(","));
          expect(")");
          base = node(ExprKind::Call, {begin, previous().range.end}, {}, {field}, std::move(args));
        } else {
          base = node(ExprKind::Name, {begin, field.range.end}, {}, {field}, {base});
        }
      }
    } else {
      return base;
    }
  }
}

ExprId WarehouseSqlParser::specializedValue() {
  if (context_.dialect == Dialect::GoogleSql) {
    if (at("[") || (at("ARRAY") && (at("[", 1) || at("<", 1) || at("(", 1))))
      return googleSqlArrayConstructor();
    if (at("STRUCT") && (at("<", 1) || at("<>", 1) || at("(", 1))) return warehouseStructConstructor();
    if (context_.options.extension == SqlExtension::BigQuery) {
      if (at("JSON") && current().kind == TokenKind::Word && cursor_ + 1 < tokens_.size() &&
          tokens_[cursor_ + 1].kind == TokenKind::String) {
        const auto kw = take(); const auto lit = googleSqlLiteralChunks(true); if (cstRecorder_ && lit.range.end > kw.range.begin) cstRecorder_->recordSpan(cst::SyntaxKind::TypedLiteralExpr, {kw.range.begin, lit.range.end});
        return node(ExprKind::String, {kw.range.begin, lit.range.end}, std::move(lit.value), {}, {});
      }
      if ((at("INT64") || at("FLOAT64") || at("BOOL") || at("STRING") || at("BIGNUMERIC") ||
           at("NUMERIC") || at("BYTES")) && at("(", 1)) {
        const auto tok = take();
        expect("(");
        std::vector<ExprId> args;
        if (!at(")")) do { args.push_back(expression()); } while (eat(","));
        expect(")");
        return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                     {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
      }
      if (at("ANY_VALUE") && at("(", 1)) {
        const auto tok = take();
        expect("(");
        std::vector<ExprId> args;
        args.push_back(expression());
        if (eat("HAVING")) {
          if (!eat("MIN")) expect("MAX");
          args.push_back(expression());
        }
        expect(")");
        return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                     {{"ANY_VALUE", false, tok.range}}, std::move(args));
      }
      if (at("AI") && at(".", 1) && cursor_ + 3 < tokens_.size() && at("(", 3)) {
        const auto ns = take();
        expect(".");
        const auto fn = take();
        expect("(");
        std::vector<ExprId> args;
        if (!at(")")) do {
          if (eat("MODEL")) (void)referencedName(NameCompletionKind::Relation);
          else { if (nameToken() && at("=>", 1)) { take(); take(); } args.push_back(expression()); }
        } while (eat(","));
        expect(")");
        return node(ExprKind::Call, {ns.range.begin, previous().range.end}, {},
                     {{"AI", false, ns.range},
                      {asciiUpper(fn.value), false, fn.range}}, std::move(args));
      }
    }
    if (current().kind != TokenKind::String && current().kind != TokenKind::BinaryLiteral) return 0;
    auto literal = googleSqlLiteralChunks();
    const auto kind = literal.kind == TokenKind::BinaryLiteral ? ExprKind::BinaryLiteral : ExprKind::String;
    return node(kind, literal.range, std::move(literal.value), {}, {});
  }
  if (context_.dialect != Dialect::SparkSql) return 0;
  const bool hive = context_.options.extension == SqlExtension::Hive;
  if (hive && at(".") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Number)
    fail("Hive numeric literals require a digit before the decimal point");
  if (at("X") && current().kind == TokenKind::Word && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].kind == TokenKind::String) {
    if (hive) fail("Hive does not accept the Spark X prefix on string literals");
    const auto start = take().range.begin;
    const auto text = std::string_view(current().value);
    if (text.find_first_not_of("0123456789abcdefABCDEF") != text.npos)
      fail("Spark binary literals require hexadecimal digits", DiagnosticCode::InvalidQueryShape);
    auto hex = asciiUpper(text);
    if (hex.size() % 2) hex.insert(hex.begin(), '0');
    const auto end = take().range.end; if (cstRecorder_ && end > start) cstRecorder_->recordSpan(cst::SyntaxKind::BinaryLiteralExpr, {start, end});
    return node(ExprKind::BinaryLiteral, {start, end}, std::move(hex), {}, {});
  }
  if ((at("STRUCT") || at("ROW")) && at("(", 1)) return warehouseStructConstructor();
  if (at(":") && context_.options.extension != SqlExtension::Hive) {
    const auto marker = take();
    if (marker.range.end != current().range.begin || (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier))
      fail("expected a parameter name after ':'");
    const auto parameter = take();
    return node(ExprKind::Parameter, {marker.range.begin, parameter.range.end}, ":" + parameter.value, {}, {});
  }
  if (at("ANY") && at("(", 1) && context_.options.extension == SqlExtension::DatabricksSql) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"ANY", false, tok.range}}, std::move(args));
  }
  if (at("ARRAY") && at("[", 1)) {
    const auto begin = take().range.begin; CstSpanGuard arrGuard(*this, cst::SyntaxKind::ArrayConstructorExpr, begin);
    take();
    std::vector<ExprId> elements;
    if (!at("]")) do {
      const auto id = expression();
      requireScalar(id);
      elements.push_back(id);
    } while (eat(","));
    expect("]");
    return node(ExprKind::ArrayConstructor, {begin, previous().range.end}, "ARRAY", {}, std::move(elements));
  }
  if (!at("ARRAY") || !at("(", 1)) return 0;
  const auto begin = take().range.begin;
  expect("(");
  std::vector<ExprId> elements;
  if (!at(")")) do {
    const auto id = expression();
    requireScalar(id);
    elements.push_back(id);
  } while (eat(","));
  expect(")"); if (cstRecorder_ && previous().range.end > begin) cstRecorder_->recordSpan(cst::SyntaxKind::ArrayConstructorExpr, {begin, previous().range.end});
  return node(ExprKind::ArrayConstructor, {begin, previous().range.end}, "ARRAY", {}, std::move(elements));
}

void WarehouseSqlParser::validateDialectStatement(const ModelStatement &statement) {
  if (context_.options.extension != SqlExtension::BigQuery) return;
  bool named = false, positional = false;
  const auto begin = std::lower_bound(tokens_.begin(), tokens_.end(), statement.origin.begin,
      [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
  for (auto token = begin; token != tokens_.end() && token->range.begin < statement.origin.end; ++token) {
    if (token->kind != TokenKind::Parameter) continue;
    named |= token->value.front() == '@';
    positional |= token->value == "?";
    if (!named || !positional) continue;
    context_.report(DiagnosticCode::InvalidQueryShape, token->range,
                    "BigQuery cannot mix named and positional parameters");
    throw ParseFailure{};
  }
}
} // namespace quesail::sql::compiler
