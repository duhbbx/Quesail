// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/statement_cursor.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {

namespace lb = quesail::sql::compiler::lexer_bridge;
using quesail::sql::Dialect;
using quesail::sql::TokenKind;
using quesail::sql::compiler::DialectProfile;
using quesail::sql::compiler::SqlExtension;

int gFailures = 0;

void check(bool condition, const std::string &message) {
  if (!condition) {
    std::cerr << "FAIL: " << message << '\n';
    ++gFailures;
  }
}

TokenKind mapKind(lb::BridgeTokenKind kind) {
  switch (kind) {
  case lb::BridgeTokenKind::Word: return TokenKind::Word;
  case lb::BridgeTokenKind::Number: return TokenKind::Number;
  case lb::BridgeTokenKind::String: return TokenKind::String;
  case lb::BridgeTokenKind::Identifier: return TokenKind::Identifier;
  case lb::BridgeTokenKind::Comment: return TokenKind::Comment;
  case lb::BridgeTokenKind::Symbol: return TokenKind::Symbol;
  }
  return TokenKind::Symbol;
}

void assertParity(std::string_view sql, Dialect dialect, DialectProfile profile,
                  const std::string &label) {
  const auto publicRes = quesail::sql::lex(sql, dialect);
  const auto bridgeRes = lb::lexForClient(sql, profile);
  check(publicRes.tokens.size() == bridgeRes.tokens.size(),
        label + ": token count parity");
  check(publicRes.diagnostics.size() == bridgeRes.diagnostics.size(),
        label + ": diagnostic count parity");
  const auto count = std::min(publicRes.tokens.size(), bridgeRes.tokens.size());
  for (std::size_t i = 0; i < count; ++i) {
    const auto &p = publicRes.tokens[i];
    const auto &b = bridgeRes.tokens[i];
    check(p.kind == mapKind(b.kind) && p.begin == b.begin && p.end == b.end &&
              p.h2BracketIdentifiers == b.h2BracketIdentifiers,
          label + ": token[" + std::to_string(i) + "] parity");
  }
  const auto diagCount = std::min(publicRes.diagnostics.size(), bridgeRes.diagnostics.size());
  for (std::size_t i = 0; i < diagCount; ++i) {
    check(publicRes.diagnostics[i].offset == bridgeRes.diagnostics[i].offset,
          label + ": diag[" + std::to_string(i) + "] offset parity");
  }
}

std::vector<std::string> splitTexts(std::string_view script, Dialect dialect) {
  const auto spans = quesail::sql::splitStatements(script, dialect);
  std::vector<std::string> out;
  out.reserve(spans.size());
  for (const auto &span : spans) {
    out.emplace_back(quesail::sql::statementSource(script, span, dialect));
  }
  return out;
}

