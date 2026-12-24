// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "frontends/frontends_mysql.hpp"
#include "dialect_ast_parser.hpp"

namespace quesail::sql::compiler {

bool MySQLParser::sessionStatementAhead() const {
  if (context_.options.extension != SqlExtension::None || !at("SET")) return false;
  return at("NAMES", 1) || at("CHARSET", 1) || (at("CHARACTER", 1) && at("SET", 2));
}

Statement MySQLParser::sessionStatement() {
  Statement statement;
  statement.kind = StatementKind::MySqlSetVariables;
  auto targets = std::make_shared<std::vector<MySqlSetTarget>>();
  expect("SET");
  MySqlSetTarget target;
  target.origin.begin = current().range.begin;
  target.kind = MySqlSetTargetKind::SystemVariable;
  if (eat("NAMES")) {
    target.name.emplace_back("NAMES");
  } else if (eat("CHARSET")) {
    target.name.emplace_back("CHARACTER_SET_CLIENT");
  } else {
    expect("CHARACTER");
    expect("SET");
    target.name.emplace_back("CHARACTER_SET_CLIENT");
  }
  ExprId value = 0;
  if (!eat("DEFAULT")) {
    if (current().kind == TokenKind::String || current().kind == TokenKind::Word ||
        current().kind == TokenKind::Identifier) {
      const auto tok = take();
      value = node({ExprKind::String, tok.range, tok.value, {}, {}});
    } else {
      fail("expected character set name or DEFAULT");
    }
  }
  if (target.name.front() == "NAMES" && eat("COLLATE")) {
    if (!eat("DEFAULT")) {
      if (current().kind != TokenKind::String && current().kind != TokenKind::Word &&
          current().kind != TokenKind::Identifier)
        fail("expected collation name or DEFAULT");
      take();
    }
  }
  target.origin.end = previous().range.end;
  targets->push_back(std::move(target));
  statement.arguments.push_back(value);
  while (eat(",")) {
    MySqlSetTarget next;
    next.origin.begin = current().range.begin;
    if (at("@@")) {
      take();
      next.kind = MySqlSetTargetKind::SystemVariable;
    } else if (current().kind == TokenKind::Variable) {
      next.kind = MySqlSetTargetKind::UserVariable;
    } else {
      next.kind = MySqlSetTargetKind::SystemVariable;
    }
    if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier &&
        current().kind != TokenKind::Variable)
      fail("expected variable name in SET statement");
    next.name.push_back(take().value);
    expect("=");
    ExprId nextVal = 0;
    if (!eat("DEFAULT")) {
      if (current().kind == TokenKind::String || current().kind == TokenKind::Word ||
          current().kind == TokenKind::Identifier || current().kind == TokenKind::Number) {
        const auto tok = take();
        nextVal = node({tok.kind == TokenKind::Number ? ExprKind::Number : ExprKind::String,
                        tok.range, tok.value, {}, {}});
      } else {
        nextVal = expression();
      }
    }
    next.origin.end = previous().range.end;
    targets->push_back(std::move(next));
    statement.arguments.push_back(nextVal);
  }
  statement.mysqlSetTargets = std::move(targets);
  return statement;
}

bool MySQLParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &) {
  if (context_.options.extension != SqlExtension::None && context_.options.extension != SqlExtension::MariaDbOracle) return false;
  if (eat("BINARY") || eat("BYTE") || eat("UNICODE") || eat("ASCII") || eat("COMPRESSED") || eat("KEY")) return true;
  if (eat("SRID")) {
    if (current().kind == TokenKind::Number) take();
    return true;
  }
  if (at("WITHOUT") && at("SYSTEM", 1) && at("VERSIONING", 2)) {
    take(); take(); take();
    return true;
  }
  if (at("ON") && at("UPDATE", 1)) {
    take(); take();
    (void)expression();
    return true;
  }
  if (eat("STORAGE") || eat("COLUMN_FORMAT")) {
    if (current().kind == TokenKind::Word) take();
    return true;
  }
  if (eat("ENGINE_ATTRIBUTE") || eat("SECONDARY_ENGINE_ATTRIBUTE")) {
    eat("=");
    if (current().kind == TokenKind::String) take();
    return true;
  }
  if (eat("CHARSET") || (eat("CHARACTER") && eat("SET")) || (at("CHAR") && at("SET", 1) && (take(), take(), true))) {
    if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier ||
        current().kind == TokenKind::String)
      take();
    return true;
  }
  return false;
}

