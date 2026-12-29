// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/catalog.hpp"
#include "quesail/sql/optimizer/dialect_progressive_ir.hpp"
#include "quesail/sql/optimizer/equivalence_verifier.hpp"
#include "quesail/sql/optimizer/ir_conversion.hpp"
#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>

namespace {

using namespace quesail::sql::compiler;
using namespace quesail::sql::optimizer;

int failures = 0;

void expectTrue(bool cond, const char *label, const std::string &detail = {}) {
  if (!cond) {
    std::cerr << "FAIL [" << label << "]";
    if (!detail.empty()) std::cerr << ": " << detail;
    std::cerr << "\n";
    ++failures;
  }
}

void expectEq(std::string_view actual, std::string_view expected, const char *label) {
  if (actual != expected) {
    std::cerr << "FAIL [" << label << "]:\n  got: \"" << actual
              << "\"\n  exp: \"" << expected << "\"\n";
    ++failures;
  }
}

bool hasTransform(const ProgressiveConversionResult &r, SugarTransformKind k) {
  return std::find(r.appliedTransforms.begin(), r.appliedTransforms.end(), k) !=
         r.appliedTransforms.end();
}

bool contains(std::string_view haystack, std::string_view needle) {
  return haystack.find(needle) != std::string_view::npos;
}

DialectProfile prof(Dialect d, SqlExtension ext = SqlExtension::None) {
  return DialectProfile{d, ext};
}

MemoryCatalog makeTestCatalog() {
  MemoryCatalog cat;
  TableDefinition emp;
  emp.database = "testdb";
  emp.schema = "public";
  emp.name = "emp";
  auto makeCol = [](const char *n, ValueType vt, TypeFamily tf) {
    ColumnDefinition c;
    c.name = n;
    c.type = vt;
    auto st = std::make_shared<SqlType>();
    st->family = tf;
    st->nullability = Nullability::Nullable;
    if (tf == TypeFamily::Integer) {
      st->unsignedInteger = false;
      st->bits = 32;
    }
    c.sqlType = st;
    return c;
  };
  emp.columns = {
      makeCol("id", ValueType::Integer, TypeFamily::Integer),
      makeCol("dept", ValueType::String, TypeFamily::VarCharacter),
      makeCol("sal", ValueType::Integer, TypeFamily::Integer),
      makeCol("q1", ValueType::Integer, TypeFamily::Integer),
      makeCol("q2", ValueType::Integer, TypeFamily::Integer),
  };
  cat.tables.push_back(std::move(emp));
  return cat;
}

void testCapabilities() {
  const auto sf = targetSugarCapabilities(prof(Dialect::Snowflake));
  const auto duck = targetSugarCapabilities(prof(Dialect::PostgreSQL, SqlExtension::DuckDb));
  const auto bq = targetSugarCapabilities(prof(Dialect::GoogleSql, SqlExtension::BigQuery));
  const auto ch = targetSugarCapabilities(prof(Dialect::MySQL, SqlExtension::ClickHouse));
  const auto ora = targetSugarCapabilities(prof(Dialect::Oracle));
  const auto pg = targetSugarCapabilities(prof(Dialect::PostgreSQL));
  const auto my = targetSugarCapabilities(prof(Dialect::MySQL));
  const auto mssql = targetSugarCapabilities(prof(Dialect::SQLServer));
  const auto dm = targetSugarCapabilities(prof(Dialect::Oracle, SqlExtension::Dameng));

  expectTrue(sf.supportsQualify && duck.supportsQualify && bq.supportsQualify && ch.supportsQualify,
             "qualify-capable targets");
  expectTrue(!pg.supportsQualify && !my.supportsQualify && !ora.supportsQualify &&
             !mssql.supportsQualify && !dm.supportsQualify, "qualify-lacking targets");

  expectTrue(ora.supportsConnectBy && dm.supportsConnectBy, "connect-by-capable");
  expectTrue(!pg.supportsConnectBy && !my.supportsConnectBy && !mssql.supportsConnectBy,
             "connect-by-lacking");
  expectTrue(pg.supportsRecursiveCte && my.supportsRecursiveCte && duck.supportsRecursiveCte &&
             sf.supportsRecursiveCte && bq.supportsRecursiveCte && mssql.supportsRecursiveCte,
             "recursive-cte-capable");
  expectTrue(!ch.supportsRecursiveCte, "clickhouse no recursive cte");

  expectTrue(ora.supportsPivotUnpivot && dm.supportsPivotUnpivot && mssql.supportsPivotUnpivot &&
             sf.supportsPivotUnpivot && duck.supportsPivotUnpivot && bq.supportsPivotUnpivot,
             "pivot-capable");
  expectTrue(!pg.supportsPivotUnpivot && !my.supportsPivotUnpivot && !ch.supportsPivotUnpivot,
             "pivot-lacking");

  expectTrue(pg.supportsLateral && duck.supportsLateral && my.supportsLateral &&
             ora.supportsLateral && sf.supportsLateral, "lateral-capable");
  expectTrue(!mssql.supportsLateral && !ch.supportsLateral, "lateral-lacking");
  expectTrue(mssql.supportsApply && ora.supportsApply && dm.supportsApply, "apply-capable");
  expectTrue(!pg.supportsApply && !my.supportsApply && !duck.supportsApply, "apply-lacking");

  expectTrue(pg.supportsDistinctOn && duck.supportsDistinctOn, "distinct-on-capable");
  expectTrue(!my.supportsDistinctOn && !ora.supportsDistinctOn && !mssql.supportsDistinctOn &&
             !sf.supportsDistinctOn && !ch.supportsDistinctOn, "distinct-on-lacking");

  expectTrue(ch.supportsArrayJoin && !ch.supportsUnnest, "clickhouse array join");
  expectTrue(!pg.supportsArrayJoin && pg.supportsUnnest && duck.supportsUnnest &&
             bq.supportsUnnest && sf.supportsUnnest, "unnest-capable");
  expectTrue(!my.supportsUnnest && !ora.supportsUnnest && !mssql.supportsUnnest, "unnest-lacking");
}

void testQualifyRoundTrip() {
  const auto sf = prof(Dialect::Snowflake);
  const auto pg = prof(Dialect::PostgreSQL);
  const auto ora = prof(Dialect::Oracle);

  // Lower inline window expression in QUALIFY (Snowflake -> PG)
  const auto lowered = applyProgressiveLoweringAndLifting(
      sf, pg, "SELECT id, dept, sal FROM emp QUALIFY ROW_NUMBER() OVER (PARTITION BY dept ORDER BY sal DESC) = 1 ORDER BY id;");
  expectTrue(lowered.changed && hasTransform(lowered, SugarTransformKind::LowerQualifyToWindowFilter),
             "lower qualify inline", lowered.sql);
  expectTrue(lowered.validated, "lower qualify validated on pg", lowered.sql);
  expectTrue(contains(lowered.sql, "AS __rn") && contains(lowered.sql, "WHERE __rn = 1") &&
             contains(lowered.sql, "ORDER BY id;"), "lower qualify shape", lowered.sql);
  expectTrue(!contains(lowered.sql, "QUALIFY"), "lower qualify removed QUALIFY", lowered.sql);

  // Lower to Oracle uses no AS on derived table alias
  const auto loweredOra = applyProgressiveLoweringAndLifting(
      sf, ora, "SELECT id, dept, sal FROM emp QUALIFY ROW_NUMBER() OVER (PARTITION BY dept ORDER BY sal DESC) = 1");
  expectTrue(loweredOra.changed && contains(loweredOra.sql, ") __q WHERE __rn = 1"),
             "lower qualify oracle alias", loweredOra.sql);

  // Lower alias reference in QUALIFY
  const auto loweredAlias = applyProgressiveLoweringAndLifting(
      sf, pg, "SELECT id, ROW_NUMBER() OVER (ORDER BY sal DESC) AS rn FROM emp QUALIFY rn = 1");
  expectTrue(loweredAlias.changed && loweredAlias.validated && contains(loweredAlias.sql, "WHERE rn = 1"),
             "lower qualify alias ref", loweredAlias.sql);

  // Lift synthetic window filter back to QUALIFY (PG -> Snowflake)
  const auto lifted = applyProgressiveLoweringAndLifting(pg, sf, lowered.sql);
  expectTrue(lifted.changed && hasTransform(lifted, SugarTransformKind::LiftWindowFilterToQualify),
             "lift qualify roundtrip", lifted.sql);
  expectTrue(lifted.validated, "lift qualify validated on snowflake", lifted.sql);
  expectTrue(contains(lifted.sql, "QUALIFY ROW_NUMBER() OVER (PARTITION BY dept ORDER BY sal DESC) = 1"),
             "lift qualify inline restored", lifted.sql);

  // Lift SELECT * window alias to QUALIFY (PG -> DuckDB)
  const auto liftedStar = applyProgressiveLoweringAndLifting(
      pg, prof(Dialect::PostgreSQL, SqlExtension::DuckDb),
      "SELECT * FROM (SELECT id, ROW_NUMBER() OVER (ORDER BY id) AS rn FROM emp) AS q WHERE q.rn = 1");
  expectTrue(liftedStar.changed && hasTransform(liftedStar, SugarTransformKind::LiftWindowFilterToQualify) &&
             contains(liftedStar.sql, "QUALIFY rn = 1"), "lift qualify star", liftedStar.sql);
}

void testConnectByLowering() {
  const auto ora = prof(Dialect::Oracle);
  const auto pg = prof(Dialect::PostgreSQL);
  const auto mssql = prof(Dialect::SQLServer);

  const auto r = applyProgressiveLoweringAndLifting(
      ora, pg,
      "SELECT id, parent_id, LEVEL FROM emp START WITH parent_id IS NULL CONNECT BY NOCYCLE PRIOR id = parent_id AND id > 0 ORDER SIBLINGS BY id");
  expectTrue(r.changed && hasTransform(r, SugarTransformKind::LowerConnectByToRecursiveCte),
             "lower connect by pg", r.sql);
  expectTrue(r.validated, "lower connect by validated pg", r.sql);
  expectTrue(contains(r.sql, "WITH RECURSIVE __hier AS") && contains(r.sql, "1 AS level") &&
             contains(r.sql, "__p.level + 1 AS level") && contains(r.sql, "__c.parent_id = __p.id") &&
             contains(r.sql, "__c.id > 0") && contains(r.sql, "ORDER BY id"),
             "lower connect by clauses", r.sql);
  expectTrue(r.notes.size() >= 2, "connect by notes for nocycle and order siblings");

  const auto rm = applyProgressiveLoweringAndLifting(
      ora, mssql,
      "SELECT id, parent_id FROM emp START WITH parent_id IS NULL CONNECT BY PRIOR id = parent_id");
  expectTrue(rm.changed && contains(rm.sql, "WITH __hier AS") && !contains(rm.sql, "RECURSIVE"),
             "lower connect by sqlserver omits RECURSIVE", rm.sql);
}

void testPivotUnpivotLowering() {
  const auto ora = prof(Dialect::Oracle);
  const auto pg = prof(Dialect::PostgreSQL);

  const auto pv = applyProgressiveLoweringAndLifting(
      ora, pg,
      "SELECT dept, q1_amt, q2_amt FROM sales PIVOT (SUM(amt) FOR quarter IN ('Q1' AS q1_amt, 'Q2' AS q2_amt)) p");
  expectTrue(pv.changed && hasTransform(pv, SugarTransformKind::LowerPivotToConditionalAgg),
             "lower pivot", pv.sql);
  expectTrue(pv.validated, "lower pivot validated pg", pv.sql);
  expectTrue(contains(pv.sql, "SUM(CASE WHEN quarter = 'Q1' THEN amt END) AS q1_amt") &&
             contains(pv.sql, "GROUP BY dept"), "lower pivot shape", pv.sql);

  const auto pvCount = applyProgressiveLoweringAndLifting(
      ora, pg,
      "SELECT dept, a_cnt FROM t PIVOT (COUNT(*) FOR kind IN ('A' AS a_cnt)) p");
  expectTrue(pvCount.changed && contains(pvCount.sql, "COUNT(CASE WHEN kind = 'A' THEN 1 END) AS a_cnt"),
             "lower pivot count star", pvCount.sql);

  const auto unp = applyProgressiveLoweringAndLifting(
      ora, pg,
      "SELECT id, quarter, amt FROM emp UNPIVOT (amt FOR quarter IN (q1 AS 'Q1', q2 AS 'Q2')) u");
  expectTrue(unp.changed && hasTransform(unp, SugarTransformKind::LowerUnpivotToUnionAll),
             "lower unpivot exclude nulls", unp.sql);
  expectTrue(unp.validated, "lower unpivot validated pg", unp.sql);
  expectTrue(contains(unp.sql, "UNION ALL") && contains(unp.sql, "WHERE q1 IS NOT NULL") &&
             contains(unp.sql, "'Q1' AS quarter, q1 AS amt"), "lower unpivot shape", unp.sql);

  const auto unpInc = applyProgressiveLoweringAndLifting(
      ora, pg,
      "SELECT id, quarter, amt FROM emp UNPIVOT INCLUDE NULLS (amt FOR quarter IN (q1, q2)) u");
  expectTrue(unpInc.changed && !contains(unpInc.sql, "IS NOT NULL"),
             "lower unpivot include nulls", unpInc.sql);
}

void testLateralApplyRoundTrip() {
  const auto pg = prof(Dialect::PostgreSQL);
  const auto mssql = prof(Dialect::SQLServer);
  const auto ora = prof(Dialect::Oracle);

  const auto toApply = applyProgressiveLoweringAndLifting(
      pg, mssql,
      "SELECT e.id, x.val FROM emp e CROSS JOIN LATERAL (SELECT sal AS val) AS x");
  expectTrue(toApply.changed && hasTransform(toApply, SugarTransformKind::LowerLateralToApply),
             "cross lateral -> cross apply", toApply.sql);
  expectTrue(contains(toApply.sql, "CROSS APPLY (SELECT sal AS val) AS x"),
             "cross apply text", toApply.sql);

  const auto toOuter = applyProgressiveLoweringAndLifting(
      pg, mssql,
      "SELECT e.id, x.val FROM emp e LEFT JOIN LATERAL (SELECT sal AS val) AS x ON TRUE");
  expectTrue(toOuter.changed && contains(toOuter.sql, "OUTER APPLY (SELECT sal AS val) AS x") &&
             !contains(toOuter.sql, "ON TRUE"), "left lateral -> outer apply", toOuter.sql);

  const auto toLat = applyProgressiveLoweringAndLifting(
      mssql, pg,
      "SELECT e.id, x.val FROM emp e OUTER APPLY (SELECT sal AS val) AS x");
  expectTrue(toLat.changed && hasTransform(toLat, SugarTransformKind::LowerApplyToLateral),
             "outer apply -> left lateral", toLat.sql);
  expectTrue(toLat.validated && contains(toLat.sql, "LEFT JOIN LATERAL (SELECT sal AS val) AS x ON TRUE"),
             "left lateral text validated", toLat.sql);

  const auto toLatSkip = applyProgressiveLoweringAndLifting(
      pg, mssql,
      "SELECT e.id, x.val FROM emp e LEFT JOIN LATERAL (SELECT sal AS val) AS x ON x.val > 0");
  expectTrue(!toLatSkip.changed && !toLatSkip.notes.empty(),
             "nontrivial ON skipped", toLatSkip.sql);
  (void)ora;
}

void testDistinctOnRoundTrip() {
  const auto pg = prof(Dialect::PostgreSQL);
  const auto my = prof(Dialect::MySQL);
  const auto ora = prof(Dialect::Oracle);

  const auto lowered = applyProgressiveLoweringAndLifting(
      pg, my,
      "SELECT DISTINCT ON (dept) dept, id, sal FROM emp ORDER BY dept, sal DESC LIMIT 10;");
  expectTrue(lowered.changed && hasTransform(lowered, SugarTransformKind::LowerDistinctOnToRowNumber),
             "lower distinct on", lowered.sql);
  expectTrue(lowered.validated, "lower distinct on validated mysql", lowered.sql);
  expectTrue(contains(lowered.sql, "ROW_NUMBER() OVER (PARTITION BY dept ORDER BY dept, sal DESC) AS __rn") &&
             contains(lowered.sql, "WHERE __rn = 1") && contains(lowered.sql, "LIMIT 10;"),
             "lower distinct on shape", lowered.sql);

  const auto loweredOra = applyProgressiveLoweringAndLifting(
      pg, ora, "SELECT DISTINCT ON (dept) dept, id FROM emp ORDER BY dept, id");
  expectTrue(loweredOra.changed && contains(loweredOra.sql, ") __q WHERE __rn = 1"),
             "lower distinct on oracle no AS", loweredOra.sql);

  const auto lifted = applyProgressiveLoweringAndLifting(my, pg, lowered.sql);
  expectTrue(lifted.changed && hasTransform(lifted, SugarTransformKind::LiftRowNumberToDistinctOn),
             "lift row_number -> distinct on", lifted.sql);
  expectTrue(lifted.validated, "lift distinct on validated pg", lifted.sql);
  expectTrue(contains(lifted.sql, "SELECT DISTINCT ON (dept) dept, id, sal FROM emp ORDER BY dept, sal DESC LIMIT 10;"),
             "lift distinct on exact", lifted.sql);

  const auto noLift = applyProgressiveLoweringAndLifting(
      my, pg,
      "SELECT dept, rn FROM (SELECT dept, ROW_NUMBER() OVER (PARTITION BY dept ORDER BY id) AS rn FROM emp) AS q WHERE rn = 1");
  expectTrue(!noLift.changed, "do not lift when rn is projected", noLift.sql);
}

void testArrayJoinUnnestRoundTrip() {
  const auto ch = prof(Dialect::MySQL, SqlExtension::ClickHouse);
  const auto pg = prof(Dialect::PostgreSQL);

  const auto lowered = applyProgressiveLoweringAndLifting(
      ch, pg, "SELECT id, tag FROM items ARRAY JOIN tags AS tag WHERE id > 0");
  expectTrue(lowered.changed && hasTransform(lowered, SugarTransformKind::LowerArrayJoinToUnnest),
             "lower array join", lowered.sql);
  expectTrue(lowered.validated, "lower array join validated pg", lowered.sql);
  expectTrue(contains(lowered.sql, "CROSS JOIN UNNEST(tags) AS __unnest_1(tag) WHERE id > 0"),
             "lower array join text", lowered.sql);

  const auto loweredLeft = applyProgressiveLoweringAndLifting(
      ch, pg, "SELECT id, t1, t2 FROM items LEFT ARRAY JOIN a AS t1, b AS t2");
  expectTrue(loweredLeft.changed && contains(loweredLeft.sql, "LEFT JOIN UNNEST(a) AS __unnest_1(t1) ON TRUE") &&
             contains(loweredLeft.sql, "LEFT JOIN UNNEST(b) AS __unnest_2(t2) ON TRUE"),
             "lower multi left array join", loweredLeft.sql);

  const auto lifted = applyProgressiveLoweringAndLifting(pg, ch, lowered.sql);
  expectTrue(lifted.changed && hasTransform(lifted, SugarTransformKind::LiftUnnestToArrayJoin),
             "lift unnest -> array join", lifted.sql);
  expectTrue(contains(lifted.sql, "ARRAY JOIN tags AS tag WHERE id > 0"),
             "lift unnest text", lifted.sql);

  const auto liftedLeft = applyProgressiveLoweringAndLifting(
      pg, ch, "SELECT id, tag FROM items LEFT JOIN UNNEST(tags) AS u(tag) ON TRUE");
  expectTrue(liftedLeft.changed && contains(liftedLeft.sql, "LEFT ARRAY JOIN tags AS tag"),
             "lift left unnest", liftedLeft.sql);
}

void testLiteralsAndCommentsUntouched() {
  const auto pg = prof(Dialect::PostgreSQL);
  const auto sf = prof(Dialect::Snowflake);
  const auto mssql = prof(Dialect::SQLServer);
  const auto ch = prof(Dialect::MySQL, SqlExtension::ClickHouse);

  const char *sql1 = "SELECT 'QUALIFY row_number() over () = 1' AS note /* CONNECT BY PRIOR id = pid */ FROM emp -- DISTINCT ON (dept)";
  const auto r1 = applyProgressiveLoweringAndLifting(sf, pg, sql1);
  expectTrue(!r1.changed, "literals and comments untouched (sf->pg)", r1.sql);
  expectEq(r1.sql, sql1, "sql1 exact preservation");

  const char *sql2 = "SELECT \"LATERAL\", 'CROSS JOIN LATERAL (SELECT 1)' FROM emp";
  const auto r2 = applyProgressiveLoweringAndLifting(pg, mssql, sql2);
  expectTrue(!r2.changed, "quoted ident and string literal untouched (pg->mssql)", r2.sql);
  expectEq(r2.sql, sql2, "sql2 exact preservation");

  const char *sql3 = "SELECT 'ARRAY JOIN tags AS t' FROM emp -- UNNEST(tags)";
  const auto r3 = applyProgressiveLoweringAndLifting(ch, pg, sql3);
  expectTrue(!r3.changed, "array join literal and unnest comment untouched", r3.sql);
  expectEq(r3.sql, sql3, "sql3 exact preservation");
}

void testEquivalenceAndIrIntegration() {
  const MemoryCatalog cat = makeTestCatalog();
  EquivalenceOptions eqOpts;
  eqOpts.names.database = "testdb";
  eqOpts.names.schema = "public";
  eqOpts.limits.binaryTextComparison = true;

  // Verify PIVOT lowering equivalence via differential interpreter.
  {
    const auto pv = applyProgressiveLoweringAndLifting(
        prof(Dialect::Oracle), prof(Dialect::PostgreSQL),
        "SELECT id, q1_sum, q2_sum FROM emp PIVOT (SUM(sal) FOR q1 IN (1 AS q1_sum, 2 AS q2_sum)) p");
    expectTrue(pv.changed && pv.validated, "pivot eq prep", pv.sql);
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL, pv.sql, Dialect::PostgreSQL,
        "SELECT id, SUM(CASE WHEN q1 = 1 THEN sal END) AS q1_sum, SUM(CASE WHEN q1 = 2 THEN sal END) AS q2_sum FROM emp GROUP BY id",
        &cat, eqOpts);
    expectTrue(v.equivalent(), "pivot lowered SQL self-equivalent", v.proofSummary);
  }

