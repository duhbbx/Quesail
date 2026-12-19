#include <QtTest>
#include <QUuid>
#include <QString>
#include <QStringList>
#include <cstdlib>
#include <string>
#include "quesail/database.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"

// Live multi-DB procedural round-trip regression suite.
// - SQLite in-memory tests ALWAYS run (no external server needed).
// - PostgreSQL, MySQL, and Dameng tests are env-gated and skip cleanly when
//   disposable server credentials/endpoints or drivers are unavailable.
// - Passwords are NEVER hardcoded, persisted, or logged.
class SqlLiveProceduralRegressionTest : public QObject {
  Q_OBJECT

  static QString uniqueTag() {
    return QUuid::createUuid().toString(QUuid::Id128).left(10).toLower();
  }

  static bool readPortEnv(const char *name, int &portOut) {
    bool ok = false;
    const int port = qEnvironmentVariableIntValue(name, &ok);
    if (!ok || port <= 0 || port > 65535) return false;
    portOut = port;
    return true;
  }

  static quesail::sql::compiler::ConversionOptions portableOpts(
      quesail::sql::compiler::SqlExtension srcExt = quesail::sql::compiler::SqlExtension::None,
      quesail::sql::compiler::SqlExtension dstExt = quesail::sql::compiler::SqlExtension::None) {
    using namespace quesail::sql::compiler;
    ConversionOptions opts;
    opts.mode = ConversionMode::Portable;
    opts.language.extension = srcExt;
    if (dstExt != SqlExtension::None) {
      opts.targetLanguage = LanguageOptions{};
      opts.targetLanguage->extension = dstExt;
    }
    return opts;
  }

  static quesail::QueryResult execOrFail(quesail::Database &db,
                                         const QString &sql,
                                         const quesail::Cancellation &token) {
    auto res = db.execute(sql, {}, token);
    if (!res.error.isEmpty()) {
      throw std::runtime_error(res.error.toStdString());
    }
    return res;
  }

  static void execScriptOrFail(quesail::Database &db,
                               const QString &script,
                               quesail::sql::Dialect dialect,
                               const quesail::Cancellation &token) {
    const std::string utf8 = script.toStdString();
    for (const auto &span : quesail::sql::splitStatements(utf8, dialect)) {
      const auto stmt = quesail::sql::statementSource(utf8, span, dialect);
      const QString qStmt = QString::fromUtf8(stmt.data(), static_cast<int>(stmt.size())).trimmed();
      if (qStmt.isEmpty()) continue;
      execOrFail(db, qStmt, token);
    }
  }

