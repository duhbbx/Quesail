#include "quesail/sql/compiler/conversion.hpp"
#include <iostream>
#include <stdexcept>
#include <string>

#undef assert
#define assert(cond)                                                                               \
  do {                                                                                             \
    if (!(cond))                                                                                   \
      throw std::runtime_error("Assertion failed at line " + std::to_string(__LINE__) + ": " #cond); \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

ConversionOptions portableOpts(SqlExtension ext = SqlExtension::None) {
  ConversionOptions opts;
  opts.mode = ConversionMode::Portable;
  opts.language.extension = ext;
  return opts;
}

bool hasFidelityEntry(const ConversionResult &res,
                      const std::string &category,
                      FidelityLevel level) {
  for (const auto &e : res.fidelity.entries) {
    if (e.category == category && e.level == level) return true;
  }
  return false;
}

void assertOk(const ConversionResult &res, const std::string &label) {
  if (!res.ok()) {
    std::cerr << "[" << label << "] failed:\n";
    for (const auto &d : res.diagnostics) std::cerr << "  DIAG: " << d.message << "\n";
  }
  assert(res.ok());
}

void testCursorsAcrossAllFiveDialects() {
  const std::string oraCursorProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_sum_orders(p_min IN NUMBER) IS
  CURSOR c_ord IS SELECT id, amount FROM orders WHERE amount >= p_min;
  v_id NUMBER(10,0) := 0;
  v_amt NUMBER(10,0) := 0;
  v_total NUMBER(10,0) := 0;
  v_cnt NUMBER(10,0) := 0;
BEGIN
  OPEN c_ord;
  LOOP
    FETCH c_ord INTO v_id, v_amt;
    EXIT WHEN c_ord%NOTFOUND;
    IF c_ord%FOUND THEN
      v_total := v_total + v_amt;
      v_cnt := c_ord%ROWCOUNT;
    END IF;
  END LOOP;
  CLOSE c_ord;
END;
)SQL";

  // Oracle -> PostgreSQL
  const auto pg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraCursorProc, portableOpts());
  assertOk(pg, "cursor Ora->PG");
  assert(pg.sql.find("c_ord CURSOR FOR SELECT id, amount FROM orders") != std::string::npos);
  assert(pg.sql.find("NOT FOUND") != std::string::npos);
  assert(pg.sql.find("FOUND") != std::string::npos);
  assert(hasFidelityEntry(pg, "cursor", FidelityLevel::Approximate));
  assert(hasFidelityEntry(pg, "cursor", FidelityLevel::ManualReviewRequired));

  // Dameng -> MySQL (variable -> cursor -> CONTINUE HANDLER ordering)
  const auto my = convertSql(Dialect::Oracle, Dialect::MySQL, oraCursorProc, portableOpts(SqlExtension::Dameng));
  assertOk(my, "cursor DM->MySQL");
  const auto varPos = my.sql.find("DECLARE q_done_c_ord INT DEFAULT 0;");
  const auto curPos = my.sql.find("DECLARE c_ord CURSOR FOR SELECT id, amount FROM orders");
  const auto hdlPos = my.sql.find("DECLARE CONTINUE HANDLER FOR NOT FOUND SET q_done_c_ord = 1;");
  assert(varPos != std::string::npos && curPos != std::string::npos && hdlPos != std::string::npos);
  assert(varPos < curPos && curPos < hdlPos);
  assert(my.sql.find("LEAVE q_loop") != std::string::npos);
  assert(my.sql.find("q_loop: LOOP") != std::string::npos);
  assert(my.sql.find("END LOOP q_loop") != std::string::npos);

  // Oracle -> SQL Server
  const auto ms = convertSql(Dialect::Oracle, Dialect::SQLServer, oraCursorProc, portableOpts());
  assertOk(ms, "cursor Ora->MSSQL");
  assert(ms.sql.find("DECLARE c_ord CURSOR LOCAL FAST_FORWARD FOR SELECT id, amount FROM orders") != std::string::npos);
  assert(ms.sql.find("FETCH NEXT FROM c_ord INTO @v_id, @v_amt") != std::string::npos);
  assert(ms.sql.find("@@FETCH_STATUS <> 0") != std::string::npos);
  assert(ms.sql.find("@@FETCH_STATUS = 0") != std::string::npos);
  assert(ms.sql.find("@@ROWCOUNT") != std::string::npos);
  assert(ms.sql.find("BREAK") != std::string::npos);
  assert(ms.sql.find("DEALLOCATE c_ord;") != std::string::npos);

  // Named cursor FOR loop: FOR rec IN c_ord LOOP ... END LOOP;
  const std::string oraForNamed = R"SQL(
CREATE OR REPLACE PROCEDURE sp_iter_cur IS
  CURSOR c_emp IS SELECT emp_id, salary FROM employees;
  v_sum NUMBER := 0;
BEGIN
  FOR r IN c_emp LOOP
    v_sum := v_sum + r.salary;
  END LOOP;
END;
)SQL";
  const auto namedPg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraForNamed, portableOpts());
  assertOk(namedPg, "named cursor loop Ora->PG");
  assert(namedPg.sql.find("r RECORD;") != std::string::npos);
  assert(namedPg.sql.find("FOR r IN c_emp LOOP") != std::string::npos);

  const auto namedMy = convertSql(Dialect::Oracle, Dialect::MySQL, oraForNamed, portableOpts());
  assertOk(namedMy, "named cursor loop Ora->MySQL");
  assert(namedMy.sql.find("DECLARE CONTINUE HANDLER FOR NOT FOUND SET q_done_c_emp = 1;") != std::string::npos);
  assert(namedMy.sql.find("FETCH c_emp INTO") != std::string::npos);
  assert(namedMy.fidelity.manualReviewCount > 0);

  const auto namedMs = convertSql(Dialect::Oracle, Dialect::SQLServer, oraForNamed, portableOpts());
  assertOk(namedMs, "named cursor loop Ora->MSSQL");
  assert(namedMs.sql.find("WHILE @@FETCH_STATUS = 0") != std::string::npos);
  assert(namedMs.sql.find("DEALLOCATE c_emp;") != std::string::npos);
  assert(namedMs.fidelity.manualReviewCount > 0);

  // Reverse: SQL Server cursor -> PostgreSQL & Dameng
  const std::string tsqlCur = R"SQL(
