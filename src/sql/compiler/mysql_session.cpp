// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "frontends/frontends_mysql.hpp"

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
  if (context_.options.extension != SqlExtension::None) return false;
  if (eat("BINARY") || eat("BYTE") || eat("UNICODE") || eat("ASCII")) return true;
  if (eat("CHARSET") || (eat("CHARACTER") && eat("SET"))) {
    if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier ||
        current().kind == TokenKind::String)
      take();
    return true;
  }
  return false;
}

ExprId MySQLParser::specializedValue() {
  if (context_.options.extension == SqlExtension::None) {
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
    if (at("BINARY") && !at("(", 1)) {
      const auto tok = take();
      const auto operand = expression(precedence("UNARY"));
      return node({ExprKind::Unary, {tok.range.begin, previous().range.end}, "BINARY", {}, {operand}});
    }
  }
  return Parser::specializedValue();
}

std::optional<Statement> MySQLParser::extendedMySqlStatement() {
  if (context_.options.extension != SqlExtension::None) return std::nullopt;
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
  if (at("KILL") || at("ANALYZE") || at("OPTIMIZE") || at("FLUSH") ||
      ((at("CHECK") || at("REPAIR")) && at("TABLE", 1)) ||
      ((at("DESCRIBE") || at("DESC") || at("EXPLAIN")) && (at("EXTENDED", 1) || at("PARTITIONS", 1))))
    return consumeRest();
  if (at("ALTER") && (at("PROCEDURE", 1) || at("FUNCTION", 1) || at("DATABASE", 1)))
    return consumeRest();
  if (at("CREATE") || at("ALTER") || at("DROP")) {
    const std::size_t off = (at("CREATE") && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if ((at("LOGFILE", off) && at("GROUP", off + 1)) ||
        (at("RESOURCE", off) && at("GROUP", off + 1)) ||
        (at("SPATIAL", off) && at("REFERENCE", off + 1) && at("SYSTEM", off + 2)) ||
        at("SERVER", off) || at("EVENT", off))
      return consumeRest();
  }
  return std::nullopt;
}

} // namespace quesail::sql::compiler
