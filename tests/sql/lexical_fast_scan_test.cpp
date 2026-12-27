// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/compiler/incremental_lexer.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include <cassert>
#include <cctype>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

namespace quesail::sql::compiler {
std::optional<std::size_t> lex(Compilation &compilation, bool opaqueComments = false,
                               bool recoverSymbols = false);
} // namespace quesail::sql::compiler

using namespace quesail::sql;
using namespace quesail::sql::lexical;

static void testAsciiCharClassTable() {
  for (int c = 0; c < 256; ++c) {
    const unsigned char u = static_cast<unsigned char>(c);
    const bool spaceRef = c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
    assert(isAsciiSpaceFast(u) == spaceRef);
    assert(isDigitFast(u) == (c >= '0' && c <= '9'));
    const bool hexRef = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    assert(isHexFast(u) == hexRef);
    const bool wsRef = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || c >= 128;
    assert(isWordStartFast(u) == wsRef);
    assert(isWordPartFast(u) == (wsRef || (c >= '0' && c <= '9') || c == '$'));
    assert(toAsciiUpperFast(u) == static_cast<unsigned char>(c < 128 ? std::toupper(u) : u));
  }
}

static void assertFastMatchesFullSplitter(std::string_view sql,
                                          Dialect dialect,
                                          compiler::DialectProfile profile) {
  std::vector<FastStatementSpan> fast;
  const bool ok = scanSimpleStatementBoundaries(sql, flagsForProfile(profile), fast);
  assert(ok);
  const auto full = splitStatements(sql, dialect);
  assert(fast.size() == full.size());
  for (std::size_t i = 0; i < fast.size(); ++i) {
    const std::string_view fastText = sql.substr(fast[i].begin, fast[i].end - fast[i].begin);
    const std::string_view fullText = statementSource(sql, full[i], dialect);
    // Compare code region after trimming whitespace, comments, and trailing semicolon.
    std::string_view trimmedFull = fullText;
    const auto flags = flagsForProfile(profile);
    // Skip leading whitespace and comments in fullText to align with FastStatementSpan::begin.
    std::size_t p = 0;
    while (p < trimmedFull.size()) {
      if (isAsciiSpaceFast(static_cast<unsigned char>(trimmedFull[p]))) {
        ++p;
        continue;
      }
      if (const std::size_t le = scanLineComment(trimmedFull, p, flags); le > p) {
        p = le;
        continue;
      }
      if (trimmedFull.substr(p, 2) == "/*") {
        const auto bc = scanBlockComment(trimmedFull, p, flags.nestedComments);
        if (bc.closed) { p = bc.end; continue; }
      }
      break;
    }
    trimmedFull.remove_prefix(p);
    while (!trimmedFull.empty() && isAsciiSpaceFast(static_cast<unsigned char>(trimmedFull.back()))) {
      trimmedFull.remove_suffix(1);
    }
    if (!trimmedFull.empty() && trimmedFull.back() == ';') trimmedFull.remove_suffix(1);
    while (!trimmedFull.empty() && isAsciiSpaceFast(static_cast<unsigned char>(trimmedFull.back()))) {
      trimmedFull.remove_suffix(1);
    }
    if (fastText != trimmedFull) {
      std::cerr << "Mismatch stmt " << i << ": fast=[" << fastText << "] full=[" << trimmedFull << "]\n";
      assert(false);
    }
  }
}

static void testFastBoundaryParity() {
  using D = compiler::Dialect;
  using E = compiler::SqlExtension;

  assertFastMatchesFullSplitter(
      "SELECT 'a;b' AS s FROM t1;\n-- comment; ignored\nINSERT INTO t2 VALUES (1, 2);",
      Dialect::PostgreSQL, {D::PostgreSQL, E::None});

  assertFastMatchesFullSplitter(
      "SELECT $$hello;world$$ FROM dual; SELECT 42",
      Dialect::PostgreSQL, {D::PostgreSQL, E::None});

  assertFastMatchesFullSplitter(
      "SELECT `a;b` FROM t1; # hash; comment\nUPDATE t1 SET x = 'it\\'s;ok';",
      Dialect::MySQL, {D::MySQL, E::None});

  assertFastMatchesFullSplitter(
      "SELECT q'[foo;bar]' FROM dual; SELECT 1 FROM dual;",
      Dialect::Oracle, {D::Oracle, E::None});

  assertFastMatchesFullSplitter(
      "SELECT [col;name] FROM [dbo].[tbl]; SELECT 2;",
      Dialect::SQLServer, {D::SQLServer, E::None});
}

