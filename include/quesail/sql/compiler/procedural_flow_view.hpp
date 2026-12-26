// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include "quesail/sql/compiler/source.hpp"
#include "quesail/sql/compiler/types.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace quesail::sql::compiler {

struct RoutineCompilation;

// Read-only DTO shielding optimizer flow analysis from RoutineModel / ProceduralAstNode.

enum class ProceduralFlowNodeKind : std::uint8_t {
  Other,
  Null,
  Block,
  If,
  Case,
  CaseWhen,
  While,
  Loop,
  Repeat,
  NumericFor,
  QueryFor,
  ArrayFor,
  MySqlSetAssignments,
  ExceptionHandler,
  TsqlTryCatch,
  CursorOpen,
  CursorClose,
  Sql
};

struct ProceduralFlowSymbol {
  std::string name;
  SourceRange origin{};
  SourceRange initializer{};
  bool isTrackedLocalVar = false;
  bool startsInitialized = true;
  bool isLocalVarOrParam = false;
};

struct ProceduralFlowCursor {
  std::string name;
  SourceRange origin{};
};

struct ProceduralFlowNode {
  ProceduralFlowNodeKind kind = ProceduralFlowNodeKind::Other;
  SourceRange origin{};
  SourceRange expression{};
  std::uint32_t target = 0;
  bool isPlainAssign = false;
  bool isDirectTerminator = false;
  bool hasSelectInto = false;
  bool hasElse = false;
  std::uint32_t cursorId = 0;
  std::uint32_t cursorVariable = 0;
  std::vector<std::uint32_t> cursorArgNodes;
  std::vector<std::uint32_t> initTargets;
  std::vector<std::uint32_t> constEraseTargets;
  std::vector<std::uint32_t> readTargets;
  std::vector<std::uint32_t> subtreeWriteTargets;
  std::vector<std::uint32_t> children;
  std::vector<std::uint32_t> otherwise;
  std::vector<std::uint32_t> handlers;
};

struct ProceduralFlowPackageMember {
  std::size_t declarationIndex = 0;
  std::uint32_t body = 0;
  SourceRange origin{};
};

struct ProceduralFlowProgram {
  SourceRange origin{};
  std::uint32_t rootBody = 0;
  bool checkSelectIntoNoHandler = false;
  std::vector<ProceduralFlowSymbol> symbols;
  std::vector<ProceduralFlowCursor> cursors;
  std::vector<ProceduralFlowNode> nodes;
  std::vector<ProceduralFlowPackageMember> oraclePackageMembers;

  bool hasExecutableBody() const noexcept {
    return rootBody != 0 && !nodes.empty();
  }
};

ProceduralFlowProgram extractProceduralFlowProgram(const RoutineCompilation &rc);

} // namespace quesail::sql::compiler
