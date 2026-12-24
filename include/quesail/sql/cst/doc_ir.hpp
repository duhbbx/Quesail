// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::cst::fmt_doc {

/**
 * Pure C++17 layout parameters for Wadler-Lindig Doc IR rendering.
 * Keeps include/quesail/sql/cst/ independent of the IDE formatter header.
 */
struct DocLayoutOptions {
  unsigned columnLimit = 100;
  unsigned tabWidth = 4;
  bool useTabs = false;
};

/**
 * Pure C++17 Wadler-Lindig document IR arena shared across CST formatting and
 * AST/IR pretty-printers. Supports Group/Indent/SoftLine/SoftBreak plus
 * Prettier-style IfBreak, Fill, LineSuffix, and HardLineLiteral combinators.
 *
 * renderDoc() precomputes a memoized flat-width table in O(n) so Group fit
 * probes avoid copying the entire command stack on deeply nested documents.
 */
struct DocArena {
  enum class Kind {
    Text,
    HardLine,
    HardLineLiteral,
    SoftLine,
    SoftBreak,
    Indent,
    Group,
    Concat,
    IfBreak,
    Fill,
    LineSuffix,
    TrailingComment
  };
  struct Node {
    Kind kind = Kind::Concat;
    std::string text;
    int indentDelta = 0;
    std::vector<int> children;
  };
  std::vector<Node> nodes;

  int text(std::string s);
  int hardLine();
  int hardLineLiteral();
  int softLine();
  int softBreak();
  int indent(int delta, int child);
  int group(int child);
  int concat(std::vector<int> children);
  int ifBreak(int brokenDoc, int flatDoc);
  int fill(std::vector<int> parts);
  int lineSuffix(std::string s);
  int join(int sep, const std::vector<int> &items);
  int trailingComment(int wrapIndent, std::string s);
};

std::string renderDoc(const DocArena &arena,
                      int rootDoc,
                      const DocLayoutOptions &options,
                      std::string_view eol = "\n");

} // namespace quesail::sql::cst::fmt_doc
