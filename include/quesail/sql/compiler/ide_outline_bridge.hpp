// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

struct RoutineCompilation;

// Read-only facade keeping IDE outline builders decoupled from ASTContext and RoutineAst.
std::string outlineAstIdentifier(const Compilation &comp, IdentifierId id);
std::string outlineAstQualifiedName(const Compilation &comp, const QualifiedName &parts);
std::size_t outlineAstQueryCount(const Compilation &comp);
const Statement *outlineAstQueryAt(const Compilation &comp, QueryId id);
const Statement *outlineAstSingleStatement(const Compilation &comp);
SourceRange outlineAstExpressionRange(const Compilation &comp, ExprId id);
bool outlineAstExpressionInspect(const Compilation &comp,
                               ExprId id,
                               QueryId &outQuery,
                               std::vector<ExprId> &outOperands);
bool outlineAstMysqlArrayCastRanges(const Compilation &comp,
                                    ExprId id,
                                    SourceRange &outInputRange,
                                    SourceRange &outCastTypeOrigin);

std::size_t outlineRoutineOriginEnd(const RoutineCompilation &rc);
std::size_t outlineRoutineScriptEnd(const RoutineCompilation &rc);

struct RoutineOutlineNode {
  std::string label;
  SourceRange range{};
  std::vector<RoutineOutlineNode> children;
};

struct RoutineOutlineCallbacks {
  std::string_view source;
  std::function<bool(std::size_t depth)> hasRoom;
  std::function<std::string(SourceRange)> excerpt;
  std::function<SourceRange(SourceRange)> throughSemicolon;
  std::function<std::string(const std::vector<std::string> &)> joinName;
};

// Returns true if the routine/package body produced an outline root node.
bool buildRoutineOutlineNode(const RoutineCompilation &rc,
                             std::size_t offset,
                             const std::string &normalized,
                             const std::vector<Token> &tokens,
                             std::size_t tokenIndex,
                             const RoutineOutlineCallbacks &cb,
                             RoutineOutlineNode &outRoot);

} // namespace quesail::sql::compiler
