// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/procedural_advanced_analysis.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

int main() {
  // 0. Registry exposes QSQL054 and QSQL055
  {
    const auto &reg = LintRuleRegistry::instance();
    assert(reg.findRule("QSQL054").has_value());
    assert(reg.findRule("lint.proc_rbar_cursor_loop").has_value());
    assert(reg.findRule("QSQL055").has_value());
    assert(reg.findRule("lint.proc_dynamic_sql_taint").has_value());
  }

  // 1. Dynamic SQL taint analysis (QSQL055) - unsanitized concat MUST flag
  {
    const std::string badSql =
        "CREATE OR REPLACE PROCEDURE find_user(p_name VARCHAR2) IS\n"
        "  v_sql VARCHAR2(200);\n"
        "BEGIN\n"
        "  v_sql := 'SELECT * FROM users WHERE name = ''' || p_name || '''';\n"
        "  EXECUTE IMMEDIATE v_sql;\n"
        "END;\n";
    const auto report = analyzeProceduralAdvancedSql(Dialect::Oracle, badSql);
    assert(!report.regions.regions.empty());
    bool hasTaint = false;
    for (const auto &d : report.diagnostics) {
      if (d.ruleId == "lint.proc_dynamic_sql_taint") hasTaint = true;
    }
    assert(hasTaint);

    // Live procedural flow integration emits QSQL055 with QuickFix and respects disabledRules
    const auto liveDiags = analyzeProceduralSql(Dialect::Oracle, badSql);
    bool liveHasTaint = false;
    bool liveHasQuickFix = false;
    for (const auto &d : liveDiags) {
      if (d.ruleId == "lint.proc_dynamic_sql_taint") {
        liveHasTaint = true;
        if (!d.quickFixes.empty() && d.quickFixes.front().id == "fix.proc_dynamic_sql_bind_params" &&
            !d.quickFixes.front().edits.empty()) {
          liveHasQuickFix = true;
        }
      }
    }
    assert(liveHasTaint);
    assert(liveHasQuickFix);

    LintOptions muted;
    muted.disabledRules.insert("lint.proc_dynamic_sql_taint");
    const auto mutedDiags = analyzeProceduralSql(Dialect::Oracle, badSql, {}, nullptr, {}, muted);
    for (const auto &d : mutedDiags) {
      assert(d.ruleId != "lint.proc_dynamic_sql_taint");
    }
  }

  // 2. Sanitized / parameterized dynamic SQL MUST NOT flag QSQL055
  {
    const std::string safeSql =
        "CREATE OR REPLACE PROCEDURE find_user_safe(p_id NUMBER) IS\n"
        "BEGIN\n"
        "  EXECUTE IMMEDIATE 'SELECT * FROM users WHERE id = :1' USING p_id;\n"
        "END;\n";
    const auto report = analyzeProceduralAdvancedSql(Dialect::Oracle, safeSql);
    for (const auto &d : report.diagnostics) {
      assert(d.ruleId != "lint.proc_dynamic_sql_taint");
    }
  }

  // 3. Braun et al. (2013) minimal SSA:
  //    (a) Variable unchanged across IF/ELSE diamond eliminates trivial Phi
  {
    quesail::sql::ir::ProceduralCfg cfg;
    cfg.entryBlock = 0;
    cfg.exitBlock = 3;
    ProceduralSymbol sym;
    sym.id = 1;
    sym.name = "x";
    sym.kind = SymbolKind::Variable;
    cfg.symbols.push_back(sym);

    cfg.blocks.resize(4);
    for (std::uint32_t i = 0; i < 4; ++i) cfg.blocks[i].id = i;
    cfg.blocks[0].succs.push_back({0, 1, quesail::sql::ir::CfgEdgeKind::TrueBranch});
    cfg.blocks[0].succs.push_back({0, 2, quesail::sql::ir::CfgEdgeKind::FalseBranch});
    cfg.blocks[1].preds = {0};
    cfg.blocks[1].succs.push_back({1, 3, quesail::sql::ir::CfgEdgeKind::Normal});
    cfg.blocks[2].preds = {0};
    cfg.blocks[2].succs.push_back({2, 3, quesail::sql::ir::CfgEdgeKind::Normal});
    cfg.blocks[3].preds = {1, 2};
    cfg.blocks[3].uses = {1};

    const auto tree = buildProceduralRegionTree(cfg);
    assert(tree.regions.size() == 5);
    assert(tree.regions[1].kind == ProceduralRegionKind::Branch);

    const auto ssa = buildProceduralSsa(cfg);
    assert(ssa.phis.empty());
    assert(ssa.trivialPhisEliminated >= 1);
  }
  //    (b) Variable redefined in one branch retains a real non-trivial Phi
  {
    quesail::sql::ir::ProceduralCfg cfg;
    cfg.entryBlock = 0;
    cfg.exitBlock = 3;
    ProceduralSymbol sym;
    sym.id = 1;
    sym.name = "x";
    sym.kind = SymbolKind::Variable;
    cfg.symbols.push_back(sym);

    cfg.blocks.resize(4);
    for (std::uint32_t i = 0; i < 4; ++i) cfg.blocks[i].id = i;
    cfg.blocks[0].succs.push_back({0, 1, quesail::sql::ir::CfgEdgeKind::TrueBranch});
    cfg.blocks[0].succs.push_back({0, 2, quesail::sql::ir::CfgEdgeKind::FalseBranch});
    cfg.blocks[1].preds = {0};
    cfg.blocks[1].succs.push_back({1, 3, quesail::sql::ir::CfgEdgeKind::Normal});
    quesail::sql::ir::CfgStatement assignStmt;
    assignStmt.kind = quesail::sql::ir::CfgStatementKind::Assign;
    assignStmt.defs = {1};
    cfg.blocks[1].stmts.push_back(assignStmt);
    cfg.blocks[2].preds = {0};
    cfg.blocks[2].succs.push_back({2, 3, quesail::sql::ir::CfgEdgeKind::Normal});
    cfg.blocks[3].preds = {1, 2};
    cfg.blocks[3].uses = {1};

    const auto ssa = buildProceduralSsa(cfg);
    assert(ssa.phis.size() == 1);
    assert(ssa.phis[0].blockId == 3);
    assert(ssa.phis[0].incoming.size() == 2);
  }

  std::cout << "quesail-sql-procedural-region-ssa-taint passed\n";
  return 0;
}
