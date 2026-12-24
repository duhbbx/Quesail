// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "doris_ingest_page.hpp"
#include "quesail/doris_ingest_wizard.hpp"

#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

class DorisIngestTest final : public QObject {
    Q_OBJECT

private slots:
    void routineLoadSqlAndSecretRedaction() {
        DorisRoutineLoadCreateSpec spec;
        spec.dbName = QStringLiteral("ods");
        spec.jobName = QStringLiteral("rl_events");
        spec.tableName = QStringLiteral("events");
        spec.kafkaBrokers = QStringLiteral("k1:9092,k2:9092");
        spec.kafkaTopic = QStringLiteral("topic_events");
        spec.format = QStringLiteral("json");
        spec.columns = QStringLiteral("id, name, ts");
        spec.whereClause = QStringLiteral("id > 0");
        spec.jsonPaths = QStringLiteral("[\"$.id\",\"$.name\",\"$.ts\"]");
        spec.stripOuterArray = true;
        spec.desiredConcurrentNumber = 2;
        spec.maxBatchIntervalSec = 15;
        spec.maxBatchRows = 100000;
        spec.maxErrorNumber = 5;
        spec.kafkaPartitions = QStringLiteral("0,1");
        spec.kafkaOffsets = QStringLiteral("OFFSET_BEGINNING");
        spec.securityProtocol = QStringLiteral("SASL_PLAINTEXT");
        spec.saslUsername = QStringLiteral("loader");
        spec.saslPassword = QStringLiteral("s3cr3t-kafka-pass!");

        const QString redacted = buildDorisCreateRoutineLoadSql(spec, true);
        QVERIFY(redacted.contains(QStringLiteral("CREATE ROUTINE LOAD `ods`.`rl_events` ON `events`")));
        QVERIFY(redacted.contains(QStringLiteral("COLUMNS(id, name, ts)")));
        QVERIFY(redacted.contains(QStringLiteral("WHERE id > 0")));
        QVERIFY(redacted.contains(QStringLiteral("\"desired_concurrent_number\" = \"2\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"max_batch_interval\" = \"15\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"max_batch_rows\" = \"100000\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"max_error_number\" = \"5\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"format\" = \"json\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"strip_outer_array\" = \"true\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"kafka_broker_list\" = \"k1:9092,k2:9092\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"kafka_topic\" = \"topic_events\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"kafka_partitions\" = \"0,1\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"property.kafka_default_offsets\" = \"OFFSET_BEGINNING\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"property.security.protocol\" = \"SASL_PLAINTEXT\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"property.sasl.username\" = \"loader\"")));
        QVERIFY(redacted.contains(QStringLiteral("\"property.sasl.password\" = \"***\"")));
        QVERIFY(!redacted.contains(spec.saslPassword));

        const QString unredacted = buildDorisCreateRoutineLoadSql(spec, false);
        QVERIFY(unredacted.contains(QStringLiteral("\"property.sasl.password\" = \"s3cr3t-kafka-pass!\"")));

        spec.format = QStringLiteral("csv");
        spec.columnSeparator = QStringLiteral("|");
        spec.saslPassword.clear();
        const QString csvSql = buildDorisCreateRoutineLoadSql(spec, true);
        QVERIFY(csvSql.contains(QStringLiteral("\"format\" = \"csv\"")));
        QVERIFY(csvSql.contains(QStringLiteral("\"column_separator\" = \"|\"")));
        QVERIFY(!csvSql.contains(QStringLiteral("strip_outer_array")));
        QVERIFY(!csvSql.contains(QStringLiteral("property.sasl.password")));

        // Invalid inputs
        DorisRoutineLoadCreateSpec bad = spec;
        bad.jobName.clear();
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
        bad = spec;
        bad.tableName.clear();
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
        bad = spec;
        bad.kafkaBrokers.clear();
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
        bad = spec;
        bad.kafkaTopic.clear();
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
        bad = spec;
        bad.format = QStringLiteral("xml");
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
        bad = spec;
        bad.desiredConcurrentNumber = 0;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
        bad = spec;
        bad.maxErrorNumber = -1;
        QVERIFY_EXCEPTION_THROWN(buildDorisCreateRoutineLoadSql(bad), std::runtime_error);
    }

