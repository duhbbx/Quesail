#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/schema_migration_pipeline.hpp"
#include <iostream>
#include <stdexcept>

#undef assert
#define assert(cond)                                                                               \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Assertion failed at line " + std::to_string(__LINE__) + ": " #cond); \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

void testDamengPortableTableConversion() {
  ConversionOptions opts;
  opts.language.extension = SqlExtension::Dameng;
  opts.mode = ConversionMode::Portable;

  const std::string dmDdl = R"SQL(
CREATE TABLE "testaaa"."AAA"
(
"ID" NUMBER(10,0) NOT NULL,
"NAME" VARCHAR2(30) NOT NULL,
"AGE" NUMBER(4,0),
NOT CLUSTER PRIMARY KEY("ID")) STORAGE(ON "MAIN", CLUSTERBTR) ;
)SQL";

  // Strict mode still rejects Dameng STORAGE + clustering unless Portable
  ConversionOptions strictOpts;
  strictOpts.language.extension = SqlExtension::Dameng;
  assert(!convertSql(Dialect::Oracle, Dialect::PostgreSQL, dmDdl, strictOpts).ok());

  const auto pgRes = convertSql(Dialect::Oracle, Dialect::PostgreSQL, dmDdl, opts);
  if (!pgRes.ok()) {
    for (const auto &d : pgRes.diagnostics) std::cerr << "PG DIAG: " << d.message << "\n";
  }
  assert(pgRes.ok());
  assert(pgRes.sql.find("VARCHAR(30)") != std::string::npos);
  assert(pgRes.sql.find("PRIMARY KEY") != std::string::npos);
  assert(pgRes.sql.find("CLUSTER") == std::string::npos);
  assert(pgRes.sql.find("STORAGE") == std::string::npos);
  assert(pgRes.fidelity.approximateCount > 0);
  assert(pgRes.fidelity.overall == FidelityLevel::Approximate);

  const auto mysqlRes = convertSql(Dialect::Oracle, Dialect::MySQL, dmDdl, opts);
  assert(mysqlRes.ok());
  assert(mysqlRes.sql.find("VARCHAR(30)") != std::string::npos);
  assert(mysqlRes.sql.find("STORAGE") == std::string::npos);
}

void testCrossDialectProceduralFidelity() {
  const std::string pgFunc = R"SQL(
CREATE OR REPLACE FUNCTION calc_discount(p_amount INT, p_rate INT)
RETURNS INT AS $$
DECLARE
  v_result INT := 0;
BEGIN
  IF p_amount > 100 THEN
    v_result := p_amount * p_rate;
  ELSE
    v_result := p_amount;
  END IF;
  RETURN v_result;
END;
$$ LANGUAGE plpgsql;
)SQL";

  ConversionOptions toMysql;
  toMysql.mode = ConversionMode::Portable;
  const auto mysqlFn = convertSql(Dialect::PostgreSQL, Dialect::MySQL, pgFunc, toMysql);
  if (!mysqlFn.ok()) {
    for (const auto &d : mysqlFn.diagnostics) std::cerr << "MYSQL_FN DIAG: " << d.message << "\n";
  }
  assert(mysqlFn.ok());
  assert(mysqlFn.fidelity.equivalentCount > 0 || mysqlFn.fidelity.approximateCount > 0);
  assert(mysqlFn.sql.find("CREATE FUNCTION") != std::string::npos ||
         mysqlFn.sql.find("CREATE DEFINER") != std::string::npos);

  const std::string oraProc = R"SQL(
CREATE OR REPLACE PROCEDURE adjust_score(p_id IN INT, p_delta IN INT)
IS
  v_next INT := 0;
BEGIN
  IF p_delta > 0 THEN
    v_next := p_delta + 1;
  END IF;
END;
)SQL";
  ConversionOptions dmToPg;
  dmToPg.language.extension = SqlExtension::Dameng;
  dmToPg.mode = ConversionMode::Portable;
  const auto pgProc = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraProc, dmToPg);
  if (!pgProc.ok()) {
    for (const auto &d : pgProc.diagnostics) std::cerr << "PG_PROC DIAG: " << d.message << "\n";
  }
  assert(pgProc.ok());
  assert(pgProc.sql.find("LANGUAGE plpgsql") != std::string::npos);
  assert(!pgProc.fidelity.entries.empty());
}

