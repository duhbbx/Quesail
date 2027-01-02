#include "quesail/debug_input_suggester.hpp"
#include "quesail/debugger.hpp"
#include <QRegularExpression>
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

class DebugP1Test final : public QObject {
    Q_OBJECT
  private slots:
    void mysqlServerSideConditionHitCountLogpointAndLineProfile() {
        struct ProfDb final : Database {
            QStringList &calls_;
            std::mutex &mutex_;
            std::atomic<int> &event_;
            ProfDb(QStringList &calls, std::mutex &mutex, std::atomic<int> &event)
                : calls_(calls), mutex_(mutex), event_(event) {}
            QueryResult execute(const QString &sql, QueryLimits,
                                const Cancellation &cancel) override {
                {
                    std::lock_guard<std::mutex> lock(mutex_);
                    calls_ << sql;
                }
                if (sql == "SELECT DATABASE(), @@server_uuid")
                    return rows({{"debug_test", "fixture-uuid"}});
                if (sql == "SELECT CONNECTION_ID(), @@server_uuid")
                    return rows({{101, "fixture-uuid"}});
                if (sql.startsWith("SELECT @nd_dbg_prof")) {
                    return rows({{QByteArray("{\"p1\":[2,1200],\"p2\":[1,800]}"), 2, 200}});
                }
                if (sql.startsWith("SELECT event_id, point, payload") &&
                    sql.contains("ORDER BY event_id ASC")) {
                    return rows({{1, 1, QByteArray("[[\"MQ==\",0]]")},
                                 {2, 2, QByteArray("[[\"Mg==\",0]]")}});
                }
                if (sql.startsWith("UPDATE ") && sql.contains("acknowledged="))
                    event_.store(2);
                if (sql.startsWith("UPDATE ") && sql.contains("stopped=1"))
                    event_.store(3);
                if (sql.startsWith("CALL ")) {
                    const auto until =
                        std::chrono::steady_clock::now() + std::chrono::seconds(2);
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
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = "debug_test";
        CatalogNode node;
        node.kind = "procedure";
        node.object = "prof_demo";
        node.database = "debug_test";
        node.schema = "debug_test";
        DebugStart start;
        start.definition.exists = true;
        start.definition.node = node;
        start.definition.sql =
            "CREATE PROCEDURE prof_demo(IN p INT)\n"
            "BEGIN\n"
            "  SET p = p + 1;\n"
            "  SET p = p + 2;\n"
            "END";
        start.mysqlArguments << 1;
        start.recordTrace = true;

        // Unsafe SQL in breakpoint condition must be rejected before creating temp objects.
        {
            QStringList calls;
            std::mutex mutex;
            std::atomic<int> event{0};
            DebugSession session(profile, [&](const auto &) {
                return std::make_unique<ProfDb>(calls, mutex, event);
            });
            QVERIFY(session.inspect(node, cancellation()).ready);
            DebugBreakpoint bad;
            bad.routine = node.object;
            bad.schema = node.schema;
            bad.line = 3;
            bad.condition = "p > 0; DROP TABLE users";
            const auto res = session.start(start, {bad}, {}, cancellation(), cancellation());
            QCOMPARE(res.state, DebugState::Error);
            QVERIFY(res.error.contains(QStringLiteral("断点条件无效")));
            QCOMPARE(calls.filter(QRegularExpression("^CREATE PROCEDURE ")).size(), 0);
        }

        // Valid condition pushdown + hitCount + logpoint + microsecond profile parsing.
        {
            QStringList calls;
            std::mutex mutex;
            std::atomic<int> event{3};
            DebugSession session(profile, [&](const auto &) {
                return std::make_unique<ProfDb>(calls, mutex, event);
            });
            QVERIFY(session.inspect(node, cancellation()).ready);
            DebugBreakpoint bp;
            bp.routine = node.object;
            bp.schema = node.schema;
            bp.line = 3;
            bp.condition = "p >= 1";
            bp.hitCount = 2;
            bp.logMessage = "val={p}";
            const auto res = session.start(start, {bp}, {}, cancellation(), cancellation());
            QVERIFY2(res.state == DebugState::Finished, qPrintable(res.error));
            const auto copies = calls.filter(QRegularExpression("^CREATE PROCEDURE .+_copy"));
            QCOMPARE(copies.size(), 1);
            QVERIFY2(copies.front().contains(QStringLiteral("IF(((p >= 1)), 1, 0), 2, 1)")),
                     qPrintable(copies.front()));
            QVERIFY(res.output.contains(QStringLiteral("[日志断点 行 3] val=1")));
            QCOMPARE(res.lineStats.value(3).hitCount, 2);
            QCOMPARE(res.lineStats.value(3).totalMicros, qint64(1200));
            QCOMPARE(res.lineStats.value(4).hitCount, 2); // 1 from JSON + 1 pending
            QCOMPARE(res.lineStats.value(4).totalMicros, qint64(1000)); // 800 + 200
        }
    }

    void debugInputSuggesterExtractsBranchesAndSamplesTables() {
        SourceDefinition tierDef;
        tierDef.sql =
            "CREATE FUNCTION fn_ec_customer_tier(p_total DECIMAL(14,2)) RETURNS VARCHAR(20)\n"
            "BEGIN\n"
            "  DECLARE v_tier VARCHAR(20);\n"
            "  CASE\n"
            "    WHEN p_total >= 100000 THEN SET v_tier = 'DIAMOND';\n"
            "    WHEN p_total >= 50000 THEN SET v_tier = 'PLATINUM';\n"
            "    WHEN p_total >= 10000 THEN SET v_tier = 'GOLD';\n"
            "    ELSE SET v_tier = 'NORMAL';\n"
            "  END CASE;\n"
            "  RETURN v_tier;\n"
            "END";
        CatalogNode param;
        param.name = "p_total";
        param.detail = "IN DECIMAL(14,2)";
        tierDef.parameters << param;
        const auto tierSug = analyzeRoutineDebugInputs(tierDef, DatabaseKind::MySQL);
        QStringList picked;
        for (const auto &p : tierSug.presets)
            picked << (p.values.value("p_total").isNull() ? QStringLiteral("NULL")
                                                          : p.values.value("p_total").toString());
        QVERIFY(picked.contains(QStringLiteral("100000")));
        QVERIFY(picked.contains(QStringLiteral("50000")));
        QVERIFY(picked.contains(QStringLiteral("10000")));
        QVERIFY(picked.contains(QStringLiteral("0")));
        QVERIFY(picked.contains(QStringLiteral("NULL")));

        SourceDefinition deptDef;
        deptDef.sql =
            "CREATE FUNCTION fn_dept_avg(p_dept_id INT) RETURNS DECIMAL(10,2)\n"
            "BEGIN\n"
            "  DECLARE v_avg DECIMAL(10,2);\n"
            "  SELECT ROUND(AVG(salary), 2) INTO v_avg FROM employees WHERE dept_id = p_dept_id;\n"
            "  RETURN v_avg;\n"
            "END";
        CatalogNode deptParam;
        deptParam.name = "p_dept_id";
        deptParam.detail = "IN INT";
        deptDef.parameters << deptParam;
        const auto deptSug = analyzeRoutineDebugInputs(deptDef, DatabaseKind::MySQL);
        QCOMPARE(deptSug.tableRefs.size(), 1);
        QCOMPARE(deptSug.tableRefs.front().paramName, QStringLiteral("p_dept_id"));
        QCOMPARE(deptSug.tableRefs.front().table, QStringLiteral("employees"));
        QCOMPARE(deptSug.tableRefs.front().column, QStringLiteral("dept_id"));

        struct SampleDb final : Database {
            QString lastSql;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                lastSql = sql;
                return rows({{10}, {20}, {30}});
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "8.4.7"; }
        } sampleDb;
        ConnectionProfile p;
        p.driver = DatabaseKind::MySQL;
        const auto sampled = sampleDebugInputValues(
            sampleDb, p, "hr_db", deptSug.tableRefs, cancellation(), 5);
        QVERIFY(sampleDb.lastSql.contains(QStringLiteral("SELECT DISTINCT")));
        QVERIFY(sampleDb.lastSql.contains(QStringLiteral("`hr_db`.`employees`")));
        QVERIFY(sampleDb.lastSql.contains(QStringLiteral("LIMIT 5")));
        QCOMPARE(sampled.value("p_dept_id").size(), 3);
    }
};

QTEST_GUILESS_MAIN(DebugP1Test)
#include "debug_p1_test.moc"