void testCommentsAndNesting() {
  const DialectProfile pg{quesail::sql::compiler::Dialect::PostgreSQL, SqlExtension::None};
  const DialectProfile my{quesail::sql::compiler::Dialect::MySQL, SqlExtension::None};
  const DialectProfile ms{quesail::sql::compiler::Dialect::SQLServer, SqlExtension::None};
  const DialectProfile ora{quesail::sql::compiler::Dialect::Oracle, SqlExtension::None};

  // Nested block comments in PostgreSQL and SQL Server.
  const std::string nested = "SELECT /* outer /* inner */ still outer */ 1;";
  assertParity(nested, Dialect::PostgreSQL, pg, "pg nested comment");
  assertParity(nested, Dialect::SQLServer, ms, "mssql nested comment");
  const auto pgLex = quesail::sql::lex(nested, Dialect::PostgreSQL);
  check(pgLex.diagnostics.empty(), "pg nested comment closed");
  check(pgLex.tokens.size() == 4 && pgLex.tokens[1].kind == TokenKind::Comment,
        "pg nested comment is single token");

  // Unclosed nested comment.
  const std::string unclosedNested = "SELECT /* outer /* inner */ 1;";
  assertParity(unclosedNested, Dialect::PostgreSQL, pg, "pg unclosed nested");
  check(!quesail::sql::lex(unclosedNested, Dialect::PostgreSQL).diagnostics.empty(),
        "pg unclosed nested reports diagnostic");

  // Non-nested block comment in Oracle/MySQL closes at first */.
  const std::string flat = "/* a /* b */ SELECT 1;";
  assertParity(flat, Dialect::Oracle, ora, "oracle flat comment");
  assertParity(flat, Dialect::MySQL, my, "mysql flat comment");
  const auto oraLex = quesail::sql::lex(flat, Dialect::Oracle);
  check(oraLex.diagnostics.empty() && oraLex.tokens.size() == 4 &&
            oraLex.tokens[1].kind == TokenKind::Word,
        "oracle flat comment closes at first */");

  // Hash line comment in MySQL vs non-comment in PostgreSQL.
  const std::string hashSql = "SELECT 1 # trailing; comment\nFROM t;";
  assertParity(hashSql, Dialect::MySQL, my, "mysql hash comment");
  const auto myLex = quesail::sql::lex(hashSql, Dialect::MySQL);
  check(myLex.tokens[2].kind == TokenKind::Comment, "mysql # starts line comment");
  const auto mySplit = splitTexts(hashSql, Dialect::MySQL);
  check(mySplit.size() == 1, "semicolon inside mysql # comment does not split");

  // Comments inside strings are preserved as part of the string.
  const std::string commentInString = "SELECT '-- not a comment; /* also not */' FROM t;";
  assertParity(commentInString, Dialect::PostgreSQL, pg, "comment inside string");
  check(splitTexts(commentInString, Dialect::PostgreSQL).size() == 1,
        "comment/semicolon inside string does not split");

  // Direct lexer_bridge primitives.
  const auto myFlags = lb::flagsForProfile(my);
  check(lb::scanLineComment("-- ok\n", 0, myFlags) == 5, "mysql '-- ' line comment");
  check(lb::scanLineComment("--no_space\n", 0, myFlags) == 0, "mysql '--x' is not comment");
  check(lb::scanBlockComment("/* a /* b */ c */", 0, true).closed, "bridge nested block closed");
  check(!lb::scanBlockComment("/* a /* b */", 0, true).closed, "bridge nested block unclosed");
}

void testDollarQuotesAndPostgres() {
  const DialectProfile pg{quesail::sql::compiler::Dialect::PostgreSQL, SqlExtension::None};

  const std::string doBlock = "DO $$ BEGIN PERFORM 'it''s; ok'; END $$; SELECT 2;";
  assertParity(doBlock, Dialect::PostgreSQL, pg, "pg DO $$");
  const auto doStmts = quesail::sql::splitStatements(doBlock, Dialect::PostgreSQL);
  check(doStmts.size() == 2, "pg DO $$ splits into 2 statements");
  check(doStmts[0].compound, "pg DO $$ marked compound");
  check(!doStmts[1].compound, "pg SELECT marked non-compound");

  // Tagged dollar quotes with nested $$ and single quotes inside.
  const std::string tagged = "SELECT $fn$SELECT 'a;b', $$nested;$$;$fn$; SELECT 3;";
  assertParity(tagged, Dialect::PostgreSQL, pg, "pg tagged dollar quote");
  const auto taggedStmts = splitTexts(tagged, Dialect::PostgreSQL);
  check(taggedStmts.size() == 2, "tagged dollar quote does not split internally");

  // Direct scanDollarQuote.
  const auto dq = lb::scanDollarQuote("$tag$body; 'q'$$x$$$tag$ rest", 0, false);
  check(dq.matched && dq.closed && dq.isString && dq.end == 24,
        "bridge scanDollarQuote matches exact closing tag");
  const auto dqUnclosed = lb::scanDollarQuote("$tag$unterminated;", 0, false);
  check(dqUnclosed.matched && !dqUnclosed.closed, "bridge scanDollarQuote detects unclosed");
  const auto dqOnlyDouble = lb::scanDollarQuote("$tag$text$tag$", 0, true);
  check(!dqOnlyDouble.matched, "doubleDollarOnly rejects tagged dollar quote");

  // Unclosed dollar quote throws via splitStatements and reports diag via lex.
  bool threw = false;
  try {
    (void)quesail::sql::splitStatements("DO $$ SELECT 1;", Dialect::PostgreSQL);
  } catch (const std::exception &) {
    threw = true;
  }
  check(threw, "unclosed dollar quote throws in splitStatements");
  check(!quesail::sql::lex("DO $$ SELECT 1;", Dialect::PostgreSQL).diagnostics.empty(),
        "unclosed dollar quote emits diagnostic");

  // PG BEGIN ATOMIC function body.
  const std::string atomicFn =
      "CREATE FUNCTION add_one(x int) RETURNS int BEGIN ATOMIC RETURN x + 1; END; SELECT 9;";
  const auto atomicSpans = quesail::sql::splitStatements(atomicFn, Dialect::PostgreSQL);
  check(atomicSpans.size() == 2 && atomicSpans[0].compound,
        "pg BEGIN ATOMIC function stays single compound statement");

  // CREATE [OR REPLACE] [CONSTRAINT|EVENT] TRIGGER.
  check(quesail::sql::isCreateTrigger(
            "CREATE OR REPLACE CONSTRAINT TRIGGER trg AFTER INSERT ON t EXECUTE FUNCTION f();",
            Dialect::PostgreSQL),
        "pg constraint trigger recognized");
  check(lb::isCreateTrigger("CREATE EVENT TRIGGER ev ON ddl_command_end EXECUTE FUNCTION f();", pg),
        "bridge pg event trigger recognized");
}