static void testProceduralBailout() {
  using D = compiler::Dialect;
  using E = compiler::SqlExtension;
  std::vector<FastStatementSpan> fast;

  assert(!scanSimpleStatementBoundaries(
      "CREATE PROCEDURE p() BEGIN SELECT 1; END;",
      flagsForProfile({D::MySQL, E::None}), fast));
  assert(!scanSimpleStatementBoundaries(
      "DELIMITER $$\nSELECT 1$$\nDELIMITER ;",
      flagsForProfile({D::MySQL, E::None}), fast));
  assert(!scanSimpleStatementBoundaries(
      "SELECT 1;\nGO\nSELECT 2;",
      flagsForProfile({D::SQLServer, E::None}), fast));
  assert(!scanSimpleStatementBoundaries(
      "SELECT CASE WHEN a = 1 THEN 'x' ELSE 'y' END FROM t;",
      flagsForProfile({D::PostgreSQL, E::None}), fast));
  assert(!scanSimpleStatementBoundaries(
      "SELECT 'unterminated",
      flagsForProfile({D::PostgreSQL, E::None}), fast));
  assert(!scanSimpleStatementBoundaries(
      "/*!50000 SELECT 1 */;",
      flagsForProfile({D::MySQL, E::None}), fast));
}

static void testLargeScriptParity() {
  std::string bigSql;
  bigSql.reserve(64 * 1024);
  for (int i = 0; i < 500; ++i) {
    bigSql += "SELECT id, name FROM users WHERE id = " + std::to_string(i) +
              " AND tag = 'plain_ascii_value_without_quotes_or_escapes';\n";
  }
  const ScriptLimits limits{4 * 1024 * 1024, 1000};
  const auto split = splitStatements(bigSql, Dialect::PostgreSQL, limits);
  assert(split.size() == 500);
  std::vector<FastStatementSpan> fast;
  assert(scanSimpleStatementBoundaries(bigSql, flagsForProfile({compiler::Dialect::PostgreSQL, compiler::SqlExtension::None}), fast));
  assert(fast.size() == 500);
  for (std::size_t i = 0; i < 500; ++i) {
    assert(split[i].begin == fast[i].rawBegin);
    assert(split[i].end == fast[i].rawEnd - 1);
  }
}

static void assertIncrementalMatchesFullLex(
    const compiler::IncrementalLexerSession &session,
    std::string_view source,
    compiler::Dialect dialect,
    const compiler::LanguageOptions &options,
    const char *label) {
  compiler::Compilation full(dialect, std::string(source), options, "<full>");
  const auto fullUnfinished = compiler::lex(full, false, false);

  if (session.tokens().size() != full.tokens.size()) {
    std::cerr << "FAIL [" << label << "]: token count mismatch incremental="
              << session.tokens().size() << " full=" << full.tokens.size() << "\n";
    assert(false);
  }
  for (std::size_t i = 0; i < full.tokens.size(); ++i) {
    const auto &inc = session.tokens()[i];
    const auto &ref = full.tokens[i];
    if (inc.kind != ref.kind || inc.range.begin != ref.range.begin ||
        inc.range.end != ref.range.end || inc.value != ref.value) {
      std::cerr << "FAIL [" << label << "]: token[" << i << "] mismatch"
                << " inc=(kind=" << static_cast<int>(inc.kind) << ",[" << inc.range.begin
                << "," << inc.range.end << "],'" << inc.value << "')"
                << " ref=(kind=" << static_cast<int>(ref.kind) << ",[" << ref.range.begin
                << "," << ref.range.end << "],'" << ref.value << "')\n";
      assert(false);
    }
  }
  if (session.diagnostics().size() != full.diagnostics.size()) {
    std::cerr << "FAIL [" << label << "]: diag count mismatch incremental="
              << session.diagnostics().size() << " full=" << full.diagnostics.size() << "\n";
    assert(false);
  }
  for (std::size_t i = 0; i < full.diagnostics.size(); ++i) {
    const auto &inc = session.diagnostics()[i];
    const auto &ref = full.diagnostics[i];
    if (inc.code != ref.code || inc.range.begin != ref.range.begin ||
        inc.range.end != ref.range.end) {
      std::cerr << "FAIL [" << label << "]: diag[" << i << "] mismatch\n";
      assert(false);
    }
  }
  if (session.unfinishedIdentifier() != fullUnfinished) {
    std::cerr << "FAIL [" << label << "]: unfinishedIdentifier mismatch\n";
    assert(false);
  }
}

