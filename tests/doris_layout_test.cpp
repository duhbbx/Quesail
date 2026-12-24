// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_layout_page.hpp"
#include "quesail/doris_layout_ops.hpp"

#include <QLineEdit>
#include <QtTest>

#include <stdexcept>

using namespace quesail;
using namespace quesail::ui;

class DorisLayoutTest final : public QObject {
    Q_OBJECT

private slots:
    void dynamicPartitionSqlBuildersAndValidation();
    void parseDynamicPartitionTables();
    void partitionSqlBuildersAndValidation();
    void parsePartitions();
    void indexAndAlterSqlBuildersAndValidation();
    void parseAlterJobs();
    void colocateSqlBuildersAndParser();
    void layoutPagePreviewCallbacks();
};

void DorisLayoutTest::dynamicPartitionSqlBuildersAndValidation() {
    QCOMPARE(buildDorisShowDynamicPartitionTablesSql(),
             QStringLiteral("SHOW DYNAMIC PARTITION TABLES;"));
    QCOMPARE(buildDorisShowDynamicPartitionTablesSql(QStringLiteral("analytics")),
             QStringLiteral("SHOW DYNAMIC PARTITION TABLES FROM `analytics`;"));

    DorisDynamicPartitionConfig cfg;
    cfg.enable = true;
    cfg.timeUnit = QStringLiteral("day");
    cfg.start = -7;
    cfg.end = 3;
    cfg.prefix = QStringLiteral("p");
    cfg.buckets = 16;
    cfg.replicationNum = 3;
    cfg.createHistoryPartition = true;
    cfg.historyPartitionNum = 5;

    const QString sql = buildDorisAlterDynamicPartitionSql(
        QStringLiteral("analytics"), QStringLiteral("events"), cfg);
    QVERIFY(sql.startsWith(QStringLiteral("ALTER TABLE `analytics`.`events` SET (")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.enable\" = \"true\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.time_unit\" = \"DAY\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.start\" = \"-7\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.end\" = \"3\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.prefix\" = \"p\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.buckets\" = \"16\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.replication_num\" = \"3\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.create_history_partition\" = \"true\"")));
    QVERIFY(sql.contains(QStringLiteral("\"dynamic_partition.history_partition_num\" = \"5\"")));

    DorisDynamicPartitionConfig badUnit = cfg;
    badUnit.timeUnit = QStringLiteral("YEAR");
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAlterDynamicPartitionSql(QStringLiteral("analytics"), QStringLiteral("events"), badUnit));

    DorisDynamicPartitionConfig badBuckets = cfg;
    badBuckets.buckets = 0;
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAlterDynamicPartitionSql(QStringLiteral("analytics"), QStringLiteral("events"), badBuckets));

    DorisDynamicPartitionConfig badRepl = cfg;
    badRepl.replicationNum = 0;
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAlterDynamicPartitionSql(QStringLiteral("analytics"), QStringLiteral("events"), badRepl));

    DorisDynamicPartitionConfig badHist = cfg;
    badHist.historyPartitionNum = -1;
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAlterDynamicPartitionSql(QStringLiteral("analytics"), QStringLiteral("events"), badHist));

    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAlterDynamicPartitionSql(QStringLiteral("analytics"), QString(), cfg));

    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAlterDynamicPartitionSql(QStringLiteral("bad\ndb"), QStringLiteral("events"), cfg));
}

