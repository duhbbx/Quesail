// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql/cst/event_builder.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
#include <string>
#include <vector>

namespace {
using namespace quesail::sql::compiler;
using namespace quesail::sql::cst;

struct SeedQuery {
  Dialect dialect;
  SqlExtension ext;
  std::string sql;
};

void collectNodeSpans(SyntaxRef ref, std::vector<SourceRange> &out) {
  if (!ref || !ref.isNode()) return;
  const auto r = ref.fullRange();
  if (r.end > r.begin && ref.kind() != SyntaxKind::Script && ref.kind() != SyntaxKind::Statement) {
    out.push_back(r);
  }
  for (const auto ch : ref.children()) {
    collectNodeSpans(ch, out);
  }
}

void verifyByteLossless(Dialect d, const std::string &sql, const LanguageOptions &opts) {
  const auto r1 = parseSqlCstResilient(d, sql, opts);
  assert(r1.green != nullptr);
  assert(r1.green->toText() == sql);
  const auto r2 = parseSqlCst(d, sql, opts);
  assert(r2.green != nullptr);
  assert(r2.green->toText() == sql);
}

void verifyFormatIdempotent(Dialect d, const std::string &sql, const LanguageOptions &opts) {
  const auto comp = compile(d, sql, opts);
  if (!comp || !comp->ok()) return;
  FormatOptions fopts;
  fopts.language = opts;
  const auto fmt1 = formatSql(d, sql, {}, fopts);
  if (!fmt1.ok() || fmt1.sql.empty()) return;
  const auto fmt2 = formatSql(d, fmt1.sql, {}, fopts);
  if (fmt2.ok() && !fmt2.sql.empty()) {
    assert(fmt1.sql == fmt2.sql);
  }
}

} // namespace

int main() {
  const auto startTime = std::chrono::steady_clock::now();
  const std::vector<SeedQuery> seeds = {
      {Dialect::PostgreSQL, SqlExtension::None,
       "WITH cte AS (SELECT id, grp, amount FROM orders WHERE status = 'paid') "
       "SELECT grp, SUM(amount) AS total FROM cte GROUP BY grp HAVING SUM(amount) > 10 ORDER BY total DESC LIMIT 20"},
      {Dialect::MySQL, SqlExtension::None,
       "SELECT u.id, CASE WHEN o.total > 100 THEN 'vip' ELSE 'std' END AS tier "
       "FROM users u LEFT JOIN orders o ON u.id = o.user_id WHERE o.deleted_at IS NULL"},
      {Dialect::Oracle, SqlExtension::None,
       "SELECT id, parent_id, LEVEL FROM categories START WITH parent_id IS NULL CONNECT BY PRIOR id = parent_id"},
      {Dialect::SQLServer, SqlExtension::None,
       "SELECT TOP (10) id, name FROM dbo.customers WHERE active = 1 ORDER BY id"},
      {Dialect::SQLite, SqlExtension::None,
       "SELECT id, ROW_NUMBER() OVER (ORDER BY id) AS rn FROM items WHERE price BETWEEN 5 AND 50"},
      {Dialect::PostgreSQL, SqlExtension::DuckDb,
       "SELECT id, val FROM metrics QUALIFY ROW_NUMBER() OVER (PARTITION BY id ORDER BY ts DESC) = 1"},
      {Dialect::Oracle, SqlExtension::Dameng,
       "CREATE TABLE t_demo (id INT PRIMARY KEY, name VARCHAR(64) NOT NULL)"},
      {Dialect::MySQL, SqlExtension::ClickHouse,
       "SELECT id, COUNT(*) AS cnt FROM events WHERE event_type = 'click' GROUP BY id ORDER BY cnt DESC LIMIT 5"},
  };

  std::mt19937_64 rng(0xC57F022BULL);
  std::size_t cases = 0;

  for (const auto &seed : seeds) {
    LanguageOptions opts;
    opts.extension = seed.ext;

    // Invariant 0: Baseline lossless + format idempotence.
    verifyByteLossless(seed.dialect, seed.sql, opts);
    verifyFormatIdempotent(seed.dialect, seed.sql, opts);
    ++cases;

    const auto base = parseSqlCstResilient(seed.dialect, seed.sql, opts);
    std::vector<SourceRange> spans;
    collectNodeSpans(SyntaxRef::root(base.green.get(), seed.sql), spans);

    // 1. Prefix truncation every 5% (19 cuts per seed = 152 cases).
    for (int pct = 5; pct <= 95; pct += 5) {
      const std::size_t cut = (seed.sql.size() * static_cast<std::size_t>(pct)) / 100;
      const std::string truncated = seed.sql.substr(0, cut);
      verifyByteLossless(seed.dialect, truncated, opts);
      ++cases;
    }

    // 2. GreenNode-aware subtree deletion, swap, and paren-wrapping (12 mutations per seed = 96 cases).
    if (spans.size() >= 2) {
      for (int m = 0; m < 12; ++m) {
        std::string mutated = seed.sql;
        const auto &a = spans[rng() % spans.size()];
        const auto &b = spans[rng() % spans.size()];
        const int mode = m % 3;
        if (mode == 0 && a.end <= mutated.size()) {
          // Subtree deletion
          mutated.erase(a.begin, a.end - a.begin);
        } else if (mode == 1 && a.end <= mutated.size() && b.end <= mutated.size()) {
          // Parenthesis wrapping
          mutated.insert(a.end, ")");
          mutated.insert(a.begin, "(");
        } else if (a.end <= b.begin && b.end <= mutated.size()) {
          // Non-overlapping sibling subtree swap
          const std::string sa = mutated.substr(a.begin, a.end - a.begin);
          const std::string sb = mutated.substr(b.begin, b.end - b.begin);
          mutated.replace(b.begin, b.end - b.begin, sa);
          mutated.replace(a.begin, a.end - a.begin, sb);
        }
        verifyByteLossless(seed.dialect, mutated, opts);
        verifyFormatIdempotent(seed.dialect, mutated, opts);
        ++cases;
      }
    }
  }

  const auto elapsedMs =
      std::chrono::duration_cast<std::chrono::milliseconds>(
          std::chrono::steady_clock::now() - startTime)
          .count();
  assert(cases >= 200);
  assert(elapsedMs < 5000);
  std::cout << "quesail-sql-cst-mutation-fuzz passed (" << cases << " mutated cases in "
            << elapsedMs << " ms)\n";
  return 0;
}