CREATE OR ALTER PROCEDURE usp_read_orders
AS
BEGIN
  DECLARE c_x CURSOR FOR SELECT id FROM orders;
  DECLARE @v_id INT = 0;
  OPEN c_x;
  FETCH NEXT FROM c_x INTO @v_id;
  WHILE @@FETCH_STATUS = 0
  BEGIN
    FETCH NEXT FROM c_x INTO @v_id;
  END;
  CLOSE c_x;
  DEALLOCATE c_x;
END;
)SQL";
  const auto msToPg = convertSql(Dialect::SQLServer, Dialect::PostgreSQL, tsqlCur, portableOpts());
  assertOk(msToPg, "cursor MSSQL->PG");
  assert(msToPg.sql.find("c_x CURSOR FOR SELECT id FROM orders") != std::string::npos);
  assert(msToPg.sql.find("FETCH c_x INTO v_id") != std::string::npos);
  assert(msToPg.sql.find("FOUND") != std::string::npos);
  assert(msToPg.sql.find("DEALLOCATE c_x") == std::string::npos);

  ConversionOptions dmTarget = portableOpts();
  dmTarget.targetLanguage = LanguageOptions{};
  dmTarget.targetLanguage->extension = SqlExtension::Dameng;
  const auto msToDm = convertSql(Dialect::SQLServer, Dialect::Oracle, tsqlCur, dmTarget);
  assertOk(msToDm, "cursor MSSQL->DM");
  assert(msToDm.sql.find("CURSOR c_x IS SELECT id FROM orders") != std::string::npos);
  assert(msToDm.sql.find("c_x%FOUND") != std::string::npos);
}

