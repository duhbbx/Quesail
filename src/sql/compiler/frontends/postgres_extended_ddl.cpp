// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "frontends_postgres.hpp"
#include "../dialects/dialect_ast_parser.hpp"
#include "quesail/sql/compiler/dialect_routine_traits.hpp"

namespace quesail::sql::compiler {

std::optional<ModelStatement> PostgreSQLParser::extendedDdlStatement() {
  if (!nameCompletionProbe_ && at("CREATE") &&
      dialectRoutineTraits({context_.dialect, context_.options.extension}).supportsPostgresExternalRoutine) {
    const std::size_t rOff = (at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
    if (at("FUNCTION", rOff) || at("PROCEDURE", rOff)) {
      for (std::size_t i = rOff + 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
        if ((cursor_ + i + 2 < tokens_.size() && at("TRANSFORM", i) && at("FOR", i + 1) && at("TYPE", i + 2)) ||
            (cursor_ + i + 1 < tokens_.size() && at("BEGIN", i) && at("ATOMIC", i + 1)) ||
            (at("LANGUAGE", i) && cursor_ + i + 1 < tokens_.size()) ||
            (at("AS", i) && cursor_ + i + 1 < tokens_.size() && tokens_[cursor_ + i + 1].kind == TokenKind::String))
          return DialectAstParser::parseRoutineBlock(*this, false);
      }
    }
  }
  if (!nameCompletionProbe_ && context_.options.extension != SqlExtension::AuroraDsql &&
      at("CREATE") && at("TYPE", 1)) {
    std::size_t tOff = 2;
    while (cursor_ + tOff + 1 < tokens_.size() && at(".", tOff + 1)) tOff += 2;
    ++tOff;
    if (at("AS", tOff) && cursor_ + tOff + 1 < tokens_.size() && at("RANGE", tOff + 1))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (context_.options.extension != SqlExtension::None &&
      context_.options.extension != SqlExtension::OpenGauss)
    return std::nullopt;
  if (context_.options.extension == SqlExtension::OpenGauss && at("SET") &&
      (at("ROLE", 1) || (at("SESSION", 1) && at("AUTHORIZATION", 2)))) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("PASSWORD", i)) return DialectAstParser::parseSession(*this);
    }
  }
  if (!nameCompletionProbe_ && (at("SELECT") || at("WITH"))) {
    int pDepth = 0;
    bool seenFrom = false;
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pDepth;
      else if (at(")", i) && pDepth > 0) --pDepth;
      else if (pDepth == 0) {
        if (at("FROM", i)) seenFrom = true;
        else if (!seenFrom && at("INTO", i) &&
                 (at("TABLE", i + 1) ||
                  ((at("TEMP", i + 1) || at("TEMPORARY", i + 1) || at("UNLOGGED", i + 1)) &&
                   cursor_ + i + 2 < tokens_.size() && at("TABLE", i + 2))))
          return DialectAstParser::parseSession(*this);
      }
      if (((at("XMLSERIALIZE", i) || at("JSON_SERIALIZE", i) || at("JSON_SCALAR", i) || at("JSON", i) ||
            at("CURRENT_TIME", i) || at("LOCALTIME", i) || at("LOCALTIMESTAMP", i)) && at("(", i + 1)) ||
          (at("ILIKE", i) && (at("ANY", i + 1) || at("ALL", i + 1)) && at("(", i + 2)))
        return DialectAstParser::parseSession(*this);
    }
  }
  if (at("TRUNCATE")) {
    for (std::size_t i = 1; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("ONLY", i) && at("(", i + 1))
        return DialectAstParser::parseMaintenance(*this);
    }
  }
  if (at("ALTER") && at("MATERIALIZED", 1) && at("VIEW", 2) && at("ALL", 3) &&
      at("IN", 4) && at("TABLESPACE", 5))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("SECURITY") && at("LABEL", 1)) return DialectAstParser::parseAdminDdl(*this);
  if (at("DISCARD") && (at("ALL", 1) || at("PLANS", 1) || at("SEQUENCES", 1) ||
                        at("TEMP", 1) || at("TEMPORARY", 1)))
    return DialectAstParser::parseSession(*this);
  if (at("PREPARE") && at("TRANSACTION", 1))
    return DialectAstParser::parseSession(*this);
  if ((at("COMMIT") || at("ROLLBACK")) && at("PREPARED", 1))
    return DialectAstParser::parseSession(*this);
  if (at("SET") && at("SESSION", 1) && at("CHARACTERISTICS", 2) &&
      at("AS", 3) && at("TRANSACTION", 4))
    return DialectAstParser::parseSession(*this);
  if (at("COPY")) {
    int pDepth = 0;
    for (std::size_t i = 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("(", i)) ++pDepth;
      else if (at(")", i) && pDepth > 0) --pDepth;
      else if (pDepth == 0 &&
               ((at("FROM", i) && at("STDIN", i + 1)) ||
                (at("TO", i) && at("STDOUT", i + 1)))) {
        std::size_t opt = i + 2;
        if (at("WITH", opt)) ++opt;
        if (cursor_ + opt < tokens_.size() && !at("(", opt)) {
          const auto w = asciiUpper(tokens_[cursor_ + opt].value);
          if (w == "BINARY" || w == "OIDS" || w == "DELIMITER" || w == "NULL" ||
              w == "CSV" || w == "HEADER" || w == "QUOTE" || w == "ESCAPE" ||
              w == "FORCE" || w == "ENCODING")
            return DialectAstParser::parseDataTransfer(*this);
        }
        break;
      }
    }
  }
  if (at("LOAD") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String)
    return DialectAstParser::parseMaintenance(*this);
  if ((at("REASSIGN") || at("DROP")) && at("OWNED", 1))
    return DialectAstParser::parseAdminDdl(*this);
  if (at("COMMENT") && at("ON", 1) && cursor_ + 2 < tokens_.size()) {
    const auto obj = asciiUpper(tokens_[cursor_ + 2].value);
    if (obj == "EXTENSION" || obj == "POLICY" || obj == "CONSTRAINT" || obj == "RULE" ||
        obj == "TRIGGER" || obj == "TYPE" || obj == "DOMAIN" || obj == "FUNCTION" ||
        obj == "PROCEDURE" || obj == "AGGREGATE" || obj == "OPERATOR" || obj == "TABLESPACE" ||
        obj == "ROLE" || obj == "PUBLICATION" || obj == "SUBSCRIPTION" || obj == "STATISTICS" ||
        obj == "SERVER" || obj == "FOREIGN" || obj == "EVENT" || obj == "CAST" ||
        obj == "COLLATION" || obj == "CONVERSION" || obj == "LANGUAGE" || obj == "TEXT" ||
        obj == "TRANSFORM" || obj == "ACCESS" ||
        (context_.options.extension == SqlExtension::OpenGauss &&
         (obj == "SYNONYM" || obj == "DIRECTORY" || obj == "PACKAGE")))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("ALTER") && at("SEQUENCE", 1)) {
    std::size_t off = 2;
    if (at("IF", off) && at("EXISTS", off + 1)) off += 2;
    while (cursor_ + off + 1 < tokens_.size() && at(".", off + 1)) off += 2;
    ++off;
    if (cursor_ + off + 1 < tokens_.size() &&
        ((at("OWNER", off) && at("TO", off + 1)) ||
         (at("SET", off) && (at("SCHEMA", off + 1) || at("LOGGED", off + 1) || at("UNLOGGED", off + 1))) ||
         (at("RENAME", off) && at("TO", off + 1))))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (at("ALTER") && at("INDEX", 1)) {
    for (std::size_t i = 2; cursor_ + i < tokens_.size() && !at(";", i); ++i) {
      if (at("SET", i) || at("RESET", i) || at("ATTACH", i) || at("ALTER", i) || at("DEPENDS", i))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  if (at("ALTER") && (at("TABLE", 1) || (at("FOREIGN", 1) && at("TABLE", 2)))) {
    const bool isForeign = at("FOREIGN", 1);
    std::size_t off = isForeign ? 3 : 2;
    if (at("IF", off) && at("EXISTS", off + 1)) off += 2;
    if (at("ONLY", off)) ++off;
    while (cursor_ + off + 1 < tokens_.size() && at(".", off + 1)) off += 2;
    ++off;
    if (cursor_ + off < tokens_.size()) {
      const bool relOpt = !isForeign && (at("SET", off) || at("RESET", off)) && at("(", off + 1);
      const bool inherit = !isForeign && (at("INHERIT", off) || (at("NO", off) && at("INHERIT", off + 1)));
      const bool ownerTo = at("OWNER", off) && at("TO", off + 1);
      const bool setSchema = at("SET", off) && at("SCHEMA", off + 1);
      const bool rowMovement = context_.options.extension == SqlExtension::OpenGauss && !isForeign &&
          (at("ENABLE", off) || at("DISABLE", off)) && at("ROW", off + 1) && at("MOVEMENT", off + 2);
      if (relOpt || inherit || ownerTo || setSchema || rowMovement)
        return DialectAstParser::parseAdminDdl(*this);
      if (!isForeign && at("ALTER", off)) {
        std::size_t colOff = off + 1;
        if (at("COLUMN", colOff)) ++colOff;
        if (cursor_ + colOff + 1 < tokens_.size()) {
          ++colOff;
          if ((at("ADD", colOff) && at("GENERATED", colOff + 1)) ||
              (at("DROP", colOff) && at("IDENTITY", colOff + 1)) ||
              (at("SET", colOff) && at("GENERATED", colOff + 1)) ||
              at("RESTART", colOff))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
      if (!isForeign) {
        for (std::size_t i = off; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
          if (at("ADD", i) && at("NOT", i + 1) && at("NULL", i + 2))
            return DialectAstParser::parseAdminDdl(*this);
          if (cursor_ + i + 3 < tokens_.size() && at("ALTER", i) && at("CONSTRAINT", i + 1) &&
              (at("INHERIT", i + 3) || (cursor_ + i + 4 < tokens_.size() && at("NO", i + 3) && at("INHERIT", i + 4))))
            return DialectAstParser::parseAdminDdl(*this);
        }
      }
    }
  }
  if (at("CREATE")) {
    std::size_t tOff = 1;
    if (at("GLOBAL", tOff) || at("LOCAL", tOff)) ++tOff;
    if (at("TEMP", tOff) || at("TEMPORARY", tOff) || at("UNLOGGED", tOff)) ++tOff;
    if (at("TABLE", tOff)) {
      ++tOff;
      if (at("IF", tOff) && at("NOT", tOff + 1) && at("EXISTS", tOff + 2)) tOff += 3;
      while (cursor_ + tOff + 1 < tokens_.size() && at(".", tOff + 1)) tOff += 2;
      ++tOff;
      if (cursor_ + tOff < tokens_.size() && at("OF", tOff))
        return DialectAstParser::parseAdminDdl(*this);
      for (std::size_t i = tOff; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
        if ((at("AS", i) && at("EXECUTE", i + 1)) ||
            (at("ON", i) && at("DELETE", i + 1) && at("SET", i + 2) &&
             (at("NULL", i + 3) || at("DEFAULT", i + 3)) && at("(", i + 4)) ||
            (at("STORAGE", i) && (at("PLAIN", i + 1) || at("EXTERNAL", i + 1) ||
                                  at("EXTENDED", i + 1) || at("MAIN", i + 1) || at("DEFAULT", i + 1))) ||
            (at("COMPRESSION", i) && cursor_ + i + 1 < tokens_.size() &&
             (tokens_[cursor_ + i + 1].kind == TokenKind::Word || tokens_[cursor_ + i + 1].kind == TokenKind::Identifier)) ||
            (at("INHERIT", i) && at("NOT", i + 1) && cursor_ + i + 2 < tokens_.size() && at("VALID", i + 2)) ||
            (at("NOT", i) && at("VALID", i + 1) && cursor_ + i + 3 < tokens_.size() && at("NO", i + 2) && at("INHERIT", i + 3)) ||
            (at("NULL", i) && at("NO", i + 1) && cursor_ + i + 2 < tokens_.size() && at("INHERIT", i + 2)) ||
            (at("NOT", i) && at("NULL", i + 1) && cursor_ + i + 4 < tokens_.size() && !at(")", i + 2) && at("NO", i + 3) && at("INHERIT", i + 4)) ||
            ((at(",", i) || at("(", i)) && at("NOT", i + 1) && cursor_ + i + 3 < tokens_.size() && at("NULL", i + 2) && !at(")", i + 3)) ||
            ((at("INCLUDING", i) || at("EXCLUDING", i)) && at("COMPRESSION", i + 1)) ||
            (at("XMLSERIALIZE", i) && at("(", i + 1)))
          return DialectAstParser::parseAdminDdl(*this);
      }
    }
  }
  const bool create = at("CREATE"), alter = at("ALTER"), drop = at("DROP");
  if (!create && !alter && !drop) return std::nullopt;
  std::size_t off = (create && at("OR", 1) && at("REPLACE", 2)) ? 3 : 1;
  auto wordAt = [&](std::size_t i) -> std::string {
    return (cursor_ + i < tokens_.size()) ? asciiUpper(tokens_[cursor_ + i].value) : std::string{};
  };
  auto w1 = wordAt(off);
  if ((create || drop) && (w1 == "TRUSTED" || w1 == "PROCEDURAL" || w1 == "PUBLIC")) {
    ++off;
    w1 = wordAt(off);
    if (w1 == "PROCEDURAL") {
      ++off;
      w1 = wordAt(off);
    }
  }
  if (!nameCompletionProbe_ && create && w1 == "TYPE") {
    std::size_t tOff = off + 1;
    while (cursor_ + tOff + 1 < tokens_.size() && at(".", tOff + 1)) tOff += 2;
    ++tOff;
    if (cursor_ + tOff >= tokens_.size() || at(";", tOff) ||
        tokens_[cursor_ + tOff].kind == TokenKind::End || at("(", tOff) ||
        (at("AS", tOff) && cursor_ + tOff + 1 < tokens_.size() && at("RANGE", tOff + 1)))
      return DialectAstParser::parseAdminDdl(*this);
  }
  if (!nameCompletionProbe_ && alter && w1 == "TYPE") {
    for (std::size_t i = off + 1; cursor_ + i + 1 < tokens_.size() && !at(";", i); ++i) {
      if (at("SET", i) && at("(", i + 1)) return DialectAstParser::parseAdminDdl(*this);
    }
  }
  const auto w2 = wordAt(off + 1), w3 = wordAt(off + 2);
  const bool singleObj =
      w1 == "TABLESPACE" || w1 == "AGGREGATE" || w1 == "OPERATOR" || w1 == "COLLATION" ||
      w1 == "CONVERSION" || w1 == "DOMAIN" || w1 == "CAST" || w1 == "TRANSFORM" ||
      w1 == "LANGUAGE" || w1 == "RULE" || w1 == "SYNONYM" || w1 == "DIRECTORY" ||
      w1 == "NODE" || (alter && (w1 == "FUNCTION" || w1 == "PROCEDURE" || w1 == "ROUTINE")) ||
      (context_.options.extension == SqlExtension::OpenGauss &&
       (w1 == "EVENT" || w1 == "USER" || w1 == "PUBLICATION" || w1 == "SUBSCRIPTION"));
  if (alter && w1 == "TRIGGER") {
    for (std::size_t i = off + 1; cursor_ + i + 2 < tokens_.size() && !at(";", i); ++i) {
      if (at("DEPENDS", i) && at("ON", i + 1) && at("EXTENSION", i + 2))
        return DialectAstParser::parseAdminDdl(*this);
    }
  }
  const bool doubleObj =
      (create && w1 == "DEFAULT" && w2 == "CONVERSION") ||
      (alter && w1 == "DEFAULT" && w2 == "PRIVILEGES") ||
      (w1 == "LARGE" && w2 == "OBJECT") ||
      (w1 == "ACCESS" && w2 == "METHOD") || (w1 == "DATA" && w2 == "SOURCE") ||
      (w1 == "NODE" && w2 == "GROUP") || (w1 == "RESOURCE" && w2 == "POOL") ||
      (w1 == "WORKLOAD" && w2 == "GROUP") || (w1 == "APP" && w2 == "WORKLOAD") ||
      (w1 == "AUDIT" && w2 == "POLICY") || (w1 == "MASKING" && w2 == "POLICY");
  const bool tripleObj =
      (w1 == "TEXT" && w2 == "SEARCH" &&
       (w3 == "CONFIGURATION" || w3 == "DICTIONARY" || w3 == "PARSER" || w3 == "TEMPLATE")) ||
      (w1 == "CLIENT" && w2 == "MASTER" && w3 == "KEY") ||
      (w1 == "COLUMN" && w2 == "ENCRYPTION" && w3 == "KEY");
  if (!singleObj && !doubleObj && !tripleObj) return std::nullopt;
  return DialectAstParser::parseAdminDdl(*this);
}

ExprId PostgreSQLParser::dialectPredicate(ExprId left, int minimum) {
  if (minimum > precedence("=") || !at("OVERLAPS")) return 0;
  const auto &leftRow = astExpr(left);
  if (leftRow.kind != ExprKind::Row || leftRow.operands.size() != 2)
    fail("OVERLAPS requires two expressions in each row");
  auto operands = leftRow.operands;
  const auto begin = leftRow.origin.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::HsqlDbRowOverlapsExpr, begin);
  take();
  const auto right = expression(precedence("=") + 1);
  const auto &rightRow = astExpr(right);
  if (rightRow.kind != ExprKind::Row || rightRow.operands.size() != 2)
    fail("OVERLAPS requires two expressions in each row");
  operands.insert(operands.end(), rightRow.operands.begin(), rightRow.operands.end());
  return node(ExprKind::HsqlDbRowOverlaps, {begin, previous().range.end}, "OVERLAPS", {}, std::move(operands));
}

ExprId PostgreSQLParser::specializedValue() {
  if ((context_.options.extension == SqlExtension::None ||
       context_.options.extension == SqlExtension::OpenGauss) &&
      current().kind == TokenKind::Symbol && current().value == "?") {
    const auto tok = take();
    if (cstRecorder_) cstRecorder_->recordSpan(cst::SyntaxKind::ParameterExpr, tok.range);
    return node(ExprKind::Parameter, tok.range, "?", {}, {});
  }
  return Parser::specializedValue();
}

bool PostgreSQLParser::extraCopyOption(std::string_view name, bool from, SourceRange) {
  auto optionWord = [&]() {
    if (current().kind != TokenKind::Word && current().kind != TokenKind::String)
      fail("expected a COPY option value");
    return asciiUpper(take().value);
  };
  if (name == "ON_ERROR") {
    if (!from) fail("COPY ON_ERROR requires COPY FROM", DiagnosticCode::InvalidQueryShape);
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    const auto mode = optionWord();
    if (mode != "STOP" && mode != "IGNORE")
      fail("unknown PostgreSQL COPY ON_ERROR value", DiagnosticCode::InvalidQueryShape);
    return true;
  }
  if (name == "LOG_VERBOSITY") {
    if (!from) fail("COPY LOG_VERBOSITY requires COPY FROM", DiagnosticCode::InvalidQueryShape);
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    const auto mode = optionWord();
    if (mode != "DEFAULT" && mode != "VERBOSE" && mode != "SILENT")
      fail("unknown PostgreSQL COPY LOG_VERBOSITY value", DiagnosticCode::InvalidQueryShape);
    return true;
  }
  if (name == "REJECT_LIMIT") {
    if (!from) fail("COPY REJECT_LIMIT requires COPY FROM", DiagnosticCode::InvalidQueryShape);
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (current().kind != TokenKind::Number || current().value == "0")
      fail("COPY REJECT_LIMIT requires a positive integer", DiagnosticCode::InvalidQueryShape);
    (void)take();
    return true;
  }
  if (name == "DEFAULT") {
    CstSpanGuard cst(*this, cst::SyntaxKind::OptionClause, previous().range.begin);
    if (current().kind != TokenKind::String)
      fail("COPY DEFAULT requires a string literal");
    (void)take();
    return true;
  }
  return false;
}

ModelTable PostgreSQLParser::xmlTableRowSource() {
  const auto start = current().range.begin;
  CstSpanGuard cst(*this, cst::SyntaxKind::PostgresTableFunctionClause, start);
  expect("XMLTABLE");
  syntaxNode();
  expect("(");
  auto skipBalanced = [&]() {
    expect("(");
    int depth = 1;
    while (depth > 0 && current().kind != TokenKind::End) {
      if (at("(")) ++depth;
      else if (at(")")) --depth;
      take();
    }
  };
  if (eat("XMLNAMESPACES")) skipBalanced(), expect(",");
  (void)expression();
  expect("PASSING");
  if (eat("BY")) {
    if (!eat("REF")) expect("VALUE");
  }
  (void)expression();
  if (eat("AS")) (void)namePart();
  expect("COLUMNS");
  ModelStatement inner;
  inner.kind = StatementKind::Select;
  inner.origin.begin = start;
  do {
    const auto colName = namePart();
    if (eat("FOR")) {
      expect("ORDINALITY");
    } else {
      (void)typeSpec();
      while (!at(",") && !at(")") && current().kind != TokenKind::End) {
        if (eat("PATH") || eat("DEFAULT")) {
          (void)expression();
        } else if (eat("NOT")) {
          expect("NULL");
        } else if (eat("NULL")) {
        } else {
          fail("expected PATH, DEFAULT, NOT NULL, or NULL in XMLTABLE column definition");
        }
      }
    }
    const auto placeholder = node(ExprKind::Null, colName.range, "NULL", {}, {});
    ModelProjection p{placeholder, canonicalIdentifier(context_.dialect, colName.text, colName.quoted)};
    p.aliasOrigin = colName.range;
    inner.projections.push_back(std::move(p));
  } while (eat(","));
  expect(")");
  inner.origin.end = previous().range.end;
  ModelTable source;
  source.query = storeQuery(std::move(inner));
  source.sourceRange = {start, previous().range.end};
  if (const auto a = alias(true)) { setTableAlias(source, context_.dialect, *a); source.sourceRange.end = previous().range.end; }
  return source;
}

} // namespace quesail::sql::compiler
