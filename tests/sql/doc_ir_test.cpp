// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/doc_ir.hpp"
#include <cassert>
#include <chrono>
#include <iostream>
#include <string>
#include <vector>

using namespace quesail::sql::cst::fmt_doc;

static void testGroupAndIfBreak() {
  DocLayoutOptions style;
  style.columnLimit = 40;

  DocArena arena;
  const int items = arena.concat({
      arena.text("a"),
      arena.text(","),
      arena.softLine(),
      arena.text("b"),
      arena.text(","),
      arena.softLine(),
      arena.text("c"),
      arena.ifBreak(arena.text(","), arena.text("")),
  });
  const int shortDoc = arena.group(arena.concat({
      arena.text("f("),
      arena.indent(2, arena.concat({arena.softBreak(), items})),
      arena.softBreak(),
      arena.text(")"),
  }));
  const std::string flatOut = renderDoc(arena, shortDoc, style, "\n");
  assert(flatOut == "f(a, b, c)");

  // Force break with long identifiers
  DocArena arena2;
  const int longItems = arena2.concat({
      arena2.text("very_long_column_alpha"),
      arena2.text(","),
      arena2.softLine(),
      arena2.text("very_long_column_beta"),
      arena2.text(","),
      arena2.softLine(),
      arena2.text("very_long_column_gamma"),
      arena2.ifBreak(arena2.text(","), arena2.text("")),
  });
  const int brokenDoc = arena2.group(arena2.concat({
      arena2.text("SELECT("),
      arena2.indent(2, arena2.concat({arena2.softBreak(), longItems})),
      arena2.softBreak(),
      arena2.text(")"),
  }));
  const std::string brokenOut = renderDoc(arena2, brokenDoc, style, "\n");
  const std::string expected =
      "SELECT(\n"
      "  very_long_column_alpha,\n"
      "  very_long_column_beta,\n"
      "  very_long_column_gamma,\n"
      ")";
  assert(brokenOut == expected);
}

static void testFillAndLineSuffix() {
  DocLayoutOptions style;
  style.columnLimit = 40;

  DocArena arena;
  const int fillDoc = arena.fill({
      arena.text("alpha_col"),
      arena.softLine(),
      arena.text("beta_column"),
      arena.softLine(),
      arena.text("gamma_column"),
      arena.softLine(),
      arena.text("delta_column"),
  });
  const std::string filled = renderDoc(arena, fillDoc, style, "\n");
  assert(filled.find('\n') != std::string::npos);
  assert(filled.find("alpha_col beta_column gamma_column") != std::string::npos);
  assert(filled.find("\ndelta_column") != std::string::npos);

  // LineSuffix flushes immediately before the next emitted newline
  DocArena arena2;
  const int doc = arena2.concat({
      arena2.text("SELECT id"),
      arena2.lineSuffix(" -- pk"),
      arena2.text(", name"),
      arena2.hardLine(),
      arena2.text("FROM users"),
      arena2.lineSuffix(" -- main table"),
  });
  const std::string out = renderDoc(arena2, doc, style, "\n");
  assert(out == "SELECT id, name -- pk\nFROM users -- main table");
}

static void testDeepNestedGroupPerformance() {
  DocLayoutOptions style;
  style.columnLimit = 80;
  DocArena arena;
  int cur = arena.text("leaf");
  for (int i = 0; i < 500; ++i) {
    cur = arena.group(arena.concat({
        arena.text("g("),
        arena.indent(2, arena.concat({arena.softBreak(), cur})),
        arena.softBreak(),
        arena.text(")"),
    }));
  }
  const auto t0 = std::chrono::steady_clock::now();
  const std::string out = renderDoc(arena, cur, style, "\n");
  const auto elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count();
  assert(!out.empty());
  assert(out.find("leaf") != std::string::npos);
  assert(elapsedMs < 200);
}

int main() {
  testGroupAndIfBreak();
  testFillAndLineSuffix();
  testDeepNestedGroupPerformance();
  std::cout << "quesail-sql-doc-ir passed\n";
  return 0;
}
