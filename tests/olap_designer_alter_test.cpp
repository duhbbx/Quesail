// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/olap_designer.hpp"

#include <QtTest>
#include <algorithm>
#include <functional>

using namespace quesail;

namespace {

class MockOlapDb final : public Database {
public:
    std::function<QueryResult(const QString &)> handler;
    QStringList executed;

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executed.append(sql);
        return handler ? handler(sql) : QueryResult{};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("24.8.1"); }
};

ConnectionProfile makeProfile(DatabaseKind kind, const QString &db) {
    ConnectionProfile p;
    p.id = QStringLiteral("olap-alter-test");
    p.name = QStringLiteral("OLAP Alter Test");
    p.driver = kind;
    p.database = db;
    return p;
}

bool anyContains(const QStringList &list, const QString &needle) {
    return std::any_of(list.cbegin(), list.cend(), [&](const QString &item) {
        return item.contains(needle, Qt::CaseInsensitive);
    });
}

OlapColumnSpec makeCol(const QString &name,
                       const QString &type,
                       bool nullable = false,
                       const QString &defaultExpr = {},
                       const QString &comment = {},
                       const QString &codec = {},
                       const QString &agg = {},
                       bool isKey = false,
                       const QString &originalName = {}) {
    OlapColumnSpec c;
    c.name = name;
    c.type = type;
    c.nullable = nullable;
    c.defaultExpr = defaultExpr;
    c.comment = comment;
    c.codec = codec;
    c.aggregateKind = agg;
    c.isKey = isKey;
    c.originalName = originalName;
    return c;
}

} // namespace

class OlapDesignerAlterTest final : public QObject {
    Q_OBJECT

private slots:
    void readClickHouseSpecAndUnwrapNullable();
    void readClickHouseReplicatedAndErrors();
    void readDorisAndStarRocksSpecs();
    void clickHouseAlterColumnsCommentAndTtl();
    void clickHouseAlterOrderingAndClearAttrs();
    void dorisAndStarRocksAlterOperations();
    void immutableClauseWarnings();
    void validationErrorsBlockAlter();
};

