// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_mv_page.hpp"
#include "quesail/doris_mv_ops.hpp"

#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

class DorisMvTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlBuilders() {
        QCOMPARE(buildDorisShowAsyncMvsSql(), QStringLiteral("SHOW MATERIALIZED VIEWS;"));
        QCOMPARE(buildDorisShowAsyncMvsSql(QStringLiteral("analytics")),
                 QStringLiteral("SELECT * FROM mv_infos('database'='analytics');"));
        QCOMPARE(buildDorisShowAsyncMvsSql(QStringLiteral("o'd\\b")),
                 QStringLiteral("SELECT * FROM mv_infos('database'='o''d\\\\b');"));

        QCOMPARE(buildDorisShowMvTasksSql(),
                 QStringLiteral("SELECT * FROM tasks('type'='mv') ORDER BY CreateTime DESC LIMIT 100;"));
        QCOMPARE(buildDorisShowMvTasksSql(QStringLiteral("mv_job'1"), 0),
                 QStringLiteral("SELECT * FROM tasks('type'='mv') WHERE JobName = 'mv_job''1' ORDER BY CreateTime DESC LIMIT 1;"));
        QCOMPARE(buildDorisShowMvTasksSql(QString{}, 999),
                 QStringLiteral("SELECT * FROM tasks('type'='mv') ORDER BY CreateTime DESC LIMIT 500;"));

        DorisAsyncMvCreateSpec spec;
        spec.dbName = QStringLiteral("dw");
        spec.mvName = QStringLiteral("mv_orders");
        spec.buildMode = QStringLiteral("deferred");
        spec.refreshMethod = QStringLiteral("complete");
        spec.refreshTrigger = QStringLiteral("on schedule");
        spec.scheduleIntervalValue = 15;
        spec.scheduleIntervalUnit = QStringLiteral("minute");
        spec.partitionBy = QStringLiteral("date_trunc(`dt`, 'day')");
        spec.distributedBy = QStringLiteral("order_id");
        spec.buckets = 16;
        spec.replicationNum = 3;
        spec.comment = QStringLiteral("daily 'orders'");
        spec.querySql = QStringLiteral("SELECT dt, order_id, SUM(amount) FROM orders GROUP BY dt, order_id;  ");

        const QString ddl = buildDorisCreateAsyncMvSql(spec);
        QVERIFY(ddl.contains(QStringLiteral("CREATE MATERIALIZED VIEW `dw`.`mv_orders`")));
        QVERIFY(ddl.contains(QStringLiteral("BUILD DEFERRED REFRESH COMPLETE ON SCHEDULE EVERY 15 MINUTE")));
        QVERIFY(ddl.contains(QStringLiteral("COMMENT 'daily ''orders'''")));
        QVERIFY(ddl.contains(QStringLiteral("PARTITION BY (date_trunc(`dt`, 'day'))")));
        QVERIFY(ddl.contains(QStringLiteral("DISTRIBUTED BY HASH(order_id) BUCKETS 16")));
        QVERIFY(ddl.contains(QStringLiteral("\"replication_num\" = \"3\"")));
        QVERIFY(ddl.contains(QStringLiteral("AS\nSELECT dt, order_id, SUM(amount) FROM orders GROUP BY dt, order_id;")));
        QVERIFY(!ddl.contains(QStringLiteral(";;")));

        DorisAsyncMvCreateSpec manualSpec;
        manualSpec.mvName = QStringLiteral("mv_simple");
        manualSpec.querySql = QStringLiteral("SELECT 1 AS c");
        const QString manualDdl = buildDorisCreateAsyncMvSql(manualSpec);
        QVERIFY(manualDdl.contains(QStringLiteral("CREATE MATERIALIZED VIEW `mv_simple`")));
        QVERIFY(manualDdl.contains(QStringLiteral("BUILD IMMEDIATE REFRESH AUTO ON MANUAL")));
        QVERIFY(manualDdl.contains(QStringLiteral("DISTRIBUTED BY RANDOM BUCKETS 8")));

