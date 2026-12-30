// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "frontends_mysql.hpp"
#include "../dialects/dialect_ast_parser.hpp"

namespace quesail::sql::compiler {

std::optional<ModelStatement> DorisParser::dorisExtendedStatement() {
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("TRUNCATE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("PARTITION", i)) return DialectAstParser::parseMaintenance(*this);
  }
  if (at("REFRESH") && at("MATERIALIZED", 1) && at("VIEW", 2))
    return DialectAstParser::parseMaintenance(*this);
  if (at("ANALYZE") || (at("ALTER") && at("SYSTEM", 1)))
    return DialectAstParser::parseMaintenance(*this);
  if (at("LOAD") && at("DATA", 1))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("DELETE") && at("FROM", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i) && !at("WHERE", i); ++i) {
      if (at("PARTITION", i) || at("PARTITIONS", i)) return DialectAstParser::parseExtendedInsert(*this);
      if (at("USING", i)) return DialectAstParser::parseDialectDelete(*this);
    }
  }
  if (at("SELECT") || at("WITH")) {
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i)
      if (at("TABLET", i) && at("(", i + 1)) return DialectAstParser::parseSession(*this);
  }
  if (at("KILL") || (at("BEGIN") && at("WITH", 1) && at("LABEL", 2)) || (at("SET") && at("PASSWORD", 1)) ||
      (at("SET") && at("CHARACTER", 1) && at("SET", 2)) ||
      (at("SET") && at("GLOBAL", 1) && at("TRANSACTION", 2)) ||
      (at("RENAME") && at("USER", 1)) ||
      (at("LOCK") && at("TABLES", 1)))
    return DialectAstParser::parseSession(*this);
  if (at("RECOVER") || at("ADMIN") ||
      ((at("PAUSE") || at("RESUME") || at("STOP")) &&
       (at("ROUTINE", 1) || at("SYNC", 1) || at("JOB", 1))) ||
      (at("CANCEL") && (at("LOAD", 1) || at("EXPORT", 1) || at("ALTER", 1) ||
                        at("BACKUP", 1) || at("RESTORE", 1) || at("COMPACTION", 1) || at("WARM", 1))) ||
      (at("CLEAN") && at("LABEL", 1)) ||
      (at("REFRESH") && (at("CATALOG", 1) || at("DATABASE", 1) || at("TABLE", 1) || at("LDAP", 1))))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("DESC") || at("DESCRIBE")) && at("FUNCTION", 1))
    return DialectAstParser::parseSession(*this);
  if (at("EXPLAIN") && cursor_ + 1 < tokens_.size()) {
    if (at("REPLACE", 1) ||
        (tokens_[cursor_ + 1].kind == TokenKind::Word &&
         !at("SELECT", 1) && !at("WITH", 1) && !at("INSERT", 1) && !at("UPDATE", 1) && !at("DELETE", 1) &&
         !at("VERBOSE", 1) && !at("ANALYZE", 1) && !at("TREE", 1) && !at("GRAPH", 1) && !at("PLAN", 1) &&
         !at("LOGICAL", 1) && !at("PHYSICAL", 1) && !at("PARSED", 1) && !at("OPTIMIZED", 1) &&
         !at("SHAPE", 1) && !at("MEMO", 1) && !at("REWRITES", 1) && !at("COST", 1) && !at("FORMAT", 1) &&
         (cursor_ + 2 >= tokens_.size() || at(";", 2) || tokens_[cursor_ + 2].kind == TokenKind::End)))
      return DialectAstParser::parseSession(*this);
  }
  if (at("UPDATE")) {
    bool sawSet = false;
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("SET", i)) sawSet = true;
      else if (sawSet && at("FROM", i)) return DialectAstParser::parseExtendedInsert(*this);
    }
  }
  if (((at("BACKUP") && (at("SNAPSHOT", 1) || (at("GLOBAL", 1) && at("SNAPSHOT", 2)))) ||
       (at("RESTORE") && at("SNAPSHOT", 1)) ||
       (at("EXPORT") && at("TABLE", 1)) ||
       (at("LOAD") && at("LABEL", 1))))
    return DialectAstParser::parseDataTransfer(*this);
  if (at("INSERT") && at("OVERWRITE", 1))
    return DialectAstParser::parseExtendedInsert(*this);
  if (at("INSERT") && at("INTO", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("WITH", i) && at("LABEL", i + 1)) ||
          (at("PARTITION", i) && at("(", i + 1)))
        return DialectAstParser::parseExtendedInsert(*this);
      if (at("VALUES", i) || at("SELECT", i)) break;
    }
  }
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("EXTERNAL", off) && (at("TABLE", off + 1) || at("RESOURCE", off + 1))) ||
        ((at("TEMPORARY", off) || at("TEMP", off)) && at("EXTERNAL", off + 1) && at("TABLE", off + 2)) ||
        at("CATALOG", off) || at("EVENT", off) ||
        (at("LOGFILE", off) && at("GROUP", off + 1)) ||
        (at("STORAGE", off) && (at("VAULT", off + 1) || at("POLICY", off + 1))) ||
        at("RESOURCE", off) ||
        (at("WORKLOAD", off) && (at("GROUP", off + 1) || at("POLICY", off + 1))) ||
        at("REPOSITORY", off) ||
        (at("READ", off) && at("ONLY", off + 1) && at("REPOSITORY", off + 2)) ||
        at("INSTANCE", off) ||
        at("JOB", off) || at("SYNC", off) ||
        (at("SYNC", off) && at("JOB", off + 1)) ||
        at("ENCRYPTKEY", off) || at("FILE", off) ||
        (at("ROW", off) && at("POLICY", off + 1)) ||
        at("SQL_BLOCK_RULE", off) || at("STAGE", off) ||
        at("TABLESPACE", off) || at("SERVER", off) || at("STATS", off) ||
        (at("TABLE", off) && at("STATS", off + 1)) ||
        at("ANALYZER", off) || at("TOKENIZER", off) || at("TOKEN_FILTER", off) ||
        at("USER", off) || at("ROLE", off) ||
        (at("COLOCATE", off) && at("GROUP", off + 1)) ||
        (at("ROUTINE", off) && at("LOAD", off + 1)) ||
        ((at("ALIAS", off) || at("GLOBAL", off) || at("TABLES", off) || at("AGGREGATE", off)) && at("FUNCTION", off + 1)) ||
        (at("GLOBAL", off) && at("ALIAS", off + 1) && at("FUNCTION", off + 2)) ||
        (at("GLOBAL", off) && at("AGGREGATE", off + 1) && at("FUNCTION", off + 2)) ||
        at("FUNCTION", off)) {
      if (create && (at("FUNCTION", off) || (cursor_ + off + 1 < tokens_.size() && at("FUNCTION", off + 1)))) {
        for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
          if (at("BEGIN", i)) return DialectAstParser::parseRoutineBlock(*this, false);
      }
      return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && ((at("MATERIALIZED", off) && at("VIEW", off + 1)) ||
                   (at("ASYNC", off) && at("MATERIALIZED", off + 1) && at("VIEW", off + 2)))) {
      for (std::size_t i = off + 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("REFRESH", i) && at("ASYNC", i + 1))
          fail("StarRocks async materialized view options are unavailable in Doris", DiagnosticCode::UnsupportedSyntax);
        if (at("BUILD", i) || (at("REFRESH", i) && !at("ASYNC", i + 1)) || at("KEY", i) || (at("ON", i) && at("SCHEDULE", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if ((create || alter || drop) && at("PROCEDURE", off)) {
      if (create) {
        for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
          if (at("BEGIN", i)) return DialectAstParser::parseRoutineBlock(*this, false);
      }
      return DialectAstParser::parseAdminDdl(*this);
    }
    if (drop && (at("TABLE", off) || at("DATABASE", off) || at("SCHEMA", off))) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("FORCE", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if ((create || alter) && at("VIEW", off)) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
        if (at("COMMENT", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (alter && (at("MATERIALIZED", 1) && at("VIEW", 2)))
      return DialectAstParser::parseAdminDdl(*this);
    if ((create || alter) && (at("DATABASE", off) || at("SCHEMA", off))) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("PROPERTIES", i) || at("RENAME", i) ||
            (at("SET", i) && (at("REPLICA", i + 1) || at("DATA", i + 1) || at("TRANSACTION", i + 1))))
          return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && at("TABLE", off)) {
      bool hasAggKey = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if ((at("AGGREGATE", i) && at("KEY", i + 1)) || (at("DISTRIBUTED", i) && at("BY", i + 1))) { hasAggKey = true; break; }
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("BITMAP_UNION", i) || at("HLL_UNION", i) || at("QUANTILE_UNION", i) || at("REPLACE_IF_NOT_NULL", i) ||
            (at("WITH", i) && at("ROLLUP", i + 1)) ||
            (at("PARTITION", i) && at("BY", i + 1) && (at("RANGE", i + 2) || at("LIST", i + 2) || at("(", i + 2))))
          return DialectAstParser::parseAdminDdl(*this);
        if (hasAggKey && (at("SUM", i) || at("MIN", i) || at("MAX", i) || at("REPLACE", i)) &&
            cursor_ + i + 1 < tokens_.size() &&
            (at("NULL", i + 1) || at("NOT", i + 1) || at("DEFAULT", i + 1) || at("COMMENT", i + 1) || at(",", i + 1) || at(")", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
    if (alter && at("TABLE", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if ((at("MODIFY", i) && (at("COMMENT", i + 1) || at("PARTITION", i + 1) || at("ENGINE", i + 1) || at("DISTRIBUTION", i + 1) ||
                                 (at("COLUMN", i + 1) && cursor_ + i + 3 < tokens_.size() && at("COMMENT", i + 3)))) ||
            ((at("ADD", i) || at("DROP", i) || at("REPLACE", i)) && (at("PARTITION", i + 1) || at("PARTITIONS", i + 1))) ||
            (at("RENAME", i) && (at("INDEX", i + 1) || at("PARTITION", i + 1) || at("ROLLUP", i + 1) ||
                                 (at("COLUMN", i + 1) && cursor_ + i + 3 < tokens_.size() && !at("TO", i + 3)))) ||
            (at("REPLACE", i) && at("WITH", i + 1) && at("TABLE", i + 2)) ||
            (at("CONVERT", i) && at("TO", i + 1)) ||
            (at("LOCK", i) && at("=", i + 1)) ||
            (at("ALGORITHM", i) && at("=", i + 1)) ||
            at("PROPERTIES", i) ||
            (at("ENABLE", i) && at("FEATURE", i + 1)) ||
            ((at("ADD", i) || at("DROP", i)) && at("ROLLUP", i + 1)) ||
            (at("SET", i) && at("(", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  if (at("SHOW")) {
    const bool dorisShow =
        at("LOAD", 1) || at("DATABASE", 1) || at("ALL", 1) || at("RELAYLOG", 1) || at("QUERY", 1) ||
        at("BUILTIN", 1) || at("FUNCTIONS", 1) || (at("FULL", 1) && at("FUNCTIONS", 2)) ||
        at("ANALYZE", 1) || at("COMPUTE", 1) || at("VIEWS", 1) || at("INDEX", 1) ||
        at("EVENTS", 1) || at("TRANSACTION", 1) ||
        (at("GLOBAL", 1) && (at("FUNCTIONS", 2) || (at("FULL", 2) && at("FUNCTIONS", 3)))) ||
        (at("STORAGE", 1) && at("VAULTS", 2)) ||
        (at("TABLE", 1) && (at("STATS", 2) || (cursor_ + 2 < tokens_.size() && tokens_[cursor_ + 2].kind == TokenKind::Number))) ||
        (at("ROUTINE", 1) && at("LOAD", 2)) ||
        at("ALTER", 1) || at("BACKENDS", 1) || at("FRONTENDS", 1) || at("BROKER", 1) ||
        at("TABLETS", 1) || at("PARTITIONS", 1) || at("CATALOGS", 1) ||
        (at("STORAGE", 1) && (at("VAULT", 2) || at("POLICY", 2))) ||
        at("RESOURCES", 1) ||
        (at("WORKLOAD", 1) && (at("GROUPS", 2) || at("POLICY", 2))) ||
        at("REPOSITORIES", 1) || at("SNAPSHOT", 1) || at("BACKUP", 1) || at("RESTORE", 1) ||
        at("EXPORT", 1) ||
        (at("STREAM", 1) && at("LOAD", 2)) ||
        (at("SYNC", 1) && at("JOB", 2)) ||
        at("PROC", 1) || at("PLUGINS", 1) || at("ROLES", 1) || at("GRANTS", 1) ||
        (at("DYNAMIC", 1) && at("PARTITION", 2)) ||
        at("DATA", 1) || at("TRASH", 1) || at("ENCRYPTKEYS", 1) || at("POLICY", 1) ||
        (at("ROW", 1) && at("POLICY", 2)) ||
        at("SQL_BLOCK_RULE", 1) || at("FILE", 1) || at("JOB", 1) || at("TASKS", 1) ||
        (at("CREATE", 1) && (at("CATALOG", 2) || at("REPOSITORY", 2) || at("LOAD", 2) ||
                             at("ROUTINE", 2) || at("FUNCTION", 2) || at("POLICY", 2)));
    if (dorisShow) return DialectAstParser::parseSession(*this);
  }
  return std::nullopt;
}

std::optional<ModelStatement> StarRocksParser::starRocksExtendedStatement() {
  if (at("GRANT") || at("REVOKE"))
    return DialectAstParser::parseGrantRevoke(*this);
  if (at("TRUNCATE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("PARTITION", i)) return DialectAstParser::parseMaintenance(*this);
  }
  if (at("BACKUP") && at("SNAPSHOT", 1)) return DialectAstParser::parseDataTransfer(*this);
  if (at("RESTORE") && at("SNAPSHOT", 1)) return DialectAstParser::parseDataTransfer(*this);
  if (at("INSERT") && at("OVERWRITE", 1)) return DialectAstParser::parseExtendedInsert(*this);
  if (at("DELETE") &&
      ((((at("COMPUTE", 1) && at("NODE", 2)) || at("BACKEND", 1)) && at("BLACKLIST", at("COMPUTE", 1) ? 3 : 2)) ||
       at("SQLBLACKLIST", 1)))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("SUBMIT") && at("TASK", 1)) ||
      (at("DROP") && at("TASK", 1)) ||
      (at("REFRESH") && ((at("EXTERNAL", 1) && at("TABLE", 2)) || at("CONNECTIONS", 1) || at("DICTIONARY", 1))) ||
      at("ADMIN") || at("CANCEL") || at("ANALYZE") ||
      ((at("PAUSE") || at("RESUME") || at("STOP")) && cursor_ + 1 < tokens_.size()))
    return DialectAstParser::parseMaintenance(*this);
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (create || alter || drop) {
    const std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("EXTERNAL", off) && (at("CATALOG", off + 1) || at("TABLE", off + 1))) ||
        at("CATALOG", off) ||
        (at("STORAGE", off) && at("VOLUME", off + 1)) ||
        (at("RESOURCE", off) && at("GROUP", off + 1)) ||
        at("RESOURCE", off) || at("REPOSITORY", off) || at("PIPE", off) || at("TASK", off) ||
        at("USER", off) || at("ROLE", off) || at("FUNCTION", off) || at("DICTIONARY", off) ||
        (at("ROW", off) && at("ACCESS", off + 1) && at("POLICY", off + 2)) ||
        (at("MASKING", off) && at("POLICY", off + 1)))
      return DialectAstParser::parseAdminDdl(*this);
    if (create && !nameCompletionProbe_ && at("MATERIALIZED", off) && at("VIEW", off + 1)) {
      for (std::size_t i = off + 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("PARTITION", i) && at("BY", i + 1) && at("(", i + 2))
          return DialectAstParser::parseAdminDdl(*this);
        if (at("DEFERRED", i) || at("IMMEDIATE", i)) {
          const bool afterBuild = i > off + 2 && at("BUILD", i - 1);
          const bool hasRefreshMode =
              at("ASYNC", i + 1) || at("MANUAL", i + 1) || at("SCHEDULE", i + 1) || at("ON_CHANGE", i + 1);
          const bool atStmtEnd =
              cursor_ + i + 1 >= tokens_.size() || at(";", i + 1) || tokens_[cursor_ + i + 1].kind == TokenKind::End;
          if (afterBuild || (!hasRefreshMode && !atStmtEnd))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
    if (drop && (at("TABLE", off) || ((at("TEMP", off) || at("TEMPORARY", off)) && at("TABLE", off + 1)))) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("FORCE", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (alter && at("TABLE", 1)) {
      for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if ((at("TO", i) && i >= 4 && at("ADD", i - 4)) || (at("PARTITION", i) && at("BY", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && at("VIEW", off)) {
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i) && !at("AS", i); ++i)
        if (at("SECURITY", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if (create && at("TABLE", off)) {
      bool hasAggKey = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("AGGREGATE", i) && at("KEY", i + 1)) { hasAggKey = true; break; }
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("ROLLUP", i) && at("(", i + 1))
          return DialectAstParser::parseAdminDdl(*this);
        if (at("PARTITION", i) && at("BY", i + 1))
          return DialectAstParser::parseAdminDdl(*this);
        if (at("HLL_UNION", i) || at("BITMAP_UNION", i) || at("PERCENTILE_UNION", i) ||
            at("REPLACE_IF_NOT_NULL", i) || at("HLL", i) || at("BITMAP", i))
          return DialectAstParser::parseAdminDdl(*this);
        if ((hasAggKey || (at("SUM", i) && at("DEFAULT", i + 1))) &&
            (at("REPLACE", i) || at("MIN", i) || at("MAX", i) || at("SUM", i)) &&
            cursor_ + i + 1 < tokens_.size() &&
            (at("NULL", i + 1) || at("NOT", i + 1) || at("DEFAULT", i + 1) || at("COMMENT", i + 1) || at(",", i + 1) || at(")", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  if (at("SHOW")) {
    const bool srShow =
        at("CATALOGS", 1) ||
        (at("STORAGE", 1) && at("VOLUMES", 2)) ||
        (at("RESOURCE", 1) && at("GROUPS", 2)) ||
        (at("COMPUTE", 1) && at("NODES", 2)) ||
        at("BACKENDS", 1) || at("FRONTENDS", 1) || at("PIPES", 1) ||
        (at("ROUTINE", 1) && at("LOAD", 2)) ||
        at("PARTITIONS", 1) || at("TABLETS", 1) || at("PROC", 1) || at("GRANTS", 1) ||
        at("ROLES", 1) ||
        (at("CREATE", 1) && (at("CATALOG", 2) || at("PIPE", 2) || at("FUNCTION", 2))) ||
        (at("RUNNING", 1) && at("QUERIES", 2)) ||
        at("TASKS", 1) || at("DATA", 1) || at("ALTER", 1) || at("LOAD", 1) ||
        at("BROKER", 1) || at("REPOSITORIES", 1) || at("BACKUP", 1) || at("RESTORE", 1);
    if (srShow) return DialectAstParser::parseSession(*this);
  }
  return std::nullopt;
}

ExprId StarRocksParser::specializedValue() {
  if (at("TIME_SLICE") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    while (!at(")") && current().kind != TokenKind::End) {
      if ((at("CEIL") || at("FLOOR")) && (at(",", 1) || at(")", 1))) {
        const auto m = take();
        args.push_back(node(ExprKind::String, m.range, asciiUpper(m.value), {}, {}));
      } else if (at("INTERVAL")) {
        const auto b = current().range.begin;
        std::string txt;
        int depth = 0;
        while (current().kind != TokenKind::End && !(depth == 0 && (at(",") || at(")")))) {
          if (at("(")) ++depth;
          else if (at(")") && depth > 0) --depth;
          if (!txt.empty()) txt.push_back(' ');
          txt += take().value;
        }
        args.push_back(node(ExprKind::String, {b, previous().range.end}, std::move(txt), {}, {}));
      } else {
        args.push_back(expression());
      }
      if (!eat(",")) break;
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"TIME_SLICE", false, tok.range}}, std::move(args));
  }
  if ((at("REGEXP") || at("LIKE")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if (at("MAP") && at("{", 1)) {
    const auto tok = take();
    expect("{");
    std::vector<ExprId> args;
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("{")) ++depth;
      else if (at("}")) { if (--depth == 0) break; }
      take();
    }
    expect("}");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"MAP", false, tok.range}}, std::move(args));
  }
  return MySQLParser::specializedValue();
}

ExprId StarRocksParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (at("[")) {
    if (++depth >= context_.options.limits.nesting)
      fail("StarRocks subscript nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = astExpr(base).origin.begin;
    take();
    const auto key = expression();
    requireScalar(key);
    expect("]");
    base = node(ExprKind::Subscript, {begin, previous().range.end},
                 std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, key});
  }
  return base;
}

std::pair<std::string, int> StarRocksParser::binaryOperator() const {
  if (at("->") || at("->>")) return {current().value, 85};
  return OlapParser::binaryOperator();
}

bool StarRocksParser::dialectRowSourceAhead() const {
  return (at("TABLE") && at("(", 1) && (at("UNNEST", 2) || at("GENERATE_SERIES", 2))) ||
         ((at("UNNEST") || at("GENERATE_SERIES") || at("FILES")) && at("(", 1)) ||
         (at("LATERAL") && at("UNNEST", 1) && at("(", 2));
}

bool DorisParser::dialectRowSourceAhead() const {
  return (at("GENERATE_SERIES") || at("TABLE_FUNC") || at("FRONTENDS") || at("BACKENDS") ||
          at("CATALOGS") || at("JOBS") || at("TASKS") || at("QUERIES") || at("ACTIVE_QUERIES") ||
          at("S3") || at("HDFS") || at("LOCAL") || at("HTTP") || at("NUMBERS") || at("ICEBERG_META")) &&
         at("(", 1);
}

ModelTable DorisParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::TableSourceNode, current().range.begin);
  ModelTable source;
  const auto begin = current().range.begin;
  const auto fn = take();
  setTableName(source, context_.dialect, {{asciiUpper(fn.value), false, fn.range}});
  expect("(");
  int depth = 1;
  while (depth > 0 && current().kind != TokenKind::End) {
    if (at("(")) ++depth;
    else if (at(")")) { if (--depth == 0) break; }
    take();
  }
  expect(")");
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  if (!source.alias.empty() && eat("(")) {
    do { const auto ca = namePart(true); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, ca.text, ca.quoted)); source.columnAliasOrigins.push_back(ca.range); } while (eat(","));
    expect(")");
  }
  source.sourceRange = {begin, previous().range.end};
  return source;
}

void DorisParser::queryOutputTail(ModelStatement &) {
  if (!at("INTO")) return;
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::IntoClause, current().range.begin);
  take();
  while (current().kind != TokenKind::End && !at(";")) take();
}

ExprId DorisParser::dorisExtendedValue() {
  if (at("TIME_SLICE") && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    while (!at(")") && current().kind != TokenKind::End) {
      if ((at("CEIL") || at("FLOOR")) && (at(",", 1) || at(")", 1))) {
        const auto m = take();
        args.push_back(node(ExprKind::String, m.range, asciiUpper(m.value), {}, {}));
      } else if (at("INTERVAL")) {
        const auto b = current().range.begin;
        std::string txt;
        int depth = 0;
        while (current().kind != TokenKind::End && !(depth == 0 && (at(",") || at(")")))) {
          if (at("(")) ++depth;
          else if (at(")") && depth > 0) --depth;
          if (!txt.empty()) txt.push_back(' ');
          txt += take().value;
        }
        args.push_back(node(ExprKind::String, {b, previous().range.end}, std::move(txt), {}, {}));
      } else {
        args.push_back(expression());
      }
      if (!eat(",")) break;
    }
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{"TIME_SLICE", false, tok.range}}, std::move(args));
  }
  if ((at("REGEXP") || at("LIKE")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do { args.push_back(expression()); } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  if ((at("AES_ENCRYPT") || at("AES_DECRYPT") || at("SM4_ENCRYPT") || at("SM4_DECRYPT")) && at("(", 1)) {
    const auto tok = take();
    expect("(");
    std::vector<ExprId> args;
    if (!at(")")) do {
      if (eat("KEY")) {
        auto k = namePart(true);
        args.push_back(node(ExprKind::String, k.range, k.text, {}, {}));
      } else {
        args.push_back(expression());
      }
    } while (eat(","));
    expect(")");
    return node(ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                 {{asciiUpper(tok.value), false, tok.range}}, std::move(args));
  }
  return 0;
}

ExprId DorisParser::dialectPredicate(ExprId left, int) {
  const bool isMatch = [&](std::size_t off) {
    return at("MATCH", off) || at("MATCH_ANY", off) || at("MATCH_ALL", off) ||
           at("MATCH_PHRASE", off) || at("MATCH_PHRASE_PREFIX", off) ||
           at("MATCH_PHRASE_EDGE", off) || at("MATCH_REGEXP", off);
  }(at("NOT") ? 1 : 0);
  if (!isMatch) return 0;
  if (!at("NOT")) {
    const auto &next = cursor_ + 1 < tokens_.size() ? tokens_[cursor_ + 1] : Token{TokenKind::End, {}, {}};
    if (next.kind == TokenKind::End || at(";", 1) || at(",", 1) || at(")", 1) ||
        at("FROM", 1) || at("WHERE", 1) || at("GROUP", 1) || at("ORDER", 1) ||
        at("HAVING", 1) || at("LIMIT", 1) || at("UNION", 1) || at("EXCEPT", 1) || at("INTERSECT", 1))
      return 0;
  }
  const auto begin = astExpr(left).origin.begin;
  const bool negated = eat("NOT");
  const auto op = (negated ? "NOT " : "") + asciiUpper(take().value);
  const auto rhs = expression(60);
  if (eat("USING")) {
    expect("ANALYZER");
    if (current().kind == TokenKind::String || current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) take();
  }
  return node(ExprKind::Binary, {begin, previous().range.end}, op, {}, {left, rhs});
}

ModelTable StarRocksParser::dialectRowSource() {
  CstSpanGuard clauseGuard(*this, cst::SyntaxKind::TableSourceNode, current().range.begin);
  ModelTable source;
  const auto begin = current().range.begin;
  if (eat("LATERAL")) source.sourceLateralKeyword = true;
  if (at("TABLE") && at("(", 1)) {
    take();
    expect("(");
    const auto fn = take();
    setTableName(source, context_.dialect, {{asciiUpper(fn.value), false, fn.range}});
    if (eat("(")) {
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
    }
    expect(")");
  } else {
    const auto fn = take();
    setTableName(source, context_.dialect, {{asciiUpper(fn.value), false, fn.range}});
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) { if (--depth == 0) break; }
      take();
    }
    expect(")");
  }
  if (auto a = alias(true)) setTableAlias(source, context_.dialect, *a);
  if (!source.alias.empty() && eat("(")) {
    do { const auto ca = namePart(true); source.columnAliases.push_back(canonicalIdentifier(context_.dialect, ca.text, ca.quoted)); source.columnAliasOrigins.push_back(ca.range); } while (eat(","));
    expect(")");
  }
  source.sourceRange = {begin, previous().range.end};
  return source;
}

} // namespace quesail::sql::compiler
