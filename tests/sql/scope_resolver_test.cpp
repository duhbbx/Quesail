#include "quesail/sql/compiler/compiler.hpp"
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

void testPreparsedReuseMultilineRoutineAndInsertCaseExpectedType() {
  const auto cat = makeSalesCatalog();
  NameResolutionContext names;
  names.database = "sales";
  names.schema = "sales";

  // 1. Preparsed ModelProgram reuse skips full semantic re-compilation
  const std::string qSql = "SELECT o.order_id FROM orders o WHERE o.customer_id = ";
  const auto comp = compile(Dialect::PostgreSQL, qSql + "1", {}, &cat, names);
  assert(comp && comp->ok());
  CompletionPreparsedHint hint{comp.get(), 0, qSql.size()};
  const auto reused =
      analyzeCompletionContext(Dialect::PostgreSQL, qSql, qSql.size(), &cat, names, {}, &hint);
  assert(reused.reusedPreparsedModel);
  assert(!reused.visibleRelations.empty());
  assert(reused.comparisonColumn == "customer_id");
  assert(reused.expectedType == ValueType::Integer);

  // 2. Multi-line Dameng procedural body resolves inner view columns & routine params
  TableDefinition vOrders;
  vOrders.database = "sales";
  vOrders.schema = "sales";
  vOrders.name = "v_customer_orders";
  vOrders.columns = {
      {"order_count", ValueType::Integer, std::make_shared<SqlType>(SqlType{TypeFamily::Integer})},
      {"lifetime_total", ValueType::Decimal, std::make_shared<SqlType>(SqlType{TypeFamily::Decimal})},
  };
  MemoryCatalog dmCat = cat;
  dmCat.tables.push_back(vOrders);
  LanguageOptions dmOpts;
  dmOpts.extension = SqlExtension::Dameng;
  const std::string dmProc =
      "CREATE OR REPLACE PROCEDURE sales.usp_top_customers(p_top IN INT)\n"
      "AS\n"
      "BEGIN\n"
      "  SELECT\n"
      "    TOP p_top order_count, lifetime_total\n"
      "  FROM sales.v_customer_orders\n"
      "  ORDER BY li\n"
      "END;\n";
  const std::size_t dmCaret = dmProc.find("ORDER BY li") + 11;
  const auto dmCtx = analyzeCompletionContext(Dialect::Oracle, dmProc, dmCaret, &dmCat, names, dmOpts);
  assert(dmCtx.insideRoutine);
  auto ieq = [](std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i) {
      if (std::toupper(static_cast<unsigned char>(a[i])) !=
          std::toupper(static_cast<unsigned char>(b[i]))) return false;
    }
    return true;
  };
  bool sawLifetime = false;
  bool sawParam = false;
  for (const auto &sym : dmCtx.visibleSymbols) {
    if (ieq(sym.name, "lifetime_total")) sawLifetime = true;
    if (ieq(sym.name, "p_top") && sym.kind == ScopeSymbolKind::Parameter) sawParam = true;
  }
  assert(sawLifetime);
  assert(sawParam);

  // 3. INSERT INTO ... (cols) VALUES (v1, | infers positional column & type
  const std::string insSql = "INSERT INTO orders (order_id, customer_id, amount) VALUES (1, ";
  const auto insCtx = analyzeCompletionContext(Dialect::PostgreSQL, insSql, insSql.size(), &cat, names);
  assert(insCtx.insertTargetColumn == "customer_id");
  assert(insCtx.expectedType == ValueType::Integer);

  // 4. CASE col WHEN | infers expected type from col
  const std::string caseSql = "SELECT CASE o.amount WHEN ";
  const auto caseCtx = analyzeCompletionContext(Dialect::PostgreSQL, caseSql, caseSql.size(), &cat, names);
  assert(caseCtx.comparisonQualifier == "o");
  assert(caseCtx.comparisonColumn == "amount");
}

