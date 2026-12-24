#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/completion_provider.hpp"
#include <algorithm>
#include <cassert>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace quesail::sql::compiler;

namespace {

ColumnDefinition makeCol(std::string name, ValueType type, TypeFamily family = TypeFamily::Unknown) {
  ColumnDefinition col;
  col.name = std::move(name);
  col.type = type;
  if (family != TypeFamily::Unknown) {
    auto st = std::make_shared<SqlType>();
    st->family = family;
    col.sqlType = std::move(st);
  }
  return col;
}

MemoryCatalog buildSampleCatalog() {
  MemoryCatalog catalog;
  TableDefinition users;
  users.name = "users";
  users.columns.push_back(makeCol("id", ValueType::Integer, TypeFamily::Integer));
  users.columns.push_back(makeCol("age", ValueType::Integer, TypeFamily::Integer));
  users.columns.push_back(makeCol("balance", ValueType::Decimal, TypeFamily::Decimal));
  users.columns.push_back(makeCol("name", ValueType::String, TypeFamily::VarCharacter));
  users.columns.push_back(makeCol("email", ValueType::String, TypeFamily::VarCharacter));
  users.columns.push_back(makeCol("is_active", ValueType::Boolean, TypeFamily::Boolean));
  users.columns.push_back(makeCol("created_at", ValueType::Unknown, TypeFamily::Timestamp));
  users.columns.push_back(makeCol("birth_date", ValueType::Unknown, TypeFamily::Date));
  catalog.tables.push_back(users);

  TableDefinition orders;
  orders.name = "orders";
  orders.columns.push_back(makeCol("id", ValueType::Integer, TypeFamily::Integer));
  orders.columns.push_back(makeCol("user_id", ValueType::Integer, TypeFamily::Integer));
  orders.columns.push_back(makeCol("total", ValueType::Decimal, TypeFamily::Decimal));
  orders.columns.push_back(makeCol("status", ValueType::String, TypeFamily::VarCharacter));
  orders.columns.push_back(makeCol("ordered_at", ValueType::Unknown, TypeFamily::Timestamp));
  catalog.tables.push_back(orders);
  return catalog;
}

std::vector<CompletionVisibleRelation> makeRels(const MemoryCatalog &catalog) {
  std::vector<CompletionVisibleRelation> rels;
  rels.push_back(CompletionVisibleRelation{
      "u", {"users"}, {}, "", 0, std::make_shared<TableDefinition>(catalog.tables[0])});
  rels.push_back(CompletionVisibleRelation{
      "o", {"orders"}, {}, "", 0, std::make_shared<TableDefinition>(catalog.tables[1])});
  return rels;
}

CompletionContext makeCtx(Dialect dialect,
                          SqlExtension ext,
                          std::string_view src,
                          std::size_t cursor,
                          const MemoryCatalog *catalog = nullptr,
                          const std::vector<CompletionVisibleRelation> *rels = nullptr) {
  CompletionContext ctx;
  ctx.dialect = dialect;
  ctx.profile = {dialect, ext};
  ctx.spec = &dialectSpecFor(ctx.profile);
  ctx.source = src;
  ctx.cursor = cursor;
  ctx.catalog = catalog;
  ctx.visibleRelations = rels;
  ctx.siteKind = CompletionSiteKind::Expression;
  return ctx;
}

const ProceduralLocalSymbol *findSym(const std::vector<ProceduralLocalSymbol> &syms,
                                     std::string_view name) {
  for (const auto &s : syms) {
    if (s.name == name) return &s;
  }
  return nullptr;
}

const CompletionItem *findItem(const CompletionResult &res, std::string_view label) {
  for (const auto &it : res.items) {
    if (it.label == label) return &it;
  }
  return nullptr;
}

const CompletionItem *findItemVec(const std::vector<CompletionItem> &items,
                                  std::string_view label) {
  for (const auto &it : items) {
    if (it.label == label) return &it;
  }
  return nullptr;
}

bool hasTrace(const CompletionResult &result, std::string_view providerId) {
  return std::any_of(result.providerTrace.begin(), result.providerTrace.end(),
                     [&](const CompletionProviderTrace &entry) {
                       return entry.providerId == providerId;
                     });
}

void testProviderRegistered() {
  const auto ids = CompletionProviderRegistry::instance().registeredProviderIds();
  assert(std::find(ids.begin(), ids.end(), "procedural_local_symbols") != ids.end());
}

void testExpectedTypeInference() {
  const auto catalog = buildSampleCatalog();
  const auto rels = makeRels(catalog);

  // Binary comparisons
  {
    const std::string sql = "SELECT * FROM users u WHERE age = ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Integer);
  }
  {
    const std::string sql = "SELECT * FROM users u JOIN orders o ON o.user_id = ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Integer);
  }
  {
    const std::string sql = "SELECT * FROM orders o WHERE id > 0 AND total > ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Decimal);
  }
  {
    const std::string sql = "UPDATE users u SET email = ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.stringContext);
    assert(h.valueType == ValueType::String);
  }

  // IN / BETWEEN / LIKE / CASE WHEN
  {
    const std::string sql = "SELECT * FROM users u WHERE status IN (";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.stringContext);
    assert(h.argIndex == 0);
  }
  {
    const std::string sql = "SELECT * FROM orders o WHERE total BETWEEN ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
  }
  {
    const std::string sql = "SELECT * FROM orders o WHERE total BETWEEN 10 AND ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
  }
  {
    const std::string sql = "SELECT * FROM users u WHERE name LIKE ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.stringContext);
  }
  {
    const std::string sql = "SELECT CASE WHEN ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.booleanContext);
    assert(h.valueType == ValueType::Boolean);
  }

