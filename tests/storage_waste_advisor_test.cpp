// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/storage_waste_advisor.hpp"

#include <QDateTime>
#include <QtTest/QtTest>

using namespace quesail;

namespace {

class MockStorageDb final : public Database {
public:
    struct Rule {
        QString needle;
        QueryResult result;
    };

    QVector<Rule> rules;
    QStringList executedSql;

    void addRule(const QString &needle,
                 const QStringList &cols,
                 const QVector<QVector<QVariant>> &rows) {
        Rule r;
        r.needle = needle;
        r.result.columns = cols;
        r.result.rows = rows;
        rules.append(r);
    }

    void addErrorRule(const QString &needle, const QString &error) {
        Rule r;
        r.needle = needle;
        r.result.error = error;
        rules.append(r);
    }

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executedSql.append(sql);
        for (int i = 0; i < int(rules.size()); ++i) {
            if (sql.contains(rules.at(i).needle, Qt::CaseInsensitive))
                return rules.at(i).result;
        }
        return {};
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("mock"); }
};

IndexLayoutInfo makeIdx(const QString &schema,
                        const QString &table,
                        const QString &name,
                        const QStringList &cols,
                        bool unique = false,
                        bool primary = false,
                        const QString &method = QStringLiteral("btree"),
                        const QString &pred = {},
                        qint64 bytes = 20 * 1024 * 1024,
                        qint64 scans = 0) {
    IndexLayoutInfo info;
    info.schema = schema;
    info.table = table;
    info.indexName = name;
    info.columns = cols;
    info.isUnique = unique;
    info.isPrimary = primary;
    info.accessMethod = method;
    info.filterPredicate = pred;
    info.sizeBytes = bytes;
    info.scanCount = scans;
    return info;
}

} // namespace