void testTopologicalSchemaPipeline() {
  // Deliberately out of order:
  // 1) View depends on orders + customers
  // 2) Index before table
  // 3) orders references customers, and customers has a cyclic FK back to orders
  // 4) Dameng table options + sequences
  const std::string schemaSql = R"SQL(
CREATE VIEW v_customer_orders AS
SELECT c.customer_id, o.order_id FROM customers c JOIN orders o ON c.customer_id = o.customer_id;

CREATE INDEX ix_orders_cust ON orders (customer_id);

CREATE TABLE customers (
  customer_id NUMBER(10,0) NOT NULL,
  last_order_id NUMBER(10,0),
  NOT CLUSTER PRIMARY KEY (customer_id),
  CONSTRAINT fk_cust_last_order FOREIGN KEY (last_order_id) REFERENCES orders (order_id)
) STORAGE(ON "MAIN", CLUSTERBTR);

CREATE TABLE orders (
  order_id NUMBER(10,0) NOT NULL,
  customer_id NUMBER(10,0) NOT NULL,
  PRIMARY KEY (order_id),
  CONSTRAINT fk_order_customer FOREIGN KEY (customer_id) REFERENCES customers (customer_id)
);

CREATE SEQUENCE seq_order_id START WITH 100 INCREMENT BY 1;

CREATE OR REPLACE PROCEDURE usp_ping(p_x IN INT) IS
BEGIN
  IF p_x > 0 THEN
    NULL;
  END IF;
END;
)SQL";

  ConversionOptions opts;
  opts.language.extension = SqlExtension::Dameng;
  opts.mode = ConversionMode::Portable;

  const auto res = planTopologicalSchemaConversion(Dialect::Oracle, Dialect::PostgreSQL, schemaSql, opts);
  if (!res.ok()) {
    for (const auto &d : res.diagnostics) std::cerr << "PIPELINE DIAG: " << d.message << "\n";
  }
  assert(res.ok());
  assert(res.cyclicForeignKeysDeferred >= 1);

  const auto seqPos = res.combinedSql.find("Stage 1: Types & Sequences");
  const auto tblPos = res.combinedSql.find("Stage 2: Tables");
  const auto viewPos = res.combinedSql.find("Stage 3: Views");
  const auto idxPos = res.combinedSql.find("Stage 4: Indexes & Deferred Foreign Keys");
  const auto procPos = res.combinedSql.find("Stage 5: Routines & Triggers");
  assert(seqPos != std::string::npos && tblPos != std::string::npos &&
         viewPos != std::string::npos && idxPos != std::string::npos && procPos != std::string::npos);
  assert(seqPos < tblPos && tblPos < viewPos && viewPos < idxPos && idxPos < procPos);
  assert(res.combinedSql.find("ALTER TABLE") != std::string::npos);
  assert(res.combinedSql.find("FOREIGN KEY") != std::string::npos);
}

void testDamengModifiersAndTriggerMatrix() {
  // Dameng trigger with WITH ENCRYPTION, FOR CALCULATE, :NEW/:OLD -> PostgreSQL
  const std::string dmTrigger = R"SQL(
CREATE OR REPLACE TRIGGER trg_orders_audit
BEFORE INSERT OR UPDATE ON orders
FOR EACH ROW
DECLARE
  v_cnt NUMBER(10,0) := 0;
BEGIN
  IF :NEW.amount < 0 THEN
    RAISE_APPLICATION_ERROR(-20001, 'Amount must be positive');
  END IF;
  DBMS_OUTPUT.PUT_LINE(:NEW.order_id);
  v_cnt := SQL%ROWCOUNT;
END;
)SQL";

  ConversionOptions dmToPg;
  dmToPg.language.extension = SqlExtension::Dameng;
  dmToPg.mode = ConversionMode::Portable;
  const auto pgTrg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, dmTrigger, dmToPg);
  if (!pgTrg.ok()) {
    for (const auto &d : pgTrg.diagnostics) std::cerr << "DM_TRG->PG DIAG: " << d.message << "\n";
  }
  assert(pgTrg.ok());
  assert(pgTrg.sql.find("trg_fn_trg_orders_audit()") != std::string::npos);
  assert(pgTrg.sql.find("RETURNS TRIGGER") != std::string::npos);
  assert(pgTrg.sql.find("EXECUTE FUNCTION trg_fn_trg_orders_audit()") != std::string::npos);
  assert(pgTrg.sql.find("NEW.amount") != std::string::npos);
  assert(pgTrg.sql.find(":NEW.") == std::string::npos);
  assert(pgTrg.sql.find("RAISE EXCEPTION '%', 'Amount must be positive'") != std::string::npos);
  assert(pgTrg.sql.find("RAISE NOTICE '%', NEW.order_id") != std::string::npos);
  assert(pgTrg.sql.find("GET DIAGNOSTICS v_cnt = ROW_COUNT") != std::string::npos);
  assert(pgTrg.fidelity.approximateCount > 0);

  // Dameng procedure with WITH ENCRYPTION / FOR CALCULATE -> PostgreSQL
  const std::string dmProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_dm_calc(p_id IN NUMBER) WITH ENCRYPTION FOR CALCULATE IS
