#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/plan_sql.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

void check(bool cond, const std::string &msg) {
  if (!cond) throw std::runtime_error(msg);
}

bool contains(const std::string &haystack, const std::string &needle) {
  return haystack.find(needle) != std::string::npos;
}

sc::DialectProfile pgProfile() { return {sc::Dialect::PostgreSQL, sc::SqlExtension::None}; }
sc::DialectProfile mysqlProfile() { return {sc::Dialect::MySQL, sc::SqlExtension::None}; }
sc::DialectProfile oracleProfile() { return {sc::Dialect::Oracle, sc::SqlExtension::None}; }
sc::DialectProfile sqlServerProfile() { return {sc::Dialect::SQLServer, sc::SqlExtension::None}; }

sc::MemoryCatalog makeCatalog() {
  auto makeType = [](sc::TypeFamily fam, std::optional<int> bits = std::nullopt,
                     std::optional<int> precision = std::nullopt,
                     std::optional<int> scale = std::nullopt) {
    auto t = std::make_shared<sc::SqlType>();
    t->family = fam;
    t->bits = bits;
    t->precision = precision;
    t->scale = scale;
    if (fam == sc::TypeFamily::Integer) t->unsignedInteger = false;
    return t;
  };
  const auto intTy = makeType(sc::TypeFamily::Integer, 32);
  const auto bigTy = makeType(sc::TypeFamily::Integer, 64);
  const auto strTy = makeType(sc::TypeFamily::VarCharacter);

  sc::TableDefinition left;
  left.database = "app";
  left.schema = "public";
  left.name = "emit_left_owned";
  left.kind = sc::ObjectKind::Table;
  left.complete = true;
  left.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"score", sc::ValueType::Integer, intTy, false, false},
      {"ref", sc::ValueType::Integer, intTy, false, false},
      {"private_text", sc::ValueType::String, strTy, false, false},
  };

  sc::TableDefinition right;
  right.database = "app";
  right.schema = "public";
  right.name = "emit_right_owned";
  right.kind = sc::ObjectKind::Table;
  right.complete = true;
  right.columns = {
      {"id", sc::ValueType::Integer, intTy, true, false},
      {"payload", sc::ValueType::Integer, bigTy, false, false},
      {"private_text", sc::ValueType::String, strTy, false, false},
  };

  sc::MemoryCatalog cat;
  cat.tables = {left, right};
  return cat;
}

opt::OptimizationResult compileAndOptimize(const sc::MemoryCatalog &cat, const std::string &sql) {
  const sc::NameResolutionContext names{"app", "public", sc::Dialect::PostgreSQL};
  const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &cat, names);
  check(compiled && compiled->ok(),
        "compile failed for [" + sql + "]: " +
            (compiled && !compiled->diagnostics.empty() ? compiled->diagnostics.front().message : "unknown"));
  auto res = opt::optimize(compiled->model);
  check(res.ok(),
        "optimize failed for [" + sql + "]: " +
            (res.diagnostics.empty() ? "unknown" : res.diagnostics.front().message));
  return res;
}

sc::GeneratedSql renderMultiBlock(const opt::LogicalPlan &plan, opt::RelId root,
                                  sc::DialectProfile target,
                                  sc::GenerationOptions opts = {}) {
  return opt::generatePlanSql(plan, root, target, opts, opt::PlanSqlStyle::MultiBlockOnly);
}

// Helper to build a minimal empty/multi-row typed VALUES LogicalPlan.
opt::LogicalPlan makeSyntheticValuesPlan(std::size_t rowCount,
                                         const std::vector<sc::SqlType> &colTypes,
                                         const std::vector<std::string> &colNames,
                                         const std::vector<opt::RexNode> &cells) {
  opt::LogicalPlan plan;
  plan.program.sourceDialect = sc::Dialect::PostgreSQL;
  plan.program.sourceExtension = sc::SqlExtension::None;

  sc::ModelStatement q;
  q.id = 1;
  q.kind = sc::StatementKind::Select;
  q.catalogChecked = false;
  plan.program.queries.push_back(std::move(q));

  // Reserve slot 0.
  plan.nodes.emplace_back();

  opt::RelNode valNode;
  valNode.kind = opt::RelKind::Values;
  valNode.query = 1;
  valNode.valueCount = rowCount;
  for (std::size_t i = 0; i < colTypes.size(); ++i) {
    valNode.valueTypes.push_back(plan.program.types.intern(colTypes[i]));
    valNode.outputs.push_back(opt::ColumnRef{1, 0, colNames[i]});
  }
  for (const auto &cell : cells) {
    valNode.rexKeys.push_back(plan.rex.add(cell));
  }
  plan.nodes.push_back(std::move(valNode));
  plan.root = 1;
  return plan;
}