  static quesail::ConnectionProfile buildEnvProfile(quesail::DatabaseKind kind,
                                                    const char *hostVar,
                                                    const char *portVar,
                                                    const char *dbVar,
                                                    const char *userVar,
                                                    const char *passVar,
                                                    const QString &defaultHost,
                                                    const QString &defaultDb,
                                                    const QString &defaultUser,
                                                    bool &configuredOut) {
    configuredOut = false;
    int port = 0;
    if (!readPortEnv(portVar, port)) return {};
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("owned-live-proc-") + uniqueTag();
    p.name = QStringLiteral("Owned disposable live procedural test");
    p.driver = kind;
    p.host = qEnvironmentVariable(hostVar, defaultHost);
    p.port = port;
    p.database = qEnvironmentVariable(dbVar, defaultDb);
    p.user = qEnvironmentVariable(userVar, defaultUser);
    p.tls = false;
    p.advanced.connectTimeout = 5;
    p.advanced.readTimeout = 15;
    const QString envPass = qEnvironmentVariable(passVar);
    p.savePassword = false;
    if (!envPass.isEmpty()) {
      p.password = envPass;
      p.credentialSource = quesail::CredentialSource::Prompt;
    } else {
      p.credentialSource = quesail::CredentialSource::Passwordless;
    }
    configuredOut = true;
    return p;
  }

private slots:
  void sqliteInMemoryTriggerAndSavepointRoundTrip() {
    using namespace quesail;
    if (!availableDrivers().contains(DatabaseKind::SQLite)) {
      QSKIP("SQLite driver not compiled");
    }
    ConnectionProfile profile;
    profile.id = QStringLiteral("owned-sqlite-proc-") + uniqueTag();
    profile.name = QStringLiteral("In-memory SQLite procedural regression");
    profile.driver = DatabaseKind::SQLite;
    profile.database = QStringLiteral(":memory:");

    try {
      auto db = connectDatabase(profile);
      const auto token = cancellation();

      // Convert base DDL from Oracle/Dameng -> SQLite
      const std::string oraTableDdl = R"SQL(
CREATE TABLE proc_items (
  id NUMBER(10,0) NOT NULL PRIMARY KEY,
  qty NUMBER(10,0) NOT NULL,
  note VARCHAR2(64)
);
CREATE TABLE proc_audit (
  item_id NUMBER(10,0) NOT NULL,
  action_kind VARCHAR2(16) NOT NULL,
  new_qty NUMBER(10,0) NOT NULL
);
)SQL";
      const auto sqliteDdl = sql::compiler::convertSql(
          sql::compiler::Dialect::Oracle,
          sql::compiler::Dialect::SQLite,
          oraTableDdl,
          portableOpts(sql::compiler::SqlExtension::Dameng));
      QVERIFY2(sqliteDdl.ok(), sqliteDdl.diagnostics.empty()
                                   ? "Oracle/Dameng -> SQLite DDL conversion failed"
                                   : sqliteDdl.diagnostics.front().message.c_str());
      execScriptOrFail(*db, QString::fromStdString(sqliteDdl.sql), sql::Dialect::SQLite, token);

      // Install SQLite row triggers verifying INSERT/UPDATE audit semantics
      const auto execDefOrFail = [&](const QString &ddl) {
        const auto res = db->executeDefinition(ddl, {}, token);
        if (!res.error.isEmpty()) throw std::runtime_error(res.error.toStdString());
      };
      execDefOrFail(QStringLiteral(
          "CREATE TRIGGER trg_items_ins AFTER INSERT ON proc_items "
          "BEGIN "
          "  INSERT INTO proc_audit(item_id, action_kind, new_qty) "
          "  VALUES (NEW.id, 'INSERT', NEW.qty); "
          "END"));
      execDefOrFail(QStringLiteral(
          "CREATE TRIGGER trg_items_upd AFTER UPDATE ON proc_items "
          "BEGIN "
          "  INSERT INTO proc_audit(item_id, action_kind, new_qty) "
          "  VALUES (NEW.id, 'UPDATE', NEW.qty); "
          "END"));

      // Verify SAVEPOINT / ROLLBACK TO SAVEPOINT / RELEASE SAVEPOINT boundary semantics
      execOrFail(*db, QStringLiteral("BEGIN"), token);
      execOrFail(*db, QStringLiteral("INSERT INTO proc_items(id, qty, note) VALUES (1, 10, 'kept')"), token);
      execOrFail(*db, QStringLiteral("SAVEPOINT sp_before_bad"), token);
      execOrFail(*db, QStringLiteral("INSERT INTO proc_items(id, qty, note) VALUES (2, 99, 'rolled_back')"), token);
      execOrFail(*db, QStringLiteral("UPDATE proc_items SET qty = 25 WHERE id = 1"), token);
      execOrFail(*db, QStringLiteral("ROLLBACK TO SAVEPOINT sp_before_bad"), token);
      execOrFail(*db, QStringLiteral("RELEASE SAVEPOINT sp_before_bad"), token);
      execOrFail(*db, QStringLiteral("COMMIT"), token);

      const auto items = execOrFail(*db, QStringLiteral("SELECT id, qty, note FROM proc_items ORDER BY id"), token);
      QCOMPARE(items.rows.size(), 1);
      QCOMPARE(items.rows.at(0).at(0).toInt(), 1);
      QCOMPARE(items.rows.at(0).at(1).toInt(), 10);
      QCOMPARE(items.rows.at(0).at(2).toString(), QStringLiteral("kept"));

      const auto audit = execOrFail(*db, QStringLiteral("SELECT item_id, action_kind, new_qty FROM proc_audit"), token);
      QCOMPARE(audit.rows.size(), 1);
      QCOMPARE(audit.rows.at(0).at(0).toInt(), 1);
      QCOMPARE(audit.rows.at(0).at(1).toString(), QStringLiteral("INSERT"));
      QCOMPARE(audit.rows.at(0).at(2).toInt(), 10);

      // Verify committed UPDATE fires UPDATE trigger cleanly
      execOrFail(*db, QStringLiteral("UPDATE proc_items SET qty = 42 WHERE id = 1"), token);
      const auto auditAfter = execOrFail(
          *db, QStringLiteral("SELECT action_kind, new_qty FROM proc_audit ORDER BY rowid"), token);
      QCOMPARE(auditAfter.rows.size(), 2);
      QCOMPARE(auditAfter.rows.at(1).at(0).toString(), QStringLiteral("UPDATE"));
      QCOMPARE(auditAfter.rows.at(1).at(1).toInt(), 42);
    } catch (const std::exception &e) {
      QFAIL(e.what());
    }
  }

  void postgresLiveProceduralRoundTrip() {
    using namespace quesail;
    if (!availableDrivers().contains(DatabaseKind::PostgreSQL)) {
      QSKIP("libpq driver not compiled");
    }
    bool configured = false;
    auto profile = buildEnvProfile(DatabaseKind::PostgreSQL,
                                   "QUESAIL_TEST_PG_HOST",
                                   "QUESAIL_TEST_PG_PROC_PORT",
                                   "QUESAIL_TEST_PG_DB",
                                   "QUESAIL_TEST_PG_USER",
                                   "QUESAIL_TEST_PG_PASSWORD",
                                   QStringLiteral("127.0.0.1"),
                                   QStringLiteral("postgres"),
                                   QStringLiteral("postgres"),
                                   configured);
    if (!configured) {
      QSKIP("Set QUESAIL_TEST_PG_PROC_PORT (and optional HOST/DB/USER/PASSWORD) for live PG procedural regression");
    }

    const QString schema = QStringLiteral("q_proc_reg_") + uniqueTag();
    const auto token = cancellation();
    try {
      auto db = connectDatabase(profile);
      execOrFail(*db, QStringLiteral("CREATE SCHEMA %1").arg(schema), token);
      execOrFail(*db, QStringLiteral("SET search_path TO %1").arg(schema), token);
      execOrFail(*db, QStringLiteral("CREATE TABLE orders(id INT PRIMARY KEY, amount INT NOT NULL)"), token);
      execOrFail(*db, QStringLiteral("CREATE TABLE order_audit(order_id INT NOT NULL, op TEXT NOT NULL, amt INT NOT NULL)"), token);
      execOrFail(*db, QStringLiteral("INSERT INTO orders VALUES (1, 10), (2, 20), (3, 30)"), token);

      // 1) Oracle trigger with :NEW/:OLD and INSERTING/UPDATING/DELETING -> PostgreSQL
      const std::string oraTrg = R"SQL(
CREATE OR REPLACE TRIGGER trg_orders_audit
AFTER INSERT OR UPDATE OR DELETE ON orders
FOR EACH ROW
BEGIN
  IF INSERTING THEN
    INSERT INTO order_audit(order_id, op, amt) VALUES (:NEW.id, 'INSERT', :NEW.amount);
  ELSIF UPDATING THEN
    INSERT INTO order_audit(order_id, op, amt) VALUES (:NEW.id, 'UPDATE', :NEW.amount);
  ELSIF DELETING THEN
    INSERT INTO order_audit(order_id, op, amt) VALUES (:OLD.id, 'DELETE', :OLD.amount);
  END IF;
END;
)SQL";
      const auto pgTrg = sql::compiler::convertSql(
          sql::compiler::Dialect::Oracle, sql::compiler::Dialect::PostgreSQL, oraTrg, portableOpts());
      QVERIFY2(pgTrg.ok(), "Oracle trigger -> PG conversion failed");
      execOrFail(*db, QString::fromStdString(pgTrg.sql), token);

      execOrFail(*db, QStringLiteral("INSERT INTO orders VALUES (4, 40)"), token);
      execOrFail(*db, QStringLiteral("UPDATE orders SET amount = 45 WHERE id = 4"), token);
      execOrFail(*db, QStringLiteral("DELETE FROM orders WHERE id = 4"), token);
      const auto auditRows = execOrFail(
          *db, QStringLiteral("SELECT op, amt FROM order_audit ORDER BY op, amt"), token);
      QCOMPARE(auditRows.rows.size(), 3);

      // 2) Oracle function with cursor FOR loop + EXCEPTION WHEN -> PostgreSQL
      const std::string oraFn = R"SQL(
CREATE OR REPLACE FUNCTION fn_sum_above(p_min IN NUMBER) RETURN NUMBER IS
  v_total NUMBER := 0;
BEGIN
  FOR rec IN (SELECT amount FROM orders WHERE amount >= p_min) LOOP
    v_total := v_total + rec.amount;
  END LOOP;
  RETURN v_total;
EXCEPTION
  WHEN ZERO_DIVIDE THEN
    RETURN -1;
END;
)SQL";
      const auto pgFn = sql::compiler::convertSql(
          sql::compiler::Dialect::Oracle, sql::compiler::Dialect::PostgreSQL, oraFn, portableOpts());
      QVERIFY2(pgFn.ok(), "Oracle function -> PG conversion failed");
      execOrFail(*db, QString::fromStdString(pgFn.sql), token);

      const auto sumRes = execOrFail(*db, QStringLiteral("SELECT fn_sum_above(20)"), token);
      QCOMPARE(sumRes.rows.value(0).value(0).toInt(), 50);

      // 3) Stateless Oracle PACKAGE BODY -> PostgreSQL schema-scoped function
      const std::string oraPkg = R"SQL(
