// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/lsp/server.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <atomic>
#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

namespace sc = quesail::sql::compiler;
namespace cst = quesail::sql::cst;
namespace opt = quesail::sql::optimizer;
namespace lsp = quesail::sql::lsp;

void check(bool cond, const std::string &msg) {
  if (!cond) {
    std::cerr << "FAIL: " << msg << "\n";
    throw std::runtime_error(msg);
  }
}

std::string buildLargePackageBody() {
  std::string sql = "CREATE OR REPLACE PACKAGE BODY hr.emp_pkg AS\n";
  for (int i = 0; i < 12; ++i) {
    sql += "  FUNCTION calc_bonus_" + std::to_string(i) + "(p_emp_id NUMBER) RETURN NUMBER IS\n";
    sql += "    v_base NUMBER := " + std::to_string(100 + i) + ";\n";
    sql += "  BEGIN\n";
    sql += "    IF p_emp_id > 0 THEN\n";
    sql += "      v_base := v_base + " + std::to_string(10 + i) + ";\n";
    sql += "    END IF;\n";
    sql += "    RETURN v_base;\n";
    sql += "  END calc_bonus_" + std::to_string(i) + ";\n\n";
  }
  sql += "END emp_pkg;\n";
  return sql;
}

std::string jsonEscape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (char c : s) {
    switch (c) {
    case '"': out += "\\\""; break;
    case '\\': out += "\\\\"; break;
    case '\n': out += "\\n"; break;
    case '\r': out += "\\r"; break;
    case '\t': out += "\\t"; break;
    default: out.push_back(c); break;
    }
  }
  return out;
}

void testIncrementalBlockEditPackageBody() {
  const std::string uri = "file:///oracle_emp_pkg.sql";
  const std::string initial = buildLargePackageBody();

  opt::SqlQueryGraph graph;
  graph.setDocumentDialect(uri, sc::Dialect::Oracle);
  graph.setDocumentText(uri, initial);
  const auto root0 = graph.parseCst(uri);
  check(root0 != nullptr, "Initial package body CST must parse");
  check(root0->toText() == initial, "Initial CST text must round-trip exactly");

  const std::string needle = "v_base := v_base + 15;";
  const std::size_t pos = initial.find(needle);
  check(pos != std::string::npos, "Target literal must exist in package body");
  const std::size_t numPos = initial.find("15", pos);
  check(numPos != std::string::npos, "Target number must exist in package body");

  const auto reuse = graph.applyIncrementalEdit(uri, numPos, numPos + 2, "99");
  std::string expected = initial;
  expected.replace(numPos, 2, "99");

  const auto incRoot = graph.cachedCst(uri, expected, sc::Dialect::Oracle, {});
  check(incRoot != nullptr, "cachedCst must return updated incremental GreenNode");
  check(incRoot->toText() == expected, "Incremental GreenNode text must match edited SQL");

  const auto full = cst::parseSqlCst(sc::Dialect::Oracle, expected);
  check(full.green != nullptr, "Full reference parse must succeed");
  check(cst::greenNodesEqual(*incRoot, *full.green),
        "Incremental block CST must be structurally identical to full parse");

  const auto st = graph.stats();
  check(st.incrementalBlockEdits == 1, "Expected 1 incremental block edit");
  check(st.incrementalBlockTotalNodes > 0, "Expected non-zero total green nodes");
  check(reuse.totalGreenNodes > 0, "Reuse stats must report total green nodes");
}

