// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cst_formatter_doc.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst::fmt_tree {

struct TreeFormatCallbacks {
  std::function<std::string(std::string_view body, unsigned nextDepth)> formatEmbeddedSql;
};

/**
 * Formats a single healthy CST Statement node by recursively walking its GreenNode
 * hierarchy and emitting Wadler-Lindig Doc nodes.
 * Every GreenToken and comment GreenTrivia is visited exactly once in preorder,
 * guaranteeing lossless output while deriving indentation from tree scope.
 */
int formatStatementTree(const GreenNode &stmtNode,
                        const compiler::FormatStyle &style,
                        unsigned depth,
                        fmt_doc::DocArena &arena,
                        std::vector<int> &leadingFileParts,
                        const TreeFormatCallbacks &callbacks,
                        bool *isRoutineOut = nullptr);

} // namespace quesail::sql::cst::fmt_tree