  // Verify UNPIVOT lowering equivalence against explicit UNION ALL reference.
  {
    const auto unp = applyProgressiveLoweringAndLifting(
        prof(Dialect::Oracle), prof(Dialect::PostgreSQL),
        "SELECT id, quarter, amt FROM emp UNPIVOT (amt FOR quarter IN (q1 AS 'Q1', q2 AS 'Q2')) u");
    expectTrue(unp.changed && unp.validated, "unpivot eq prep", unp.sql);
    const auto v = verifySqlEquivalence(
        Dialect::PostgreSQL, unp.sql, Dialect::PostgreSQL,
        "SELECT id, 'Q1' AS quarter, q1 AS amt FROM emp WHERE q1 IS NOT NULL UNION ALL SELECT id, 'Q2' AS quarter, q2 AS amt FROM emp WHERE q2 IS NOT NULL",
        &cat, eqOpts);
    expectTrue(v.equivalent(), "unpivot lowered SQL equivalent", v.proofSummary);
  }

  // End-to-end convertQueryViaIr integration: PG DISTINCT ON -> MySQL
  {
    IrQueryConversionOptions opts;
    opts.conversion.catalog = &cat;
    opts.conversion.names.database = "testdb";
    opts.conversion.names.schema = "public";
    const auto ir = convertQueryViaIr(
        prof(Dialect::PostgreSQL), prof(Dialect::MySQL),
        "SELECT DISTINCT ON (dept) dept, id, sal FROM emp ORDER BY dept, sal DESC",
        opts);
    expectTrue(!ir.conversion.sql.empty(), "ir DISTINCT ON -> MySQL non-empty", ir.fallbackReason);
    expectTrue(!contains(ir.conversion.sql, "DISTINCT ON"), "ir DISTINCT ON lowered away", ir.conversion.sql);
  }

