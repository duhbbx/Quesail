// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/db_monitor.hpp"
#include "quesail/mariadb_migration.hpp"
#include "quesail/mariadb_table_features.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "mariadb_schema_compare.hpp"

#include <QTest>
#include <stdexcept>

using namespace quesail;

namespace {

class MockCompareDb final : public Database {
public:
    MockCompareDb(bool isSource) : isSource_(isSource) {}
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("11.4.4-MariaDB"); }

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        QueryResult r;
        if (sql.contains(QLatin1String("TABLE_TYPE = 'SEQUENCE'"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("TABLE_NAME")};
            if (isSource_) r.rows.append(QVector<QVariant>{QStringLiteral("seq_inv")});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE SEQUENCE"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("seq_inv"),
                QStringLiteral("CREATE SEQUENCE `seq_inv` start with 1 increment by 1")});
            return r;
        }
        if (sql.contains(QLatin1String("ROUTINE_TYPE = 'PACKAGE'"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("ROUTINE_NAME"), QStringLiteral("SQL_MODE")};
            if (isSource_)
                r.rows.append(QVector<QVariant>{QStringLiteral("pkg_billing"), QStringLiteral("ORACLE")});
            return r;
        }
        if (sql.contains(QLatin1String("SHOW CREATE PACKAGE "), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("Package"), QStringLiteral("sql_mode"), QStringLiteral("Create Package")};
            r.rows.append(QVector<QVariant>{
                QStringLiteral("pkg_billing"),
                QStringLiteral("ORACLE"),
                QStringLiteral("CREATE PACKAGE `pkg_billing` AS FUNCTION calc RETURN INT; END")});
            return r;
        }
        if (sql.contains(QLatin1String("IN ('BASE TABLE', 'SYSTEM VERSIONED')"), Qt::CaseInsensitive)) {
            r.columns = QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("TABLE_TYPE"),
                                    QStringLiteral("ENGINE"), QStringLiteral("CREATE_OPTIONS")};
            if (isSource_) {
                r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("SYSTEM VERSIONED"),
                                                QStringLiteral("InnoDB"), QStringLiteral("encrypted=yes")});
            } else {
                r.rows.append(QVector<QVariant>{QStringLiteral("orders"), QStringLiteral("BASE TABLE"),
                                                QStringLiteral("Aria"), QStringLiteral("")});
            }
            return r;
        }
        return r;
    }

private:
    bool isSource_ = false;
};

} // namespace

