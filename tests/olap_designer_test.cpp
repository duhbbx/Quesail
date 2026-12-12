#include "quesail/olap_designer.hpp"

#include <QtTest>
#include <algorithm>

using namespace quesail;

class OlapDesignerTest : public QObject {
    Q_OBJECT

private slots:
    void engineAndModelHelpers();
    void clickHouseValidationFailures();
    void dorisValidationFailures();
    void injectionValidationBlocked();
    void clickHouseMergeTreeCreateDdl();
    void clickHouseReplacingAndReplicatedDdl();
    void clickHouseAlterTtlDdl();
    void dorisAggregateAndUniqueDdl();
    void starRocksPrimaryKeyDdl();
};

#ifndef Q_MOC_RUN

void OlapDesignerTest::engineAndModelHelpers() {
    QCOMPARE(clickHouseEngineName(ClickHouseEngine::MergeTree), QStringLiteral("MergeTree"));
    QCOMPARE(clickHouseEngineName(ClickHouseEngine::ReplacingMergeTree), QStringLiteral("ReplacingMergeTree"));
    QCOMPARE(clickHouseEngineName(ClickHouseEngine::SummingMergeTree), QStringLiteral("SummingMergeTree"));
    QCOMPARE(clickHouseEngineName(ClickHouseEngine::AggregatingMergeTree), QStringLiteral("AggregatingMergeTree"));
    QCOMPARE(clickHouseEngineName(ClickHouseEngine::CollapsingMergeTree), QStringLiteral("CollapsingMergeTree"));
    QCOMPARE(clickHouseEngineName(ClickHouseEngine::ReplicatedMergeTree), QStringLiteral("ReplicatedMergeTree"));

    QCOMPARE(dorisModelKeyword(DorisModelKind::Duplicate, false), QStringLiteral("DUPLICATE KEY"));
    QCOMPARE(dorisModelKeyword(DorisModelKind::Aggregate, false), QStringLiteral("AGGREGATE KEY"));
    QCOMPARE(dorisModelKeyword(DorisModelKind::Unique, false), QStringLiteral("UNIQUE KEY"));
    QCOMPARE(dorisModelKeyword(DorisModelKind::PrimaryKey, true), QStringLiteral("PRIMARY KEY"));
    QCOMPARE(dorisModelKeyword(DorisModelKind::PrimaryKey, false), QStringLiteral("UNIQUE KEY"));
}

void OlapDesignerTest::clickHouseValidationFailures() {
    // Missing table name
    {
        ClickHouseTableSpec spec;
        spec.columns = {{QStringLiteral("id"), QStringLiteral("UInt64")}};
        spec.orderBy = {QStringLiteral("id")};
        const QStringList errors = validateClickHouseTableSpec(spec);
        QVERIFY(!errors.isEmpty());
        QVERIFY(buildClickHouseCreateTableSql(spec).isEmpty());
    }

    // Empty columns
    {
        ClickHouseTableSpec spec;
        spec.tableName = QStringLiteral("events");
        spec.orderBy = {QStringLiteral("id")};
        const QStringList errors = validateClickHouseTableSpec(spec);
        QVERIFY(!errors.isEmpty());
        QVERIFY(buildClickHouseCreateTableSql(spec).isEmpty());
    }

    // Missing ORDER BY for MergeTree
    {
        ClickHouseTableSpec spec;
        spec.tableName = QStringLiteral("events");
        spec.engine = ClickHouseEngine::MergeTree;
        spec.columns = {{QStringLiteral("id"), QStringLiteral("UInt64")}};
        const QStringList errors = validateClickHouseTableSpec(spec);
        QVERIFY(!errors.isEmpty());
        QVERIFY(std::any_of(errors.cbegin(), errors.cend(), [](const QString &err) {
            return err.contains(QStringLiteral("ORDER BY"));
        }));
        QVERIFY(buildClickHouseCreateTableSql(spec).isEmpty());
    }

    // ReplicatedMergeTree missing ZooKeeper path and replica name
    {
        ClickHouseTableSpec spec;
        spec.tableName = QStringLiteral("rep_events");
        spec.engine = ClickHouseEngine::ReplicatedMergeTree;
        spec.columns = {{QStringLiteral("id"), QStringLiteral("UInt64")}};
        spec.orderBy = {QStringLiteral("id")};
        const QStringList errors = validateClickHouseTableSpec(spec);
        QVERIFY(errors.size() >= 2);
        QVERIFY(buildClickHouseCreateTableSql(spec).isEmpty());
    }

    // Duplicate column names and unknown ORDER BY column
    {
        ClickHouseTableSpec spec;
        spec.tableName = QStringLiteral("dup_test");
        spec.columns = {
            {QStringLiteral("id"), QStringLiteral("UInt64")},
            {QStringLiteral("id"), QStringLiteral("String")},
        };
        spec.orderBy = {QStringLiteral("missing_col")};
        const QStringList errors = validateClickHouseTableSpec(spec);
        QVERIFY(errors.size() >= 2);
    }
}