    void s3TvfInsertAndOutfileSqlAndRedaction() {
        DorisS3TvfSpec spec;
        spec.uri = QStringLiteral("s3://my-bucket/data/*.parquet");
        spec.format = QStringLiteral("parquet");
        spec.endpoint = QStringLiteral("s3.us-east-1.amazonaws.com");
        spec.region = QStringLiteral("us-east-1");
        spec.accessKey = QStringLiteral("AKIAEXAMPLE");
        spec.secretKey = QStringLiteral("TOP-SECRET-AWS-KEY");
        spec.targetDb = QStringLiteral("dwd");
        spec.targetTable = QStringLiteral("orders");
        spec.columns = QStringLiteral("order_id, amount");
        spec.deleteExistingFiles = true;
        spec.maxFileSizeMb = 256;

        const QString insRedacted = buildDorisS3TvfInsertSql(spec, true);
        QVERIFY(insRedacted.contains(QStringLiteral("INSERT INTO `dwd`.`orders` (order_id, amount)")));
        QVERIFY(insRedacted.contains(QStringLiteral("SELECT order_id, amount")));
        QVERIFY(insRedacted.contains(QStringLiteral("FROM S3(")));
        QVERIFY(insRedacted.contains(QStringLiteral("\"uri\" = \"s3://my-bucket/data/*.parquet\"")));
        QVERIFY(insRedacted.contains(QStringLiteral("\"format\" = \"parquet\"")));
        QVERIFY(insRedacted.contains(QStringLiteral("\"s3.access_key\" = \"AKIAEXAMPLE\"")));
        QVERIFY(insRedacted.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(!insRedacted.contains(spec.secretKey));

        const QString insPlain = buildDorisS3TvfInsertSql(spec, false);
        QVERIFY(insPlain.contains(QStringLiteral("\"s3.secret_key\" = \"TOP-SECRET-AWS-KEY\"")));

        const QString outRedacted = buildDorisS3OutfileSql(spec, true);
        QVERIFY(outRedacted.contains(QStringLiteral("SELECT order_id, amount FROM `dwd`.`orders`")));
        QVERIFY(outRedacted.contains(QStringLiteral("INTO OUTFILE \"s3://my-bucket/data/*.parquet\"")));
        QVERIFY(outRedacted.contains(QStringLiteral("FORMAT AS parquet")));
        QVERIFY(outRedacted.contains(QStringLiteral("\"delete_existing_files\" = \"true\"")));
        QVERIFY(outRedacted.contains(QStringLiteral("\"max_file_size\" = \"256MB\"")));
        QVERIFY(outRedacted.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(!outRedacted.contains(spec.secretKey));

        // Custom SELECT SQL with trailing semicolon
        DorisS3TvfSpec customOut = spec;
        customOut.format = QStringLiteral("csv");
        customOut.columnSeparator = QStringLiteral("\t");
        customOut.sourceSelectSql = QStringLiteral("SELECT id, name FROM `dwd`.`users`;");
        const QString customSql = buildDorisS3OutfileSql(customOut, true);
        QVERIFY(customSql.contains(QStringLiteral("SELECT id, name FROM `dwd`.`users`\nINTO OUTFILE")));
        QVERIFY(customSql.contains(QStringLiteral("FORMAT AS csv")));
        QVERIFY(customSql.contains(QStringLiteral("\"column_separator\" = \"\\t\"")));

        // Invalid inputs
        DorisS3TvfSpec bad = spec;
        bad.uri = QStringLiteral("http://example.com/file.parquet");
        QVERIFY_EXCEPTION_THROWN(buildDorisS3TvfInsertSql(bad), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildDorisS3OutfileSql(bad), std::runtime_error);
        bad = spec;
        bad.format = QStringLiteral("avro");
        QVERIFY_EXCEPTION_THROWN(buildDorisS3TvfInsertSql(bad), std::runtime_error);
        bad = spec;
        bad.targetTable.clear();
        bad.sourceSelectSql.clear();
        QVERIFY_EXCEPTION_THROWN(buildDorisS3OutfileSql(bad), std::runtime_error);
        bad = spec;
        bad.sourceSelectSql = QStringLiteral("DELETE FROM `dwd`.`orders`");
        QVERIFY_EXCEPTION_THROWN(buildDorisS3OutfileSql(bad), std::runtime_error);
    }

    void migrationPlannerDialectsAndCurlPairing() {
        // 1. MySQL -> Doris UNIQUE KEY with PK reordering and Stream Load curl
        DorisMigrationPlanInput mysqlIn;
        mysqlIn.sourceKind = DatabaseKind::MySQL;
        mysqlIn.targetDb = QStringLiteral("ods");
        mysqlIn.keyModel = QStringLiteral("UNIQUE");
        mysqlIn.feHost = QStringLiteral("10.0.0.8");
        mysqlIn.feHttpPort = 8030;
        mysqlIn.user = QStringLiteral("etl_user");
        mysqlIn.sampleFilePath = QStringLiteral("/data/orders.csv");
        mysqlIn.sourceDdl = QStringLiteral(
            "CREATE TABLE `shop`.`orders` (\n"
            "  `note` TEXT NULL COMMENT 'user note',\n"
            "  `id` BIGINT NOT NULL,\n"
            "  `amount` DECIMAL(18, 4) NOT NULL,\n"
            "  `payload` JSON NULL,\n"
            "  `paid` BOOLEAN DEFAULT 0,\n"
            "  `created_at` DATETIME NOT NULL,\n"
            "  PRIMARY KEY (`id`)\n"
            ") ENGINE=InnoDB;");
        const DorisMigrationPlanResult mysqlPlan = buildDorisMigrationPlan(mysqlIn);
        QVERIFY(mysqlPlan.valid);
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("CREATE TABLE `ods`.`orders`")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("UNIQUE KEY(`id`)")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("DISTRIBUTED BY HASH(`id`) BUCKETS 8")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("`id` BIGINT NOT NULL")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("`note` STRING NULL COMMENT 'user note'")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("`amount` DECIMAL(18, 4)")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("`payload` JSON")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("`paid` BOOLEAN")));
        QVERIFY(mysqlPlan.dorisDdl.contains(QStringLiteral("`created_at` DATETIME")));
        QVERIFY(mysqlPlan.dorisDdl.indexOf(QStringLiteral("`id` BIGINT")) <
                mysqlPlan.dorisDdl.indexOf(QStringLiteral("`note` STRING")));
        QVERIFY(mysqlPlan.streamLoadCurl.contains(QStringLiteral("etl_user:***")));
        QVERIFY(mysqlPlan.streamLoadCurl.contains(QStringLiteral("/api/ods/orders/_stream_load")));
        QVERIFY(mysqlPlan.streamLoadCurl.contains(QStringLiteral("/data/orders.csv")));

        // 2. PostgreSQL
        DorisMigrationPlanInput pgIn;
        pgIn.sourceKind = DatabaseKind::PostgreSQL;
        pgIn.targetDb = QStringLiteral("ods");
        pgIn.sourceDdl = QStringLiteral(
            "CREATE TABLE public.events (\n"
            "  id BIGSERIAL NOT NULL,\n"
            "  name CHARACTER VARYING(128),\n"
            "  score NUMERIC(12, 2),\n"
            "  meta JSONB,\n"
            "  ts TIMESTAMP WITH TIME ZONE,\n"
            "  raw_bytes BYTEA,\n"
            "  CONSTRAINT pk_events PRIMARY KEY (id)\n"
            ");");
        const DorisMigrationPlanResult pgPlan = buildDorisMigrationPlan(pgIn);
        QVERIFY(pgPlan.valid);
        QVERIFY(pgPlan.dorisDdl.contains(QStringLiteral("`id` BIGINT NOT NULL")));
        QVERIFY(pgPlan.dorisDdl.contains(QStringLiteral("`name` VARCHAR(128)")));
        QVERIFY(pgPlan.dorisDdl.contains(QStringLiteral("`score` DECIMAL(12, 2)")));
        QVERIFY(pgPlan.dorisDdl.contains(QStringLiteral("`meta` JSON")));
        QVERIFY(pgPlan.dorisDdl.contains(QStringLiteral("`ts` DATETIME")));
        QVERIFY(pgPlan.dorisDdl.contains(QStringLiteral("`raw_bytes` STRING")));
        QVERIFY(!pgPlan.warnings.isEmpty());

        // 3. Oracle
        DorisMigrationPlanInput oraIn;
        oraIn.sourceKind = DatabaseKind::Oracle;
        oraIn.targetDb = QStringLiteral("ods");
        oraIn.keyModel = QStringLiteral("AGGREGATE");
        oraIn.sourceDdl = QStringLiteral(
            "CREATE TABLE HR.EMP (\n"
            "  EMP_ID NUMBER(18, 0) NOT NULL PRIMARY KEY,\n"
            "  SALARY NUMBER(10, 2),\n"
            "  FULL_NAME VARCHAR2(100 CHAR),\n"
            "  BIO CLOB,\n"
            "  UPDATED_AT TIMESTAMP(6)\n"
            ");");
        const DorisMigrationPlanResult oraPlan = buildDorisMigrationPlan(oraIn);
        QVERIFY(oraPlan.valid);
        QVERIFY(oraPlan.dorisDdl.contains(QStringLiteral("`EMP_ID` BIGINT NOT NULL")));
        QVERIFY(oraPlan.dorisDdl.contains(QStringLiteral("`SALARY` DECIMAL(10, 2) REPLACE")));
        QVERIFY(oraPlan.dorisDdl.contains(QStringLiteral("`FULL_NAME` VARCHAR(100) REPLACE")));
        QVERIFY(oraPlan.dorisDdl.contains(QStringLiteral("`BIO` STRING REPLACE")));
        QVERIFY(oraPlan.dorisDdl.contains(QStringLiteral("`UPDATED_AT` DATETIME(6) REPLACE")));
        QVERIFY(oraPlan.dorisDdl.contains(QStringLiteral("AGGREGATE KEY(`EMP_ID`)")));

        // 4. ClickHouse
        DorisMigrationPlanInput chIn;
        chIn.sourceKind = DatabaseKind::ClickHouse;
        chIn.targetDb = QStringLiteral("ods");
        chIn.sourceDdl = QStringLiteral(
            "CREATE TABLE analytics.hits (\n"
            "  user_id Int64,\n"
            "  trace_id UInt64,\n"
            "  url Nullable(String),\n"
            "  latency Float64,\n"
            "  event_time DateTime64(3)\n"
            ") ENGINE = MergeTree();");
        const DorisMigrationPlanResult chPlan = buildDorisMigrationPlan(chIn);
        QVERIFY(chPlan.valid);
        QVERIFY(chPlan.dorisDdl.contains(QStringLiteral("`user_id` BIGINT NOT NULL")));
        QVERIFY(chPlan.dorisDdl.contains(QStringLiteral("`trace_id` LARGEINT")));
        QVERIFY(chPlan.dorisDdl.contains(QStringLiteral("`url` STRING NULL")));
        QVERIFY(chPlan.dorisDdl.contains(QStringLiteral("`latency` DOUBLE")));
        QVERIFY(chPlan.dorisDdl.contains(QStringLiteral("`event_time` DATETIME(3)")));

        // 5. SQL Server
        DorisMigrationPlanInput msIn;
        msIn.sourceKind = DatabaseKind::SQLServer;
        msIn.targetDb = QStringLiteral("ods");
        msIn.sourceDdl = QStringLiteral(
            "CREATE TABLE [dbo].[Items] (\n"
            "  [ItemId] UNIQUEIDENTIFIER NOT NULL PRIMARY KEY,\n"
            "  [Title] NVARCHAR(MAX) NULL,\n"
            "  [Active] BIT NOT NULL,\n"
            "  [Created] DATETIME2(3) NOT NULL\n"
            ");");
        const DorisMigrationPlanResult msPlan = buildDorisMigrationPlan(msIn);
        QVERIFY(msPlan.valid);
        QVERIFY(msPlan.dorisDdl.contains(QStringLiteral("`ItemId` VARCHAR(36) NOT NULL")));
        QVERIFY(msPlan.dorisDdl.contains(QStringLiteral("`Title` STRING NULL")));
        QVERIFY(msPlan.dorisDdl.contains(QStringLiteral("`Active` BOOLEAN NOT NULL")));
        QVERIFY(msPlan.dorisDdl.contains(QStringLiteral("`Created` DATETIME(3) NOT NULL")));

        // Invalid cases
        DorisMigrationPlanInput emptyIn;
        QVERIFY(!buildDorisMigrationPlan(emptyIn).valid);
        DorisMigrationPlanInput badModel = mysqlIn;
        badModel.keyModel = QStringLiteral("UNKNOWN_MODEL");
        QVERIFY(!buildDorisMigrationPlan(badModel).valid);
    }