class MariaDbDeepFeaturesTest final : public QObject {
    Q_OBJECT

private slots:
    void tableFeaturesAndFlashback() {
        const QString part = buildMariaDbSystemTimePartitionClause(QStringLiteral("INTERVAL"), 1, QStringLiteral("MONTH"), 12);
        QCOMPARE(part, QStringLiteral("PARTITION BY SYSTEM_TIME INTERVAL 1 MONTH PARTITIONS 12"));

        const QString svDdl = buildMariaDbSystemVersioningTableDdl(
            QStringLiteral("app"), QStringLiteral("orders"),
            QStringLiteral("`id` BIGINT PRIMARY KEY"), {}, {}, part);
        QVERIFY(svDdl.contains(QStringLiteral("WITH SYSTEM VERSIONING")));
        QVERIFY(svDdl.contains(QStringLiteral("PARTITION BY SYSTEM_TIME INTERVAL 1 MONTH PARTITIONS 12")));

        const QString periodDdl = buildMariaDbApplicationPeriodDdl(
            QStringLiteral("app"), QStringLiteral("rooms"), QStringLiteral("valid_time"),
            QStringLiteral("start_dt"), QStringLiteral("end_dt"), QStringList{QStringLiteral("room_id")}, true);
        QVERIFY(periodDdl.contains(QStringLiteral("PERIOD FOR `valid_time`(`start_dt`, `end_dt`)")));
        QVERIFY(periodDdl.contains(QStringLiteral("WITHOUT OVERLAPS")));

        const QString portionSql = buildMariaDbForPortionOfSql(
            QStringLiteral("app"), QStringLiteral("rooms"), QStringLiteral("valid_time"),
            QStringLiteral("2026-01-01"), QStringLiteral("2026-01-10"), false,
            QStringLiteral("price = 200"));
        QVERIFY(portionSql.contains(QStringLiteral("FOR PORTION OF `valid_time` FROM '2026-01-01' TO '2026-01-10'")));

        const QString vecDdl = buildMariaDbVectorColumnAndIndexSql(
            QStringLiteral("app"), QStringLiteral("docs"), QStringLiteral("emb"), 768, {}, QStringLiteral("cosine"), 8);
        QVERIFY(vecDdl.contains(QStringLiteral("VECTOR(768)")));
        QVERIFY(vecDdl.contains(QStringLiteral("VECTOR INDEX")));
        QVERIFY(vecDdl.contains(QStringLiteral("DISTANCE=cosine")));

        const QString vecSearch = buildMariaDbVectorSearchSql(
            QStringLiteral("app"), QStringLiteral("docs"), QStringLiteral("emb"), QStringLiteral("[1,0]"), QStringLiteral("euclidean"), 5);
        QVERIFY(vecSearch.contains(QStringLiteral("VEC_DISTANCE_EUCLIDEAN")));

        const QString storage = buildMariaDbTableStorageOptionsSql(
            QStringLiteral("app"), QStringLiteral("orders"), true, 2, true, 7);
        QVERIFY(storage.contains(QStringLiteral("ENCRYPTED=YES ENCRYPTION_KEY_ID=2")));
        QVERIFY(storage.contains(QStringLiteral("PAGE_COMPRESSED=1 PAGE_COMPRESSION_LEVEL=7")));

        const QString colAttr = buildMariaDbColumnAttributesDdl(
            QStringLiteral("code"), QStringLiteral("VARCHAR(64)"), true, true, QStringLiteral("seq_code"));
        QVERIFY(colAttr.contains(QStringLiteral("DEFAULT (NEXT VALUE FOR `seq_code`)")));
        QVERIFY(colAttr.contains(QStringLiteral("COMPRESSED")));
        QVERIFY(colAttr.contains(QStringLiteral("INVISIBLE")));

        QVERIFY(buildMariaDbSpecialEngineTableSql(MariaDbSpecialEngine::S3, QStringLiteral("app"), QStringLiteral("arch"), {}).contains(QStringLiteral("ENGINE=S3")));
        QVERIFY(buildMariaDbSpecialEngineTableSql(MariaDbSpecialEngine::ConnectCsv, QStringLiteral("app"), QStringLiteral("ext"), QStringLiteral("/tmp/a.csv")).contains(QStringLiteral("ENGINE=CONNECT")));
        QVERIFY(buildMariaDbSpecialEngineTableSql(MariaDbSpecialEngine::Spider, QStringLiteral("app"), QStringLiteral("shd"), QStringLiteral("srv1")).contains(QStringLiteral("ENGINE=SPIDER")));

        const QString fb = buildMariaDbFlashbackCommand(
            QStringList{QStringLiteral("/var/log/mysql/mariadb-bin.000001")},
            QStringLiteral("app"), QStringLiteral("orders"),
            QStringLiteral("2026-01-01 00:00:00"), QStringLiteral("2026-01-01 01:00:00"),
            QStringLiteral("/tmp/rollback.sql"));
        QVERIFY(fb.contains(QStringLiteral("mariadb-binlog --flashback")));
        QVERIFY_THROWS_EXCEPTION(std::invalid_argument,
            buildMariaDbFlashbackCommand(QStringList{QStringLiteral("bin;rm -rf /")}, {}, {}, {}, {}, {}));

        QVERIFY(buildMariaDbMdlLocksQuerySql().contains(QStringLiteral("METADATA_LOCK_INFO")));
    }

