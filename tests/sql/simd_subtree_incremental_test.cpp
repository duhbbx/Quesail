// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/sql/compiler/compilation.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include "quesail/sql/simd_scanner.hpp"
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler {
std::optional<std::size_t> lex(Compilation &compilation, bool opaqueComments = false,
                               bool recoverSymbols = false);
} // namespace quesail::sql::compiler

#define T3_REQUIRE(cond)                                                                       \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "T3_REQUIRE failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond     \
                << "\n";                                                                       \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)

namespace {

using namespace quesail::sql;
using namespace quesail::sql::cst;
using compiler::Dialect;

void collectNodesByKind(const GreenNode &node,
                        SyntaxKind kind,
                        std::vector<const GreenNode *> &out) {
  if (node.kind == kind) out.push_back(&node);
  for (const auto &ch : node.children) {
    if (std::holds_alternative<std::shared_ptr<const GreenNode>>(ch)) {
      if (const auto &sub = std::get<std::shared_ptr<const GreenNode>>(ch)) {
        collectNodesByKind(*sub, kind, out);
      }
    }
  }
}

void assertAllEightKernelsMatch(std::string_view s) {
  for (bool vt : {false, true}) {
    T3_REQUIRE(simd::skipAsciiWhitespaceSimd(s, 0, vt) ==
               simd::skipAsciiWhitespaceScalar(s, 0, vt));
  }
  for (bool stopCr : {false, true}) {
    T3_REQUIRE(simd::findLineEndSimd(s, 0, stopCr) == simd::findLineEndScalar(s, 0, stopCr));
  }
  for (bool nested : {false, true}) {
    T3_REQUIRE(simd::findBlockCommentInterestSimd(s, 0, nested) ==
               simd::findBlockCommentInterestScalar(s, 0, nested));
  }
  for (char q : {'\'', '"', '`', ']'}) {
    for (bool bs : {false, true}) {
      T3_REQUIRE(simd::skipPlainQuotedSimd(s, 0, q, bs) ==
                 simd::skipPlainQuotedScalar(s, 0, q, bs));
    }
  }
  T3_REQUIRE(simd::skipPlainAsciiWordSimd(s, 0) == simd::skipPlainAsciiWordScalar(s, 0));
  T3_REQUIRE(simd::validateAsciiPrefixSimd(s, 0) == simd::validateAsciiPrefixScalar(s, 0));
  T3_REQUIRE(simd::skipPlainScriptCharsSimd(s, 0) == simd::skipPlainScriptCharsScalar(s, 0));
  T3_REQUIRE(simd::countNewlinesSimd(s, 0, s.size()) ==
             simd::countNewlinesScalar(s, 0, s.size()));
}

void testSimdVsScalarParity() {
  std::cout << "simd_backend=" << simd::activeSimdBackendName() << "\n";

  // 1. All 256 byte values tested individually and at offsets 0..31.
  std::string allBytes;
  allBytes.reserve(256 + 64);
  for (int i = 0; i < 256; ++i) allBytes.push_back(static_cast<char>(i));
  for (int off = 0; off < 32; ++off) {
    for (int len = 0; len <= 130 && off + len <= static_cast<int>(allBytes.size()); ++len) {
      assertAllEightKernelsMatch(std::string_view(allBytes.data() + off, static_cast<std::size_t>(len)));
    }
  }

  // 2. Targeted patterns: alignments 0..31, lengths 0..130, NUL, UTF-8 Chinese/emoji, quotes,
  //    nested comments, CRLF, LF, CR, VT, FF, and plain ASCII word runs.
  std::vector<std::string> patterns;
  patterns.push_back(std::string("   \t\r\n\f\v  SELECT 1;"));
  patterns.push_back(std::string("plain_ascii_word_1234567890_XYZ_abc_DEF$rest"));
  patterns.push_back(std::string("hello world 'escaped '' quote' \\' \"dbl\" `bt` /* /* inner */ */"));
  patterns.push_back(std::string("utf8_中文测试_🚀🔥_end\0after_nul", 36));
  patterns.push_back(std::string(64, ' ') + "\r\n" + std::string(64, 'A') + "*");
  patterns.push_back(std::string(64, 'x') + "/" + std::string(64, 'y') + "\n");
  patterns.push_back(std::string(64, 'z') + "\v" + std::string(64, ' '));
  patterns.push_back(std::string(64, 'a') + "\\" + std::string(64, 'b') + "'");
  patterns.push_back(std::string(64, 'm') + "\r" + std::string(64, 'n') + "\n");

  for (const auto &pat : patterns) {
    const std::string padded = std::string(32, 'P') + pat + std::string(32, 'Q');
    for (std::size_t align = 0; align < 32; ++align) {
      for (std::size_t len = 0; len <= 130; ++len) {
        if (align + len > padded.size()) break;
        const std::string_view view(padded.data() + align, len);
        assertAllEightKernelsMatch(view);
      }
    }
  }

  // 3. Test countNewlinesSimd across > 255 * 32 bytes (exercises accumulator flush loops).
  std::string manyLines;
  manyLines.reserve(32000);
  for (int i = 0; i < 4000; ++i) {
    manyLines += (i % 3 == 0) ? "abc\n" : "1234567\r\n";
  }
  T3_REQUIRE(simd::countNewlinesSimd(manyLines, 0, manyLines.size()) ==
             simd::countNewlinesScalar(manyLines, 0, manyLines.size()));
  T3_REQUIRE(simd::countNewlinesSimd(manyLines, 17, manyLines.size() - 29) ==
             simd::countNewlinesScalar(manyLines, 17, manyLines.size() - 29));
  T3_REQUIRE(simd::countNewlinesSimd(manyLines, 50, 50) == 0);
  T3_REQUIRE(simd::countNewlinesSimd(manyLines, 100, 10) == 0);
  T3_REQUIRE(simd::countNewlinesSimd(manyLines, manyLines.size() + 5, manyLines.size() + 99) == 0);

  // 4. Test exact pos >= s.size() behavior across all kernels.
  const std::string_view sample = "SELECT 1;\n";
  T3_REQUIRE(simd::skipAsciiWhitespaceSimd(sample, sample.size(), false) == sample.size());
  T3_REQUIRE(simd::findLineEndSimd(sample, sample.size() + 3, true) == sample.size());
  T3_REQUIRE(simd::findBlockCommentInterestSimd(sample, sample.size(), true) == sample.size());
  T3_REQUIRE(simd::skipPlainQuotedSimd(sample, sample.size(), '\'', true) == sample.size());
  T3_REQUIRE(simd::skipPlainAsciiWordSimd(sample, sample.size()) == sample.size());
  T3_REQUIRE(simd::validateAsciiPrefixSimd(sample, sample.size()) == sample.size());
  T3_REQUIRE(simd::skipPlainScriptCharsSimd(sample, sample.size()) == sample.size());

  // 5. Verify exact stop positions for each special script char.
  const std::string_view specials = ";'\"`-/*#()\\$![]";
  for (char ch : specials) {
    const std::string buf = std::string(40, 'k') + ch + "tail";
    T3_REQUIRE(simd::skipPlainScriptCharsSimd(buf, 0) == 40);
    T3_REQUIRE(simd::skipPlainScriptCharsScalar(buf, 0) == 40);
  }
  for (int b = 0; b <= 0x20; ++b) {
    const std::string buf = std::string(35, 'z') + static_cast<char>(b) + "tail";
    T3_REQUIRE(simd::skipPlainScriptCharsSimd(buf, 0) == 35);
    T3_REQUIRE(simd::skipPlainScriptCharsScalar(buf, 0) == 35);
  }
  for (int b = 0x80; b <= 0xFF; ++b) {
    const std::string buf = std::string(33, 'a') + static_cast<char>(b) + "tail";
    T3_REQUIRE(simd::skipPlainScriptCharsSimd(buf, 0) == 33);
    T3_REQUIRE(simd::skipPlainScriptCharsScalar(buf, 0) == 33);
  }

  std::cout << "testSimdVsScalarParity: PASS\n";
}

void testLargeDumpSplitAndLexParity() {
  constexpr int kStmtCount = 3000;
  std::string dump;
  dump.reserve(kStmtCount * 160);
  struct ExpectedSpan {
    std::size_t begin = 0;
    std::size_t end = 0;
    std::size_t rawBegin = 0;
    std::size_t rawEnd = 0;
    std::string text;
  };
  std::vector<ExpectedSpan> expected;
  expected.reserve(kStmtCount);
  const std::string longPayload(88, 'x');
  for (int i = 0; i < kStmtCount; ++i) {
    const std::size_t rawBegin = dump.size();
    if (i % 10 == 0) {
      dump += "-- line comment number " + std::to_string(i) + " with padding text 0123456789\n";
    }
    if (i % 25 == 0) {
      dump += "/* block comment " + std::to_string(i) + " spanning plain ascii text */\n";
    }
    const std::size_t codeBegin = dump.size();
    const std::string stmtBody = "INSERT INTO logs (id, level, msg) VALUES (" +
                                 std::to_string(i) + ", 'INFO', '" + longPayload + "_" +
                                 std::to_string(i) + "')";
    dump += stmtBody;
    const std::size_t codeEnd = dump.size();
    dump += ";\n";
    const std::size_t rawEnd = codeEnd + 1;
    // After statement 0, rawBegin starts immediately after the previous ';'.
    const std::size_t adjRawBegin = (i == 0) ? rawBegin : expected.back().rawEnd;
    expected.push_back({codeBegin, codeEnd, adjRawBegin, rawEnd, stmtBody});
  }

  const auto flags =
      lexical::flagsForProfile({compiler::Dialect::PostgreSQL, compiler::SqlExtension::None});

  std::vector<lexical::FastStatementSpan> fastSpans;
  const auto t0 = std::chrono::steady_clock::now();
  const bool fastOk = lexical::scanSimpleStatementBoundaries(dump, flags, fastSpans);
  const auto t1 = std::chrono::steady_clock::now();
  const double fastMs = std::chrono::duration<double, std::milli>(t1 - t0).count();

  T3_REQUIRE(fastOk);
  T3_REQUIRE(fastSpans.size() == expected.size());

  for (std::size_t i = 0; i < fastSpans.size(); ++i) {
    T3_REQUIRE(fastSpans[i].begin == expected[i].begin);
    T3_REQUIRE(fastSpans[i].end == expected[i].end);
    T3_REQUIRE(fastSpans[i].rawBegin == expected[i].rawBegin);
    T3_REQUIRE(fastSpans[i].rawEnd == expected[i].rawEnd);
    T3_REQUIRE(fastSpans[i].terminated);
    const std::string_view fastText(dump.data() + fastSpans[i].begin,
                                      fastSpans[i].end - fastSpans[i].begin);
    T3_REQUIRE(fastText == expected[i].text);
  }

  // Full lexing parity check on the 3,000-statement dump (every keyword/string/number/comment
  // matches token stream structure with zero diagnostics).
  compiler::LanguageOptions opts;
  opts.limits.tokens = 200000;
  opts.limits.sourceBytes = 4 * 1024 * 1024;
  compiler::Compilation comp(compiler::Dialect::PostgreSQL, dump, opts, "<dump>");
  const auto l0 = std::chrono::steady_clock::now();
  compiler::lex(comp, /*opaqueComments=*/false, /*recoverSymbols=*/false);
  const auto l1 = std::chrono::steady_clock::now();
  const double lexMs = std::chrono::duration<double, std::milli>(l1 - l0).count();
  T3_REQUIRE(comp.diagnostics.empty());
  std::size_t semiCount = 0;
  std::size_t commentCount = 0;
  for (const auto &tk : comp.tokens) {
    if (tk.kind == compiler::TokenKind::Symbol && tk.value == ";") ++semiCount;
    else if (tk.kind == compiler::TokenKind::Comment) ++commentCount;
  }
  T3_REQUIRE(semiCount == static_cast<std::size_t>(kStmtCount));
  T3_REQUIRE(commentCount == static_cast<std::size_t>(kStmtCount / 10 + kStmtCount / 25));

  std::cout << "testLargeDumpSplitAndLexParity: stmts=" << kStmtCount
            << " bytes=" << dump.size()
            << " split_ms=" << fastMs
            << " lex_ms=" << lexMs
            << " tokens=" << comp.tokens.size()
            << " comments=" << commentCount << "\n";
}

void testSingleHugeBeginEndProcedure() {
  constexpr int kInnerCount = 85;

  // 3A. Oracle single BeginEndBlock (parser emits child UpdateClause GreenNode per statement).
  {
    std::string proc = "CREATE OR REPLACE PROCEDURE big_oracle_proc AS\nBEGIN\n";
    for (int i = 1; i <= kInnerCount; ++i) {
      proc += "  UPDATE metrics SET val = " + std::to_string(i * 10) +
              " WHERE bucket_id = " + std::to_string(i) + ";\n";
    }
    proc += "END;\n";

    const std::string needle = "SET val = 420 WHERE bucket_id = 42;";
    const std::string repl = "SET val = 99999 WHERE bucket_id = 42;";
    const std::size_t pos = proc.find(needle);
    T3_REQUIRE(pos != std::string::npos);

    std::string edited = proc;
    edited.replace(pos, needle.size(), repl);

    IncrementalBlockCstEngine engine(Dialect::Oracle, proc);
    const auto st = engine.update(edited);
    if (st.fellBackToFullReparse) {
      std::cerr << "oracle fallbackReason=" << st.fallbackReason << "\n";
    }
    T3_REQUIRE(!st.fellBackToFullReparse);
    const double ratio = st.greenNodeReuseRatio();
    std::cout << "single_begin_end_oracle: reusedGreenNodes=" << st.reusedGreenNodes << "/"
              << st.totalGreenNodes << " (" << (ratio * 100.0) << "%)"
              << " reusedBlocks=" << st.reusedBlocks << "/" << st.totalBlocks << "\n";
    T3_REQUIRE(ratio >= 0.75);
    const auto full = parseSqlCst(Dialect::Oracle, edited);
    T3_REQUIRE(full.green != nullptr);
    T3_REQUIRE(engine.greenRoot()->toText() == edited);
    T3_REQUIRE(greenNodesEqual(*engine.greenRoot(), *full.green));
  }

  // 3B. MySQL single BeginEndBlock (flat GreenToken body; verifies token-segment splicing).
  {
    std::string proc = "CREATE PROCEDURE big_mysql_proc()\nBEGIN\n";
    for (int i = 1; i <= kInnerCount; ++i) {
      proc += "  INSERT INTO audit_log (id, code) VALUES (" + std::to_string(i) +
              ", 'MSG_" + std::to_string(i) + "');\n";
    }
    proc += "END;\n";

    const std::string needle = "'MSG_42'";
    const std::string repl = "'UPDATED_MSG_42'";
    const std::size_t pos = proc.find(needle);
    T3_REQUIRE(pos != std::string::npos);

    std::string edited = proc;
    edited.replace(pos, needle.size(), repl);

    IncrementalBlockCstEngine engine(Dialect::MySQL, proc);
    const auto st = engine.update(edited);
    if (st.fellBackToFullReparse) {
      std::cerr << "oracle fallbackReason=" << st.fallbackReason << "\n";
    }
    T3_REQUIRE(!st.fellBackToFullReparse);
    T3_REQUIRE(st.reusedBlocks == static_cast<std::size_t>(kInnerCount - 1));
    T3_REQUIRE(st.reparsedBlocks == 1);
    std::cout << "single_begin_end_mysql: reusedGreenNodes=" << st.reusedGreenNodes << "/"
              << st.totalGreenNodes << " (" << (st.greenNodeReuseRatio() * 100.0) << "%)"
              << " reusedBlocks=" << st.reusedBlocks << "/" << st.totalBlocks << "\n";
    const auto full = parseSqlCst(Dialect::MySQL, edited);
    T3_REQUIRE(full.green != nullptr);
    T3_REQUIRE(engine.greenRoot()->toText() == edited);
    T3_REQUIRE(greenNodesEqual(*engine.greenRoot(), *full.green));
  }

  // 3C. Safety: editing inside an IF statement inside a procedure must fall back cleanly.
  {
    const std::string proc =
        "CREATE PROCEDURE guarded_proc()\nBEGIN\n"
        "  SET @x = 1;\n"
        "  IF @x = 1 THEN UPDATE t SET a = 2; END IF;\n"
        "  SET @y = 3;\n"
        "END;\n";
    std::string edited = proc;
    const std::size_t uPos = edited.find("a = 2");
    T3_REQUIRE(uPos != std::string::npos);
    edited.replace(uPos, 5, "a = 99");
    IncrementalBlockCstEngine engine(Dialect::MySQL, proc);
    const auto st = engine.update(edited);
    T3_REQUIRE(st.fellBackToFullReparse);
    const auto full = parseSqlCst(Dialect::MySQL, edited);
    T3_REQUIRE(greenNodesEqual(*engine.greenRoot(), *full.green));
  }

  std::cout << "testSingleHugeBeginEndProcedure: PASS\n";
}

void testWithMainQueryAndSingleCteSplicing() {
  // 4A. Multi-CTE query: edit trailing main SELECT WHERE clause.
  {
    const std::string base =
        "WITH c1 AS (SELECT id, org_id, total FROM orders WHERE status = 'paid'),\n"
        "     c2 AS (SELECT id, name FROM orgs WHERE active = 1),\n"
        "     c3 AS (SELECT org_id, COUNT(*) AS cnt FROM users GROUP BY org_id)\n"
        "SELECT c1.id, c2.name, c3.cnt\n"
        "FROM c1 JOIN c2 ON c1.org_id = c2.id JOIN c3 ON c1.org_id = c3.org_id\n"
        "WHERE c1.total > 100;\n";
    const std::string edited =
        "WITH c1 AS (SELECT id, org_id, total FROM orders WHERE status = 'paid'),\n"
        "     c2 AS (SELECT id, name FROM orgs WHERE active = 1),\n"
        "     c3 AS (SELECT org_id, COUNT(*) AS cnt FROM users GROUP BY org_id)\n"
        "SELECT c1.id, c2.name, c3.cnt\n"
        "FROM c1 JOIN c2 ON c1.org_id = c2.id JOIN c3 ON c1.org_id = c3.org_id\n"
        "WHERE c1.total > 500;\n";

    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, base);
    const auto oldRoot = engine.greenRoot();
    std::vector<const GreenNode *> oldCtes;
    collectNodesByKind(*oldRoot, SyntaxKind::CteDefinition, oldCtes);
    T3_REQUIRE(oldCtes.size() == 3);

    const auto st = engine.update(edited);
    if (st.fellBackToFullReparse) {
      std::cerr << "oracle fallbackReason=" << st.fallbackReason << "\n";
    }
    T3_REQUIRE(!st.fellBackToFullReparse);
    const auto newRoot = engine.greenRoot();
    std::vector<const GreenNode *> newCtes;
    collectNodesByKind(*newRoot, SyntaxKind::CteDefinition, newCtes);
    T3_REQUIRE(newCtes.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
      T3_REQUIRE(oldCtes[i] == newCtes[i]);
    }

    const auto full = parseSqlCst(Dialect::PostgreSQL, edited);
    T3_REQUIRE(full.green != nullptr);
    T3_REQUIRE(newRoot->toText() == edited);
    T3_REQUIRE(greenNodesEqual(*newRoot, *full.green));
    std::cout << "multi_cte_main_where: reusedGreenNodes=" << st.reusedGreenNodes << "/"
              << st.totalGreenNodes << " (" << (st.greenNodeReuseRatio() * 100.0) << "%)\n";
  }

