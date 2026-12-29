// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_rvsdg.hpp"
#include <cctype>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>

#undef assert
#define assert(cond)                                                                                 \
  do {                                                                                               \
    if (!(cond))                                                                                     \
      throw std::runtime_error("Assertion failed at line " + std::to_string(__LINE__) + ": " #cond); \
  } while (0)

using namespace quesail::sql::compiler;

namespace {

DialectProfile prof(Dialect d, SqlExtension ext = SqlExtension::None) {
  return DialectProfile{d, ext};
}

bool hasNodeKind(const RvsdgRoutineGraph &g, RvsdgNodeKind k) {
  for (const auto &n : g.nodes)
    if (n.kind == k) return true;
  return false;
}

std::size_t countNodeKind(const RvsdgRoutineGraph &g, RvsdgNodeKind k) {
  std::size_t c = 0;
  for (const auto &n : g.nodes)
    if (n.kind == k) ++c;
  return c;
}

bool hasAudit(const std::vector<RvsdgStateAudit> &audits, std::string_view code) {
  for (const auto &a : audits)
    if (a.code == code) return true;
  return false;
}

bool hasStateEdge(const RvsdgRoutineGraph &g, StateEdgeKind k) {
  for (const auto &e : g.stateEdges)
    if (e.kind == k) return true;
  return false;
}

bool containsGotoWord(std::string_view sql) {
  auto isId = [](char c) {
    const auto u = static_cast<unsigned char>(c);
    return std::isalnum(u) || c == '_';
  };
  for (std::size_t i = 0; i + 4 <= sql.size(); ++i) {
    if (i > 0 && isId(sql[i - 1])) continue;
    if (i + 4 < sql.size() && isId(sql[i + 4])) continue;
    if (std::toupper(static_cast<unsigned char>(sql[i])) == 'G' &&
        std::toupper(static_cast<unsigned char>(sql[i + 1])) == 'O' &&
        std::toupper(static_cast<unsigned char>(sql[i + 2])) == 'T' &&
        std::toupper(static_cast<unsigned char>(sql[i + 3])) == 'O') {
      return true;
    }
  }
  return false;
}

void testFiveDialectConversions() {
  const std::string oraProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_calc_bonus(p_emp_id IN NUMBER, p_amt IN NUMBER) IS
  v_bonus NUMBER(10,2) := 0;
BEGIN
  IF p_amt > 1000 THEN
    v_bonus := p_amt * 0.2;
  ELSIF p_amt > 500 THEN
    v_bonus := p_amt * 0.1;
  ELSE
    v_bonus := 0;
  END IF;
  UPDATE emp SET bonus = v_bonus WHERE id = p_emp_id;
  DBMS_OUTPUT.PUT_LINE(v_bonus);
END;
/
)SQL";

  // Oracle -> PostgreSQL
  const auto oraToPg = convertProceduralViaRvsdg(prof(Dialect::Oracle), prof(Dialect::PostgreSQL), oraProc);
  assert(oraToPg.ok);
  assert(oraToPg.sql.find("LANGUAGE plpgsql") != std::string::npos);
  assert(oraToPg.sql.find("ELSIF") != std::string::npos);
  assert(oraToPg.sql.find("RAISE NOTICE") != std::string::npos);
  assert(oraToPg.sql.find("NUMERIC") != std::string::npos);

  // Oracle -> MySQL
  const auto oraToMy = convertProceduralViaRvsdg(prof(Dialect::Oracle), prof(Dialect::MySQL), oraProc);
  assert(oraToMy.ok);
  assert(oraToMy.sql.find("ELSEIF") != std::string::npos);
  assert(oraToMy.sql.find("SET v_bonus =") != std::string::npos);
  assert(oraToMy.sql.find("END IF;") != std::string::npos);

  // Dameng -> PostgreSQL
  const auto dmToPg = convertProceduralViaRvsdg(
      prof(Dialect::Oracle, SqlExtension::Dameng), prof(Dialect::PostgreSQL), oraProc);
  assert(dmToPg.ok);
  assert(dmToPg.sql.find("CREATE OR REPLACE PROCEDURE sp_calc_bonus") != std::string::npos);
  assert(dmToPg.sql.find("$$ LANGUAGE plpgsql;") != std::string::npos);

  // T-SQL -> Oracle
  const std::string tsqlProc = R"SQL(
CREATE OR ALTER PROCEDURE dbo.sp_bump_qty @p_id INT, @p_delta INT
AS
BEGIN
  DECLARE @v_cnt INT = 0;
  IF @p_delta > 0
  BEGIN
    SET @v_cnt = @p_delta + 1;
  END
  ELSE
  BEGIN
    SET @v_cnt = 0;
  END
  WHILE @v_cnt > 0
  BEGIN
    SET @v_cnt = @v_cnt - 1;
  END
  UPDATE items SET qty = @v_cnt WHERE id = @p_id;
END
GO
)SQL";
  const auto tsqlToOra = convertProceduralViaRvsdg(prof(Dialect::SQLServer), prof(Dialect::Oracle), tsqlProc);
  assert(tsqlToOra.ok);
  assert(tsqlToOra.sql.find("CREATE OR REPLACE PROCEDURE dbo.sp_bump_qty") != std::string::npos);
  assert(tsqlToOra.sql.find("v_cnt :=") != std::string::npos);
  assert(tsqlToOra.sql.find("WHILE ") != std::string::npos && tsqlToOra.sql.find("LOOP") != std::string::npos);
  assert(tsqlToOra.sql.find("@v_cnt") == std::string::npos);

  // MySQL -> PostgreSQL
  const std::string mysqlProc = R"SQL(
CREATE PROCEDURE sp_mysql_loop(IN p_limit INT)
BEGIN
  DECLARE v_i INT DEFAULT 0;
  DECLARE EXIT HANDLER FOR SQLEXCEPTION
  BEGIN
    INSERT INTO err_log(msg) VALUES ('boom');
  END;
  WHILE v_i < p_limit DO
    SET v_i = v_i + 1;
  END WHILE;
END;
)SQL";
  const auto myToPg = convertProceduralViaRvsdg(prof(Dialect::MySQL), prof(Dialect::PostgreSQL), mysqlProc);
  assert(myToPg.ok);
  assert(myToPg.sql.find("EXCEPTION") != std::string::npos);
  assert(myToPg.sql.find("WHEN OTHERS THEN") != std::string::npos);
  assert(myToPg.sql.find("WHILE v_i < p_limit LOOP") != std::string::npos);

  // PostgreSQL -> T-SQL
  const std::string pgProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_pg_demo(p_n INT)
