// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors

#include "quesail/sql/compiler/incremental.hpp"
#include "quesail/sql/compiler/incremental_script_cache.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

#define BLK_REQUIRE(cond)                                                                      \
  do {                                                                                         \
    if (!(cond)) {                                                                             \
      std::cerr << "BLK_REQUIRE failed at " << __FILE__ << ":" << __LINE__ << ": " << #cond    \
                << "\n";                                                                       \
      std::exit(1);                                                                            \
    }                                                                                          \
  } while (0)

namespace {

using namespace quesail::sql;
using namespace quesail::sql::cst;
using compiler::Dialect;

void assertMatchesFullParse(Dialect dialect,
                            const IncrementalBlockCstEngine &engine,
                            const std::string &expectedText,
                            compiler::LanguageOptions options = {}) {
  BLK_REQUIRE(engine.text() == expectedText);
  BLK_REQUIRE(engine.greenRoot() != nullptr);
  BLK_REQUIRE(engine.greenRoot()->toText() == expectedText);
  const auto full = parseSqlCst(dialect, expectedText, options);
  BLK_REQUIRE(full.green != nullptr);
  BLK_REQUIRE(full.green->toText() == expectedText);
  BLK_REQUIRE(greenNodesEqual(*engine.greenRoot(), *full.green));
}

void assertFallbackMatchesFull(Dialect dialect,
                               const std::string &initialSql,
                               const std::string &editedSql,
                               const char *label,
                               compiler::LanguageOptions options = {}) {
  IncrementalBlockCstEngine engine(dialect, initialSql, options);
  assertMatchesFullParse(dialect, engine, initialSql, options);

  const auto st = engine.update(editedSql);
  if (!st.fellBackToFullReparse) {
    std::cerr << "Expected safe fallback for case: " << label << "\n";
    std::exit(1);
  }
  BLK_REQUIRE(!st.fallbackReason.empty());
  BLK_REQUIRE(st.reusedGreenNodes == 0);
  BLK_REQUIRE(st.reusedBlocks == 0);
  BLK_REQUIRE(st.totalGreenNodes == st.reparsedGreenNodes);
  assertMatchesFullParse(dialect, engine, editedSql, options);
}

std::string buildLargePackageBody2000Lines(int routineCount) {
  std::string sql;
  sql.reserve(96000);
  sql += "CREATE OR REPLACE PACKAGE BODY enterprise_billing_pkg IS\n\n";
  for (int i = 1; i <= routineCount; ++i) {
    const std::string idx = std::to_string(i);
    const bool isFunc = (i % 2 == 0);
    if (isFunc) {
      sql += "  FUNCTION compute_bucket_" + idx + "(p_acct_id NUMBER, p_period NUMBER) RETURN NUMBER IS\n";
      sql += "    v_total NUMBER := 0;\n";
      sql += "    v_discount NUMBER := 0;\n";
      sql += "    v_tax NUMBER := 0;\n";
      sql += "    v_net NUMBER := 0;\n";
      sql += "    v_factor NUMBER := " + idx + ";\n";
      sql += "  BEGIN\n";
      sql += "    -- Calculate bucket " + idx + " subtotal across active line items\n";
      sql += "    SELECT COALESCE(SUM(amount), 0) INTO v_total FROM billing_items WHERE acct_id = p_acct_id AND bucket_id = " + idx + ";\n";
      sql += "    -- Apply tiered account discount policy\n";
      sql += "    v_discount := v_total * 0.05;\n";
      sql += "    v_tax := (v_total - v_discount) * 0.08;\n";
      sql += "    v_net := v_total - v_discount + v_tax + v_factor;\n";
      sql += "    -- Persist audit snapshot row for reconciliation\n";
      sql += "    INSERT INTO billing_audit (acct_id, bucket_id, period_id, net_amount) VALUES (p_acct_id, " + idx + ", p_period, v_net);\n";
      sql += "    -- Update cached bucket summary record\n";
      sql += "    UPDATE billing_summary SET last_net = v_net WHERE acct_id = p_acct_id AND bucket_id = " + idx + ";\n";
      sql += "    -- Record period metric entry\n";
      sql += "    UPDATE period_metrics SET computed_flag = 1 WHERE period_id = p_period AND bucket_id = " + idx + ";\n";
      sql += "    -- Verify positive net result for reporting\n";
      sql += "    v_net := v_net + p_period;\n";
      sql += "    -- Return finalized net amount\n";
      sql += "    RETURN v_net;\n";
      sql += "  END compute_bucket_" + idx + ";\n\n";
    } else {
      sql += "  PROCEDURE process_batch_" + idx + "(p_batch_id NUMBER, p_org_id NUMBER) IS\n";
      sql += "    v_count NUMBER := 0;\n";
      sql += "    v_status NUMBER := 1;\n";
      sql += "    v_retry NUMBER := 0;\n";
      sql += "    v_target NUMBER := " + idx + ";\n";
      sql += "    v_delta NUMBER := 10;\n";
      sql += "  BEGIN\n";
      sql += "    -- Begin batch " + idx + " processing stage\n";
      sql += "    SELECT COUNT(*) INTO v_count FROM invoice_queue WHERE batch_id = p_batch_id AND stage_id = " + idx + ";\n";
      sql += "    -- Mark queued rows as processing\n";
      sql += "    UPDATE invoice_queue SET state = 2 WHERE batch_id = p_batch_id AND stage_id = " + idx + ";\n";
      sql += "    -- Compute adjustment delta for batch records\n";
      sql += "    v_delta := v_count + v_target;\n";
      sql += "    -- Insert execution log entry\n";
      sql += "    INSERT INTO batch_log (batch_id, org_id, stage_id, item_count) VALUES (p_batch_id, p_org_id, " + idx + ", v_count);\n";
      sql += "    -- Update organization rolling counters\n";
      sql += "    UPDATE org_counters SET total_processed = total_processed + v_delta WHERE org_id = p_org_id;\n";
      sql += "    -- Refresh retry counter metadata\n";
      sql += "    v_retry := v_status + v_target;\n";
      sql += "    -- Archive completed staging marker\n";
      sql += "    INSERT INTO archive_markers (batch_id, stage_id, marker_val) VALUES (p_batch_id, " + idx + ", v_retry);\n";
      sql += "    -- Mark batch stage complete\n";
      sql += "    UPDATE invoice_queue SET state = 3 WHERE batch_id = p_batch_id AND stage_id = " + idx + ";\n";
      sql += "  END process_batch_" + idx + ";\n\n";
    }
  }
  sql += "END enterprise_billing_pkg;\n";
  return sql;
}

std::size_t countLines(std::string_view s) {
  std::size_t lines = 0;
  for (char ch : s) {
    if (ch == '\n') ++lines;
  }
  return lines;
}

void testMinimalEditRangeUtf8Safe() {
  {
    const std::string a = "SELECT '你好世界' FROM users;";
    const std::string b = "SELECT '你好宇宙' FROM users;";
    const auto edit = computeMinimalEditRange(a, b);
    std::string rebuilt = a;
    rebuilt.replace(edit.oldBegin, edit.oldEnd - edit.oldBegin, edit.replacement);
    BLK_REQUIRE(rebuilt == b);
    BLK_REQUIRE(detail::isValidUtf8Strict(edit.replacement));
  }
  {
    const std::string a = "SELECT 1;";
    const auto empty = computeMinimalEditRange(a, a);
    BLK_REQUIRE(empty.oldBegin == empty.oldEnd);
    BLK_REQUIRE(empty.replacement.empty());
  }
  {
    const std::string a = "SELECT 1;";
    const std::string b = "SELECT 1; SELECT 2;";
    const auto ins = computeMinimalEditRange(a, b);
    std::string rebuilt = a;
    rebuilt.replace(ins.oldBegin, ins.oldEnd - ins.oldBegin, ins.replacement);
    BLK_REQUIRE(rebuilt == b);
  }
  {
    const std::string a = "SELECT 12345 FROM t;";
    const std::string b = "SELECT 1 FROM t;";
    const auto del = computeMinimalEditRange(a, b);
    std::string rebuilt = a;
    rebuilt.replace(del.oldBegin, del.oldEnd - del.oldBegin, del.replacement);
    BLK_REQUIRE(rebuilt == b);
  }
}

void testEquivalenceAcrossEditKinds() {
  // 1. Single-line edit inside multi-statement script
  {
    const std::string init =
        "SELECT id, name FROM users WHERE org_id = 10;\n"
        "SELECT id, total FROM orders WHERE status = 'open';\n"
        "UPDATE metrics SET cnt = 5 WHERE metric_id = 1;\n";
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, init);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, init);

