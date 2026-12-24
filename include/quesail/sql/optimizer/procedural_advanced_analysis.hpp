// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/ir/procedural_ir.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer {

enum class ProceduralRegionKind {
  Sequence,
  Branch,
  Loop,
  CursorLoop,
  ExceptionHandler
};

struct ProceduralRegion {
  std::uint32_t id = 0;
  ProceduralRegionKind kind = ProceduralRegionKind::Sequence;
  std::uint32_t parent = 0;
  std::vector<std::uint32_t> children;
  std::vector<ir::CfgBlockId> blocks;
  compiler::SourceRange range{};
  std::string label;
};

struct ProceduralRegionTree {
  std::vector<ProceduralRegion> regions;
  std::uint32_t root = 0;
};

struct SsaValueRef {
  compiler::ProceduralSymbolId symbolId = 0;
  std::uint32_t version = 0;
};

struct SsaPhiNode {
  ir::CfgBlockId blockId = ir::kInvalidCfgBlock;
  SsaValueRef result{};
  std::vector<std::pair<ir::CfgBlockId, SsaValueRef>> incoming;
};

struct SsaDefSite {
  ir::CfgBlockId blockId = ir::kInvalidCfgBlock;
  std::size_t stmtIndex = 0;
  SsaValueRef value{};
  std::vector<SsaValueRef> operandUses;
  compiler::SourceRange range{};
};

struct ProceduralSsaGraph {
  std::vector<SsaPhiNode> phis;
  std::vector<SsaDefSite> defs;
  std::unordered_map<compiler::ProceduralSymbolId, std::uint32_t> latestVersion;
  std::size_t trivialPhisEliminated = 0;
};

struct CursorToSetCandidate {
  ir::CfgBlockId loopBlock = ir::kInvalidCfgBlock;
  compiler::SourceRange range{};
  std::string cursorName;
  std::string dmlVerb;
  std::string suggestedRewrite;
  std::string rationale;
};

struct DynamicSqlTaintFinding {
  ir::CfgBlockId sinkBlock = ir::kInvalidCfgBlock;
  compiler::SourceRange sinkRange{};
  std::string sinkKind;
  std::string sourceSymbol;
  std::vector<std::string> propagationPath;
  std::string message;
};

struct ProceduralAdvancedReport {
  ProceduralRegionTree regions;
  ProceduralSsaGraph ssa;
  std::vector<CursorToSetCandidate> rbarCandidates;
  std::vector<DynamicSqlTaintFinding> taintFindings;
  std::vector<compiler::Diagnostic> diagnostics; // QSQL045 + QSQL046
};

ProceduralRegionTree buildProceduralRegionTree(const ir::ProceduralCfg &cfg);
ProceduralSsaGraph buildProceduralSsa(const ir::ProceduralCfg &cfg);

ProceduralAdvancedReport analyzeProceduralAdvanced(
    const compiler::RoutineCompilation &rc,
    std::string_view source);

ProceduralAdvancedReport analyzeProceduralAdvancedSql(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &langOpts = {});

} // namespace quesail::sql::optimizer