void testOracleAlternativeQuotesAndDelimiters() {
  const DialectProfile ora{quesail::sql::compiler::Dialect::Oracle, SqlExtension::None};

  // Bracket, brace, paren, angle, and custom single-char delimiters.
  const std::string quotes =
      "SELECT q'[a'b;c]', q'{d'e;f}', q'(g'h;i)', q'<j'k;l>', q'!m'n;o!', nq'[p;q]' FROM dual;";
  assertParity(quotes, Dialect::Oracle, ora, "oracle alternative quotes");
  const auto qStmts = splitTexts(quotes, Dialect::Oracle);
  check(qStmts.size() == 1, "semicolons inside oracle q-quotes do not split");

  const auto alt = lb::scanAlternativeQuote("q'[he'llo;world]' rest", 0, true);
  check(alt.matched && alt.closed && alt.payloadBegin == 3 && alt.payloadEnd == 15 && alt.end == 17,
        "bridge scanAlternativeQuote offsets");
  const auto altOpen = lb::scanAlternativeQuote("nq'{unclosed;", 0, true);
  check(altOpen.matched && !altOpen.closed, "bridge scanAlternativeQuote detects unclosed");
  check(!lb::scanAlternativeQuote("nq'[fb]'", 0, false).matched,
        "non-oracle alternativeQuote rejects nq prefix");

  // Oracle standalone slash delimiter and RPC stripping.
  const std::string plsqlScript =
      "CREATE OR REPLACE PACKAGE pkg AS\n"
      "  PROCEDURE run_job(p_id NUMBER);\n"
      "END pkg;\n"
      "/\n"
      "CREATE OR REPLACE PACKAGE BODY pkg AS\n"
      "  PROCEDURE run_job(p_id NUMBER) IS\n"
      "  BEGIN\n"
      "    NULL;\n"
      "  END run_job;\n"
      "END pkg;\n"
      "/\n"
      "SELECT 1 FROM dual;\n";
  const auto oraSpans = quesail::sql::splitStatements(plsqlScript, Dialect::Oracle);
  check(oraSpans.size() == 3, "oracle pkg spec + body + select split into 3");
  check(oraSpans[0].compound && oraSpans[1].compound && !oraSpans[2].compound,
        "oracle pkg spec/body compound flags");

  const auto specText = quesail::sql::statementSource(plsqlScript, oraSpans[0], Dialect::Oracle);
  const auto bodyText = quesail::sql::statementSource(plsqlScript, oraSpans[1], Dialect::Oracle);
  check(quesail::sql::isPackageDefinition(specText, Dialect::Oracle), "oracle spec isPackageDefinition");
  check(quesail::sql::isPackageSpecification(specText, Dialect::Oracle), "oracle spec isPackageSpecification");
  check(quesail::sql::isPackageDefinition(bodyText, Dialect::Oracle), "oracle body isPackageDefinition");
  check(!quesail::sql::isPackageSpecification(bodyText, Dialect::Oracle), "oracle body !isPackageSpecification");

  const std::string strippedSimple = quesail::sql::oracleRpcStatement("SELECT 1 FROM dual;;\n/\n");
  check(strippedSimple == lb::stripOracleClientDelimiters("SELECT 1 FROM dual;;\n/\n"),
        "oracleRpcStatement parity with bridge");
  check(strippedSimple.find(';') == std::string::npos && strippedSimple.find('/') == std::string::npos,
        "oracleRpcStatement strips trailing ; and / on simple query");

  const std::string unit = "BEGIN\n  NULL;\nEND;\n/";
  const std::string strippedUnit = quesail::sql::oracleRpcStatement(unit);
  check(strippedUnit.find("NULL;") != std::string::npos && strippedUnit.find("END;") != std::string::npos &&
            strippedUnit.find('/') == std::string::npos,
        "oracleRpcStatement preserves internal ; and strips / on PL/SQL unit");

  // Division slash with trailing comment must NOT act as terminator before semicolon.
  check(!lb::isOracleSlashLine("/ -- divisor", false), "oracle slash ignores divisor comment");
  check(lb::isOracleSlashLine("/ -- after end", true), "oracle slash accepts comment after terminator");
}