void testCompletionCachedCstReuse() {
  MemoryCatalog cat;
  TableDefinition orders;
  orders.name = "orders";
  orders.columns = {{"order_id", ValueType::Integer}, {"amount", ValueType::Decimal}};
  cat.tables.push_back(std::move(orders));

  NameResolutionContext names;
  const std::string sql = "SELECT o.am FROM orders o";
  const auto parsed = quesail::sql::cst::parseSqlCst(Dialect::PostgreSQL, sql);
  assert(parsed.green != nullptr);

  const std::size_t cursor = sql.find("am") + 2;
  CompletionPreparsedHint hint{nullptr, 0, cursor, parsed.green, sql};
  const auto ctx = analyzeCompletionContext(
      Dialect::PostgreSQL, sql, cursor, &cat, names, {}, &hint);
  assert(ctx.reusedCachedCst);
  assert(ctx.qualifier == "o");

  CompletionOptions opts;
  opts.enableTrace = true;
  opts.cachedCst = parsed.green;
  opts.cachedCstSource = sql;
  const auto comp = completeSql(Dialect::PostgreSQL, sql, cursor, &cat, names, opts);
  bool foundAmount = false;
  for (const auto &it : comp.items)
    if (it.label == "amount") foundAmount = true;
  assert(foundAmount);
  bool sawTrace = false;
  for (const auto &tr : comp.providerTrace)
    if (tr.providerId == "cst_cache" && tr.claimed) sawTrace = true;
  assert(sawTrace);
}

void testCstRecoveryCteColumnsAliasesAndStrictCstEmptyStatements() {
  MemoryCatalog cat;
  TableDefinition users;
  users.name = "users";
  users.columns = {{"id", ValueType::Integer}, {"score", ValueType::Integer}};
  cat.tables.push_back(std::move(users));

  // 1. Incomplete query with explicit CTE column list.
  {
    const std::string sql =
        "WITH summary(uid, total) AS (SELECT id, amt FROM orders) SELECT s. FROM summary s WHERE ";
    const std::size_t cursor = sql.find("s.") + 2;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, cursor, &cat, {});
    bool sawCte = false, sawAlias = false, sawUid = false, sawTotal = false;
    for (const auto &c : ctx.visibleCtes)
      if (c == "summary") sawCte = true;
    for (const auto &sym : ctx.visibleSymbols) {
      if (sym.kind == ScopeSymbolKind::TableAlias && sym.name == "s") sawAlias = true;
      if (sym.kind == ScopeSymbolKind::Column && sym.qualifier == "summary" && sym.name == "uid") sawUid = true;
      if (sym.kind == ScopeSymbolKind::Column && sym.qualifier == "summary" && sym.name == "total") sawTotal = true;
    }
    assert(sawCte && sawAlias && sawUid && sawTotal);
  }

  // 2. Incomplete query with projection alias.
  {
    const std::string sql =
        "SELECT u.id, u.score + 1 AS next_score FROM users u WHERE u.";
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, sql.size(), &cat, {});
    bool sawProj = false, sawAlias = false;
    for (const auto &sym : ctx.visibleSymbols) {
      if (sym.kind == ScopeSymbolKind::ProjectionAlias && sym.name == "next_score") sawProj = true;
      if (sym.kind == ScopeSymbolKind::TableAlias && sym.name == "u") sawAlias = true;
    }
    assert(sawProj && sawAlias);
  }

  // 3. Unified single-pipeline lowering across 10 engines (PG/MySQL/MariaDB/SQLServer/Oracle/TiDB/OceanBase/Snowflake/H2/SQLite) populates model.roots and releases transient ParseArena.
  MemoryCatalog upperCat;
  TableDefinition upperUsers;
  upperUsers.name = "USERS";
  upperUsers.columns = {{"ID", ValueType::Integer}, {"NAME", ValueType::String}};
  upperCat.tables.push_back(upperUsers);
  for (const auto d : {Dialect::PostgreSQL, Dialect::MySQL, Dialect::MariaDB,
                       Dialect::SQLServer, Dialect::Oracle, Dialect::TiDB,
                       Dialect::OceanBase, Dialect::Snowflake, Dialect::H2,
                       Dialect::SQLite}) {
    const auto &dCat = (d == Dialect::Oracle || d == Dialect::Snowflake || d == Dialect::H2)
                           ? upperCat : cat;
    const auto compiled = compile(d, "SELECT id FROM users", {}, &dCat, {});
    assert(compiled->ok());
    assert(compiled->model.roots.size() == 1);
    assert(!compiled->parseArena_);
  }
}