AS $$
DECLARE
  v_sum INT := 0;
BEGIN
  WHILE p_n > 0 LOOP
    v_sum := v_sum + p_n;
    p_n := p_n - 1;
  END LOOP;
  INSERT INTO sums(val) VALUES (v_sum);
END;
$$ LANGUAGE plpgsql;
)SQL";
  const auto pgToTsql = convertProceduralViaRvsdg(prof(Dialect::PostgreSQL), prof(Dialect::SQLServer), pgProc);
  assert(pgToTsql.ok);
  assert(pgToTsql.sql.find("CREATE OR ALTER PROCEDURE sp_pg_demo") != std::string::npos);
  assert(pgToTsql.sql.find("DECLARE @v_sum INT = 0;") != std::string::npos);
  assert(pgToTsql.sql.find("END;\nGO") != std::string::npos);
}

void testNestedExceptionCatchHandler() {
  const std::string oraNested = R"SQL(
CREATE OR REPLACE PROCEDURE sp_nested_exc IS
BEGIN
  BEGIN
    UPDATE t SET v = 1;
    BEGIN
      INSERT INTO t(v) VALUES (2);
    EXCEPTION
      WHEN DUP_VAL_ON_INDEX THEN
        NULL;
    END;
  EXCEPTION
    WHEN NO_DATA_FOUND THEN
      INSERT INTO log_t(msg) VALUES ('missing');
    WHEN OTHERS THEN
      RAISE_APPLICATION_ERROR(-20001, 'fatal');
  END;
END;
/
)SQL";
  const RvsdgRoutineGraph g = buildProceduralRvsdg(prof(Dialect::Oracle), oraNested);
  assert(countNodeKind(g, RvsdgNodeKind::TryCatch) >= 2);
  assert(hasStateEdge(g, StateEdgeKind::ExceptionState));

  const auto pg = emitProceduralRvsdg(g, prof(Dialect::PostgreSQL));
  assert(pg.ok);
  assert(pg.sql.find("UNIQUE_VIOLATION") != std::string::npos);
  assert(pg.sql.find("NO_DATA_FOUND") != std::string::npos);
  assert(pg.sql.find("RAISE EXCEPTION") != std::string::npos);

  const auto my = emitProceduralRvsdg(g, prof(Dialect::MySQL));
  assert(my.ok);
  assert(my.sql.find("DECLARE EXIT HANDLER FOR 1062") != std::string::npos);
  assert(my.sql.find("SIGNAL SQLSTATE '45000'") != std::string::npos);

  const auto ts = emitProceduralRvsdg(g, prof(Dialect::SQLServer));
  assert(ts.ok);
  assert(ts.sql.find("BEGIN TRY") != std::string::npos);
  assert(ts.sql.find("BEGIN CATCH") != std::string::npos);
  assert(ts.sql.find("ERROR_NUMBER() = 2627") != std::string::npos);
}