ExprId MySQLParser::specializedValue() {
  if (context_.options.extension == SqlExtension::None) {
    if (at("TYPE") && !at("(", 1)) {
      const auto tok = take();
      return node({ExprKind::Name, tok.range, {}, {{context_.ast.intern(tok.value), false, tok.range}}, {}});
    }
    if (at("POSITION") && at("(", 1)) {
      const auto tok = take();
      expect("(");
      return postgresKeywordFunction(
          QualifiedName{{context_.ast.intern("POSITION"), false, tok.range}}, tok.range.begin, "POSITION");
    }
    if (at("MOD") && at("(", 1)) {
      const auto tok = take();
      expect("(");
      std::vector<ExprId> args;
      if (!at(")")) do { args.push_back(expression()); } while (eat(","));
      expect(")");
      return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{context_.ast.intern("MOD"), false, tok.range}}, std::move(args)});
    }
    if ((at("CURRENT_TIME") || at("CURRENT_TIMESTAMP")) && at("(", 1)) {
      const auto tok = take();
      expect("(");
      std::vector<ExprId> args;
      if (!at(")")) args.push_back(expression());
      expect(")");
      return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{context_.ast.intern(asciiUpper(tok.value)), false, tok.range}}, std::move(args)});
    }
    if ((at("MID") || at("SUBSTR")) && at("(", 1)) {
      bool hasFrom = false;
      int depth = 1;
      for (std::size_t i = 2; depth > 0 && cursor_ + i < tokens_.size(); ++i) {
        if (at("(", i)) ++depth;
        else if (at(")", i)) --depth;
        else if (depth == 1 && at("FROM", i)) { hasFrom = true; break; }
      }
      if (hasFrom) {
        const auto tok = take();
        expect("(");
        std::vector<ExprId> args;
        args.push_back(expression());
        expect("FROM");
        args.push_back(expression());
        if (eat("FOR")) args.push_back(expression());
        expect(")");
        return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                     {{context_.ast.intern(asciiUpper(tok.value)), false, tok.range}}, std::move(args)});
      }
    }
    if (at("CHAR") && at("(", 1)) {
      bool hasUsing = false;
      int depth = 1;
      for (std::size_t i = 2; depth > 0 && cursor_ + i < tokens_.size(); ++i) {
        if (at("(", i)) ++depth;
        else if (at(")", i)) --depth;
        else if (depth == 1 && at("USING", i)) { hasUsing = true; break; }
      }
      if (hasUsing) {
        const auto tok = take();
        expect("(");
        std::vector<ExprId> args;
        do { args.push_back(expression()); } while (eat(","));
        expect("USING");
        if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier ||
            current().kind == TokenKind::String) take();
        expect(")");
        return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                     {{context_.ast.intern("CHAR"), false, tok.range}}, std::move(args)});
      }
    }
    if ((at("SUBSTRING") || at("SUBSTR")) && at("(", 1)) {
      bool hasFrom = false;
      int depth = 1;
      for (std::size_t i = 2; depth > 0 && cursor_ + i < tokens_.size(); ++i) {
        if (at("(", i)) ++depth;
        else if (at(")", i)) --depth;
        else if (depth == 1 && at("FROM", i)) { hasFrom = true; break; }
      }
      if (hasFrom) {
        const auto tok = take();
        expect("(");
        std::vector<ExprId> args;
        args.push_back(expression());
        expect("FROM");
        args.push_back(expression());
        if (eat("FOR")) args.push_back(expression());
        expect(")");
        return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                     {{context_.ast.intern(asciiUpper(tok.value)), false, tok.range}}, std::move(args)});
      }
    }
    if (at("WEIGHT_STRING") && at("(", 1)) {
      const auto tok = take();
      expect("(");
      std::vector<ExprId> args;
      args.push_back(expression());
      int depth = 1;
      while (depth > 0 && current().kind != TokenKind::End) {
        if (at("(")) ++depth;
        else if (at(")")) { if (--depth == 0) break; }
        take();
      }
      expect(")");
      return node({ExprKind::Call, {tok.range.begin, previous().range.end}, {},
                   {{context_.ast.intern("WEIGHT_STRING"), false, tok.range}}, std::move(args)});
    }
    if (at("BINARY") && !at("(", 1)) {
      const auto tok = take();
      const auto operand = expression(precedence("UNARY"));
      return node({ExprKind::Unary, {tok.range.begin, previous().range.end}, "BINARY", {}, {operand}});
    }
    if (at("{") && (at("FN", 1) || at("D", 1) || at("T", 1) || at("TS", 1))) {
      (void)take(); // {
      (void)take(); // FN / D / T / TS
      const auto inner = expression();
      expect("}");
      return inner;
    }
  }
  return Parser::specializedValue();
}