CREATE OR REPLACE PACKAGE BODY math_pkg IS
  FUNCTION add_ten(p_x IN NUMBER) RETURN NUMBER IS
  BEGIN
    RETURN p_x + 10;
  END add_ten;
END math_pkg;
)SQL";
      const auto pgPkg = sql::compiler::convertSql(
          sql::compiler::Dialect::Oracle, sql::compiler::Dialect::PostgreSQL, oraPkg, portableOpts());
      QVERIFY2(pgPkg.ok(), "Oracle package body -> PG conversion failed");
      execOrFail(*db, QString::fromStdString(pgPkg.sql), token);
      const auto pkgRes = execOrFail(*db, QStringLiteral("SELECT math_pkg__add_ten(32)"), token);
      QCOMPARE(pkgRes.rows.value(0).value(0).toInt(), 42);

      // 4) Explicit cursor + %NOTFOUND round-trip
      const std::string oraExplicitCur = R"SQL(
CREATE OR REPLACE FUNCTION fn_cur_total RETURN NUMBER IS
  CURSOR c_ord IS SELECT amount FROM orders;
  v_amt NUMBER := 0;
  v_sum NUMBER := 0;
BEGIN
  OPEN c_ord;
  LOOP
    FETCH c_ord INTO v_amt;
    EXIT WHEN c_ord%NOTFOUND;
    v_sum := v_sum + v_amt;
  END LOOP;
  CLOSE c_ord;
  RETURN v_sum;
