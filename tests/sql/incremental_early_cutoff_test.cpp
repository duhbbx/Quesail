// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/incremental.hpp"
#include <cassert>
#include <iostream>

using namespace quesail::sql::compiler;

int main() {
  IncrementalCompileCache cache;

  // Baseline producer view signature
  const auto r0 = cache.updateProducerAndCheckCutoff(
      "v_active_orders",
      Dialect::PostgreSQL,
      "SELECT id, amount FROM orders WHERE amount > 10");
  assert(r0.producerCompilation != nullptr);
  assert(!r0.signatureUnchanged); // First registration

  // Cache a dependent downstream query referencing v_active_orders
  const auto dep1 = cache.compileStatement(
      Dialect::PostgreSQL,
      "SELECT id FROM v_active_orders WHERE amount > 20");
  assert(dep1 != nullptr);
  const auto sBefore = cache.stats();
  assert(sBefore.entries == 1);

  // Edit producer body WITHOUT changing output schema/types -> Early Cutoff HIT
  const auto r1 = cache.updateProducerAndCheckCutoff(
      "v_active_orders",
      Dialect::PostgreSQL,
      "SELECT id, amount FROM orders WHERE amount > 50");
  assert(r1.signatureUnchanged);
  assert(r1.preservedDependents == 1);
  assert(r1.invalidatedDependents == 0);

  // Dependent query stays warm in cache (hit count increments)
  const auto hitsBefore = cache.stats().hits;
  const auto dep2 = cache.compileStatement(
      Dialect::PostgreSQL,
      "SELECT id FROM v_active_orders WHERE amount > 20");
  assert(dep2 != nullptr);
  assert(cache.stats().hits == hitsBefore + 1);
  assert(cache.stats().earlyCutoffHits == 1);

  // Edit producer projection (adds new column 'status') -> Early Cutoff MISS + invalidation
  const auto r2 = cache.updateProducerAndCheckCutoff(
      "v_active_orders",
      Dialect::PostgreSQL,
      "SELECT id, amount, status FROM orders WHERE amount > 50");
  assert(!r2.signatureUnchanged);
  assert(r2.invalidatedDependents == 1);
  assert(cache.stats().earlyCutoffMisses == 1);
  assert(cache.stats().entries == 0);

  // Salsa 2022 3-tier InputDurability revision clock & fast skip
  const auto rBase = cache.currentRevision();
  const auto constStmt = cache.compileStatement(Dialect::PostgreSQL, "SELECT 1 + 2");
  assert(constStmt != nullptr);
  const auto rLow = cache.bumpDurability(InputDurability::Low);
  assert(rLow > rBase);
  const auto skipsBefore = cache.stats().durabilityFastSkips;
  const auto constHit = cache.compileStatement(Dialect::PostgreSQL, "SELECT 1 + 2");
  assert(constHit != nullptr);
  assert(cache.stats().durabilityFastSkips == skipsBefore + 1);

  std::cout << "quesail-sql-incremental-early-cutoff passed\n";
  return 0;
}
