// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/ops_script_runner.hpp"
#include "quesail/routine_test_profiler.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

class OpsScriptAndRoutineProfilerTest final : public QObject {
    Q_OBJECT
private slots:
    void oracleIncludesCycleAndDepthGuard();
    void oracleDefineSetDefineAndSubstitution();
    void oracleSpoolPromptExecAndSlash();
    void postgresIncludesVarsMetaAndCopyParsing();
    void mysqlDelimiterAndSource();
    void liveSqliteSpoolAndCopyRoundTrip();
    void routineParameterExtractionAndTestBlock();
    void routinePresetJsonRoundTripNoPassword();
    void dbmsProfilerAndPostgresDeltaAndExports();
};

void OpsScriptAndRoutineProfilerTest::oracleIncludesCycleAndDepthGuard() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QDir root(dir.path());
    QVERIFY(root.mkpath(QStringLiteral("sub")));

    const QString leafPath = root.filePath(QStringLiteral("sub/leaf.sql"));
    {
        QFile f(leafPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("PROMPT from leaf\nSELECT 1 FROM dual;\n");
    }
    const QString midPath = root.filePath(QStringLiteral("sub/mid.sql"));
    {
        QFile f(midPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("@@leaf.sql\n");
    }

    OpsScriptOptions opts;
    opts.dialect = OpsScriptDialect::OracleSqlPlus;
    opts.baseDir = dir.path();
    const OpsScriptPlan plan = planOpsScript(QStringLiteral("@sub/mid.sql\n"), opts);
    QVERIFY2(plan.ok, qPrintable(plan.errors.join(QStringLiteral("; "))));
    QVERIFY(!plan.includeTree.isEmpty());
    bool foundPrompt = false;
    bool foundSelect = false;
    for (const auto &st : plan.steps) {
        if (st.kind == OpsScriptStepKind::Prompt && st.message.contains(QStringLiteral("from leaf")))
            foundPrompt = true;
        if (st.kind == OpsScriptStepKind::Sql && st.sql.contains(QStringLiteral("SELECT 1")))
            foundSelect = true;
    }
    QVERIFY(foundPrompt);
    QVERIFY(foundSelect);

    // Cycle detection
    const QString cycA = root.filePath(QStringLiteral("a.sql"));
    const QString cycB = root.filePath(QStringLiteral("b.sql"));
    {
        QFile fa(cycA);
        QVERIFY(fa.open(QIODevice::WriteOnly | QIODevice::Text));
        fa.write("@b.sql\n");
        QFile fb(cycB);
        QVERIFY(fb.open(QIODevice::WriteOnly | QIODevice::Text));
        fb.write("@a.sql\n");
    }
    opts.rootFilePath = cycA;
    const OpsScriptPlan cycPlan = planOpsScript(QStringLiteral("@b.sql\n"), opts);
    QVERIFY(!cycPlan.ok);
    QVERIFY(cycPlan.errors.join(QLatin1Char(' ')).contains(QStringLiteral("循环包含")));

    // Max depth guard
    QString prev = root.filePath(QStringLiteral("depth_0.sql"));
    for (int i = 0; i < 6; ++i) {
        const QString next = root.filePath(QStringLiteral("depth_%1.sql").arg(i + 1));
        QFile f(prev);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write(QStringLiteral("@depth_%1.sql\n").arg(i + 1).toUtf8());
        prev = next;
    }
    {
        QFile f(prev);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("SELECT 42 FROM dual;\n");
    }
    OpsScriptOptions depthOpts;
    depthOpts.dialect = OpsScriptDialect::OracleSqlPlus;
    depthOpts.baseDir = dir.path();
    depthOpts.maxIncludeDepth = 3;
    const OpsScriptPlan depthPlan = planOpsScript(QStringLiteral("@depth_0.sql\n"), depthOpts);
    QVERIFY(!depthPlan.ok);
    QVERIFY(depthPlan.errors.join(QLatin1Char(' ')).contains(QStringLiteral("最大深度")));
}

void OpsScriptAndRoutineProfilerTest::oracleDefineSetDefineAndSubstitution() {
    const QString script = QStringLiteral(
        "REM header comment\n"
        "DEFINE tbl = employees\n"
        "DEFINE schema = hr\n"
        "SELECT * FROM &schema.&tbl WHERE status = '&&st';\n"
        "UNDEFINE tbl\n"
        "SET DEFINE OFF\n"
        "SELECT 'a&b' FROM dual;\n"
        "SET DEFINE #\n"
        "DEFINE code = X1\n"
        "SELECT '#code' FROM dual;\n");

    const QStringList discovered = extractSubstitutionVariables(
        QStringLiteral("SELECT * FROM &schema.&tbl -- &ignored\n WHERE x = '&&st' /* &block_ign */"),
        OpsScriptDialect::OracleSqlPlus);
    QVERIFY(discovered.contains(QStringLiteral("schema")));
    QVERIFY(discovered.contains(QStringLiteral("tbl")));
    QVERIFY(discovered.contains(QStringLiteral("st")));
    QVERIFY(!discovered.contains(QStringLiteral("ignored")));
    QVERIFY(!discovered.contains(QStringLiteral("block_ign")));

    OpsScriptOptions opts;
    opts.dialect = OpsScriptDialect::OracleSqlPlus;
    const OpsScriptPlan plan = planOpsScript(script, opts);
    QVERIFY(plan.ok);

    QStringList sqls;
    for (const auto &st : plan.steps) {
        if (st.kind == OpsScriptStepKind::Sql)
            sqls.append(st.sql);
    }
    QCOMPARE(sqls.size(), 3);
    QVERIFY(sqls.at(0).contains(QStringLiteral("hremployees")));
    QVERIFY(sqls.at(1).contains(QStringLiteral("'a&b'")));
    QVERIFY(sqls.at(2).contains(QStringLiteral("'X1'")));
}

void OpsScriptAndRoutineProfilerTest::oracleSpoolPromptExecAndSlash() {
    const QString script = QStringLiteral(
        "SPOOL /tmp/out.log APPEND\n"
        "PROMPT Starting deploy\n"
        "VARIABLE rc NUMBER\n"
        "EXEC pkg_admin.rebuild_all(1);\n"
        "BEGIN\n"
        "  NULL;\n"
        "END;\n"
        "/\n"
        "SPOOL OFF\n");

    OpsScriptOptions opts;
    opts.dialect = OpsScriptDialect::OracleSqlPlus;
    const OpsScriptPlan plan = planOpsScript(script, opts);
    QVERIFY(plan.ok);

    bool hasSpoolStart = false, hasSpoolOff = false, hasPrompt = false, hasVar = false, hasExec = false, hasPlSql = false;
    for (const auto &st : plan.steps) {
        if (st.kind == OpsScriptStepKind::SpoolStart && st.append) hasSpoolStart = true;
        if (st.kind == OpsScriptStepKind::SpoolOff) hasSpoolOff = true;
        if (st.kind == OpsScriptStepKind::Prompt && st.message == QStringLiteral("Starting deploy")) hasPrompt = true;
        if (st.kind == OpsScriptStepKind::Variable && st.key == QStringLiteral("rc")) hasVar = true;
        if (st.kind == OpsScriptStepKind::Exec && st.sql == QStringLiteral("BEGIN pkg_admin.rebuild_all(1); END;")) hasExec = true;
        if (st.kind == OpsScriptStepKind::PlSqlBlock && st.sql.contains(QStringLiteral("BEGIN"))) hasPlSql = true;
    }
    QVERIFY(hasSpoolStart);
    QVERIFY(hasSpoolOff);
    QVERIFY(hasPrompt);
    QVERIFY(hasVar);
    QVERIFY(hasExec);
    QVERIFY(hasPlSql);
}

void OpsScriptAndRoutineProfilerTest::postgresIncludesVarsMetaAndCopyParsing() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString subPath = QDir(dir.path()).filePath(QStringLiteral("sub.sql"));
    {
        QFile f(subPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write("SELECT :tbl_id::int, :'val', :\"col\";\n");
    }

    const QString varsSrc = QStringLiteral("SELECT :id::int, :'name', :\"col\" FROM t WHERE x = 'not :a_var';");
    const QStringList vars = extractSubstitutionVariables(varsSrc, OpsScriptDialect::PostgresPsql);
    QVERIFY(vars.contains(QStringLiteral("id")));
    QVERIFY(vars.contains(QStringLiteral("name")));
    QVERIFY(vars.contains(QStringLiteral("col")));
    QVERIFY(!vars.contains(QStringLiteral("int")));
    QVERIFY(!vars.contains(QStringLiteral("a_var")));

    const QString script = QStringLiteral(
        "\\set tbl_id 7\n"
        "\\set val O'Reilly\n"
        "\\set col user_name\n"
        "\\timing on\n"
        "\\ir sub.sql\n"
        "\\dt public.orders*\n"
        "\\d public.orders\n"
        "\\dn\n"
        "\\df calc*\n"
        "\\copy public.orders (id, name) TO 'orders.csv' WITH (FORMAT csv, HEADER true, DELIMITER ',')\n");

    OpsScriptOptions opts;
    opts.dialect = OpsScriptDialect::PostgresPsql;
    opts.baseDir = dir.path();
    const OpsScriptPlan plan = planOpsScript(script, opts);
    QVERIFY2(plan.ok, qPrintable(plan.errors.join(QStringLiteral("; "))));

    bool hasSubst = false, hasDt = false, hasD = false, hasDn = false, hasDf = false, hasCopy = false;
    for (const auto &st : plan.steps) {
        if (st.kind == OpsScriptStepKind::Sql &&
            st.sql.contains(QStringLiteral("7::int")) &&
            st.sql.contains(QStringLiteral("'O''Reilly'")) &&
            st.sql.contains(QStringLiteral("\"user_name\""))) {
            hasSubst = true;
        }
        if (st.kind == OpsScriptStepKind::MetaCommand && st.rawText.startsWith(QStringLiteral("\\dt"))) {
            hasDt = st.sql.contains(QStringLiteral("pg_catalog.pg_class"));
        }
        if (st.kind == OpsScriptStepKind::MetaCommand && st.rawText.startsWith(QStringLiteral("\\d "))) {
            hasD = st.sql.contains(QStringLiteral("pg_catalog.pg_attribute"));
        }
        if (st.kind == OpsScriptStepKind::MetaCommand && st.rawText.startsWith(QStringLiteral("\\dn"))) {
            hasDn = st.sql.contains(QStringLiteral("pg_catalog.pg_namespace"));
        }
        if (st.kind == OpsScriptStepKind::MetaCommand && st.rawText.startsWith(QStringLiteral("\\df"))) {
            hasDf = st.sql.contains(QStringLiteral("pg_catalog.pg_proc"));
        }
        if (st.kind == OpsScriptStepKind::Copy && st.copy.has_value()) {
            hasCopy = !st.copy->isFrom && st.copy->header && st.copy->delimiter == QLatin1Char(',') &&
                      st.copy->columns.size() == 2 && st.copy->format == QStringLiteral("csv");
        }
    }
    QVERIFY(hasSubst);
    QVERIFY(hasDt);
    QVERIFY(hasD);
    QVERIFY(hasDn);
    QVERIFY(hasDf);
    QVERIFY(hasCopy);
}

void OpsScriptAndRoutineProfilerTest::mysqlDelimiterAndSource() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString incPath = QDir(dir.path()).filePath(QStringLiteral("proc.sql"));
    {
        QFile f(incPath);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
        f.write(
            "DELIMITER $$\n"
            "CREATE PROCEDURE p_test()\n"
            "BEGIN\n"
            "  INSERT INTO t VALUES (1);\n"
            "  INSERT INTO t VALUES (2);\n"
            "END$$\n"
            "DELIMITER ;\n");
    }

    const QString mainScript = QStringLiteral(
        "USE demo_db;\n"
        "SOURCE proc.sql\n"
        "SELECT 1;\n");

    OpsScriptOptions opts;
    opts.dialect = OpsScriptDialect::MySqlCli;
    opts.baseDir = dir.path();
    const OpsScriptPlan plan = planOpsScript(mainScript, opts);
    QVERIFY2(plan.ok, qPrintable(plan.errors.join(QStringLiteral("; "))));

    bool hasUse = false;
    bool hasWholeProc = false;
    bool hasSelect = false;
    for (const auto &st : plan.steps) {
        if (st.kind == OpsScriptStepKind::UseDatabase && st.key == QStringLiteral("demo_db"))
            hasUse = true;
        if (st.kind == OpsScriptStepKind::Sql &&
            st.sql.contains(QStringLiteral("CREATE PROCEDURE p_test()")) &&
            st.sql.contains(QStringLiteral("INSERT INTO t VALUES (1);")) &&
            st.sql.contains(QStringLiteral("INSERT INTO t VALUES (2);")) &&
            st.sql.contains(QStringLiteral("END"))) {
            hasWholeProc = true;
        }
        if (st.kind == OpsScriptStepKind::Sql && st.sql.trimmed() == QStringLiteral("SELECT 1"))
            hasSelect = true;
    }
    QVERIFY(hasUse);
    QVERIFY(hasWholeProc);
    QVERIFY(hasSelect);
}

