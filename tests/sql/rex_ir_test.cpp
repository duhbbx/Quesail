#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/optimizer/rel_rule.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_dialect_render.hpp"
#include "quesail/sql/optimizer/rex_ir_helpers.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond)
    throw std::runtime_error(msg);
}

sc::MemoryCatalog makeTestCatalog() {
  auto makeType = [](sc::TypeFamily fam, std::optional<int> bits = std::nullopt) {
    auto t = std::make_shared<sc::SqlType>();
    t->family = fam;
    t->bits = bits;
    if (fam == sc::TypeFamily::Integer)
      t->unsignedInteger = false;
    return t;
  };
  const auto intTy = makeType(sc::TypeFamily::Integer, 32);
  const auto strTy = makeType(sc::TypeFamily::VarCharacter);

  sc::TableDefinition users;
  users.database = "app";
  users.schema = "public";
  users.name = "users";
  users.kind = sc::ObjectKind::Table;
  users.complete = true;
  users.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"age", sc::ValueType::Integer, intTy, false, false},
      {"name", sc::ValueType::String, strTy, false, false},
  };

  sc::TableDefinition orders;
  orders.database = "app";
  orders.schema = "public";
  orders.name = "orders";
  orders.kind = sc::ObjectKind::Table;
  orders.complete = true;
  orders.columns = {
      {"order_id", sc::ValueType::Integer, intTy, true, false},
      {"user_id", sc::ValueType::Integer, intTy, false, false},
      {"amount", sc::ValueType::Integer, intTy, false, false},
  };

  sc::MemoryCatalog cat;
  cat.tables = {users, orders};
  return cat;
}

class InMemoryCursor final : public opt::RelationCursor {
  const std::vector<opt::LocalRow> &rows_;
  std::vector<std::size_t> cols_;
  std::size_t idx_ = 0;

public:
  InMemoryCursor(const std::vector<opt::LocalRow> &rows, std::vector<std::size_t> cols)
      : rows_(rows), cols_(std::move(cols)) {}
  std::optional<opt::LocalRow> next() override {
    if (idx_ >= rows_.size()) return std::nullopt;
    const auto &src = rows_[idx_++];
    opt::LocalRow out;
    out.reserve(cols_.size());
    for (const auto c : cols_) out.push_back(src.at(c));
    return out;
  }
};

class InMemoryProvider final : public opt::RelationProvider {
public:
  std::map<std::string, std::vector<opt::LocalRow>> tables;
  bool supportsOrderedReads(const sc::TableDefinition &) const override { return false; }
  std::unique_ptr<opt::RelationCursor> open(const opt::RelationScanRequest &req) override {
    auto it = tables.find(req.table.name);
    check(it != tables.end(), "missing test table: " + req.table.name);
    return std::make_unique<InMemoryCursor>(it->second, req.columns);
  }
};

void testAllOperatorRexLowering() {
  const auto cat = makeTestCatalog();
  const sc::NameResolutionContext names{"app", "public", sc::Dialect::PostgreSQL};
  const std::string sql =
      "SELECT u.id, COUNT(DISTINCT o.order_id) AS cnt "
      "FROM public.users u INNER JOIN public.orders o ON u.id = o.user_id "
      "WHERE u.age >= 18 "
      "GROUP BY GROUPING SETS ((u.id), ()) "
      "ORDER BY u.id DESC;";
  const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat, names);
  check(compiled && compiled->ok(),
        compiled && !compiled->diagnostics.empty() ? compiled->diagnostics.front().message : "lowering fixture compile failed");
  const auto optRes = opt::optimize(compiled->model);
  check(optRes.ok(),
        optRes.diagnostics.empty() ? "lowering fixture optimize failed" : optRes.diagnostics.front().message);

  bool sawFilterRex = false, sawJoinRex = false, sawProjectRex = false,
       sawSortRex = false, sawAggRex = false, sawGroupSetsRex = false;
  for (std::size_t i = 1; i < optRes.logical.nodes.size(); ++i) {
    const auto &n = optRes.logical.nodes[i];
    if (n.kind == opt::RelKind::Filter && opt::isFullySelfContainedRex(optRes.logical.rex, n.rexPredicates))
      sawFilterRex = true;
    if (n.kind == opt::RelKind::Join && opt::isFullySelfContainedRex(optRes.logical.rex, n.rexPredicates))
      sawJoinRex = true;
    if (n.kind == opt::RelKind::Project && opt::isFullySelfContainedRex(optRes.logical.rex, n.rexKeys))
      sawProjectRex = true;
    if (n.kind == opt::RelKind::Sort && opt::isFullySelfContainedRex(optRes.logical.rex, n.rexKeys))
      sawSortRex = true;
    if (n.kind == opt::RelKind::Aggregate && !n.rexGroupingSets.empty()) {
      sawAggRex = true;
      sawGroupSetsRex = true;
      check(!n.rexGroupingSets[0].empty() &&
                opt::isFullySelfContainedRex(optRes.logical.rex, n.rexGroupingSets[0]),
            "GROUPING SETS first branch must lower to self-contained Rex");
    }
  }
  check(sawFilterRex, "Filter rexPredicates missing or contains ModelRef");
  check(sawJoinRex, "Join rexPredicates missing or contains ModelRef");
  check(sawProjectRex, "Project rexKeys (incl COUNT(DISTINCT)) missing or contains ModelRef");
  check(sawSortRex, "Sort rexKeys missing or contains ModelRef");
  check(sawAggRex && sawGroupSetsRex, "Aggregate rexGroupingSets missing");
}

