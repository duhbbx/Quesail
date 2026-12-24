// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/cst/green_arena.hpp"
#include "quesail/sql/cst/green_cache.hpp"
#include "quesail/sql/cst/syntax_tree.hpp"
#include <cassert>
#include <iostream>
#include <string>

using namespace quesail::sql;

int main() {
  const std::string sql =
      "SELECT u.id, u.email, COUNT(o.id) AS order_cnt "
      "FROM users u LEFT JOIN orders o ON o.user_id = u.id "
      "WHERE u.status = 'active' GROUP BY u.id, u.email ORDER BY order_cnt DESC;\n"
      "SELECT p.id, p.name, p.price FROM products p WHERE p.price > 10.50;\n"
      "UPDATE users SET last_login = CURRENT_TIMESTAMP WHERE id = 42;\n";

  const auto parsed = cst::parseSqlCst(compiler::Dialect::PostgreSQL, sql);
  const auto root = parsed.green;
  assert(root != nullptr);

  cst::GreenArena arena;
  const auto rootId = arena.packGreenTree(*root);
  assert(arena.arenaToText(rootId) == sql);
  assert(arena.countFlatTokens(rootId) > 20);

  cst::CompactGreenStore store;
  assert(store.pack(1001, *root));
  assert(store.contains(1001));
  assert(store.reconstructText(1001) == sql);

  const auto unpacked = store.unpack(1001);
  assert(unpacked != nullptr);
  assert(unpacked->toText() == sql);

  const auto st = store.stats();
  assert(st.packedBlocks == 1);
  assert(st.arenaBytes > 0);
  assert(st.estimatedHeapBytes > 0);
  assert(st.arenaBytes < st.estimatedHeapBytes);

  store.clear();
  assert(!store.contains(1001));

  // Verify BlockGreenCache auto-compacts evicted hot blocks into CompactGreenStore
  cst::BlockGreenCacheConfig cfg;
  cfg.maxEntries = 1;
  cfg.maxBytes = 1024 * 1024;
  cst::BlockGreenCache bcache(cfg);
  const std::string s1 = "SELECT 1 FROM alpha;";
  const std::string s2 = "SELECT 2 FROM beta;";
  const auto g1 = cst::parseSqlCst(compiler::Dialect::PostgreSQL, s1).green;
  const auto g2 = cst::parseSqlCst(compiler::Dialect::PostgreSQL, s2).green;
  assert(g1 && g2);
  bcache.insert(42, cst::CstBlockKind::Statement, s1, g1);
  bcache.insert(42, cst::CstBlockKind::Statement, s2, g2); // Evicts s1 -> cold store
  const auto stMid = bcache.stats();
  assert(stMid.coldCompactedBlocks >= 1);
  assert(stMid.coldArenaBytes > 0);
  const auto restored = bcache.lookup(42, cst::CstBlockKind::Statement, s1);
  assert(restored != nullptr);
  assert(restored->toText() == s1);
  assert(bcache.stats().coldHits >= 1);

  std::cout << "quesail-sql-green-arena-compact passed (ratio=" << st.compressionRatio() << ")\n";
  return 0;
}
