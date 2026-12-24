// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_profile_page.hpp"
#include "quesail/doris_profile_analyzer.hpp"

#include <QApplication>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

namespace {

bool hasDiagnosticCode(const DorisProfileReport &report, const QString &code, QString *severityOut = nullptr) {
    for (int i = 0; i < int(report.diagnostics.size()); ++i) {
        if (report.diagnostics.at(i).code == code) {
            if (severityOut)
                *severityOut = report.diagnostics.at(i).severity;
            return true;
        }
    }
    return false;
}

} // namespace

class DorisProfileTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlBuildersAndValidation() {
        QCOMPARE(buildDorisExplainSql(QStringLiteral("SELECT 1"), DorisExplainMode::Normal),
                 QStringLiteral("EXPLAIN SELECT 1;"));
        QCOMPARE(buildDorisExplainSql(QStringLiteral("  SELECT * FROM t;  "), DorisExplainMode::Verbose),
                 QStringLiteral("EXPLAIN VERBOSE SELECT * FROM t;"));
        QCOMPARE(buildDorisExplainSql(QStringLiteral("SELECT * FROM t;;"), DorisExplainMode::Graph),
                 QStringLiteral("EXPLAIN GRAPH SELECT * FROM t;"));
        QCOMPARE(buildDorisExplainSql(QStringLiteral("SELECT count(*) FROM t"), DorisExplainMode::Analyze),
                 QStringLiteral("EXPLAIN ANALYZE SELECT count(*) FROM t;"));

        QVERIFY_EXCEPTION_THROWN(buildDorisExplainSql(QString{}, DorisExplainMode::Normal), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisExplainSql(QStringLiteral("   ;  "), DorisExplainMode::Analyze), std::runtime_error);
        QString withNul = QStringLiteral("SELECT ");
        withNul.append(QChar(0));
        withNul.append(QLatin1Char('1'));
        QVERIFY_EXCEPTION_THROWN(buildDorisExplainSql(withNul, DorisExplainMode::Normal), std::runtime_error);

        QCOMPARE(buildDorisShowQueryProfileSql(), QStringLiteral("SHOW QUERY PROFILE '/';"));
        QCOMPARE(buildDorisShowQueryProfileSql(QStringLiteral("   ")), QStringLiteral("SHOW QUERY PROFILE '/';"));
        QCOMPARE(buildDorisShowQueryProfileSql(QStringLiteral("3f4c2b1a9e8d7c6b-5a4b3c2d1e0f9a8b")),
                 QStringLiteral("SHOW QUERY PROFILE '/3f4c2b1a9e8d7c6b-5a4b3c2d1e0f9a8b';"));

