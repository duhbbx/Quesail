// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class RvsdgNodeKind {
  Simple,
  Gamma,
  Theta,
  TryCatch,
  Region,
  CursorLoop,
  GotoStateMachine
};

enum class StateEdgeKind {
  TxState,
  CursorState,
  SessionState,
  ExceptionState
};

struct StateEdge {
  StateEdgeKind kind = StateEdgeKind::TxState;
  std::string name;
  std::uint32_t fromNode = 0;
  std::uint32_t toNode = 0;
  bool reads = false;
  bool writes = false;
};

struct RvsdgStateAudit {
  std::string code;
  std::string message;
  std::uint32_t nodeId = 0;
  int line = 0;
  bool isWarning = false;
};

struct RvsdgExceptionBranch {
  std::string condition;
  std::vector<std::uint32_t> bodyNodes;
};

struct RvsdgNode {
  std::uint32_t id = 0;
  RvsdgNodeKind kind = RvsdgNodeKind::Simple;
  std::string text;
  std::string condition;
  std::string label;
  int line = 0;
  std::vector<std::uint32_t> children;
  std::vector<std::uint32_t> elseChildren;
  std::vector<RvsdgExceptionBranch> exceptionBranches;
  std::vector<std::string> cursorsOpened;
  std::vector<std::string> cursorsClosed;
  bool touchesTx = false;
  bool touchesSession = false;
};

struct RvsdgRoutineGraph {
  DialectProfile sourceProfile{};
  std::string routineName;
  std::string headerSql;
  std::vector<std::string> declarations;
  std::vector<RvsdgNode> nodes;
  std::vector<std::uint32_t> rootChildren;
  std::vector<StateEdge> stateEdges;
  std::vector<RvsdgStateAudit> audits;
  bool hadGoto = false;
  bool usedStateMachine = false;
};

struct RvsdgEmitResult {
  bool ok = false;
  std::string sql;
  std::vector<RvsdgStateAudit> audits;
  std::vector<std::string> notes;
};

RvsdgRoutineGraph buildProceduralRvsdg(DialectProfile source, std::string_view sql);

RvsdgEmitResult emitProceduralRvsdg(const RvsdgRoutineGraph &graph, DialectProfile target);

RvsdgEmitResult convertProceduralViaRvsdg(DialectProfile source,
                                          DialectProfile target,
                                          std::string_view sql);

bool proceduralTextContainsGoto(std::string_view sql);

} // namespace quesail::sql::compiler