END;
)SQL";
      const auto pgCur = sql::compiler::convertSql(
          sql::compiler::Dialect::Oracle, sql::compiler::Dialect::PostgreSQL, oraExplicitCur, portableOpts());
      QVERIFY2(pgCur.ok(), "Oracle explicit cursor -> PG conversion failed");
      execOrFail(*db, QString::fromStdString(pgCur.sql), token);
      const auto curSum = execOrFail(*db, QStringLiteral("SELECT fn_cur_total()"), token);
      QCOMPARE(curSum.rows.value(0).value(0).toInt(), 60);

      execOrFail(*db, QStringLiteral("DROP SCHEMA %1 CASCADE").arg(schema), token);
    } catch (const std::exception &e) {
      try {
        auto db = connectDatabase(profile);
        (void)db->execute(QStringLiteral("DROP SCHEMA IF EXISTS %1 CASCADE").arg(schema), {}, token);
      } catch (...) {
      }
      QFAIL(e.what());
    }
  }

  void mysqlLiveProceduralRoundTrip() {
    using namespace quesail;
    if (!availableDrivers().contains(DatabaseKind::MySQL)) {
      QSKIP("MySQL driver not compiled");
    }
    bool configured = false;
    auto profile = buildEnvProfile(DatabaseKind::MySQL,
                                   "QUESAIL_TEST_MYSQL_HOST",
                                   "QUESAIL_TEST_MYSQL_PROC_PORT",
                                   "QUESAIL_TEST_MYSQL_DB",
                                   "QUESAIL_TEST_MYSQL_USER",
                                   "QUESAIL_TEST_MYSQL_PASSWORD",
                                   QStringLiteral("127.0.0.1"),
                                   QStringLiteral("mysql"),
                                   QStringLiteral("root"),
                                   configured);
    if (!configured) {
      QSKIP("Set QUESAIL_TEST_MYSQL_PROC_PORT (and optional HOST/DB/USER/PASSWORD) for live MySQL procedural regression");
    }

    const QString dbName = QStringLiteral("q_proc_reg_") + uniqueTag();
    const auto token = cancellation();
    try {
      auto db = connectDatabase(profile);
      execOrFail(*db, QStringLiteral("CREATE DATABASE %1").arg(dbName), token);
      execOrFail(*db, QStringLiteral("USE %1").arg(dbName), token);
      execOrFail(*db, QStringLiteral("CREATE TABLE orders(id INT PRIMARY KEY, amount INT NOT NULL) ENGINE=InnoDB"), token);
      execOrFail(*db, QStringLiteral("INSERT INTO orders VALUES (1, 15), (2, 25)"), token);
      execOrFail(*db, QStringLiteral("CREATE TABLE totals(v INT NOT NULL) ENGINE=InnoDB"), token);

      // Oracle explicit cursor + %NOTFOUND -> MySQL stored procedure (var -> cursor -> CONTINUE HANDLER ordering)
      const std::string oraCurProc = R"SQL(
CREATE OR REPLACE PROCEDURE sp_cur_sum IS
  CURSOR c_ord IS SELECT amount FROM orders;
  v_amt NUMBER := 0;
  v_sum NUMBER := 0;
BEGIN
  OPEN c_ord;
  LOOP
    FETCH c_ord INTO v_amt;
    EXIT WHEN c_ord%NOTFOUND;
    v_sum := v_sum + v_amt;
  END LOOP;
  CLOSE c_ord;
  INSERT INTO totals(v) VALUES (v_sum);
END;
)SQL";
      const auto myProc = sql::compiler::convertSql(
          sql::compiler::Dialect::Oracle, sql::compiler::Dialect::MySQL, oraCurProc, portableOpts());
      QVERIFY2(myProc.ok(), "Oracle cursor proc -> MySQL conversion failed");
      execOrFail(*db, QString::fromStdString(myProc.sql), token);
      execOrFail(*db, QStringLiteral("CALL sp_cur_sum()"), token);
      const auto totalRes = execOrFail(*db, QStringLiteral("SELECT v FROM totals"), token);
      QCOMPARE(totalRes.rows.value(0).value(0).toInt(), 40);

      // SAVEPOINT / ROLLBACK TO SAVEPOINT round-trip
      execOrFail(*db, QStringLiteral("START TRANSACTION"), token);
      execOrFail(*db, QStringLiteral("INSERT INTO orders VALUES (3, 100)"), token);
      execOrFail(*db, QStringLiteral("SAVEPOINT sp_x"), token);
      execOrFail(*db, QStringLiteral("INSERT INTO orders VALUES (4, 999)"), token);
      execOrFail(*db, QStringLiteral("ROLLBACK TO SAVEPOINT sp_x"), token);
      execOrFail(*db, QStringLiteral("COMMIT"), token);
      const auto cntRes = execOrFail(*db, QStringLiteral("SELECT COUNT(*) FROM orders"), token);
      QCOMPARE(cntRes.rows.value(0).value(0).toInt(), 3);

      execOrFail(*db, QStringLiteral("DROP DATABASE %1").arg(dbName), token);
    } catch (const std::exception &e) {
      try {
        auto db = connectDatabase(profile);
        (void)db->execute(QStringLiteral("DROP DATABASE IF EXISTS %1").arg(dbName), {}, token);
      } catch (...) {
      }
      QFAIL(e.what());
    }
  }

  void damengLiveProceduralRoundTrip() {
    using namespace quesail;
    if (!availableDrivers().contains(DatabaseKind::Dameng)) {
      QSKIP("Dameng driver not compiled");
    }
    bool configured = false;
    auto profile = buildEnvProfile(DatabaseKind::Dameng,
                                   "QUESAIL_TEST_DM_HOST",
                                   "QUESAIL_TEST_DM_PROC_PORT",
                                   "QUESAIL_TEST_DM_DB",
                                   "QUESAIL_TEST_DM_USER",
                                   "QUESAIL_TEST_DM_PASSWORD",
                                   QStringLiteral("127.0.0.1"),
                                   QStringLiteral("DAMENG"),
                                   QStringLiteral("SYSDBA"),
                                   configured);
    if (!configured) {
      QSKIP("Set QUESAIL_TEST_DM_PROC_PORT (and optional HOST/DB/USER/PASSWORD) for live Dameng procedural regression");
    }

    const QString fnName = QStringLiteral("Q_FN_") + uniqueTag().toUpper();
    const auto token = cancellation();
    try {
      auto db = connectDatabase(profile);
      const std::string pgFn =
          "CREATE OR REPLACE FUNCTION " + fnName.toStdString() + "(p_x INT) RETURNS INT AS $$\n"
          "DECLARE\n"
          "  v_res INT := 0;\n"
          "BEGIN\n"
          "  v_res := p_x * 2;\n"
          "  RETURN v_res;\n"
          "END;\n"
          "$$ LANGUAGE plpgsql;";
      const auto dmFn = sql::compiler::convertSql(
          sql::compiler::Dialect::PostgreSQL,
          sql::compiler::Dialect::Oracle,
          pgFn,
          portableOpts(sql::compiler::SqlExtension::None, sql::compiler::SqlExtension::Dameng));
      QVERIFY2(dmFn.ok(), "PG function -> Dameng conversion failed");
      QString dmSql = QString::fromStdString(dmFn.sql).trimmed();
      if (dmSql.endsWith(QStringLiteral("\n/"))) dmSql.chop(2);
      execOrFail(*db, dmSql.trimmed(), token);

      const auto res = execOrFail(*db, QStringLiteral("SELECT %1(21) FROM DUAL").arg(fnName), token);
      QCOMPARE(res.rows.value(0).value(0).toInt(), 42);

      execOrFail(*db, QStringLiteral("DROP FUNCTION %1").arg(fnName), token);
    } catch (const std::exception &e) {
      try {
        auto db = connectDatabase(profile);
        (void)db->execute(QStringLiteral("DROP FUNCTION %1").arg(fnName), {}, token);
      } catch (...) {
      }
      QFAIL(e.what());
    }
  }
};

QTEST_GUILESS_MAIN(SqlLiveProceduralRegressionTest)
#include "sql_live_procedural_regression_test.moc"