void testUnifiedRexAlgebraAnd3VL() {
  opt::RexArena rex;
  opt::RexSimplifyContext ctx;
  ctx.dialect = {sc::Dialect::PostgreSQL, sc::SqlExtension::None};
  ctx.inputTypes = {sc::TypeFamily::Integer, sc::TypeFamily::VarCharacter};
  ctx.nonNullInputs = {false, false};
  ctx.unknownAsFalse = true;

  auto mkRef = [&](std::size_t ord, const char *name) {
    opt::RexNode n;
    n.kind = opt::RexKind::InputRef;
    n.inputOrdinal = ord;
    n.column = opt::ColumnRef{1, 0, name};
    return rex.add(std::move(n));
  };
  auto mkInt = [&](std::int64_t v) {
    opt::RexNode n;
    n.kind = opt::RexKind::Int64;
    n.intValue = v;
    n.text = std::to_string(v);
    return rex.add(std::move(n));
  };
  auto mkStr = [&](const char *s) {
    opt::RexNode n;
    n.kind = opt::RexKind::String;
    n.text = s;
    return rex.add(std::move(n));
  };
  auto mkBin = [&](const char *op, opt::RexId l, opt::RexId r) {
    opt::RexNode n;
    n.kind = opt::RexKind::Binary;
    n.text = op;
    n.args = {l, r};
    return rex.add(std::move(n));
  };
  auto mkCast = [&](const char *ty, opt::RexId inner) {
    opt::RexNode n;
    n.kind = opt::RexKind::Cast;
    n.text = ty;
    n.args = {inner};
    return rex.add(std::move(n));
  };

  const opt::RexId a = mkRef(0, "a");
  const opt::RexId s = mkRef(1, "s");
  const auto pgPolicy = opt::optimizerDialectPolicy(ctx.dialect);
  auto render = [&](opt::RexId id) {
    return rex.renderSql(id, pgPolicy, [&](std::size_t o) { return o == 0 ? "a" : "s"; }, nullptr);
  };

  // 1. Cast algebra: double-cast collapse, constant int/str cast folding, NULL cast
  const auto doubleCast = opt::simplifyCastAlgebra(rex, mkCast("VARCHAR", mkCast("varchar", s)), ctx);
  check(render(doubleCast) == "CAST(s AS VARCHAR)", "double cast collapse failed: " + render(doubleCast));
  const auto strToInt = opt::simplifyCastAlgebra(rex, mkCast("INTEGER", mkStr("42")), ctx);
  check(rex.get(strToInt).kind == opt::RexKind::Int64 && rex.get(strToInt).intValue == 42,
        "CAST('42' AS INTEGER) folding failed");
  opt::RexNode nullNode;
  nullNode.kind = opt::RexKind::Null;
  const opt::RexId nullId = rex.add(std::move(nullNode));
  check(rex.get(opt::simplifyCastAlgebra(rex, mkCast("BIGINT", nullId), ctx)).kind == opt::RexKind::Null,
        "CAST(NULL AS BIGINT) folding failed");

  // 2. Oracle NULL || 'abc' must NOT fold to NULL (3VL dialect guard)
  opt::RexSimplifyContext oraCtx = ctx;
  oraCtx.dialect = {sc::Dialect::Oracle, sc::SqlExtension::None};
  oraCtx.unknownAsFalse = false;
  const opt::RexId oraConcat = opt::simplifyThreeValuedLogic(rex, mkBin("||", nullId, mkStr("abc")), oraCtx);
  check(rex.get(oraConcat).kind == opt::RexKind::Binary, "Oracle NULL || 'abc' must not fold to NULL");
  const opt::RexId pgEqNull = opt::simplifyThreeValuedLogic(rex, mkBin("=", nullId, a), oraCtx);
  check(rex.get(pgEqNull).kind == opt::RexKind::Null, "PG NULL = a must fold to NULL in non-unknownAsFalse mode");

  // 3. Interval & point-set cross-conjunct algebra
  // a > 10 AND a > 5 -> a > 10
  const auto redundant = opt::simplifyConjunctsAlgebra(
      rex, {mkBin(">", a, mkInt(10)), mkBin(">", a, mkInt(5))}, ctx);
  check(!redundant.contradiction && redundant.removedRedundantCount >= 1 &&
            redundant.conjuncts.size() == 1 && render(redundant.conjuncts[0]) == "(a > 10)",
        "redundant lower bound reduction failed");

  // a > 5 AND a < 6 on integer column -> contradiction!
  const auto intGap = opt::simplifyConjunctsAlgebra(
      rex, {mkBin(">", a, mkInt(5)), mkBin("<", a, mkInt(6))}, ctx);
  check(intGap.contradiction, "integer open gap (a > 5 AND a < 6) must be contradiction");

  // a >= 10 AND a <= 10 -> a = 10
  const auto singleton = opt::simplifyConjunctsAlgebra(
      rex, {mkBin(">=", a, mkInt(10)), mkBin("<=", a, mkInt(10))}, ctx);
  check(!singleton.contradiction && singleton.conjuncts.size() == 1 &&
            render(singleton.conjuncts[0]) == "(a = 10)",
        "closed interval singleton failed");

  // a IN (1, 2, 3, 4) AND a >= 3 AND a <> 4 -> a = 3
  opt::RexNode inNode;
  inNode.kind = opt::RexKind::InList;
  inNode.args = {a, mkInt(1), mkInt(2), mkInt(3), mkInt(4)};
  const auto narrowed = opt::simplifyConjunctsAlgebra(
      rex, {rex.add(std::move(inNode)), mkBin(">=", a, mkInt(3)), mkBin("<>", a, mkInt(4))}, ctx);
  check(!narrowed.contradiction && narrowed.conjuncts.size() == 1 &&
            render(narrowed.conjuncts[0]) == "(a = 3)",
        "IN-list narrowing + <> to equality failed");

  // a > 5 AND a IS NULL -> contradiction under unknownAsFalse
  opt::RexNode isNull;
  isNull.kind = opt::RexKind::IsNull;
  isNull.args = {a};
  const auto nullContra = opt::simplifyConjunctsAlgebra(
      rex, {mkBin(">", a, mkInt(5)), rex.add(std::move(isNull))}, ctx);
  check(nullContra.contradiction, "a > 5 AND a IS NULL must be contradiction");

  // OR bound absorption: a > 5 OR a > 10 -> a > 5
  const auto orAbsorb = opt::simplifyDisjunctsAlgebra(
      rex, {mkBin(">", a, mkInt(5)), mkBin(">", a, mkInt(10))}, ctx);
  check(render(orAbsorb) == "(a > 5)", "OR bound absorption failed: " + render(orAbsorb));
}