void testLevel1WhitespaceAndCommentEarlyCutoff() {
  const std::string uri = "file:///l1_cutoff.sql";
  const std::string base = "SELECT id FROM t WHERE id > 10 AND id > 2;";

  opt::SqlQueryGraph graph;
  graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uri, base);
  const auto d1 = graph.diagnostics(uri);
  const auto sem1 = graph.semanticTokenDigest(uri);
  const auto st1 = graph.stats();
  check(st1.cstRecomputes == 1 && st1.lintRecomputes == 1,
        "Initial diagnostics must run CST and lint once");

  const std::string insertWs = "   ";
  graph.applyIncrementalEdit(uri, 6, 6, insertWs);
  const auto d2 = graph.diagnostics(uri);
  const auto sem2 = graph.semanticTokenDigest(uri);
  const auto st2 = graph.stats();
  check(sem2 == sem1, "Whitespace edit must preserve semanticTokenDigest");
  check(st2.cstEarlyCutoffs >= st1.cstEarlyCutoffs + 1,
        "Whitespace incremental edit must increment cstEarlyCutoffs");
  check(st2.compileRecomputes == st1.compileRecomputes &&
            st2.lintRecomputes == st1.lintRecomputes,
        "Whitespace incremental edit must skip compile and lint recomputation");
  check(d2.size() == d1.size(), "Whitespace edit must preserve diagnostic count");

  const std::string comment = "-- formatting note\n";
  graph.applyIncrementalEdit(uri, 0, 0, comment);
  const auto d3 = graph.diagnostics(uri);
  const auto st3 = graph.stats();
  check(graph.semanticTokenDigest(uri) == sem1,
        "Comment edit must preserve semanticTokenDigest");
  check(st3.cstEarlyCutoffs >= st2.cstEarlyCutoffs + 1,
        "Comment incremental edit must increment cstEarlyCutoffs");
  check(st3.compileRecomputes == st1.compileRecomputes &&
            st3.lintRecomputes == st1.lintRecomputes,
        "Comment incremental edit must skip compile and lint recomputation");
  check(d3.size() == d1.size(), "Comment edit must preserve diagnostic count");
}