void testMySqlDelimiterAndRoutines() {
  const std::string script =
      "DELIMITER $$\n"
      "CREATE PROCEDURE p()\n"
      "BEGIN\n"
      "  DECLARE x INT DEFAULT 1;\n"
      "  SELECT x;\n"
      "END$$\n"
      "DELIMITER ;\n"
      "SELECT 42;";
  const auto spans = quesail::sql::splitStatements(script, Dialect::MySQL);
  check(spans.size() == 2, "mysql DELIMITER splits into procedure + select");
  check(spans[0].compound && !spans[1].compound, "mysql procedure compound flag");

  // Compact reset DELIMITER; after custom delimiter.
  const auto compact = lb::scanMySqlDelimiterDirective("DELIMITER;", "$$");
  check(compact.matched && compact.valid && compact.value == ";",
        "bridge accepts compact DELIMITER; reset");
  const auto notCompact = lb::scanMySqlDelimiterDirective("DELIMITER;", ";");
  check(!notCompact.matched, "bridge rejects compact DELIMITER; when already ';'");
  const auto invalid = lb::scanMySqlDelimiterDirective("DELIMITER /*bad*/", ";");
  check(invalid.matched && !invalid.valid, "bridge rejects comment-starting delimiter");

  // statementAtOffset carries scriptPrefix for custom delimiter statements.
  const auto insideProc = script.find("SELECT x;");
  const auto target = quesail::sql::statementAtOffset(script, Dialect::MySQL, insideProc);
  check(target.span.has_value() && !target.clientCommand, "statementAtOffset inside mysql proc");
  check(target.scriptPrefix.find("DELIMITER $$") == 0, "statementAtOffset carries DELIMITER prefix");

  // Backslash escape in single-quoted string.
  const std::string escaped = "SELECT 'a\\';b'; SELECT 2;";
  const DialectProfile my{quesail::sql::compiler::Dialect::MySQL, SqlExtension::None};
  assertParity(escaped, Dialect::MySQL, my, "mysql backslash escape");
  check(splitTexts(escaped, Dialect::MySQL).size() == 2,
        "mysql backslash-escaped quote does not split early");
}