        QVERIFY_EXCEPTION_THROWN(buildDorisShowQueryProfileSql(QStringLiteral("../etc")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisShowQueryProfileSql(QStringLiteral("abc'; DROP TABLE x;--")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisShowQueryProfileSql(QStringLiteral("id with space")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisShowQueryProfileSql(QStringLiteral("a/b")), std::runtime_error);

        QCOMPARE(buildDorisEnableProfileSessionSql(true), QStringLiteral("SET enable_profile = true;"));
        QCOMPARE(buildDorisEnableProfileSessionSql(false), QStringLiteral("SET enable_profile = false;"));
    }

    void parseQueryProfileList() {
        QueryResult r;
        r.columns = QStringList{
            QStringLiteral("QueryId"), QStringLiteral("User"), QStringLiteral("DefaultDb"),
            QStringLiteral("SqlStatement"), QStringLiteral("QueryState"),
            QStringLiteral("StartTime"), QStringLiteral("EndTime"), QStringLiteral("TotalTime")
        };
        r.rows.append(QVector<QVariant>{
            QStringLiteral("q-1001-abcd"), QStringLiteral("admin"), QStringLiteral("analytics"),
            QStringLiteral("SELECT count(*) FROM orders"), QStringLiteral("EOF"),
            QStringLiteral("2026-12-24 10:00:00"), QStringLiteral("2026-12-24 10:00:02"),
            QStringLiteral("2150ms")
        });

        const auto list = parseDorisQueryProfileList(r);
        QCOMPARE(int(list.size()), 1);
        QCOMPARE(list.at(0).queryId, QStringLiteral("q-1001-abcd"));
        QCOMPARE(list.at(0).user, QStringLiteral("admin"));
        QCOMPARE(list.at(0).defaultDb, QStringLiteral("analytics"));
        QCOMPARE(list.at(0).queryState, QStringLiteral("EOF"));
        QCOMPARE(list.at(0).totalTimeMs, QStringLiteral("2150ms"));
        QCOMPARE(list.at(0).sqlStmt, QStringLiteral("SELECT count(*) FROM orders"));

        // Alternate column aliases
        QueryResult alt;
        alt.columns = QStringList{
            QStringLiteral("Id"), QStringLiteral("Database"), QStringLiteral("Sql"),
            QStringLiteral("State"), QStringLiteral("TotalTimeMs")
        };
        alt.rows.append(QVector<QVariant>{
            QStringLiteral("q-2002"), QStringLiteral("ods"),
            QStringLiteral("SELECT 1"), QStringLiteral("RUNNING"), QStringLiteral("420")
        });
        const auto altList = parseDorisQueryProfileList(alt);
        QCOMPARE(int(altList.size()), 1);
        QCOMPARE(altList.at(0).queryId, QStringLiteral("q-2002"));
        QCOMPARE(altList.at(0).defaultDb, QStringLiteral("ods"));
        QCOMPARE(altList.at(0).queryState, QStringLiteral("RUNNING"));
        QCOMPARE(altList.at(0).totalTimeMs, QStringLiteral("420"));
    }

    void analyzeAllSixDiagnostics() {
        const QString fixture = QStringLiteral(R"(
PLAN FRAGMENT 0
  MaterializedView mv_daily_sales chosen=false reason=expression_mismatch
  1:HASH JOIN [BROADCAST]
    join op: INNER JOIN [BROADCAST]
    cardinality=250000
    RowsReturned: 250000
    Active: 1.5s, % non-child: 55.0%
    SpillWriteBytes: 256.5 MB

PLAN FRAGMENT 1
  0:VOlapScanNode
    TABLE: ods_orders
    rollup: ods_orders
    PREAGGREGATION: OFF
    PREDICATES: user_name LIKE '%alice%'
    partitions=12/12, tablets=96/96
    RowsRead: 1200000
    RowsReturned: 180000
    BytesRead: 512.00 MB
    Active: 900.0ms, % non-child: 45.0%
    ExecTime: avg 120ms, max 960ms, min 40ms
)");

        const DorisProfileReport report = analyzeDorisExplainOrProfileText(fixture);
        QVERIFY(int(report.operators.size()) >= 2);
        QVERIFY(report.totalTimeMs >= 2000.0);
        QVERIFY(report.totalRowsRead >= 1200000);
        QVERIFY(report.hasBroadcastJoin);
        QVERIFY(!report.hasMvRewrite);
        QVERIFY(report.beSkewRatio >= 7.9);

        QString sev;
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_FULL_PARTITION_SCAN"), &sev));
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_PREFIX_INDEX_MISS"), &sev));
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_MV_REWRITE_MISS"), &sev));
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_LARGE_BROADCAST_JOIN"), &sev));
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_BE_SKEW"), &sev));
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_SPILL_TO_DISK"), &sev));
        QCOMPARE(sev, QStringLiteral("critical"));

        // Ensure critical diagnostics sort ahead of warning/info
        QCOMPARE(report.diagnostics.first().severity, QStringLiteral("critical"));
        QVERIFY(!report.summaryText.isEmpty());
    }

    void analyzeInstanceListSkewAndNoFalseSpill() {
        const QString fixture = QStringLiteral(R"(
Query Profile:
  enable_spill = true
  SpillWriteBytes: 0.00 B
  SpillFileCount: 0
  RevocableMemory: 0 B
  Fragment 0:
    Instance inst-1 (host=10.0.0.1:9060): ExecTime: 100ms
    Instance inst-2 (host=10.0.0.2:9060): ExecTime: 120ms
    Instance inst-3 (host=10.0.0.3:9060): ExecTime: 110ms
    Instance inst-4 (host=10.0.0.4:9060): ExecTime: 1.5s
)");

        const DorisProfileReport report = analyzeDorisExplainOrProfileText(fixture);
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_SPILL_TO_DISK")));
        QString skewSev;
        QVERIFY(hasDiagnosticCode(report, QStringLiteral("PROF_BE_SKEW"), &skewSev));
        QVERIFY(report.beSkewRatio >= 3.0);
        QVERIFY(skewSev == QStringLiteral("warning") || skewSev == QStringLiteral("critical"));
    }

    void analyzePositiveMvRewriteHit() {
        const QString healthy = QStringLiteral(R"(
PLAN FRAGMENT 0
  MaterializedView mv_orders_hourly chosen=true
  OLAP_SCAN_NODE (id=0):(Active: 35.5ms, % non-child: 100.0%)
    TABLE: mv_orders_hourly
    PREAGGREGATION: ON
    key: [dt]
    PREDICATES: dt = '2026-12-24'
    partitions=1/30, tablets=4/120
    RowsRead: 4200
    RowsReturned: 120
    BytesRead: 1.25 MB
    SpillWriteBytes: 0.00 B
)");

        const DorisProfileReport report = analyzeDorisExplainOrProfileText(healthy);
        QCOMPARE(int(report.operators.size()), 1);
        QVERIFY(report.hasMvRewrite);
        QVERIFY(!report.hasBroadcastJoin);
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_FULL_PARTITION_SCAN")));
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_PREFIX_INDEX_MISS")));
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_MV_REWRITE_MISS")));
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_LARGE_BROADCAST_JOIN")));
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_BE_SKEW")));
        QVERIFY(!hasDiagnosticCode(report, QStringLiteral("PROF_SPILL_TO_DISK")));
        QCOMPARE(int(report.diagnostics.size()), 0);
        QCOMPARE(report.operators.at(0).partitionsSelected, 1);
        QCOMPARE(report.operators.at(0).partitionsTotal, 30);
    }

    void analyzeEmptyText() {
        const DorisProfileReport report = analyzeDorisExplainOrProfileText(QStringLiteral("   \n  "));
        QCOMPARE(int(report.operators.size()), 0);
        QCOMPARE(int(report.diagnostics.size()), 0);
        QVERIFY(!report.summaryText.isEmpty());
    }

    void desktopPageOfflineAnalysisAndCallbacks() {
        QString lastPreviewSql;
        QString lastActionSql;
        QString lastFetchSql;
        QString lastStatus;

        ui::DorisPageHost host;
        host.previewSql = [&](const QString &, const QString &sql, const QString &) {
            lastPreviewSql = sql;
        };
        host.runSqlAction = [&](const QString &, const QString &sql, const QString &) {
            lastActionSql = sql;
        };
        host.runFetchSql = [&](const QString &,
                               const QString &,
                               const QString &sql,
                               int,
                               std::function<void(const QueryResult &)> cb) {
            lastFetchSql = sql;
            QueryResult res;
            if (sql.contains(QStringLiteral("SHOW QUERY PROFILE '/'"))) {
                res.columns = QStringList{
                    QStringLiteral("QueryId"), QStringLiteral("User"),
                    QStringLiteral("DefaultDb"), QStringLiteral("SqlStatement"),
                    QStringLiteral("QueryState"), QStringLiteral("StartTime"),
                    QStringLiteral("TotalTime")
                };
                res.rows.append(QVector<QVariant>{
                    QStringLiteral("qid-9001"), QStringLiteral("root"),
                    QStringLiteral("demo"), QStringLiteral("SELECT * FROM t"),
                    QStringLiteral("EOF"), QStringLiteral("2026-12-24 10:00:00"),
                    QStringLiteral("120ms")
                });
            } else {
                res.columns = QStringList{QStringLiteral("Explain String")};
                res.rows.append(QVector<QVariant>{QStringLiteral("0:VOlapScanNode")});
                res.rows.append(QVector<QVariant>{QStringLiteral("  partitions=6/6")});
                res.rows.append(QVector<QVariant>{QStringLiteral("  PREAGGREGATION: OFF")});
                res.rows.append(QVector<QVariant>{QStringLiteral("  Active: 88ms")});
            }
            if (cb)
                cb(res);
        };
        host.setStatus = [&](const QString &text, const QString &) {
            lastStatus = text;
        };

        ui::DorisProfilePage page(host);

        // Offline analysis
        page.setAnalyzeInputText(QStringLiteral(R"(
0:VOlapScanNode
  partitions=4/4
  PREAGGREGATION: OFF
  Active: 50ms
1:HASH JOIN [BROADCAST]
  cardinality=200000
  SpillWriteBytes: 64 MB
  MaterializedView mv_a chosen=false
  ExecTime: avg 100ms, max 500ms, min 20ms
)"));
        page.runLocalAnalysis();
        QVERIFY(page.operatorRowCount() >= 2);
        QCOMPARE(page.diagnosticRowCount(), 6);

        // Explain preview & execute callback
        auto *sqlEdit = page.findChild<QPlainTextEdit *>(QStringLiteral("dorisProfileExplainSqlInput"));
        QVERIFY(sqlEdit != nullptr);
        sqlEdit->setPlainText(QStringLiteral("SELECT * FROM orders"));

        auto *previewBtn = page.findChild<QPushButton *>(QStringLiteral("dorisProfilePreviewExplainBtn"));
        QVERIFY(previewBtn != nullptr);
        previewBtn->click();
        QVERIFY(lastPreviewSql.startsWith(QStringLiteral("EXPLAIN")));

        auto *execBtn = page.findChild<QPushButton *>(QStringLiteral("dorisProfileExecExplainBtn"));
        QVERIFY(execBtn != nullptr);
        execBtn->click();
        QVERIFY(lastFetchSql.startsWith(QStringLiteral("EXPLAIN")));
        QVERIFY(page.operatorRowCount() >= 1);
        QVERIFY(page.diagnosticRowCount() >= 2);

        // Refresh profile list
        auto *refreshBtn = page.findChild<QPushButton *>(QStringLiteral("dorisProfileRefreshListBtn"));
        QVERIFY(refreshBtn != nullptr);
        refreshBtn->click();
        QCOMPARE(lastFetchSql, QStringLiteral("SHOW QUERY PROFILE '/';"));

        auto *listTable = page.findChild<QTableWidget *>(QStringLiteral("dorisProfileListTable"));
        QVERIFY(listTable != nullptr);
        QCOMPARE(listTable->rowCount(), 1);

        // Toggle enable_profile
        auto *applyBtn = page.findChild<QPushButton *>(QStringLiteral("dorisProfileApplyToggleBtn"));
        QVERIFY(applyBtn != nullptr);
        applyBtn->click();
        QCOMPARE(lastActionSql, QStringLiteral("SET enable_profile = true;"));

        page.setBusy(true);
        QVERIFY(!execBtn->isEnabled());
        page.setBusy(false);
        QVERIFY(execBtn->isEnabled());

        page.refreshThemeStyles();
        QVERIFY(!lastStatus.isEmpty());
    }
};

QTEST_MAIN(DorisProfileTest)
#include "doris_profile_test.moc"