  // LIMIT / OFFSET / FETCH FIRST
  for (const std::string sql : {
           "SELECT * FROM users LIMIT ",
           "SELECT * FROM users LIMIT 10 OFFSET ",
           "SELECT * FROM users FETCH FIRST ",
           "SELECT TOP "}) {
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Integer);
  }

  // Function call argument positions
  for (const std::string sql : {"SELECT SUM(", "SELECT AVG(", "SELECT ABS(", "SELECT ROUND("}) {
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.argIndex == 0);
  }
  {
    const std::string sql = "SELECT ROUND(balance, ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Integer);
    assert(h.argIndex == 1);
  }
  for (const std::string sql : {
           "SELECT SUBSTR(", "SELECT LOWER(", "SELECT UPPER(",
           "SELECT TRIM(", "SELECT LENGTH(", "SELECT CONCAT("}) {
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.stringContext);
    assert(h.argIndex == 0);
  }
  {
    const std::string sql = "SELECT COALESCE(name, ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.stringContext);
    assert(h.argIndex == 1);
  }
  {
    const std::string sql = "SELECT NULLIF(age, ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Integer);
    assert(h.argIndex == 1);
  }
  {
    const std::string sql = "SELECT IFNULL(created_at, ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::MySQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.temporalContext);
    assert(h.typeFamily == TypeFamily::Timestamp);
  }
  for (const std::string sql : {
           "SELECT DATE_ADD(", "SELECT DATE_TRUNC('day', ", "SELECT EXTRACT(YEAR FROM "}) {
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.temporalContext);
  }
}