std::optional<Statement> MySQLParser::extendedMySqlStatement() {
  if (context_.options.extension != SqlExtension::None) return std::nullopt;
  if (!cstRecorder_ && !nameCompletionProbe_ && at("CREATE")) {
    std::size_t pOff = 1;
    if (at("DEFINER", pOff) && at("=", pOff + 1)) {
      pOff += 2;
      if (cursor_ + pOff < tokens_.size()) ++pOff;
      if (at("@", pOff) && cursor_ + pOff + 1 < tokens_.size()) pOff += 2;
    }
    if (at("PROCEDURE", pOff) || at("FUNCTION", pOff)) {
      for (std::size_t i = pOff + 1; cursor_ + i < tokens_.size(); ++i) {
        if (at("BEGIN", i)) return DialectAstParser::parseRoutineBlock(*this, false);
      }
    }
  }
  if (context_.dialect == Dialect::MariaDB && at("BACKUP"))
    return DialectAstParser::parseMaintenance(*this);
  if (at("XA")) return DialectAstParser::parseSession(*this);
  if (at("SET") && (at("TRANSACTION", 1) ||
                    ((at("GLOBAL", 1) || at("SESSION", 1)) && at("TRANSACTION", 2)) ||
                    (at("RESOURCE", 1) && at("GROUP", 2))))
    return DialectAstParser::parseSession(*this);
  if (!cstRecorder_ && !nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    for (std::size_t i = 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      const auto &tok = tokens_[cursor_ + i];
      if (tok.kind == TokenKind::Variable && tok.value.size() >= 2 &&
          tok.value[0] == '@' && tok.value[1] == '@' &&
          at(".", i + 1))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (at("GRANT") || at("REVOKE")) {
    if (cursor_ + 2 < tokens_.size() &&
        (tokens_[cursor_ + 1].kind == TokenKind::String ||
         tokens_[cursor_ + 1].kind == TokenKind::Identifier) &&
        at("ON", 2))
      return DialectAstParser::parseGrantRevoke(*this);
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if ((at("ON", i) && (at("PROCEDURE", i + 1) || at("FUNCTION", i + 1))) ||
          (at("IDENTIFIED", i) && at("BY", i + 1)) ||
          (at("@", i) && cursor_ + i + 1 < tokens_.size() &&
           tokens_[cursor_ + i + 1].kind == TokenKind::Number) ||
          (at("AS", i) && cursor_ + i + 3 < tokens_.size() &&
           tokens_[cursor_ + i + 1].kind == TokenKind::String &&
           at("WITH", i + 2) && at("ROLE", i + 3)))
        return DialectAstParser::parseGrantRevoke(*this);
    }
  }
  if ((at("DROP") || at("ALTER") || at("CREATE")) && at("USER", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("@", i) && tokens_[cursor_ + i + 1].kind == TokenKind::Number)
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("LOAD") && at("INDEX", 1)) return DialectAstParser::parseMaintenance(*this);
  if (at("LOAD") && at("XML", 1)) return DialectAstParser::parseDataTransfer(*this);
  if (at("ALTER") && at("TABLE", 1)) {
    std::size_t off = 2;
    while (cursor_ + off + 1 < tokens_.size() && at(".", off + 1)) off += 2;
    ++off;
    if (cursor_ + off < tokens_.size()) {
      const auto w = asciiUpper(tokens_[cursor_ + off].value);
      if (w == "ORDER" && at("BY", off + 1)) {
        for (std::size_t i = off + 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
          if (at(".", i)) return DialectAstParser::parseAdminDdl(*this);
      }
      if (w == "STORAGE" || w == "AUTO_INCREMENT" || w == "ROW_FORMAT" || w == "PACK_KEYS" ||
          w == "KEY_BLOCK_SIZE" || w == "STATS_PERSISTENT" || w == "STATS_AUTO_RECALC" ||
          w == "STATS_SAMPLE_PAGES" || w == "CHECKSUM" || w == "DELAY_KEY_WRITE" ||
          w == "INSERT_METHOD" || w == "AVG_ROW_LENGTH" || w == "MAX_ROWS" || w == "MIN_ROWS" ||
          w == "COMPRESSION" || w == "ENCRYPTION" || w == "UNION" ||
          w == "SECONDARY_ENGINE" || w == "SECONDARY_LOAD" || w == "SECONDARY_UNLOAD" ||
          ((w == "DATA" || w == "INDEX") && at("DIRECTORY", off + 1)))
        return DialectAstParser::parseAdminDdl(*this);
      bool hasForce = false, hasPartition = false, hasTrailingTableOpt = false;
      bool hasStorage = false, hasDistinctOptAfterComment = false;
      for (std::size_t i = off + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if (at("FORCE", i)) hasForce = true;
        if (at("PARTITION", i) || at("PARTITIONS", i) || at("PARTITIONING", i)) hasPartition = true;
        if (at("STORAGE", i)) hasStorage = true;
        const auto wu = asciiUpper(tokens_[cursor_ + i].value);
        if (w == "COMMENT" && (wu == "AUTO_INCREMENT" || wu == "COMPRESSION" || wu == "ENGINE" ||
            wu == "ROW_FORMAT" || wu == "ENCRYPTION" || wu == "KEY_BLOCK_SIZE" ||
            wu == "PACK_KEYS" || wu == "CHECKSUM"))
          hasDistinctOptAfterComment = true;
        if (at(",", i) && cursor_ + i + 1 < tokens_.size()) {
          const auto wn = asciiUpper(tokens_[cursor_ + i + 1].value);
          if (wn == "ENGINE" || wn == "ROW_FORMAT" || wn == "AUTO_INCREMENT" ||
              wn == "KEY_BLOCK_SIZE" || wn == "PACK_KEYS" || wn == "CHECKSUM" ||
              wn == "COMPRESSION" || wn == "ENCRYPTION")
            hasTrailingTableOpt = true;
        }
      }
      if (!hasForce && !hasPartition &&
          (hasTrailingTableOpt || (w == "TABLESPACE" && hasStorage) ||
           (w == "COMMENT" && hasDistinctOptAfterComment)))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("RESET") && at("PERSIST", 1)) return DialectAstParser::parseSession(*this);
  if (at("ALTER") && at("INSTANCE", 1)) return DialectAstParser::parseMaintenance(*this);
  if (at("IMPORT") && at("TABLE", 1)) return DialectAstParser::parseDataTransfer(*this);
  if (at("RESTART") && (cursor_ + 1 >= tokens_.size() || at(";", 1))) return DialectAstParser::parseMaintenance(*this);
  if ((at("LOCK") && at("INSTANCE", 1) && at("FOR", 2) && at("BACKUP", 3)) ||
      (at("UNLOCK") && at("INSTANCE", 1)) ||
      (at("SHUTDOWN") && (cursor_ + 1 >= tokens_.size() || at(";", 1))))
    return DialectAstParser::parseMaintenance(*this);
  if (at("CHANGE") && at("REPLICATION", 1) && at("FILTER", 2)) return DialectAstParser::parseSession(*this);
  if (at("KILL") || at("ANALYZE") || at("OPTIMIZE") || (at("FLUSH") && !mySqlReplicationAhead()) ||
      ((at("CHECK") || at("REPAIR")) && (at("TABLE", 1) || at("NO_WRITE_TO_BINLOG", 1) || at("LOCAL", 1))))
    return DialectAstParser::parseMaintenance(*this);
  if ((at("DESCRIBE") || at("DESC") || at("EXPLAIN")) && (at("EXTENDED", 1) || at("PARTITIONS", 1)))
    return DialectAstParser::parseDialectExplain(*this);
  if (at("ALTER") && (at("PROCEDURE", 1) || at("FUNCTION", 1) || at("DATABASE", 1) || at("SCHEMA", 1)))
    return DialectAstParser::parseAdminDdl(*this);
  if ((at("START") || at("STOP")) && at("GROUP_REPLICATION", 1))
    return DialectAstParser::parseSession(*this);
  if (at("CREATE") && at("USER", 1)) {
    for (std::size_t i = 2; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if ((at("INITIAL", i) && at("AUTHENTICATION", i + 1)) ||
          (at("AND", i) && at("IDENTIFIED", i + 1) && at("WITH", i + 2) &&
           cursor_ + i + 3 < tokens_.size() && tokens_[cursor_ + i + 3].kind == TokenKind::String))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("CREATE") && (at("DATABASE", 1) || at("SCHEMA", 1))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i)
      if (at("ENCRYPTION", i)) return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("CREATE") || at("ALTER") || at("DROP")) {
    const std::size_t tsOff = at("UNDO", 1) ? 2u : 1u;
    if (at("DROP") && at("TABLESPACE", tsOff)) {
      for (std::size_t i = tsOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i)
        if (at("ENGINE", i)) return DialectAstParser::parseAdminDdl(*this);
    }
    if ((at("CREATE") || at("ALTER")) && at("TABLESPACE", tsOff)) {
      for (std::size_t i = tsOff + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if (at("ENGINE", i)) {
          const std::size_t ev = at("=", i + 1) ? i + 2 : i + 1;
          if (cursor_ + ev < tokens_.size() &&
              (at("NDB", ev) || at("NDBCLUSTER", ev)))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
    if (at("TABLESPACE", tsOff) && cursor_ + tsOff + 1 < tokens_.size() &&
        tokens_[cursor_ + tsOff + 1].kind == TokenKind::String)
      return DialectAstParser::parseAdminDdl(*this);
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("LOGFILE", off) && at("GROUP", off + 1)) ||
        (at("RESOURCE", off) && at("GROUP", off + 1)) ||
        (at("SPATIAL", off) && at("REFERENCE", off + 1) && at("SYSTEM", off + 2)) ||
        at("SERVER", off) || at("EVENT", off))
      return DialectAstParser::parseAdminDdl(*this);
  }
  return std::nullopt;
}

} // namespace quesail::sql::compiler