void testSharedLintIntegration() {
  const auto cat = makeTestCatalog();
  const sc::NameResolutionContext names{"app", "public", sc::Dialect::PostgreSQL};

  const auto checkLint = [&](const std::string &sql, sc::DiagnosticSeverity expectedSev,
                             bool expectFix) {
    const auto comp = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat, names);
    check(comp && comp->ok(), "lint fixture failed compile: " + sql);
    const auto lintDiags = opt::lintSql(sc::Dialect::PostgreSQL, sql, *comp, &cat, names);
    bool matched = false;
    for (const auto &d : lintDiags) {
      if (d.ruleId == "lint.constant_filter" && d.severity == expectedSev) {
        if (!expectFix || !d.quickFixes.empty())
          matched = true;
      }
    }
    check(matched, "expected lint.constant_filter diagnostic missing for: " + sql);
  };

  checkLint("SELECT id FROM public.users WHERE age > 10 AND age < 5;", sc::DiagnosticSeverity::Warning, false);
  checkLint("SELECT id FROM public.users WHERE age > 10 AND age > 5;", sc::DiagnosticSeverity::Info, true);
}

void testIrCrossDialectConversionAndEquivalence() {
  const auto cat = makeTestCatalog();
  opt::IrQueryConversionOptions opts;
  opts.conversion.catalog = &cat;
  opts.conversion.names = {"app", "public", sc::Dialect::PostgreSQL};

  // 1. PG -> MySQL (COALESCE, CHAR_LENGTH, CAST, NULLS LAST, LIMIT, redundant bound simplified)
  const std::string srcSql =
      "SELECT u.id, u.age, COALESCE(u.name, 'guest') AS label, CAST(u.age AS VARCHAR(10)) AS age_txt "
      "FROM public.users u "
      "WHERE u.age > 10 AND u.age > 5 AND CHAR_LENGTH(COALESCE(u.name, 'guest')) > 2 "
      "ORDER BY u.age DESC NULLS LAST LIMIT 5;";
  const auto pgToMy = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::MySQL, sc::SqlExtension::None}, srcSql, opts);
  check(pgToMy.usedIrPipeline && pgToMy.conversion.ok(),
        "PG -> MySQL IR conversion failed: " + pgToMy.fallbackReason);
  check(pgToMy.selfContainedRexExprs > 0 && pgToMy.simplifiedPredicates > 0,
        "Expected Rex expressions and Hep algebraic simplification during IR conversion");
  check(pgToMy.conversion.sql.find("FROM (SELECT") == std::string::npos,
        "PG -> MySQL IR conversion must emit flat single-block SQL: " + pgToMy.conversion.sql);
  check(pgToMy.conversion.sql.find("AS `label`") != std::string::npos &&
            pgToMy.conversion.sql.find("AS `age_txt`") != std::string::npos,
        "PG -> MySQL IR conversion must preserve explicit aliases: " + pgToMy.conversion.sql);
  check(pgToMy.conversion.sql.find("LIMIT 5") != std::string::npos,
        "MySQL output missing LIMIT 5: " + pgToMy.conversion.sql);
  check(pgToMy.conversion.sql.find("CAST(") != std::string::npos &&
            pgToMy.conversion.sql.find("CHAR(10)") != std::string::npos,
        "MySQL CAST must rewrite VARCHAR(10) -> CHAR(10): " + pgToMy.conversion.sql);
  check(pgToMy.conversion.sql.find("> 5") == std::string::npos,
        "Redundant bound `> 5` should have been eliminated in IR: " + pgToMy.conversion.sql);

  // 2. PG -> Dameng (Oracle extension)
  const auto pgToDm = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::Oracle, sc::SqlExtension::Dameng}, srcSql, opts);
  check(pgToDm.usedIrPipeline && pgToDm.conversion.ok(),
        "PG -> Dameng IR conversion failed: " + pgToDm.fallbackReason);
  check(pgToDm.conversion.sql.find("FROM (SELECT") == std::string::npos,
        "PG -> Dameng IR conversion must emit flat single-block SQL: " + pgToDm.conversion.sql);
  check(pgToDm.conversion.sql.find("LENGTH(") != std::string::npos &&
            pgToDm.conversion.sql.find("VARCHAR2(10)") != std::string::npos &&
            pgToDm.conversion.sql.find("FETCH NEXT 5 ROWS ONLY") != std::string::npos,
        "Dameng IR conversion missed dialect lowering: " + pgToDm.conversion.sql);

  // 3. PG -> SQL Server (both ORDER BY pagination and un-ordered TOP (N))
  const auto pgToMssql = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::SQLServer, sc::SqlExtension::None},
      "SELECT u.id, u.age FROM public.users u WHERE u.age >= 18 ORDER BY u.id ASC LIMIT 3;",
      opts);
  check(pgToMssql.usedIrPipeline && pgToMssql.conversion.ok(),
        "PG -> SQLServer IR conversion failed: " + pgToMssql.fallbackReason);
  check(pgToMssql.conversion.sql.find("FROM (SELECT") == std::string::npos &&
            pgToMssql.conversion.sql.find("OFFSET 0 ROWS FETCH NEXT 3 ROWS ONLY") != std::string::npos &&
            pgToMssql.conversion.sql.find("[public].[users]") != std::string::npos,
        "SQL Server flat IR lowering mismatch: " + pgToMssql.conversion.sql);

  const auto pgToMssqlTop = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::SQLServer, sc::SqlExtension::None},
      "SELECT u.id FROM public.users u WHERE u.age >= 18 LIMIT 3;", opts);
  check(pgToMssqlTop.usedIrPipeline && pgToMssqlTop.conversion.ok() &&
            pgToMssqlTop.conversion.sql.find("SELECT TOP (3) ") != std::string::npos,
        "SQL Server unordered TOP (3) flat IR lowering mismatch: " + pgToMssqlTop.conversion.sql);

  // 4. Unbound / No-Catalog single-table & JOIN IR conversions
  opt::IrQueryConversionOptions noCatOpts;
  noCatOpts.conversion.catalog = nullptr;
  noCatOpts.conversion.names = {"", "", sc::Dialect::Oracle};
  const auto dmToPgNoCat = opt::convertQueryViaIr(
      {sc::Dialect::Oracle, sc::SqlExtension::Dameng},
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      "SELECT u.id, NVL(u.name, 'anon') AS nm, CAST(u.id AS VARCHAR2(10)) AS id_txt "
      "FROM \"APP\".\"USERS\" u WHERE u.id > 10 AND u.id > 2 ORDER BY u.id FETCH NEXT 5 ROWS ONLY;",
      noCatOpts);
  check(dmToPgNoCat.usedIrPipeline && dmToPgNoCat.conversion.ok(),
        "No-catalog Dameng -> PG IR conversion failed: " + dmToPgNoCat.fallbackReason);
  check(dmToPgNoCat.conversion.sql.find("COALESCE(") != std::string::npos &&
            dmToPgNoCat.conversion.sql.find("VARCHAR(10)") != std::string::npos &&
            dmToPgNoCat.conversion.sql.find("LIMIT 5") != std::string::npos &&
            dmToPgNoCat.conversion.sql.find("> 2") == std::string::npos,
        "No-catalog Dameng -> PG IR missed algebra/dialect lowering: " + dmToPgNoCat.conversion.sql);

  noCatOpts.conversion.names = {"", "", sc::Dialect::PostgreSQL};
  const auto joinNoCat = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::MySQL, sc::SqlExtension::None},
      "SELECT u.id, o.amount FROM app.users u INNER JOIN app.orders o ON u.id = o.user_id "
      "WHERE o.amount > 10 AND o.amount > 2 ORDER BY o.id DESC LIMIT 4;",
      noCatOpts);
  check(joinNoCat.usedIrPipeline && joinNoCat.conversion.ok(),
        "No-catalog JOIN PG -> MySQL IR conversion failed: " + joinNoCat.fallbackReason);
  check(joinNoCat.conversion.sql.find("INNER JOIN") != std::string::npos &&
            joinNoCat.conversion.sql.find("LIMIT 4") != std::string::npos &&
            joinNoCat.conversion.sql.find("> 2") == std::string::npos &&
            joinNoCat.conversion.sql.find("FROM (SELECT") == std::string::npos,
        "No-catalog JOIN flat IR output mismatch: " + joinNoCat.conversion.sql);

  // 5. DDL fallback cleanly returns AST conversion without crashing
  opt::IrQueryConversionOptions ddlOpts{};
  ddlOpts.conversion.allowDdlTransactionChange = true;
  const auto ddlRes = opt::convertQueryViaIr(
      {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
      {sc::Dialect::MySQL, sc::SqlExtension::None},
      "CREATE TABLE t(id INT PRIMARY KEY);", ddlOpts);
  check(!ddlRes.usedIrPipeline && ddlRes.conversion.ok(),
        ddlRes.conversion.diagnostics.empty()
            ? "DDL fallback failed"
            : ("DDL fallback failed: " + ddlRes.conversion.diagnostics.front().message));

  // 6. Interpreter equivalence checks (including RexKind::Call COALESCE & RexKind::Case)
  InMemoryProvider data;
  data.tables["users"] = {
      {std::int64_t{1}, std::int64_t{15}, opt::LocalText{"alice"}},
      {std::int64_t{2}, std::int64_t{25}, opt::LocalText{"bob"}},
      {std::int64_t{3}, std::int64_t{30}, std::monostate{}},
      {std::int64_t{4}, std::int64_t{19}, opt::LocalText{"carol"}},
  };
  for (const std::string &pgQuery : {
           std::string("SELECT u.id, u.age FROM public.users u WHERE u.age > 18 AND u.age >= 20;"),
           std::string("SELECT u.id, u.age FROM public.users u "
                       "WHERE COALESCE(u.age, 0) >= 20 AND CASE WHEN u.age > 24 THEN TRUE ELSE FALSE END;")}) {
    const auto pgToPg = opt::convertQueryViaIr(
        {sc::Dialect::PostgreSQL, sc::SqlExtension::None},
        {sc::Dialect::PostgreSQL, sc::SqlExtension::None}, pgQuery, opts);
    check(pgToPg.usedIrPipeline && pgToPg.conversion.ok(),
          "PG -> PG IR self-roundtrip failed: " + pgToPg.fallbackReason);

    const auto origComp = sc::compile(sc::Dialect::PostgreSQL, pgQuery, {}, &cat, opts.conversion.names);
    const auto irComp = sc::compile(sc::Dialect::PostgreSQL, pgToPg.conversion.sql, {}, &cat, opts.conversion.names);
    check(origComp->ok() && irComp->ok(), "equivalence compile failed: " + pgToPg.conversion.sql);
    opt::InterpreterLimits lims;
    auto origOut = opt::interpretWithRelations(origComp->model, data, lims);
    auto irOut = opt::interpretWithRelations(irComp->model, data, lims);
    check(origOut.ok(), origOut.diagnostics.empty() ? "orig interpreter failed" : ("orig interpreter failed: " + origOut.diagnostics.front().message));
    check(irOut.ok(), irOut.diagnostics.empty() ? "ir interpreter failed" : ("ir interpreter failed: " + irOut.diagnostics.front().message + " | sql: " + pgToPg.conversion.sql));
    std::sort(origOut.rows.begin(), origOut.rows.end());
    std::sort(irOut.rows.begin(), irOut.rows.end());
    check(origOut.rows == irOut.rows && origOut.rows.size() == 2,
          "IR-simplified SQL diverged in interpreter rows!");
  }
}