void testExpectedTypeRanking() {
  // Numeric ranking boosts numeric cols/funcs and lightly demotes string cols.
  {
    ExpectedTypeHint hint;
    hint.valueType = ValueType::Integer;
    hint.typeFamily = TypeFamily::Integer;
    hint.strictNumeric = true;

    std::vector<CompletionItem> items = {
        {"age", "age", "u \xc2\xb7 integer", CompletionKind::Column, {}, 3, 0, 130, ""},
        {"name", "name", "u \xc2\xb7 string", CompletionKind::Column, {}, 4, 0, 130, ""},
        {"mystery", "mystery", "u \xc2\xb7 type unknown", CompletionKind::Column, {}, 7, 0, 130, ""},
        {"SUM", "SUM()", "built-in \xc2\xb7 scalar", CompletionKind::Function, {}, 4, 0, 100, ""},
        {"UPPER", "UPPER()", "built-in \xc2\xb7 scalar", CompletionKind::Function, {}, 6, 0, 100, ""},
    };
    CompletionProviderRegistry::instance().rankCandidates(hint, items, "");
    assert(findItemVec(items, "age")->priority > findItemVec(items, "name")->priority);
    assert(findItemVec(items, "age")->detail.find("match") != std::string::npos);
    assert(findItemVec(items, "mystery")->priority == 130); // Unknown remains neutral.
    assert(findItemVec(items, "SUM")->priority > findItemVec(items, "UPPER")->priority);
  }

  // Boolean ranking boosts boolean columns and TRUE/FALSE keywords.
  {
    ExpectedTypeHint hint;
    hint.valueType = ValueType::Boolean;
    hint.typeFamily = TypeFamily::Boolean;
    hint.booleanContext = true;

    std::vector<CompletionItem> items = {
        {"is_active", "is_active", "u \xc2\xb7 boolean", CompletionKind::Column, {}, 9, 0, 130, ""},
        {"age", "age", "u \xc2\xb7 integer", CompletionKind::Column, {}, 3, 0, 130, ""},
        {"TRUE", "TRUE", "keyword", CompletionKind::Keyword, {}, 4, 0, 40, ""},
    };
    applyExpectedTypeRanking(hint, items, "");
    assert(findItemVec(items, "is_active")->priority > findItemVec(items, "age")->priority);
    assert(findItemVec(items, "TRUE")->priority == 56);
  }

  // End-to-end completeSql ranking: WHERE age = <cur> ranks numeric above string.
  {
    const auto catalog = buildSampleCatalog();
    const std::string sql = "SELECT * FROM users u WHERE u.age = ";
    CompletionOptions opts;
    opts.maxItems = 128;
    const auto res = completeSql(Dialect::PostgreSQL, sql, sql.size(), &catalog, {}, opts);
    const auto *idItem = findItem(res, "id");
    const auto *nameItem = findItem(res, "name");
    assert(idItem && nameItem);
    assert(idItem->priority > nameItem->priority);
  }
}