void OpsScriptAndRoutineProfilerTest::liveSqliteSpoolAndCopyRoundTrip() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dbPath = QDir(dir.path()).filePath(QStringLiteral("ops_test.db"));
    {
        QFile createDb(dbPath);
        QVERIFY(createDb.open(QIODevice::WriteOnly));
    }
    const QString spoolPath = QDir(dir.path()).filePath(QStringLiteral("spool.log"));
    const QString csvPath = QDir(dir.path()).filePath(QStringLiteral("items.csv"));

    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = dbPath;
    auto db = connectDatabase(profile);
    QVERIFY(db != nullptr);

    // 1. Oracle-mode SPOOL + PROMPT + SQL
    const QString oracleScript = QStringLiteral(
        "SPOOL %1 REPLACE\n"
        "PROMPT Initializing items table\n"
        "CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT);\n"
        "INSERT INTO items VALUES (1, 'alpha');\n"
        "INSERT INTO items VALUES (2, 'beta, \"quoted\"');\n"
        "SELECT id, name FROM items ORDER BY id;\n"
        "SPOOL OFF\n").arg(spoolPath);

    OpsScriptOptions oOpts;
    oOpts.dialect = OpsScriptDialect::OracleSqlPlus;
    oOpts.baseDir = dir.path();
    const OpsScriptPlan oPlan = planOpsScript(oracleScript, oOpts);
    QVERIFY(oPlan.ok);

    const OpsScriptRunResult oRes = executeOpsScript(*db, oPlan, OpsScriptRunOptions{}, cancellation());
    QVERIFY2(oRes.succeeded, qPrintable(oRes.error));
    QVERIFY(oRes.promptLog.contains(QStringLiteral("Initializing items table")));
    QFile spoolFile(spoolPath);
    QVERIFY(spoolFile.open(QIODevice::ReadOnly | QIODevice::Text));
    const QString spoolContent = QString::fromUtf8(spoolFile.readAll());
    QVERIFY(spoolContent.contains(QStringLiteral("Initializing items table")));
    QVERIFY(spoolContent.contains(QStringLiteral("alpha")));

    // 2. psql-mode \copy TO and \copy FROM CSV round-trip
    const QString pgCopyScript = QStringLiteral(
        "\\copy items (id, name) TO '%1' WITH (FORMAT csv, HEADER true)\n"
        "CREATE TABLE items_copy (id INTEGER, name TEXT);\n"
        "\\copy items_copy (id, name) FROM '%1' WITH (FORMAT csv, HEADER true)\n").arg(csvPath);

    OpsScriptOptions pOpts;
    pOpts.dialect = OpsScriptDialect::PostgresPsql;
    pOpts.baseDir = dir.path();
    const OpsScriptPlan pPlan = planOpsScript(pgCopyScript, pOpts);
    QVERIFY2(pPlan.ok, qPrintable(pPlan.errors.join(QStringLiteral("; "))));

    const OpsScriptRunResult pRes = executeOpsScript(*db, pPlan, OpsScriptRunOptions{}, cancellation());
    QVERIFY2(pRes.succeeded, qPrintable(pRes.error));

    const QueryResult check = db->execute(QStringLiteral("SELECT id, name FROM items_copy ORDER BY id"),
                                          QueryLimits{}, cancellation());
    QVERIFY2(check.error.isEmpty(), qPrintable(check.error));
    QCOMPARE(int(check.rows.size()), 2);
    QCOMPARE(check.rows.at(0).at(1).toString(), QStringLiteral("alpha"));
    QCOMPARE(check.rows.at(1).at(1).toString(), QStringLiteral("beta, \"quoted\""));
}