    const std::size_t pos = init.find("cnt = 5");
    BLK_REQUIRE(pos != std::string::npos);
    const auto st = engine.applyEdit(pos + 6, pos + 7, "999");
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedGreenNodes > 0);
    BLK_REQUIRE(st.reusedBlocks == 2);
    std::string expected = init;
    expected.replace(pos + 6, 1, "999");
    assertMatchesFullParse(Dialect::PostgreSQL, engine, expected);
  }

  // 2. Multi-line edit inside middle statement
  {
    const std::string init =
        "SELECT 1 FROM t1;\n"
        "SELECT\n  a,\n  b\nFROM t2\nWHERE x = 1;\n"
        "SELECT 3 FROM t3;\n";
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, init);
    const std::size_t pos = init.find("a,\n  b");
    BLK_REQUIRE(pos != std::string::npos);
    std::string next = init;
    next.replace(pos, 6, "a,\n  b,\n  c,\n  d");
    const auto st = engine.update(next);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks == 2);
    BLK_REQUIRE(st.reusedGreenNodes > 0);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, next);
  }

  // 3. Safe string literal content edit (does not touch quote boundaries)
  {
    const std::string init =
        "SELECT 1 FROM t1;\n"
        "SELECT id FROM users WHERE label = 'alpha_value';\n"
        "SELECT 2 FROM t2;\n";
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, init);
    std::string next = init;
    const std::size_t pos = next.find("alpha_value");
    next.replace(pos, 11, "beta_label_2");
    const auto st = engine.update(next);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks == 2);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, next);
  }

  // 4. Safe UTF-8 string literal edit
  {
    const std::string init =
        "SELECT 1 FROM t1;\n"
        "SELECT id FROM users WHERE note = '原始中文备注内容';\n"
        "SELECT 2 FROM t2;\n";
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, init);
    std::string next = init;
    const std::size_t pos = next.find("中文备注");
    next.replace(pos, std::string("中文备注").size(), "英文说明");
    const auto st = engine.update(next);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks == 2);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, next);
  }

  // 5. Safe comment text edits (line comment & block comment interior)
  {
    const std::string init =
        "SELECT 1 FROM t1;\n"
        "-- filter active customer records here\n"
        "SELECT id FROM users WHERE active = 1;\n"
        "/* secondary reporting lookup query */\n"
        "SELECT 2 FROM t2;\n";
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, init);
    std::string next1 = init;
    next1.replace(next1.find("active customer"), 15, "enabled partner");
    const auto st1 = engine.update(next1);
    BLK_REQUIRE(!st1.fellBackToFullReparse);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, next1);

    std::string next2 = next1;
    next2.replace(next2.find("reporting lookup"), 16, "analytics summary");
    const auto st2 = engine.update(next2);
    BLK_REQUIRE(!st2.fellBackToFullReparse);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, next2);
  }

  // 6. Insertion / deletion inside trailing trivia & EOF
  {
    const std::string init = "SELECT 1 FROM t1;\nSELECT 2 FROM t2;\n";
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, init);
    const std::string next = init + "  -- trailing comment\n";
    const auto st = engine.update(next);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks == 2);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, next);
  }
}

