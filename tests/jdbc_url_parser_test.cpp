// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_jdbc_fill.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "quesail/types.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QtTest>

class JdbcUrlParserTest final : public QObject {
    Q_OBJECT

private slots:
    void kyuubiZooKeeperHaUrlParsesAndValidates() {
        const QString url = QStringLiteral(
            "jdbc:kyuubi://zk-001:2181,zk-002:2181,zk-003:2181/iceberg;"
            "serviceDiscoveryMode=zooKeeper;zooKeeperNamespace=test");
        const auto parsed = quesail::parseJdbcConnectionUrl(url, quesail::DatabaseKind::Kyuubi);
        QVERIFY(parsed.valid);
        QVERIFY(parsed.multiHost);
        QVERIFY(!parsed.hadEmbeddedSecret);
        QCOMPARE(parsed.detectedDriver, quesail::DatabaseKind::Kyuubi);
        QCOMPARE(parsed.host, QStringLiteral("zk-001"));
        QCOMPARE(parsed.port, 2181);
        QCOMPARE(parsed.database, QStringLiteral("iceberg"));
        QCOMPARE(parsed.sanitizedUrl, url);
        QVERIFY(quesail::validateDirectJdbcUrl(url).isEmpty());

        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::Kyuubi;
        profile.tls = false;
        profile.jdbcDriverClass = QStringLiteral("org.apache.kyuubi.jdbc.KyuubiHiveDriver");
        profile.jdbcConnectionUrl = url;
        quesail::validateManualJdbc(profile);
        QVERIFY(quesail::supportsDirectJdbcUrlMode(quesail::DatabaseKind::Kyuubi));
        QCOMPARE(QString::fromLatin1(quesail::manualJdbcProfile(quesail::DatabaseKind::Kyuubi)->exampleUrl),
                 QStringLiteral("jdbc:kyuubi://host:10009/default"));
    }

    void kyuubiSemicolonAndQueryEngineParsing() {
        const QString semiUrl = QStringLiteral(
            "jdbc:kyuubi://zk-001:2181,zk-002:2181/iceberg;"
            "serviceDiscoveryMode=zooKeeper;kyuubi.engine.type=SPARK_SQL");
        const auto parsedSemi = quesail::parseJdbcConnectionUrl(semiUrl, quesail::DatabaseKind::Kyuubi);
        QVERIFY(parsedSemi.valid);
        QCOMPARE(parsedSemi.sqlDialectOverride, QStringLiteral("sparksql"));

        quesail::ConnectionProfile p;
        p.driver = quesail::DatabaseKind::Kyuubi;
        p.jdbcConnectionUrl = semiUrl;
        const auto versionsSemi = quesail::compilerServerVersions(p);
        QVERIFY(versionsSemi.queryEngine.has_value());
        QCOMPARE(versionsSemi.queryEngine->dialect, quesail::sql::compiler::Dialect::SparkSql);

        // Query-style with JDBC backend
        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:kyuubi://host:10009/default?kyuubi.engine.type=JDBC;kyuubi.engine.jdbc.type=doris");
        const auto versionsDoris = quesail::compilerServerVersions(p);
        QVERIFY(versionsDoris.queryEngine.has_value());
        QCOMPARE(versionsDoris.queryEngine->extension, quesail::sql::compiler::SqlExtension::Doris);

        // Conflicting duplicate engine types must stay unknown/empty.
        p.jdbcConnectionUrl = QStringLiteral(
            "jdbc:hive2://example.invalid:10009/default?kyuubi.engine.type=TRINO;kyuubi.engine.type=SPARK_SQL");
        QCOMPARE(quesail::configuredKyuubiEngine(p), QStringLiteral("UNKNOWN"));
        QVERIFY(!quesail::compilerServerVersions(p).queryEngine.has_value());
    }