void testSqliteTriggerAndCompoundDefinitions() {
  const std::string script =
      "CREATE TRIGGER trg_audit AFTER INSERT ON orders\n"
      "BEGIN\n"
      "  INSERT INTO audit_log(msg) VALUES (CASE WHEN NEW.amt > 0 THEN 'pos' ELSE 'neg' END);\n"
      "  UPDATE stats SET cnt = cnt + 1;\n"
      "END;\n"
      "SELECT COUNT(*) FROM audit_log;";
  const auto spans = quesail::sql::splitStatements(script, Dialect::SQLite);
  check(spans.size() == 2, "sqlite CREATE TRIGGER ... BEGIN ... CASE ... END; END; splits into 2");
  check(spans[0].compound && !spans[1].compound, "sqlite trigger marked compound");
  check(quesail::sql::isCreateTrigger(
            quesail::sql::statementSource(script, spans[0], Dialect::SQLite), Dialect::SQLite),
        "sqlite trigger recognized by isCreateTrigger");

  // Compound keyword matrix across dialects.
  const DialectProfile ora{quesail::sql::compiler::Dialect::Oracle, SqlExtension::None};
  const DialectProfile my{quesail::sql::compiler::Dialect::MySQL, SqlExtension::None};
  const DialectProfile ms{quesail::sql::compiler::Dialect::SQLServer, SqlExtension::None};
  const DialectProfile h2{quesail::sql::compiler::Dialect::H2, SqlExtension::None};
  const DialectProfile fb{quesail::sql::compiler::Dialect::Firebird, SqlExtension::None};

  check(lb::isCompoundDefinition("CREATE PROCEDURE p() BEGIN SELECT 1; END", my), "mysql PROCEDURE compound");
  check(lb::isCompoundDefinition("CREATE FUNCTION f() RETURNS INT RETURN 1", my), "mysql FUNCTION compound");
  check(lb::isCompoundDefinition("ALTER EVENT e ENABLE", my), "mysql ALTER EVENT compound");
  check(!lb::isCompoundDefinition("ALTER PROCEDURE p COMMENT 'x'", my), "mysql ALTER PROCEDURE not compound");
  check(lb::isCompoundDefinition("CREATE OR ALTER PROC dbo.p AS SELECT 1", ms), "mssql PROC compound");
  check(lb::isCompoundDefinition("CREATE FUNCTION dbo.f(@x INT) RETURNS INT AS BEGIN RETURN @x; END", ms),
        "mssql CREATE FUNCTION compound");
  check(lb::isCompoundDefinition("ALTER FUNCTION dbo.f(@x INT) RETURNS INT AS BEGIN RETURN @x; END", ms),
        "mssql ALTER FUNCTION compound");
  check(lb::isCompoundDefinition("CREATE OR ALTER TRIGGER dbo.trg ON dbo.t AFTER INSERT AS SELECT 1", ms),
        "mssql CREATE OR ALTER TRIGGER compound");
  check(!lb::isCompoundDefinition("CREATE PARTITION FUNCTION PF_OrderID (INT) AS RANGE LEFT FOR VALUES (1000, 2000, 3000);", ms),
        "mssql CREATE PARTITION FUNCTION not compound");
  check(!lb::isCompoundDefinition("ALTER PARTITION FUNCTION PF_OrderID () SPLIT RANGE (1500);", ms),
        "mssql ALTER PARTITION FUNCTION not compound");
  check(!lb::isCompoundDefinition("CREATE PARTITION SCHEME PS_OrderID AS PARTITION PF_OrderID ALL TO ([PRIMARY]);", ms),
        "mssql CREATE PARTITION SCHEME not compound");
  const std::string msPartScript =
      "CREATE PARTITION FUNCTION PF_OrderID (INT) AS RANGE LEFT FOR VALUES (1000, 2000, 3000);\n"
      "CREATE PARTITION SCHEME PS_OrderID AS PARTITION PF_OrderID ALL TO ([PRIMARY]);\n"
      "CREATE TABLE dbo.Orders (OrderID INT NOT NULL) ON PS_OrderID (OrderID);\n"
      "ALTER PARTITION FUNCTION PF_OrderID () SPLIT RANGE (1500);\n"
      "ALTER PARTITION FUNCTION PF_OrderID () MERGE RANGE (1500);\n"
      "ALTER PARTITION SCHEME PS_OrderID NEXT USED [PRIMARY];\n"
      "ALTER TABLE dbo.Orders SWITCH PARTITION 1 TO dbo.Orders_Archive PARTITION 1;\n"
      "SELECT name FROM sys.partition_functions;\n";
  const auto msSpans = quesail::sql::splitStatements(msPartScript, Dialect::SQLServer);
  check(msSpans.size() == 8, "mssql partition script splits into 8 separate statements");
  for (const auto &sp : msSpans)
    check(!sp.compound, "mssql partition DDL spans are not marked compound");
  check(lb::isCompoundDefinition("CREATE PACKAGE p AS END p;", ora), "oracle PACKAGE compound");
  check(lb::isCompoundDefinition("<<lbl>> BEGIN NULL; END;", ora), "oracle labeled BEGIN compound");
  check(lb::isCompoundDefinition("EXECUTE BLOCK AS BEGIN END", fb), "firebird EXECUTE BLOCK compound");
  check(!lb::isCompoundDefinition("CREATE PROCEDURE p() AS SELECT 1", h2), "h2 excluded from compound");
  check(!lb::isCompoundDefinition("CREATE TABLE t(id INT)", ora), "CREATE TABLE not compound");
}