void testLevel2RoutineSignatureEarlyCutoff() {
  // 1. Oracle PACKAGE BODY member edit preserves signatureDigest
  {
    const std::string uri = "file:///l2_pkg.sql";
    const std::string initial = buildLargePackageBody();
    opt::SqlQueryGraph graph;
    graph.setDocumentDialect(uri, sc::Dialect::Oracle);
    graph.setDocumentText(uri, initial);
    (void)graph.parseCst(uri);

    const std::uint64_t sig0 = graph.signatureDigest(uri);
    const std::uint64_t sem0 = graph.semanticTokenDigest(uri);
    const std::uint64_t cut0 = graph.stats().signatureEarlyCutoffs;

    const std::size_t bodyLit = initial.find("v_base + 12;");
    check(bodyLit != std::string::npos, "Fixture body literal not found");
    const std::size_t numPos = initial.find("12", bodyLit);
    graph.applyIncrementalEdit(uri, numPos, numPos + 2, "42");

    check(graph.semanticTokenDigest(uri) != sem0,
          "Semantic literal edit must change semanticTokenDigest");
    check(graph.signatureDigest(uri) == sig0,
          "Editing inside PACKAGE BODY member BEGIN..END must preserve signatureDigest");
    check(graph.stats().signatureEarlyCutoffs == cut0 + 1,
          "Level-2 body edit must increment signatureEarlyCutoffs");

    // Changing parameter signature MUST change signatureDigest
    const std::string cur = graph.cachedCst(uri, initial.substr(0, numPos) + "42" + initial.substr(numPos + 2),
                                            sc::Dialect::Oracle, {})->toText();
    const std::size_t paramPos = cur.find("(p_emp_id NUMBER)");
    check(paramPos != std::string::npos, "Fixture parameter list not found");
    graph.applyIncrementalEdit(uri, paramPos + 1, paramPos + 16,
                               "p_emp_id NUMBER, p_tier NUMBER");
    check(graph.signatureDigest(uri) != sig0,
          "Changing PACKAGE BODY member parameter list must change signatureDigest");
  }

  // 2. Oracle standalone PROCEDURE with nested BEGIN..END, IF..END IF, CASE..END CASE
  {
    const std::string uri = "file:///l2_proc.sql";
    const std::string procSql =
        "CREATE OR REPLACE PROCEDURE adjust_pay(p_id NUMBER, p_rate NUMBER) IS\n"
        "  v_x NUMBER := 1;\n"
        "BEGIN\n"
        "  BEGIN\n"
        "    IF p_rate > 0 THEN\n"
        "      CASE p_rate WHEN 1 THEN v_x := 10; ELSE v_x := 20; END CASE;\n"
        "    END IF;\n"
        "  END;\n"
        "  v_x := v_x + 5;\n"
        "END adjust_pay;\n";
    opt::SqlQueryGraph graph;
    graph.setDocumentDialect(uri, sc::Dialect::Oracle);
    graph.setDocumentText(uri, procSql);
    (void)graph.parseCst(uri);
    const auto sig0 = graph.signatureDigest(uri);
    const std::size_t p5 = procSql.find("+ 5;");
    graph.applyIncrementalEdit(uri, p5 + 2, p5 + 3, "8");
    check(graph.signatureDigest(uri) == sig0,
          "Standalone Oracle PROCEDURE body edit must preserve signatureDigest");
    check(graph.stats().signatureEarlyCutoffs >= 1,
          "Standalone Oracle PROCEDURE body edit must increment signatureEarlyCutoffs");
  }

  // 3. PostgreSQL dollar-quoted FUNCTION body edit vs return type change
  {
    const std::string uri = "file:///l2_pg_fn.sql";
    const std::string fnSql =
        "CREATE OR REPLACE FUNCTION calc_tax(p_amt NUMERIC) RETURNS NUMERIC "
        "LANGUAGE plpgsql AS $$\n"
        "BEGIN\n"
        "  RETURN p_amt * 0.10;\n"
        "END;\n"
        "$$;\n";
    opt::SqlQueryGraph graph;
    graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
    graph.setDocumentText(uri, fnSql);
    (void)graph.parseCst(uri);
    const auto sig0 = graph.signatureDigest(uri);
    const std::size_t ratePos = fnSql.find("0.10");
    graph.applyIncrementalEdit(uri, ratePos, ratePos + 4, "0.18");
    check(graph.signatureDigest(uri) == sig0,
          "PostgreSQL $$ function body edit must preserve signatureDigest");
    check(graph.stats().signatureEarlyCutoffs >= 1,
          "PostgreSQL $$ function body edit must increment signatureEarlyCutoffs");

    const std::size_t retPos = fnSql.find("RETURNS NUMERIC");
    graph.applyIncrementalEdit(uri, retPos + 8, retPos + 15, "INTEGER");
    check(graph.signatureDigest(uri) != sig0,
          "Changing RETURNS type must change signatureDigest");
  }

  // 4. Non-routine SELECT statement MUST change signatureDigest
  {
    const std::string uri = "file:///l2_select.sql";
    const std::string sql = "SELECT a FROM t WHERE a = 1;";
    opt::SqlQueryGraph graph;
    graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
    graph.setDocumentText(uri, sql);
    (void)graph.parseCst(uri);
    const auto sig0 = graph.signatureDigest(uri);
    const std::size_t p1 = sql.find("1;");
    graph.applyIncrementalEdit(uri, p1, p1 + 1, "2");
    check(graph.signatureDigest(uri) != sig0,
          "Non-routine SELECT edit must change signatureDigest");
  }

  // 5. MySQL & SQL Server procedure body edits preserve signatureDigest
  {
    opt::SqlQueryGraph graph;
    const std::string mysqlUri = "file:///l2_mysql.sql";
    const std::string mysqlSql =
        "CREATE PROCEDURE p_inc(IN x INT) BEGIN SET x = x + 1; END;";
    graph.setDocumentDialect(mysqlUri, sc::Dialect::MySQL);
    graph.setDocumentText(mysqlUri, mysqlSql);
    (void)graph.parseCst(mysqlUri);
    const auto mysqlSig = graph.signatureDigest(mysqlUri);
    const std::size_t mp = mysqlSql.find("1;");
    graph.applyIncrementalEdit(mysqlUri, mp, mp + 1, "7");
    check(graph.signatureDigest(mysqlUri) == mysqlSig,
          "MySQL procedure body edit must preserve signatureDigest");

    const std::string mssqlUri = "file:///l2_mssql.sql";
    const std::string mssqlSql =
        "CREATE OR ALTER PROCEDURE dbo.p_echo @id INT AS BEGIN SELECT @id + 1; END;";
    graph.setDocumentDialect(mssqlUri, sc::Dialect::SQLServer);
    graph.setDocumentText(mssqlUri, mssqlSql);
    (void)graph.parseCst(mssqlUri);
    const auto mssqlSig = graph.signatureDigest(mssqlUri);
    const std::size_t sp = mssqlSql.find("1;");
    graph.applyIncrementalEdit(mssqlUri, sp, sp + 1, "9");
    check(graph.signatureDigest(mssqlUri) == mssqlSig,
          "SQL Server CREATE OR ALTER PROCEDURE body edit must preserve signatureDigest");
  }
}

