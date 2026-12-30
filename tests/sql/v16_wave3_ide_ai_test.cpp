// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/ide_v16_intellisense.hpp"
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(cond)                                                                                \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Check failed at line " + std::to_string(__LINE__) + ": " #cond);   \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

std::shared_ptr<SqlType> intType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::Integer;
  st->nullability = n;
  st->bits = 32;
  return st;
}

std::shared_ptr<SqlType> textType(Nullability n) {
  auto st = std::make_shared<SqlType>();
  st->family = TypeFamily::VarCharacter;
  st->nullability = n;
  return st;
}

MemoryCatalog makeCatalog() {
  MemoryCatalog cat;

  TableDefinition users;
  users.name = "users";
  users.primaryKeyKnown = true;
  users.primaryKey = {"id"};
  users.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"name", ValueType::String, textType(Nullability::Nullable), false},
      ColumnDefinition{"email", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(users);

  TableDefinition products;
  products.name = "products";
  products.primaryKeyKnown = true;
  products.primaryKey = {"id"};
  products.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"title", ValueType::String, textType(Nullability::Nullable), false},
  };
  cat.tables.push_back(products);

  TableDefinition orders;
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"id"};
  orders.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"user_id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"amount", ValueType::Integer, intType(Nullability::Nullable), false},
  };
  ForeignKeyDefinition fkUser;
  fkUser.columns = {"user_id"};
  fkUser.refTable = "users";
  fkUser.refColumns = {"id"};
  orders.foreignKeys.push_back(fkUser);
  cat.tables.push_back(orders);

  TableDefinition items;
  items.name = "order_items";
  items.primaryKeyKnown = true;
  items.primaryKey = {"id"};
  items.columns = {
      ColumnDefinition{"id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"order_id", ValueType::Integer, intType(Nullability::NotNull), true},
      ColumnDefinition{"product_id", ValueType::Integer, intType(Nullability::NotNull), true},
  };
  ForeignKeyDefinition fkOrder;
  fkOrder.columns = {"order_id"};
  fkOrder.refTable = "orders";
  fkOrder.refColumns = {"id"};
  ForeignKeyDefinition fkProd;
  fkProd.columns = {"product_id"};
  fkProd.refTable = "products";
  fkProd.refColumns = {"id"};
  items.foreignKeys = {fkOrder, fkProd};
  cat.tables.push_back(items);

  return cat;
}

void testFkGraphJoinSuggestions() {
  const MemoryCatalog cat = makeCatalog();
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  const auto sugs = suggestFkGraphJoins(pg, "SELECT * FROM orders", cat, ctx, 3);
  bool saw1HopUsers = false;
  bool saw1HopItems = false;
  bool saw2HopProducts = false;
  for (const auto &s : sugs) {
    if (s.targetTable == "users" && s.hopCount == 1) saw1HopUsers = true;
    if (s.targetTable == "order_items" && s.hopCount == 1) saw1HopItems = true;
    if (s.targetTable == "products" && s.hopCount == 2) saw2HopProducts = true;
  }
  CHECK(saw1HopUsers);
  CHECK(saw1HopItems);
  CHECK(saw2HopProducts);

  std::cout << "[PASS] FkGraphJoins: suggestions=" << sugs.size()
            << " (1-hop & 2-hop verified)\n";
}

void testPostfixTemplates() {
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};
  const DialectProfile mssql{Dialect::SQLServer, SqlExtension::None};
  const DialectProfile ora{Dialect::Oracle, SqlExtension::None};

  const auto pSel = expandPostfixTemplate(pg, "orders.sel", 10);
  CHECK(pSel.matched && pSel.previewSql == "SELECT * FROM orders");

  const auto pCnt = expandPostfixTemplate(pg, "orders.cnt", 10);
  CHECK(pCnt.matched && pCnt.previewSql == "SELECT COUNT(*) FROM orders");

  const auto pNn = expandPostfixTemplate(pg, "WHERE email.nn", 14);
  CHECK(pNn.matched && pNn.previewSql == "WHERE email IS NOT NULL");

  const auto pCoal = expandPostfixTemplate(pg, "amount.coalesce", 15);
  CHECK(pCoal.matched && pCoal.previewSql == "COALESCE(amount, 0)");

  const auto pLimPg = expandPostfixTemplate(pg, "orders.lim", 10);
  CHECK(pLimPg.matched && pLimPg.previewSql == "SELECT * FROM orders LIMIT 100");
  const auto pLimMs = expandPostfixTemplate(mssql, "orders.lim", 10);
  CHECK(pLimMs.matched && pLimMs.previewSql == "SELECT TOP 100 * FROM orders");
  const auto pLimOra = expandPostfixTemplate(ora, "orders.lim", 10);
  CHECK(pLimOra.matched && pLimOra.previewSql == "SELECT * FROM orders FETCH FIRST 100 ROWS ONLY");

  std::cout << "[PASS] PostfixTemplates: 7/7 dialect-aware expansions verified\n";
}

void testInlayHints() {
  const MemoryCatalog cat = makeCatalog();
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  const auto insHints = computeSemanticInlayHints(
      pg, "INSERT INTO users VALUES (1, 'Alice', 'a@b.com')", cat, ctx);
  CHECK(insHints.size() == 3);
  CHECK(insHints[0].label == "id:");
  CHECK(insHints[1].label == "name:");
  CHECK(insHints[2].label == "email:");

  const auto castHints = computeSemanticInlayHints(
      pg, "SELECT id FROM users WHERE id = '42'", cat, ctx);
  CHECK(castHints.size() == 1);
  CHECK(castHints[0].kind == SemanticInlayHintKind::ImplicitTypeCast);
  CHECK(castHints[0].label.find("CAST(STRING->INT)") != std::string::npos);

  std::cout << "[PASS] InlayHints: insertHints=" << insHints.size()
            << " castHints=" << castHints.size() << "\n";
}

void testAiHallucinationValidator() {
  const MemoryCatalog cat = makeCatalog();
  NameResolutionContext ctx;
  ctx.dialect = Dialect::PostgreSQL;
  const DialectProfile pg{Dialect::PostgreSQL, SqlExtension::None};

  // Hallucinated column names -> auto-repaired and re-compiled cleanly!
  const auto bad = validateAiSqlCandidate(
      pg, "SELECT usr_id, amnt FROM orders", cat, ctx);
  CHECK(!bad.valid);
  CHECK(bad.issues.size() == 2);
  CHECK(bad.autoRepaired);
  CHECK(bad.repairedSql == "SELECT user_id, amount FROM orders");

  // Clean AI SQL referencing an uncommitted OverlayCatalog table passes!
  OverlayCatalog overlay(&cat, pg);
  overlay.applyScript("CREATE TABLE ai_draft (draft_id INT PRIMARY KEY, score INT);");
  const auto okOverlay = validateAiSqlCandidate(
      pg, "SELECT draft_id, score FROM ai_draft", overlay, ctx);
  CHECK(okOverlay.valid);
  CHECK(okOverlay.issues.empty());

  std::cout << "[PASS] AiValidator: issues=" << bad.issues.size()
            << " autoRepaired=" << bad.autoRepaired
            << " overlayValid=" << okOverlay.valid << "\n";
}

} // namespace

int main() {
  testFkGraphJoinSuggestions();
  testPostfixTemplates();
  testInlayHints();
  testAiHallucinationValidator();
  std::cout << "ALL Wave 3B IntelliSense & AI Validator tests passed.\n";
  return 0;
}