void OpsScriptAndRoutineProfilerTest::routineParameterExtractionAndTestBlock() {
    QVERIFY(supportsRoutineTestWindow(DatabaseKind::Oracle));
    QVERIFY(supportsRoutineTestWindow(DatabaseKind::Dameng));
    QVERIFY(supportsRoutineTestWindow(DatabaseKind::PostgreSQL));
    QVERIFY(supportsRoutineTestWindow(DatabaseKind::Kingbase));
    QVERIFY(supportsRoutineTestWindow(DatabaseKind::OpenGauss));
    QVERIFY(!supportsRoutineTestWindow(DatabaseKind::SQLite));

    SourceDefinition oraDef;
    oraDef.node.kind = QStringLiteral("procedure");
    oraDef.node.schema = QStringLiteral("HR");
    oraDef.node.object = QStringLiteral("GET_EMPLOYEES");
    oraDef.sql = QStringLiteral(
        "CREATE OR REPLACE PROCEDURE HR.GET_EMPLOYEES(\n"
        "  p_dept_id IN NUMBER,\n"
        "  p_count OUT NUMBER,\n"
        "  p_cur OUT SYS_REFCURSOR\n"
        ") IS BEGIN NULL; END;");
    auto oraParams = extractRoutineParameters(oraDef, DatabaseKind::Oracle);
    QCOMPARE(int(oraParams.size()), 3);
    QCOMPARE(oraParams.at(0).direction, RoutineParamDirection::In);
    QCOMPARE(oraParams.at(1).direction, RoutineParamDirection::Out);
    QCOMPARE(oraParams.at(2).direction, RoutineParamDirection::Out);
    QVERIFY(oraParams.at(2).isRefCursor);

    oraParams[0].value = QStringLiteral("10");
    const QString oraBlock = generateRoutineTestBlock(oraDef, DatabaseKind::Oracle, oraParams, true);
    QVERIFY(oraBlock.contains(QStringLiteral("DECLARE")));
    QVERIFY(oraBlock.contains(QStringLiteral("DBMS_OUTPUT.ENABLE")));
    QVERIFY(oraBlock.contains(QStringLiteral("v_p_dept_id := 10;")));
    QVERIFY(oraBlock.contains(QStringLiteral("HR.GET_EMPLOYEES(")));

    SourceDefinition pgDef;
    pgDef.node.kind = QStringLiteral("function");
    pgDef.node.schema = QStringLiteral("public");
    pgDef.node.object = QStringLiteral("fetch_orders");
    pgDef.sql = QStringLiteral(
        "CREATE OR REPLACE FUNCTION public.fetch_orders(IN p_limit integer DEFAULT 10) "
        "RETURNS REFCURSOR LANGUAGE plpgsql AS $$ BEGIN END; $$;");
    const auto pgParams = extractRoutineParameters(pgDef, DatabaseKind::PostgreSQL);
    QCOMPARE(int(pgParams.size()), 2);
    QCOMPARE(pgParams.at(0).direction, RoutineParamDirection::In);
    QCOMPARE(pgParams.at(1).direction, RoutineParamDirection::Return);
    QVERIFY(pgParams.at(1).isRefCursor);

    const QString pgBlock = generateRoutineTestBlock(pgDef, DatabaseKind::PostgreSQL, pgParams, true);
    QVERIFY(pgBlock.contains(QStringLiteral("BEGIN;")));
    QVERIFY(pgBlock.contains(QStringLiteral("FETCH ALL IN")));
    QVERIFY(pgBlock.contains(QStringLiteral("COMMIT;")));
}