        DorisAsyncMvCreateSpec commitSpec;
        commitSpec.mvName = QStringLiteral("mv_commit");
        commitSpec.refreshTrigger = QStringLiteral("ON COMMIT");
        commitSpec.distributedBy = QStringLiteral("RANDOM");
        commitSpec.querySql = QStringLiteral("SELECT * FROM t");
        const QString commitDdl = buildDorisCreateAsyncMvSql(commitSpec);
        QVERIFY(commitDdl.contains(QStringLiteral("REFRESH AUTO ON COMMIT")));
        QVERIFY(commitDdl.contains(QStringLiteral("DISTRIBUTED BY RANDOM BUCKETS 8")));

        QCOMPARE(buildDorisRefreshMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders"), false),
                 QStringLiteral("REFRESH MATERIALIZED VIEW `dw`.`mv_orders` AUTO;"));
        QCOMPARE(buildDorisRefreshMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders"), true),
                 QStringLiteral("REFRESH MATERIALIZED VIEW `dw`.`mv_orders` COMPLETE;"));
        QCOMPARE(buildDorisRefreshMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders"), true,
                                        QStringList{QStringLiteral("p202601"), QStringLiteral(" p202602 ")}),
                 QStringLiteral("REFRESH MATERIALIZED VIEW `dw`.`mv_orders` PARTITIONS (`p202601`, `p202602`);"));

        QCOMPARE(buildDorisPauseMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders")),
                 QStringLiteral("PAUSE MATERIALIZED VIEW JOB ON `dw`.`mv_orders`;"));
        QCOMPARE(buildDorisResumeMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders")),
                 QStringLiteral("RESUME MATERIALIZED VIEW JOB ON `dw`.`mv_orders`;"));

        QCOMPARE(buildDorisCancelMvTaskSql(QStringLiteral("dw"), QStringLiteral("mv_orders")),
                 QStringLiteral("CANCEL MATERIALIZED VIEW TASK ON `dw`.`mv_orders`;"));
        QCOMPARE(buildDorisCancelMvTaskSql(QStringLiteral("dw"), QStringLiteral("mv_orders"),
                                           QStringLiteral("123456")),
                 QStringLiteral("CANCEL MATERIALIZED VIEW TASK 123456 ON `dw`.`mv_orders`;"));
        QCOMPARE(buildDorisCancelMvTaskSql(QStringLiteral("dw"), QStringLiteral("mv_orders"),
                                           QStringLiteral("task_01")),
                 QStringLiteral("CANCEL MATERIALIZED VIEW TASK `task_01` ON `dw`.`mv_orders`;"));

        QCOMPARE(buildDorisDropAsyncMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders"), true),
                 QStringLiteral("DROP MATERIALIZED VIEW IF EXISTS `dw`.`mv_orders`;"));
        QCOMPARE(buildDorisDropAsyncMvSql(QStringLiteral("dw"), QStringLiteral("mv_orders"), false),
                 QStringLiteral("DROP MATERIALIZED VIEW `dw`.`mv_orders`;"));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(buildDorisShowAsyncMvsSql(QStringLiteral("bad\ndb")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisShowMvTasksSql(QStringLiteral("bad\njob"), 10), std::runtime_error);

        DorisAsyncMvCreateSpec spec;
        spec.mvName = QStringLiteral("mv_valid");
        spec.querySql = QStringLiteral("SELECT 1");

        DorisAsyncMvCreateSpec bad = spec;
        bad.mvName = QString{};
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.querySql = QStringLiteral("   ; ; ");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.buildMode = QStringLiteral("LAZY");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.refreshMethod = QStringLiteral("INCREMENTAL");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.refreshTrigger = QStringLiteral("ON TIMER");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.refreshTrigger = QStringLiteral("ON SCHEDULE");
        bad.scheduleIntervalUnit = QStringLiteral("SECOND");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.refreshTrigger = QStringLiteral("ON SCHEDULE");
        bad.scheduleIntervalValue = 0;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.buckets = 0;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        bad = spec;
        bad.replicationNum = 0;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateAsyncMvSql(bad), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildDorisRefreshMvSql(QStringLiteral("dw"), QString{}, true),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisPauseMvSql(QStringLiteral("dw"), QString{}),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisResumeMvSql(QStringLiteral("dw"), QString{}),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisCancelMvTaskSql(QStringLiteral("dw"), QString{}),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisDropAsyncMvSql(QStringLiteral("dw"), QString{}, true),
                                 std::runtime_error);
    }

    void parseAsyncMvs() {
        // 1. mv_infos schema (mixed case)
        QueryResult mvInfos;
        mvInfos.columns = QStringList{
            QStringLiteral("ID"),
            QStringLiteral("Name"),
            QStringLiteral("JobName"),
            QStringLiteral("State"),
            QStringLiteral("SchemaChangeDetail"),
            QStringLiteral("RefreshState"),
            QStringLiteral("RefreshInfo"),
            QStringLiteral("QuerySql"),
            QStringLiteral("MvPartitionInfo"),
            QStringLiteral("SyncWithBaseTables"),
            QStringLiteral("LastRefreshTime"),
            QStringLiteral("ErrorMsg")};
        mvInfos.rows.append(QVector<QVariant>{
            QStringLiteral("1001"),
            QStringLiteral("mv_sales"),
            QStringLiteral("inner_mtmv_1001"),
            QStringLiteral("NORMAL"),
            QString{},
            QStringLiteral("SUCCESS"),
            QStringLiteral("AUTO ON MANUAL"),
            QStringLiteral("SELECT * FROM sales"),
            QStringLiteral("RANGE"),
            QStringLiteral("true"),
            QStringLiteral("2026-12-24 07:00:00"),
            QString{}});

        const QVector<DorisAsyncMvInfo> parsedInfos = parseDorisAsyncMvs(mvInfos);
        QCOMPARE(int(parsedInfos.size()), 1);
        QCOMPARE(parsedInfos.at(0).id, QStringLiteral("1001"));
        QCOMPARE(parsedInfos.at(0).name, QStringLiteral("mv_sales"));
        QCOMPARE(parsedInfos.at(0).jobName, QStringLiteral("inner_mtmv_1001"));
        QCOMPARE(parsedInfos.at(0).state, QStringLiteral("NORMAL"));
        QCOMPARE(parsedInfos.at(0).refreshState, QStringLiteral("SUCCESS"));
        QCOMPARE(parsedInfos.at(0).querySql, QStringLiteral("SELECT * FROM sales"));
        QVERIFY(parsedInfos.at(0).syncWithBaseTables);
        QCOMPARE(parsedInfos.at(0).lastRefreshTime, QStringLiteral("2026-12-24 07:00:00"));

        // 2. SHOW MATERIALIZED VIEWS fallback schema
        QueryResult showMvs;
        showMvs.columns = QStringList{
            QStringLiteral("MaterializedViewId"),
            QStringLiteral("MaterializedViewName"),
            QStringLiteral("State"),
            QStringLiteral("RefreshType"),
            QStringLiteral("Text"),
            QStringLiteral("PartitionType"),
            QStringLiteral("SyncWithBaseTables"),
            QStringLiteral("Msg")};
        showMvs.rows.append(QVector<QVariant>{
            QStringLiteral("2002"),
            QStringLiteral("mv_legacy"),
            QStringLiteral("SCHEMA_CHANGE"),
            QStringLiteral("COMPLETE"),
            QStringLiteral("SELECT id FROM orders"),
            QStringLiteral("UNPARTITIONED"),
            QStringLiteral("0"),
            QStringLiteral("base changed")});

        const QVector<DorisAsyncMvInfo> parsedShow = parseDorisAsyncMvs(showMvs);
        QCOMPARE(int(parsedShow.size()), 1);
        QCOMPARE(parsedShow.at(0).id, QStringLiteral("2002"));
        QCOMPARE(parsedShow.at(0).name, QStringLiteral("mv_legacy"));
        QCOMPARE(parsedShow.at(0).refreshInfo, QStringLiteral("COMPLETE"));
        QCOMPARE(parsedShow.at(0).querySql, QStringLiteral("SELECT id FROM orders"));
        QCOMPARE(parsedShow.at(0).mvPartitionInfo, QStringLiteral("UNPARTITIONED"));
        QVERIFY(!parsedShow.at(0).syncWithBaseTables);
        QCOMPARE(parsedShow.at(0).errorMsg, QStringLiteral("base changed"));
    }

    void parseMvTasks() {
        QueryResult tasks;
        tasks.columns = QStringList{
            QStringLiteral("taskid"),
            QStringLiteral("JOBNAME"),
            QStringLiteral("CreateTime"),
            QStringLiteral("StartTime"),
            QStringLiteral("FinishTime"),
            QStringLiteral("DurationMs"),
            QStringLiteral("Status"),
            QStringLiteral("ExecuteSql"),
            QStringLiteral("ErrorMsg"),
            QStringLiteral("Progress"),
            QStringLiteral("RefreshedPartitions")};
        tasks.rows.append(QVector<QVariant>{
            QStringLiteral("9001"),
            QStringLiteral("inner_mtmv_1001"),
            QStringLiteral("2026-12-24 06:00:00"),
            QStringLiteral("2026-12-24 06:00:01"),
            QStringLiteral("2026-12-24 06:00:05"),
            QStringLiteral("4123"),
            QStringLiteral("SUCCESS"),
            QStringLiteral("INSERT OVERWRITE ..."),
            QString{},
            QStringLiteral("100%"),
            QStringLiteral("p20261224")});

        const QVector<DorisMvTaskInfo> parsed = parseDorisMvTasks(tasks);
        QCOMPARE(int(parsed.size()), 1);
        QCOMPARE(parsed.at(0).taskId, QStringLiteral("9001"));
        QCOMPARE(parsed.at(0).jobName, QStringLiteral("inner_mtmv_1001"));
        QCOMPARE(parsed.at(0).durationMs, qint64(4123));
        QCOMPARE(parsed.at(0).status, QStringLiteral("SUCCESS"));
        QCOMPARE(parsed.at(0).progress, QStringLiteral("100%"));
        QCOMPARE(parsed.at(0).refreshedPartitions, QStringLiteral("p20261224"));
    }

    void pagePreviewCallbacksAndBusyState() {
        QString lastComment;
        QString lastSql;
        QString lastStatus;
        QString lastTone;

        ui::DorisPageHost host;
        host.profile.database = QStringLiteral("dw");
        host.previewSql = [&](const QString &comment, const QString &sql, const QString &statusMsg) {
            lastComment = comment;
            lastSql = sql;
            lastStatus = statusMsg;
        };
        host.setStatus = [&](const QString &text, const QString &tone) {
            lastStatus = text;
            lastTone = tone;
        };

        ui::DorisMvPage page(host);
        page.setMvTarget(QStringLiteral("dw"), QStringLiteral("mv_daily"));

        page.previewRefreshMvSql(false);
        QCOMPARE(lastSql, QStringLiteral("REFRESH MATERIALIZED VIEW `dw`.`mv_daily` AUTO;"));

        page.previewRefreshMvSql(true);
        QCOMPARE(lastSql, QStringLiteral("REFRESH MATERIALIZED VIEW `dw`.`mv_daily` COMPLETE;"));

        // Invalid create wizard input should report error status instead of throwing.
        page.previewCreateMvSql();
        QCOMPARE(lastTone, QStringLiteral("error"));

        auto *nameInput = page.findChild<QLineEdit *>(QStringLiteral("dorisMvCreateNameInput"));
        auto *sqlInput = page.findChild<QPlainTextEdit *>(QStringLiteral("dorisMvQuerySqlInput"));
        QVERIFY(nameInput != nullptr);
        QVERIFY(sqlInput != nullptr);
        nameInput->setText(QStringLiteral("mv_test"));
        sqlInput->setPlainText(QStringLiteral("SELECT dt, COUNT(*) FROM events GROUP BY dt"));

        page.previewCreateMvSql();
        QVERIFY(lastSql.contains(QStringLiteral("CREATE MATERIALIZED VIEW `dw`.`mv_test`")));
        QVERIFY(lastSql.contains(QStringLiteral("SELECT dt, COUNT(*) FROM events GROUP BY dt;")));

        auto *refreshBtn = page.findChild<QPushButton *>(QStringLiteral("dorisMvRefreshListBtn"));
        QVERIFY(refreshBtn != nullptr);
        page.setBusy(true);
        QVERIFY(!refreshBtn->isEnabled());
        page.setBusy(false);
        QVERIFY(refreshBtn->isEnabled());

        page.refreshThemeStyles();
    }
};

QTEST_MAIN(DorisMvTest)
#include "doris_mv_test.moc"