void testCancelTokenAndEpochPreemption() {
  const auto none = opt::CancelToken::none();
  check(!none && !none.isCancelled(), "CancelToken::none() must be empty and uncancelled");

  opt::CancelSource src(7);
  const auto copy1 = src.token();
  const auto copy2 = copy1;
  check(static_cast<bool>(copy1) && !copy1.isCancelled() && copy1.epoch() == 7,
        "Fresh CancelToken must be active with expected epoch");
  src.cancel();
  check(copy1.isCancelled() && copy2.isCancelled(),
        "CancelSource::cancel() must cancel all CancelToken copies");

  opt::SqlQueryGraph graph;
  const std::string uriA = "file:///epoch_a.sql";
  const std::string uriB = "file:///epoch_b.sql";
  const auto a1 = graph.beginEpoch(uriA);
  const auto b1 = graph.beginEpoch(uriB);
  check(!a1.isCancelled() && !b1.isCancelled(), "Initial epochs must be uncancelled");

  const auto a2 = graph.beginEpoch(uriA);
  check(a1.isCancelled() && graph.isEpochCancelled(a1),
        "New epoch on same URI must cancel prior token");
  check(!a2.isCancelled() && !b1.isCancelled(),
        "New epoch on uriA must not cancel a2 or uriB");
  check(graph.stats().cancelledTasks >= 1,
        "Preempted epoch must increment cancelledTasks");

  // Cross-thread cancellation visibility
  std::atomic<bool> sawCancel{false};
  std::thread worker([&] {
    while (!a2.isCancelled()) {
      std::this_thread::yield();
    }
    sawCancel.store(true, std::memory_order_release);
  });
  graph.cancelActiveEpoch(uriA);
  worker.join();
  check(sawCancel.load(std::memory_order_acquire),
        "Worker thread must observe cancelActiveEpoch immediately");

  // Pre-cancelled token short-circuits analyzeScriptContext
  const auto cancelledBefore = graph.stats().cancelledTasks;
  const auto aborted = graph.analyzeScriptContext(
      uriA, "SELECT 1;", sc::Dialect::PostgreSQL, {}, nullptr, 0, {}, {},
      false, false, false, a2);
  check(!aborted.compilation, "Cancelled analyzeScriptContext must abort early");
  check(graph.stats().cancelledTasks >= cancelledBefore + 1,
        "Cancelled analyzeScriptContext must increment cancelledTasks");

  // removeDocument cancels active epoch
  graph.removeDocument(uriB);
  check(b1.isCancelled(), "removeDocument must cancel active epoch");
}

void testCachedCompilationAndOutlineReuse() {
  opt::SqlQueryGraph graph;
  const std::string uri = "file:///cache_reuse.sql";
  const std::string sql =
      "CREATE OR REPLACE PROCEDURE demo_proc(p_id NUMBER) IS\n"
      "BEGIN\n"
      "  NULL;\n"
      "END demo_proc;\n";

  graph.setDocumentDialect(uri, sc::Dialect::Oracle);
  graph.setDocumentText(uri, sql);
  check(!graph.cachedCompilation(uri), "cachedCompilation must initially be null");
  check(!graph.cachedOutline(uri).has_value(), "cachedOutline must initially be empty");

  const auto ctx = graph.analyzeScriptContext(
      uri, sql, sc::Dialect::Oracle, {}, nullptr, 1, {}, {}, true, false, false);
  check(ctx.compilation != nullptr, "analyzeScriptContext must produce compilation");
  const auto comp1 = graph.cachedCompilation(uri);
  check(comp1 != nullptr && comp1.get() == ctx.compilation.get(),
        "cachedCompilation must return the cached Compilation pointer");

  // Level-1 whitespace edit preserves cachedCompilation
  graph.applyIncrementalEdit(uri, 0, 0, "  ");
  check(graph.cachedCompilation(uri).get() == comp1.get(),
        "Level-1 whitespace edit must preserve cachedCompilation");

  // Outline populates cache and returns identical outline on subsequent lookup
  const auto out1 = graph.outline(uri);
  check(!out1.roots.empty(), "outline() must return roots for CREATE PROCEDURE");
  const auto outCached = graph.cachedOutline(uri);
  check(outCached.has_value() && outCached->roots.size() == out1.roots.size(),
        "cachedOutline must return populated outline after outline()");

  // Semantic edit invalidates both cachedCompilation and cachedOutline
  const std::size_t nullPos = sql.find("NULL;") + 2; // shifted by leading "  "
  graph.applyIncrementalEdit(uri, nullPos, nullPos + 4, "NULL");
  check(!graph.cachedOutline(uri).has_value(),
        "Edit must invalidate cachedOutline (byte offsets shifted/updated)");
  graph.applyIncrementalEdit(uri, nullPos, nullPos + 4, "SELECT 1");
  check(!graph.cachedCompilation(uri),
        "Semantic edit must invalidate cachedCompilation");
}