void DorisLayoutTest::parseDynamicPartitionTables() {
    QueryResult res;
    res.columns = QStringList{
        QStringLiteral("TableName"), QStringLiteral("Enable"), QStringLiteral("TimeUnit"),
        QStringLiteral("Start"), QStringLiteral("End"), QStringLiteral("Prefix"),
        QStringLiteral("Buckets"), QStringLiteral("ReplicationNum"), QStringLiteral("StartOf"),
        QStringLiteral("LastUpdateTime"), QStringLiteral("LastSchedulerTime"),
        QStringLiteral("State"), QStringLiteral("LastCreatePartitionMsg"),
        QStringLiteral("LastDropPartitionMsg")
    };
    res.rows.append(QVector<QVariant>{
        QStringLiteral("events"), QStringLiteral("true"), QStringLiteral("DAY"),
        QStringLiteral("-7"), QStringLiteral("3"), QStringLiteral("p"),
        QStringLiteral("8"), QStringLiteral("1"), QStringLiteral("N/A"),
        QStringLiteral("2026-01-01 00:00:00"), QStringLiteral("2026-01-01 00:10:00"),
        QStringLiteral("NORMAL"), QStringLiteral("N/A"), QStringLiteral("N/A")
    });

    const auto items = parseDorisDynamicPartitionTables(res);
    QCOMPARE(int(items.size()), 1);
    QCOMPARE(items.at(0).tableName, QStringLiteral("events"));
    QVERIFY(items.at(0).enable);
    QCOMPARE(items.at(0).timeUnit, QStringLiteral("DAY"));
    QCOMPARE(items.at(0).start, QStringLiteral("-7"));
    QCOMPARE(items.at(0).end, QStringLiteral("3"));
    QCOMPARE(items.at(0).prefix, QStringLiteral("p"));
    QCOMPARE(items.at(0).buckets, QStringLiteral("8"));
    QCOMPARE(items.at(0).replicationNum, QStringLiteral("1"));
    QCOMPARE(items.at(0).state, QStringLiteral("NORMAL"));
}

void DorisLayoutTest::partitionSqlBuildersAndValidation() {
    QCOMPARE(buildDorisShowPartitionsSql(QStringLiteral("analytics"), QStringLiteral("events"), 50),
             QStringLiteral("SHOW PARTITIONS FROM `analytics`.`events` LIMIT 50;"));

    QCOMPARE(buildDorisAddRangePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                            QStringLiteral("p202601"), QStringLiteral("2026-02-01"),
                                            QString(), false, 0),
             QStringLiteral("ALTER TABLE `analytics`.`events` ADD PARTITION `p202601` VALUES LESS THAN ('2026-02-01');"));

    QCOMPARE(buildDorisAddRangePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                            QStringLiteral("p_max"), QStringLiteral("maxvalue"),
                                            QString(), false, 0),
             QStringLiteral("ALTER TABLE `analytics`.`events` ADD PARTITION `p_max` VALUES LESS THAN MAXVALUE;"));

    QCOMPARE(buildDorisAddRangePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                            QStringLiteral("p202601"), QStringLiteral("2026-01-01"),
                                            QStringLiteral("2026-02-01"), true, 8),
             QStringLiteral("ALTER TABLE `analytics`.`events` ADD PARTITION `p202601` VALUES [('2026-01-01'), ('2026-02-01')) BUCKETS 8;"));

    QCOMPARE(buildDorisDropPartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                        QStringLiteral("p202601"), false),
             QStringLiteral("ALTER TABLE `analytics`.`events` DROP PARTITION `p202601`;"));
    QCOMPARE(buildDorisDropPartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                        QStringLiteral("p202601"), true),
             QStringLiteral("ALTER TABLE `analytics`.`events` DROP PARTITION `p202601` FORCE;"));
    QCOMPARE(buildDorisTruncatePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                            QStringLiteral("p202601")),
             QStringLiteral("TRUNCATE TABLE `analytics`.`events` PARTITION `p202601`;"));

    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAddRangePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                             QString(), QStringLiteral("2026-01-01"),
                                             QStringLiteral("2026-02-01"), true, 0));
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAddRangePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                             QStringLiteral("p1"), QStringLiteral("2026-01-01"),
                                             QString(), true, 0));
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisAddRangePartitionSql(QStringLiteral("analytics"), QStringLiteral("events"),
                                             QStringLiteral("p1"), QStringLiteral("2026-01-01"),
                                             QStringLiteral("2026-02-01"), true, -2));
}