void testUtf8IdentifiersAndUnclosedLiterals() {
  const DialectProfile pg{quesail::sql::compiler::Dialect::PostgreSQL, SqlExtension::None};
  const DialectProfile my{quesail::sql::compiler::Dialect::MySQL, SqlExtension::None};
  const DialectProfile ms{quesail::sql::compiler::Dialect::SQLServer, SqlExtension::None};

  // UTF-8 identifiers and quoted identifiers.
  const std::string utf8 = "SELECT \"用户姓名\", 订单金额 FROM 业务表 WHERE 状态 = '已完成';";
  assertParity(utf8, Dialect::PostgreSQL, pg, "pg utf8 identifiers");
  const auto pgToks = quesail::sql::lex(utf8, Dialect::PostgreSQL);
  check(pgToks.diagnostics.empty(), "pg utf8 no diagnostics");
  check(pgToks.tokens[1].kind == TokenKind::Identifier, "pg utf8 double-quoted identifier");
  check(pgToks.tokens[3].kind == TokenKind::Word, "pg utf8 bare word identifier");
  check(pgToks.tokens[5].kind == TokenKind::Word, "pg utf8 table name word");

  const std::string backtick = "SELECT `order;id` FROM `表名`;";
  assertParity(backtick, Dialect::MySQL, my, "mysql backtick ident");
  check(splitTexts(backtick, Dialect::MySQL).size() == 1,
        "semicolon inside backtick identifier does not split");

  const std::string bracket = "SELECT [col]]name;1] FROM [dbo].[表名];";
  assertParity(bracket, Dialect::SQLServer, ms, "mssql bracket ident");
  check(splitTexts(bracket, Dialect::SQLServer).size() == 1,
        "escaped ]] and semicolon inside bracket ident");

  // Unclosed quotes & comments.
  for (const auto *bad : {"SELECT 'unclosed;", "SELECT \"unclosed;", "SELECT /* unclosed;"}) {
    assertParity(bad, Dialect::PostgreSQL, pg, std::string("unclosed: ") + bad);
    check(!quesail::sql::lex(bad, Dialect::PostgreSQL).diagnostics.empty(),
          std::string("diagnostic emitted for ") + bad);
    bool threw = false;
    try {
      (void)quesail::sql::splitStatements(bad, Dialect::PostgreSQL);
    } catch (const std::exception &) {
      threw = true;
    }
    check(threw, std::string("splitStatements throws for ") + bad);
  }

  // H2 dynamic SET MODE switches bracket identifier lexing mid-script.
  const DialectProfile h2{quesail::sql::compiler::Dialect::H2, SqlExtension::None};
  const std::string h2Sql = "SET MODE MSSQLServer; SELECT [col];";
  assertParity(h2Sql, Dialect::H2, h2, "h2 SET MODE parity");
  const auto h2Lex = quesail::sql::lex(h2Sql, Dialect::H2);
  check(!h2Lex.tokens.empty() && h2Lex.tokens.back().h2BracketIdentifiers,
        "h2 switches bracket identifier mode after SET MODE MSSQLServer");

  // BOM stripping parity.
  const std::string withBom = "\xEF\xBB\xBFSELECT 1; SELECT 2;";
  check(lb::skipUtf8Bom(withBom) == 3, "skipUtf8Bom returns 3");
  check(splitTexts(withBom, Dialect::PostgreSQL).size() == 2, "BOM script splits cleanly");
}