void testProceduralLocalSymbolsAllDialects() {
  const auto catalog = buildSampleCatalog();

  // 1. PostgreSQL (PL/pgSQL)
  {
    const std::string pgSql =
        "CREATE OR REPLACE FUNCTION calc(IN p_limit INT, OUT p_label TEXT) "
        "RETURNS TEXT LANGUAGE plpgsql AS $$ "
        "DECLARE "
        "  v_cnt INT := 0; "
        "  v_uid users.id%TYPE; "
        "  v_user users%ROWTYPE; "
        "  CURSOR c_orders IS SELECT id FROM orders; "
        "BEGIN "
        "  SELECT name INTO v_fetched FROM users WHERE id = p_limit; "
        "  FOR rec IN SELECT id FROM orders LOOP "
        "    SELECT v_ FROM users WHERE v_cnt = ";
    const auto syms = extractProceduralLocalSymbols(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, pgSql, pgSql.size(), &catalog));
    const auto *pLimit = findSym(syms, "p_limit");
    assert(pLimit && pLimit->isParameter && pLimit->valueType == ValueType::Integer);
    const auto *pLabel = findSym(syms, "p_label");
    assert(pLabel && pLabel->isParameter && pLabel->isOutput && pLabel->valueType == ValueType::String);
    const auto *vCnt = findSym(syms, "v_cnt");
    assert(vCnt && vCnt->valueType == ValueType::Integer);
    const auto *vUid = findSym(syms, "v_uid");
    assert(vUid && vUid->valueType == ValueType::Integer); // Resolved via %TYPE!
    const auto *vUser = findSym(syms, "v_user");
    assert(vUser && vUser->sqlTypeName.find("%ROWTYPE") != std::string::npos);
    const auto *cOrders = findSym(syms, "c_orders");
    assert(cOrders && cOrders->isCursor && cOrders->kind == CompletionKind::Cursor);
    const auto *vFetched = findSym(syms, "v_fetched");
    assert(vFetched);
    const auto *rec = findSym(syms, "rec");
    assert(rec && rec->isIterator);

    // Local variable type feeds back into expected-type ranking!
    const auto hint = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, pgSql, pgSql.size(), &catalog));
    assert(hint.hasHint() && hint.strictNumeric && hint.valueType == ValueType::Integer);
  }

  // 2. Oracle (PL/SQL)
  {
    const std::string oraSql =
        "CREATE OR REPLACE PROCEDURE sync_emp(p_id IN NUMBER, p_name OUT VARCHAR2) AS "
        "  v_total NUMBER(10, 2) := 0; "
        "  v_email users.email%TYPE; "
        "  v_row users%ROWTYPE; "
        "  CURSOR c_users IS SELECT id FROM users; "
        "BEGIN "
        "  FOR r_item IN c_users LOOP "
        "    NULL; "
        "  END LOOP; "
        "END;";
    const auto syms = extractProceduralLocalSymbols(
        makeCtx(Dialect::Oracle, SqlExtension::None, oraSql, oraSql.size(), &catalog));
    assert(findSym(syms, "p_id") && findSym(syms, "p_id")->isParameter);
    assert(findSym(syms, "p_name") && findSym(syms, "p_name")->isOutput);
    const auto *vTotal = findSym(syms, "v_total");
    assert(vTotal && vTotal->valueType == ValueType::Decimal);
    const auto *vEmail = findSym(syms, "v_email");
    assert(vEmail && vEmail->valueType == ValueType::String);
    assert(findSym(syms, "v_row"));
    assert(findSym(syms, "c_users") && findSym(syms, "c_users")->isCursor);
    assert(findSym(syms, "r_item") && findSym(syms, "r_item")->isIterator);
  }

  // 3. Dameng
  {
    const std::string dmSql =
        "CREATE OR REPLACE PROCEDURE dm_proc(p_uid IN INT, p_out OUT VARCHAR) AS "
        "  v_age users.age%TYPE; "
        "  CURSOR c_dm IS SELECT id FROM users; "
        "BEGIN "
        "  SELECT name INTO v_name FROM users WHERE id = p_uid; "
        "  FOR idx IN 1..10 LOOP "
        "    NULL; "
        "  END LOOP; "
        "END;";
    const auto syms = extractProceduralLocalSymbols(
        makeCtx(Dialect::Oracle, SqlExtension::Dameng, dmSql, dmSql.size(), &catalog));
    assert(findSym(syms, "p_uid") && findSym(syms, "p_uid")->valueType == ValueType::Integer);
    assert(findSym(syms, "p_out") && findSym(syms, "p_out")->isOutput);
    assert(findSym(syms, "v_age") && findSym(syms, "v_age")->valueType == ValueType::Integer);
    assert(findSym(syms, "c_dm") && findSym(syms, "c_dm")->isCursor);
    assert(findSym(syms, "v_name"));
    const auto *idx = findSym(syms, "idx");
    assert(idx && idx->isIterator && idx->valueType == ValueType::Integer);
  }

  // 4. MySQL
  {
    const std::string mySql =
        "CREATE PROCEDURE my_proc(IN p_user_id INT, OUT p_status VARCHAR(32)) "
        "BEGIN "
        "  DECLARE v_cnt INT DEFAULT 0; "
        "  DECLARE c_ord CURSOR FOR SELECT id FROM orders; "
        "  SET @x = 42; "
        "  SELECT status INTO v_cur_status FROM orders WHERE user_id = p_user_id; "
        "END";
    const auto syms = extractProceduralLocalSymbols(
        makeCtx(Dialect::MySQL, SqlExtension::None, mySql, mySql.size(), &catalog));
    assert(findSym(syms, "p_user_id") && findSym(syms, "p_user_id")->valueType == ValueType::Integer);
    assert(findSym(syms, "p_status") && findSym(syms, "p_status")->isOutput);
    assert(findSym(syms, "v_cnt") && findSym(syms, "v_cnt")->valueType == ValueType::Integer);
    assert(findSym(syms, "c_ord") && findSym(syms, "c_ord")->isCursor);
    const auto *atX = findSym(syms, "@x");
    assert(atX && atX->valueType == ValueType::Integer);
    assert(findSym(syms, "v_cur_status"));
  }

  // 5. SQL Server (T-SQL)
  {
    const std::string tsSql =
        "CREATE PROCEDURE dbo.ts_proc @p_id INT, @p_out NVARCHAR(50) OUTPUT AS "
        "BEGIN "
        "  DECLARE @x INT = 10, @label VARCHAR(40); "
        "  SET @y = 'hello'; "
        "  SELECT @y FROM users WHERE id = @p_id; "
        "END";
    const auto syms = extractProceduralLocalSymbols(
        makeCtx(Dialect::SQLServer, SqlExtension::None, tsSql, tsSql.size(), &catalog));
    const auto *pId = findSym(syms, "@p_id");
    assert(pId && pId->isParameter && pId->valueType == ValueType::Integer);
    const auto *pOut = findSym(syms, "@p_out");
    assert(pOut && pOut->isParameter && pOut->isOutput && pOut->valueType == ValueType::String);
    const auto *atX = findSym(syms, "@x");
    assert(atX && atX->valueType == ValueType::Integer);
    const auto *label = findSym(syms, "@label");
    assert(label && label->valueType == ValueType::String);
    const auto *atY = findSym(syms, "@y");
    assert(atY && atY->valueType == ValueType::String);

    // @label type feeds back into expected-type ranking.
    const std::string cmpSql = tsSql.substr(0, tsSql.find("END")) + "SELECT * FROM users WHERE @label = ";
    const auto hint = inferExpectedCompletionType(
        makeCtx(Dialect::SQLServer, SqlExtension::None, cmpSql, cmpSql.size(), &catalog));
    assert(hint.hasHint() && hint.stringContext);
  }

  // 6. End-to-end completeSql returns v_uid and direct ScopeSymbols dispatch
  // invokes procedural_local_symbols provider.
  {
    const std::string sql =
        "CREATE FUNCTION f_demo(p_factor INT) RETURNS INT LANGUAGE plpgsql AS $$ "
        "DECLARE v_uid users.id%TYPE; CURSOR c_demo IS SELECT id FROM users; "
        "BEGIN SELECT v_ FROM users; RETURN p_factor; END; $$";
    CompletionOptions opts;
    opts.enableTrace = true;
    const auto pos = sql.find("v_ ") + 2;
    const auto res = completeSql(Dialect::PostgreSQL, sql, pos, &catalog, {}, opts);
    assert(findItem(res, "v_uid") != nullptr);

    struct CollectingSink final : CompletionSink {
      std::vector<std::string> labels;
      std::string formatIdentifier(const std::string &name, bool) const override { return name; }
      std::string foldIdentifier(std::string_view name) const override { return std::string(name); }
      void doEmit(std::string label, std::string, std::string, CompletionKind, int,
                  std::size_t, std::size_t, std::optional<SourceRange>,
                  std::string_view, std::string_view) override {
        labels.push_back(std::move(label));
      }
      void doEmitKeyword(const std::string &word, const char *, int) override { labels.push_back(word); }
    };
    const auto stageCtx = makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, pos, &catalog);
    CollectingSink sink;
    std::vector<CompletionProviderTrace> trace;
    CompletionProviderRegistry::instance().runStage(CompletionStage::ScopeSymbols, stageCtx, sink, &trace);
    assert(std::find(sink.labels.begin(), sink.labels.end(), "v_uid") != sink.labels.end());
    assert(std::find(sink.labels.begin(), sink.labels.end(), "c_demo") != sink.labels.end());
    assert(std::any_of(trace.begin(), trace.end(), [](const CompletionProviderTrace &entry) {
      return entry.providerId == "procedural_local_symbols" && entry.stage == "scope_symbols";
    }));
  }
}

