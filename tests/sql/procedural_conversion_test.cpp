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

} // namespace

int main() {
  testDamengPortableTableConversion();
  testCrossDialectProceduralFidelity();
  testTopologicalSchemaPipeline();
  std::cout << "PASS procedural_conversion_test\n";
  return 0;
}