void OlapDesignerAlterTest::readClickHouseSpecAndUnwrapNullable() {
    MockOlapDb db;
    db.handler = [](const QString &sql) -> QueryResult {
        QueryResult r;
        if (sql.contains(QStringLiteral("FROM system.tables"))) {
            r.columns = QStringList{QStringLiteral("engine"), QStringLiteral("sorting_key"),
                                    QStringLiteral("partition_key"), QStringLiteral("primary_key"),
                                    QStringLiteral("engine_full"), QStringLiteral("comment")};
            r.rows = {{
                QStringLiteral("ReplacingMergeTree"),
                QStringLiteral("tenant_id, created_at"),
                QStringLiteral("toYYYYMM(created_at)"),
                QStringLiteral("tenant_id"),
                QStringLiteral("ReplacingMergeTree(updated_at) PARTITION BY toYYYYMM(created_at) "
                               "ORDER BY (tenant_id, created_at) "
                               "TTL created_at + toIntervalDay(90) DELETE "
                               "SETTINGS index_granularity = 8192"),
                QStringLiteral("events table"),
            }};
        } else if (sql.contains(QStringLiteral("FROM system.columns"))) {
            r.columns = QStringList{QStringLiteral("name"), QStringLiteral("type"),
                                    QStringLiteral("default_kind"), QStringLiteral("default_expression"),
                                    QStringLiteral("compression_codec"), QStringLiteral("comment")};
            r.rows = {
                {QStringLiteral("tenant_id"), QStringLiteral("UInt64"), QString{}, QString{},
                 QString{}, QStringLiteral("tenant")},
                {QStringLiteral("created_at"), QStringLiteral("DateTime"), QStringLiteral("DEFAULT"),
                 QStringLiteral("now()"), QStringLiteral("CODEC(Delta(4), ZSTD(1))"), QStringLiteral("ts")},
                {QStringLiteral("updated_at"), QStringLiteral("DateTime"), QString{}, QString{},
                 QString{}, QString{}},
                {QStringLiteral("payload"), QStringLiteral("Nullable(String)"), QString{}, QString{},
                 QStringLiteral("CODEC(ZSTD(3))"), QStringLiteral("json body")},
                {QStringLiteral("region"), QStringLiteral("LowCardinality(Nullable(String))"),
                 QString{}, QString{}, QString{}, QString{}},
            };
        }
        return r;
    };

    const auto cancel = cancellation();
    QString err;
    const auto spec = readClickHouseTableSpec(
        db, makeProfile(DatabaseKind::ClickHouse, QStringLiteral("analytics")),
        QStringLiteral("analytics"), QStringLiteral("events"), cancel, &err);

    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(spec.database, QStringLiteral("analytics"));
    QCOMPARE(spec.tableName, QStringLiteral("events"));
    QCOMPARE(spec.engine, ClickHouseEngine::ReplacingMergeTree);
    QCOMPARE(spec.replacingVersionCol, QStringLiteral("updated_at"));
    QCOMPARE(spec.orderBy, (QStringList{QStringLiteral("tenant_id"), QStringLiteral("created_at")}));
    QCOMPARE(spec.partitionBy, QStringLiteral("toYYYYMM(created_at)"));
    QCOMPARE(spec.primaryKey, QStringLiteral("tenant_id"));
    QCOMPARE(spec.ttlExpr, QStringLiteral("created_at + toIntervalDay(90) DELETE"));
    QCOMPARE(spec.comment, QStringLiteral("events table"));
    QCOMPARE(spec.columns.size(), 5);

    QCOMPARE(spec.columns[0].name, QStringLiteral("tenant_id"));
    QCOMPARE(spec.columns[0].originalName, QStringLiteral("tenant_id"));
    QVERIFY(spec.columns[0].isKey);
    QVERIFY(!spec.columns[0].nullable);

    QCOMPARE(spec.columns[1].defaultExpr, QStringLiteral("now()"));
    QCOMPARE(spec.columns[1].codec, QStringLiteral("Delta(4), ZSTD(1)"));
    QVERIFY(spec.columns[1].isKey);

    QCOMPARE(spec.columns[3].type, QStringLiteral("String"));
    QVERIFY(spec.columns[3].nullable);
    QCOMPARE(spec.columns[3].codec, QStringLiteral("ZSTD(3)"));
    QCOMPARE(spec.columns[3].originalName, QStringLiteral("payload"));

    QCOMPARE(spec.columns[4].type, QStringLiteral("LowCardinality(String)"));
    QVERIFY(spec.columns[4].nullable);
}