void testRegistryBackedExpectedType() {
  const auto catalog = buildSampleCatalog();
  const auto rels = makeRels(catalog);
  // SUBSTRING(name, <cursor>) expects integer position argument via registry/rules
  {
    const std::string sql = "SELECT SUBSTRING(name, ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.strictNumeric);
    assert(h.valueType == ValueType::Integer);
  }
  // WHERE age = <cursor> boosts integer columns/functions over strings
  {
    const std::string sql = "SELECT * FROM users u WHERE age = ";
    const auto h = inferExpectedCompletionType(
        makeCtx(Dialect::PostgreSQL, SqlExtension::None, sql, sql.size(), &catalog, &rels));
    assert(h.hasHint());
    assert(h.valueType == ValueType::Integer);
    std::vector<CompletionItem> items = {
        {"name", "name", "VARCHAR", CompletionKind::Column, {}, 0, 0, 100, {}},
        {"age", "age", "INTEGER", CompletionKind::Column, {}, 0, 0, 100, {}},
        {"REGEXP_LIKE", "REGEXP_LIKE()", "BOOLEAN", CompletionKind::Function, {}, 0, 0, 100, {}},
    };
    applyExpectedTypeRanking(h, items, "");
    assert(items[1].priority > items[0].priority);
    assert(items[1].priority > items[2].priority);
  }
}

} // namespace

int main() {
  testProviderRegistered();
  testExpectedTypeInference();
  testExpectedTypeRanking();
  testProceduralLocalSymbolsAllDialects();
  testRegistryBackedExpectedType();
  std::cout << "completion_expected_type_test: ALL PASSED\n";
  return 0;
}