void testCteAndNestedBeginEndEquivalence() {
  // 1. Multi-CTE WITH query: editing inside CTE #7 reuses sibling CTEs and matches full parse
  {
    std::string sql = "WITH\n";
    for (int i = 1; i <= 10; ++i) {
      sql += "  cte_" + std::to_string(i) + " AS (SELECT id FROM " +
             (i == 1 ? std::string("users") : ("cte_" + std::to_string(i - 1))) +
             " WHERE score = " + std::to_string(i) + ")";
      if (i < 10) sql += ",";
      sql += "\n";
    }
    sql += "SELECT id FROM cte_10;";

    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, sql);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, sql);

    const auto blocks = engine.reusableBlocks();
    std::size_t cteCount = 0;
    for (const auto &b : blocks) {
      if (b.kind == CstBlockKind::CteDefinition) ++cteCount;
    }
    BLK_REQUIRE(cteCount == 10);

    std::string edited = sql;
    const std::size_t pos = edited.find("score = 7)");
    BLK_REQUIRE(pos != std::string::npos);
    edited.replace(pos + 8, 1, "777");
    const auto st = engine.update(edited);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks >= 9);
    BLK_REQUIRE(st.reusedGreenNodes > 0);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, edited);

    // Undo back to original hits BlockGreenCache
    const auto undoStats = engine.update(sql);
    BLK_REQUIRE(!undoStats.fellBackToFullReparse);
    BLK_REQUIRE(engine.blockCacheStats().hits > 0);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, sql);
  }

  // 2. Nested/sequential BEGIN...END compound blocks
  {
    std::string proc = "CREATE PROCEDURE nested_demo() IS\nBEGIN\n";
    for (int i = 1; i <= 8; ++i) {
      proc += "  BEGIN\n";
      proc += "    BEGIN v_x := " + std::to_string(i) + "; END;\n";
      proc += "  END;\n";
    }
    proc += "END;";

    IncrementalBlockCstEngine engine(Dialect::Oracle, proc);
    assertMatchesFullParse(Dialect::Oracle, engine, proc);

    const auto blocks = engine.reusableBlocks();
    std::size_t beginEndCount = 0;
    for (const auto &b : blocks) {
      if (b.kind == CstBlockKind::CompoundBeginEnd) ++beginEndCount;
    }
    BLK_REQUIRE(beginEndCount >= 16);

    std::string edited = proc;
    const std::size_t pos = edited.find("v_x := 5;");
    BLK_REQUIRE(pos != std::string::npos);
    edited.replace(pos + 7, 1, "555");
    const auto st = engine.update(edited);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks >= 7);
    BLK_REQUIRE(st.reusedGreenNodes > 0);
    assertMatchesFullParse(Dialect::Oracle, engine, edited);
  }
}