void DorisLayoutTest::parsePartitions() {
    QueryResult res;
    res.columns = QStringList{
        QStringLiteral("PartitionId"), QStringLiteral("PartitionName"),
        QStringLiteral("VisibleVersion"), QStringLiteral("State"),
        QStringLiteral("PartitionKey"), QStringLiteral("Range"),
        QStringLiteral("DistributionKey"), QStringLiteral("Buckets"),
        QStringLiteral("ReplicationNum"), QStringLiteral("StorageMedium"),
        QStringLiteral("CooldownTime"), QStringLiteral("DataSize"),
        QStringLiteral("RowCount")
    };
    res.rows.append(QVector<QVariant>{
        10001, QStringLiteral("p20260101"), 12, QStringLiteral("NORMAL"),
        QStringLiteral("dt"), QStringLiteral("[types: [DATE]; keys: [2026-01-01]; ..types: [DATE]; keys: [2026-01-02]; )"),
        QStringLiteral("user_id"), 8, 3, QStringLiteral("SSD"),
        QStringLiteral("9999-12-31 23:59:59"), QStringLiteral("128.5 MB"), 50000
    });

    const auto parts = parseDorisPartitions(res);
    QCOMPARE(int(parts.size()), 1);
    QCOMPARE(parts.at(0).partitionId, qint64(10001));
    QCOMPARE(parts.at(0).partitionName, QStringLiteral("p20260101"));
    QCOMPARE(parts.at(0).visibleVersion, qint64(12));
    QCOMPARE(parts.at(0).buckets, 8);
    QCOMPARE(parts.at(0).replicationNum, 3);
    QCOMPARE(parts.at(0).storageMedium, QStringLiteral("SSD"));
    QCOMPARE(parts.at(0).rowCount, qint64(50000));
}

void DorisLayoutTest::indexAndAlterSqlBuildersAndValidation() {
    DorisIndexSpec inv;
    inv.indexName = QStringLiteral("idx_msg");
    inv.columnName = QStringLiteral("message");
    inv.type = DorisIndexType::Inverted;
    inv.parser = QStringLiteral("chinese");
    inv.supportPhrase = true;
    inv.comment = QStringLiteral("full text");

    const QString invSql = buildDorisCreateIndexSql(
        QStringLiteral("logs"), QStringLiteral("app_logs"), inv);
    QCOMPARE(invSql,
             QStringLiteral("ALTER TABLE `logs`.`app_logs` ADD INDEX `idx_msg` (`message`) USING INVERTED PROPERTIES(\"parser\" = \"chinese\", \"support_phrase\" = \"true\") COMMENT 'full text';"));

    DorisIndexSpec ngram;
    ngram.indexName = QStringLiteral("idx_url");
    ngram.columnName = QStringLiteral("url");
    ngram.type = DorisIndexType::NGramBf;
    ngram.gramSize = 3;
    ngram.bfSize = 512;
    QCOMPARE(buildDorisCreateIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), ngram),
             QStringLiteral("ALTER TABLE `logs`.`app_logs` ADD INDEX `idx_url` (`url`) USING NGRAM_BF PROPERTIES(\"gram_size\" = \"3\", \"bf_size\" = \"512\");"));

    DorisIndexSpec bitmap;
    bitmap.indexName = QStringLiteral("idx_status");
    bitmap.columnName = QStringLiteral("status");
    bitmap.type = DorisIndexType::Bitmap;
    QCOMPARE(buildDorisCreateIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), bitmap),
             QStringLiteral("ALTER TABLE `logs`.`app_logs` ADD INDEX `idx_status` (`status`) USING BITMAP;"));

    QCOMPARE(buildDorisDropIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), QStringLiteral("idx_msg")),
             QStringLiteral("ALTER TABLE `logs`.`app_logs` DROP INDEX `idx_msg`;"));
    QCOMPARE(buildDorisBuildIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), QStringLiteral("idx_msg")),
             QStringLiteral("BUILD INDEX `idx_msg` ON `logs`.`app_logs`;"));
    QCOMPARE(buildDorisBuildIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), QStringLiteral("idx_msg"),
                                     QStringList{QStringLiteral("p1"), QStringLiteral("p2")}),
             QStringLiteral("BUILD INDEX `idx_msg` ON `logs`.`app_logs` PARTITION (`p1`, `p2`);"));

    QCOMPARE(buildDorisShowAlterTableSql(QStringLiteral("logs"), false),
             QStringLiteral("SHOW ALTER TABLE COLUMN FROM `logs`;"));
    QCOMPARE(buildDorisShowAlterTableSql(QStringLiteral("logs"), true),
             QStringLiteral("SHOW ALTER TABLE ROLLUP FROM `logs`;"));
    QCOMPARE(buildDorisCancelAlterTableSql(QStringLiteral("logs"), QStringLiteral("app_logs"), false),
             QStringLiteral("CANCEL ALTER TABLE COLUMN FROM `logs`.`app_logs`;"));
    QCOMPARE(buildDorisCancelAlterTableSql(QStringLiteral("logs"), QStringLiteral("app_logs"), true),
             QStringLiteral("CANCEL ALTER TABLE ROLLUP FROM `logs`.`app_logs`;"));

    DorisIndexSpec badNgram = ngram;
    badNgram.gramSize = 0;
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisCreateIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), badNgram));

    DorisIndexSpec badParser = inv;
    badParser.parser = QStringLiteral("bad\"; DROP TABLE x;--");
    QVERIFY_THROWS_EXCEPTION(
        std::runtime_error,
        (void)buildDorisCreateIndexSql(QStringLiteral("logs"), QStringLiteral("app_logs"), badParser));
}