void testExceptionsAcrossAllFiveDialects() {
  const std::string oraExc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_check_exc(p_id IN NUMBER) IS
  v_err NUMBER := 0;
  v_msg VARCHAR2(200);
BEGIN
  UPDATE accounts SET balance = balance - 1 WHERE id = p_id;
EXCEPTION
  WHEN NO_DATA_FOUND THEN
    v_err := SQLCODE;
    v_msg := SQLERRM;
  WHEN TOO_MANY_ROWS THEN
    RAISE_APPLICATION_ERROR(-20010, 'Too many rows');
  WHEN DUP_VAL_ON_INDEX THEN
    DBMS_OUTPUT.PUT_LINE('dup');
  WHEN ZERO_DIVIDE THEN
    DBMS_OUTPUT.PUT_LINE('zero');
  WHEN VALUE_ERROR THEN
    DBMS_OUTPUT.PUT_LINE('val');
  WHEN OTHERS THEN
    DBMS_OUTPUT.PUT_LINE(SQLERRM);
END;
)SQL";

  // Oracle -> PostgreSQL
  const auto pg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraExc, portableOpts());
  assertOk(pg, "exc Ora->PG");
  assert(pg.sql.find("WHEN no_data_found THEN") != std::string::npos);
  assert(pg.sql.find("WHEN too_many_rows THEN") != std::string::npos);
  assert(pg.sql.find("WHEN unique_violation THEN") != std::string::npos);
  assert(pg.sql.find("WHEN division_by_zero THEN") != std::string::npos);
  assert(pg.sql.find("WHEN invalid_text_representation THEN") != std::string::npos);
  assert(pg.sql.find("WHEN OTHERS THEN") != std::string::npos);
  assert(pg.sql.find("SQLSTATE") != std::string::npos);
  assert(pg.sql.find("SQLERRM") != std::string::npos);

  // Oracle -> MySQL
  const auto my = convertSql(Dialect::Oracle, Dialect::MySQL, oraExc, portableOpts());
  assertOk(my, "exc Ora->MySQL");
  assert(my.sql.find("DECLARE EXIT HANDLER FOR NOT FOUND") != std::string::npos);
  assert(my.sql.find("DECLARE EXIT HANDLER FOR SQLSTATE '23000'") != std::string::npos);
  assert(my.sql.find("DECLARE EXIT HANDLER FOR SQLEXCEPTION") != std::string::npos);
  assert(my.sql.find("SIGNAL SQLSTATE '45000'") != std::string::npos);
  assert(hasFidelityEntry(my, "exception", FidelityLevel::ManualReviewRequired));

  // Dameng -> SQL Server
  const auto ms = convertSql(Dialect::Oracle, Dialect::SQLServer, oraExc, portableOpts(SqlExtension::Dameng));
  assertOk(ms, "exc DM->MSSQL");
  assert(ms.sql.find("BEGIN TRY") != std::string::npos);
  assert(ms.sql.find("END TRY") != std::string::npos);
  assert(ms.sql.find("BEGIN CATCH") != std::string::npos);
  assert(ms.sql.find("END CATCH") != std::string::npos);
  assert(ms.sql.find("ERROR_NUMBER()") != std::string::npos);
  assert(ms.sql.find("ERROR_MESSAGE()") != std::string::npos);
  assert(ms.sql.find("IF ERROR_NUMBER() = 2627") != std::string::npos);
  assert(ms.sql.find("IF ERROR_NUMBER() = 8134") != std::string::npos);
  assert(hasFidelityEntry(ms, "exception", FidelityLevel::ManualReviewRequired)); // NO_DATA_FOUND warning

  // Reverse: SQL Server TRY/CATCH with ERROR_NUMBER()/ERROR_MESSAGE() -> PostgreSQL
  const std::string tsqlExc = R"SQL(
CREATE OR ALTER PROCEDURE usp_err_demo @p_x INT
AS
BEGIN
  BEGIN TRY
    SET @p_x = 1 / @p_x;
  END TRY
  BEGIN CATCH
    PRINT ERROR_MESSAGE();
    PRINT ERROR_NUMBER();
  END CATCH