void testLspDidChangeIncrementalAndFullSync() {
  lsp::LspServerOptions opts;
  opts.defaultDialect = sc::Dialect::Oracle;
  lsp::SqlLspServer server(std::move(opts));
  server.handleMessage(R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{}})");

  const std::string uri = "file:///lsp_v2_pkg.sql";
  const std::string initial = buildLargePackageBody();
  server.handleMessage(
      std::string(R"({"jsonrpc":"2.0","method":"textDocument/didOpen","params":{"textDocument":{"uri":")") +
      uri + R"(","languageId":"oracle","version":1,"text":")" + jsonEscape(initial) + R"("}}})");

  // Incremental range edit inside member body (line 6: "    v_base := v_base + 10;")
  // Find exact line/col of "10" in line containing "v_base + 10;"
  const std::size_t target = initial.find("v_base + 10;");
  check(target != std::string::npos, "LSP target body literal not found");
  const std::size_t numOff = target + std::string("v_base + ").size();
  int line = 0;
  int col = 0;
  for (std::size_t i = 0; i < numOff; ++i) {
    if (initial[i] == '\n') {
      ++line;
      col = 0;
    } else {
      ++col;
    }
  }
  const std::string rangeMsg =
      std::string(R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":")") +
      uri + R"(","version":2},"contentChanges":[{"range":{"start":{"line":)" +
      std::to_string(line) + R"(,"character":)" + std::to_string(col) +
      R"(},"end":{"line":)" + std::to_string(line) + R"(,"character":)" +
      std::to_string(col + 2) + R"(}},"text":"55"}]}})";
  server.handleMessage(rangeMsg);
  const auto st1 = server.queryGraphStats();
  check(st1.incrementalBlockEdits >= 1,
        "LSP range didChange must route through SqlQueryGraph::applyIncrementalEdit");
  check(st1.signatureEarlyCutoffs >= 1,
        "LSP range edit inside routine body must trigger signatureEarlyCutoffs");

  // Whitespace-only incremental edit triggers Level-1 early cutoff
  const auto cutBefore = st1.cstEarlyCutoffs;
  const std::string wsMsg =
      std::string(R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":")") +
      uri + R"(","version":3},"contentChanges":[{"range":{"start":{"line":0,"character":0},"end":{"line":0,"character":0}},"text":"  "}]}})";
  server.handleMessage(wsMsg);
  const auto st2 = server.queryGraphStats();
  check(st2.cstEarlyCutoffs >= cutBefore + 1,
        "LSP whitespace range edit must trigger Level-1 cstEarlyCutoffs");

  // Full-text sync didChange uses computeMinimalEditRange -> applyIncrementalEdit
  std::string fullEdited = "  " + initial;
  const std::size_t pos10 = fullEdited.find("v_base + 10;");
  fullEdited.replace(pos10 + 9, 2, "88");
  const auto editsBefore = st2.incrementalBlockEdits;
  const std::string fullMsg =
      std::string(R"({"jsonrpc":"2.0","method":"textDocument/didChange","params":{"textDocument":{"uri":")") +
      uri + R"(","version":4},"contentChanges":[{"text":")" + jsonEscape(fullEdited) + R"("}]}})";
  server.handleMessage(fullMsg);
  const auto st3 = server.queryGraphStats();
  check(st3.incrementalBlockEdits >= editsBefore + 1,
        "LSP full-text didChange must route minimal diff through applyIncrementalEdit");

  // documentSymbol populates and reuses cachedOutline
  const std::string symMsg =
      std::string(R"({"jsonrpc":"2.0","id":2,"method":"textDocument/documentSymbol","params":{"textDocument":{"uri":")") +
      uri + R"("}}})";
  const auto r1 = server.handleMessage(symMsg);
  const auto r2 = server.handleMessage(symMsg);
  check(!r1.outgoingJsonMessages.empty() && !r2.outgoingJsonMessages.empty() &&
            r1.outgoingJsonMessages.front() == r2.outgoingJsonMessages.front(),
        "Repeated LSP documentSymbol must return identical cached outline");

  server.handleMessage(
      std::string(R"({"jsonrpc":"2.0","method":"textDocument/didClose","params":{"textDocument":{"uri":")") +
      uri + R"("}}})");
}