void OlapDesignerAlterTest::readClickHouseReplicatedAndErrors() {
    MockOlapDb db;
    db.handler = [](const QString &sql) -> QueryResult {
        QueryResult r;
        if (sql.contains(QStringLiteral("missing_tbl"))) {
            return r;
        }
        if (sql.contains(QStringLiteral("FROM system.tables"))) {
            r.columns = QStringList{QStringLiteral("engine"), QStringLiteral("sorting_key"),
                                    QStringLiteral("partition_key"), QStringLiteral("primary_key"),
                                    QStringLiteral("engine_full"), QStringLiteral("comment")};
            r.rows = {{
                QStringLiteral("ReplicatedMergeTree"),
                QStringLiteral("id"),
                QString{},
                QStringLiteral("id"),
                QStringLiteral("ReplicatedMergeTree('/clickhouse/tables/{shard}/orders', '{replica}') ORDER BY id"),
                QString{},
            }};
        } else if (sql.contains(QStringLiteral("FROM system.columns"))) {
            r.columns = QStringList{QStringLiteral("name"), QStringLiteral("type"),
                                    QStringLiteral("default_kind"), QStringLiteral("default_expression"),
                                    QStringLiteral("compression_codec"), QStringLiteral("comment")};
            r.rows = {{QStringLiteral("id"), QStringLiteral("UInt64"), QString{}, QString{}, QString{}, QString{}}};
        }
        return r;
    };

    const auto cancel = cancellation();
    QString err;
    const auto spec = readClickHouseTableSpec(
        db, makeProfile(DatabaseKind::ClickHouse, QStringLiteral("db")),
        QStringLiteral("db"), QStringLiteral("orders"), cancel, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QCOMPARE(spec.engine, ClickHouseEngine::ReplicatedMergeTree);
    QCOMPARE(spec.replicatedZooPath, QStringLiteral("/clickhouse/tables/{shard}/orders"));
    QCOMPARE(spec.replicatedReplicaName, QStringLiteral("{replica}"));
    QVERIFY(spec.ttlExpr.isEmpty());

    QString missingErr;
    readClickHouseTableSpec(
        db, makeProfile(DatabaseKind::ClickHouse, QStringLiteral("db")),
        QStringLiteral("db"), QStringLiteral("missing_tbl"), cancel, &missingErr);
    QVERIFY(!missingErr.isEmpty());
}

void OlapDesignerAlterTest::readDorisAndStarRocksSpecs() {
    MockOlapDb dorisDb;
    dorisDb.handler = [](const QString &sql) -> QueryResult {
        QueryResult r;
        if (sql.startsWith(QStringLiteral("SHOW CREATE TABLE"))) {
            r.columns = QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")};
            r.rows = {{
                QStringLiteral("sales_agg"),
                QStringLiteral(
                    "CREATE TABLE `sales_agg` (\n"
                    "  `dt` DATE NOT NULL COMMENT 'date',\n"
                    "  `region` VARCHAR(32) NULL,\n"
                    "  `amount` DECIMAL(18, 2) SUM NULL DEFAULT '0' COMMENT 'total'\n"
                    ") ENGINE=OLAP\n"
                    "AGGREGATE KEY(`dt`, `region`)\n"
                    "COMMENT 'daily sales'\n"
                    "DISTRIBUTED BY HASH(`dt`, `region`) BUCKETS 16\n"
                    "PROPERTIES (\n"
                    "  \"replication_num\" = \"3\"\n"
                    ");"),
            }};
        } else if (sql.contains(QStringLiteral("information_schema.columns"))) {
            r.columns = QStringList{QStringLiteral("COLUMN_NAME"), QStringLiteral("COLUMN_TYPE"),
                                    QStringLiteral("IS_NULLABLE"), QStringLiteral("COLUMN_DEFAULT"),
                                    QStringLiteral("COLUMN_COMMENT"), QStringLiteral("COLUMN_KEY")};
            r.rows = {
                {QStringLiteral("dt"), QStringLiteral("date"), QStringLiteral("NO"), QVariant{},
                 QStringLiteral("date"), QStringLiteral("AGG")},
                {QStringLiteral("region"), QStringLiteral("varchar(32)"), QStringLiteral("YES"), QVariant{},
                 QString{}, QStringLiteral("AGG")},
                {QStringLiteral("amount"), QStringLiteral("decimal(18,2)"), QStringLiteral("YES"),
                 QStringLiteral("0"), QStringLiteral("total"), QString{}},
            };
        }
        return r;
    };

    const auto cancel = cancellation();
    QString err;
    const auto dorisSpec = readDorisTableSpec(
        dorisDb, makeProfile(DatabaseKind::Doris, QStringLiteral("dw")),
        QStringLiteral("dw"), QStringLiteral("sales_agg"), cancel, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(!dorisSpec.starRocks);
    QCOMPARE(dorisSpec.modelKind, DorisModelKind::Aggregate);
    QCOMPARE(dorisSpec.keyColumns, (QStringList{QStringLiteral("dt"), QStringLiteral("region")}));
    QCOMPARE(dorisSpec.distributedRandom, false);
    QCOMPARE(dorisSpec.distributedHashColumns, (QStringList{QStringLiteral("dt"), QStringLiteral("region")}));
    QCOMPARE(dorisSpec.buckets, 16);
    QCOMPARE(dorisSpec.replicationNum, 3);
    QCOMPARE(dorisSpec.comment, QStringLiteral("daily sales"));
    QCOMPARE(dorisSpec.columns.size(), 3);
    QCOMPARE(dorisSpec.columns[0].originalName, QStringLiteral("dt"));
    QVERIFY(dorisSpec.columns[0].isKey);
    QCOMPARE(dorisSpec.columns[2].aggregateKind, QStringLiteral("SUM"));
    QVERIFY(dorisSpec.columns[2].nullable);

    MockOlapDb srDb;
    srDb.handler = [](const QString &sql) -> QueryResult {
        QueryResult r;
        if (sql.startsWith(QStringLiteral("SHOW CREATE TABLE"))) {
            r.columns = QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")};
            r.rows = {{
                QStringLiteral("users_pk"),
                QStringLiteral(
                    "CREATE TABLE `users_pk` (\n"
                    "  `user_id` BIGINT NOT NULL,\n"
                    "  `email` VARCHAR(128) NULL\n"
                    ") ENGINE=OLAP\n"
                    "PRIMARY KEY(`user_id`)\n"
                    "COMMENT 'users'\n"
                    "DISTRIBUTED BY RANDOM BUCKETS 8\n"
                    "PROPERTIES (\"replication_num\" = \"1\");"),
            }};
        } else if (sql.contains(QStringLiteral("information_schema.columns"))) {
            r.columns = QStringList{QStringLiteral("COLUMN_NAME"), QStringLiteral("COLUMN_TYPE"),
                                    QStringLiteral("IS_NULLABLE"), QStringLiteral("COLUMN_DEFAULT"),
                                    QStringLiteral("COLUMN_COMMENT"), QStringLiteral("COLUMN_KEY")};
            r.rows = {
                {QStringLiteral("user_id"), QStringLiteral("bigint"), QStringLiteral("NO"), QVariant{},
                 QString{}, QStringLiteral("PRI")},
                {QStringLiteral("email"), QStringLiteral("varchar(128)"), QStringLiteral("YES"), QVariant{},
                 QString{}, QString{}},
            };
        }
        return r;
    };

    const auto srSpec = readDorisTableSpec(
        srDb, makeProfile(DatabaseKind::StarRocks, QStringLiteral("app")),
        QStringLiteral("app"), QStringLiteral("users_pk"), cancel, &err);
    QVERIFY2(err.isEmpty(), qPrintable(err));
    QVERIFY(srSpec.starRocks);
    QCOMPARE(srSpec.modelKind, DorisModelKind::PrimaryKey);
    QVERIFY(srSpec.distributedRandom);
    QCOMPARE(srSpec.buckets, 8);
    QCOMPARE(srSpec.replicationNum, 1);
}

void OlapDesignerAlterTest::clickHouseAlterColumnsCommentAndTtl() {
    ClickHouseTableSpec before;
    before.database = QStringLiteral("analytics");
    before.tableName = QStringLiteral("events");
    before.engine = ClickHouseEngine::MergeTree;
    before.orderBy = QStringList{QStringLiteral("id")};
    before.ttlExpr = QStringLiteral("ts + INTERVAL 30 DAY DELETE");
    before.comment = QStringLiteral("old comment");
    before.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
        makeCol(QStringLiteral("ts"), QStringLiteral("DateTime"), false, {}, {}, {}, {}, false, QStringLiteral("ts")),
        makeCol(QStringLiteral("old_name"), QStringLiteral("String"), true, {}, QStringLiteral("note"),
                QStringLiteral("ZSTD(1)"), {}, false, QStringLiteral("old_name")),
        makeCol(QStringLiteral("drop_me"), QStringLiteral("Int32"), false, {}, {}, {}, {}, false,
                QStringLiteral("drop_me")),
    };

    // Identical clone -> empty result
    const auto noop = buildClickHouseAlterTableSql(before, before);
    QVERIFY(noop.errors.isEmpty());
    QVERIFY(noop.warnings.isEmpty());
    QVERIFY(noop.statements.isEmpty());

    ClickHouseTableSpec after = before;
    after.comment = QStringLiteral("new comment");
    after.ttlExpr = QStringLiteral("ts + INTERVAL 90 DAY DELETE");
    after.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
        makeCol(QStringLiteral("ts"), QStringLiteral("DateTime64(3)"), false, {}, {}, {}, {}, false,
                QStringLiteral("ts")),
        makeCol(QStringLiteral("new_name"), QStringLiteral("String"), true, {}, QStringLiteral("note"),
                QStringLiteral("ZSTD(1)"), {}, false, QStringLiteral("old_name")),
        makeCol(QStringLiteral("extra_col"), QStringLiteral("Float64"), true, QStringLiteral("0.0"),
                QStringLiteral("added"), QStringLiteral("LZ4")),
    };

    const auto res = buildClickHouseAlterTableSql(before, after);
    QVERIFY2(res.errors.isEmpty(), qPrintable(res.errors.join(QLatin1Char('\n'))));
    QVERIFY(res.warnings.isEmpty());
    QCOMPARE(res.statements.size(), 6);
    QVERIFY(res.statements[0].contains(QStringLiteral("DROP COLUMN `drop_me`")));
    QVERIFY(res.statements[1].contains(QStringLiteral("RENAME COLUMN `old_name` TO `new_name`")));
    QVERIFY(res.statements[2].contains(QStringLiteral("ADD COLUMN `extra_col` Nullable(Float64) DEFAULT 0.0")));
    QVERIFY(res.statements[2].contains(QStringLiteral("CODEC(LZ4)")));
    QVERIFY(res.statements[3].contains(QStringLiteral("MODIFY COLUMN `ts` DateTime64(3)")));
    QVERIFY(res.statements[4].contains(QStringLiteral("MODIFY COMMENT 'new comment'")));
    QVERIFY(res.statements[5].contains(QStringLiteral("MODIFY TTL ts + INTERVAL 90 DAY DELETE")));

    // Remove TTL
    ClickHouseTableSpec rmTtl = before;
    rmTtl.ttlExpr.clear();
    const auto rmRes = buildClickHouseAlterTableSql(before, rmTtl);
    QVERIFY(rmRes.errors.isEmpty());
    QCOMPARE(rmRes.statements.size(), 1);
    QVERIFY(rmRes.statements[0].contains(QStringLiteral("REMOVE TTL")));
}