void testCursorLoopAndLeakDetection() {
  // Properly closed cursor -> CursorLoop detected, NO leak warning.
  const std::string cleanCur = R"SQL(
CREATE OR REPLACE PROCEDURE sp_cur_clean IS
  CURSOR c_emp IS SELECT id FROM emp;
  v_id NUMBER := 0;
BEGIN
  OPEN c_emp;
  LOOP
    FETCH c_emp INTO v_id;
    EXIT WHEN c_emp%NOTFOUND;
    UPDATE emp SET flag = 1 WHERE id = v_id;
  END LOOP;
  CLOSE c_emp;
END;
/
)SQL";
  const auto gClean = buildProceduralRvsdg(prof(Dialect::Oracle), cleanCur);
  assert(hasNodeKind(gClean, RvsdgNodeKind::CursorLoop));
  assert(hasStateEdge(gClean, StateEdgeKind::CursorState));
  assert(!hasAudit(gClean.audits, "rvsdg.cursor_leak"));

  const auto myClean = emitProceduralRvsdg(gClean, prof(Dialect::MySQL));
  assert(myClean.ok);
  assert(myClean.sql.find("DECLARE q_done_c_emp INT DEFAULT 0;") != std::string::npos);
  assert(myClean.sql.find("DECLARE CONTINUE HANDLER FOR NOT FOUND") != std::string::npos);

  // Unclosed cursor -> rvsdg.cursor_leak warning.
  const std::string leakCur = R"SQL(
CREATE OR REPLACE PROCEDURE sp_cur_leak IS
  CURSOR c_open IS SELECT id FROM emp;
  v_id NUMBER := 0;
BEGIN
  OPEN c_open;
  LOOP
    FETCH c_open INTO v_id;
    EXIT WHEN c_open%NOTFOUND;
  END LOOP;
END;
/
)SQL";
  const auto gLeak = buildProceduralRvsdg(prof(Dialect::Oracle), leakCur);
  assert(hasNodeKind(gLeak, RvsdgNodeKind::CursorLoop));
  assert(hasAudit(gLeak.audits, "rvsdg.cursor_leak"));

  // Early RETURN while cursor open -> rvsdg.cursor_leak warning.
  const std::string earlyRetCur = R"SQL(
CREATE OR REPLACE PROCEDURE sp_cur_early(p_stop IN NUMBER) IS
  CURSOR c_a IS SELECT id FROM emp;
  v_id NUMBER := 0;