    void sqlDialectOverrideTakesPriorityAndSerializes() {
        QVERIFY(quesail::supportsUserDialectSelection(quesail::DatabaseKind::Kyuubi));
        QVERIFY(!quesail::supportsUserDialectSelection(quesail::DatabaseKind::MySQL));
        QVERIFY(!quesail::supportsUserDialectSelection(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(!quesail::supportsUserDialectSelection(quesail::DatabaseKind::Hive));
        QVERIFY(!quesail::supportsUserDialectSelection(quesail::DatabaseKind::SparkSql));

        quesail::ConnectionProfile p;
        p.driver = quesail::DatabaseKind::Kyuubi;
        p.jdbcConnectionUrl = QStringLiteral("jdbc:kyuubi://host:10009/iceberg?kyuubi.engine.type=HIVE_SQL");
        p.sqlDialectOverride = QStringLiteral("sparksql");

        QCOMPARE(quesail::configuredKyuubiEngine(p), QStringLiteral("SPARK_SQL"));
        const auto versions = quesail::compilerServerVersions(p);
        QVERIFY(versions.queryEngine.has_value());
        QCOMPARE(versions.queryEngine->dialect, quesail::sql::compiler::Dialect::SparkSql);
        QCOMPARE(quesail::connectionScriptDialect(p), quesail::sql::Dialect::SparkSql);
        QCOMPARE(quesail::resolvedDialectLabel(p), QStringLiteral("Spark SQL"));

        const auto json = quesail::connectionOptionsJson(p);
        QCOMPARE(json.value(QStringLiteral("sqlDialectOverride")).toString(), QStringLiteral("sparksql"));

        quesail::ConnectionProfile loaded;
        loaded.driver = quesail::DatabaseKind::Kyuubi;
        quesail::readConnectionOptions(loaded, json);
        QCOMPARE(loaded.sqlDialectOverride, QStringLiteral("sparksql"));

        const auto temp = quesail::profileWithSqlDialectOverride(p, QStringLiteral("trino"));
        QCOMPARE(temp.sqlDialectOverride, QStringLiteral("trino"));
        QCOMPARE(quesail::configuredKyuubiEngine(temp), QStringLiteral("TRINO"));
        QCOMPARE(quesail::connectionScriptDialect(temp), quesail::sql::Dialect::Trino);
        // Original unchanged.
        QCOMPARE(p.sqlDialectOverride, QStringLiteral("sparksql"));
    }

    void parsesCommonDialectsAndStripsEmbeddedSecrets() {
        const auto mysql = quesail::parseJdbcConnectionUrl(
            QStringLiteral("jdbc:mysql://db.internal:3307/orders?user=alice&password=s3cr3t&useSSL=true&characterEncoding=utf8mb4&connectTimeout=15000"));
        QVERIFY(mysql.valid);
        QCOMPARE(mysql.detectedDriver, quesail::DatabaseKind::MySQL);
        QCOMPARE(mysql.host, QStringLiteral("db.internal"));
        QCOMPARE(mysql.port, 3307);
        QCOMPARE(mysql.database, QStringLiteral("orders"));
        QVERIFY(mysql.hadEmbeddedSecret);
        QCOMPARE(mysql.user, QStringLiteral("alice"));
        QCOMPARE(mysql.password, QStringLiteral("s3cr3t"));
        QVERIFY(mysql.tls.has_value() && *mysql.tls);
        QCOMPARE(mysql.charset, QStringLiteral("utf8mb4"));
        QVERIFY(mysql.connectTimeoutSec.has_value() && *mysql.connectTimeoutSec == 15);
        QVERIFY(!mysql.sanitizedUrl.contains(QStringLiteral("s3cr3t")));
        QVERIFY(quesail::validateDirectJdbcUrl(mysql.sanitizedUrl).isEmpty());

        const auto pg = quesail::parseJdbcConnectionUrl(
            QStringLiteral("jdbc:postgresql://pg.local:5432/analytics?sslmode=verify-full&ApplicationName=demo"));
        QVERIFY(pg.valid);
        QCOMPARE(pg.detectedDriver, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(pg.tls.has_value() && *pg.tls);
        QCOMPARE(pg.extraProperties.size(), 1);
        QCOMPARE(pg.extraProperties.front().first, QStringLiteral("ApplicationName"));

        const auto oraSvc = quesail::parseJdbcConnectionUrl(
            QStringLiteral("jdbc:oracle:thin:scott/tiger@//ora.local:1521/FREEPDB1"));
        QVERIFY(oraSvc.valid);
        QCOMPARE(oraSvc.detectedDriver, quesail::DatabaseKind::Oracle);
        QVERIFY(oraSvc.hadEmbeddedSecret);
        QCOMPARE(oraSvc.user, QStringLiteral("scott"));
        QCOMPARE(oraSvc.password, QStringLiteral("tiger"));
        QCOMPARE(oraSvc.host, QStringLiteral("ora.local"));
        QCOMPARE(oraSvc.port, 1521);
        QCOMPARE(oraSvc.database, QStringLiteral("FREEPDB1"));
        QVERIFY(!oraSvc.sanitizedUrl.contains(QStringLiteral("tiger")));

        const auto oraSid = quesail::parseJdbcConnectionUrl(
            QStringLiteral("jdbc:oracle:thin:@ora2.local:1522:ORCL"));
        QVERIFY(oraSid.valid);
        QCOMPARE(oraSid.host, QStringLiteral("ora2.local"));
        QCOMPARE(oraSid.port, 1522);
        QCOMPARE(oraSid.database, QStringLiteral("ORCL"));

        const auto hive = quesail::parseJdbcConnectionUrl(
            QStringLiteral("jdbc:hive2://hs2.local:10000/dw;transportMode=http;httpPath=cliservice;principal=hive/hs2@REALM"));
        QVERIFY(hive.valid);
        QCOMPARE(hive.detectedDriver, quesail::DatabaseKind::Hive);
        QCOMPARE(hive.hiveHttpPath, QStringLiteral("cliservice"));
        QCOMPARE(hive.hivePrincipal, QStringLiteral("hive/hs2@REALM"));

        const auto dm = quesail::parseJdbcConnectionUrl(
            QStringLiteral("jdbc:dm://dm1:5236,dm2:5236/DMSERVER"));
        QVERIFY(dm.valid);
        QVERIFY(dm.multiHost);
        QCOMPARE(dm.detectedDriver, quesail::DatabaseKind::Dameng);
        QCOMPARE(dm.database, QStringLiteral("DMSERVER"));
    }

    void directJdbcUrlValidationAllowsHaAndRejectsSecrets() {
        QVERIFY(!quesail::validateDirectJdbcUrl(QStringLiteral("http://not-jdbc")).isEmpty());
        QVERIFY(!quesail::validateDirectJdbcUrl(
                     QStringLiteral("jdbc:kyuubi://zk1:2181/db;password=abc"))
                     .isEmpty());
        QVERIFY(!quesail::validateDirectJdbcUrl(
                     QStringLiteral("jdbc:mysql://alice:secret@host:3306/db"))
                     .isEmpty());
        QVERIFY(quesail::validateDirectJdbcUrl(
                    QStringLiteral("jdbc:hive2://zk1:2181,zk2:2181/default;serviceDiscoveryMode=zooKeeper;zooKeeperNamespace=hiveserver2"))
                    .isEmpty());
    }

    void nonDestructiveFormFillPreservesExistingFields() {
        QLineEdit name, host, db, user, pass;
        QSpinBox port;
        QCheckBox tls, passwordless;
        QPlainTextEdit jdbcUrl, extra;
        QComboBox dialect;

        host.setText(QStringLiteral("existing-host"));
        port.setRange(1, 65535);
        port.setValue(3306);
        user.setText(QStringLiteral("keep_user"));
        passwordless.setChecked(true);
        dialect.addItem(QStringLiteral("Auto"), QString{});
        dialect.addItem(QStringLiteral("Spark SQL"), QStringLiteral("sparksql"));
        dialect.addItem(QStringLiteral("Hive SQL"), QStringLiteral("hive"));

        quesail::ui::JdbcFormFillTargets mysqlTargets;
        mysqlTargets.kind = quesail::DatabaseKind::MySQL;
        mysqlTargets.defaultPort = 3306;
        mysqlTargets.name = &name;
        mysqlTargets.host = &host;
        mysqlTargets.port = &port;
        mysqlTargets.database = &db;
        mysqlTargets.user = &user;
        mysqlTargets.password = &pass;
        mysqlTargets.passwordless = &passwordless;
        mysqlTargets.tls = &tls;
        mysqlTargets.jdbcUrl = &jdbcUrl;
        mysqlTargets.extraOptions = &extra;

        const auto mysqlRes = quesail::ui::applyParsedJdbcUrlToMissingFields(
            QStringLiteral("jdbc:mysql://new-host:3308/sales?user=new_user&password=pw123&useSSL=true&serverTimezone=UTC"),
            mysqlTargets);
        QVERIFY(mysqlRes.ok);
        QCOMPARE(host.text(), QStringLiteral("existing-host")); // preserved
        QCOMPARE(user.text(), QStringLiteral("keep_user"));     // preserved
        QCOMPARE(port.value(), 3308);                           // default replaced
        QCOMPARE(db.text(), QStringLiteral("sales"));           // empty filled
        QCOMPARE(pass.text(), QStringLiteral("pw123"));         // empty filled
        QVERIFY(!passwordless.isChecked());
        QVERIFY(tls.isChecked());
        QVERIFY(extra.toPlainText().contains(QStringLiteral("serverTimezone=UTC")));
        QVERIFY(!jdbcUrl.toPlainText().contains(QStringLiteral("pw123")));

        // Kyuubi URL mode: strips password and fills SQL dialect when empty.
        QPlainTextEdit kyuubiUrl;
        QLineEdit kUser, kPass;
        QCheckBox kNoPass;
        dialect.setCurrentIndex(0);
        quesail::ui::JdbcFormFillTargets kTargets;
        kTargets.kind = quesail::DatabaseKind::Kyuubi;
        kTargets.isManualJdbc = true;
        kTargets.inUrlMode = true;
        kTargets.user = &kUser;
        kTargets.password = &kPass;
        kTargets.passwordless = &kNoPass;
        kTargets.jdbcUrl = &kyuubiUrl;
        kTargets.sqlDialect = &dialect;
        const auto kRes = quesail::ui::applyParsedJdbcUrlToMissingFields(
            QStringLiteral("jdbc:kyuubi://zk1:2181,zk2:2181/iceberg;serviceDiscoveryMode=zooKeeper;kyuubi.engine.type=SPARK_SQL;password=secret"),
            kTargets);
        QVERIFY(kRes.ok);
        QCOMPARE(dialect.currentData().toString(), QStringLiteral("sparksql"));
        QCOMPARE(kPass.text(), QStringLiteral("secret"));
        QVERIFY(!kyuubiUrl.toPlainText().contains(QStringLiteral("secret")));
        QVERIFY(kyuubiUrl.toPlainText().contains(QStringLiteral("zk1:2181,zk2:2181/iceberg")));
    }
};

QTEST_MAIN(JdbcUrlParserTest)
#include "jdbc_url_parser_test.moc"