void testMiscUtilities() {
  check(lb::isSimpleDmlPrefix("  select 1"), "simple DML SELECT");
  check(lb::isSimpleDmlPrefix("\tINSERT INTO t"), "simple DML INSERT");
  check(!lb::isSimpleDmlPrefix("CREATE TABLE t(a INT)"), "CREATE not simple DML");
  check(lb::iequalsAscii("SeLeCt", "SELECT"), "iequalsAscii matches");
  check(!lb::iequalsAscii("SEL", "SELECT"), "iequalsAscii rejects diff length");
  check(lb::trimAsciiSpace(" \t$$ \r\n") == "$$", "trimAsciiSpace");

  const auto goSep = lb::classifySqlServerGoLine("GO -- end batch");
  const auto goBad = lb::classifySqlServerGoLine("GO 5");
  check(goSep == lb::SqlServerGoLineKind::Separator, "GO with comment is separator");
  check(goBad == lb::SqlServerGoLineKind::Unsupported, "GO with count is unsupported");

  const auto fbTerm = lb::scanFirebirdSetTerm(" ^ ;", 0, ";");
  check(fbTerm.status == lb::FirebirdTermStatus::Ok && fbTerm.next == "^",
        "Firebird SET TERM parsed");
}

void testLegacyDialectBridgeParity() {
  using CD = quesail::sql::compiler::Dialect;
  struct Entry {
    Dialect legacy;
    std::size_t ordinal;
    DialectProfile profile;
    bool usesCompoundBlock;
    bool usesMultiStatementSplitter;
    bool rejectsExecutableBangComment;
  };
  const Entry expected[] = {
      {Dialect::SQLite, 0, {CD::SQLite, SqlExtension::None}, false, false, false},
      {Dialect::MySQL, 1, {CD::MySQL, SqlExtension::None}, false, false, true},
      {Dialect::PostgreSQL, 2, {CD::PostgreSQL, SqlExtension::None}, false, false, false},
      {Dialect::Oracle, 3, {CD::Oracle, SqlExtension::None}, false, false, false},
      {Dialect::SQLServer, 4, {CD::SQLServer, SqlExtension::None}, false, false, false},
      {Dialect::Firebird, 5, {CD::Firebird, SqlExtension::None}, true, false, false},
      {Dialect::Trino, 6, {CD::Trino, SqlExtension::None}, false, false, false},
      {Dialect::SparkSql, 7, {CD::SparkSql, SqlExtension::None}, true, false, false},
      {Dialect::GoogleSql, 8, {CD::GoogleSql, SqlExtension::None}, false, false, false},
      {Dialect::Databend, 9, {CD::Databend, SqlExtension::None}, false, false, false},
      {Dialect::Snowflake, 10, {CD::Snowflake, SqlExtension::None}, false, false, false},
      {Dialect::Impala, 11, {CD::Impala, SqlExtension::None}, false, false, false},
      {Dialect::Dremio, 12, {CD::Dremio, SqlExtension::None}, false, false, false},
      {Dialect::Kylin, 13, {CD::Kylin, SqlExtension::None}, false, false, false},
      {Dialect::SapHana, 14, {CD::SapHana, SqlExtension::None}, false, false, false},
      {Dialect::Phoenix, 15, {CD::Phoenix, SqlExtension::None}, false, false, false},
      {Dialect::Informix, 16, {CD::Informix, SqlExtension::None}, false, false, false},
      {Dialect::Vertica, 17, {CD::Vertica, SqlExtension::None}, false, false, false},
      {Dialect::Teradata, 18, {CD::Teradata, SqlExtension::None}, false, false, false},
      {Dialect::Exasol, 19, {CD::Exasol, SqlExtension::None}, false, false, false},
      {Dialect::QuestDb, 20, {CD::QuestDb, SqlExtension::None}, false, false, false},
      {Dialect::InfluxDb3, 21, {CD::InfluxDb3, SqlExtension::None}, false, false, false},
      {Dialect::CnosDb, 22, {CD::CnosDb, SqlExtension::None}, false, false, false},
      {Dialect::Tdengine, 23, {CD::Tdengine, SqlExtension::None}, false, false, false},
      {Dialect::IoTDbTable, 24, {CD::IoTDbTable, SqlExtension::None}, false, false, false},
      {Dialect::Access, 25, {CD::Access, SqlExtension::None}, false, false, false},
      {Dialect::InterSystems, 26, {CD::Iris, SqlExtension::None}, false, false, false},
      {Dialect::IoTDbTree, 27, {CD::IoTDbTree, SqlExtension::None}, false, false, false},
      {Dialect::H2, 28, {CD::H2, SqlExtension::None}, false, false, false},
      {Dialect::H2MsSqlServer, 29, {CD::H2, SqlExtension::H2MsSqlServer}, false, false, false},
      {Dialect::HsqlDb, 30, {CD::HsqlDb, SqlExtension::None}, false, false, false},
      {Dialect::CockroachDb, 31, {CD::PostgreSQL, SqlExtension::CockroachDb}, false, false, false},
      {Dialect::ClickHouse, 32, {CD::MySQL, SqlExtension::ClickHouse}, false, false, false},
      {Dialect::Cassandra, 33, {CD::Cassandra, SqlExtension::None}, false, true, false},
  };
  constexpr std::size_t kCount = sizeof(expected) / sizeof(expected[0]);
  check(kCount == 34, "legacy dialect bridge table covers 34 enumerators");
  check(static_cast<std::size_t>(Dialect::Cassandra) + 1 == kCount,
        "quesail::sql::Dialect count matches bridge table");
  for (std::size_t i = 0; i < kCount; ++i) {
    const auto &e = expected[i];
    const std::string tag = "legacy dialect ordinal " + std::to_string(i);
    check(static_cast<std::size_t>(e.legacy) == e.ordinal, tag + " enum value");
    const auto actual = lb::profileForLegacyDialectOrdinal(static_cast<std::size_t>(e.legacy));
    check(actual == e.profile, tag + " profile parity");
    const auto policy = lb::singleStatementLexPolicy(actual);
    check(policy.usesCompoundBlock == e.usesCompoundBlock, tag + " usesCompoundBlock");
    check(policy.usesMultiStatementSplitter == e.usesMultiStatementSplitter,
          tag + " usesMultiStatementSplitter");
    check(policy.rejectsExecutableBangComment == e.rejectsExecutableBangComment,
          tag + " rejectsExecutableBangComment");
  }
  const DialectProfile fallback{CD::PostgreSQL, SqlExtension::None};
  check(lb::profileForLegacyDialectOrdinal(kCount) == fallback,
        "out-of-range ordinal 34 falls back to PostgreSQL");
  check(lb::profileForLegacyDialectOrdinal(999) == fallback,
        "out-of-range ordinal 999 falls back to PostgreSQL");

  // Exercise isSingleStatement policy branches via public API.
  std::string err;
  check(!quesail::sql::isSingleStatement("SELECT /*!50000 1 */;", Dialect::MySQL, err),
        "MySQL rejects executable bang comment in isSingleStatement");
  err.clear();
  check(quesail::sql::isSingleStatement(
            "EXECUTE BLOCK AS BEGIN END", Dialect::Firebird, err),
        "Firebird compound block accepted by isSingleStatement");
  err.clear();
  check(!quesail::sql::isSingleStatement("SELECT 1; SELECT 2;", Dialect::Cassandra, err),
        "Cassandra multi-statement rejected by isSingleStatement");
}

} // namespace

int main() {
  testCommentsAndNesting();
  testDollarQuotesAndPostgres();
  testOracleAlternativeQuotesAndDelimiters();
  testMySqlDelimiterAndRoutines();
  testSqliteTriggerAndCompoundDefinitions();
  testUtf8IdentifiersAndUnclosedLiterals();
  testMiscUtilities();
  testLegacyDialectBridgeParity();

  if (gFailures != 0) {
    std::cerr << gFailures << " check(s) failed.\n";
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
