#include "quesail/database.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/firebird_schema_export.hpp"
#include "quesail/navigation_display.hpp"
#include "quesail/table_design.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile sqliteProfile(const QString &path) {
    QFile f(path);
    if (!f.exists()) {
        if (!f.open(QIODevice::WriteOnly))
            throw std::runtime_error(f.errorString().toStdString());
        f.close();
    }
    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = path;
    profile.name = QFileInfo(path).baseName();
    return profile;
}

} // namespace

class DbMonitorTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlGenerationAcrossDialects() {
        // MySQL / MariaDB / TiDB
        for (DatabaseKind k : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB}) {
            QVERIFY(supportsDbMonitor(k));
            QVERIFY(supportsSessionTermination(k));
            QVERIFY(sessionsQuerySql(k).contains(QStringLiteral("information_schema.PROCESSLIST"), Qt::CaseInsensitive));
            QVERIFY(locksQuerySql(k).contains(QStringLiteral("performance_schema.data_lock_waits"), Qt::CaseInsensitive));
            QVERIFY(locksQuerySql(k).contains(QStringLiteral("INNODB_TRX"), Qt::CaseInsensitive));
            QVERIFY(metricsQuerySql(k).contains(QStringLiteral("SHOW GLOBAL STATUS"), Qt::CaseInsensitive));
            QVERIFY(slowQueriesSql(k).contains(QStringLiteral("events_statements_summary_by_digest"), Qt::CaseInsensitive));
        }

        // PostgreSQL
        QVERIFY(supportsDbMonitor(DatabaseKind::PostgreSQL));
        QVERIFY(supportsSessionTermination(DatabaseKind::PostgreSQL));
        QVERIFY(sessionsQuerySql(DatabaseKind::PostgreSQL).contains(QStringLiteral("pg_stat_activity")));
        QVERIFY(sessionsQuerySql(DatabaseKind::PostgreSQL).contains(QStringLiteral("pg_blocking_pids")));
        QVERIFY(locksQuerySql(DatabaseKind::PostgreSQL).contains(QStringLiteral("pg_blocking_pids")));
        QVERIFY(metricsQuerySql(DatabaseKind::PostgreSQL).contains(QStringLiteral("pg_stat_database")));
        QVERIFY(slowQueriesSql(DatabaseKind::PostgreSQL).contains(QStringLiteral("pg_stat_statements")));

        // openGauss / GaussDB / Vastbase (PG 9.2 catalog compatibility)
        for (DatabaseKind k : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb, DatabaseKind::Vastbase}) {
            const QString sess = sessionsQuerySql(k);
            QVERIFY(sess.contains(QStringLiteral("pg_stat_activity")));
            QVERIFY(sess.contains(QStringLiteral("WHEN waiting THEN")));
            QVERIFY(!sess.contains(QStringLiteral("wait_event_type")));
            QVERIFY(!sess.contains(QStringLiteral("backend_type")));
            QVERIFY(!sess.contains(QStringLiteral("pg_blocking_pids")));

            const QString locks = locksQuerySql(k);
            QVERIFY(locks.contains(QStringLiteral("pg_locks")));
            QVERIFY(!locks.contains(QStringLiteral("pg_blocking_pids")));
            QVERIFY(!locks.contains(QStringLiteral("LATERAL")));
            QVERIFY(!locks.contains(QStringLiteral("wait_event")));

            const QString slow = slowQueriesSql(k);
            QVERIFY(slow.contains(QStringLiteral("dbe_perf.statement")));
            QVERIFY(!slow.contains(QStringLiteral("pg_stat_statements")));

            const QString proc = buildSafeSessionProcessListSql(k);
            QVERIFY(proc.contains(QStringLiteral("WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type")));
        }

        // SQL Server
        QVERIFY(supportsDbMonitor(DatabaseKind::SQLServer));
        QVERIFY(supportsSessionTermination(DatabaseKind::SQLServer));
        QVERIFY(sessionsQuerySql(DatabaseKind::SQLServer).contains(QStringLiteral("sys.dm_exec_sessions")));
        QVERIFY(sessionsQuerySql(DatabaseKind::SQLServer).contains(QStringLiteral("sys.dm_exec_requests")));
        QVERIFY(locksQuerySql(DatabaseKind::SQLServer).contains(QStringLiteral("sys.dm_exec_requests")));
        QVERIFY(metricsQuerySql(DatabaseKind::SQLServer).contains(QStringLiteral("sys.dm_os_performance_counters")));
        QVERIFY(slowQueriesSql(DatabaseKind::SQLServer).contains(QStringLiteral("sys.dm_exec_query_stats")));

        // Oracle / OceanBase Oracle
        for (DatabaseKind k : {DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle}) {
            QVERIFY(supportsDbMonitor(k));
            QVERIFY(supportsSessionTermination(k));
            QVERIFY(sessionsQuerySql(k).contains(QStringLiteral("v$session")));
            QVERIFY(sessionsQuerySql(k).contains(QStringLiteral("v$sql")));
            QVERIFY(locksQuerySql(k).contains(QStringLiteral("v$session")));
            QVERIFY(metricsQuerySql(k).contains(QStringLiteral("v$sysstat")));
            QVERIFY(slowQueriesSql(k).contains(QStringLiteral("v$sql")));
        }

        // Dameng DM8 uses V$SESSIONS / V$TRXWAIT / V$SQL_HISTORY
        QVERIFY(supportsDbMonitor(DatabaseKind::Dameng));
        QVERIFY(supportsSessionTermination(DatabaseKind::Dameng));
        QVERIFY(sessionsQuerySql(DatabaseKind::Dameng).contains(QStringLiteral("V$SESSIONS")));
        QVERIFY(locksQuerySql(DatabaseKind::Dameng).contains(QStringLiteral("V$TRXWAIT")));
        QVERIFY(metricsQuerySql(DatabaseKind::Dameng).contains(QStringLiteral("V$SESSIONS")));
        QVERIFY(slowQueriesSql(DatabaseKind::Dameng).contains(QStringLiteral("V$SQL_HISTORY")));

        // SQLite
        QVERIFY(supportsDbMonitor(DatabaseKind::SQLite));
        QVERIFY(!supportsSessionTermination(DatabaseKind::SQLite));
        QVERIFY(sessionsQuerySql(DatabaseKind::SQLite).contains(QStringLiteral("PRAGMA database_list")));
        QVERIFY(metricsQuerySql(DatabaseKind::SQLite).contains(QStringLiteral("pragma_page_count")));
        QVERIFY(metricsQuerySql(DatabaseKind::SQLite).contains(QStringLiteral("pragma_cache_size")));
    }

    void killSessionSqlValidationAndInjection() {
        QCOMPARE(killSessionSql(DatabaseKind::MySQL, QStringLiteral("42"), true),
                 QStringLiteral("KILL QUERY 42"));
        QCOMPARE(killSessionSql(DatabaseKind::MySQL, QStringLiteral("42"), false),
                 QStringLiteral("KILL CONNECTION 42"));
        QCOMPARE(killSessionSql(DatabaseKind::PostgreSQL, QStringLiteral("1024"), true),
                 QStringLiteral("SELECT pg_cancel_backend(1024)"));
        QCOMPARE(killSessionSql(DatabaseKind::PostgreSQL, QStringLiteral("1024"), false),
                 QStringLiteral("SELECT pg_terminate_backend(1024)"));
        QCOMPARE(killSessionSql(DatabaseKind::SQLServer, QStringLiteral("77"), false),
                 QStringLiteral("KILL 77"));
        QCOMPARE(killSessionSql(DatabaseKind::Oracle, QStringLiteral("12,345"), true),
                 QStringLiteral("ALTER SYSTEM CANCEL SQL '12,345'"));
        QCOMPARE(killSessionSql(DatabaseKind::Oracle, QStringLiteral("12,345"), false),
                 QStringLiteral("ALTER SYSTEM KILL SESSION '12,345' IMMEDIATE"));
        QCOMPARE(killSessionSql(DatabaseKind::Dameng, QStringLiteral("140123456"), false),
                 QStringLiteral("CALL SP_CLOSE_SESSION(140123456)"));

        const QStringList badInputs{
            QStringLiteral("1; DROP TABLE x"),
            QStringLiteral("1 OR 1=1"),
            QStringLiteral("12' --"),
            QStringLiteral("-5"),
            QStringLiteral("0"),
            QStringLiteral(""),
            QStringLiteral("   "),
            QStringLiteral("abc"),
            QStringLiteral("12 34"),
        };
        for (DatabaseKind k : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::SQLServer,
                               DatabaseKind::Oracle, DatabaseKind::SQLite}) {
            for (const QString &bad : badInputs) {
                QVERIFY_EXCEPTION_THROWN(killSessionSql(k, bad, true), std::invalid_argument);
                QVERIFY_EXCEPTION_THROWN(killSessionSql(k, bad, false), std::invalid_argument);
            }
        }

        // Oracle specifically requires sid,serial#
        QVERIFY_EXCEPTION_THROWN(killSessionSql(DatabaseKind::Oracle, QStringLiteral("123"), false),
                                 std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(killSessionSql(DatabaseKind::Oracle, QStringLiteral("12,34,56"), false),
                                 std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(killSessionSql(DatabaseKind::Oracle, QStringLiteral("0,12"), false),
                                 std::invalid_argument);
        QVERIFY_EXCEPTION_THROWN(killSessionSql(DatabaseKind::Oracle, QStringLiteral("12,34; DROP TABLE x"), false),
                                 std::invalid_argument);
    }

    void blockingTreeMultiLevelAndDeadlock() {
        // 1. Multi-level blocking chain: 10 -> 20 -> 30 and 10 -> 21
        QVector<DbLockEdge> chain;
        chain.append({QStringLiteral("20"), QStringLiteral("10"), QStringLiteral("db.orders"),
                      QStringLiteral("RECORD"), 1500, QStringLiteral("UPDATE orders SET a=1"),
                      QStringLiteral("SELECT * FROM orders FOR UPDATE")});
        chain.append({QStringLiteral("21"), QStringLiteral("10"), QStringLiteral("db.orders"),
                      QStringLiteral("RECORD"), 900, QStringLiteral("DELETE FROM orders"),
                      QStringLiteral("SELECT * FROM orders FOR UPDATE")});
        chain.append({QStringLiteral("30"), QStringLiteral("20"), QStringLiteral("db.items"),
                      QStringLiteral("RECORD"), 400, QStringLiteral("UPDATE items SET b=2"),
                      QStringLiteral("UPDATE orders SET a=1")});

        const auto roots = buildBlockingTree(chain);
        QCOMPARE(roots.size(), 1);
        QCOMPARE(roots[0].sessionId, QStringLiteral("10"));
        QVERIFY(!roots[0].cycleDetected);
        QCOMPARE(roots[0].children.size(), 2);
        QCOMPARE(roots[0].children[0].sessionId, QStringLiteral("20"));
        QCOMPARE(roots[0].children[0].children.size(), 1);
        QCOMPARE(roots[0].children[0].children[0].sessionId, QStringLiteral("30"));
        QCOMPARE(roots[0].children[1].sessionId, QStringLiteral("21"));

        // 2. Pure deadlock cycle: 100 -> 200 -> 100
        QVector<DbLockEdge> cycle;
        cycle.append({QStringLiteral("200"), QStringLiteral("100"), QStringLiteral("row1"),
                      QStringLiteral("X"), 500, QStringLiteral("SQL_200"), QStringLiteral("SQL_100")});
        cycle.append({QStringLiteral("100"), QStringLiteral("200"), QStringLiteral("row2"),
                      QStringLiteral("X"), 600, QStringLiteral("SQL_100"), QStringLiteral("SQL_200")});

        const auto cycleRoots = buildBlockingTree(cycle);
        QCOMPARE(cycleRoots.size(), 1);
        QCOMPARE(cycleRoots[0].sessionId, QStringLiteral("100"));
        QVERIFY(cycleRoots[0].cycleDetected);
        QCOMPARE(cycleRoots[0].children.size(), 1);
        QCOMPARE(cycleRoots[0].children[0].sessionId, QStringLiteral("200"));
        QCOMPARE(cycleRoots[0].children[0].children.size(), 1);
        QCOMPARE(cycleRoots[0].children[0].children[0].sessionId, QStringLiteral("100"));
        QVERIFY(cycleRoots[0].children[0].children[0].cycleDetected);
        QVERIFY(cycleRoots[0].children[0].children[0].children.isEmpty());

        // 3. Root leading into a cycle: 1 -> 2 -> 3 -> 2
        QVector<DbLockEdge> tailCycle;
        tailCycle.append({QStringLiteral("2"), QStringLiteral("1"), QStringLiteral("r1"),
                          QStringLiteral("X"), 100, QStringLiteral("q2"), QStringLiteral("q1")});
        tailCycle.append({QStringLiteral("3"), QStringLiteral("2"), QStringLiteral("r2"),
                          QStringLiteral("X"), 200, QStringLiteral("q3"), QStringLiteral("q2")});
        tailCycle.append({QStringLiteral("2"), QStringLiteral("3"), QStringLiteral("r3"),
                          QStringLiteral("X"), 300, QStringLiteral("q2"), QStringLiteral("q3")});

        const auto tailRoots = buildBlockingTree(tailCycle);
        QCOMPARE(tailRoots.size(), 1);
        QCOMPARE(tailRoots[0].sessionId, QStringLiteral("1"));
        QVERIFY(!tailRoots[0].cycleDetected);
        QCOMPARE(tailRoots[0].children.size(), 1);
        const auto &node2 = tailRoots[0].children[0];
        QCOMPARE(node2.sessionId, QStringLiteral("2"));
        QCOMPARE(node2.children.size(), 1);
        const auto &node3 = node2.children[0];
        QCOMPARE(node3.sessionId, QStringLiteral("3"));
        QCOMPARE(node3.children.size(), 1);
        QCOMPARE(node3.children[0].sessionId, QStringLiteral("2"));
        QVERIFY(node3.children[0].cycleDetected);
        QVERIFY(node3.children[0].children.isEmpty());
    }

    void sqliteLiveCollectSnapshot() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile profile = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("monitor.db")));

        {
            auto db = connectDatabase(profile);
            const auto r1 = db->execute(QStringLiteral("CREATE TABLE t (id INTEGER PRIMARY KEY, val TEXT)"),
                                        {}, cancellation());
            QVERIFY2(r1.error.isEmpty(), qPrintable(r1.error));
            const auto r2 = db->execute(QStringLiteral("INSERT INTO t VALUES (1, 'hello')"),
                                        {}, cancellation());
            QVERIFY2(r2.error.isEmpty(), qPrintable(r2.error));
        }

        const DbMonitorSnapshot snap = collectDbMonitorSnapshot(profile);
        QVERIFY(!snap.cancelled);
        QVERIFY2(snap.warnings.isEmpty(), qPrintable(snap.warnings.join(QStringLiteral("; "))));
        QVERIFY(snap.metrics.capturedAtUtcMs > 0);
        QVERIFY(snap.metrics.activeConnections >= 1);
        QCOMPARE(snap.metrics.blockedSessions, qint64(0));
        QVERIFY(!snap.sessions.isEmpty());
        QCOMPARE(snap.sessions[0].database, QStringLiteral("main"));
        QVERIFY(snap.locks.isEmpty());
        QVERIFY(snap.blockingTree.isEmpty());

        auto cancelledToken = cancellation();
        cancelledToken->store(true);
        const DbMonitorSnapshot cancelledSnap = collectDbMonitorSnapshot(profile, cancelledToken);
        QVERIFY(cancelledSnap.cancelled);
    }

    void authCircuitBreakerAndMonitorPauseRules() {
        QVERIFY(isAuthenticationFailureError(QStringLiteral("Access denied for user 'root'@'10.0.0.1' (using password: YES)")));
        QVERIFY(isAuthenticationFailureError(QStringLiteral("ERROR 1045 (28000): bad password")));
        QVERIFY(isAuthenticationFailureError(QStringLiteral("FATAL: password authentication failed for user \"app\" (28P01)")));
        QVERIFY(isAuthenticationFailureError(QStringLiteral("ORA-01017: invalid username/password; logon denied")));
        QVERIFY(isAuthenticationFailureError(QStringLiteral("Login failed for user 'sa'. (18456)")));
        QVERIFY(isAuthenticationFailureError(QStringLiteral("数据库认证失败：密码错误")));
        QVERIFY(!isAuthenticationFailureError(QStringLiteral("Query execution timeout")));
        QVERIFY(!isAuthenticationFailureError(QStringLiteral("syntax error at or near 'SELECT'")));
        QVERIFY(!isAuthenticationFailureError(QString()));

        // Auth error pauses immediately on 1st failure.
        QVERIFY(shouldPauseMonitorAutoRefresh(true, QStringLiteral("Access denied for user 'u' (1045)"), 1, 3));
        // Disconnect pauses immediately.
        QVERIFY(shouldPauseMonitorAutoRefresh(true, QStringLiteral("MySQL server has gone away"), 1, 3));
        // Generic transient error waits until maxConsecutiveErrors.
        QVERIFY(!shouldPauseMonitorAutoRefresh(true, QStringLiteral("Lock wait timeout exceeded"), 1, 3));
        QVERIFY(!shouldPauseMonitorAutoRefresh(true, QStringLiteral("Lock wait timeout exceeded"), 2, 3));
        QVERIFY(shouldPauseMonitorAutoRefresh(true, QStringLiteral("Lock wait timeout exceeded"), 3, 3));
    }

    void dorisAndOlapDropIndexIncludesOnTable() {
        for (const DatabaseKind kind : {DatabaseKind::Doris, DatabaseKind::SelectDb,
                                        DatabaseKind::StarRocks, DatabaseKind::GBase8a}) {
            ConnectionProfile profile;
            profile.driver = kind;
            CatalogNode idx;
            idx.kind = QStringLiteral("index");
            idx.database = QStringLiteral("repro41446");
            idx.object = QStringLiteral("orders_check");
            idx.name = QStringLiteral("orders_check_order_id_IDX");
            const QString sql = tableObjectDropPreviewSql(profile, idx);
            QVERIFY2(sql.contains(QStringLiteral(" ON ")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("orders_check_order_id_IDX")), qPrintable(sql));
            QVERIFY2(sql.contains(QStringLiteral("orders_check")), qPrintable(sql));
        }
    }

    void edgeWhitespaceIdentifierHelpersAndFirebirdViewSql() {
        QVERIFY(hasEdgeWhitespace(QStringLiteral(" TEST_DGR")));
        QVERIFY(hasEdgeWhitespace(QStringLiteral("TEST_DGR ")));
        QVERIFY(!hasEdgeWhitespace(QStringLiteral("TEST_DGR")));
        QVERIFY(!hasEdgeWhitespace(QString()));
        QCOMPARE(formatEdgeWhitespaceIdentifierLabel(QStringLiteral(" TEST_DGR")),
                 QStringLiteral("\" TEST_DGR\""));
        QCOMPARE(formatEdgeWhitespaceIdentifierLabel(QStringLiteral(" \"A\"")),
                 QStringLiteral("\" \"\"A\"\"\""));
        QVERIFY(formatEdgeWhitespaceIdentifierLabel(QStringLiteral("TEST_DGR")).isEmpty());

        const QString fbViewsSql = buildFirebirdViewsCatalogSql(false);
        QVERIFY(fbViewsSql.contains(QStringLiteral("TRIM(TRAILING FROM RDB$RELATION_NAME)")));
        QVERIFY(!fbViewsSql.contains(QStringLiteral("TRIM(RDB$RELATION_NAME)")));
    }
};

QTEST_GUILESS_MAIN(DbMonitorTest)
#include "db_monitor_test.moc"
