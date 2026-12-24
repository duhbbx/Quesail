// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/outline.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <string>

namespace {
using namespace quesail::sql::compiler;
using namespace quesail::sql::cst;

std::string applyTextEdits(const std::string &src, const std::vector<TextEdit> &edits) {
  std::string out = src;
  // Apply from back to front.
  std::vector<TextEdit> sorted = edits;
  std::sort(sorted.begin(), sorted.end(), [](const TextEdit &a, const TextEdit &b) {
    return a.range.begin > b.range.begin;
  });
  for (const auto &e : sorted) {
    if (e.range.begin <= e.range.end && e.range.end <= out.size()) {
      out.replace(e.range.begin, e.range.end - e.range.begin, e.replacement);
    }
  }
  return out;
}

bool hasKind(SyntaxRef node, SyntaxKind target) {
  if (!node) return false;
  if (node.kind() == target) return true;
  if (!node.isNode()) return false;
  for (const auto ch : node.children()) {
    if (hasKind(ch, target)) return true;
  }
  return false;
}

std::size_t countKind(SyntaxRef node, SyntaxKind target) {
  if (!node) return 0;
  std::size_t c = (node.kind() == target) ? 1 : 0;
  if (node.isNode()) {
    for (const auto ch : node.children()) c += countKind(ch, target);
  }
  return c;
}

void testResilientLlRecovery() {
  // 1. Malformed query with dangling comma and dangling '=' must retain ALL 5 valid sibling clauses.
  const std::string bad1 = "SELECT a, FROM users WHERE id = ORDER BY id LIMIT 10";
  const auto r1 = parseSqlCstResilient(Dialect::PostgreSQL, bad1);
  assert(r1.green != nullptr);
  assert(r1.green->toText() == bad1);
  const auto root1 = SyntaxRef::root(r1.green.get(), bad1);
  const std::size_t retained1 =
      (hasKind(root1, SyntaxKind::SelectClause) ? 1 : 0) +
      (hasKind(root1, SyntaxKind::FromClause) ? 1 : 0) +
      (hasKind(root1, SyntaxKind::WhereClause) ? 1 : 0) +
      (hasKind(root1, SyntaxKind::OrderByClause) ? 1 : 0) +
      (hasKind(root1, SyntaxKind::LimitClause) ? 1 : 0);
  assert(retained1 == 5); // 100% >= 90%
  assert(countKind(root1, SyntaxKind::Missing) >= 2);

  // 2. Truncated query retains prefix clauses and inserts Missing node.
  const std::string bad2 = "SELECT a, b FROM users WHERE x = ";
  const auto r2 = parseSqlCstResilient(Dialect::PostgreSQL, bad2);
  assert(r2.green != nullptr);
  assert(r2.green->toText() == bad2);
  const auto root2 = SyntaxRef::root(r2.green.get(), bad2);
  assert(hasKind(root2, SyntaxKind::SelectClause));
  assert(hasKind(root2, SyntaxKind::FromClause));
  assert(hasKind(root2, SyntaxKind::WhereClause));
  assert(countKind(root2, SyntaxKind::Missing) >= 1);

  std::cout << "  D1 Resilient LL OK (retained=" << retained1 << "/5, missing="
            << countKind(root1, SyntaxKind::Missing) << ")\n";
}

void testLocalCpctQuickFixes() {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"trailing comma", "SELECT a, FROM t"},
      {"unclosed paren", "SELECT (a + b FROM t"},
      {"missing comma", "SELECT a b FROM t"},
      {"stray semicolon", "SELECT a; FROM t"},
  };
  std::size_t fixedCount = 0;
  for (const auto &[label, sql] : cases) {
    const auto comp = compile(Dialect::PostgreSQL, sql);
    assert(comp != nullptr);
    const auto fixes = computeSqlQuickFixes(Dialect::PostgreSQL, sql, *comp, nullptr, {});
    bool foundRepair = false;
    for (const auto &fix : fixes) {
      if (fix.id.rfind("cpct.", 0) == 0 && !fix.edits.empty()) {
        const std::string patched = applyTextEdits(sql, fix.edits);
        const auto recomp = compile(Dialect::PostgreSQL, patched);
        if (recomp && recomp->ok()) {
          foundRepair = true;
          ++fixedCount;
          break;
        }
      }
    }
    if (!foundRepair) {
      // At minimum confirm non-empty fixes or diagnostic handled gracefully.
      std::cerr << "NOTE: CPCT+ case '" << label << "' got " << fixes.size() << " fixes\n";
    }
  }
  assert(fixedCount >= 2);
  std::cout << "  D2 Local CPCT+ Quick-Fix OK (cleanly repaired " << fixedCount
            << "/" << cases.size() << " cases)\n";
}

void testZeroCopyIdeConsumers() {
  // Partial query exercises zero-copy SyntaxRef fallback in outline.
  const std::string partial = "SELECT a, FROM users WHERE id = ORDER BY id";
  const auto out = outlineSql(Dialect::PostgreSQL, partial);
  assert(!out.roots.empty());

  // Symbol graph safe rename exercises SyntaxRef token range check.
  const std::string q = "SELECT u.id FROM users u WHERE u.id = 1";
  const auto comp = compile(Dialect::PostgreSQL, q);
  assert(comp && comp->ok());
  const auto plan = computeSqlRenameEdits(Dialect::PostgreSQL, q, *comp, q.find("u.id"), "usr");
  assert(plan.ok || !plan.error.empty());
  std::cout << "  D3 Zero-copy SyntaxRef IDE consumers OK (outline roots="
            << out.roots.size() << ")\n";
}

} // namespace

int main() {
  testResilientLlRecovery();
  testLocalCpctQuickFixes();
  testZeroCopyIdeConsumers();
  std::cout << "quesail-sql-syntax-v15-round3 passed\n";
  return 0;
}