END;
)SQL";
  const auto msToPg = convertSql(Dialect::SQLServer, Dialect::PostgreSQL, tsqlExc, portableOpts());
  assertOk(msToPg, "exc MSSQL->PG");
  assert(msToPg.sql.find("EXCEPTION") != std::string::npos);
  assert(msToPg.sql.find("SQLERRM") != std::string::npos);
  assert(msToPg.sql.find("SQLSTATE") != std::string::npos);

  // Nested BEGIN..EXCEPTION block preserved inside outer procedure
  const std::string nestedExc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_nested_exc IS
BEGIN
  BEGIN
    UPDATE t SET x = 1;
  EXCEPTION
    WHEN NO_DATA_FOUND THEN
      NULL;
  END;
EXCEPTION
  WHEN OTHERS THEN
    DBMS_OUTPUT.PUT_LINE('outer');
END;
)SQL";
  const auto nestedPg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, nestedExc, portableOpts());
  assertOk(nestedPg, "nested exc Ora->PG");
  assert(nestedPg.sql.find("WHEN OTHERS THEN") != std::string::npos);
  assert(nestedPg.sql.find("outer") != std::string::npos);
}

void testDynamicSqlWithIntoAndUsing() {
  const std::string oraDyn = R"SQL(
CREATE OR REPLACE PROCEDURE sp_dyn_lookup(p_id IN NUMBER, p_name OUT VARCHAR2) IS
  v_sql VARCHAR2(400) := 'SELECT name FROM users WHERE id = :1';
BEGIN
  EXECUTE IMMEDIATE v_sql INTO p_name USING p_id;
END;
)SQL";

  // Oracle -> PostgreSQL
  const auto pg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraDyn, portableOpts());
  assertOk(pg, "dyn Ora->PG");
  assert(pg.sql.find("EXECUTE v_sql INTO p_name USING p_id") != std::string::npos);

  // Oracle -> MySQL (emits session variable binding + INTO warning)
  const auto my = convertSql(Dialect::Oracle, Dialect::MySQL, oraDyn, portableOpts());
  assertOk(my, "dyn Ora->MySQL");
  assert(my.sql.find("SET @q_dyn_sql = v_sql;") != std::string::npos);
  assert(my.sql.find("SET @q_dyn_p1 = p_id;") != std::string::npos);
  assert(my.sql.find("PREPARE q_dyn_stmt FROM @q_dyn_sql;") != std::string::npos);
  assert(my.sql.find("EXECUTE q_dyn_stmt USING @q_dyn_p1;") != std::string::npos);
  assert(my.sql.find("DEALLOCATE PREPARE q_dyn_stmt") != std::string::npos);
  assert(my.sql.find("does not support INTO") != std::string::npos);
  assert(hasFidelityEntry(my, "dynamic_sql", FidelityLevel::ManualReviewRequired));

  // Oracle -> SQL Server (emits sp_executesql with @p1 parameter binding + INTO warning)
  const auto ms = convertSql(Dialect::Oracle, Dialect::SQLServer, oraDyn, portableOpts());
  assertOk(ms, "dyn Ora->MSSQL");
  assert(ms.sql.find("EXEC sp_executesql v_sql, N'@p1 SQL_VARIANT', @p1 = @p_id") != std::string::npos);
  assert(hasFidelityEntry(ms, "dynamic_sql", FidelityLevel::ManualReviewRequired));

  // Reverse: PostgreSQL EXECUTE ... INTO STRICT ... USING ... -> Oracle / Dameng
  const std::string pgDyn = R"SQL(
CREATE OR REPLACE PROCEDURE sp_pg_dyn(p_id INT) AS $$
DECLARE
  v_name TEXT;
BEGIN
  EXECUTE 'SELECT name FROM users WHERE id = $1' INTO STRICT v_name USING p_id;