void OlapDesignerAlterTest::clickHouseAlterOrderingAndClearAttrs() {
    ClickHouseTableSpec before;
    before.database = QStringLiteral("db");
    before.tableName = QStringLiteral("t");
    before.orderBy = QStringList{QStringLiteral("id")};
    before.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
        makeCol(QStringLiteral("a"), QStringLiteral("String"), false, QStringLiteral("'x'"),
                QStringLiteral("c"), QStringLiteral("ZSTD(1)"), {}, false, QStringLiteral("a")),
        makeCol(QStringLiteral("b"), QStringLiteral("String"), false, {}, {}, {}, {}, false, QStringLiteral("b")),
    };

    ClickHouseTableSpec after = before;
    after.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
        makeCol(QStringLiteral("b"), QStringLiteral("String"), false, QStringLiteral("'x'"),
                QStringLiteral("c"), QStringLiteral("ZSTD(1)"), {}, false, QStringLiteral("a")),
        makeCol(QStringLiteral("c"), QStringLiteral("String"), false, {}, {}, {}, {}, false, QStringLiteral("b")),
    };

    const auto renameRes = buildClickHouseAlterTableSql(before, after);
    QVERIFY(renameRes.errors.isEmpty());
    QVERIFY(renameRes.warnings.isEmpty());
    QCOMPARE(renameRes.statements.size(), 2);
    // b -> c must run before a -> b
    QVERIFY(renameRes.statements[0].contains(QStringLiteral("RENAME COLUMN `b` TO `c`")));
    QVERIFY(renameRes.statements[1].contains(QStringLiteral("RENAME COLUMN `a` TO `b`")));

    // Clear default, codec, and comment
    ClickHouseTableSpec cleared = before;
    cleared.columns[1].defaultExpr.clear();
    cleared.columns[1].codec.clear();
    cleared.columns[1].comment.clear();
    const auto clearRes = buildClickHouseAlterTableSql(before, cleared);
    QVERIFY(clearRes.errors.isEmpty());
    QVERIFY(anyContains(clearRes.statements, QStringLiteral("REMOVE DEFAULT")));
    QVERIFY(anyContains(clearRes.statements, QStringLiteral("REMOVE CODEC")));
    QVERIFY(anyContains(clearRes.statements, QStringLiteral("REMOVE COMMENT")));
}