static void applyAndVerifyEdit(compiler::IncrementalLexerSession &session,
                               std::string &source,
                               std::size_t editStart,
                               std::size_t oldEnd,
                               std::string_view newText,
                               compiler::Dialect dialect,
                               const compiler::LanguageOptions &options,
                               const char *label) {
  source.replace(editStart, oldEnd - editStart, newText);
  const auto stats = session.applyEdit(editStart, oldEnd, newText, source);
  assert(stats.reusedLines + stats.relexedLines == stats.totalLines);
  assert(stats.totalLines == session.lineCount());
  assertIncrementalMatchesFullLex(session, source, dialect, options, label);
}

static void testIncrementalParityAcrossConstructs() {
  using CD = compiler::Dialect;
  compiler::LanguageOptions opts;

  // 1. Multi-line block comments (opening, editing inside, closing).
  {
    std::string sql =
        "SELECT 1;\n"
        "/* start comment\n"
        "   middle comment\n"
        "   end comment */\n"
        "SELECT 2;\n";
    compiler::IncrementalLexerSession session;
    session.reset(CD::PostgreSQL, opts, sql);
    assertIncrementalMatchesFullLex(session, sql, CD::PostgreSQL, opts, "pg multiline comment init");

    const auto midPos = sql.find("middle");
    applyAndVerifyEdit(session, sql, midPos, midPos + 6, "updated", CD::PostgreSQL, opts,
                       "pg multiline comment edit middle");
    assert(session.lastStats().relexedLines == 1);

    // Open a block comment on line 1 that cascades until line 4's */.
    const auto line1Pos = sql.find("1;");
    applyAndVerifyEdit(session, sql, line1Pos, line1Pos, "/* ", CD::PostgreSQL, opts,
                       "pg open block comment cascade");
    assert(session.lastStats().relexedLines >= 2);
  }

  // 2. Nested block comments in PostgreSQL and SQL Server.
  {
    std::string sql =
        "SELECT /* outer\n"
        "  /* inner line */\n"
        "  still outer\n"
        "*/ 42;\n"
        "SELECT 99;\n";
    for (CD dialect : {CD::PostgreSQL, CD::SQLServer}) {
      std::string buf = sql;
      compiler::IncrementalLexerSession session;
      session.reset(dialect, opts, buf);
      assertIncrementalMatchesFullLex(session, buf, dialect, opts, "nested comment init");
      assert(session.lineEndState(0).mode == compiler::LexerLineMode::BlockComment);
      assert(session.lineEndState(0).commentDepth == 1);
      assert(session.lineEndState(1).commentDepth == 1);

      // Remove the inner closing */ so nesting depth stays 2 -> unterminated comment error.
      const auto innerClose = buf.find("*/");
      applyAndVerifyEdit(session, buf, innerClose, innerClose + 2, "", dialect, opts,
                         "nested comment break nesting");
      assert(!session.diagnostics().empty());

      // Restore inner closing */ to repair the error across the whole suffix.
      applyAndVerifyEdit(session, buf, innerClose, innerClose, "*/", dialect, opts,
                         "nested comment repair nesting");
      assert(session.diagnostics().empty());
    }
  }

  // 3. PostgreSQL tagged dollar-quote $tag$ ... $tag$ and $$.
  {
    std::string sql =
        "CREATE FUNCTION f() RETURNS text AS $fn_body$\n"
        "BEGIN\n"
        "  RETURN 'a;b' || $$nested;$$;\n"
        "END;\n"
        "$fn_body$ LANGUAGE plpgsql;\n"
        "SELECT f();\n";
    compiler::IncrementalLexerSession session;
    session.reset(CD::PostgreSQL, opts, sql);
    assertIncrementalMatchesFullLex(session, sql, CD::PostgreSQL, opts, "pg dollar quote init");
    assert(session.lineEndState(0).mode == compiler::LexerLineMode::DollarQuote);
    assert(session.lineEndState(0).dollarTag == "$fn_body$");
    assert(session.lineEndState(1).dollarTag == "$fn_body$");
    assert(session.lineEndState(4).isNormal());

    const auto retPos = sql.find("nested");
    applyAndVerifyEdit(session, sql, retPos, retPos + 6, "edited", CD::PostgreSQL, opts,
                       "pg dollar quote edit inside body");
    assert(session.lastStats().relexedLines == 1);

    // Rename opening tag to break convergence, then rename closing tag to restore parity.
    const auto openTag = sql.find("$fn_body$");
    applyAndVerifyEdit(session, sql, openTag, openTag + 9, "$body2$", CD::PostgreSQL, opts,
                       "pg dollar quote mismatch tag");
    assert(!session.diagnostics().empty());

    const auto closeTag = sql.rfind("$fn_body$");
    applyAndVerifyEdit(session, sql, closeTag, closeTag + 9, "$body2$", CD::PostgreSQL, opts,
                       "pg dollar quote rematch tag");
    assert(session.diagnostics().empty());
  }

  // 4. Multi-line strings (plain, PG E'...', PG newline continuation, N'...', Oracle q'[...]').
  {
    std::string pgSql =
        "SELECT 'line1\n"
        "line2\n"
        "line3' AS s;\n"
        "SELECT E'esc\\\n"
        "next\\nline' AS e;\n"
        "SELECT 'part1'\n"
        "  'part2' AS cont;\n";
    compiler::IncrementalLexerSession pgSession;
    pgSession.reset(CD::PostgreSQL, opts, pgSql);
    assertIncrementalMatchesFullLex(pgSession, pgSql, CD::PostgreSQL, opts, "pg multiline strings init");
    assert(pgSession.lineEndState(0).mode == compiler::LexerLineMode::SingleQuote);
    assert(pgSession.lineEndState(3).mode == compiler::LexerLineMode::RawOrNCharString);

    const auto l2 = pgSql.find("line2");
    applyAndVerifyEdit(pgSession, pgSql, l2, l2 + 5, "LINE_2_MOD", CD::PostgreSQL, opts,
                       "pg multiline string edit");
    assert(pgSession.lastStats().relexedLines == 1);

    std::string oraSql =
        "SELECT q'[hello\n"
        "oracle 'quoted'\n"
        "world]' FROM dual;\n"
        "SELECT N'wide\n"
        "text' FROM dual;\n";
    compiler::IncrementalLexerSession oraSession;
    oraSession.reset(CD::Oracle, opts, oraSql);
    assertIncrementalMatchesFullLex(oraSession, oraSql, CD::Oracle, opts, "oracle alt+nchar init");
    assert(oraSession.lineEndState(0).mode == compiler::LexerLineMode::AlternativeQuote);
    assert(oraSession.lineEndState(3).mode == compiler::LexerLineMode::RawOrNCharString);

    const auto oraMid = oraSql.find("quoted");
    applyAndVerifyEdit(oraSession, oraSql, oraMid, oraMid + 6, "changed", CD::Oracle, opts,
                       "oracle alt quote edit");
    assert(oraSession.lastStats().relexedLines == 1);

    std::string mySql =
        "SELECT 'my\n"
        "escaped\\'quote\n"
        "end', `col\n"
        "name` FROM t;\n";
    compiler::IncrementalLexerSession mySession;
    mySession.reset(CD::MySQL, opts, mySql);
    assertIncrementalMatchesFullLex(mySession, mySql, CD::MySQL, opts, "mysql multiline init");
    assert(mySession.lineEndState(0).mode == compiler::LexerLineMode::SingleQuote);
    assert(mySession.lineEndState(2).mode == compiler::LexerLineMode::BacktickQuote);

    const auto myMid = mySql.find("escaped");
    applyAndVerifyEdit(mySession, mySql, myMid, myMid + 7, "still", CD::MySQL, opts,
                       "mysql multiline string edit");

    std::string msSql =
        "SELECT N'sqlserver\n"
        "nchar' AS s, [my\n"
        "col] FROM dbo.t;\n";
    compiler::IncrementalLexerSession msSession;
    msSession.reset(CD::SQLServer, opts, msSql);
    assertIncrementalMatchesFullLex(msSession, msSql, CD::SQLServer, opts, "mssql multiline init");
    assert(msSession.lineEndState(0).mode == compiler::LexerLineMode::RawOrNCharString);
    assert(msSession.lineEndState(1).mode == compiler::LexerLineMode::BracketQuote);

    const auto msMid = msSql.find("nchar");
    applyAndVerifyEdit(msSession, msSql, msMid, msMid + 5, "nvarchar", CD::SQLServer, opts,
                       "mssql nchar multiline edit");
    assert(msSession.lastStats().relexedLines == 1);
  }
}