END;
$$ LANGUAGE plpgsql;
)SQL";
  const auto pgToOra = convertSql(Dialect::PostgreSQL, Dialect::Oracle, pgDyn, portableOpts());
  assertOk(pgToOra, "dyn PG->Ora");
  assert(pgToOra.sql.find("EXECUTE IMMEDIATE 'SELECT name FROM users WHERE id = $1' INTO v_name USING p_id") != std::string::npos);
  assert(hasFidelityEntry(pgToOra, "dynamic_sql", FidelityLevel::ManualReviewRequired));

  // Reverse: MySQL PREPARE / EXECUTE USING / DEALLOCATE -> PostgreSQL
  const std::string myDyn = R"SQL(
CREATE PROCEDURE sp_my_dyn(IN p_id INT)
BEGIN
  SET @q = 'SELECT name FROM users WHERE id = ?';
  PREPARE s FROM @q;
  EXECUTE s USING @p_id;
  DEALLOCATE PREPARE s;
END;
)SQL";
  const auto myToPg = convertSql(Dialect::MySQL, Dialect::PostgreSQL, myDyn, portableOpts());
  assertOk(myToPg, "dyn MySQL->PG");
  assert(myToPg.sql.find("EXECUTE @q USING @p_id") != std::string::npos);

  // Reverse: SQL Server sp_executesql with params -> PostgreSQL
  const std::string msDyn = R"SQL(
CREATE OR ALTER PROCEDURE usp_ms_dyn @p_id INT
AS
BEGIN
  EXEC sp_executesql N'SELECT 1', N'@p1 INT', @p1 = @p_id;
END;
)SQL";
  const auto msToPg = convertSql(Dialect::SQLServer, Dialect::PostgreSQL, msDyn, portableOpts());
  assertOk(msToPg, "dyn MSSQL->PG");
  assert(msToPg.sql.find("EXECUTE N'SELECT 1' USING @p_id") != std::string::npos);
}

void testPackagesSplitAndGlobalStateWarnings() {
  const std::string oraPkgBody = R"SQL(
CREATE OR REPLACE PACKAGE BODY hr_pkg IS
  g_last_emp_id NUMBER(10,0) := 0;
  c_bonus_rate CONSTANT NUMBER := 10;

  PROCEDURE set_last(p_id IN NUMBER) IS
  BEGIN
    g_last_emp_id := p_id;
    DBMS_OUTPUT.PUT_LINE(p_id);
  END set_last;

  FUNCTION calc_bonus(p_salary IN NUMBER) RETURN NUMBER IS
  BEGIN
    RETURN p_salary + c_bonus_rate;
  END calc_bonus;
END hr_pkg;
)SQL";

  // Oracle PACKAGE BODY -> PostgreSQL
  const auto pg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraPkgBody, portableOpts());
  assertOk(pg, "pkg Ora->PG");
  assert(pg.sql.find("hr_pkg__set_last") != std::string::npos);
  assert(pg.sql.find("hr_pkg__calc_bonus") != std::string::npos);
  assert(pg.sql.find("LANGUAGE plpgsql") != std::string::npos);
  assert(pg.sql.find("RAISE NOTICE") != std::string::npos);
  assert(pg.sql.find("Package State") != std::string::npos);
  assert(hasFidelityEntry(pg, "package_state", FidelityLevel::ManualReviewRequired));
  assert(pg.fidelity.overall == FidelityLevel::ManualReviewRequired);

  // Dameng PACKAGE BODY -> MySQL
  const auto my = convertSql(Dialect::Oracle, Dialect::MySQL, oraPkgBody, portableOpts(SqlExtension::Dameng));
  assertOk(my, "pkg DM->MySQL");
  assert(my.sql.find("CREATE PROCEDURE hr_pkg__set_last") != std::string::npos);
  assert(my.sql.find("CREATE FUNCTION hr_pkg__calc_bonus") != std::string::npos);
  assert(hasFidelityEntry(my, "package_state", FidelityLevel::ManualReviewRequired));

  // Oracle PACKAGE BODY -> SQL Server
  const auto ms = convertSql(Dialect::Oracle, Dialect::SQLServer, oraPkgBody, portableOpts());
  assertOk(ms, "pkg Ora->MSSQL");
  assert(ms.sql.find("CREATE OR ALTER PROCEDURE hr_pkg__set_last") != std::string::npos);
  assert(ms.sql.find("CREATE OR ALTER FUNCTION hr_pkg__calc_bonus") != std::string::npos);
  assert(ms.sql.find("SESSION_CONTEXT") != std::string::npos);
  assert(hasFidelityEntry(ms, "package_state", FidelityLevel::ManualReviewRequired));

  // Oracle <-> Dameng preserves package
  ConversionOptions dmTarget = portableOpts();
  dmTarget.targetLanguage = LanguageOptions{};
  dmTarget.targetLanguage->extension = SqlExtension::Dameng;
  const auto oraToDm = convertSql(Dialect::Oracle, Dialect::Oracle, oraPkgBody, dmTarget);
  assertOk(oraToDm, "pkg Ora->DM");
  assert(oraToDm.sql.find("PACKAGE BODY hr_pkg") != std::string::npos ||
         oraToDm.sql.find("PACKAGE BODY \"HR_PKG\"") != std::string::npos);

  // Package spec with full body-less manifest requires routine.cpp isRoutineStart
  // (or conversion.cpp tryPortableProc) to recognize PACKAGE spec in addition to PACKAGE BODY.
  // Stateless package body lowers cleanly with Approximate (not ManualReviewRequired) fidelity.
  const std::string oraStatelessPkg = R"SQL(