void testSafeInvalidationFallbacks() {
  const std::string base =
      "SELECT id FROM users WHERE name = 'alice';\n"
      "SELECT id FROM orders WHERE status = 'paid';\n"
      "SELECT 1 FROM dual;\n";

  // 1. Break a quote
  {
    std::string broken = base;
    broken.replace(broken.find("'alice'"), 7, "'alice");
    assertFallbackMatchesFull(Dialect::PostgreSQL, base, broken, "break quote");
  }
  // 2. Close/insert a quote inside literal
  {
    std::string broken = base;
    broken.replace(broken.find("alice"), 5, "al'ice");
    assertFallbackMatchesFull(Dialect::PostgreSQL, base, broken, "insert quote");
  }
  // 3. Open block comment /*
  {
    std::string broken = base;
    broken.replace(broken.find("orders"), 6, "/*orders");
    assertFallbackMatchesFull(Dialect::PostgreSQL, base, broken, "open block comment");
  }
  // 4. Insert line comment --
  {
    std::string broken = base;
    broken.replace(broken.find("paid"), 4, "--paid");
    assertFallbackMatchesFull(Dialect::PostgreSQL, base, broken, "insert line comment");
  }
  // 5. Alter dollar-quote tag $tag$
  {
    const std::string pg =
        "SELECT 1 FROM t1;\n"
        "SELECT $tag$hello world$tag$ FROM t2;\n"
        "SELECT 3 FROM t3;\n";
    std::string altered = pg;
    altered.replace(altered.find("$tag$"), 5, "$t2$");
    assertFallbackMatchesFull(Dialect::PostgreSQL, pg, altered, "alter dollar-quote tag");
  }
  // 6. Alter Oracle alternative quote q'[...]'
  {
    const std::string ora =
        "SELECT 1 FROM dual;\n"
        "SELECT q'[hello world]' FROM dual;\n"
        "SELECT 2 FROM dual;\n";
    std::string altered = ora;
    altered.replace(altered.find("q'["), 3, "q'{");
    assertFallbackMatchesFull(Dialect::Oracle, ora, altered, "alter oracle alt-quote");
  }
  // 7. Remove/mutate END keyword
  {
    const std::string pl =
        "BEGIN v_a := 1; END;\n"
        "BEGIN v_b := 2; END;\n";
    std::string altered = pl;
    altered.replace(altered.find("END;"), 3, "EN");
    assertFallbackMatchesFull(Dialect::Oracle, pl, altered, "mutate END keyword");
  }
  // 8. Alter WITH / AS structural keywords
  {
    const std::string withSql =
        "WITH c1 AS (SELECT 1), c2 AS (SELECT 2) SELECT * FROM c2;";
    std::string altered = withSql;
    altered.replace(altered.find("WITH"), 4, "WIT");
    assertFallbackMatchesFull(Dialect::PostgreSQL, withSql, altered, "mutate WITH keyword");
  }
  // 9. Alter DELIMITER directive
  {
    const std::string mysql =
        "SELECT 1;\n"
        "SELECT 2;\n";
    const std::string withDelim =
        "DELIMITER $$\nSELECT 1$$\nSELECT 2$$\nDELIMITER ;\n";
    assertFallbackMatchesFull(Dialect::MySQL, mysql, withDelim, "introduce DELIMITER");
  }
  // 10. Alter semicolon delimiter
  {
    std::string altered = base;
    altered.erase(altered.find(';'), 1);
    assertFallbackMatchesFull(Dialect::PostgreSQL, base, altered, "remove semicolon");
  }
  // 11. Alter parenthesis balance
  {
    std::string altered = base;
    altered.replace(altered.find("users"), 5, "users(");
    assertFallbackMatchesFull(Dialect::PostgreSQL, base, altered, "unbalanced paren");
  }
}