void OlapDesignerAlterTest::dorisAndStarRocksAlterOperations() {
    DorisTableSpec before;
    before.database = QStringLiteral("dw");
    before.tableName = QStringLiteral("metrics");
    before.modelKind = DorisModelKind::Aggregate;
    before.keyColumns = QStringList{QStringLiteral("dt")};
    before.buckets = 8;
    before.replicationNum = 1;
    before.comment = QStringLiteral("before");
    before.columns = {
        makeCol(QStringLiteral("dt"), QStringLiteral("DATE"), false, {}, {}, {}, {}, true, QStringLiteral("dt")),
        makeCol(QStringLiteral("uv"), QStringLiteral("BIGINT"), true, QStringLiteral("0"), {}, {},
                QStringLiteral("SUM"), false, QStringLiteral("uv")),
        makeCol(QStringLiteral("legacy"), QStringLiteral("VARCHAR(16)"), true, {}, {}, {},
                QStringLiteral("REPLACE"), false, QStringLiteral("legacy")),
        makeCol(QStringLiteral("note"), QStringLiteral("VARCHAR(32)"), true, {}, {}, {},
                QStringLiteral("REPLACE"), false, QStringLiteral("note")),
    };

    DorisTableSpec after = before;
    after.comment = QStringLiteral("after");
    after.replicationNum = 3;
    after.columns = {
        makeCol(QStringLiteral("dt"), QStringLiteral("DATE"), false, {}, {}, {}, {}, true, QStringLiteral("dt")),
        makeCol(QStringLiteral("uv"), QStringLiteral("LARGEINT"), true, QStringLiteral("0"), QStringLiteral("users"),
                {}, QStringLiteral("SUM"), false, QStringLiteral("uv")),
        makeCol(QStringLiteral("remark"), QStringLiteral("VARCHAR(32)"), true, {}, {}, {},
                QStringLiteral("REPLACE"), false, QStringLiteral("note")),
        makeCol(QStringLiteral("revenue"), QStringLiteral("DECIMAL(18,2)"), true, QStringLiteral("0"),
                QStringLiteral("rev"), {}, QStringLiteral("SUM")),
    };

    const auto res = buildDorisAlterTableSql(before, after);
    QVERIFY2(res.errors.isEmpty(), qPrintable(res.errors.join(QLatin1Char('\n'))));
    QVERIFY(res.warnings.isEmpty());
    QCOMPARE(res.statements.size(), 6);
    QVERIFY(res.statements[0].contains(QStringLiteral("DROP COLUMN `legacy`")));
    QVERIFY(res.statements[1].contains(QStringLiteral("RENAME COLUMN `note` `remark`")));
    QVERIFY(res.statements[2].contains(QStringLiteral("ADD COLUMN `revenue` DECIMAL(18,2) SUM NULL DEFAULT 0")));
    QVERIFY(res.statements[3].contains(QStringLiteral("MODIFY COLUMN `uv` LARGEINT SUM NULL DEFAULT 0")));
    QVERIFY(res.statements[4].contains(QStringLiteral("MODIFY COMMENT 'after'")));
    QVERIFY(res.statements[5].contains(QStringLiteral("SET (\"replication_num\" = \"3\")")));
}