void DorisLayoutTest::parseAlterJobs() {
    QueryResult res;
    res.columns = QStringList{
        QStringLiteral("JobId"), QStringLiteral("TableName"), QStringLiteral("CreateTime"),
        QStringLiteral("FinishTime"), QStringLiteral("IndexName"), QStringLiteral("TransactionId"),
        QStringLiteral("State"), QStringLiteral("Msg"), QStringLiteral("Progress"),
        QStringLiteral("Timeout")
    };
    res.rows.append(QVector<QVariant>{
        QStringLiteral("9001"), QStringLiteral("app_logs"), QStringLiteral("2026-01-01 10:00:00"),
        QStringLiteral("NULL"), QStringLiteral("idx_msg"), QStringLiteral("12345"),
        QStringLiteral("RUNNING"), QString(), QStringLiteral("45%"), QStringLiteral("86400")
    });

    const auto jobs = parseDorisAlterJobs(res);
    QCOMPARE(int(jobs.size()), 1);
    QCOMPARE(jobs.at(0).jobId, QStringLiteral("9001"));
    QCOMPARE(jobs.at(0).tableName, QStringLiteral("app_logs"));
    QCOMPARE(jobs.at(0).indexName, QStringLiteral("idx_msg"));
    QCOMPARE(jobs.at(0).state, QStringLiteral("RUNNING"));
    QCOMPARE(jobs.at(0).progress, QStringLiteral("45%"));
}