BEGIN
  DBMS_OUTPUT.PUT_LINE(p_id);
END;
)SQL";
  const auto pgDm = convertSql(Dialect::Oracle, Dialect::PostgreSQL, dmProc, dmToPg);
  assert(pgDm.ok());
  assert(pgDm.sql.find("WITH ENCRYPTION") == std::string::npos);
  assert(pgDm.sql.find("FOR CALCULATE") == std::string::npos);
  assert(pgDm.fidelity.manualReviewCount > 0);
}

void testOracleAndDamengExceptionsDynamicSqlAndCursors() {
  const std::string oraProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_sync_orders(p_sql IN VARCHAR2) IS
  v_rows NUMBER(10,0) := 0;
BEGIN
  EXECUTE IMMEDIATE p_sql;
  v_rows := SQL%ROWCOUNT;
  FOR rec IN (SELECT order_id FROM orders) LOOP
    DBMS_OUTPUT.PUT_LINE(rec.order_id);
  END LOOP;
EXCEPTION
  WHEN NO_DATA_FOUND THEN
    RAISE_APPLICATION_ERROR(-20002, 'No order found');
  WHEN DUP_VAL_ON_INDEX THEN
    DBMS_OUTPUT.PUT_LINE('Duplicate');
  WHEN ZERO_DIVIDE THEN
    DBMS_OUTPUT.PUT_LINE('Zero divide');
  WHEN TOO_MANY_ROWS THEN
    DBMS_OUTPUT.PUT_LINE('Too many');
  WHEN OTHERS THEN
    DBMS_OUTPUT.PUT_LINE('Other');
END;
)SQL";

  // Oracle -> PostgreSQL
  ConversionOptions toPg;
  toPg.mode = ConversionMode::Portable;
  const auto pgRes = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraProc, toPg);
  assert(pgRes.ok());
  assert(pgRes.sql.find("EXECUTE p_sql") != std::string::npos);
  assert(pgRes.sql.find("GET DIAGNOSTICS v_rows = ROW_COUNT") != std::string::npos);
  assert(pgRes.sql.find("FOR rec IN SELECT order_id FROM orders LOOP") != std::string::npos);
  assert(pgRes.sql.find("WHEN no_data_found THEN") != std::string::npos);
  assert(pgRes.sql.find("WHEN unique_violation THEN") != std::string::npos);
  assert(pgRes.sql.find("WHEN division_by_zero THEN") != std::string::npos);
  assert(pgRes.sql.find("WHEN too_many_rows THEN") != std::string::npos);
  assert(pgRes.sql.find("WHEN OTHERS THEN") != std::string::npos);
  assert(pgRes.sql.find("USING ERRCODE = 'P0001'") != std::string::npos);

  // Dameng -> MySQL
  ConversionOptions dmToMysql;
  dmToMysql.language.extension = SqlExtension::Dameng;
  dmToMysql.mode = ConversionMode::Portable;
  const auto myRes = convertSql(Dialect::Oracle, Dialect::MySQL, oraProc, dmToMysql);
  assert(myRes.ok());
  assert(myRes.sql.find("PREPARE q_dyn_stmt FROM") != std::string::npos);
  assert(myRes.sql.find("DEALLOCATE PREPARE q_dyn_stmt") != std::string::npos);
  assert(myRes.sql.find("DECLARE EXIT HANDLER FOR NOT FOUND") != std::string::npos);
  assert(myRes.sql.find("SQLSTATE '23000'") != std::string::npos);
  assert(myRes.sql.find("SIGNAL SQLSTATE '45000'") != std::string::npos);
  assert(myRes.sql.find("ROW_COUNT()") != std::string::npos);
  assert(myRes.sql.find("CURSOR FOR SELECT order_id FROM orders") != std::string::npos);

  // Oracle -> SQL Server
  ConversionOptions toMssql;
  toMssql.mode = ConversionMode::Portable;
  const auto msRes = convertSql(Dialect::Oracle, Dialect::SQLServer, oraProc, toMssql);
  assert(msRes.ok());
  assert(msRes.sql.find("EXEC sp_executesql p_sql") != std::string::npos);
  assert(msRes.sql.find("@@ROWCOUNT") != std::string::npos);
  assert(msRes.sql.find("BEGIN TRY") != std::string::npos);
  assert(msRes.sql.find("BEGIN CATCH") != std::string::npos);
  assert(msRes.sql.find("THROW 50002") != std::string::npos);
  assert(msRes.sql.find("PRINT") != std::string::npos);
  assert(msRes.sql.find("WHILE @@FETCH_STATUS = 0") != std::string::npos);
}