void OlapDesignerTest::dorisValidationFailures() {
    // Missing table name & empty columns
    {
        DorisTableSpec spec;
        spec.buckets = 8;
        const QStringList errors = validateDorisTableSpec(spec);
        QVERIFY(errors.size() >= 2);
        QVERIFY(buildDorisCreateTableSql(spec).isEmpty());
    }

    // Invalid buckets (0 and negative) and invalid replicationNum
    {
        DorisTableSpec spec;
        spec.tableName = QStringLiteral("orders");
        spec.modelKind = DorisModelKind::Unique;
        spec.columns = {{QStringLiteral("order_id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true}};
        spec.keyColumns = {QStringLiteral("order_id")};
        spec.buckets = 0;
        spec.replicationNum = 0;
        const QStringList errors = validateDorisTableSpec(spec);
        QVERIFY(errors.size() >= 2);
        QVERIFY(buildDorisCreateTableSql(spec).isEmpty());

        spec.buckets = -4;
        spec.replicationNum = 1;
        QVERIFY(!validateDorisTableSpec(spec).isEmpty());
    }

    // PrimaryKey rejected on Apache Doris (starRocks == false)
    {
        DorisTableSpec spec;
        spec.tableName = QStringLiteral("pk_test");
        spec.starRocks = false;
        spec.modelKind = DorisModelKind::PrimaryKey;
        spec.columns = {{QStringLiteral("id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true}};
        spec.keyColumns = {QStringLiteral("id")};
        QVERIFY(!validateDorisTableSpec(spec).isEmpty());
    }

    // Aggregate model with aggregateKind on a key column
    {
        DorisTableSpec spec;
        spec.tableName = QStringLiteral("agg_bad");
        spec.modelKind = DorisModelKind::Aggregate;
        OlapColumnSpec keyCol;
        keyCol.name = QStringLiteral("dt");
        keyCol.type = QStringLiteral("DATE");
        keyCol.aggregateKind = QStringLiteral("MAX");
        keyCol.isKey = true;
        spec.columns = {keyCol};
        spec.keyColumns = {QStringLiteral("dt")};
        QVERIFY(!validateDorisTableSpec(spec).isEmpty());
    }
}

void OlapDesignerTest::injectionValidationBlocked() {
    ClickHouseTableSpec chSpec;
    chSpec.tableName = QStringLiteral("events");
    chSpec.columns = {
        {QStringLiteral("id"), QStringLiteral("UInt64; DROP TABLE users")},
        {QStringLiteral("ts"), QStringLiteral("DateTime")},
    };
    chSpec.orderBy = {QStringLiteral("id")};
    QVERIFY(!validateClickHouseTableSpec(chSpec).isEmpty());
    QVERIFY(buildClickHouseCreateTableSql(chSpec).isEmpty());

    chSpec.columns[0].type = QStringLiteral("UInt64");
    chSpec.ttlExpr = QStringLiteral("ts + INTERVAL 30 DAY DELETE; DROP TABLE users");
    QVERIFY(!validateClickHouseTableSpec(chSpec).isEmpty());

    chSpec.ttlExpr = QStringLiteral("ts + INTERVAL 30 DAY -- bypass");
    QVERIFY(!validateClickHouseTableSpec(chSpec).isEmpty());

    chSpec.ttlExpr.clear();
    chSpec.settings.insert(QStringLiteral("index_granularity; DROP TABLE x"), QStringLiteral("8192"));
    QVERIFY(!validateClickHouseTableSpec(chSpec).isEmpty());

    QVERIFY(buildClickHouseAlterTtlSql(QStringLiteral("analytics"),
                                      QStringLiteral("events"),
                                      QStringLiteral("ts + INTERVAL 7 DAY DELETE; DROP TABLE x"))
                .isEmpty());
    QVERIFY(buildClickHouseAlterTtlSql(QStringLiteral("analytics"), QStringLiteral(""), QStringLiteral("ts + INTERVAL 7 DAY DELETE"))
                .isEmpty());

    DorisTableSpec dorisSpec;
    dorisSpec.tableName = QStringLiteral("orders");
    dorisSpec.columns = {{QStringLiteral("id"), QStringLiteral("BIGINT"), false, QStringLiteral("0; DROP TABLE x")}};
    QVERIFY(!validateDorisTableSpec(dorisSpec).isEmpty());
    QVERIFY(buildDorisCreateTableSql(dorisSpec).isEmpty());
}

void OlapDesignerTest::clickHouseMergeTreeCreateDdl() {
    ClickHouseTableSpec spec;
    spec.database = QStringLiteral("analytics");
    spec.tableName = QStringLiteral("user`events");
    spec.engine = ClickHouseEngine::MergeTree;

    OlapColumnSpec idCol;
    idCol.name = QStringLiteral("event_id");
    idCol.type = QStringLiteral("UInt64");
    idCol.codec = QStringLiteral("Delta, ZSTD(1)");

    OlapColumnSpec userCol;
    userCol.name = QStringLiteral("user_name");
    userCol.type = QStringLiteral("String");
    userCol.nullable = true;
    userCol.defaultExpr = QStringLiteral("''");
    userCol.comment = QStringLiteral("User's name");
    userCol.codec = QStringLiteral("CODEC(ZSTD(3))");

    OlapColumnSpec lcCol;
    lcCol.name = QStringLiteral("region");
    lcCol.type = QStringLiteral("LowCardinality(String)");
    lcCol.nullable = true;

    OlapColumnSpec tsCol;
    tsCol.name = QStringLiteral("created_at");
    tsCol.type = QStringLiteral("DateTime");
    tsCol.defaultExpr = QStringLiteral("now()");

    spec.columns = {idCol, userCol, lcCol, tsCol};
    spec.partitionBy = QStringLiteral("toYYYYMM(created_at)");
    spec.primaryKey = QStringLiteral("event_id");
    spec.orderBy = {QStringLiteral("event_id"), QStringLiteral("created_at")};
    spec.ttlExpr = QStringLiteral("created_at + INTERVAL 90 DAY DELETE");
    spec.settings.insert(QStringLiteral("index_granularity"), QStringLiteral("8192"));
    spec.settings.insert(QStringLiteral("storage_policy"), QStringLiteral("cold_s3"));
    spec.comment = QStringLiteral("Events table");

    QCOMPARE(validateClickHouseTableSpec(spec), QStringList{});

    const QString sql = buildClickHouseCreateTableSql(spec);
    QVERIFY(sql.contains(QStringLiteral("CREATE TABLE `analytics`.`user\\`events`")));
    QVERIFY(sql.contains(QStringLiteral("`event_id` UInt64 CODEC(Delta, ZSTD(1))")));
    QVERIFY(sql.contains(QStringLiteral("`user_name` Nullable(String) DEFAULT '' COMMENT 'User\\'s name' CODEC(ZSTD(3))")));
    QVERIFY(sql.contains(QStringLiteral("`region` LowCardinality(Nullable(String))")));
    QVERIFY(sql.contains(QStringLiteral("ENGINE = MergeTree()")));
    QVERIFY(sql.contains(QStringLiteral("PARTITION BY toYYYYMM(created_at)")));
    QVERIFY(sql.contains(QStringLiteral("PRIMARY KEY (`event_id`)")));
    QVERIFY(sql.contains(QStringLiteral("ORDER BY (`event_id`, `created_at`)")));
    QVERIFY(sql.contains(QStringLiteral("TTL created_at + INTERVAL 90 DAY DELETE")));
    QVERIFY(sql.contains(QStringLiteral("SETTINGS index_granularity = 8192, storage_policy = 'cold_s3'")));
    QVERIFY(sql.contains(QStringLiteral("COMMENT 'Events table'")));
}

void OlapDesignerTest::clickHouseReplacingAndReplicatedDdl() {
    // ReplacingMergeTree with version column
    {
        ClickHouseTableSpec spec;
        spec.database = QStringLiteral("ods");
        spec.tableName = QStringLiteral("dim_user");
        spec.engine = ClickHouseEngine::ReplacingMergeTree;
        spec.columns = {
            {QStringLiteral("user_id"), QStringLiteral("UInt64")},
            {QStringLiteral("ver"), QStringLiteral("UInt64")},
            {QStringLiteral("nickname"), QStringLiteral("String"), true},
        };
        spec.orderBy = {QStringLiteral("user_id")};
        spec.replacingVersionCol = QStringLiteral("ver");

        QCOMPARE(validateClickHouseTableSpec(spec), QStringList{});
        const QString sql = buildClickHouseCreateTableSql(spec);
        QVERIFY(sql.contains(QStringLiteral("ENGINE = ReplacingMergeTree(`ver`)")));
        QVERIFY(sql.contains(QStringLiteral("ORDER BY (`user_id`)")));
        QVERIFY(sql.contains(QStringLiteral("`nickname` Nullable(String)")));
    }

    // ReplicatedMergeTree
    {
        ClickHouseTableSpec spec;
        spec.database = QStringLiteral("ods");
        spec.tableName = QStringLiteral("rep_orders");
        spec.engine = ClickHouseEngine::ReplicatedMergeTree;
        spec.columns = {
            {QStringLiteral("order_id"), QStringLiteral("UInt64")},
            {QStringLiteral("dt"), QStringLiteral("Date")},
        };
        spec.partitionBy = QStringLiteral("toYYYYMM(dt)");
        spec.orderBy = {QStringLiteral("order_id")};
        spec.replicatedZooPath = QStringLiteral("/clickhouse/tables/{shard}/ods/rep_orders");
        spec.replicatedReplicaName = QStringLiteral("{replica}");

        QCOMPARE(validateClickHouseTableSpec(spec), QStringList{});
        const QString sql = buildClickHouseCreateTableSql(spec);
        QVERIFY(sql.contains(QStringLiteral(
            "ENGINE = ReplicatedMergeTree('/clickhouse/tables/{shard}/ods/rep_orders', '{replica}')")));
        QVERIFY(sql.contains(QStringLiteral("PARTITION BY toYYYYMM(dt)")));
        QVERIFY(sql.contains(QStringLiteral("ORDER BY (`order_id`)")));
    }
}

void OlapDesignerTest::clickHouseAlterTtlDdl() {
    const QString withDb = buildClickHouseAlterTtlSql(
        QStringLiteral("analytics"),
        QStringLiteral("events"),
        QStringLiteral("created_at + INTERVAL 180 DAY DELETE"));
    QCOMPARE(withDb,
             QStringLiteral("ALTER TABLE `analytics`.`events` MODIFY TTL created_at + INTERVAL 180 DAY DELETE;"));

    const QString withoutDb = buildClickHouseAlterTtlSql(
        QString{},
        QStringLiteral("events"),
        QStringLiteral("created_at + INTERVAL 30 DAY TO VOLUME 'cold'"));
    QCOMPARE(withoutDb,
             QStringLiteral("ALTER TABLE `events` MODIFY TTL created_at + INTERVAL 30 DAY TO VOLUME 'cold';"));
}

void OlapDesignerTest::dorisAggregateAndUniqueDdl() {
    // Doris Aggregate Key
    {
        DorisTableSpec spec;
        spec.database = QStringLiteral("bi_dw");
        spec.tableName = QStringLiteral("user_daily_agg");
        spec.starRocks = false;
        spec.modelKind = DorisModelKind::Aggregate;
        spec.columns = {
            {QStringLiteral("dt"), QStringLiteral("DATE"), false, {}, {}, {}, {}, true},
            {QStringLiteral("user_id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true},
            {QStringLiteral("pv"), QStringLiteral("BIGINT"), false, QStringLiteral("'0'"), QStringLiteral("Page views"), {}, QStringLiteral("SUM"), false},
            {QStringLiteral("last_city"), QStringLiteral("VARCHAR(64)"), true, {}, {}, {}, QStringLiteral("REPLACE"), false},
        };
        spec.keyColumns = {QStringLiteral("dt"), QStringLiteral("user_id")};
        spec.partitionByRangeOrList = QStringLiteral("RANGE(`dt`) (PARTITION p202601 VALUES [('2026-01-01'), ('2026-02-01')))");
        spec.distributedHashColumns = {QStringLiteral("user_id")};
        spec.buckets = 16;
        spec.replicationNum = 3;
        spec.comment = QStringLiteral("Daily user metrics");

        QCOMPARE(validateDorisTableSpec(spec), QStringList{});
        const QString sql = buildDorisCreateTableSql(spec);
        QVERIFY(sql.contains(QStringLiteral("CREATE TABLE `bi_dw`.`user_daily_agg`")));
        QVERIFY(sql.contains(QStringLiteral("`pv` BIGINT SUM NOT NULL DEFAULT '0' COMMENT 'Page views'")));
        QVERIFY(sql.contains(QStringLiteral("`last_city` VARCHAR(64) REPLACE NULL")));
        QVERIFY(sql.contains(QStringLiteral("AGGREGATE KEY (`dt`, `user_id`)")));
        QVERIFY(sql.contains(QStringLiteral("COMMENT 'Daily user metrics'")));
        QVERIFY(sql.contains(QStringLiteral("PARTITION BY RANGE(`dt`)")));
        QVERIFY(sql.contains(QStringLiteral("DISTRIBUTED BY HASH(`user_id`) BUCKETS 16")));
        QVERIFY(sql.contains(QStringLiteral("\"replication_num\" = \"3\"")));
    }

    // Doris Unique Key with RANDOM distribution
    {
        DorisTableSpec spec;
        spec.database = QStringLiteral("bi_dw");
        spec.tableName = QStringLiteral("dim_account");
        spec.starRocks = false;
        spec.modelKind = DorisModelKind::Unique;
        spec.columns = {
            {QStringLiteral("account_id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true},
            {QStringLiteral("email"), QStringLiteral("VARCHAR(128)"), true},
        };
        spec.keyColumns = {QStringLiteral("account_id")};
        spec.distributedRandom = true;
        spec.buckets = 12;
        spec.replicationNum = 1;

        QCOMPARE(validateDorisTableSpec(spec), QStringList{});
        const QString sql = buildDorisCreateTableSql(spec);
        QVERIFY(sql.contains(QStringLiteral("UNIQUE KEY (`account_id`)")));
        QVERIFY(sql.contains(QStringLiteral("DISTRIBUTED BY RANDOM BUCKETS 12")));
        QVERIFY(sql.contains(QStringLiteral("\"replication_num\" = \"1\"")));
    }
}

void OlapDesignerTest::starRocksPrimaryKeyDdl() {
    DorisTableSpec spec;
    spec.database = QStringLiteral("rt_ods");
    spec.tableName = QStringLiteral("order`header");
    spec.starRocks = true;
    spec.modelKind = DorisModelKind::PrimaryKey;
    spec.columns = {
        {QStringLiteral("order_id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true},
        {QStringLiteral("tenant_id"), QStringLiteral("INT"), false, {}, {}, {}, {}, true},
        {QStringLiteral("amount"), QStringLiteral("DECIMAL(18, 2)"), false, QStringLiteral("0.00")},
    };
    spec.keyColumns = {QStringLiteral("order_id"), QStringLiteral("tenant_id")};
    spec.distributedHashColumns = {QStringLiteral("tenant_id")};
    spec.buckets = 32;
    spec.replicationNum = 3;

    QCOMPARE(validateDorisTableSpec(spec), QStringList{});
    const QString sql = buildDorisCreateTableSql(spec);
    QVERIFY(sql.contains(QStringLiteral("CREATE TABLE `rt_ods`.`order``header`")));
    QVERIFY(sql.contains(QStringLiteral("PRIMARY KEY (`order_id`, `tenant_id`)")));
    QVERIFY(sql.contains(QStringLiteral("`amount` DECIMAL(18, 2) NOT NULL DEFAULT 0.00")));
    QVERIFY(sql.contains(QStringLiteral("DISTRIBUTED BY HASH(`tenant_id`) BUCKETS 32")));
    QVERIFY(sql.contains(QStringLiteral("\"replication_num\" = \"3\"")));
}

#endif

QTEST_GUILESS_MAIN(OlapDesignerTest)
#include "olap_designer_test.moc"