class StorageWasteAdvisorTest final : public QObject {
    Q_OBJECT

private slots:
    void redundantIndexesExactAndLeftPrefix() {
        QVector<IndexLayoutInfo> indexes;
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("idx_a"),
                               QStringList{QStringLiteral("user_id")}, false, false, QStringLiteral("btree"), {}, 10 * 1024 * 1024, 5));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("idx_a_dup"),
                               QStringList{QStringLiteral("user_id")}, false, false, QStringLiteral("btree"), {}, 10 * 1024 * 1024, 1));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("idx_ab"),
                               QStringList{QStringLiteral("user_id"), QStringLiteral("created_at")}, false, false, QStringLiteral("btree"), {}, 30 * 1024 * 1024, 100));

        const QVector<StorageWasteFinding> findings = analyzeRedundantIndexes(indexes, DatabaseKind::PostgreSQL);
        QVERIFY(!findings.isEmpty());
        QStringList flagged;
        for (int i = 0; i < int(findings.size()); ++i)
            flagged.append(findings.at(i).objectName);
        QVERIFY(flagged.contains(QStringLiteral("idx_a_dup")));
        QVERIFY(flagged.contains(QStringLiteral("idx_a")));
        QVERIFY(!flagged.contains(QStringLiteral("idx_ab")));
    }

    void redundantIndexesProtectPrimaryAndUnique() {
        QVector<IndexLayoutInfo> indexes;
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("pk_users"),
                               QStringList{QStringLiteral("id")}, true, true, QStringLiteral("btree"), {}, 5 * 1024 * 1024, 10));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("uq_email"),
                               QStringList{QStringLiteral("email")}, true, false, QStringLiteral("btree"), {}, 8 * 1024 * 1024, 2));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("idx_id_extra"),
                               QStringList{QStringLiteral("id"), QStringLiteral("status")}, false, false, QStringLiteral("btree"), {}, 15 * 1024 * 1024, 200));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("idx_email_extra"),
                               QStringList{QStringLiteral("email"), QStringLiteral("tenant_id")}, false, false, QStringLiteral("btree"), {}, 16 * 1024 * 1024, 300));

        const QVector<StorageWasteFinding> findings = analyzeRedundantIndexes(indexes, DatabaseKind::PostgreSQL);
        QCOMPARE(int(findings.size()), 0);
    }

    void redundantIndexesPartialPredicateAndNonBtreeSafety() {
        QVector<IndexLayoutInfo> indexes;
        // Different partial predicates must NOT be marked redundant.
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_active"),
                               QStringList{QStringLiteral("tenant_id")}, false, false, QStringLiteral("btree"), QStringLiteral("(deleted_at IS NULL)")));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_archived"),
                               QStringList{QStringLiteral("tenant_id"), QStringLiteral("created_at")}, false, false, QStringLiteral("btree"), QStringLiteral("(deleted_at IS NOT NULL)")));
        // GIN and HASH must NOT match on left-prefix.
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_gin_1"),
                               QStringList{QStringLiteral("tags")}, false, false, QStringLiteral("gin")));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_gin_2"),
                               QStringList{QStringLiteral("tags"), QStringLiteral("meta")}, false, false, QStringLiteral("gin")));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_hash_1"),
                               QStringList{QStringLiteral("code")}, false, false, QStringLiteral("hash")));
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_hash_2"),
                               QStringList{QStringLiteral("code"), QStringLiteral("region")}, false, false, QStringLiteral("hash")));

        const QVector<StorageWasteFinding> findings = analyzeRedundantIndexes(indexes, DatabaseKind::PostgreSQL);
        QCOMPARE(int(findings.size()), 0);

        // Exact GIN duplicate IS redundant.
        indexes.append(makeIdx(QStringLiteral("public"), QStringLiteral("events"), QStringLiteral("idx_gin_1_dup"),
                               QStringList{QStringLiteral("tags")}, false, false, QStringLiteral("gin")));
        const QVector<StorageWasteFinding> afterDup = analyzeRedundantIndexes(indexes, DatabaseKind::PostgreSQL);
        QCOMPARE(int(afterDup.size()), 1);
        QCOMPARE(afterDup.at(0).objectName, QStringLiteral("idx_gin_1_dup"));
    }

    void oversizedColumnEvaluation() {
        // Wide VARCHAR flagged
        const auto wideVarchar = evaluateOversizedColumn(
            QStringLiteral("public"), QStringLiteral("logs"), QStringLiteral("short_code"),
            QStringLiteral("varchar"), 512, 18, false, 0, 0, 500000, DatabaseKind::PostgreSQL);
        QVERIFY(wideVarchar.has_value());
        QCOMPARE(wideVarchar->category, StorageWasteCategory::OverSizedColumn);
        QVERIFY(wideVarchar->estimatedReclaimBytes > 0);
        QVERIFY(wideVarchar->remediationSql.contains(QStringLiteral("ALTER TABLE")));

        // Properly utilized VARCHAR skipped
        const auto okVarchar = evaluateOversizedColumn(
            QStringLiteral("public"), QStringLiteral("logs"), QStringLiteral("url"),
            QStringLiteral("varchar"), 512, 200, false, 0, 0, 500000, DatabaseKind::PostgreSQL);
        QVERIFY(!okVarchar.has_value());

        // BIGINT fits SMALLINT
        const auto smallBigInt = evaluateOversizedColumn(
            QStringLiteral("app"), QStringLiteral("items"), QStringLiteral("status"),
            QStringLiteral("bigint"), 0, 0, true, 0, 200, 1000000, DatabaseKind::MySQL);
        QVERIFY(smallBigInt.has_value());
        QVERIFY(smallBigInt->metricSummary.contains(QStringLiteral("SMALLINT")));

        // BIGINT fits INT
        const auto intBigInt = evaluateOversizedColumn(
            QStringLiteral("app"), QStringLiteral("items"), QStringLiteral("counter"),
            QStringLiteral("bigint"), 0, 0, true, 10, 500000, 1000000, DatabaseKind::MySQL);
        QVERIFY(intBigInt.has_value());
        QVERIFY(intBigInt->metricSummary.contains(QStringLiteral("INT")));

        // Empty table skipped
        const auto emptyTbl = evaluateOversizedColumn(
            QStringLiteral("app"), QStringLiteral("empty_t"), QStringLiteral("note"),
            QStringLiteral("varchar"), 1024, 5, false, 0, 0, 0, DatabaseKind::MySQL);
        QVERIFY(!emptyTbl.has_value());
    }

    void liveScanPostgresAndExports() {
        MockStorageDb db;
        db.addRule(QStringLiteral("pg_stat_user_indexes"),
                   QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("i"), QStringLiteral("scan"),
                               QStringLiteral("bytes"), QStringLiteral("u"), QStringLiteral("p"), QStringLiteral("am"),
                               QStringLiteral("pred"), QStringLiteral("cols")},
                   {{QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("idx_unused"), 0, 120LL * 1024 * 1024, false, false, QStringLiteral("btree"), QString{}, QStringLiteral("note")},
                    {QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("idx_uid"), 10, 20LL * 1024 * 1024, false, false, QStringLiteral("btree"), QString{}, QStringLiteral("user_id")},
                    {QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("idx_uid_ts"), 90, 40LL * 1024 * 1024, false, false, QStringLiteral("btree"), QString{}, QStringLiteral("user_id,created_at")}});
        db.addErrorRule(QStringLiteral("information_schema.columns"), QStringLiteral("permission denied for view columns"));
        db.addRule(QStringLiteral("pg_inherits"),
                   QStringList{QStringLiteral("ps"), QStringLiteral("pt"), QStringLiteral("cs"), QStringLiteral("ct"), QStringLiteral("bytes"), QStringLiteral("scans")},
                   {{QStringLiteral("public"), QStringLiteral("audit_log"), QStringLiteral("public"), QStringLiteral("audit_log_2023_01"), 800LL * 1024 * 1024, 0}});
        db.addRule(QStringLiteral("pg_stat_user_tables"),
                   QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("live"), QStringLiteral("dead"), QStringLiteral("bytes")},
                   {{QStringLiteral("public"), QStringLiteral("orders"), 100000, 50000, 600LL * 1024 * 1024}});

        ConnectionProfile profile;
        profile.id = QStringLiteral("pg1");
        profile.name = QStringLiteral("prod-pg");
        profile.driver = DatabaseKind::PostgreSQL;
        profile.database = QStringLiteral("appdb");
        profile.password = QStringLiteral("SUPER_SECRET_DO_NOT_LEAK");

        StorageWasteScanOptions opts;
        opts.coldPartitionDays = 180;
        const StorageWasteReport report = runStorageWasteAnalysis(db, profile, QStringLiteral("public"), opts, cancellation());

        QVERIFY(!report.cancelled);
        QVERIFY(report.unusedIndexCount >= 1);
        QVERIFY(report.redundantIndexCount >= 1);
        QCOMPARE(report.bloatCount, 1);
        QCOMPARE(report.coldPartitionCount, 1);
        QVERIFY(!report.warnings.isEmpty());
        QVERIFY(report.totalReclaimableBytes > 0);
        QVERIFY(!report.connectionLabel.contains(profile.password));

        const QString md = renderStorageWasteMarkdown(report);
        const QString sql = renderStorageWasteSql(report);
        QVERIFY(md.contains(QStringLiteral("DROP INDEX CONCURRENTLY")));
        QVERIFY(md.contains(QStringLiteral("DETACH PARTITION")));
        QVERIFY(sql.contains(QStringLiteral("VACUUM (ANALYZE, VERBOSE)")));
        QVERIFY(!md.contains(profile.password));
        QVERIFY(!sql.contains(profile.password));
    }

    void liveScanMySqlClickHouseAndSqlServer() {
        // MySQL
        {
            MockStorageDb db;
            db.addRule(QStringLiteral("sys.schema_unused_indexes"),
                       QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("i")},
                       {{QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("idx_old")}});
            db.addRule(QStringLiteral("information_schema.STATISTICS"),
                       QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("i"), QStringLiteral("nu"), QStringLiteral("it"), QStringLiteral("cols")},
                       {{QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("idx_a"), 1, QStringLiteral("BTREE"), QStringLiteral("a")},
                        {QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("idx_ab"), 1, QStringLiteral("BTREE"), QStringLiteral("a,b")}});
            db.addRule(QStringLiteral("information_schema.TABLES"),
                       QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("dl"), QStringLiteral("il"), QStringLiteral("df")},
                       {{QStringLiteral("shop"), QStringLiteral("orders"), 300LL * 1024 * 1024, 50LL * 1024 * 1024, 200LL * 1024 * 1024}});

            ConnectionProfile profile;
            profile.driver = DatabaseKind::MySQL;
            profile.database = QStringLiteral("shop");
            const StorageWasteReport report = runStorageWasteAnalysis(db, profile, QStringLiteral("shop"), StorageWasteScanOptions{}, cancellation());
            QCOMPARE(report.unusedIndexCount, 1);
            QCOMPARE(report.redundantIndexCount, 1);
            QCOMPARE(report.bloatCount, 1);
            const QString sql = renderStorageWasteSql(report);
            QVERIFY(sql.contains(QStringLiteral("ALGORITHM=INPLACE, LOCK=NONE")));
        }

        // ClickHouse
        {
            MockStorageDb db;
            const QString oldDate = QDateTime::currentDateTimeUtc().addDays(-400).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            db.addRule(QStringLiteral("system.parts"),
                       QStringList{QStringLiteral("db"), QStringLiteral("tbl"), QStringLiteral("part"), QStringLiteral("cnt"), QStringLiteral("bytes"), QStringLiteral("rows"), QStringLiteral("max_t")},
                       {{QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("202301"), 350, 2LL * 1024 * 1024 * 1024, 5000000, oldDate}});

            ConnectionProfile profile;
            profile.driver = DatabaseKind::ClickHouse;
            profile.database = QStringLiteral("analytics");
            const StorageWasteReport report = runStorageWasteAnalysis(db, profile, QStringLiteral("analytics"), StorageWasteScanOptions{}, cancellation());
            QCOMPARE(report.bloatCount, 1);
            QCOMPARE(report.coldPartitionCount, 1);
        }

        // SQL Server
        {
            MockStorageDb db;
            db.addRule(QStringLiteral("sys.dm_db_index_usage_stats"),
                       QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("i"), QStringLiteral("uq"), QStringLiteral("pk"),
                                   QStringLiteral("td"), QStringLiteral("reads"), QStringLiteral("bytes"), QStringLiteral("cols"), QStringLiteral("pred")},
                       {{QStringLiteral("dbo"), QStringLiteral("invoices"), QStringLiteral("ix_unused"), false, false, QStringLiteral("NONCLUSTERED"), 0, 120LL * 1024 * 1024, QStringLiteral("ref"), QString{}}});
            db.addRule(QStringLiteral("sys.dm_db_index_physical_stats"),
                       QStringList{QStringLiteral("s"), QStringLiteral("t"), QStringLiteral("i"), QStringLiteral("frag"), QStringLiteral("pages")},
                       {{QStringLiteral("dbo"), QStringLiteral("invoices"), QStringLiteral("ix_pk"), 55.2, 5000}});

            ConnectionProfile profile;
            profile.driver = DatabaseKind::SQLServer;
            profile.database = QStringLiteral("billing");
            const StorageWasteReport report = runStorageWasteAnalysis(db, profile, QStringLiteral("dbo"), StorageWasteScanOptions{}, cancellation());
            QCOMPARE(report.unusedIndexCount, 1);
            QCOMPARE(report.bloatCount, 1);
        }
    }
};

QTEST_MAIN(StorageWasteAdvisorTest)
#include "storage_waste_advisor_test.moc"