CREATE OR REPLACE PACKAGE BODY math_pkg IS
  FUNCTION add_one(p_x IN NUMBER) RETURN NUMBER IS
  BEGIN
    RETURN p_x + 1;
  END add_one;
END math_pkg;
)SQL";
  const auto statelessPg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraStatelessPkg, portableOpts());
  assertOk(statelessPg, "stateless pkg Ora->PG");
  assert(statelessPg.sql.find("math_pkg__add_one") != std::string::npos);
  assert(!hasFidelityEntry(statelessPg, "package_state", FidelityLevel::ManualReviewRequired));
}

void testTriggerPredicatesAndCombinedEventWarnings() {
  const std::string oraTrg = R"SQL(
CREATE OR REPLACE TRIGGER trg_emp_audit
BEFORE INSERT OR UPDATE OR DELETE ON employees
FOR EACH ROW
BEGIN
  IF INSERTING THEN
    DBMS_OUTPUT.PUT_LINE(:NEW.emp_id);
  ELSIF UPDATING('salary') THEN
    DBMS_OUTPUT.PUT_LINE(:OLD.salary);
  ELSIF UPDATING THEN
    DBMS_OUTPUT.PUT_LINE(:NEW.emp_id);
  ELSIF DELETING THEN
    DBMS_OUTPUT.PUT_LINE(:OLD.emp_id);
  END IF;
END;
)SQL";

  // Oracle -> PostgreSQL
  const auto pg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraTrg, portableOpts());
  assertOk(pg, "trigger Ora->PG");
  assert(pg.sql.find("TG_OP = 'INSERT'") != std::string::npos);
  assert(pg.sql.find("TG_OP = 'UPDATE'") != std::string::npos);
  assert(pg.sql.find("TG_OP = 'DELETE'") != std::string::npos);
  assert(pg.sql.find("NEW.salary IS DISTINCT FROM OLD.salary") != std::string::npos);
  assert(pg.sql.find("NEW.emp_id") != std::string::npos);
  assert(pg.sql.find("OLD.emp_id") != std::string::npos);
  assert(pg.sql.find(":NEW.") == std::string::npos);

  // Oracle -> MySQL (emits combined DML event trigger ManualReviewRequired warning)
  const auto my = convertSql(Dialect::Oracle, Dialect::MySQL, oraTrg, portableOpts());
  assertOk(my, "trigger Ora->MySQL");
  assert(my.sql.find("does not support combined DML event triggers") != std::string::npos);
  assert(my.sql.find("NEW.emp_id") != std::string::npos);
  assert(my.sql.find("OLD.emp_id") != std::string::npos);
  assert(hasFidelityEntry(my, "trigger", FidelityLevel::ManualReviewRequired));

  // Dameng -> SQL Server
  const auto ms = convertSql(Dialect::Oracle, Dialect::SQLServer, oraTrg, portableOpts(SqlExtension::Dameng));
  assertOk(ms, "trigger DM->MSSQL");
  assert(ms.sql.find("EXISTS(SELECT 1 FROM INSERTED)") != std::string::npos);
  assert(ms.sql.find("EXISTS(SELECT 1 FROM DELETED)") != std::string::npos);
  assert(ms.sql.find("UPDATE(salary)") != std::string::npos);
  assert(ms.sql.find("INSERTED.emp_id") != std::string::npos);
  assert(ms.sql.find("DELETED.emp_id") != std::string::npos);
  assert(hasFidelityEntry(ms, "trigger", FidelityLevel::ManualReviewRequired));

  // Reverse: PostgreSQL TG_OP -> Oracle
  const std::string pgTrg = R"SQL(