static void testIncrementalTailEdit10kBenchmark() {
  using CD = compiler::Dialect;
  compiler::LanguageOptions opts;
  constexpr std::size_t kLineCount = 10000;
  std::string script;
  script.reserve(kLineCount * 64);
  for (std::size_t i = 0; i < kLineCount; ++i) {
    script += "SELECT id, name FROM users WHERE id = ";
    script += std::to_string(i);
    script += " AND active = true;\n";
  }
  // Replace final '\n' with no trailing newline so we have exact 10,000 lines.
  script.pop_back();

  compiler::IncrementalLexerSession session;
  const auto resetStats = session.reset(CD::PostgreSQL, opts, script);
  assert(resetStats.totalLines == kLineCount);
  assert(session.lineCount() == kLineCount);

  const std::size_t editPos = script.rfind("true");
  assert(editPos != std::string::npos);
  const std::string_view replacement = "false";
  std::string updated = script;
  updated.replace(editPos, 4, replacement);

  const auto t0 = std::chrono::steady_clock::now();
  const auto editStats = session.applyEdit(editPos, editPos + 4, replacement, updated);
  const auto t1 = std::chrono::steady_clock::now();
  const double elapsedUs =
      std::chrono::duration<double, std::micro>(t1 - t0).count();

  std::cout << "Incremental 10k-line tail edit: totalLines=" << editStats.totalLines
            << " reusedLines=" << editStats.reusedLines
            << " relexedLines=" << editStats.relexedLines
            << " convergedLine=" << editStats.convergedLine
            << " elapsedUs=" << elapsedUs << "\n";

  assert(!editStats.fullFallback);
  assert(editStats.totalLines == kLineCount);
  assert(editStats.reusedLines + editStats.relexedLines == editStats.totalLines);
  assert(editStats.relexedLines < 5);
  assert(elapsedUs < 1000.0);

  assertIncrementalMatchesFullLex(session, updated, CD::PostgreSQL, opts, "10k tail edit parity");
}

int main() {
  testAsciiCharClassTable();
  testFastBoundaryParity();
  testProceduralBailout();
  testLargeScriptParity();
  testIncrementalParityAcrossConstructs();
  testIncrementalTailEdit10kBenchmark();
  std::cout << "quesail-sql-lexical-fast-scan passed\n";
  return 0;
}