void OlapDesignerAlterTest::immutableClauseWarnings() {
    ClickHouseTableSpec chBefore;
    chBefore.database = QStringLiteral("db");
    chBefore.tableName = QStringLiteral("events");
    chBefore.engine = ClickHouseEngine::MergeTree;
    chBefore.orderBy = QStringList{QStringLiteral("id")};
    chBefore.partitionBy = QStringLiteral("toYYYYMM(ts)");
    chBefore.primaryKey = QStringLiteral("id");
    chBefore.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
        makeCol(QStringLiteral("ts"), QStringLiteral("DateTime"), false, {}, {}, {}, {}, false, QStringLiteral("ts")),
    };
    ClickHouseTableSpec chAfter = chBefore;
    chAfter.engine = ClickHouseEngine::ReplacingMergeTree;
    chAfter.partitionBy = QStringLiteral("toYYYYMMDD(ts)");
    chAfter.orderBy = QStringList{QStringLiteral("id"), QStringLiteral("ts")};
    chAfter.primaryKey = QStringLiteral("id, ts");

    const auto chRes = buildClickHouseAlterTableSql(chBefore, chAfter);
    QVERIFY(chRes.errors.isEmpty());
    QVERIFY(chRes.statements.isEmpty());
    QVERIFY(chRes.warnings.size() >= 4);

    DorisTableSpec dBefore;
    dBefore.database = QStringLiteral("dw");
    dBefore.tableName = QStringLiteral("orders");
    dBefore.modelKind = DorisModelKind::Duplicate;
    dBefore.keyColumns = QStringList{QStringLiteral("id")};
    dBefore.distributedRandom = false;
    dBefore.distributedHashColumns = QStringList{QStringLiteral("id")};
    dBefore.buckets = 8;
    dBefore.replicationNum = 1;
    dBefore.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
    };
    DorisTableSpec dAfter = dBefore;
    dAfter.modelKind = DorisModelKind::Unique;
    dAfter.keyColumns = QStringList{QStringLiteral("id"), QStringLiteral("ts")};
    dAfter.buckets = 16;
    dAfter.partitionByRangeOrList = QStringLiteral("RANGE(id) ()");

    const auto dRes = buildDorisAlterTableSql(dBefore, dAfter);
    QVERIFY(dRes.errors.isEmpty());
    QVERIFY(dRes.statements.isEmpty());
    QVERIFY(dRes.warnings.size() >= 4);
}