void testPgMySqlAndSqlServerReverseMatrix() {
  // SQL Server -> PostgreSQL
  const std::string tsqlProc = R"SQL(
CREATE OR ALTER PROCEDURE usp_run @p_sql NVARCHAR(200)
AS
BEGIN
  BEGIN TRY
    EXEC sp_executesql @p_sql;
    PRINT 'done';
  END TRY
  BEGIN CATCH
    THROW 50010, 'Failed', 1;
  END CATCH
END;
)SQL";
  ConversionOptions opts;
  opts.mode = ConversionMode::Portable;
  const auto msToPg = convertSql(Dialect::SQLServer, Dialect::PostgreSQL, tsqlProc, opts);
  assert(msToPg.ok());
  assert(msToPg.sql.find("EXECUTE @p_sql") != std::string::npos || msToPg.sql.find("EXECUTE p_sql") != std::string::npos);
  assert(msToPg.sql.find("RAISE NOTICE '%', 'done'") != std::string::npos);
  assert(msToPg.sql.find("EXCEPTION") != std::string::npos);
  assert(msToPg.sql.find("RAISE EXCEPTION '%', 'Failed'") != std::string::npos);

  // SQL Server trigger -> PostgreSQL
  const std::string tsqlTrg = R"SQL(
CREATE TRIGGER trg_emp_upd ON employees
AFTER UPDATE
AS
BEGIN
  PRINT INSERTED.emp_id;
END;
)SQL";
  const auto msTrgToPg = convertSql(Dialect::SQLServer, Dialect::PostgreSQL, tsqlTrg, opts);
  assert(msTrgToPg.ok());
  assert(msTrgToPg.sql.find("trg_fn_trg_emp_upd()") != std::string::npos);
  assert(msTrgToPg.sql.find("NEW.emp_id") != std::string::npos);

  // MySQL -> PostgreSQL
  const std::string myProc = R"SQL(
CREATE PROCEDURE sp_my_check(IN p_sql VARCHAR(255))
BEGIN
  DECLARE EXIT HANDLER FOR SQLEXCEPTION SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'boom';
  PREPARE s FROM p_sql;
  EXECUTE s;
  DEALLOCATE PREPARE s;
END;
)SQL";
  const auto myToPg = convertSql(Dialect::MySQL, Dialect::PostgreSQL, myProc, opts);
  assert(myToPg.ok());
  assert(myToPg.sql.find("EXCEPTION") != std::string::npos);
  assert(myToPg.sql.find("RAISE EXCEPTION '%', 'boom'") != std::string::npos);
  assert(myToPg.sql.find("EXECUTE p_sql") != std::string::npos);

  // PostgreSQL -> Oracle
  const std::string pgProc = R"SQL(
CREATE OR REPLACE FUNCTION fn_pg_ops(p_sql TEXT) RETURNS INT AS $$
DECLARE
  v_cnt INT := 0;
BEGIN
  EXECUTE p_sql;
  GET DIAGNOSTICS v_cnt = ROW_COUNT;
  RAISE NOTICE '%', v_cnt;
  RETURN v_cnt;
EXCEPTION
  WHEN no_data_found THEN
    RAISE EXCEPTION '%', 'missing' USING ERRCODE = 'P0001';
END;
$$ LANGUAGE plpgsql;
)SQL";
  const auto pgToOra = convertSql(Dialect::PostgreSQL, Dialect::Oracle, pgProc, opts);
  assert(pgToOra.ok());
  assert(pgToOra.sql.find("EXECUTE IMMEDIATE p_sql") != std::string::npos);
  assert(pgToOra.sql.find("v_cnt := SQL%ROWCOUNT") != std::string::npos);
  assert(pgToOra.sql.find("DBMS_OUTPUT.PUT_LINE(v_cnt)") != std::string::npos);
  assert(pgToOra.sql.find("WHEN NO_DATA_FOUND THEN") != std::string::npos);
  assert(pgToOra.sql.find("RAISE_APPLICATION_ERROR(-20001, 'missing')") != std::string::npos);

  // Strict mode must reject unsupported portable constructs
  ConversionOptions strictOpts;
  strictOpts.mode = ConversionMode::Strict;
  assert(!convertSql(Dialect::Oracle, Dialect::PostgreSQL, tsqlProc, strictOpts).ok());
}

} // namespace

int main() {
  testDamengPortableTableConversion();
  testCrossDialectProceduralFidelity();
  testTopologicalSchemaPipeline();
  testDamengModifiersAndTriggerMatrix();
  testOracleAndDamengExceptionsDynamicSqlAndCursors();
  testPgMySqlAndSqlServerReverseMatrix();
  std::cout << "PASS procedural_conversion_test\n";
  return 0;
}