void testCacheBoundsAndEviction() {
  // 1. GreenNodeCache strict token/node/byte bounds & LRU eviction
  {
    GreenNodeCacheConfig cfg;
    cfg.maxTokens = 16;
    cfg.maxNodes = 12;
    cfg.maxBytes = 8 * 1024;
    GreenNodeCache cache(cfg);

    std::string script;
    for (int i = 0; i < 60; ++i) {
      script += "SELECT col_" + std::to_string(i) + ", val_" + std::to_string(i) +
                " FROM tbl_" + std::to_string(i) + " WHERE id = " + std::to_string(i) + ";\n";
    }
    const auto res = parseSqlCst(Dialect::PostgreSQL, script, {}, &cache);
    BLK_REQUIRE(res.green && res.green->toText() == script);

    const auto st = cache.stats();
    BLK_REQUIRE(st.cachedTokens <= cfg.maxTokens);
    BLK_REQUIRE(st.cachedNodes <= cfg.maxNodes);
    BLK_REQUIRE(st.cachedTokenBytes + st.cachedNodeBytes <= cfg.maxBytes);
    BLK_REQUIRE(st.tokenEvictions > 0);
    BLK_REQUIRE(st.nodeEvictions > 0);
  }

  // 2. GreenNodeCache tight byte-cap eviction
  {
    GreenNodeCacheConfig cfg;
    cfg.maxTokens = 10000;
    cfg.maxNodes = 10000;
    cfg.maxBytes = 2048;
    GreenNodeCache cache(cfg);

    std::string script;
    for (int i = 0; i < 40; ++i) {
      script += "SELECT long_column_name_" + std::to_string(i) + " FROM table_" +
                std::to_string(i) + ";\n";
    }
    const auto res = parseSqlCst(Dialect::PostgreSQL, script, {}, &cache);
    BLK_REQUIRE(res.green && res.green->toText() == script);
    const auto st = cache.stats();
    BLK_REQUIRE(st.cachedTokenBytes + st.cachedNodeBytes <= cfg.maxBytes);
    BLK_REQUIRE(st.tokenEvictions + st.nodeEvictions > 0);
  }

  // 3. BlockGreenCache bounded LRU eviction + invalidation
  {
    BlockGreenCacheConfig cfg;
    cfg.maxEntries = 4;
    cfg.maxBytes = 64 * 1024;
    BlockGreenCache blkCache(cfg);

    std::vector<std::string> slices;
    for (int i = 0; i < 12; ++i) {
      slices.push_back("SELECT " + std::to_string(i) + " FROM items;");
      auto parsed = parseSqlCst(Dialect::PostgreSQL, slices.back());
      BLK_REQUIRE(parsed.green && !parsed.green->children.empty());
      const auto &stmt = std::get<std::shared_ptr<const GreenNode>>(parsed.green->children[0]);
      blkCache.insert(1, CstBlockKind::Statement, slices.back(), stmt);
    }

    const auto st = blkCache.stats();
    BLK_REQUIRE(st.entries <= cfg.maxEntries);
    BLK_REQUIRE(st.approxBytes <= cfg.maxBytes);
    BLK_REQUIRE(st.evictions >= 8);

    // Most recent entry must still be present
    BLK_REQUIRE(blkCache.lookup(1, CstBlockKind::Statement, slices.back()) != nullptr);
    BLK_REQUIRE(blkCache.invalidateByText(slices.back()) == 1);
    BLK_REQUIRE(blkCache.lookup(1, CstBlockKind::Statement, slices.back()) == nullptr);
  }
}

void testLargePackageBody2000LinesReuseInvariant() {
  // 80 routines x ~25 lines = ~2,000+ lines of Oracle PACKAGE BODY
  const std::string pkgSql = buildLargePackageBody2000Lines(80);
  BLK_REQUIRE(countLines(pkgSql) >= 2000);

  IncrementalBlockCstEngine engine(Dialect::Oracle, pkgSql);
  assertMatchesFullParse(Dialect::Oracle, engine, pkgSql);

  const auto blocks = engine.reusableBlocks();
  std::size_t pkgMembers = 0;
  for (const auto &b : blocks) {
    if (b.kind == CstBlockKind::PackageMember) ++pkgMembers;
  }
  BLK_REQUIRE(pkgMembers >= 80);

  // Perform a localized single-line edit inside routine #40 (middle of 2,000-line package body)
  const std::string needle = "v_net := v_total - v_discount + v_tax + v_factor;";
  std::size_t searchFrom = pkgSql.find("FUNCTION compute_bucket_40");
  BLK_REQUIRE(searchFrom != std::string::npos);
  const std::size_t editPos = pkgSql.find(needle, searchFrom);
  BLK_REQUIRE(editPos != std::string::npos);

  const std::string replacement = "v_net := v_total - v_discount + v_tax + v_factor + 42;";
  const auto st = engine.applyEdit(editPos, editPos + needle.size(), replacement);

  BLK_REQUIRE(!st.fellBackToFullReparse);
  BLK_REQUIRE(st.reusedGreenNodes > 0);
  BLK_REQUIRE(st.totalGreenNodes > st.reusedGreenNodes);
  BLK_REQUIRE(st.greenNodeReuseRatio() > 0.60);
  BLK_REQUIRE(st.reusedBlocks >= 40);

  std::string expected = pkgSql;
  expected.replace(editPos, needle.size(), replacement);
  assertMatchesFullParse(Dialect::Oracle, engine, expected);
}

