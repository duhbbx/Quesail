#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include <algorithm>
#include <iostream>
#include <stdexcept>

#undef assert
#define assert(cond) do { if (!(cond)) throw std::runtime_error("Assertion failed at line " + std::to_string(__LINE__) + ": " #cond); } while (0)

using namespace quesail::sql::compiler;

namespace {

MemoryCatalog makeSalesCatalog() {
  MemoryCatalog cat;
  TableDefinition customers;
  customers.database = "sales";
  customers.schema = "sales";
  customers.name = "customers";
  customers.primaryKeyKnown = true;
  customers.primaryKey = {"customer_id"};
  customers.columns = {
      {"customer_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"full_name", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::String})},
      {"created_at", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp})},
  };
  cat.tables.push_back(customers);

  TableDefinition orders;
  orders.database = "sales";
  orders.schema = "sales";
  orders.name = "orders";
  orders.primaryKeyKnown = true;
  orders.primaryKey = {"order_id"};
  orders.columns = {
      {"order_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"customer_id", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"ordered_at", ValueType::String, std::make_shared<SqlType>(SqlType{TypeFamily::Timestamp})},
      {"amount", ValueType::Decimal, std::make_shared<SqlType>(SqlType{TypeFamily::Decimal})},
  };
  ForeignKeyDefinition fk;
  fk.name = "fk_orders_customer";
  fk.columns = {"customer_id"};
  fk.refSchema = "sales";
  fk.refTable = "customers";
  fk.refColumns = {"customer_id"};
  orders.foreignKeys.push_back(fk);
  cat.tables.push_back(orders);
  return cat;
}

void testWhereExpectedTypeAndFkJoinHints() {
  const auto cat = makeSalesCatalog();
  NameResolutionContext names;
  names.database = "sales";
  names.schema = "sales";

  const std::string sql1 =
      "SELECT o.order_id FROM orders o JOIN customers c ON ";
  const auto ctx1 = analyzeCompletionContext(Dialect::PostgreSQL, sql1, sql1.size(), &cat, names);
  assert(ctx1.clause == CstClauseKind::JoinCondition);
  assert(!ctx1.joinHints.empty());
  bool foundFk = false;
  for (const auto &h : ctx1.joinHints) {
    if (!h.inferred && h.leftAlias == "o" && h.leftColumn == "customer_id" &&
        h.rightAlias == "c" && h.rightColumn == "customer_id") {
      foundFk = true;
    }
  }
  assert(foundFk);

  const std::string sql2 =
      "SELECT o.order_id FROM orders o JOIN customers c ON o.customer_id = c.customer_id "
      "WHERE o.ordered_at = ";
  const auto ctx2 = analyzeCompletionContext(Dialect::PostgreSQL, sql2, sql2.size(), &cat, names);
  assert(ctx2.clause == CstClauseKind::WhereClause);
  assert(ctx2.comparisonColumn == "ordered_at");
  assert(ctx2.expectedTypeFamily == TypeFamily::Timestamp);

  const std::string sql3 =
      "SELECT o.order_id FROM orders o WHERE (o.amount > ";
  const auto ctx3 = analyzeCompletionContext(Dialect::PostgreSQL, sql3, sql3.size(), &cat, names);
  assert(ctx3.clause == CstClauseKind::WhereClause);
  assert(ctx3.expectedType == ValueType::Decimal);
}

void testDamengProcedureScopeResolution() {
  const auto cat = makeSalesCatalog();
  NameResolutionContext names;
  names.database = "sales";
  names.schema = "sales";
  LanguageOptions dmOpts;
  dmOpts.extension = SqlExtension::Dameng;

  const std::string procSql =
      "CREATE OR REPLACE PROCEDURE sales.usp_find_orders(p_top IN INT, p_since IN TIMESTAMP)\n"
      "IS\n"
      "  v_limit INT := 10;\n"
      "BEGIN\n"
      "  SELECT o.order_id FROM orders o WHERE o.customer_id = p_\n"
      "END;\n";
  const std::size_t caret = procSql.find("p_\n") + 2;
  const auto ctx = analyzeCompletionContext(Dialect::Oracle, procSql, caret, &cat, names, dmOpts);
  assert(ctx.insideRoutine);
  auto ieq = [](std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (std::toupper(static_cast<unsigned char>(a[i])) !=
          std::toupper(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
  };
  bool hasParam = false;
  bool hasVar = false;
  for (const auto &sym : ctx.visibleSymbols) {
    if (ieq(sym.name, "p_top") && sym.kind == ScopeSymbolKind::Parameter) hasParam = true;
    if (ieq(sym.name, "v_limit") && sym.kind == ScopeSymbolKind::LocalVariable) hasVar = true;
  }
  assert(hasParam && hasVar);

  CompletionOptions compOpts;
  compOpts.language = dmOpts;
  const auto comp = completeSql(Dialect::Oracle, procSql, caret, &cat, names, compOpts);
  bool suggestedParam = false;
  for (const auto &item : comp.items) {
    if (ieq(item.label, "p_top")) suggestedParam = true;
  }
  assert(suggestedParam);
}

void testQualifiedDotSentinelInCst() {
  const auto cat = makeSalesCatalog();
  NameResolutionContext names;
  names.database = "sales";
  names.schema = "sales";
  const std::string sql = "SELECT o. FROM orders o";
  const std::size_t caret = sql.find("o.") + 2;
  const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, caret, &cat, names);
  assert(ctx.qualifier == "o");
  assert(ctx.clause == CstClauseKind::SelectList);
}

void testUnifiedCstFallbackRelationsCtesAndInExpectedType() {
  const auto cat = makeSalesCatalog();
  NameResolutionContext names;
  names.database = "sales";
  names.schema = "sales";

  // 1. Incomplete CTE query preserves CTE + column scope and boosts IN() expectedType
  const std::string cteSql =
      "WITH recent_orders AS (SELECT customer_id AS cid, ordered_at AS odate FROM orders) "
      "SELECT r. FROM recent_orders r WHERE r.odate IN (";
  const std::size_t cteCaret = cteSql.find("r.") + 2;
  const auto cteCtx = analyzeCompletionContext(Dialect::PostgreSQL, cteSql, cteCaret, &cat, names);
  assert(!cteCtx.visibleCtes.empty());
  assert(!cteCtx.visibleRelations.empty());
  const auto cteComp = completeSql(Dialect::PostgreSQL, cteSql, cteCaret, &cat, names);
  bool sawCid = false;
  for (const auto &item : cteComp.items) {
    if (item.label == "cid") sawCid = true;
  }
  assert(sawCid);

  const auto inCtx = analyzeCompletionContext(Dialect::PostgreSQL, cteSql, cteSql.size(), &cat, names);
  assert(inCtx.comparisonColumn == "odate");

  // 2. JOIN ... ON ... AND retains JoinCondition clause + FK hints via CST
  const std::string joinAndSql =
      "SELECT o.order_id FROM orders o JOIN customers c ON o.customer_id = c.customer_id AND ";
  const auto joinCtx =
      analyzeCompletionContext(Dialect::PostgreSQL, joinAndSql, joinAndSql.size(), &cat, names);
  assert(joinCtx.clause == CstClauseKind::JoinCondition);
  assert(!joinCtx.joinHints.empty());
}

} // namespace

int main() {
  testWhereExpectedTypeAndFkJoinHints();
  testDamengProcedureScopeResolution();
  testQualifiedDotSentinelInCst();
  testUnifiedCstFallbackRelationsCtesAndInExpectedType();
  std::cout << "PASS scope_resolver_test\n";
  return 0;
}