void testEarlyCutoffDiagnosticRemapAndDeepNestingSpan() {
  using namespace quesail::sql;
  optimizer::SqlQueryGraph graph;
  const std::string uri = "file:///early_cutoff_remap.sql";
  const std::string v1 = "SELECT DISTINCT a FROM t GROUP BY a;";
  optimizer::LintOptions lintOpts;
  lintOpts.enabled = true;
  const auto r1 = graph.analyzeScriptContext(
      uri, v1, compiler::Dialect::PostgreSQL, {}, nullptr, 0, {}, lintOpts,
      /*procedural=*/false, /*runScriptContext=*/false, /*computeQuickFixes=*/true);
  check(!r1.diagnostics.empty(), "Initial query must produce lint.redundant_distinct_with_group_by");
  const auto d1 = r1.diagnostics.front();
  const auto selPos1 = v1.find("SELECT");
  check(d1.range.begin == selPos1 && (d1.range.end - d1.range.begin) <= 10,
        "lint.redundant_distinct_with_group_by must point to first token only");

  // Insert leading newlines and Chinese comment (semantic tokens unchanged -> Early Cutoff!)
  const std::string prefix = "-- 头部中文注释\n\n    ";
  const std::string v2 = prefix + v1;
  const auto r2 = graph.analyzeScriptContext(
      uri, v2, compiler::Dialect::PostgreSQL, {}, nullptr, 0, {}, lintOpts,
      /*procedural=*/false, /*runScriptContext=*/false, /*computeQuickFixes=*/true);
  check(r2.usedEarlyCutoff, "Leading comment + whitespace edit must hit Early Cutoff");
  check(!r2.diagnostics.empty(), "Remapped Early Cutoff must retain diagnostics");
  const auto d2 = r2.diagnostics.front();
  const auto selPos2 = v2.find("SELECT");
  check(d2.range.begin == selPos2 && d2.range.end == selPos2 + 6,
        "Early Cutoff must remap diagnostic range to exact shifted byte offset");

  // Deep subquery nesting (>= 3 levels) must underline only the leading token, not the whole query
  const std::string deep =
      "SELECT * FROM (SELECT * FROM (SELECT * FROM (SELECT 1 AS x) t3) t2) t1;";
  const auto deepComp = compiler::compile(compiler::Dialect::PostgreSQL, deep);
  const auto deepDiags =
      optimizer::lintSql(compiler::Dialect::PostgreSQL, deep, *deepComp, nullptr, {}, lintOpts);
  bool sawDeep = false;
  for (const auto &d : deepDiags) {
    if (d.ruleId == "lint.deep_subquery_nesting") {
      sawDeep = true;
      check(d.range.end - d.range.begin <= 16,
            "lint.deep_subquery_nesting must highlight only the leading token, not the entire query");
    }
  }
  check(sawDeep, "Expected lint.deep_subquery_nesting diagnostic on 3-level nested subquery");
}

void testDurabilityAndColdBlockStats() {
  opt::SqlQueryGraph graph;
  cst::BlockGreenCacheConfig bcfg;
  bcfg.maxEntries = 2;
  bcfg.maxBytes = 1024 * 1024;
  graph.setBlockCacheConfig(bcfg);

  const auto rLow0 = graph.durabilityRevision(sc::InputDurability::Low);
  const auto rMed0 = graph.durabilityRevision(sc::InputDurability::Medium);
  const auto rHigh0 = graph.durabilityRevision(sc::InputDurability::High);

  const std::string uri = "file:///durability_cold.sql";
  const std::string sql = "SELECT 1; SELECT 2; SELECT 3; SELECT 4; SELECT 5;";
  graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uri, sql);
  check(graph.durabilityRevision(sc::InputDurability::Low) > rLow0, "setDocumentText must bump Low durability");
  check(graph.durabilityRevision(sc::InputDurability::Medium) == rMed0, "setDocumentText must not bump Medium durability");
  check(graph.durabilityRevision(sc::InputDurability::High) == rHigh0, "setDocumentText must not bump High durability");

  opt::LintOptions lintOpts;
  lintOpts.enabled = true;
  (void)graph.analyzeScriptContext(uri, sql, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts, false, false, false);
  (void)graph.analyzeScriptContext(uri, "  " + sql, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts, false, false, false);
  graph.applyIncrementalEdit(uri, 2 + sql.find('3'), 2 + sql.find('3') + 1, "33");
  const auto st = graph.stats();
  check(st.durabilityFastSkips >= 1, "Expected durabilityFastSkips >= 1 on whitespace-only re-check");
  check(st.coldCompactedBlocks >= 1, "Expected coldCompactedBlocks >= 1 when hot LRU overflows");
}