BEGIN
  OPEN c_a;
  IF p_stop = 1 THEN
    RETURN;
  END IF;
  FETCH c_a INTO v_id;
  CLOSE c_a;
END;
/
)SQL";
  const auto gEarly = buildProceduralRvsdg(prof(Dialect::Oracle), earlyRetCur);
  assert(hasAudit(gEarly.audits, "rvsdg.cursor_leak"));

  // Cursor opened in TRY without closing in EXCEPTION handler -> rvsdg.cursor_leak warning.
  const std::string excLeak = R"SQL(
CREATE OR REPLACE PROCEDURE sp_cur_exc IS
  CURSOR c_b IS SELECT id FROM emp;
  v_id NUMBER := 0;
BEGIN
  BEGIN
    OPEN c_b;
    FETCH c_b INTO v_id;
    CLOSE c_b;
  EXCEPTION
    WHEN OTHERS THEN
      NULL;
  END;
END;
/
)SQL";
  const auto gExcLeak = buildProceduralRvsdg(prof(Dialect::Oracle), excLeak);
  assert(hasAudit(gExcLeak.audits, "rvsdg.cursor_leak"));
}

void testTxAndImplicitCommitAndSessionEdges() {
  const std::string sql = R"SQL(
CREATE OR REPLACE PROCEDURE sp_risky IS
  CURSOR c_r IS SELECT id FROM t;
  v_id NUMBER := 0;
BEGIN
  ALTER SESSION SET NLS_DATE_FORMAT = 'YYYY-MM-DD';
  ALTER SESSION SET TIME_ZONE = 'UTC';
  SAVEPOINT sp1;
  OPEN c_r;
  LOOP
    FETCH c_r INTO v_id;
    EXIT WHEN c_r%NOTFOUND;
    COMMIT;
  END LOOP;
  CLOSE c_r;
  BEGIN
    CREATE TABLE tmp_audit(id NUMBER);
  EXCEPTION
    WHEN OTHERS THEN
      ROLLBACK;
  END;
END;
/
)SQL";
  const auto g = buildProceduralRvsdg(prof(Dialect::Oracle), sql);
  assert(hasStateEdge(g, StateEdgeKind::TxState));
  assert(hasStateEdge(g, StateEdgeKind::CursorState));
  assert(hasStateEdge(g, StateEdgeKind::SessionState));
  assert(hasStateEdge(g, StateEdgeKind::ExceptionState));
  assert(hasAudit(g.audits, "rvsdg.tx_in_handler_or_cursor"));
  assert(hasAudit(g.audits, "rvsdg.implicit_commit_risk"));

  // PostgreSQL source DDL inside TX should still flag implicit commit risk when emitting to MySQL.
  const std::string pgDdl = R"SQL(
CREATE OR REPLACE PROCEDURE sp_pg_ddl()
AS $$
BEGIN
  CREATE TABLE scratch_t(id INT);
END;
$$ LANGUAGE plpgsql;
)SQL";
  const auto myOut = convertProceduralViaRvsdg(prof(Dialect::PostgreSQL), prof(Dialect::MySQL), pgDdl);
  assert(myOut.ok);
  assert(hasAudit(myOut.audits, "rvsdg.implicit_commit_risk"));
}

void testGotoStructurization() {
  // 1. Forward GOTO -> Gamma skip (no state machine, zero raw GOTO).
  const std::string fwdGoto = R"SQL(
CREATE OR REPLACE PROCEDURE sp_fwd_goto(p_skip IN NUMBER) IS
  v_x NUMBER := 0;
BEGIN
  IF p_skip = 1 THEN
    GOTO done_lbl;
  END IF;
  v_x := 42;
  <<done_lbl>>
  INSERT INTO out_t(v) VALUES (v_x);
END;
/
)SQL";
  const auto gFwd = buildProceduralRvsdg(prof(Dialect::Oracle), fwdGoto);
  assert(gFwd.hadGoto);
  assert(!gFwd.usedStateMachine);
  assert(hasNodeKind(gFwd, RvsdgNodeKind::Gamma));
  assert(hasAudit(gFwd.audits, "rvsdg.goto_structured"));

  const auto fwdPg = emitProceduralRvsdg(gFwd, prof(Dialect::PostgreSQL));
  const auto fwdMy = emitProceduralRvsdg(gFwd, prof(Dialect::MySQL));
  assert(fwdPg.ok && !containsGotoWord(fwdPg.sql));
  assert(fwdMy.ok && !containsGotoWord(fwdMy.sql));

  // 2. Backward GOTO -> Theta loop (no state machine, zero raw GOTO).
  const std::string bwdGoto = R"SQL(