void OpsScriptAndRoutineProfilerTest::routinePresetJsonRoundTripNoPassword() {
    RoutineParamSpec p;
    p.name = QStringLiteral("p_id");
    p.direction = RoutineParamDirection::In;
    p.dataType = QStringLiteral("NUMBER");
    p.value = QStringLiteral("42");

    const QByteArray bytes = serializeRoutineTestPreset(
        QStringLiteral("PROC_A"), QStringLiteral("SCOTT"), DatabaseKind::Oracle, {p},
        QStringLiteral("BEGIN NULL; END;"), true);
    QVERIFY(!bytes.toLower().contains("password"));

    QVector<RoutineParamSpec> parsed;
    QString sql;
    bool enableOut = false;
    QString err;
    QVERIFY2(parseRoutineTestPreset(bytes, &parsed, &sql, &enableOut, &err), qPrintable(err));
    QCOMPARE(int(parsed.size()), 1);
    QCOMPARE(parsed.at(0).name, QStringLiteral("p_id"));
    QCOMPARE(parsed.at(0).value, QStringLiteral("42"));
    QCOMPARE(sql, QStringLiteral("BEGIN NULL; END;"));
    QVERIFY(enableOut);
}

void OpsScriptAndRoutineProfilerTest::dbmsProfilerAndPostgresDeltaAndExports() {
    const QString src = QStringLiteral(
        "CREATE PROCEDURE p IS\n"
        "BEGIN\n"
        "  SELECT 1 FROM dual;\n"
        "  FOR i IN 1..100 LOOP NULL; END LOOP;\n"
        "END;\n");

    QueryResult oraRes;
    oraRes.columns = QStringList{
        QStringLiteral("unit_name"), QStringLiteral("line#"),
        QStringLiteral("total_occur"), QStringLiteral("total_time_us"),
        QStringLiteral("min_time_us"), QStringLiteral("max_time_us")
    };
    oraRes.rows = {
        {QStringLiteral("P"), 3, 1, 1000, 1000, 1000},
        {QStringLiteral("P"), 4, 100, 9000, 50, 500}
    };
    const RoutineProfileReport oraRep = parseOracleDamengProfilerResult(
        oraRes, src, QStringLiteral("P"), DatabaseKind::Oracle);
    QVERIFY(oraRep.available);
    QCOMPARE(oraRep.totalTimeUs, qint64(10000));
    QCOMPARE(oraRep.totalLinesExecuted, qint64(2));
    QCOMPARE(oraRep.hotspotLineCount, qint64(1));
    QCOMPARE(oraRep.lines.at(0).lineNumber, 4);
    QVERIFY(oraRep.lines.at(0).isHotspot);
    QVERIFY(oraRep.lines.at(0).sourcePreview.contains(QStringLiteral("FOR i IN 1..100")));

    const QString md = exportRoutineProfileMarkdown(oraRep);
    QVERIFY(md.contains(QStringLiteral("性能剖析报告")));
    QVERIFY(md.contains(QStringLiteral("FOR i IN 1..100")));

    const QString csv = exportRoutineProfileCsv(oraRep);
    QVERIFY(csv.startsWith(QStringLiteral("line_number,executions,total_time_us")));
    QVERIFY(csv.contains(QStringLiteral("4,100,9000")));

    // PostgreSQL delta & guidance when disabled
    QueryResult before;
    before.columns = QStringList{
        QStringLiteral("schemaname"), QStringLiteral("funcname"),
        QStringLiteral("calls"), QStringLiteral("total_time"), QStringLiteral("self_time")
    };
    before.rows = {{QStringLiteral("public"), QStringLiteral("fn_a"), 10, 50.0, 20.0}};

    QueryResult after = before;
    after.rows = {{QStringLiteral("public"), QStringLiteral("fn_a"), 15, 120.0, 45.0}};

    const RoutineProfileReport pgRep = parsePostgresProfilerDelta(
        before, after, QStringLiteral("CREATE FUNCTION fn_a() ..."), QStringLiteral("fn_a"), DatabaseKind::PostgreSQL);
    QVERIFY(pgRep.available);
    QVERIFY(pgRep.guidance.contains(QStringLiteral("5 次")));
    QVERIFY(pgRep.lines.size() >= 1);

    const RoutineProfileReport pgDisabled = parsePostgresProfilerDelta(
        before, before, src, QStringLiteral("fn_a"), DatabaseKind::PostgreSQL);
    QVERIFY(!pgDisabled.available);
    QVERIFY(pgDisabled.guidance.contains(QStringLiteral("track_functions")));

    // Oracle package member quoting, DBMS_SQL.RETURN_RESULT, and profiler unit extraction
    SourceDefinition pkgDef;
    pkgDef.node.kind = QStringLiteral("procedure");
    pkgDef.node.schema = QStringLiteral("QUESAIL");
    pkgDef.node.object = pkgDef.node.name = QStringLiteral("PKG_HR_OPS.LIST_DEPT_EMPS");
    RoutineParamSpec pDept{QStringLiteral("P_DEPT_ID"), RoutineParamDirection::In, QStringLiteral("NUMBER"), false, {}, QStringLiteral("10"), false};
    RoutineParamSpec pCur{QStringLiteral("P_CURSOR"), RoutineParamDirection::Out, QStringLiteral("SYS_REFCURSOR"), true, {}, {}, true};
    const QString block = generateRoutineTestBlock(pkgDef, DatabaseKind::Oracle, QVector<RoutineParamSpec>{pDept, pCur}, true);
    QVERIFY2(block.contains(QStringLiteral("QUESAIL.PKG_HR_OPS.LIST_DEPT_EMPS")), qPrintable(block));
    QVERIFY2(block.contains(QStringLiteral("DBMS_SQL.RETURN_RESULT")), qPrintable(block));

    const QString profSql = buildOracleDamengProfilerQuerySql(QStringLiteral("run1"), QStringLiteral("PKG_HR_OPS.LIST_DEPT_EMPS"));
    QVERIFY2(profSql.contains(QStringLiteral("UPPER('PKG_HR_OPS')")), qPrintable(profSql));
}

QTEST_MAIN(OpsScriptAndRoutineProfilerTest)
#include "ops_script_and_routine_profiler_test.moc"