void testCstCteBodyInferenceAndAntiLeakage() {
  MemoryCatalog cat;
  TableDefinition users;
  users.name = "users";
  users.columns = {{"id", ValueType::Integer}, {"name", ValueType::String}};
  cat.tables.push_back(users);
  TableDefinition orders;
  orders.name = "orders";
  orders.columns = {{"id", ValueType::Integer}, {"user_id", ValueType::Integer}, {"amount", ValueType::Decimal}};
  cat.tables.push_back(orders);
  TableDefinition lastCte;
  lastCte.name = "last_cte";
  lastCte.columns = {{"hidden", ValueType::String}};
  cat.tables.push_back(lastCte);

  // 1. Nested WITH + SELECT * CTE body column inference on incomplete outer query.
  {
    const std::string sql =
        "WITH a AS (SELECT id, name FROM users), b AS (SELECT * FROM a) SELECT x. FROM b x WHERE ";
    const std::size_t cursor = sql.find("x.") + 2;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, cursor, &cat, {});
    bool sawId = false, sawName = false;
    for (const auto &sym : ctx.visibleSymbols) {
      if (sym.kind == ScopeSymbolKind::Column && (sym.qualifier == "b" || sym.qualifier == "x")) {
        if (sym.name == "id") sawId = true;
        if (sym.name == "name") sawName = true;
      }
    }
    assert(sawId && sawName);
  }

  // 2. Incomplete CTE body still infers projected columns.
  {
    const std::string sql =
        "WITH p AS (SELECT u.id, u.name FROM users u WHERE ) SELECT a. FROM p a WHERE ";
    const std::size_t cursor = sql.find("a.") + 2;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, cursor, &cat, {});
    bool sawId = false, sawName = false;
    for (const auto &sym : ctx.visibleSymbols) {
      if (sym.kind == ScopeSymbolKind::Column && (sym.qualifier == "p" || sym.qualifier == "a")) {
        if (sym.name == "id") sawId = true;
        if (sym.name == "name") sawName = true;
      }
    }
    assert(sawId && sawName);
  }

  // 3. CTE shadowing a same-named catalog base table never leaks base table columns.
  {
    const std::string sql =
        "WITH last_cte AS (SELECT id AS emp_id FROM users) SELECT b. FROM last_cte b WHERE b.emp_id IN (";
    const std::size_t cursor = sql.find("b.") + 2;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, cursor, &cat, {});
    bool sawEmpId = false, sawHidden = false;
    for (const auto &sym : ctx.visibleSymbols) {
      if (sym.kind == ScopeSymbolKind::Column && (sym.qualifier == "last_cte" || sym.qualifier == "b")) {
        if (sym.name == "emp_id") sawEmpId = true;
        if (sym.name == "hidden") sawHidden = true;
      }
    }
    assert(sawEmpId && !sawHidden);
  }

  // 4. JOIN ON positional scoping exposes u and o, not a later z.
  {
    const std::string sql =
        "SELECT u.id, FROM users u JOIN orders o ON o. JOIN users z ON z.id = u.id";
    const std::size_t cursor = sql.find("o.") + 2;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, cursor, &cat, {});
    bool sawU = false, sawO = false, sawZ = false;
    for (const auto &rel : ctx.visibleRelations) {
      if (rel.alias == "u") sawU = true;
      if (rel.alias == "o") sawO = true;
      if (rel.alias == "z") sawZ = true;
    }
    assert(sawU && sawO && !sawZ);
  }
  // 5. Incomplete binary RHS (`ON u.id =  WHERE ...`) keeps both u and o visible for completion.
  {
    const std::string sql =
        "SELECT u.id FROM users u JOIN orders o ON u.id =  WHERE o.total > 10;";
    const std::size_t cursor = sql.find("= ") + 2;
    const auto ctx = analyzeCompletionContext(Dialect::PostgreSQL, sql, cursor, &cat, {});
    bool sawU = false, sawO = false;
    for (const auto &rel : ctx.visibleRelations) {
      if (rel.alias == "u") sawU = true;
      if (rel.alias == "o") sawO = true;
    }
    assert(sawU && sawO);
  }
}

} // namespace

int main() {
  testWhereExpectedTypeAndFkJoinHints();
  testDamengProcedureScopeResolution();
  testQualifiedDotSentinelInCst();
  testUnifiedCstFallbackRelationsCtesAndInExpectedType();
  testPreparsedReuseMultilineRoutineAndInsertCaseExpectedType();
  testCompletionCachedCstReuse();
  testCstRecoveryCteColumnsAliasesAndStrictCstEmptyStatements();
  testCstCteBodyInferenceAndAntiLeakage();
  std::cout << "PASS scope_resolver_test\n";
  return 0;
}