void DorisLayoutTest::colocateSqlBuildersAndParser() {
    QCOMPARE(buildDorisShowColocateGroupsSql(),
             QStringLiteral("SHOW PROC '/colocation_group';"));
    QCOMPARE(buildDorisSetColocateGroupSql(QStringLiteral("sales"), QStringLiteral("orders"),
                                           QStringLiteral("g_order")),
             QStringLiteral("ALTER TABLE `sales`.`orders` SET (\"colocate_with\" = \"g_order\");"));
    QCOMPARE(buildDorisSetColocateGroupSql(QStringLiteral("sales"), QStringLiteral("orders"),
                                           QString()),
             QStringLiteral("ALTER TABLE `sales`.`orders` SET (\"colocate_with\" = \"\");"));

    QueryResult res;
    res.columns = QStringList{
        QStringLiteral("GroupId"), QStringLiteral("GroupName"), QStringLiteral("TableIds"),
        QStringLiteral("BucketsNum"), QStringLiteral("ReplicationNum"), QStringLiteral("DistCols"),
        QStringLiteral("IsStable"), QStringLiteral("ErrMsg")
    };
    res.rows.append(QVector<QVariant>{
        QStringLiteral("100.200"), QStringLiteral("100_g_order"), QStringLiteral("101, 102"),
        16, 3, QStringLiteral("bigint(20)"), QStringLiteral("true"), QString()
    });

    const auto groups = parseDorisColocateGroups(res);
    QCOMPARE(int(groups.size()), 1);
    QCOMPARE(groups.at(0).groupId, QStringLiteral("100.200"));
    QCOMPARE(groups.at(0).groupName, QStringLiteral("100_g_order"));
    QCOMPARE(groups.at(0).bucketsNum, 16);
    QCOMPARE(groups.at(0).replicationNum, 3);
    QVERIFY(groups.at(0).isStable);
}

void DorisLayoutTest::layoutPagePreviewCallbacks() {
    QString lastPreviewSql;
    QString lastPreviewStatus;
    QString lastErrorStatus;

    DorisPageHost host;
    host.profile.database = QStringLiteral("analytics");
    host.previewSql = [&lastPreviewSql, &lastPreviewStatus](
                          const QString &, const QString &sql, const QString &statusMsg) {
        lastPreviewSql = sql;
        lastPreviewStatus = statusMsg;
    };
    host.setStatus = [&lastErrorStatus](const QString &text, const QString &tone) {
        if (tone == QLatin1String("error"))
            lastErrorStatus = text;
    };

    DorisLayoutPage page(host);
    page.setTargetTable(QStringLiteral("analytics"), QStringLiteral("events"));

    page.previewDynamicPartitionSql();
    QVERIFY(lastErrorStatus.isEmpty());
    QVERIFY(lastPreviewSql.contains(QStringLiteral("ALTER TABLE `analytics`.`events` SET (")));
    QVERIFY(lastPreviewSql.contains(QStringLiteral("\"dynamic_partition.enable\" = \"true\"")));
    QVERIFY(!lastPreviewStatus.isEmpty());

    auto *idxName = page.findChild<QLineEdit *>(QStringLiteral("dorisLayoutIndexNameEdit"));
    auto *idxCol = page.findChild<QLineEdit *>(QStringLiteral("dorisLayoutIndexColEdit"));
    QVERIFY(idxName != nullptr);
    QVERIFY(idxCol != nullptr);
    idxName->setText(QStringLiteral("idx_body"));
    idxCol->setText(QStringLiteral("body"));

    lastPreviewSql.clear();
    page.previewCreateIndexSql();
    QVERIFY(lastErrorStatus.isEmpty());
    QCOMPARE(lastPreviewSql,
             QStringLiteral("ALTER TABLE `analytics`.`events` ADD INDEX `idx_body` (`body`) USING INVERTED PROPERTIES(\"parser\" = \"unicode\");"));

    // Missing table should report error rather than emit invalid preview SQL.
    page.setTargetTable(QStringLiteral("analytics"), QString());
    lastPreviewSql.clear();
    page.previewDynamicPartitionSql();
    QVERIFY(lastPreviewSql.isEmpty());
    QVERIFY(!lastErrorStatus.isEmpty());

    page.setBusy(true);
    page.setBusy(false);
    page.refreshThemeStyles();
}

QTEST_MAIN(DorisLayoutTest)
#include "doris_layout_test.moc"