void testLosslessOnTruncatedAndErrorBlocks() {
  const std::vector<std::pair<Dialect, std::string>> samples = {
      {Dialect::PostgreSQL, ""},
      {Dialect::PostgreSQL, "   \r\n-- only comment\n/* block */  "},
      {Dialect::Oracle, "CREATE PROCEDURE broken() IS BEGIN v := 1;"},
      {Dialect::Oracle, "BEGIN BEGIN v := 1; END;"},
      {Dialect::PostgreSQL, "SELECT 'unterminated literal"},
      {Dialect::PostgreSQL, "SELECT /* unterminated comment"},
      {Dialect::MySQL, "SELECT ((a + b FROM t1;"},
      {Dialect::PostgreSQL, "WITH c1 AS (SELECT 1 FROM t1"},
  };

  for (const auto &sample : samples) {
    IncrementalBlockCstEngine engine(sample.first, sample.second);
    BLK_REQUIRE(engine.greenRoot() != nullptr);
    BLK_REQUIRE(engine.greenRoot()->toText() == sample.second);
    assertMatchesFullParse(sample.first, engine, sample.second);
  }

  // Truncate a valid PACKAGE BODY mid-routine and verify lossless + exact equivalence
  const std::string pkg = buildLargePackageBody2000Lines(12);
  IncrementalBlockCstEngine engine(Dialect::Oracle, pkg);
  const std::string truncated = pkg.substr(0, pkg.size() / 2);
  const auto st = engine.update(truncated);
  (void)st;
  BLK_REQUIRE(engine.greenRoot()->toText() == truncated);
  assertMatchesFullParse(Dialect::Oracle, engine, truncated);
}

void testIncrementalCompileCacheIntegration() {
  compiler::IncrementalCompileCache cache;
  GreenNodeCacheConfig nodeCfg;
  nodeCfg.maxTokens = 8192;
  nodeCfg.maxNodes = 4096;
  nodeCfg.maxBytes = 4 * 1024 * 1024;
  BlockGreenCacheConfig blkCfg;
  blkCfg.maxEntries = 256;
  blkCfg.maxBytes = 2 * 1024 * 1024;
  cache.configureBlockCstCache(nodeCfg, blkCfg);

  const std::string sql1 = buildLargePackageBody2000Lines(80);
  const std::size_t pos = sql1.find("compute_bucket_30");
  BLK_REQUIRE(pos != std::string::npos);
  const std::size_t linePos = sql1.find("v_tax := (v_total - v_discount) * 0.08;", pos);
  BLK_REQUIRE(linePos != std::string::npos);

  std::string sql2 = sql1;
  sql2.replace(linePos + 32, 6, "* 0.12");

  std::shared_ptr<const GreenNode> outGreen1;
  const auto initSt = cache.applySourceCstEdit(Dialect::Oracle, sql1, sql1, {}, &outGreen1);
  BLK_REQUIRE(outGreen1 != nullptr);
  BLK_REQUIRE(outGreen1->toText() == sql1);
  BLK_REQUIRE(initSt.totalGreenNodes > 0);

  std::shared_ptr<const GreenNode> outGreen2;
  const auto editSt = cache.applySourceCstEdit(Dialect::Oracle, sql1, sql2, {}, &outGreen2);
  BLK_REQUIRE(!editSt.fellBackToFullReparse);
  BLK_REQUIRE(editSt.greenNodeReuseRatio() > 0.60);
  BLK_REQUIRE(outGreen2 != nullptr);
  BLK_REQUIRE(outGreen2->toText() == sql2);
  const auto full = parseSqlCst(Dialect::Oracle, sql2);
  BLK_REQUIRE(greenNodesEqual(*outGreen2, *full.green));

  const auto stats = cache.stats();
  BLK_REQUIRE(stats.reusedGreenNodes == editSt.reusedGreenNodes);
  BLK_REQUIRE(stats.totalGreenNodes == editSt.totalGreenNodes);
  BLK_REQUIRE(stats.reusedBlocks == editSt.reusedBlocks);

  cache.clear();
  const auto afterClear = cache.stats();
  BLK_REQUIRE(afterClear.reusedGreenNodes == 0);
  BLK_REQUIRE(afterClear.totalGreenNodes == 0);
}

void testTwoClauseIncrementalSplice() {
  // 2-clause query: SELECT ... FROM ... (edit inside SELECT list and inside FROM clause).
  const std::string base = "SELECT a, b FROM users;";
  const std::string editSelect = "SELECT a, b, c FROM users;";
  const std::string editFrom = "SELECT a, b FROM accounts;";

  for (const auto &edited : {editSelect, editFrom}) {
    IncrementalCstSession session(Dialect::PostgreSQL, base);
    const CstEditRange diff = computeMinimalEditRange(base, edited);
    const auto st = session.applyEdit({{diff.oldBegin, diff.oldEnd}, diff.replacement});
    BLK_REQUIRE(session.text() == edited);
    BLK_REQUIRE(st.reusedInnerBlocks >= 1 || st.reusedSubtrees >= 1);
    BLK_REQUIRE(st.reusedNodeCount > 0);
    BLK_REQUIRE(st.totalNodeCount > st.reusedNodeCount);
    const auto full = parseSqlCst(Dialect::PostgreSQL, edited);
    BLK_REQUIRE(full.green != nullptr);
    BLK_REQUIRE(greenNodesEqual(*session.greenRoot(), *full.green));
  }
}

