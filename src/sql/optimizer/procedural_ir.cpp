// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/ir/procedural_ir.hpp"
#include <cctype>
#include <queue>
#include <set>
#include <unordered_map>

namespace quesail::sql::ir {
namespace {

using namespace compiler;

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

bool isTrackedLocalVar(const ProceduralSymbol &sym) {
  if (sym.id == 0 || sym.kind != SymbolKind::Variable) return false;
  if (sym.constant || sym.record || sym.sqlServerTableVariable) return false;
  if (sym.oracleCollectionType != 0 || sym.oracleRecordType != 0 || sym.oracleRefCursorType != 0)
    return false;
  if (!sym.name.empty() && sym.name.front() == '_') return false;
  return true;
}

bool startsInitialized(const ProceduralSymbol &sym) {
  if (!isTrackedLocalVar(sym)) return true;
  return sym.initializer.end > sym.initializer.begin;
}

} // namespace

ProceduralDataflowReport analyzeProceduralCfg(const ProceduralCfg &cfg,
                                              std::size_t maxIterations) {
  ProceduralDataflowReport report;
  const std::size_t nBlocks = cfg.blocks.size();
  const std::size_t nSyms = cfg.symbols.size();
  const std::size_t nCursors = cfg.cursors.size();
  if (nBlocks == 0 || !cfg.valid()) {
    return report;
  }

  // 1. Reachability BFS from entryBlock.
  report.reachable.assign(nBlocks, false);
  std::queue<CfgBlockId> work;
  report.reachable[cfg.entryBlock] = true;
  work.push(cfg.entryBlock);
  while (!work.empty()) {
    const CfgBlockId b = work.front();
    work.pop();
    for (const auto &edge : cfg.blocks[b].succs) {
      if (edge.to < nBlocks && !report.reachable[edge.to]) {
        report.reachable[edge.to] = true;
        work.push(edge.to);
      }
    }
  }

  // 2. Forward fixed-point must-init and may-init analysis.
  std::vector<bool> entryInit(nSyms, true);
  for (std::size_t i = 1; i < nSyms; ++i) {
    entryInit[i] = startsInitialized(cfg.symbols[i]);
    if (!entryInit[i]) {
      for (const auto &cur : cfg.cursors) {
        if (equalsIgnoreCase(cur.name, cfg.symbols[i].name)) {
          entryInit[i] = true;
          break;
        }
      }
    }
  }
  report.mustInitIn.assign(nBlocks, std::vector<bool>(nSyms, true));
  report.mayInitIn.assign(nBlocks, std::vector<bool>(nSyms, false));
  report.mustInitIn[cfg.entryBlock] = entryInit;
  report.mayInitIn[cfg.entryBlock] = entryInit;
  std::vector<std::vector<bool>> mustOut(nBlocks, std::vector<bool>(nSyms, true));
  std::vector<std::vector<bool>> mayOut(nBlocks, std::vector<bool>(nSyms, false));

  bool rdChanged = true;
  while (rdChanged && report.reachingDefIterations < maxIterations) {
    rdChanged = false;
    ++report.reachingDefIterations;
    for (std::size_t b = 0; b < nBlocks; ++b) {
      if (!report.reachable[b]) continue;
      if (b != cfg.entryBlock) {
        std::vector<bool> nextMust(nSyms, true);
        std::vector<bool> nextMay(nSyms, false);
        bool hasReachablePred = false;
        for (const auto p : cfg.blocks[b].preds) {
          if (p >= nBlocks || !report.reachable[p]) continue;
          if (!hasReachablePred) {
            nextMust = mustOut[p];
            nextMay = mayOut[p];
            hasReachablePred = true;
          } else {
            for (std::size_t s = 0; s < nSyms; ++s) {
              nextMust[s] = nextMust[s] && mustOut[p][s];
              nextMay[s] = nextMay[s] || mayOut[p][s];
            }
          }
        }
        if (hasReachablePred) {
          if (nextMust != report.mustInitIn[b] || nextMay != report.mayInitIn[b]) {
            report.mustInitIn[b] = std::move(nextMust);
            report.mayInitIn[b] = std::move(nextMay);
            rdChanged = true;
          }
        }
      }
      std::vector<bool> curMust = report.mustInitIn[b];
      std::vector<bool> curMay = report.mayInitIn[b];
      for (const auto d : cfg.blocks[b].defs) {
        if (d < nSyms) {
          curMust[d] = true;
          curMay[d] = true;
        }
      }
      if (curMust != mustOut[b] || curMay != mayOut[b]) {
        mustOut[b] = std::move(curMust);
        mayOut[b] = std::move(curMay);
        rdChanged = true;
      }
    }
  }
  if (rdChanged) report.converged = false;

  // 3. Backward fixed-point liveness analysis.
  report.liveOut.assign(nBlocks, std::vector<bool>(nSyms, false));
  std::vector<std::vector<bool>> liveIn(nBlocks, std::vector<bool>(nSyms, false));
  bool liveChanged = true;
  while (liveChanged && report.livenessIterations < maxIterations) {
    liveChanged = false;
    ++report.livenessIterations;
    for (std::size_t bi = nBlocks; bi > 0; --bi) {
      const std::size_t b = bi - 1;
      if (!report.reachable[b]) continue;
      std::vector<bool> nextOut(nSyms, false);
      for (const auto &edge : cfg.blocks[b].succs) {
        if (edge.to >= nBlocks || !report.reachable[edge.to]) continue;
        for (std::size_t s = 0; s < nSyms; ++s) {
          if (liveIn[edge.to][s]) nextOut[s] = true;
        }
      }
      std::vector<bool> cur = nextOut;
      const auto &stmts = cfg.blocks[b].stmts;
      for (auto it = stmts.rbegin(); it != stmts.rend(); ++it) {
        for (const auto d : it->defs) {
          if (d < nSyms) cur[d] = false;
        }
        for (const auto u : it->uses) {
          if (u < nSyms) cur[u] = true;
        }
      }
      if (nextOut != report.liveOut[b] || cur != liveIn[b]) {
        report.liveOut[b] = std::move(nextOut);
        liveIn[b] = std::move(cur);
        liveChanged = true;
      }
    }
  }
  if (liveChanged) report.converged = false;

  // 4. Forward may-be-open cursor tracking (along normal control-flow edges).
  std::vector<std::vector<bool>> openMayIn(nBlocks, std::vector<bool>(nCursors, false));
  std::vector<std::vector<bool>> openMayOut(nBlocks, std::vector<bool>(nCursors, false));
  std::unordered_map<ProceduralCursorId, std::pair<CfgBlockId, SourceRange>> firstOpen;
  for (std::size_t b = 0; b < nBlocks; ++b) {
    if (!report.reachable[b]) continue;
    for (const auto &st : cfg.blocks[b].stmts) {
      if (st.kind == CfgStatementKind::CursorOpen && st.cursor > 0 && st.cursor < nCursors) {
        if (firstOpen.find(st.cursor) == firstOpen.end()) {
          firstOpen.emplace(st.cursor, std::make_pair(static_cast<CfgBlockId>(b), st.origin));
        }
      }
    }
  }
  if (nCursors > 1) {
    bool curChanged = true;
    std::size_t curIter = 0;
    while (curChanged && curIter < maxIterations) {
      curChanged = false;
      ++curIter;
      for (std::size_t b = 0; b < nBlocks; ++b) {
        if (!report.reachable[b]) continue;
        std::vector<bool> state = openMayIn[b];
        for (const auto &st : cfg.blocks[b].stmts) {
          if (st.cursor == 0 || st.cursor >= nCursors) continue;
          if (st.kind == CfgStatementKind::CursorOpen) {
            state[st.cursor] = true;
          } else if (st.kind == CfgStatementKind::CursorClose) {
            state[st.cursor] = false;
          }
        }
        if (state != openMayOut[b]) {
          openMayOut[b] = state;
          curChanged = true;
        }
        for (const auto &edge : cfg.blocks[b].succs) {
          if (edge.to >= nBlocks || edge.kind == CfgEdgeKind::Exception) continue;
          for (std::size_t c = 1; c < nCursors; ++c) {
            if (state[c] && !openMayIn[edge.to][c]) {
              openMayIn[edge.to][c] = true;
              curChanged = true;
            }
          }
        }
      }
    }
  }

  // 5. Collect findings.
  std::vector<bool> symUsed(nSyms, false);
  std::vector<bool> uninitReported(nSyms, false);
  for (std::size_t b = 0; b < nBlocks; ++b) {
    const auto &block = cfg.blocks[b];
    if (b != cfg.exitBlock && !report.reachable[b] && !block.stmts.empty()) {
      report.findings.push_back(ProceduralDataflowFinding{
          ProceduralDataflowFindingKind::UnreachableBlock,
          0,
          0,
          static_cast<CfgBlockId>(b),
          block.stmts.front().origin,
          "Unreachable statement block after unconditional control transfer"});
      continue;
    }
    if (!report.reachable[b]) continue;

    if (block.isBroadExceptionHandler) {
      report.findings.push_back(ProceduralDataflowFinding{
          ProceduralDataflowFindingKind::BroadExceptionSwallow,
          0,
          0,
          static_cast<CfgBlockId>(b),
          block.origin,
          "Broad exception handler catches all errors without re-raising or rolling back"});
    }

    std::vector<bool> curInit = report.mustInitIn[b];
    for (const auto &st : block.stmts) {
      if (block.inLoop && st.isCommit) {
        report.findings.push_back(ProceduralDataflowFinding{
            ProceduralDataflowFindingKind::ImplicitCommitInLoop,
            0,
            0,
            static_cast<CfgBlockId>(b),
            st.origin,
            "COMMIT inside a procedural loop increases transaction overhead and breaks atomicity"});
      }
      for (const auto u : st.uses) {
        if (u == 0 || u >= nSyms) continue;
        symUsed[u] = true;
        if (!curInit[u] && !uninitReported[u] && isTrackedLocalVar(cfg.symbols[u])) {
          uninitReported[u] = true;
          report.findings.push_back(ProceduralDataflowFinding{
              ProceduralDataflowFindingKind::UninitializedRead,
              u,
              0,
              static_cast<CfgBlockId>(b),
              st.origin,
              "Procedural variable '" + cfg.symbols[u].name +
                  "' may be read before initialization"});
        }
      }
      for (const auto d : st.defs) {
        if (d < nSyms) curInit[d] = true;
      }
    }
  }

  for (std::size_t i = 1; i < nSyms; ++i) {
    if (!isTrackedLocalVar(cfg.symbols[i]) || symUsed[i]) continue;
    report.findings.push_back(ProceduralDataflowFinding{
        ProceduralDataflowFindingKind::UnusedVariable,
        static_cast<ProceduralSymbolId>(i),
        0,
        kInvalidCfgBlock,
        cfg.symbols[i].origin,
        "Procedural variable '" + cfg.symbols[i].name + "' is declared but never read"});
  }

  std::set<ProceduralCursorId> reportedCursors;
  for (std::size_t c = 1; c < nCursors; ++c) {
    if (openMayIn[cfg.exitBlock][c] || openMayOut[cfg.exitBlock][c]) {
      const auto it = firstOpen.find(static_cast<ProceduralCursorId>(c));
      const CfgBlockId openBlock = (it != firstOpen.end()) ? it->second.first : kInvalidCfgBlock;
      const SourceRange range =
          (it != firstOpen.end()) ? it->second.second : cfg.cursors[c].origin;
      if (reportedCursors.insert(static_cast<ProceduralCursorId>(c)).second) {
        report.findings.push_back(ProceduralDataflowFinding{
            ProceduralDataflowFindingKind::UnclosedCursor,
            0,
            static_cast<ProceduralCursorId>(c),
            openBlock,
            range,
            "Cursor '" + cfg.cursors[c].name +
                "' is opened but may not be closed on all exit paths"});
      }
    }
  }

  return report;
}

const char *cfgEdgeKindName(CfgEdgeKind kind) {
  switch (kind) {
  case CfgEdgeKind::Normal: return "normal";
  case CfgEdgeKind::TrueBranch: return "true";
  case CfgEdgeKind::FalseBranch: return "false";
  case CfgEdgeKind::LoopBack: return "loop_back";
  case CfgEdgeKind::LoopExit: return "loop_exit";
  case CfgEdgeKind::Exception: return "exception";
  case CfgEdgeKind::Return: return "return";
  }
  return "unknown";
}

const char *cfgStatementKindName(CfgStatementKind kind) {
  switch (kind) {
  case CfgStatementKind::Assign: return "assign";
  case CfgStatementKind::Return: return "return";
  case CfgStatementKind::Call: return "call";
  case CfgStatementKind::Sql: return "sql";
  case CfgStatementKind::Commit: return "commit";
  case CfgStatementKind::Rollback: return "rollback";
  case CfgStatementKind::CursorOpen: return "cursor_open";
  case CfgStatementKind::CursorFetch: return "cursor_fetch";
  case CfgStatementKind::CursorClose: return "cursor_close";
  case CfgStatementKind::Raise: return "raise";
  case CfgStatementKind::Other: return "other";
  }
  return "unknown";
}

const char *proceduralDataflowFindingKindName(ProceduralDataflowFindingKind kind) {
  switch (kind) {
  case ProceduralDataflowFindingKind::UnreachableBlock: return "unreachable_block";
  case ProceduralDataflowFindingKind::UnusedVariable: return "unused_variable";
  case ProceduralDataflowFindingKind::UninitializedRead: return "uninitialized_read";
  case ProceduralDataflowFindingKind::ImplicitCommitInLoop: return "implicit_commit_in_loop";
  case ProceduralDataflowFindingKind::BroadExceptionSwallow: return "broad_exception_swallow";
  case ProceduralDataflowFindingKind::UnclosedCursor: return "unclosed_cursor";
  }
  return "unknown";
}

} // namespace quesail::sql::ir