CREATE OR REPLACE FUNCTION trg_fn_orders() RETURNS TRIGGER AS $$
BEGIN
  IF TG_OP = 'INSERT' THEN
    RAISE NOTICE '%', NEW.id;
  ELSIF TG_OP = 'DELETE' THEN
    RAISE NOTICE '%', OLD.id;
  END IF;
  RETURN NEW;
END;
$$ LANGUAGE plpgsql;
)SQL";
  const auto pgToOra = convertSql(Dialect::PostgreSQL, Dialect::Oracle, pgTrg, portableOpts());
  assertOk(pgToOra, "trigger fn PG->Ora");
  assert(pgToOra.sql.find("INSERTING") != std::string::npos);
  assert(pgToOra.sql.find("DELETING") != std::string::npos);
  assert(pgToOra.sql.find(":NEW.id") != std::string::npos);
  assert(pgToOra.sql.find(":OLD.id") != std::string::npos);
}

void testTransactionBoundariesAndAutonomousRisk() {
  const std::string oraAuto = R"SQL(
CREATE OR REPLACE PROCEDURE sp_log_audit(p_msg IN VARCHAR2) IS
  PRAGMA AUTONOMOUS_TRANSACTION;
BEGIN
  SAVEPOINT sp_before;
  INSERT INTO audit_log(msg) VALUES (p_msg);
  ROLLBACK TO SAVEPOINT sp_before;
  COMMIT;
END;
)SQL";

  // Oracle -> PostgreSQL (HIGH RISK autonomous transaction warning with dblink guidance)
  const auto pg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraAuto, portableOpts());
  assertOk(pg, "tx Ora->PG");
  assert(pg.sql.find("PRAGMA AUTONOMOUS_TRANSACTION;") == std::string::npos ||
         pg.sql.find("HIGH RISK - PRAGMA AUTONOMOUS_TRANSACTION") != std::string::npos);
  assert(pg.sql.find("dblink") != std::string::npos);
  assert(hasFidelityEntry(pg, "transaction", FidelityLevel::ManualReviewRequired));
  assert(pg.fidelity.overall == FidelityLevel::ManualReviewRequired);

  // Oracle -> MySQL
  const auto my = convertSql(Dialect::Oracle, Dialect::MySQL, oraAuto, portableOpts());
  assertOk(my, "tx Ora->MySQL");
  assert(my.sql.find("HIGH RISK - PRAGMA AUTONOMOUS_TRANSACTION") != std::string::npos);
  assert(my.sql.find("side-session") != std::string::npos);
  assert(my.sql.find("SAVEPOINT sp_before") != std::string::npos);
  assert(my.sql.find("ROLLBACK TO SAVEPOINT sp_before") != std::string::npos);
  assert(my.sql.find("COMMIT") != std::string::npos);

  // Dameng -> SQL Server
  const auto ms = convertSql(Dialect::Oracle, Dialect::SQLServer, oraAuto, portableOpts(SqlExtension::Dameng));
  assertOk(ms, "tx DM->MSSQL");
  assert(ms.sql.find("HIGH RISK - PRAGMA AUTONOMOUS_TRANSACTION") != std::string::npos);
  assert(ms.sql.find("SAVE TRANSACTION sp_before") != std::string::npos);
  assert(ms.sql.find("ROLLBACK TRANSACTION sp_before") != std::string::npos);
  assert(ms.sql.find("COMMIT TRANSACTION") != std::string::npos);

  // Oracle <-> Dameng preserves PRAGMA AUTONOMOUS_TRANSACTION
  ConversionOptions dmTarget = portableOpts();
  dmTarget.targetLanguage = LanguageOptions{};
  dmTarget.targetLanguage->extension = SqlExtension::Dameng;
  const auto oraToDm = convertSql(Dialect::Oracle, Dialect::Oracle, oraAuto, dmTarget);
  assertOk(oraToDm, "tx Ora->DM");
  assert(oraToDm.sql.find("PRAGMA AUTONOMOUS_TRANSACTION;") != std::string::npos);

  // COMMIT inside FUNCTION triggers ManualReviewRequired for PG & MySQL
  const std::string oraFnCommit = R"SQL(