void testThousandStatementScriptAndMultiClauseReuse() {
  std::string script;
  script.reserve(64000);
  for (int i = 0; i < 1000; ++i) {
    script += "SELECT id, name FROM tbl_" + std::to_string(i) +
              " WHERE val = " + std::to_string(i) + ";\n";
  }

  const std::string needle = "WHERE val = 500;";
  const std::size_t pos = script.find(needle);
  BLK_REQUIRE(pos != std::string::npos);
  const std::string replacement = "WHERE val = 999999;";
  std::string edited = script;
  edited.replace(pos, needle.size(), replacement);

  // 1. IncrementalBlockCstEngine: > 99% GreenNode reuse across 1,000 statements.
  {
    IncrementalBlockCstEngine engine(Dialect::PostgreSQL, script);
    const auto st = engine.applyEdit(pos, pos + needle.size(), replacement);
    BLK_REQUIRE(!st.fellBackToFullReparse);
    BLK_REQUIRE(st.reusedBlocks == 999);
    BLK_REQUIRE(st.reparsedBlocks == 1);
    BLK_REQUIRE(st.totalGreenNodes > 0);
    BLK_REQUIRE(st.reusedGreenNodes > 0);
    const double ratio = st.greenNodeReuseRatio();
    std::cout << "1000-stmt block engine reuse: " << st.reusedGreenNodes << "/"
              << st.totalGreenNodes << " (" << (ratio * 100.0) << "%)\n";
    BLK_REQUIRE(ratio > 0.99);
    assertMatchesFullParse(Dialect::PostgreSQL, engine, edited);
  }

  // 2. IncrementalCstSession: > 99% GreenNode reuse via reusedNodeCount / totalNodeCount.
  {
    IncrementalCstSession session(Dialect::PostgreSQL, script);
    const auto st = session.applyEdit({{pos, pos + needle.size()}, replacement});
    BLK_REQUIRE(st.totalStatements == 1000);
    BLK_REQUIRE(st.reusedSubtrees == 999);
    BLK_REQUIRE(st.reparsedSubtrees == 1);
    BLK_REQUIRE(st.totalNodeCount > 0);
    const double ratio = static_cast<double>(st.reusedNodeCount) /
                         static_cast<double>(st.totalNodeCount);
    std::cout << "1000-stmt session reuse: " << st.reusedNodeCount << "/"
              << st.totalNodeCount << " (" << (ratio * 100.0) << "%)\n";
    BLK_REQUIRE(ratio > 0.99);
    BLK_REQUIRE(session.greenRoot()->toText() == edited);
    const auto full = parseSqlCst(Dialect::PostgreSQL, edited);
    BLK_REQUIRE(full.green != nullptr);
    BLK_REQUIRE(greenNodesEqual(*session.greenRoot(), *full.green));
  }

  // 3. Clause-level reuse inside a multi-clause SELECT statement.
  {
    const std::string qBase =
        "SELECT a, b FROM orders WHERE total > 10 GROUP BY a, b ORDER BY a LIMIT 5;";
    const std::string qEdited =
        "SELECT a, b FROM orders WHERE total > 250 GROUP BY a, b ORDER BY a LIMIT 5;";
    IncrementalCstSession session(Dialect::PostgreSQL, qBase);
    const CstEditRange diff = computeMinimalEditRange(qBase, qEdited);
    const auto st = session.applyEdit({{diff.oldBegin, diff.oldEnd}, diff.replacement});
    BLK_REQUIRE(st.reusedInnerBlocks >= 4);
    BLK_REQUIRE(st.reparsedInnerBlocks == 1);
    BLK_REQUIRE(st.reusedNodeCount > 0);
    BLK_REQUIRE(st.totalNodeCount > st.reusedNodeCount);
    const auto full = parseSqlCst(Dialect::PostgreSQL, qEdited);
    BLK_REQUIRE(full.green != nullptr);
    BLK_REQUIRE(greenNodesEqual(*session.greenRoot(), *full.green));
  }
}