void testColumnDemandPruning() {
  const auto cat = makeCatalog();
  const std::vector<sc::DialectProfile> targets = {
      pgProfile(), mysqlProfile(), oracleProfile(), sqlServerProfile()};

  // 1. Subquery projecting private_text where outer only reads id.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT d.id FROM (SELECT id, score, private_text FROM public.emit_left_owned) AS d ORDER BY d.id;");
    for (const auto &target : targets) {
      const auto emitted = renderMultiBlock(res.logical, res.logical.root, target);
      check(emitted.ok(), "subquery demand prune failed: " +
                              (emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message));
      check(!contains(emitted.sql, "private_text"),
            "subquery demand prune leaked private_text: " + emitted.sql);
    }
  }

  // 2. Wildcard inner subquery pruned to demanded column.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT d.id FROM (SELECT * FROM public.emit_left_owned) AS d ORDER BY d.id;");
    for (const auto &target : targets) {
      const auto emitted = renderMultiBlock(res.logical, res.logical.root, target);
      check(emitted.ok(), "wildcard subquery demand prune failed: " +
                              (emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message));
      check(!contains(emitted.sql, "private_text"),
            "wildcard subquery leaked private_text: " + emitted.sql);
      check(!contains(emitted.sql, "SELECT *"),
            "wildcard subquery was not pruned: " + emitted.sql);
    }
  }

  // 3. COUNT(*) over derived subquery must not leak private_text.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT COUNT(*) AS n FROM (SELECT id, private_text FROM public.emit_left_owned) AS d;");
    for (const auto &target : targets) {
      const auto emitted = renderMultiBlock(res.logical, res.logical.root, target);
      check(emitted.ok(), "COUNT(*) demand prune failed: " +
                              (emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message));
      check(!contains(emitted.sql, "private_text"),
            "COUNT(*) subquery leaked private_text: " + emitted.sql);
    }
  }

  // 4. UNION ALL derived block prunes unused column from both branches.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT u.id FROM ("
        "SELECT id, private_text FROM public.emit_left_owned "
        "UNION ALL "
        "SELECT id, private_text FROM public.emit_right_owned"
        ") AS u ORDER BY u.id;");
    const auto emitted = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(emitted.ok(), "UNION ALL demand prune failed: " +
                            (emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message));
    check(!contains(emitted.sql, "private_text"),
          "UNION ALL subquery leaked private_text: " + emitted.sql);
  }

  // 5. DISTINCT inner block preserves all output columns (multiplicity safety).
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT d.id FROM (SELECT DISTINCT id, score FROM public.emit_left_owned) AS d ORDER BY d.id;");
    const auto emitted = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(emitted.ok(), "DISTINCT demand check failed: " +
                            (emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message));
    check(contains(emitted.sql, "DISTINCT"), "DISTINCT keyword missing: " + emitted.sql);
    check(contains(emitted.sql, "score"), "DISTINCT column dropped unsafely: " + emitted.sql);
  }

  // 6. ORDER BY inside derived block retains sort key even if outer omits it.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT d.id FROM (SELECT id, score, private_text FROM public.emit_left_owned ORDER BY score DESC LIMIT 2) AS d;");
    const auto emitted = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(emitted.ok(), "ORDER BY demand check failed: " +
                            (emitted.diagnostics.empty() ? "" : emitted.diagnostics.front().message));
    check(contains(emitted.sql, "score"), "ORDER BY key pruned unsafely: " + emitted.sql);
    check(!contains(emitted.sql, "private_text"), "ORDER BY derived block leaked private_text: " + emitted.sql);
  }

  // 7. Derived block without Project (bare Limit over Scan) prunes unreferenced columns.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT d.id FROM (SELECT id, score, private_text FROM public.emit_left_owned) AS d ORDER BY d.id;");
    auto plan = res.logical;
    // Strip Project inside any Subquery so a bare Scan/Limit derived block is exercised directly.
    for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
      if (plan.nodes[i].kind == opt::RelKind::Subquery && !plan.nodes[i].inputs.empty()) {
        const opt::RelId inner = plan.nodes[i].inputs[0];
        if (plan.nodes[inner].kind == opt::RelKind::Project && !plan.nodes[inner].inputs.empty()) {
          plan.nodes[i].inputs[0] = plan.nodes[inner].inputs[0];
          plan.nodes[i].outputs = plan.nodes[plan.nodes[inner].inputs[0]].outputs;
        }
      }
    }
    const auto emitted = renderMultiBlock(plan, plan.root, pgProfile());
    // Must never leak private_text even when no inner Project exists.
    if (emitted.ok()) {
      check(!contains(emitted.sql, "private_text"),
            "bare derived block leaked private_text: " + emitted.sql);
    }
  }
}