CREATE OR REPLACE FUNCTION fn_bad_commit RETURN NUMBER IS
BEGIN
  COMMIT;
  RETURN 1;
END;
)SQL";
  const auto fnPg = convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraFnCommit, portableOpts());
  assertOk(fnPg, "tx fn commit Ora->PG");
  assert(hasFidelityEntry(fnPg, "transaction", FidelityLevel::ManualReviewRequired));

  const auto fnMy = convertSql(Dialect::Oracle, Dialect::MySQL, oraFnCommit, portableOpts());
  assertOk(fnMy, "tx fn commit Ora->MySQL");
  assert(hasFidelityEntry(fnMy, "transaction", FidelityLevel::ManualReviewRequired));

  // Reverse: SQL Server SAVE TRANSACTION / ROLLBACK TRANSACTION -> MySQL
  const std::string tsqlTx = R"SQL(
CREATE OR ALTER PROCEDURE usp_tx_demo
AS
BEGIN
  SAVE TRANSACTION sp1;
  UPDATE t SET x = 1;
  ROLLBACK TRANSACTION sp1;
  COMMIT TRANSACTION;
END;
)SQL";
  const auto msToMy = convertSql(Dialect::SQLServer, Dialect::MySQL, tsqlTx, portableOpts());
  assertOk(msToMy, "tx MSSQL->MySQL");
  assert(msToMy.sql.find("SAVEPOINT sp1") != std::string::npos);
  assert(msToMy.sql.find("ROLLBACK TO SAVEPOINT sp1") != std::string::npos);
  assert(msToMy.sql.find("COMMIT") != std::string::npos);
}

void testStrictModeStillRejectsPortableOnlyConstructs() {
  const std::string oraPkg = R"SQL(
CREATE OR REPLACE PACKAGE BODY demo_pkg IS
  g_state NUMBER := 0;
  PROCEDURE ping IS
  BEGIN
    g_state := g_state + 1;
  END ping;
END demo_pkg;
)SQL";
  ConversionOptions strictOpts;
  strictOpts.mode = ConversionMode::Strict;
  assert(!convertSql(Dialect::Oracle, Dialect::PostgreSQL, oraPkg, strictOpts).ok());
}

} // namespace

int main() {
  testCursorsAcrossAllFiveDialects();
  testExceptionsAcrossAllFiveDialects();
  testDynamicSqlWithIntoAndUsing();
  testPackagesSplitAndGlobalStateWarnings();
  testTriggerPredicatesAndCombinedEventWarnings();
  testTransactionBoundariesAndAutonomousRisk();
  testStrictModeStillRejectsPortableOnlyConstructs();
  std::cout << "PASS procedural_advanced_conversion_test\n";
  return 0;
}
