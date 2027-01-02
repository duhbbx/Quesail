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
};

QTEST_GUILESS_MAIN(DebugP2Test)
#include "debug_p2_test.moc"
