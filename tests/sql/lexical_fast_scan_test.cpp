// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include <cassert>
#include <cctype>
#include <iostream>
#include <string>
#include <vector>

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

int main() {
  testAsciiCharClassTable();
  testFastBoundaryParity();
  testProceduralBailout();
  testLargeScriptParity();
  std::cout << "quesail-sql-lexical-fast-scan passed\n";
  return 0;
}
