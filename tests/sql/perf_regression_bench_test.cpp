// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/lexical_rules.hpp"
#include "quesail/sql/optimizer/query_graph.hpp"
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

using namespace quesail::sql;
namespace sc = quesail::sql::compiler;
namespace cst = quesail::sql::cst;
namespace opt = quesail::sql::optimizer;

static std::string build500StatementScript() {
  std::string sql;
  sql.reserve(48 * 1024);
  for (int i = 0; i < 500; ++i) {
    sql += "SELECT id, name, amount FROM orders WHERE tenant_id = ";
    sql += std::to_string(i);
    sql += " AND status = 'active';\n";
  }
  return sql;
}

int main() {
  // 1. SWAR 500-statement fast boundary scan matches and meets budget
  {
    const std::string script = build500StatementScript();
    const sc::DialectProfile profile{sc::Dialect::PostgreSQL, sc::SqlExtension::None};
    assert(lexical::supportsFastSimpleScriptSplit(profile));

    std::vector<lexical::FastStatementSpan> spans;
    const auto t0 = std::chrono::steady_clock::now();
    const bool ok = lexical::scanSimpleStatementBoundaries(
        script, lexical::flagsForProfile(profile), spans);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    assert(ok);
    assert(spans.size() == 500);
    assert(ms < 2000);
    for (std::size_t i = 0; i < spans.size(); ++i) {
      assert(spans[i].terminated);
      assert(spans[i].rawEnd > spans[i].rawBegin);
      const std::string_view stmt = std::string_view(script).substr(
          spans[i].rawBegin, spans[i].rawEnd - spans[i].rawBegin);
      assert(stmt.find("tenant_id = " + std::to_string(i)) != std::string_view::npos);
    }
    std::cout << "SWAR 500-stmt scan: " << ms << " ms (" << script.size() << " bytes)\n";
  }

  // 2. SqlQueryGraph incremental reuse + InputDurability fast-skips + cold compaction
  {
    opt::SqlQueryGraph graph;
    cst::BlockGreenCacheConfig bcfg;
    bcfg.maxEntries = 4;
    bcfg.maxBytes = 1024 * 1024;
    graph.setBlockCacheConfig(bcfg);

    const std::string uri = "file:///perf_bench.sql";
    std::string script;
    for (int i = 0; i < 12; ++i) {
      script += "SELECT " + std::to_string(i) + " FROM t_" + std::to_string(i) + ";\n";
    }
    graph.setDocumentDialect(uri, sc::Dialect::PostgreSQL);
    graph.setDocumentText(uri, script);
    opt::LintOptions lintOpts;
    lintOpts.enabled = true;
    (void)graph.analyzeScriptContext(uri, script, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts, false, false, false);
    (void)graph.analyzeScriptContext(uri, "  " + script, sc::Dialect::PostgreSQL, {}, nullptr, 1, {}, lintOpts, false, false, false);

    // Apply 20 incremental edits across distinct statements to trigger hot eviction + cold hits
    for (int k = 0; k < 20; ++k) {
      const int idx = k % 12;
      const std::string needle = "t_" + std::to_string(idx);
      const std::size_t pos = graph.parseCst(uri)->toText().find(needle);
      assert(pos != std::string::npos);
      const std::string rep = "t_" + std::to_string(idx);
      (void)graph.applyIncrementalEdit(uri, pos, pos + needle.size(), rep);
    }
    const auto st = graph.stats();
    assert(st.incrementalBlockEdits == 20);
    assert(st.durabilityFastSkips >= 1);
    assert(st.coldCompactedBlocks > 0);
    std::cout << "QueryGraph bench: edits=" << st.incrementalBlockEdits
              << " reusedBlocks=" << st.incrementalBlockReusedBlocks
              << " durabilitySkips=" << st.durabilityFastSkips
              << " coldCompacted=" << st.coldCompactedBlocks
              << " coldHits=" << st.coldBlockHits << "\n";
  }

  std::cout << "quesail-sql-perf-regression-bench passed\n";
  return 0;
}