void testExpandedDeclarativeRelRulesAndPureRex() {
  const auto &reg = opt::sharedDeclarativeRelRules();
  check(reg.rules().size() >= 25,
        "Expected >= 25 built-in declarative RelRules, got " + std::to_string(reg.rules().size()));
  for (const char *name : {
           "DeclarativeFilterDropTrue", "DeclarativeFilterDeduplicate",
           "DeclarativeSortRemoveRedundant", "DeclarativeSortDeduplicateKeys",
           "DeclarativeCalcRemoveIdentity", "DeclarativeProjectMergeRex",
           "DeclarativeSimplifyOuterJoinRex",
           "DeclarativeFilterPushThroughProject",
           "DeclarativeFilterPushThroughAggregate",
           "DeclarativeFilterPushThroughSetOp",
           "DeclarativeFilterPushThroughWindow",
           "DeclarativeFilterPushThroughSort",
           "DeclarativeFilterSplitJoin",
           "DeclarativeSortLimitMerge",
           "DeclarativeSortPushThroughUnion",
           "DeclarativeDistinctRemoveOverUnique",
           "DeclarativePruneEmptyJoin",
           "DeclarativePruneEmptyFilter",
           "DeclarativePruneEmptyProject",
           "DeclarativePruneEmptySort",
           "DeclarativeAggregateRemoveRedundant",
           "DeclarativePruneEmptyLimit",
           "DeclarativeFilterDropContradiction"}) {
    check(reg.find(name) != nullptr, std::string("Missing declarative rule: ") + name);
  }

  opt::LogicalPlan plan;
  plan.program.sourceDialect = sc::Dialect::PostgreSQL;
  plan.nodes.emplace_back(); // slot 0 reserved
  const opt::ColumnRef colA{1, 1, "a"};
  const opt::ColumnRef colB{1, 1, "b"};
  const opt::ColumnRef colC{1, 2, "c"};

  auto addNode = [&](opt::RelNode n) -> opt::RelId {
    plan.nodes.push_back(std::move(n));
    return static_cast<opt::RelId>(plan.nodes.size() - 1);
  };
  auto makeBool = [&](bool v) {
    opt::RexNode r; r.kind = opt::RexKind::Boolean; r.boolValue = v; r.typeFamily = sc::TypeFamily::Boolean;
    return plan.rex.intern(std::move(r));
  };
  auto makeRef = [&](std::size_t ord, const opt::ColumnRef &c) {
    opt::RexNode r; r.kind = opt::RexKind::InputRef; r.inputOrdinal = ord; r.column = c;
    return plan.rex.intern(std::move(r));
  };
  auto makeIsNotNull = [&](opt::RexId arg) {
    opt::RexNode r; r.kind = opt::RexKind::IsNotNull; r.args = {arg}; r.typeFamily = sc::TypeFamily::Boolean;
    return plan.rex.intern(std::move(r));
  };

  opt::RelNode scanL; scanL.kind = opt::RelKind::Scan; scanL.table = 1; scanL.outputs = {colA, colB};
  const opt::RelId scanLId = addNode(scanL);
  opt::RelNode scanR; scanR.kind = opt::RelKind::Scan; scanR.table = 2; scanR.outputs = {colC};
  const opt::RelId scanRId = addNode(scanR);

  // 1. FilterDropTrue + FilterDeduplicate on pure-Rex Filter
  const opt::RexId refA = makeRef(0, colA);
  const opt::RexId refB = makeRef(1, colB);
  const opt::RexId refC = makeRef(2, colC);
  const opt::RexId nnA = makeIsNotNull(refA);
  opt::RelNode flt; flt.kind = opt::RelKind::Filter; flt.inputs = {scanLId}; flt.outputs = {colA, colB};
  flt.rexPredicates = {makeBool(true), nnA, nnA};
  const opt::RelId fltId = addNode(flt);
  opt::RelRuleContext ctx{plan, {}, 4096};
  const auto fltRun = reg.runFixedPoint(ctx, fltId);
  check(plan.nodes[fltRun.root].kind == opt::RelKind::Filter &&
            plan.nodes[fltRun.root].rexPredicates.size() == 1,
        "DeclarativeFilterDropTrue/Deduplicate failed to reduce to 1 predicate");

  // 2. SortRemoveRedundant + SortDeduplicateKeys
  opt::RelNode s1; s1.kind = opt::RelKind::Sort; s1.inputs = {scanLId}; s1.outputs = {colA, colB};
  s1.rexKeys = {refA, refA}; s1.descending = {false, false};
  s1.nullOrdering = {"", ""};
  const opt::RelId s1Id = addNode(s1);
  opt::RelNode s2 = s1; s2.inputs = {s1Id}; s2.rexKeys = {refA}; s2.descending = {false};
  s2.nullOrdering = {""};
  const opt::RelId s2Id = addNode(s2);
  const auto sortRun = reg.runFixedPoint(ctx, s2Id);
  check(plan.nodes[sortRun.root].kind == opt::RelKind::Sort &&
            plan.nodes[sortRun.root].rexKeys.size() == 1 &&
            plan.nodes[sortRun.root].inputs[0] == scanLId,
        "DeclarativeSort rules failed to dedupe and collapse stacked Sort");

  // 3. CalcRemoveIdentity
  opt::RelNode calc; calc.kind = opt::RelKind::Calc; calc.inputs = {scanLId}; calc.outputs = {colA, colB};
  calc.rexKeys = {refA, refB};
  const opt::RelId calcId = addNode(calc);
  const auto calcRun = reg.runFixedPoint(ctx, calcId);
  check(calcRun.root == scanLId, "DeclarativeCalcRemoveIdentity failed to collapse identity Calc");

  // 4. ProjectMergeRex
  opt::RelNode pInner; pInner.kind = opt::RelKind::Project; pInner.inputs = {scanLId};
  pInner.outputs = {colB, colA}; pInner.rexKeys = {refB, refA};
  const opt::RelId pInnerId = addNode(pInner);
  opt::RelNode pOuter; pOuter.kind = opt::RelKind::Project; pOuter.inputs = {pInnerId};
  pOuter.outputs = {colA}; pOuter.rexKeys = {makeRef(1, colA)};
  const opt::RelId pOuterId = addNode(pOuter);
  const auto projRun = reg.runFixedPoint(ctx, pOuterId);
  check(plan.nodes[projRun.root].kind == opt::RelKind::Project &&
            plan.nodes[projRun.root].inputs[0] == scanLId &&
            plan.nodes[projRun.root].rexKeys.size() == 1 &&
            plan.rex.get(plan.nodes[projRun.root].rexKeys[0]).inputOrdinal == 0,
        "DeclarativeProjectMergeRex failed to compose InputRefs");

  // 5. SimplifyOuterJoinRex (LEFT JOIN + right.c IS NOT NULL -> INNER JOIN)
  opt::RelNode lj; lj.kind = opt::RelKind::Join; lj.join = sc::JoinKind::Left;
  lj.inputs = {scanLId, scanRId}; lj.outputs = {colA, colB, colC};
  const opt::RelId ljId = addNode(lj);
  opt::RelNode jf; jf.kind = opt::RelKind::Filter; jf.inputs = {ljId}; jf.outputs = {colA, colB, colC};
  jf.rexPredicates = {makeIsNotNull(refC)};
  const opt::RelId jfId = addNode(jf);
  const auto joinRun = reg.runFixedPoint(ctx, jfId);
  const opt::RelId simplifiedJoin = plan.nodes[joinRun.root].inputs[0];
  check(plan.nodes[simplifiedJoin].join == sc::JoinKind::Inner,
        "DeclarativeSimplifyOuterJoinRex failed to reduce LEFT JOIN to INNER JOIN");

  // 6. rexFlattenConjuncts + rexExtractNullFacts
  opt::RexNode andNode; andNode.kind = opt::RexKind::And; andNode.args = {nnA, makeIsNotNull(refB)};
  const opt::RexId andId = plan.rex.intern(std::move(andNode));
  std::vector<opt::RexId> terms;
  check(opt::rexFlattenConjuncts(plan.rex, andId, terms) && terms.size() == 2,
        "rexFlattenConjuncts failed");
  const auto facts = opt::rexExtractNullFacts(plan.rex, andId, {colA, colB});
  check(!facts.impossible && facts.nonNull.size() == 2, "rexExtractNullFacts failed");

  // 7. DeclarativeFilterPushThroughSort: Filter(Sort(Scan)) -> Sort(Filter(Scan))
  opt::RelNode sortOverScan; sortOverScan.kind = opt::RelKind::Sort;
  sortOverScan.inputs = {scanLId}; sortOverScan.outputs = {colA, colB};
  sortOverScan.rexKeys = {refA}; sortOverScan.descending = {false}; sortOverScan.nullOrdering = {""};
  const opt::RelId sortOverScanId = addNode(sortOverScan);
  opt::RelNode fltOverSort; fltOverSort.kind = opt::RelKind::Filter;
  fltOverSort.inputs = {sortOverScanId}; fltOverSort.outputs = {colA, colB};
  fltOverSort.rexPredicates = {nnA};
  const opt::RelId fltOverSortId = addNode(fltOverSort);
  const auto pushSortRun = reg.runFixedPoint(ctx, fltOverSortId);
  check(plan.nodes[pushSortRun.root].kind == opt::RelKind::Sort &&
            plan.nodes[plan.nodes[pushSortRun.root].inputs[0]].kind == opt::RelKind::Filter,
        "DeclarativeFilterPushThroughSort failed");

  // 8. DeclarativeFilterSplitJoin: Filter(InnerJoin(L, R)) -> Join(Filter(L), Filter(R))
  opt::RelNode ij; ij.kind = opt::RelKind::Join; ij.join = sc::JoinKind::Inner;
  ij.inputs = {scanLId, scanRId}; ij.outputs = {colA, colB, colC};
  const opt::RelId ijId = addNode(ij);
  opt::RelNode fltIj; fltIj.kind = opt::RelKind::Filter;
  fltIj.inputs = {ijId}; fltIj.outputs = {colA, colB, colC};
  fltIj.rexPredicates = {nnA, makeIsNotNull(refC)};
  const opt::RelId fltIjId = addNode(fltIj);
  const auto splitJoinRun = reg.runFixedPoint(ctx, fltIjId);
  check(plan.nodes[splitJoinRun.root].kind == opt::RelKind::Join &&
            plan.nodes[plan.nodes[splitJoinRun.root].inputs[0]].kind == opt::RelKind::Filter &&
            plan.nodes[plan.nodes[splitJoinRun.root].inputs[1]].kind == opt::RelKind::Filter,
        "DeclarativeFilterSplitJoin failed");

  // 9. DeclarativeSortLimitMerge: Limit(Sort(Scan)) -> Limit with sort keys
  opt::RelNode limOverSort; limOverSort.kind = opt::RelKind::Limit;
  limOverSort.inputs = {sortOverScanId}; limOverSort.outputs = {colA, colB};
  limOverSort.rowLimit = 10.0; limOverSort.rowOffset = 0.0;
  const opt::RelId limOverSortId = addNode(limOverSort);
  const auto topNRun = reg.runFixedPoint(ctx, limOverSortId);
  check(plan.nodes[topNRun.root].kind == opt::RelKind::Limit &&
            plan.nodes[topNRun.root].inputs[0] == scanLId &&
            plan.nodes[topNRun.root].rexKeys.size() == 1,
        "DeclarativeSortLimitMerge failed");

  // 10. DeclarativePruneEmpty* & DeclarativeFilterDropContradiction
  opt::RelNode emptyVals; emptyVals.kind = opt::RelKind::Values;
  emptyVals.outputs = {colA, colB}; emptyVals.valueCount = 0;
  const opt::RelId emptyValsId = addNode(emptyVals);
  opt::RelNode emptyJoin; emptyJoin.kind = opt::RelKind::Join; emptyJoin.join = sc::JoinKind::Inner;
  emptyJoin.inputs = {emptyValsId, scanRId}; emptyJoin.outputs = {colA, colB, colC};
  const opt::RelId emptyJoinId = addNode(emptyJoin);
  const auto pruneJoinRun = reg.runFixedPoint(ctx, emptyJoinId);
  check(plan.nodes[pruneJoinRun.root].kind == opt::RelKind::Values &&
            plan.nodes[pruneJoinRun.root].valueCount == 0,
        "DeclarativePruneEmptyJoin failed");

  opt::RelNode falseFlt; falseFlt.kind = opt::RelKind::Filter;
  falseFlt.inputs = {scanLId}; falseFlt.outputs = {colA, colB};
  falseFlt.rexPredicates = {makeBool(false)};
  const opt::RelId falseFltId = addNode(falseFlt);
  const auto falseFltRun = reg.runFixedPoint(ctx, falseFltId);
  check(plan.nodes[falseFltRun.root].kind == opt::RelKind::Values &&
            plan.nodes[falseFltRun.root].valueCount == 0,
        "DeclarativeFilterDropContradiction failed");

  // 11. DeclarativeDistinctRemoveOverUnique
  opt::RelNode oneRow; oneRow.kind = opt::RelKind::Values;
  oneRow.outputs = {colA, colB}; oneRow.valueCount = 1;
  const opt::RelId oneRowId = addNode(oneRow);
  opt::RelNode distProj; distProj.kind = opt::RelKind::Project; distProj.distinct = true;
  distProj.inputs = {oneRowId}; distProj.outputs = {colA, colB};
  distProj.rexKeys = {refA, refB};
  const opt::RelId distProjId = addNode(distProj);
  const auto distRun = reg.runFixedPoint(ctx, distProjId);
  check(!plan.nodes[distRun.root].distinct,
        "DeclarativeDistinctRemoveOverUnique failed");

  // 12. DeclarativeFilterPushThroughProject
  opt::RelNode projSwap; projSwap.kind = opt::RelKind::Project;
  projSwap.inputs = {scanLId}; projSwap.outputs = {colB, colA};
  projSwap.rexKeys = {refB, refA};
  const opt::RelId projSwapId = addNode(projSwap);
  opt::RelNode fltSwap; fltSwap.kind = opt::RelKind::Filter;
  fltSwap.inputs = {projSwapId}; fltSwap.outputs = {colB, colA};
  fltSwap.rexPredicates = {makeIsNotNull(makeRef(1, colA))};
  const opt::RelId fltSwapId = addNode(fltSwap);
  const auto pushProjRun = reg.runFixedPoint(ctx, fltSwapId);
  check(plan.nodes[pushProjRun.root].kind == opt::RelKind::Project &&
            plan.nodes[plan.nodes[pushProjRun.root].inputs[0]].kind == opt::RelKind::Filter,
        "DeclarativeFilterPushThroughProject failed");

  // 13. DeclarativeSortPushThroughUnion
  opt::RelNode unionNode; unionNode.kind = opt::RelKind::SetOperation;
  unionNode.setKind = sc::SetKind::Union; unionNode.distinct = false;
  unionNode.inputs = {scanLId, scanLId}; unionNode.outputs = {colA, colB};
  const opt::RelId unionId = addNode(unionNode);
  opt::RelNode topUnion; topUnion.kind = opt::RelKind::Limit;
  topUnion.inputs = {unionId}; topUnion.outputs = {colA, colB};
  topUnion.rexKeys = {refA}; topUnion.descending = {false}; topUnion.nullOrdering = {""};
  topUnion.rowLimit = 5.0; topUnion.rowOffset = 2.0;
  const opt::RelId topUnionId = addNode(topUnion);
  const auto unionRun = reg.runFixedPoint(ctx, topUnionId);
  const auto &uAfter = plan.nodes[plan.nodes[unionRun.root].inputs[0]];
  check(uAfter.kind == opt::RelKind::SetOperation &&
            plan.nodes[uAfter.inputs[0]].kind == opt::RelKind::Limit &&
            plan.nodes[uAfter.inputs[0]].rowLimit == 7.0 &&
            plan.nodes[uAfter.inputs[1]].kind == opt::RelKind::Limit &&
            plan.nodes[uAfter.inputs[1]].rowLimit == 7.0,
        "DeclarativeSortPushThroughUnion failed");
}

} // namespace

int main() {
  try {
    testAllOperatorRexLowering();
    testUnifiedRexAlgebraAnd3VL();
    testSharedLintIntegration();
    testIrCrossDialectConversionAndEquivalence();
    testExpandedDeclarativeRelRulesAndPureRex();
    std::cout << "PASS rex-ir: all-operator lowering, unified 3VL/interval algebra, Lint, IR conversion, and interpreter equivalence\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL rex-ir: " << e.what() << '\n';
    return 1;
  }
}
