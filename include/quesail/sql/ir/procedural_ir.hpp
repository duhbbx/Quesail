// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::ir {

using CfgBlockId = std::uint32_t;
inline constexpr CfgBlockId kInvalidCfgBlock = std::numeric_limits<CfgBlockId>::max();

enum class CfgEdgeKind {
  Normal,
  TrueBranch,
  FalseBranch,
  LoopBack,
  LoopExit,
  Exception,
  Return
};

struct CfgEdge {
  CfgBlockId from = kInvalidCfgBlock;
  CfgBlockId to = kInvalidCfgBlock;
  CfgEdgeKind kind = CfgEdgeKind::Normal;
};

enum class CfgStatementKind {
  Assign,
  Return,
  Call,
  Sql,
  Commit,
  Rollback,
  CursorOpen,
  CursorFetch,
  CursorClose,
  Raise,
  Other
};

struct CfgStatement {
  CfgStatementKind kind = CfgStatementKind::Other;
  std::uint32_t astNode = 0;
  compiler::SourceRange origin{};
  std::vector<compiler::ProceduralSymbolId> defs;
  std::vector<compiler::ProceduralSymbolId> uses;
  compiler::ProceduralCursorId cursor = 0;
  bool isCommit = false;
  bool isBroadExceptionHandler = false;
};

struct BasicBlock {
  CfgBlockId id = kInvalidCfgBlock;
  std::vector<CfgBlockId> preds;
  std::vector<CfgEdge> succs;
  std::vector<CfgStatement> stmts;
  std::vector<compiler::ProceduralSymbolId> defs;
  std::vector<compiler::ProceduralSymbolId> uses;
  std::vector<compiler::ProceduralCursorId> cursorDefs;
  std::vector<compiler::ProceduralCursorId> cursorUses;
  bool inLoop = false;
  bool inExceptionHandler = false;
  bool hasCommit = false;
  bool isBroadExceptionHandler = false;
  compiler::SourceRange origin{};
};

struct CfgBuildStats {
  std::size_t astNodesVisited = 0;
  std::size_t blocksCreated = 0;
  std::size_t edgesCreated = 0;
  std::size_t loopsFound = 0;
  std::size_t exceptionHandlersFound = 0;
  bool truncated = false;
};

struct ProceduralCfg {
  CfgBlockId entryBlock = kInvalidCfgBlock;
  CfgBlockId exitBlock = kInvalidCfgBlock;
  std::vector<BasicBlock> blocks;
  std::vector<compiler::ProceduralSymbol> symbols;
  std::vector<compiler::ProceduralCursor> cursors;
  CfgBuildStats buildStats;
  compiler::SourceRange origin{};

  bool valid() const {
    return entryBlock != kInvalidCfgBlock && exitBlock != kInvalidCfgBlock &&
           entryBlock < blocks.size() && exitBlock < blocks.size();
  }
};

enum class ProceduralDataflowFindingKind {
  UnreachableBlock,
  UnusedVariable,
  UninitializedRead,
  ImplicitCommitInLoop,
  BroadExceptionSwallow,
  UnclosedCursor
};

struct ProceduralDataflowFinding {
  ProceduralDataflowFindingKind kind = ProceduralDataflowFindingKind::UnreachableBlock;
  compiler::ProceduralSymbolId symbolId = 0;
  compiler::ProceduralCursorId cursorId = 0;
  CfgBlockId blockId = kInvalidCfgBlock;
  compiler::SourceRange range{};
  std::string message;
};

struct ProceduralDataflowReport {
  std::vector<bool> reachable;
  std::vector<std::vector<bool>> mustInitIn;
  std::vector<std::vector<bool>> mayInitIn;
  std::vector<std::vector<bool>> liveOut;
  std::size_t reachingDefIterations = 0;
  std::size_t livenessIterations = 0;
  bool converged = true;
  std::vector<ProceduralDataflowFinding> findings;
};

/**
 * Build a dialect-neutral procedural Control-Flow Graph (CFG) over a compiled
 * RoutineCompilation (preferred; keeps optimizer callers off RoutineAst).
 */
ProceduralCfg buildProceduralCfg(const compiler::RoutineCompilation &rc,
                                 std::string_view source);

/**
 * Build a CFG for a specific Oracle package body member declaration.
 */
ProceduralCfg buildProceduralCfgForPackageMember(const compiler::RoutineCompilation &rc,
                                                 std::size_t declarationIndex,
                                                 std::string_view source);

/**
 * Build a dialect-neutral procedural Control-Flow Graph (CFG) over a parsed
 * RoutineAst and its backing UTF-8 source buffer.
 */
ProceduralCfg buildProceduralCfg(const compiler::RoutineAst &ast,
                                 std::string_view source);

/**
 * Build a CFG starting from a specific AST root node (e.g. an Oracle package
 * member body).
 */
ProceduralCfg buildProceduralCfgFromRoot(const compiler::RoutineAst &ast,
                                         std::uint32_t rootNodeId,
                                         std::string_view source);

/**
 * Build a dialect-neutral procedural Control-Flow Graph (CFG) directly from a
 * lossless Green CST without constructing RoutineAst or ASTContext.
 */
ProceduralCfg buildProceduralCfgFromCst(const cst::GreenNode &root,
                                        std::string_view source);

/**
 * Run iterative fixed-point reachability, must/may reaching-definitions
 * initialization, backward liveness, open-cursor tracking, and structural
 * safety checks over a ProceduralCfg.
 */
ProceduralDataflowReport analyzeProceduralCfg(const ProceduralCfg &cfg,
                                              std::size_t maxIterations = 64);

const char *cfgEdgeKindName(CfgEdgeKind kind);
const char *cfgStatementKindName(CfgStatementKind kind);
const char *proceduralDataflowFindingKindName(ProceduralDataflowFindingKind kind);

} // namespace quesail::sql::ir