void OlapDesignerAlterTest::validationErrorsBlockAlter() {
    ClickHouseTableSpec chBefore;
    chBefore.database = QStringLiteral("db");
    chBefore.tableName = QStringLiteral("t");
    chBefore.orderBy = QStringList{QStringLiteral("id")};
    chBefore.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("UInt64"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
    };

    ClickHouseTableSpec chBad = chBefore;
    chBad.ttlExpr = QStringLiteral("id; DROP TABLE x");
    chBad.columns.append(makeCol(QStringLiteral("id"), QStringLiteral("String")));
    const auto chErr = buildClickHouseAlterTableSql(chBefore, chBad);
    QVERIFY(!chErr.errors.isEmpty());
    QVERIFY(chErr.statements.isEmpty());

    DorisTableSpec dBefore;
    dBefore.database = QStringLiteral("dw");
    dBefore.tableName = QStringLiteral("t");
    dBefore.replicationNum = 1;
    dBefore.columns = {
        makeCol(QStringLiteral("id"), QStringLiteral("BIGINT"), false, {}, {}, {}, {}, true, QStringLiteral("id")),
    };
    DorisTableSpec dBad = dBefore;
    dBad.replicationNum = 0;
    const auto dErr = buildDorisAlterTableSql(dBefore, dBad);
    QVERIFY(!dErr.errors.isEmpty());
    QVERIFY(dErr.statements.isEmpty());
}

QTEST_MAIN(OlapDesignerAlterTest)
#include "olap_designer_alter_test.moc"