void testCstLintQueryGraphAndIncompleteSql() {
  opt::SqlQueryGraph graph;
  const std::string uri = "file:///cst_lint_fast.sql";
  const std::string sql = "SELECT * FROM users;";
  opt::LintOptions lintOpts;
  lintOpts.enabled = true;

  graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(uri, sql);
  graph.setLintOptions(lintOpts);

  const auto diags1 = graph.cstDiagnostics(uri);
  const auto st1 = graph.stats();
  check(st1.compileRecomputes == 0, "cstDiagnostics must not invoke full compile");
  check(st1.cstLintRecomputes == 1, "Expected 1 CST lint compute");
  check(!diags1.empty(), "Expected SELECT * CST lint diagnostic");

  graph.applyIncrementalEdit(uri, 0, 0, "  -- leading comment\n");
  const auto diags2 = graph.cstDiagnostics(uri);
  const auto st2 = graph.stats();
  check(st2.compileRecomputes == 0, "Whitespace/comment edit must keep compileRecomputes at 0");
  check(st2.cstLintEarlyCutoffs == st1.cstLintEarlyCutoffs + 1,
        "Whitespace/comment edit must trigger cstLintEarlyCutoffs");
  check(diags2.size() == diags1.size(), "Expected identical CST lint diagnostic count");

  const std::string broken = "SELECT *, FROM users WHERE id = ORDER BY id";
  const auto ctxRes = graph.analyzeScriptContext(
      "file:///cst_lint_broken.sql", broken, sc::Dialect::PostgreSQL, {}, nullptr, 1, {},
      lintOpts, false, false, false);
  bool sawCstRule = false;
  for (const auto &d : ctxRes.diagnostics) {
    if (d.ruleId.find("cst") != std::string::npos) sawCstRule = true;
  }
  check(sawCstRule, "Incomplete SQL analyzeScriptContext should surface zero-copy CST lint");
}

void testCstDirectModelLoweringInQueryGraph() {
  opt::SqlQueryGraph graph;
  graph.setPreferCstDirectModelLowering(true);
  check(graph.preferCstDirectModelLowering(), "Expected preferCstDirectModelLowering=true");

  opt::LintOptions lintOpts;
  lintOpts.enabled = true;

  const std::string uri = "file:///cst_direct_qg.sql";
  const std::string sql = "SELECT * FROM users u JOIN orders o ON u.id = o.user_id WHERE o.total > 10;";
  const auto directRes = graph.analyzeScriptContext(
      uri, sql, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts,
      /*procedural=*/false, /*runScriptContext=*/false, /*computeQuickFixes=*/false);
  check(directRes.compilation && directRes.compilation->ok(), "Direct QueryGraph compilation failed");
  check(directRes.compilation->model.roots.size() == 1 && directRes.compilation->usedStrictCstFastPath, "Direct QueryGraph should run strict-CST fast path");
  check(!directRes.compilation->parseArena_, "Direct QueryGraph must not retain ParseArena");
  const auto st1 = graph.stats();
  check(st1.cstDirectModelHits == 1, "Expected cstDirectModelHits == 1");
  const auto cached = graph.cachedCst(uri, sql, sc::Dialect::PostgreSQL, {});
  check(cached != nullptr && cached->toText() == sql, "Direct QueryGraph CST must stay byte-lossless");

  // Re-analyze after incremental edit reuses stored doc.cstRoot directly.
  const std::string editedUri = "file:///cst_direct_reuse.sql";
  const std::string baseSql = "SELECT id FROM users WHERE id > 1;";
  graph.setDocumentDialect(editedUri, sc::Dialect::PostgreSQL);
  graph.setDocumentText(editedUri, baseSql);
  graph.applyIncrementalEdit(editedUri, baseSql.find('1'), baseSql.find('1') + 1, "2");
  const std::string editedSql = "SELECT id FROM users WHERE id > 2;";
  const auto reuseRes = graph.analyzeScriptContext(
      editedUri, editedSql, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts,
      false, false, false);
  check(reuseRes.compilation && reuseRes.compilation->ok() && reuseRes.compilation->usedStrictCstFastPath && !reuseRes.compilation->parseArena_,
        "Reused Green CST direct analyzeScriptContext failed");
  check(graph.stats().cstDirectModelHits >= 2, "Expected cstDirectModelHits >= 2 on reused Green CST");

  // analyzeWithExternalCst honors preferCstDirectModelLowering=true.
  const auto extRes = graph.analyzeWithExternalCst(
      "file:///cst_direct_ext.sql", cached, sql, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts);
  check(extRes.totalStatements == 1 && extRes.cacheMisses + extRes.cacheHits == 1,
        "analyzeWithExternalCst direct mode failed");

  // Unsupported DDL falls back transparently to main parser.
  const auto fbRes = graph.analyzeScriptContext(
      "file:///cst_direct_fallback.sql",
      "CREATE INDEX idx_part ON users (dept) WHERE dept IS NOT NULL;",
      sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts,
      /*procedural=*/false, /*runScriptContext=*/false, /*computeQuickFixes=*/false);
  check(fbRes.compilation && fbRes.compilation->ok(), "Fallback QueryGraph compilation failed");
  check(!fbRes.compilation->usedStrictCstFastPath && !fbRes.compilation->parseArena_,
        "Fallback QueryGraph must use parser path and release ParseArena");
  check(graph.stats().cstDirectModelFallbacks == 1, "Expected cstDirectModelFallbacks == 1");
}