    void ingestPageCallbacksAndPasswordMasking() {
        QString lastPreviewSql;
        QString lastStatus;
        QString lastBadge;
        QString lastConsole;

        ui::DorisPageHost host;
        host.profile.host = QStringLiteral("127.0.0.1");
        host.profile.database = QStringLiteral("analytics");
        host.profile.user = QStringLiteral("admin");
        host.previewSql = [&](const QString &, const QString &sql, const QString &status) {
            lastPreviewSql = sql;
            lastStatus = status;
        };
        host.setStatus = [&](const QString &msg, const QString &) {
            lastStatus = msg;
        };
        host.setHeaderBadge = [&](const QString &text, const QString &) {
            lastBadge = text;
        };
        host.appendConsole = [&](const QString &msg) {
            lastConsole = msg;
        };

        ui::DorisIngestPage page(host);
        auto *saslPass = page.findChild<QLineEdit *>(QStringLiteral("dorisRoutineLoadSaslPass"));
        auto *s3Secret = page.findChild<QLineEdit *>(QStringLiteral("dorisS3SecretKey"));
        QVERIFY(saslPass != nullptr);
        QVERIFY(s3Secret != nullptr);
        QCOMPARE(saslPass->echoMode(), QLineEdit::Password);
        QCOMPARE(s3Secret->echoMode(), QLineEdit::Password);

        // Card 1: Routine Load preview redacts SASL password
        page.findChild<QLineEdit *>(QStringLiteral("dorisRoutineLoadJob"))->setText(QStringLiteral("rl_clicks"));
        page.findChild<QLineEdit *>(QStringLiteral("dorisRoutineLoadTable"))->setText(QStringLiteral("clicks"));
        page.findChild<QLineEdit *>(QStringLiteral("dorisRoutineLoadBrokers"))->setText(QStringLiteral("broker:9092"));
        page.findChild<QLineEdit *>(QStringLiteral("dorisRoutineLoadTopic"))->setText(QStringLiteral("clicks_topic"));
        saslPass->setText(QStringLiteral("super-secret-kafka-pw"));
        page.previewRoutineLoadCreateSql();
        QVERIFY(lastPreviewSql.contains(QStringLiteral("\"property.sasl.password\" = \"***\"")));
        QVERIFY(!lastPreviewSql.contains(QStringLiteral("super-secret-kafka-pw")));

        // Card 2: S3 import/export previews redact secret key
        page.findChild<QLineEdit *>(QStringLiteral("dorisS3Uri"))->setText(QStringLiteral("s3://bucket/path/*.parquet"));
        page.findChild<QLineEdit *>(QStringLiteral("dorisS3TargetTable"))->setText(QStringLiteral("clicks"));
        s3Secret->setText(QStringLiteral("super-secret-s3-key"));
        page.previewS3TvfInsertSql();
        QVERIFY(lastPreviewSql.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(!lastPreviewSql.contains(QStringLiteral("super-secret-s3-key")));

        page.previewS3OutfileSql();
        QVERIFY(lastPreviewSql.contains(QStringLiteral("INTO OUTFILE")));
        QVERIFY(lastPreviewSql.contains(QStringLiteral("\"s3.secret_key\" = \"***\"")));
        QVERIFY(!lastPreviewSql.contains(QStringLiteral("super-secret-s3-key")));

        // Card 3: Migration planner populates outputs and invokes previewSql
        auto *srcDdl = page.findChild<QPlainTextEdit *>(QStringLiteral("dorisMigrationSourceDdl"));
        srcDdl->setPlainText(QStringLiteral(
            "CREATE TABLE users (id BIGINT PRIMARY KEY, email VARCHAR(128) NOT NULL);"));
        page.generateMigrationPlan();
        const QString outDdl = page.findChild<QPlainTextEdit *>(QStringLiteral("dorisMigrationOutputDdl"))->toPlainText();
        const QString outCurl = page.findChild<QPlainTextEdit *>(QStringLiteral("dorisMigrationOutputCurl"))->toPlainText();
        QVERIFY(outDdl.contains(QStringLiteral("CREATE TABLE `analytics`.`users`")));
        QVERIFY(outCurl.contains(QStringLiteral("admin:***")));
        QVERIFY(lastPreviewSql.contains(QStringLiteral("CREATE TABLE `analytics`.`users`")));
        QVERIFY(!lastBadge.isEmpty());

        // Busy state & theme refresh
        page.setBusy(true);
        QVERIFY(!page.findChild<QPushButton *>(QStringLiteral("dorisRoutineLoadPreviewBtn"))->isEnabled());
        QVERIFY(!page.findChild<QPushButton *>(QStringLiteral("dorisMigrationGenerateBtn"))->isEnabled());
        page.setBusy(false);
        QVERIFY(page.findChild<QPushButton *>(QStringLiteral("dorisRoutineLoadPreviewBtn"))->isEnabled());
        page.refreshThemeStyles();
    }
};

QTEST_MAIN(DorisIngestTest)
#include "doris_ingest_test.moc"