CREATE OR REPLACE PROCEDURE sp_bwd_goto(p_n IN NUMBER) IS
  v_i NUMBER := 0;
BEGIN
  <<again>>
  v_i := v_i + 1;
  IF v_i < p_n THEN
    GOTO again;
  END IF;
  INSERT INTO out_t(v) VALUES (v_i);
END;
/
)SQL";
  const auto gBwd = buildProceduralRvsdg(prof(Dialect::Oracle), bwdGoto);
  assert(gBwd.hadGoto);
  assert(!gBwd.usedStateMachine);
  assert(hasNodeKind(gBwd, RvsdgNodeKind::Theta));
  assert(hasAudit(gBwd.audits, "rvsdg.goto_structured"));

  const auto bwdPg = emitProceduralRvsdg(gBwd, prof(Dialect::PostgreSQL));
  const auto bwdMy = emitProceduralRvsdg(gBwd, prof(Dialect::MySQL));
  assert(bwdPg.ok && !containsGotoWord(bwdPg.sql));
  assert(bwdMy.ok && !containsGotoWord(bwdMy.sql));
  assert(bwdPg.sql.find("v_rvsdg_again") != std::string::npos);

  // 3. Irreducible multi-label GOTO -> GotoStateMachine (zero raw GOTO).
  const std::string irrGoto = R"SQL(
CREATE OR REPLACE PROCEDURE sp_irr_goto(p_flag IN NUMBER) IS
  v_x NUMBER := 0;
BEGIN
  IF p_flag = 1 THEN
    GOTO lbl_b;
  END IF;
  <<lbl_a>>
  v_x := v_x + 1;
  IF v_x < 3 THEN
    GOTO lbl_b;
  END IF;
  GOTO lbl_end;
  <<lbl_b>>
  v_x := v_x + 2;
  IF v_x < 5 THEN
    GOTO lbl_a;
  END IF;
  <<lbl_end>>
  INSERT INTO out_t(v) VALUES (v_x);
END;
/
)SQL";
  const auto gIrr = buildProceduralRvsdg(prof(Dialect::Oracle), irrGoto);
  assert(gIrr.hadGoto);
  assert(gIrr.usedStateMachine);
  assert(hasNodeKind(gIrr, RvsdgNodeKind::GotoStateMachine));
  assert(hasAudit(gIrr.audits, "rvsdg.goto_structured"));

  const auto irrPg = emitProceduralRvsdg(gIrr, prof(Dialect::PostgreSQL));
  const auto irrMy = emitProceduralRvsdg(gIrr, prof(Dialect::MySQL));
  const auto irrTs = emitProceduralRvsdg(gIrr, prof(Dialect::SQLServer));
  assert(irrPg.ok && !containsGotoWord(irrPg.sql));
  assert(irrMy.ok && !containsGotoWord(irrMy.sql));
  assert(irrTs.ok && !containsGotoWord(irrTs.sql));
  assert(irrPg.sql.find("v_rvsdg_state") != std::string::npos);
  assert(irrMy.sql.find("v_rvsdg_state") != std::string::npos);
  assert(irrTs.sql.find("@v_rvsdg_state") != std::string::npos);
}

} // namespace

int main() {
  testFiveDialectConversions();
  testNestedExceptionCatchHandler();
  testCursorLoopAndLeakDetection();
  testTxAndImplicitCommitAndSessionEdges();
  testGotoStructurization();
  std::cout << "PASS procedural_rvsdg_test\n";
  return 0;
}
