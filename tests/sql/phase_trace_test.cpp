// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"

#include <cassert>
#include <cstdint>
#include <iostream>
#include <string>

int main() {
  using namespace quesail::sql::compiler;

  const std::string sql =
      "WITH active_orders AS ("
      "  SELECT o.id, o.customer_id, o.amount FROM orders o WHERE o.status = 'paid'"
      ") SELECT c.name, SUM(a.amount) AS total FROM customers c "
      "JOIN active_orders a ON a.customer_id = c.id GROUP BY c.name ORDER BY total DESC;";

  {
    LanguageOptions opts;
    auto comp = compile(Dialect::PostgreSQL, sql, opts);
    assert(comp != nullptr);
    assert(comp->ok());
    assert(!comp->phaseTrace.enabled);
    assert(comp->phaseTrace.phases.empty());
  }

  {
    LanguageOptions opts;
    opts.collectPhaseTrace = true;
    auto comp = compile(Dialect::PostgreSQL, sql, opts);
    assert(comp != nullptr);
    assert(comp->ok());
    assert(comp->phaseTrace.enabled);
    assert(comp->phaseTrace.sourceBytes == sql.size());
    assert(comp->phaseTrace.tokenCount > 10);
    assert(comp->phaseTrace.diagnosticCount == 0);
    assert(!comp->phaseTrace.phases.empty());

    bool sawLex = false;
    bool sawParse = false;
    bool sawCst = false;
    bool sawLower = false;
    bool sawValidate = false;
    bool sawTotal = false;
    for (std::size_t i = 0; i < comp->phaseTrace.phases.size(); ++i) {
      switch (comp->phaseTrace.phases[i].phase) {
      case CompilePhase::Lex:
        sawLex = true;
        assert(comp->phaseTrace.phases[i].itemCount == comp->phaseTrace.tokenCount);
        break;
      case CompilePhase::Parse:
        sawParse = true;
        break;
      case CompilePhase::CstBuild:
        sawCst = true;
        break;
      case CompilePhase::LowerAndAnalyze:
        sawLower = true;
        break;
      case CompilePhase::TypedDialectValidation:
        sawValidate = true;
        break;
      case CompilePhase::Total:
        sawTotal = true;
        break;
      }
    }
    assert(sawLex && sawParse && sawCst && sawLower && sawValidate && sawTotal);

    const std::string summary = comp->phaseTrace.formatSummary();
    assert(summary.find("lex=") != std::string::npos);
    assert(summary.find("parse=") != std::string::npos);
    assert(summary.find("cst_build=") != std::string::npos);
    assert(summary.find("lower_and_analyze=") != std::string::npos);

    const std::string json = comp->phaseTrace.toJson();
    assert(json.find("\"enabled\":true") != std::string::npos);
    assert(json.find("\"phase\":\"total\"") != std::string::npos);
  }

  std::cout << "quesail-sql-phase-trace: OK\n";
  return 0;
}