  // End-to-end convertQueryViaIr integration: Snowflake QUALIFY -> PG
  {
    IrQueryConversionOptions opts;
    const auto ir = convertQueryViaIr(
        prof(Dialect::Snowflake), prof(Dialect::PostgreSQL),
        "SELECT id, dept, sal FROM emp QUALIFY ROW_NUMBER() OVER (PARTITION BY dept ORDER BY sal DESC) = 1",
        opts);
    expectTrue(!ir.conversion.sql.empty(), "ir QUALIFY -> PG non-empty", ir.fallbackReason);
    expectTrue(!contains(ir.conversion.sql, "QUALIFY"), "ir QUALIFY lowered away", ir.conversion.sql);
  }

  // Fallback safety on unparseable / non-SELECT SQL
  {
    IrQueryConversionOptions opts;
    const auto ir = convertQueryViaIr(
        prof(Dialect::Oracle), prof(Dialect::PostgreSQL),
        "CREATE TABLE t_bad (id INT)", opts);
    expectTrue(!ir.usedIrPipeline, "DDL safely falls back");
  }
}

} // namespace

int main() {
  testCapabilities();
  testQualifyRoundTrip();
  testConnectByLowering();
  testPivotUnpivotLowering();
  testLateralApplyRoundTrip();
  testDistinctOnRoundTrip();
  testArrayJoinUnnestRoundTrip();
  testLiteralsAndCommentsUntouched();
  testEquivalenceAndIrIntegration();
  if (failures > 0) {
    std::cerr << failures << " test(s) failed.\n";
    return EXIT_FAILURE;
  }
  std::cout << "dialect_progressive_ir_test: all checks passed.\n";
  return EXIT_SUCCESS;
}
