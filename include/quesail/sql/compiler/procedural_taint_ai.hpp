// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

enum class ProceduralAiKind {
  DeadBranch,
  UninitializedVariable,
  CursorLeak,
  ExceptionMissingRollback,
  DynamicSqlInjectionTaint
};

struct ProceduralAiFinding {
  ProceduralAiKind kind = ProceduralAiKind::DeadBranch;
  std::string code;
  std::string message;
  std::uint32_t nodeId = 0;
  int line = 0;
  std::string variableOrCursor;
  bool isSecurityCritical = false;
};

struct ProceduralAiReport {
  std::vector<ProceduralAiFinding> findings;
  std::vector<std::string> taintedVariables;
  std::vector<std::string> liveCursorsAtExit;
  std::size_t deadBranchCount = 0;
};

/**
 * Abstract interpretation & taint analysis pass over RvsdgRoutineGraph.
 * Detects dead conditional branches, uninitialized variable reads,
 * path-sensitive cursor leaks, exception handlers missing ROLLBACK/RAISE,
 * and dynamic SQL injection taint flows from routine inputs to exec sinks.
 */
ProceduralAiReport analyzeProceduralRvsdg(const RvsdgRoutineGraph &graph);

const char *proceduralAiKindName(ProceduralAiKind kind) noexcept;

} // namespace quesail::sql::compiler