    void schemaCompareAndSyncSql() {
        MockCompareDb src(true);
        MockCompareDb dst(false);
        SchemaCompareOptions opts;
        SchemaCompareResult res;
        res.sourceSchema = QStringLiteral("src_db");
        res.targetSchema = QStringLiteral("dst_db");
        appendMariaDbExtendedSchemaDiffs(src, dst, opts, cancellation(), res);
        QCOMPARE(int(res.diffs.size()), 3);

        const QStringList sync = generateMariaDbExtendedSyncSql(res, {});
        QCOMPARE(int(sync.size()), 3);
        // Sequence first, then table_option, then package
        QVERIFY(sync.at(0).contains(QStringLiteral("CREATE SEQUENCE `seq_inv`")));
        QVERIFY(sync.at(1).contains(QStringLiteral("ADD SYSTEM VERSIONING")));
        QVERIFY(sync.at(1).contains(QStringLiteral("ENGINE=INNODB")));
        QVERIFY(sync.at(1).contains(QStringLiteral("ENCRYPTED=YES")));
        QVERIFY(sync.at(2).contains(QStringLiteral("CREATE PACKAGE `pkg_billing`")));
        QVERIFY(sync.at(2).contains(QStringLiteral("ORACLE")));
    }

    void oracleToMariaDbMigrationAssessment() {
        const QString oracleSql = QStringLiteral(
            "CREATE TABLE t1 (id NUMBER PRIMARY KEY, name VARCHAR2(50), ts TIMESTAMP DEFAULT SYSTIMESTAMP) "
            "TABLESPACE users PCTFREE 10;\n"
            "SELECT * FROM emp START WITH mgr IS NULL CONNECT BY PRIOR empno = mgr;\n"
            "CREATE PACKAGE pkg_a AS FUNCTION f RETURN INT; END;\n");
        const auto rep = assessOracleToMariaDbOracleMode(oracleSql);
        QVERIFY(rep.nativeCount >= 2);
        QVERIFY(rep.convertibleCount >= 3);
        QVERIFY(rep.manualReviewCount >= 1);
        QVERIFY(rep.compatibilityScore < 100 && rep.compatibilityScore >= 0);
        QVERIFY(rep.rewrittenSql.contains(QStringLiteral("SET SQL_MODE='ORACLE';")));
        QVERIFY(rep.rewrittenSql.contains(QStringLiteral("CURRENT_TIMESTAMP(6)")));
        QVERIFY(!rep.rewrittenSql.contains(QStringLiteral("TABLESPACE users")));
    }

    void mariaDbLintRules() {
        using namespace quesail::sql::optimizer;
        auto runLint = [](const std::string &sql) {
            const auto comp = quesail::sql::compiler::compile(quesail::sql::compiler::Dialect::MariaDB, sql);
            return lintSql(quesail::sql::compiler::Dialect::MariaDB, sql, *comp);
        };
        auto hasRule = [](const std::vector<quesail::sql::compiler::Diagnostic> &diags, std::string_view ruleId) {
            for (const auto &d : diags) {
                if (d.ruleId == ruleId)
                    return true;
            }
            return false;
        };

        const auto badCreate = runLint("CREATE TABLE logs (msg TEXT, ts DATETIME) ENGINE=MyISAM;");
        QVERIFY(hasRule(badCreate, "lint.mariadb_table_without_pk"));
        QVERIFY(hasRule(badCreate, "lint.mariadb_myisam_engine"));

        const auto goodCreate = runLint("CREATE TABLE logs (id BIGINT PRIMARY KEY, msg TEXT) ENGINE=InnoDB;");
        QVERIFY(!hasRule(goodCreate, "lint.mariadb_table_without_pk"));
        QVERIFY(!hasRule(goodCreate, "lint.mariadb_myisam_engine"));

        const auto bareAnalyze = runLint("ANALYZE TABLE logs;");
        QVERIFY(hasRule(bareAnalyze, "lint.mariadb_analyze_eits"));

        const auto eitsAnalyze = runLint("ANALYZE TABLE logs PERSISTENT FOR ALL;");
        QVERIFY(!hasRule(eitsAnalyze, "lint.mariadb_analyze_eits"));
    }
};

QTEST_MAIN(MariaDbDeepFeaturesTest)
#include "mariadb_deep_features_test.moc"