void testTypedValuesEmitter() {
  sc::SqlType intTy;
  intTy.family = sc::TypeFamily::Integer;
  intTy.bits = 32;
  intTy.unsignedInteger = false;

  sc::SqlType numTy;
  numTy.family = sc::TypeFamily::Decimal;
  numTy.precision = 10;
  numTy.scale = 2;

  sc::SqlType boolTy;
  boolTy.family = sc::TypeFamily::Boolean;

  // 1. Empty typed VALUES (valueCount == 0).
  {
    const auto plan = makeSyntheticValuesPlan(0, {intTy, numTy, boolTy}, {"id", "amt", "flag"}, {});

    const auto pg = renderMultiBlock(plan, plan.root, pgProfile());
    check(pg.ok(), "PG empty typed VALUES failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "CAST(NULL AS integer)"), "PG empty VALUES missing integer cast: " + pg.sql);
    check(contains(pg.sql, "CAST(NULL AS numeric(10,2))"), "PG empty VALUES missing numeric cast: " + pg.sql);
    check(contains(pg.sql, "CAST(NULL AS boolean)"), "PG empty VALUES missing boolean cast: " + pg.sql);
    check(contains(pg.sql, "WHERE FALSE"), "PG empty VALUES missing WHERE FALSE: " + pg.sql);
    check(!contains(pg.sql, "FROM DUAL"), "PG empty VALUES should not use DUAL: " + pg.sql);

    const auto my = renderMultiBlock(plan, plan.root, mysqlProfile());
    check(my.ok(), "MySQL empty typed VALUES failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(contains(my.sql, "CAST(NULL AS SIGNED)"), "MySQL empty VALUES missing SIGNED cast: " + my.sql);
    check(contains(my.sql, "WHERE FALSE"), "MySQL empty VALUES missing WHERE FALSE: " + my.sql);

    const auto ora = renderMultiBlock(plan, plan.root, oracleProfile());
    check(ora.ok(), "Oracle empty typed VALUES failed: " + (ora.diagnostics.empty() ? "" : ora.diagnostics.front().message));
    check(contains(ora.sql, "CAST(NULL AS NUMBER(10))"), "Oracle empty VALUES missing NUMBER(10) cast: " + ora.sql);
    check(contains(ora.sql, "FROM DUAL"), "Oracle empty VALUES missing FROM DUAL: " + ora.sql);
    check(contains(ora.sql, "WHERE 1 = 0"), "Oracle empty VALUES missing WHERE 1 = 0: " + ora.sql);

    const auto ms = renderMultiBlock(plan, plan.root, sqlServerProfile());
    check(ms.ok(), "SQL Server empty typed VALUES failed: " + (ms.diagnostics.empty() ? "" : ms.diagnostics.front().message));
    check(contains(ms.sql, "CAST(NULL AS INT)"), "SQL Server empty VALUES missing INT cast: " + ms.sql);
    check(contains(ms.sql, "CAST(NULL AS BIT)"), "SQL Server empty VALUES missing BIT cast: " + ms.sql);
    check(contains(ms.sql, "WHERE 1 = 0"), "SQL Server empty VALUES missing WHERE 1 = 0: " + ms.sql);
  }

  // 2. Multi-row typed VALUES (valueCount == 2).
  {
    opt::RexNode r0c0; r0c0.kind = opt::RexKind::Int64; r0c0.intValue = 1; r0c0.text = "1";
    opt::RexNode r0c1; r0c1.kind = opt::RexKind::Double; r0c1.doubleValue = 2.5; r0c1.text = "2.5";
    opt::RexNode r1c0; r1c0.kind = opt::RexKind::Null;
    opt::RexNode r1c1; r1c1.kind = opt::RexKind::Double; r1c1.doubleValue = 9.0; r1c1.text = "9.0";

    const auto plan = makeSyntheticValuesPlan(2, {intTy, numTy}, {"id", "amt"}, {r0c0, r0c1, r1c0, r1c1});

    const auto pg = renderMultiBlock(plan, plan.root, pgProfile());
    check(pg.ok(), "PG multi-row typed VALUES failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "FROM (VALUES "), "PG multi-row VALUES should use native VALUES: " + pg.sql);
    check(contains(pg.sql, "CAST(1 AS integer)"), "PG multi-row VALUES missing int cast: " + pg.sql);
    check(contains(pg.sql, "CAST(NULL AS integer)"), "PG multi-row VALUES missing NULL int cast: " + pg.sql);

    const auto ms = renderMultiBlock(plan, plan.root, sqlServerProfile());
    check(ms.ok(), "SQL Server multi-row typed VALUES failed: " + (ms.diagnostics.empty() ? "" : ms.diagnostics.front().message));
    check(contains(ms.sql, "FROM (VALUES "), "SQL Server multi-row VALUES should use native VALUES: " + ms.sql);
    check(contains(ms.sql, "CAST(1 AS INT)"), "SQL Server multi-row VALUES missing INT cast: " + ms.sql);
    check(contains(ms.sql, "["), "SQL Server multi-row VALUES missing bracket quoting: " + ms.sql);

    const auto my = renderMultiBlock(plan, plan.root, mysqlProfile());
    check(my.ok(), "MySQL multi-row typed VALUES failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(!contains(my.sql, "FROM (VALUES "), "MySQL must emulate VALUES via UNION ALL: " + my.sql);
    check(contains(my.sql, "UNION ALL"), "MySQL multi-row VALUES missing UNION ALL: " + my.sql);
    check(!contains(my.sql, "FROM DUAL"), "MySQL must not emit FROM DUAL: " + my.sql);

    const auto ora = renderMultiBlock(plan, plan.root, oracleProfile());
    check(ora.ok(), "Oracle multi-row typed VALUES failed: " + (ora.diagnostics.empty() ? "" : ora.diagnostics.front().message));
    check(!contains(ora.sql, "FROM (VALUES "), "Oracle must emulate VALUES via UNION ALL: " + ora.sql);
    check(contains(ora.sql, "UNION ALL"), "Oracle multi-row VALUES missing UNION ALL: " + ora.sql);
    check(contains(ora.sql, "FROM DUAL"), "Oracle multi-row VALUES missing FROM DUAL: " + ora.sql);
    check(!contains(ora.sql, ") AS "), "Oracle must omit AS on derived table alias: " + ora.sql);
  }

  // 3. Opaque PG type in empty VALUES must be declined.
  {
    sc::SqlType opaque;
    opaque.family = sc::TypeFamily::Unknown;
    opaque.opaqueName = {"custom_enum"};
    const auto plan = makeSyntheticValuesPlan(0, {opaque}, {"x"}, {});
    const auto pg = renderMultiBlock(plan, plan.root, pgProfile());
    check(!pg.ok(), "opaque PG typed VALUES must be rejected");
  }
}

void testMaterializedAndSharedCtes() {
  const auto cat = makeCatalog();

  // 1. Explicit MATERIALIZED and NOT MATERIALIZED CTEs.
  {
    const auto res = compileAndOptimize(
        cat,
        "WITH source_cte AS MATERIALIZED (SELECT id, score, ref, private_text FROM public.emit_left_owned), "
        "links AS NOT MATERIALIZED (SELECT id, ref FROM source_cte WHERE ref IS NOT NULL) "
        "SELECT s.id, s.score, t.ref FROM source_cte s JOIN links t ON s.id = t.id ORDER BY s.id;");

    const auto pg = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(pg.ok(), "PG materialized CTE failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "AS MATERIALIZED ("), "PG missing AS MATERIALIZED: " + pg.sql);
    check(contains(pg.sql, "AS NOT MATERIALIZED ("), "PG missing AS NOT MATERIALIZED: " + pg.sql);
    check(!contains(pg.sql, "private_text"), "materialized CTE leaked private_text: " + pg.sql);

    const auto my = renderMultiBlock(res.logical, res.logical.root, mysqlProfile());
    check(my.ok(), "MySQL CTE failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(!contains(my.sql, "MATERIALIZED"), "MySQL must not emit MATERIALIZED hint: " + my.sql);

    const auto ora = renderMultiBlock(res.logical, res.logical.root, oracleProfile());
    check(ora.ok(), "Oracle CTE failed: " + (ora.diagnostics.empty() ? "" : ora.diagnostics.front().message));
    check(!contains(ora.sql, "MATERIALIZED"), "Oracle must not emit MATERIALIZED hint: " + ora.sql);

    const auto ms = renderMultiBlock(res.logical, res.logical.root, sqlServerProfile());
    check(ms.ok(), "SQL Server CTE failed: " + (ms.diagnostics.empty() ? "" : ms.diagnostics.front().message));
    check(!contains(ms.sql, "MATERIALIZED"), "SQL Server must not emit MATERIALIZED hint: " + ms.sql);
  }

  // 2. Shared Subquery with materialized || cteReferenceCount >= 2 hoisted once and referenced twice.
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT a.id, b.score FROM "
        "(SELECT id, score, private_text FROM public.emit_left_owned) AS a "
        "JOIN "
        "(SELECT id, score, private_text FROM public.emit_left_owned) AS b "
        "ON a.id = b.id;");
    auto plan = res.logical;
    std::vector<opt::RelId> subs;
    for (std::size_t i = 1; i < plan.nodes.size(); ++i) {
      if (plan.nodes[i].kind == opt::RelKind::Subquery && !plan.nodes[i].inputs.empty())
        subs.push_back(static_cast<opt::RelId>(i));
    }
    check(subs.size() >= 2, "expected 2 Subquery nodes in shared-CTE fixture");
    const opt::RelId sharedBody = plan.nodes[subs[0]].inputs[0];
    plan.nodes[subs[0]].materialized = true;
    plan.nodes[subs[0]].cteReferenceCount = 2;
    plan.nodes[subs[1]].inputs[0] = sharedBody;
    plan.nodes[subs[1]].materialized = true;
    plan.nodes[subs[1]].cteReferenceCount = 2;
    plan.nodes[subs[1]].outputs = plan.nodes[subs[0]].outputs;

    const auto pg = renderMultiBlock(plan, plan.root, pgProfile());
    check(pg.ok(), "shared hoisted CTE failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "WITH "), "shared CTE should emit WITH clause: " + pg.sql);
    check(contains(pg.sql, "AS MATERIALIZED ("), "shared CTE should emit AS MATERIALIZED on PG: " + pg.sql);
    check(contains(pg.sql, "quesail_cte_"), "shared anonymous CTE should be auto-named: " + pg.sql);
    check(!contains(pg.sql, "private_text"), "shared CTE leaked private_text: " + pg.sql);

    const auto my = renderMultiBlock(plan, plan.root, mysqlProfile());
    check(my.ok(), "MySQL shared CTE failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(contains(my.sql, "WITH "), "MySQL shared CTE missing WITH: " + my.sql);
    check(!contains(my.sql, "MATERIALIZED"), "MySQL shared CTE must omit MATERIALIZED: " + my.sql);
  }

  // 3. Budget and cancellation callbacks during CTE emission.
  {
    const auto res = compileAndOptimize(
        cat,
        "WITH source_cte AS MATERIALIZED (SELECT id, score FROM public.emit_left_owned) "
        "SELECT id FROM source_cte;");
    sc::GenerationOptions stopOpts;
    stopOpts.shouldStop = [] { return true; };
    const auto stopped = renderMultiBlock(res.logical, res.logical.root, pgProfile(), stopOpts);
    check(!stopped.ok() && !stopped.diagnostics.empty() &&
              stopped.diagnostics.front().code == sc::DiagnosticCode::Stopped,
          "shouldStop must return DiagnosticCode::Stopped");

    sc::GenerationOptions tinyOpts;
    tinyOpts.maxBytes = 24;
    const auto limited = renderMultiBlock(res.logical, res.logical.root, pgProfile(), tinyOpts);
    check(!limited.ok() && !limited.diagnostics.empty() &&
              limited.diagnostics.front().code == sc::DiagnosticCode::ResourceLimit,
          "maxBytes must return DiagnosticCode::ResourceLimit");
  }
}

void testAlternateSetAlgorithms() {
  const auto cat = makeCatalog();

  auto withSetAlgo = [&](const std::string &sql, opt::SetAlgorithm algo) {
    auto res = compileAndOptimize(cat, sql);
    bool found = false;
    for (std::size_t i = 1; i < res.logical.nodes.size(); ++i) {
      if (res.logical.nodes[i].kind == opt::RelKind::SetOperation) {
        res.logical.nodes[i].setAlgorithm = algo;
        found = true;
      }
    }
    check(found, "no SetOperation found in query: " + sql);
    return res;
  };

  // 1. NullSafeMembership on INTERSECT across all 4 dialects.
  {
    const auto res = withSetAlgo(
        "SELECT id, score FROM public.emit_left_owned INTERSECT SELECT id, payload FROM public.emit_right_owned;",
        opt::SetAlgorithm::NullSafeMembership);

    const auto pg = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(pg.ok(), "PG NullSafeMembership INTERSECT failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "EXISTS (SELECT 1 FROM "), "PG NullSafeMembership missing EXISTS: " + pg.sql);
    check(contains(pg.sql, "IS NOT DISTINCT FROM"), "PG NullSafeMembership missing IS NOT DISTINCT FROM: " + pg.sql);

    const auto my = renderMultiBlock(res.logical, res.logical.root, mysqlProfile());
    check(my.ok(), "MySQL NullSafeMembership INTERSECT failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(contains(my.sql, "<=>"), "MySQL NullSafeMembership missing <=>: " + my.sql);

    const auto ora = renderMultiBlock(res.logical, res.logical.root, oracleProfile());
    check(ora.ok(), "Oracle NullSafeMembership INTERSECT failed: " + (ora.diagnostics.empty() ? "" : ora.diagnostics.front().message));
    check(contains(ora.sql, "IS NULL AND "), "Oracle NullSafeMembership missing IS NULL fallback: " + ora.sql);
    check(!contains(ora.sql, ") AS "), "Oracle must omit AS on derived tables: " + ora.sql);

    const auto ms = renderMultiBlock(res.logical, res.logical.root, sqlServerProfile());
    check(ms.ok(), "SQL Server NullSafeMembership INTERSECT failed: " + (ms.diagnostics.empty() ? "" : ms.diagnostics.front().message));
    check(contains(ms.sql, "IS NULL AND "), "SQL Server NullSafeMembership missing IS NULL fallback: " + ms.sql);
    check(contains(ms.sql, "["), "SQL Server NullSafeMembership missing bracket quotes: " + ms.sql);
  }

  // 2. NullSafeMembership on EXCEPT uses NOT EXISTS.
  {
    const auto res = withSetAlgo(
        "SELECT id, score FROM public.emit_left_owned EXCEPT SELECT id, payload FROM public.emit_right_owned;",
        opt::SetAlgorithm::NullSafeMembership);
    const auto pg = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(pg.ok(), "PG NullSafeMembership EXCEPT failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "NOT EXISTS (SELECT 1 FROM "), "PG EXCEPT missing NOT EXISTS: " + pg.sql);
  }

  // 3. CorrelatedExists on INTERSECT succeeds; on EXCEPT fails.
  {
    const auto okRes = withSetAlgo(
        "SELECT id FROM public.emit_left_owned INTERSECT SELECT id FROM public.emit_right_owned;",
        opt::SetAlgorithm::CorrelatedExists);
    const auto pg = renderMultiBlock(okRes.logical, okRes.logical.root, pgProfile());
    check(pg.ok(), "PG CorrelatedExists INTERSECT failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "EXISTS (SELECT 1 FROM "), "PG CorrelatedExists missing EXISTS: " + pg.sql);

    const auto badRes = withSetAlgo(
        "SELECT id FROM public.emit_left_owned EXCEPT SELECT id FROM public.emit_right_owned;",
        opt::SetAlgorithm::CorrelatedExists);
    const auto rejected = renderMultiBlock(badRes.logical, badRes.logical.root, pgProfile());
    check(!rejected.ok(), "CorrelatedExists must reject EXCEPT");
  }

  // 4. BranchAggregate on INTERSECT and EXCEPT across all 4 dialects.
  {
    const auto inter = withSetAlgo(
        "SELECT id, score FROM public.emit_left_owned INTERSECT SELECT id, payload FROM public.emit_right_owned;",
        opt::SetAlgorithm::BranchAggregate);

    const auto pg = renderMultiBlock(inter.logical, inter.logical.root, pgProfile());
    check(pg.ok(), "PG BranchAggregate INTERSECT failed: " + (pg.diagnostics.empty() ? "" : pg.diagnostics.front().message));
    check(contains(pg.sql, "quesail_branch"), "PG BranchAggregate missing branch tag: " + pg.sql);
    check(contains(pg.sql, "COUNT(*) FILTER (WHERE "), "PG BranchAggregate missing FILTER clause: " + pg.sql);
    check(contains(pg.sql, "> 0"), "PG BranchAggregate INTERSECT missing > 0: " + pg.sql);

    const auto my = renderMultiBlock(inter.logical, inter.logical.root, mysqlProfile());
    check(my.ok(), "MySQL BranchAggregate INTERSECT failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(contains(my.sql, "SUM(CASE WHEN "), "MySQL BranchAggregate missing CASE fallback: " + my.sql);

    const auto ora = renderMultiBlock(inter.logical, inter.logical.root, oracleProfile());
    check(ora.ok(), "Oracle BranchAggregate INTERSECT failed: " + (ora.diagnostics.empty() ? "" : ora.diagnostics.front().message));
    check(contains(ora.sql, "SUM(CASE WHEN "), "Oracle BranchAggregate missing CASE fallback: " + ora.sql);

    const auto ms = renderMultiBlock(inter.logical, inter.logical.root, sqlServerProfile());
    check(ms.ok(), "SQL Server BranchAggregate INTERSECT failed: " + (ms.diagnostics.empty() ? "" : ms.diagnostics.front().message));
    check(contains(ms.sql, "SUM(CASE WHEN "), "SQL Server BranchAggregate missing CASE fallback: " + ms.sql);

    const auto exc = withSetAlgo(
        "SELECT id FROM public.emit_left_owned EXCEPT SELECT id FROM public.emit_right_owned;",
        opt::SetAlgorithm::BranchAggregate);
    const auto pgExc = renderMultiBlock(exc.logical, exc.logical.root, pgProfile());
    check(pgExc.ok(), "PG BranchAggregate EXCEPT failed: " + (pgExc.diagnostics.empty() ? "" : pgExc.diagnostics.front().message));
    check(contains(pgExc.sql, "= 0"), "PG BranchAggregate EXCEPT missing = 0: " + pgExc.sql);
  }
}

void testPreservedSafetyGuards() {
  const auto cat = makeCatalog();

  // 1. Unsupported aggregate (STDDEV) remains rejected.
  {
    const auto res = compileAndOptimize(cat, "SELECT STDDEV(score) AS n FROM public.emit_left_owned;");
    const auto pg = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(!pg.ok() && pg.sql.empty(), "STDDEV must remain rejected by MultiBlockOnly");
  }

  // 2. PG -> MySQL flat single-block join stays single-block (no unnecessary derived table).
  {
    const auto res = compileAndOptimize(
        cat,
        "SELECT l.id, r.payload FROM public.emit_left_owned l "
        "INNER JOIN public.emit_right_owned r ON l.ref = r.id WHERE l.score > 5;");
    const auto my = renderMultiBlock(res.logical, res.logical.root, mysqlProfile());
    check(my.ok(), "PG -> MySQL flat join failed: " + (my.diagnostics.empty() ? "" : my.diagnostics.front().message));
    check(contains(my.sql, "INNER JOIN"), "flat join missing INNER JOIN: " + my.sql);
    check(!contains(my.sql, "(SELECT"), "flat join should stay single-block: " + my.sql);
  }

  // 3. PG -> PG explicit CAST projection stays guarded for PlanRenderer.
  {
    const auto res = compileAndOptimize(
        cat, "SELECT CAST(score AS bigint) AS s FROM public.emit_left_owned;");
    const auto pg = renderMultiBlock(res.logical, res.logical.root, pgProfile());
    check(!pg.ok(), "PG -> PG catalog-checked CAST must still decline to PlanRenderer");
  }
}

} // namespace

int main() {
  try {
    testColumnDemandPruning();
    testTypedValuesEmitter();
    testMaterializedAndSharedCtes();
    testAlternateSetAlgorithms();
    testPreservedSafetyGuards();
    std::cout << "ir_rel_to_sql_convergence_test: PASS\n";
    return 0;
  } catch (const std::exception &ex) {
    std::cerr << "ir_rel_to_sql_convergence_test: FAIL: " << ex.what() << "\n";
    return 1;
  }
}