void testIncrementalScriptContextSnapshotCache() {
  quesail::sql::compiler::IncrementalScriptSession session;
  const std::string base =
      "CREATE TABLE t_users (id INT PRIMARY KEY, name TEXT);\n"
      "ALTER TABLE t_users ADD COLUMN email TEXT;\n"
      "INSERT INTO t_users (id, name, email) VALUES (1, 'a', 'a@x.com');\n"
      "SELECT id, email FROM t_users WHERE id = 1;\n";
  const auto r1 = session.analyze(Dialect::PostgreSQL, base);
  const auto ref1 = checkSqlScript(Dialect::PostgreSQL, base);
  BLK_REQUIRE(r1.stats.totalStatements == 4);
  BLK_REQUIRE(r1.stats.reusedStatements == 0);
  BLK_REQUIRE(r1.stats.analyzedStatements == 4);
  BLK_REQUIRE(r1.result.ok() == ref1.ok());

  // Edit tail statement to reference a missing column; prefix 3 statements are reused.
  const std::string badTail =
      "CREATE TABLE t_users (id INT PRIMARY KEY, name TEXT);\n"
      "ALTER TABLE t_users ADD COLUMN email TEXT;\n"
      "INSERT INTO t_users (id, name, email) VALUES (1, 'a', 'a@x.com');\n"
      "SELECT id, missing_col FROM t_users WHERE id = 1;\n";
  const auto r2 = session.analyze(Dialect::PostgreSQL, badTail);
  const auto ref2 = checkSqlScript(Dialect::PostgreSQL, badTail);
  BLK_REQUIRE(r2.stats.reusedStatements == 3);
  BLK_REQUIRE(r2.stats.analyzedStatements == 1);
  BLK_REQUIRE(!r2.result.ok() && !ref2.ok());

  // Edit middle statement (DROP TABLE) invalidating only statements from index 2 onward.
  const std::string dropMid =
      "CREATE TABLE t_users (id INT PRIMARY KEY, name TEXT);\n"
      "ALTER TABLE t_users ADD COLUMN email TEXT;\n"
      "DROP TABLE t_users;\n"
      "SELECT id, email FROM t_users WHERE id = 1;\n";
  const auto r3 = session.analyze(Dialect::PostgreSQL, dropMid);
  const auto ref3 = checkSqlScript(Dialect::PostgreSQL, dropMid);
  BLK_REQUIRE(r3.stats.reusedStatements == 2);
  BLK_REQUIRE(r3.stats.analyzedStatements == 2);
  BLK_REQUIRE(!r3.result.ok() && !ref3.ok());

  // 100-statement DDL+DML script tail edit benchmark (< 2 ms, 99 reused, 1 analyzed).
  std::string script100;
  script100.reserve(8192);
  for (int i = 0; i < 49; ++i) {
    script100 += "CREATE TABLE t_" + std::to_string(i) + " (id INT PRIMARY KEY, val INT);\n";
    script100 += "INSERT INTO t_" + std::to_string(i) + " (id, val) VALUES (1, 10);\n";
  }
  script100 += "CREATE TABLE t_last (id INT PRIMARY KEY, val INT);\n";
  std::string script100A = script100 + "SELECT id, val FROM t_last WHERE id = 1;\n";
  std::string script100B = script100 + "SELECT id, val FROM t_last WHERE val > 5;\n";
  quesail::sql::compiler::IncrementalScriptSession benchSession;
  const auto warm = benchSession.analyze(Dialect::PostgreSQL, script100A);
  BLK_REQUIRE(warm.result.ok() && warm.stats.totalStatements == 100);
  const auto t0 = std::chrono::steady_clock::now();
  const auto inc = benchSession.analyze(Dialect::PostgreSQL, script100B);
  const auto t1 = std::chrono::steady_clock::now();
  const double elapsedMs =
      std::chrono::duration<double, std::milli>(t1 - t0).count();
  std::cout << "incremental_script_100_stmt_tail_edit_ms=" << elapsedMs
            << " reused=" << inc.stats.reusedStatements
            << " analyzed=" << inc.stats.analyzedStatements << "\n";
  BLK_REQUIRE(inc.result.ok());
  BLK_REQUIRE(inc.stats.reusedStatements == 99);
  BLK_REQUIRE(inc.stats.analyzedStatements == 1);
  BLK_REQUIRE(elapsedMs < 2.0);
}

} // namespace

int main() {
  testMinimalEditRangeUtf8Safe();
  testEquivalenceAcrossEditKinds();
  testCteAndNestedBeginEndEquivalence();
  testSafeInvalidationFallbacks();
  testCacheBoundsAndEviction();
  testLargePackageBody2000LinesReuseInvariant();
  testLosslessOnTruncatedAndErrorBlocks();
  testIncrementalCompileCacheIntegration();
  testTwoClauseIncrementalSplice();
  testThousandStatementScriptAndMultiClauseReuse();
  testIncrementalScriptContextSnapshotCache();
  std::cout << "incremental_block_cst_test: all checks passed\n";
  return 0;
}
