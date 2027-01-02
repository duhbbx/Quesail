#include "quesail/debug_input_suggester.hpp"
#include "quesail/debug_why_not.hpp"
#include "quesail/debugger.hpp"
#include "../src/core/postgres_temp_debugger.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QtTest>
#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>

using namespace quesail;

namespace {
QueryResult rows(std::initializer_list<QVector<QVariant>> data) {
    QueryResult r;
    for (const auto &row : data)
        r.rows << row;
    return r;
}
} // namespace

class DebugP2Test final : public QObject {
    Q_OBJECT
  private slots:
    void whyNotExtractsStatementSubstitutesVarsAndPinpointsZeroRowCulprit() {
        const QString routineSql = QStringLiteral(
            "CREATE FUNCTION fn_avg(p_dept_id INT) RETURNS DECIMAL(10,2)\n"
            "BEGIN\n"
            "  DECLARE v_avg DECIMAL(10,2);\n"
            "  SELECT ROUND(AVG(salary), 2) INTO v_avg\n"
            "  FROM employees\n"
            "  WHERE active = 1 AND dept_id = p_dept_id AND salary BETWEEN 1000 AND 5000;\n"
            "  RETURN v_avg;\n"
            "END");
        const QString extracted =
            extractDebugStatementAtLine(routineSql, 5, DatabaseKind::MySQL);
        QVERIFY(!extracted.isEmpty());
        QVERIFY(!extracted.contains(QStringLiteral("INTO v_avg")));
        QVERIFY(extracted.contains(QStringLiteral("FROM employees")));
        QVERIFY(extracted.contains(QStringLiteral("BETWEEN 1000 AND 5000")));

        const auto preds = splitTopLevelAndPredicates(
            QStringLiteral("active = 1 AND dept_id = p_dept_id AND salary BETWEEN 1000 AND 5000"),
            DatabaseKind::MySQL);
        QCOMPARE(preds.size(), 3);
        QVERIFY(preds.at(2).contains(QStringLiteral("BETWEEN 1000 AND 5000")));

        struct CountDb final : Database {
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &) override {
                if (sql.contains(QStringLiteral("BETWEEN 1000 AND 5000")))
                    return rows({{0}});
                if (sql.contains(QStringLiteral("dept_id = 999")))
                    return rows({{0}});
                if (sql.contains(QStringLiteral("active = 1")))
                    return rows({{80}});
                return rows({{100}});
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "8.4.7"; }
        } db;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        DebugVariable v;
        v.name = QStringLiteral("p_dept_id");
        v.type = QStringLiteral("INT");
        v.value = QStringLiteral("999");
        const auto report = diagnoseWhyNot(db, p, QStringLiteral("hr_db"),
                                           extracted, {v}, cancellation());
        QVERIFY2(report.error.isEmpty(), qPrintable(report.error));
        QCOMPARE(report.steps.size(), 4);
        QCOMPARE(report.steps.at(0).remainingRows, qint64(100));
        QCOMPARE(report.steps.at(1).remainingRows, qint64(80));
        QCOMPARE(report.steps.at(2).remainingRows, qint64(0));
        QVERIFY(report.steps.at(2).isCulprit);
        QVERIFY(report.summary.contains(QStringLiteral("dept_id = 999")));
    }

    void dynamicVariableSliceClassifiesWritesAndReadsAcrossTrace() {
        const QString routineSql = QStringLiteral(
            "CREATE FUNCTION fn_tier(p_total INT) RETURNS VARCHAR(20)\n"
            "BEGIN\n"
            "  DECLARE v_tier VARCHAR(20);\n"
            "  SET v_tier = 'NORMAL';\n"
            "  IF p_total >= 100 THEN\n"
            "    SET v_tier = 'DIAMOND';\n"
            "  END IF;\n"
            "  RETURN v_tier;\n"
            "END");
        DebugSnapshot s1;
        s1.line = 4;
        s1.variables = {{QStringLiteral("v_tier"), QStringLiteral("VARCHAR(20)"),
                         QStringLiteral("NORMAL"), {}, false, false, false, false, {}}};
        DebugSnapshot s2;
        s2.line = 6;
        s2.variables = {{QStringLiteral("v_tier"), QStringLiteral("VARCHAR(20)"),
                         QStringLiteral("DIAMOND"), {}, false, true, false, false, {}}};
        DebugSnapshot s3;
        s3.line = 8;
        s3.variables = {{QStringLiteral("v_tier"), QStringLiteral("VARCHAR(20)"),
                         QStringLiteral("DIAMOND"), {}, false, false, false, false, {}}};

        const auto slice = computeDynamicVariableSlice(
            routineSql, DatabaseKind::MySQL, QStringLiteral("v_tier"), {s1, s2, s3});
        QVERIFY(slice.writeLines.contains(4));
        QVERIFY(slice.writeLines.contains(6));
        QVERIFY(slice.readLines.contains(8));
        QCOMPARE(slice.changedSteps, QVector<int>{1});
    }

    void mysqlLiveTransactionPeekExecutesInsidePausedSessionAndBlocksWrites() {
        struct PeekDb final : Database {
            std::atomic<int> &event_;
            std::atomic<qlonglong> &peekSeq_;
            PeekDb(std::atomic<int> &event, std::atomic<qlonglong> &peekSeq)
                : event_(event), peekSeq_(peekSeq) {}
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &cancel) override {
                if (sql == "SELECT DATABASE(), @@server_uuid")
                    return rows({{"debug_test", "fixture-uuid"}});
                if (sql == "SELECT CONNECTION_ID(), @@server_uuid")
                    return rows({{101, "fixture-uuid"}});
                if (sql.contains(QStringLiteral("_q_pk_meta LIMIT 0"))) {
                    QueryResult r;
                    r.columns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
                    return r;
                }
                if (sql.startsWith("UPDATE ") && sql.contains("peek_seq=")) {
                    peekSeq_.store(1);
                    return {};
                }
                if (sql.startsWith("SELECT peek_ack, peek_out, peek_err")) {
                    const qlonglong ack = peekSeq_.load();
                    return rows({{ack, QByteArray("[[\"42\",\"Alice\"]]"), QVariant{}}});
                }
                if (sql.startsWith("UPDATE ") && sql.contains("stopped=1")) {
                    event_.store(3);
                    return {};
                }
                if (sql.startsWith("SELECT event_id, point, payload")) {
                    event_.store(1);
                    return rows({{1, 1, QByteArray("[[\"NDI=\",0]]")}});
                }
                if (sql.startsWith("CALL ")) {
                    const auto until =
                        std::chrono::steady_clock::now() + std::chrono::seconds(3);
                    while (!cancel->load() && event_.load() < 3 &&
                           std::chrono::steady_clock::now() < until)
                        std::this_thread::sleep_for(std::chrono::milliseconds(5));
                    return {};
                }
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "8.4.7"; }
        };

        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        p.database = QStringLiteral("debug_test");
        CatalogNode n;
        n.kind = QStringLiteral("procedure");
        n.object = QStringLiteral("peek_demo");
        n.database = QStringLiteral("debug_test");
        n.schema = QStringLiteral("debug_test");
        std::atomic<int> event{0};
        std::atomic<qlonglong> peekSeq{0};
        DebugSession session(p, [&](const auto &) {
            return std::make_unique<PeekDb>(event, peekSeq);
        });
        QVERIFY(session.inspect(n, cancellation()).ready);
        DebugStart st;
        st.definition.exists = true;
        st.definition.node = n;
        st.definition.sql = QStringLiteral(
            "CREATE PROCEDURE peek_demo(IN p_id INT)\n"
            "BEGIN\n"
            "  SET p_id = p_id + 1;\n"
            "END");
        st.mysqlArguments << 41;
        const auto paused = session.start(st, {}, {}, cancellation(), cancellation());
        QCOMPARE(paused.state, DebugState::Paused);

        // Write statement must be blocked immediately.
        const auto denied = session.peekQuery(QStringLiteral("DELETE FROM orders"), cancellation());
        QVERIFY(!denied.error.isEmpty());

        // Read statement substitutes p_id and returns uncommitted rows.
        const auto ok = session.peekQuery(
            QStringLiteral("SELECT id, name FROM orders WHERE id = p_id"), cancellation());
        QVERIFY2(ok.error.isEmpty(), qPrintable(ok.error));
        QCOMPARE(ok.columns, (QStringList{QStringLiteral("id"), QStringLiteral("name")}));
        QCOMPARE(ok.rows.size(), 1);
        QCOMPARE(ok.rows.front().at(0).toString(), QStringLiteral("42"));
        QCOMPARE(ok.rows.front().at(1).toString(), QStringLiteral("Alice"));
        session.stop();
    }

    void postgresTempFallbackActivatesWithoutPldbgapiAndRespectsExecutePrivilege() {
        const QString pgSql = QStringLiteral(
            "CREATE OR REPLACE FUNCTION public.calc_double(p_val INT) RETURNS INT\n"
            "LANGUAGE plpgsql AS $$\n"
            "DECLARE\n"
            "  v_res INT := 0;\n"
            "BEGIN\n"
            "  v_res := p_val * 2;\n"
            "  RETURN v_res;\n"
            "END;\n"
            "$$;");
        const auto inst = instrumentPlPgSql(pgSql, QStringLiteral("nd_dbg_copy_1"),
                                            QStringLiteral("nd_dbg_trace_1"));
        QVERIFY(inst.rewrittenSql.contains(QStringLiteral("pg_temp.nd_dbg_copy_1")));
        QVERIFY(inst.rewrittenSql.contains(QStringLiteral("pg_temp.nd_dbg_trace_1")));
        QVERIFY(inst.variableNames.contains(QStringLiteral("p_val")));
        QVERIFY(inst.variableNames.contains(QStringLiteral("v_res")));
        QVERIFY(!inst.executableLines.isEmpty());

        struct PgNoPluginDb final : Database {
            QStringList calls;
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &) override {
                calls << sql;
                if (sql.contains("l.lanname,has_function_privilege"))
                    return rows({{"plpgsql", true, false}});
                if (sql.contains("pg_extension"))
                    return {}; // No pldbgapi installed!
                if (sql.contains("l.lanname, has_function_privilege"))
                    return rows({{"plpgsql", true}});
                if (sql.contains("FROM pg_temp."))
                    return rows({{1, 6, 150, QStringLiteral("{\"p_val\":\"5\",\"v_res\":\"0\"}")},
                                 {2, 7, 250, QStringLiteral("{\"p_val\":\"5\",\"v_res\":\"10\"}")}});
                if (sql.contains("pg_temp.nd_dbg_copy_"))
                    return rows({{10}});
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "PostgreSQL 16.2"; }
        };
        auto shared = std::make_shared<QStringList>();
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        p.database = QStringLiteral("app");
        CatalogNode n;
        n.kind = QStringLiteral("function");
        n.schema = QStringLiteral("public");
        n.object = QStringLiteral("calc_double");
        n.key = QStringLiteral("12345");
        DebugSession session(p, [shared](const auto &) {
            auto db = std::make_unique<PgNoPluginDb>();
            return db;
        });
        const auto caps = session.inspect(n, cancellation());
        QCOMPARE(caps.backend, DebugBackend::PostgresTempCopy);
        QVERIFY(caps.ready);

        DebugStart st;
        st.definition.exists = true;
        st.definition.node = n;
        st.definition.sql = pgSql;
        st.invocation = QStringLiteral("SELECT public.calc_double(5)");
        const auto res = session.start(st, {}, {}, cancellation(), cancellation());
        QVERIFY2(res.state == DebugState::Finished, qPrintable(res.error));
        QCOMPARE(res.traceSteps.size(), 2);
        QCOMPARE(res.traceSteps.at(0).line, 6);
        QCOMPARE(res.traceSteps.at(1).line, 7);
        QVERIFY(res.lineStats.value(6).totalMicros == 150);
        QVERIFY(res.lineStats.value(7).totalMicros == 250);
        QVERIFY(res.output.contains(QStringLiteral("10")));
    }

    void nativeBackendsSupportLogpointsWithoutPausing() {
        struct PgLogDb final : Database {
            std::atomic<int> step{0};
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &) override {
                if (sql.contains("pg_extension"))
                    return rows({{"pldbgapi"}});
                if (sql.startsWith("SHOW shared"))
                    return rows({{"plugin_debugger"}});
                if (sql.contains("l.lanname"))
                    return rows({{"plpgsql", true, true}});
                if (sql.contains("pg_stat_activity"))
                    return rows({{2, 100}});
                if (sql.contains("pldbg_get_proxy_info"))
                    return rows({{"PostgreSQL"}});
                if (sql.contains("pldbg_create_listener"))
                    return rows({{7}});
                if (sql.contains("pldbg_set_global_breakpoint"))
                    return rows({{true}});
                if (sql.contains("pg_backend_pid"))
                    return rows({{100}});
                if (sql.contains("pldbg_wait_for_target"))
                    return rows({{8}});
                if (sql.contains("pldbg_wait_for_breakpoint"))
                    return rows({{"101", 3, "fn_lp"}});
                if (sql.contains("pldbg_continue")) {
                    const int s = ++step;
                    if (s == 1) return rows({{"101", 5, "fn_lp"}});
                    return {};
                }
                if (sql.contains("pldbg_get_source"))
                    return rows({{"BEGIN\nx := 1;\nx := 2;\nRETURN x;\nEND"}});
                if (sql.contains("pldbg_get_stack"))
                    return rows({{0, "fn_lp", "101", step.load() == 0 ? 2 : 4}});
                if (sql.contains("pldbg_get_variables"))
                    return rows({{"x", "L", "integer", 1 + step.load()}});
                if (sql.contains("pldbg_set_breakpoint"))
                    return rows({{1}});
                if (sql.contains("pldbg_abort_target") ||
                    sql.contains("pldbg_select_frame"))
                    return rows({{true}});
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "PostgreSQL 16.2"; }
        };
        ConnectionProfile p;
        p.driver = DatabaseKind::PostgreSQL;
        CatalogNode n;
        n.kind = QStringLiteral("function");
        n.schema = QStringLiteral("public");
        n.object = QStringLiteral("fn_lp");
        n.key = QStringLiteral("101");
        DebugSession session(p, [](const auto &) {
            return std::make_unique<PgLogDb>();
        });
        QVERIFY(session.inspect(n, cancellation()).ready);

        DebugStart st;
        st.definition.exists = true;
        st.definition.node = n;
        st.invocation = QStringLiteral("SELECT public.fn_lp()");
        DebugBreakpoint lp;
        lp.key = QStringLiteral("101");
        lp.schema = QStringLiteral("public");
        lp.routine = QStringLiteral("fn_lp");
        lp.line = 2;
        lp.logMessage = QStringLiteral("entry x={x}");
        DebugBreakpoint stop;
        stop.key = QStringLiteral("101");
        stop.schema = QStringLiteral("public");
        stop.routine = QStringLiteral("fn_lp");
        stop.line = 4;

        const auto snap = session.start(st, {lp, stop}, {}, cancellation(), cancellation());
        QVERIFY2(snap.state == DebugState::Paused, qPrintable(snap.error));
        QCOMPARE(snap.line, 4);
        QVERIFY2(snap.output.contains(QStringLiteral("[日志断点 行 2] entry x=1")),
                 qPrintable(snap.output));
        session.stop();
    }

    void yashanLogpointsAndCrossDialectInputSampler() {
        // Test shared logpoint formatter directly.
        DebugVariable v;
        v.name = QStringLiteral("v_amt");
        v.value = QStringLiteral("88");
        QCOMPARE(formatDebugLogpointLine(5, QStringLiteral("amt={V_AMT} miss={other}"), {v}),
                 QStringLiteral("[日志断点 行 5] amt=88 miss={other}"));

        // Test dialect-aware input suggester + real-table sampler for Oracle/Yashan/Dameng/openGauss.
        SourceDefinition def;
        def.exists = true;
        def.sql = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE proc_emp(p_dept_id IN NUMBER) AS\n"
            "  v_cnt NUMBER;\n"
            "BEGIN\n"
            "  SELECT COUNT(*) INTO v_cnt FROM hr.employees e WHERE e.dept_id = p_dept_id;\n"
            "  IF p_dept_id >= 100 THEN v_cnt := 1; END IF;\n"
            "END;");
        CatalogNode param;
        param.name = QStringLiteral("p_dept_id");
        param.detail = QStringLiteral("IN NUMBER");
        def.parameters.push_back(param);

        for (const auto kind : {DatabaseKind::Oracle, DatabaseKind::Dameng,
                                DatabaseKind::YashanDb, DatabaseKind::OpenGauss,
                                DatabaseKind::PostgreSQL}) {
            const auto sug = analyzeRoutineDebugInputs(def, kind);
            QVERIFY(!sug.presets.isEmpty());
            QVERIFY(!sug.tableRefs.isEmpty());

            QString capturedSql;
            struct SampleDb final : Database {
                QString &sqlOut;
                explicit SampleDb(QString &s) : sqlOut(s) {}
                QueryResult execute(const QString &sql, QueryLimits,
                                    const Cancellation &) override {
                    sqlOut = sql;
                    return rows({{10}, {20}});
                }
                QStringList tables() override { return {}; }
                QString serverVersion() override { return "test"; }
            };
            SampleDb db(capturedSql);
            ConnectionProfile prof;
            prof.driver = kind;
            const auto vals = sampleDebugInputValues(
                db, prof, QStringLiteral("hr"), sug.tableRefs, cancellation(), 5);
            QVERIFY(vals.contains(QStringLiteral("p_dept_id")));
            if (kind == DatabaseKind::Oracle || kind == DatabaseKind::YashanDb)
                QVERIFY2(capturedSql.contains(QStringLiteral("FETCH FIRST 5 ROWS ONLY")),
                         qPrintable(capturedSql));
            else
                QVERIFY2(capturedSql.contains(QStringLiteral("LIMIT 5")),
                         qPrintable(capturedSql));
        }

        // Test YashanDebugger hitCount + logpoint auto-continue.
        struct YashanDbMock final : Database {
            int step = 0;
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &) override {
                if (sql.contains("ALTER SESSION SET CURRENT_SCHEMA"))
                    return {};
                return {};
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                                     QueryLimits, const Cancellation &) override {
                if (sql.contains("ALL_SOURCE"))
                    return rows({{77, 1, "HR", "P_DEMO",
                                  "PROCEDURE P_DEMO AS\nBEGIN\n  v_amt := 1;\n  v_amt := 2;\nEND;", 0}});
                return {};
            }
            QueryResult transaction(TransactionAction, const Cancellation &) override {
                return {};
            }
            JdbcDebugState jdbcDebug(const JdbcDebugRequest &req,
                                     const Cancellation &) override {
                if (req.action == JdbcDebugAction::Inspect ||
                    req.action == JdbcDebugAction::Stop)
                    return {};
                if (req.action == JdbcDebugAction::Start)
                    return {true, 77, 0, 3, {{"HR", "P_DEMO", 3, 1}},
                            {{"v_amt", "NUMBER", "10", false}}};
                if (req.action == JdbcDebugAction::Continue && ++step == 1)
                    return {true, 77, 0, 3, {{"HR", "P_DEMO", 3, 1}},
                            {{"v_amt", "NUMBER", "20", false}}};
                if (req.action == JdbcDebugAction::Continue && step == 2)
                    return {true, 77, 0, 4, {{"HR", "P_DEMO", 4, 1}},
                            {{"v_amt", "NUMBER", "30", false}}};
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "Yashan 23.5 offline fixture"; }
        };
        ConnectionProfile yp;
        yp.driver = DatabaseKind::YashanDb;
        CatalogNode yn;
        yn.kind = QStringLiteral("procedure");
        yn.schema = QStringLiteral("HR");
        yn.object = QStringLiteral("P_DEMO");
        yn.key = QStringLiteral("77");
        DebugSession ys(yp, [](const auto &) {
            return std::make_unique<YashanDbMock>();
        });
        const auto ycaps = ys.inspect(yn, cancellation());
        QVERIFY2(ycaps.ready, qPrintable(ycaps.checks.value(0).guidance));
        DebugStart yst;
        yst.definition.exists = true;
        yst.definition.node = yn;
        yst.invocation = QStringLiteral("BEGIN HR.P_DEMO; END;");
        DebugBreakpoint ylp;
        ylp.schema = QStringLiteral("HR");
        ylp.routine = QStringLiteral("P_DEMO");
        ylp.line = 3;
        ylp.logMessage = QStringLiteral("hit v_amt={v_amt}");
        DebugBreakpoint ystop;
        ystop.schema = QStringLiteral("HR");
        ystop.routine = QStringLiteral("P_DEMO");
        ystop.line = 4;
        const auto ysnap = ys.start(yst, {ylp, ystop}, {}, cancellation(), cancellation());
        QVERIFY2(ysnap.state == DebugState::Paused, qPrintable(ysnap.error));
        QCOMPARE(ysnap.line, 4);
        QVERIFY2(ysnap.output.contains(QStringLiteral("[日志断点 行 3] hit v_amt=10")),
                 qPrintable(ysnap.output));
        QVERIFY2(ysnap.output.contains(QStringLiteral("[日志断点 行 3] hit v_amt=20")),
                 qPrintable(ysnap.output));
        ys.stop();
    }

    void oceanBaseMySqlUsesSingleSessionReplayWithoutEngineMemory() {
        auto calls = std::make_shared<QStringList>();
        auto mtx = std::make_shared<std::mutex>();
        struct ObDb final : Database {
            std::shared_ptr<QStringList> calls_;
            std::shared_ptr<std::mutex> mtx_;
            ObDb(std::shared_ptr<QStringList> c, std::shared_ptr<std::mutex> m)
                : calls_(std::move(c)), mtx_(std::move(m)) {}
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &) override {
                {
                    std::lock_guard<std::mutex> lock(*mtx_);
                    calls_->push_back(sql);
                }
                if (sql.contains("DATABASE(), CONCAT_WS"))
                    return rows({{"ob_test", "host/2881/1"}});
                if (sql.contains("CONNECTION_ID(), CONCAT_WS"))
                    return rows({{55, "host/2881/1"}});
                if (sql.startsWith("SELECT CONCAT_WS"))
                    return rows({{"host/2881/1"}});
                if (sql.contains("SELECT event_id, point, payload FROM"))
                    return rows({{1, 1, QByteArray("[[\"MTA=\",0]]")},
                                 {2, 2, QByteArray("[[\"MjA=\",0]]")}});
                if (sql.contains("SELECT @nd_dbg_prof"))
                    return rows({{QByteArray("{\"p1\":[1,120],\"p2\":[1,240]}"), 0, 0}});
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override {
                return QStringLiteral("5.7.25-OceanBase_CE-v4.2.1.0");
            }
        };
        ConnectionProfile p;
        p.driver = DatabaseKind::OceanBase;
        p.database = QStringLiteral("ob_test");
        CatalogNode n;
        n.kind = QStringLiteral("procedure");
        n.database = QStringLiteral("ob_test");
        n.schema = QStringLiteral("ob_test");
        n.object = QStringLiteral("ob_demo");
        n.key = QStringLiteral("ob_demo");

        DebugSession session(p, [calls, mtx](const auto &) {
            return std::make_unique<ObDb>(calls, mtx);
        });
        const auto caps = session.inspect(n, cancellation());
        QCOMPARE(caps.backend, DebugBackend::MySqlTestCopy);
        QVERIFY2(caps.ready, qPrintable(caps.checks.last().guidance));

        DebugStart st;
        st.definition.exists = true;
        st.definition.node = n;
        st.definition.sql = QStringLiteral(
            "CREATE PROCEDURE ob_demo(IN p_x INT)\n"
            "BEGIN\n"
            "  SET p_x = p_x + 10;\n"
            "  SET p_x = p_x + 10;\n"
            "END");
        st.mysqlArguments << 0;
        DebugBreakpoint lp;
        lp.schema = QStringLiteral("ob_test");
        lp.routine = QStringLiteral("ob_demo");
        lp.line = 4;
        lp.logMessage = QStringLiteral("p_x={p_x}");

        const auto res = session.start(st, {lp}, {}, cancellation(), cancellation());
        QVERIFY2(res.state == DebugState::Finished, qPrintable(res.error));
        QCOMPARE(res.traceSteps.size(), 2);
        QVERIFY2(res.output.contains(QStringLiteral("[日志断点 行 4] p_x=20")),
                 qPrintable(res.output));
        QVERIFY(res.lineStats.value(3).totalMicros == 120);
        QVERIFY(res.lineStats.value(4).totalMicros == 240);

        // Must NOT use ENGINE=MEMORY or @@server_uuid, and must read trace BEFORE ROLLBACK.
        int traceIdx = -1, rollbackIdx = -1;
        for (int i = 0; i < int(calls->size()); ++i) {
            const QString &s = calls->at(i);
            QVERIFY2(!s.contains(QStringLiteral("ENGINE=MEMORY"), Qt::CaseInsensitive),
                     qPrintable(s));
            QVERIFY2(!s.contains(QStringLiteral("@@server_uuid"), Qt::CaseInsensitive),
                     qPrintable(s));
            if (s.contains(QStringLiteral("SELECT event_id, point, payload FROM")))
                traceIdx = i;
            if (s == QStringLiteral("ROLLBACK"))
                rollbackIdx = i;
        }
        QVERIFY(traceIdx >= 0 && rollbackIdx >= 0 && traceIdx < rollbackIdx);
    }
};

QTEST_GUILESS_MAIN(DebugP2Test)
#include "debug_p2_test.moc"