  // 4B. Multi-CTE query: edit across main SELECT item list & alias (still reuses all 3 CTEs).
  {
    const std::string base =
        "WITH c1 AS (SELECT id, val FROM t1 WHERE a = 1),\n"
        "     c2 AS (SELECT id, val FROM t2 WHERE b = 2),\n"
        "     c3 AS (SELECT id, val FROM t3 WHERE c = 3)\n"
        "SELECT c1.id, c1.val FROM c1 JOIN c2 ON c1.id = c2.id WHERE c2.val > 10;\n";
    const std::string edited =
        "WITH c1 AS (SELECT id, val FROM t1 WHERE a = 1),\n"
        "     c2 AS (SELECT id, val FROM t2 WHERE b = 2),\n"
        "     c3 AS (SELECT id, val FROM t3 WHERE c = 3)\n"
        "SELECT c1.id, c2.val FROM c1 JOIN c2 ON c1.id = c2.id WHERE c2.val > 10;\n";

    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, base);
    const auto oldRoot = engine.greenRoot();
    std::vector<const GreenNode *> oldCtes;
    collectNodesByKind(*oldRoot, SyntaxKind::CteDefinition, oldCtes);
    T3_REQUIRE(oldCtes.size() == 3);

    const auto st = engine.update(edited);
    if (st.fellBackToFullReparse) {
      std::cerr << "oracle fallbackReason=" << st.fallbackReason << "\n";
    }
    T3_REQUIRE(!st.fellBackToFullReparse);
    std::vector<const GreenNode *> newCtes;
    collectNodesByKind(*engine.greenRoot(), SyntaxKind::CteDefinition, newCtes);
    T3_REQUIRE(newCtes.size() == 3);
    for (std::size_t i = 0; i < 3; ++i) {
      T3_REQUIRE(oldCtes[i] == newCtes[i]);
    }
    const auto full = parseSqlCst(Dialect::PostgreSQL, edited);
    T3_REQUIRE(greenNodesEqual(*engine.greenRoot(), *full.green));
    std::cout << "multi_cte_main_select: reusedGreenNodes=" << st.reusedGreenNodes << "/"
              << st.totalGreenNodes << " (" << (st.greenNodeReuseRatio() * 100.0) << "%)\n";
  }

  // 4C. Single-CTE query: edit inside the sole CTE body.
  {
    const std::string base =
        "WITH c1 AS (SELECT id, name, amount FROM orders WHERE amount > 100) "
        "SELECT * FROM c1;";
    const std::string edited =
        "WITH c1 AS (SELECT id, name, amount FROM orders WHERE amount > 2500) "
        "SELECT * FROM c1;";

    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, base);
    const auto oldRoot = engine.greenRoot();
    const auto st = engine.update(edited);
    if (st.fellBackToFullReparse) {
      std::cerr << "oracle fallbackReason=" << st.fallbackReason << "\n";
    }
    T3_REQUIRE(!st.fellBackToFullReparse);
    T3_REQUIRE(st.greenNodeReuseRatio() >= 0.50);
    const auto full = parseSqlCst(Dialect::PostgreSQL, edited);
    T3_REQUIRE(full.green != nullptr);
    T3_REQUIRE(engine.greenRoot()->toText() == edited);
    T3_REQUIRE(greenNodesEqual(*engine.greenRoot(), *full.green));

    // Confirm both outer SelectClause/FromClause and inner SelectClause/FromClause reused.
    std::vector<const GreenNode *> oldSelects;
    std::vector<const GreenNode *> newSelects;
    collectNodesByKind(*oldRoot, SyntaxKind::SelectClause, oldSelects);
    collectNodesByKind(*engine.greenRoot(), SyntaxKind::SelectClause, newSelects);
    T3_REQUIRE(oldSelects.size() == 2 && newSelects.size() == 2);
    T3_REQUIRE(oldSelects[0] == newSelects[0]);
    T3_REQUIRE(oldSelects[1] == newSelects[1]);

    std::cout << "single_cte_inner_where: reusedGreenNodes=" << st.reusedGreenNodes << "/"
              << st.totalGreenNodes << " (" << (st.greenNodeReuseRatio() * 100.0) << "%)\n";
  }

  std::cout << "testWithMainQueryAndSingleCteSplicing: PASS\n";
}

} // namespace

int main() {
  testSimdVsScalarParity();
  testLargeDumpSplitAndLexParity();
  testSingleHugeBeginEndProcedure();
  testWithMainQueryAndSingleCteSplicing();
  std::cout << "simd_subtree_incremental_test: all checks passed\n";
  return 0;
}