void testBrokenTrailingStatementCacheReuseAndCstLint() {
  opt::SqlQueryGraph graph;
  opt::LintOptions lintOpts;
  lintOpts.enabled = true;
  const std::string uri = "file:///broken_tail_50.sql";

  std::string prefix;
  for (int i = 0; i < 49; ++i) {
    prefix += "SELECT id FROM users WHERE id = " + std::to_string(i) + ";\n";
  }
  const std::string sql1 = prefix + "SELECT * FROM users WHERE ";
  const std::string sql2 = prefix + "SELECT * FROM users WHERE id = ";
  const std::string sql3 = prefix + "DELETE FROM users;";

  const auto cst1 = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, sql1, {});
  (void)graph.analyzeWithExternalCst(uri, cst1.green, sql1, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts);

  const auto cst2 = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, sql2, {});
  const auto res2 = graph.analyzeWithExternalCst(uri, cst2.green, sql2, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts);
  check(res2.cacheHits >= 49, "Expected >= 49 cache hits when editing broken trailing statement #50");
  bool sawSelectStar = false;
  for (const auto &d : res2.diagnostics) {
    if (d.ruleId == "select-star") sawSelectStar = true;
  }
  check(sawSelectStar, "Expected CST select-star lint on broken trailing statement #50");

  const auto cst3 = quesail::sql::cst::parseSqlCst(sc::Dialect::PostgreSQL, sql3, {});
  const auto res3 = graph.analyzeWithExternalCst(uri, cst3.green, sql3, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts);
  check(res3.cacheHits >= 49, "Expected >= 49 cache hits on trailing DELETE without WHERE");
  bool sawDmlNoWhere = false;
  for (const auto &d : res3.diagnostics) {
    if (d.ruleId == "dml-missing-where" || d.message.find("WHERE") != std::string::npos) {
      sawDmlNoWhere = true;
    }
  }
  check(sawDmlNoWhere, "Expected missing-WHERE lint on trailing DELETE statement");
}

} // namespace

int main() {
  try {
    testIncrementalBlockEditPackageBody();
    testLevel1WhitespaceAndCommentEarlyCutoff();
    testLevel2RoutineSignatureEarlyCutoff();
    testCancelTokenAndEpochPreemption();
    testCachedCompilationAndOutlineReuse();
    testLspDidChangeIncrementalAndFullSync();
    testEarlyCutoffDiagnosticRemapAndDeepNestingSpan();
    testDurabilityAndColdBlockStats();
    testCstLintQueryGraphAndIncompleteSql();
    testCstDirectModelLoweringInQueryGraph();
    testBrokenTrailingStatementCacheReuseAndCstLint();
    std::cout << "PASS query-graph-v2: IncrementalBlockCst, Two-Level Early Cutoff, CancelToken Preemption, Compilation/Outline Cache, LSP didChange\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "FAIL query-graph-v2: " << ex.what() << "\n";
    return 1;
  }
}
