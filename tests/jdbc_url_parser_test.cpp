// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_jdbc_fill.hpp"
#include "quesail/catalog.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/jdbc_url_parser.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/object_management.hpp"
#include "quesail/sql_dialect_override.hpp"
#include "quesail/types.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QSpinBox>
#include <QtTest>
#include <stdexcept>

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

    void openGaussClusterDirectUrlAndMultiHostHelpers() {
        using quesail::DatabaseKind;
        QVERIFY(quesail::supportsDirectJdbcUrlMode(DatabaseKind::OpenGauss));
        QVERIFY(quesail::usesPostgresDatabaseCatalogJdbc(DatabaseKind::OpenGauss));
        QVERIFY(quesail::usesPostgresDatabaseCatalogJdbc(DatabaseKind::GaussDb));
        QVERIFY(!quesail::hasGaussDatabaseNode(DatabaseKind::OpenGauss));

        const QString url = QStringLiteral(
            "jdbc:opengauss://n1.local:5432,n2.local:5432/biz_db?targetServerType=master&user=omm&password=secret");
        const auto parsedDefault = quesail::parseJdbcConnectionUrl(url);
        QVERIFY(parsedDefault.valid);
        QVERIFY(parsedDefault.multiHost);
        QVERIFY(parsedDefault.hadEmbeddedSecret);
        QCOMPARE(parsedDefault.detectedDriver, DatabaseKind::OpenGauss);
        QCOMPARE(parsedDefault.database, QStringLiteral("biz_db"));
        QCOMPARE(parsedDefault.user, QStringLiteral("omm"));
        QCOMPARE(parsedDefault.password, QStringLiteral("secret"));
        QVERIFY(!parsedDefault.sanitizedUrl.contains(QStringLiteral("secret")));

        QCOMPARE(quesail::parseJdbcConnectionUrl(url, DatabaseKind::GaussDb).detectedDriver, DatabaseKind::GaussDb);
        QCOMPARE(quesail::parseJdbcConnectionUrl(url, DatabaseKind::MogDb).detectedDriver, DatabaseKind::MogDb);

        QCOMPARE(quesail::rewritePostgresJdbcUrlDatabase(
                     QStringLiteral("jdbc:opengauss://n1:5432,n2:5432/postgres?targetServerType=master"),
                     QStringLiteral("biz_db")),
                 QStringLiteral("jdbc:opengauss://n1:5432,n2:5432/biz_db?targetServerType=master"));
        QCOMPARE(quesail::rewritePostgresJdbcUrlDatabase(
                     QStringLiteral("jdbc:opengauss://n1:5432,n2:5432?targetServerType=master"),
                     QStringLiteral("biz db")),
                 QStringLiteral("jdbc:opengauss://n1:5432,n2:5432/biz%20db?targetServerType=master"));
        QCOMPARE(quesail::rewritePostgresJdbcUrlDatabase(
                     QStringLiteral("jdbc:opengauss://n1:5432/postgres"),
                     QString{}),
                 QStringLiteral("jdbc:opengauss://n1:5432/postgres"));

        QCOMPARE(quesail::formatPostgresClusterEndpoints(QStringLiteral("n1.local"), 5432),
                 QStringLiteral("n1.local:5432"));
        QCOMPARE(quesail::formatPostgresClusterEndpoints(QStringLiteral("n1:5433, n2, [::1]:5434, [2001:db8::1]"), 5432),
                 QStringLiteral("n1:5433,n2:5432,[::1]:5434,[2001:db8::1]:5432"));
        QCOMPARE(quesail::formatPostgresClusterEndpoints(QStringLiteral("::1"), 5432),
                 QStringLiteral("[::1]:5432"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 quesail::formatPostgresClusterEndpoints(QStringLiteral("n1:5432,"), 5432));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 quesail::formatPostgresClusterEndpoints(QStringLiteral("n1:70000"), 5432));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 quesail::formatPostgresClusterEndpoints(QStringLiteral("bad host"), 5432));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 quesail::formatPostgresClusterEndpoints(QStringLiteral("n1"), 0));
    }

    void openGaussCatalogListsDatabasesSchemasAndPartitionedTables() {
        using namespace quesail;
        class Fixture final : public Database {
        public:
            bool hasPartTypeColumn = true;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                QueryResult res;
                if (sql.contains(QStringLiteral("pg_database"))) {
                    res.rows = {{QStringLiteral("postgres"), QStringLiteral("1")},
                                {QStringLiteral("biz_db"), QStringLiteral("2")}};
                } else if (sql.contains(QStringLiteral("current_database"))) {
                    res.rows = {{QStringLiteral("biz_db")}};
                } else if (sql.contains(QStringLiteral("pg_namespace")) && !sql.contains(QStringLiteral("pg_class"))) {
                    res.rows = {{QStringLiteral("public")}, {QStringLiteral("sales")}};
                } else if (sql.contains(QStringLiteral("sql_compatibility"))) {
                    res.rows = {{QStringLiteral("(openGauss 6.0.0)"), QStringLiteral("A")}};
                }
                return res;
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &, QueryLimits,
                                     const Cancellation &) override {
                QueryResult res;
                if (sql.contains(QStringLiteral("gs_matview")))
                    return res;
                if (sql.contains(QStringLiteral("c.parttype")) && !hasPartTypeColumn) {
                    res.error = QStringLiteral("column c.parttype does not exist");
                    return res;
                }
                if (sql.contains(QStringLiteral("c.relkind IN ('r','p','f')"))) {
                    res.rows = {
                        {QStringLiteral("orders"), QStringLiteral("TABLE"), QStringLiteral("普通表")},
                        {QStringLiteral("orders_part"), QStringLiteral("PARTITIONED TABLE"), QStringLiteral("分区表")},
                        {QStringLiteral("ext_orders"), QStringLiteral("FOREIGN TABLE"), QStringLiteral("外表")},
                    };
                } else if (sql.contains(QStringLiteral("c.relkind IN ('r','p','f','v')"))) {
                    res.rows = {
                        {QStringLiteral("sales"), QStringLiteral("orders_part"), QStringLiteral("table"), QStringLiteral("分区表")},
                        {QStringLiteral("sales"), QStringLiteral("ext_orders"), QStringLiteral("table"), QStringLiteral("外表")},
                    };
                } else if (sql.contains(QStringLiteral("c.relkind='v'"))) {
                    res.rows = {{QStringLiteral("v_orders"), QStringLiteral("VIEW"), QStringLiteral("订单视图")}};
                }
                return res;
            }
            QueryResult jdbcMetadata(JdbcMetadata kind, const QString &, const QString &, QueryLimits,
                                     const Cancellation &) override {
                QueryResult res;
                if (kind == JdbcMetadata::Tables) {
                    res.columns = QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                                              QStringLiteral("TABLE_TYPE"), QStringLiteral("REMARKS")};
                } else if (kind == JdbcMetadata::Columns) {
                    res.columns = QStringList{QStringLiteral("TABLE_SCHEM"), QStringLiteral("TABLE_NAME"),
                                              QStringLiteral("COLUMN_NAME"), QStringLiteral("TYPE_NAME"),
                                              QStringLiteral("COLUMN_SIZE"), QStringLiteral("DECIMAL_DIGITS"),
                                              QStringLiteral("DATA_TYPE"), QStringLiteral("NULLABLE"),
                                              QStringLiteral("REMARKS")};
                }
                return res;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("openGauss 6.0.0"); }
        } db;

        ConnectionProfile profile;
        profile.id = QStringLiteral("og-cluster");
        profile.driver = DatabaseKind::OpenGauss;
        profile.jdbcConnectionUrl = QStringLiteral("jdbc:opengauss://n1:5432,n2:5432/custom_cfg?targetServerType=master");

        CatalogNode root;
        root.kind = QStringLiteral("connection");
        const auto dbs = loadCatalog(db, profile, root, cancellation());
        QVERIFY2(dbs.error.isEmpty(), qPrintable(dbs.error));
        QStringList dbNames;
        for (const auto &node : dbs.nodes) {
            if (node.kind == QStringLiteral("database"))
                dbNames.append(node.name);
        }
        QCOMPARE(dbNames, (QStringList{QStringLiteral("postgres"),
                                       QStringLiteral("biz_db"),
                                       QStringLiteral("custom_cfg")}));

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("biz_db");
        const auto schemas = loadCatalog(db, profile, dbNode, cancellation());
        QVERIFY2(schemas.error.isEmpty(), qPrintable(schemas.error));
        QStringList schemaNames;
        for (const auto &node : schemas.nodes) {
            if (node.kind == QStringLiteral("schema"))
                schemaNames.append(node.name);
        }
        QCOMPARE(schemaNames, (QStringList{QStringLiteral("public"), QStringLiteral("sales")}));

        CatalogNode tablesNode;
        tablesNode.kind = QStringLiteral("tables");
        tablesNode.database = QStringLiteral("biz_db");
        tablesNode.schema = QStringLiteral("sales");
        const auto tables = loadCatalog(db, profile, tablesNode, cancellation());
        QVERIFY2(tables.error.isEmpty(), qPrintable(tables.error));
        QCOMPARE(tables.nodes.size(), 3);
        QCOMPARE(tables.nodes[1].name, QStringLiteral("orders_part"));
        QCOMPARE(tables.nodes[1].detail, QStringLiteral("PARTITIONED TABLE"));
        QCOMPARE(tables.nodes[2].name, QStringLiteral("ext_orders"));
        QCOMPARE(tables.nodes[2].detail, QStringLiteral("FOREIGN TABLE"));

        // Fallback query without c.parttype also lists all tables.
        db.hasPartTypeColumn = false;
        const auto fallbackTables = loadCatalog(db, profile, tablesNode, cancellation());
        QVERIFY2(fallbackTables.error.isEmpty(), qPrintable(fallbackTables.error));
        QCOMPARE(fallbackTables.nodes.size(), 3);

        CatalogNode viewsNode = tablesNode;
        viewsNode.kind = QStringLiteral("views");
        const auto views = loadCatalog(db, profile, viewsNode, cancellation());
        QVERIFY2(views.error.isEmpty(), qPrintable(views.error));
        QCOMPARE(views.nodes.size(), 1);
        QCOMPARE(views.nodes[0].kind, QStringLiteral("view"));
        QCOMPARE(views.nodes[0].name, QStringLiteral("v_orders"));

        // collectMetadata supplements relations missed by empty JdbcMetadata::Tables.
        profile.database = QStringLiteral("biz_db");
        const auto meta = collectMetadata(db, profile, QStringLiteral("sales"), cancellation());
        QVERIFY(meta.usable());
        bool sawPart = false, sawForeign = false;
        for (const auto &obj : meta.objects) {
            if (obj.schema == QStringLiteral("sales") && obj.name == QStringLiteral("orders_part"))
                sawPart = true;
            if (obj.schema == QStringLiteral("sales") && obj.name == QStringLiteral("ext_orders"))
                sawForeign = true;
        }
        QVERIFY(sawPart && sawForeign);
    }

    void openGaussAndPostgresObjectCommentsLoaded() {
        using namespace quesail;
        class CommentFixture final : public Database {
        public:
            QStringList seenSqls;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                return executeBound(sql, {}, {}, {});
            }
            QueryResult executeBound(const QString &sql, const QVector<QVariant> &, QueryLimits,
                                     const Cancellation &) override {
                seenSqls.append(sql);
                QueryResult res;
                if (sql.contains(QStringLiteral("pg_database")) && sql.contains(QStringLiteral("shobj_description"))) {
                    if (sql.contains(QStringLiteral("'' AS detail"))) {
                        res.columns = QStringList{QStringLiteral("datname"), QStringLiteral("detail"), QStringLiteral("oid"), QStringLiteral("quesail_comment")};
                        res.rows = {{QStringLiteral("biz_db"), QString{}, QStringLiteral("10"), QStringLiteral("业务库注释")}};
                    } else {
                        res.columns = QStringList{QStringLiteral("datname"), QStringLiteral("oid"), QStringLiteral("comment")};
                        res.rows = {{QStringLiteral("biz_db"), QStringLiteral("10"), QStringLiteral("业务库注释")}};
                    }
                    return res;
                }
                if (sql.contains(QStringLiteral("pg_namespace")) && sql.contains(QStringLiteral("obj_description")) &&
                    !sql.contains(QStringLiteral("pg_class")) && !sql.contains(QStringLiteral("pg_proc")) &&
                    !sql.contains(QStringLiteral("pg_package")) && !sql.contains(QStringLiteral("gs_package"))) {
                    if (sql.contains(QStringLiteral("information_schema.schemata"))) {
                        res.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("detail"), QStringLiteral("object_key"), QStringLiteral("quesail_comment")};
                        res.rows = {{QStringLiteral("sales"), QString{}, QString{}, QStringLiteral("销售模式注释")}};
                    } else {
                        res.columns = QStringList{QStringLiteral("nspname"), QStringLiteral("comment")};
                        res.rows = {{QStringLiteral("sales"), QStringLiteral("销售模式注释")}};
                    }
                    return res;
                }
                if (sql.contains(QStringLiteral("current_database"))) {
                    res.rows = {{QStringLiteral("biz_db")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("information_schema.sequences")) && sql.contains(QStringLiteral("obj_description"))) {
                    res.columns = QStringList{QStringLiteral("sequence_name"), QStringLiteral("comment")};
                    res.rows = {{QStringLiteral("seq_order_id"), QStringLiteral("订单序列注释")}};
                    return res;
                }
                if ((sql.contains(QStringLiteral("pg_package")) || sql.contains(QStringLiteral("gs_package"))) &&
                    sql.contains(QStringLiteral("obj_description"))) {
                    res.columns = QStringList{QStringLiteral("pkgname"), QStringLiteral("oid"), QStringLiteral("comment")};
                    res.rows = {{QStringLiteral("pkg_billing"), QStringLiteral("501"), QStringLiteral("账单包注释")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class t"))) {
                    res.rows = {{QStringLiteral("user_id"), QStringLiteral("bigint"), 1, QString{}, 0, QString{}, QString{}}};
                    return res;
                }
                if (sql.contains(QStringLiteral("SELECT c.oid,COALESCE(d.description,'')"))) {
                    res.rows = {{QStringLiteral("16384"), QString{}, QString{}}};
                    return res;
                }
                if (sql.contains(QStringLiteral("FROM pg_catalog.pg_index i JOIN pg_catalog.pg_class c"))) {
                    res.rows = {{QStringLiteral("idx_orders_user"),
                                 QStringLiteral("CREATE INDEX idx_orders_user ON sales.orders USING btree (user_id)"),
                                 0, QStringLiteral("用户索引注释"), 1, QStringLiteral("16390"),
                                 QString{}, QString{}, QStringLiteral("i")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("pg_get_userbyid(p.proowner)"))) {
                    res.columns = QStringList{QStringLiteral("所有者"), QStringLiteral("语言"), QStringLiteral("注释")};
                    res.rows = {{QStringLiteral("opengauss"), QStringLiteral("plpgsql"), QStringLiteral("函数详情注释")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("pg_get_userbyid(c.relowner)"))) {
                    res.columns = QStringList{QStringLiteral("所有者"), QStringLiteral("注释"), QStringLiteral("已填充")};
                    res.rows = {{QStringLiteral("opengauss"), QStringLiteral("视图详情注释"), QString{}}};
                    return res;
                }
                if (sql.contains(QStringLiteral("pg_get_functiondef"))) {
                    res.columns = QStringList{QStringLiteral("nspname"), QStringLiteral("proname"), QStringLiteral("lanname"), QStringLiteral("definition"), QStringLiteral("prokind")};
                    res.rows = {{QStringLiteral("sales"), QStringLiteral("fn_calc"), QStringLiteral("plpgsql"),
                                 QStringLiteral("CREATE OR REPLACE FUNCTION sales.fn_calc(x integer) RETURNS integer AS $$ BEGIN RETURN x; END; $$ LANGUAGE plpgsql;"),
                                 QStringLiteral("f")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("pg_get_viewdef"))) {
                    res.columns = QStringList{QStringLiteral("definition")};
                    res.rows = {{QStringLiteral("SELECT 1 AS id")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("pg_proc")) && sql.contains(QStringLiteral("obj_description"))) {
                    res.columns = QStringList{QStringLiteral("proname"), QStringLiteral("oid"), QStringLiteral("args"), QStringLiteral("quesail_comment")};
                    if (sql.contains(QStringLiteral("'p'")))
                        res.rows = {{QStringLiteral("sp_sync"), QStringLiteral("202"), QStringLiteral("id integer"), QStringLiteral("存储过程注释")}};
                    else
                        res.rows = {{QStringLiteral("fn_calc"), QStringLiteral("201"), QStringLiteral("x integer"), QStringLiteral("函数注释")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("gs_matview")) && sql.contains(QStringLiteral("obj_description"))) {
                    res.rows = {{QStringLiteral("mv_daily"), QStringLiteral("301"), 0, 0, QStringLiteral("物化视图注释")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("c.relkind='v'")) && sql.contains(QStringLiteral("obj_description"))) {
                    res.rows = {{QStringLiteral("v_orders"), QStringLiteral("VIEW"), QStringLiteral("视图注释")}};
                    return res;
                }
                return res;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("openGauss 6.0.0"); }
        };

        CommentFixture db;
        ConnectionProfile og;
        og.id = QStringLiteral("og-cmt");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("biz_db");

        CatalogNode root;
        root.kind = QStringLiteral("connection");
        const auto ogDbs = loadCatalog(db, og, root, cancellation());
        QVERIFY2(ogDbs.error.isEmpty(), qPrintable(ogDbs.error));
        QCOMPARE(ogDbs.nodes.first().comment, QStringLiteral("业务库注释"));

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("biz_db");
        const auto ogSchemas = loadCatalog(db, og, dbNode, cancellation());
        QVERIFY2(ogSchemas.error.isEmpty(), qPrintable(ogSchemas.error));
        QCOMPARE(ogSchemas.nodes.first().comment, QStringLiteral("销售模式注释"));

        CatalogNode viewsNode;
        viewsNode.kind = QStringLiteral("views");
        viewsNode.database = QStringLiteral("biz_db");
        viewsNode.schema = QStringLiteral("sales");
        const auto ogViews = loadCatalog(db, og, viewsNode, cancellation());
        QCOMPARE(ogViews.nodes.first().comment, QStringLiteral("视图注释"));

        CatalogNode mvNode = viewsNode;
        mvNode.kind = QStringLiteral("materializedViews");
        const auto ogMvs = loadCatalog(db, og, mvNode, cancellation());
        QCOMPARE(ogMvs.nodes.first().comment, QStringLiteral("物化视图注释"));

        CatalogNode fnNode = viewsNode;
        fnNode.kind = QStringLiteral("functions");
        const auto ogFns = loadCatalog(db, og, fnNode, cancellation());
        QCOMPARE(ogFns.nodes.first().comment, QStringLiteral("函数注释"));

        CatalogNode spNode = viewsNode;
        spNode.kind = QStringLiteral("procedures");
        const auto ogSps = loadCatalog(db, og, spNode, cancellation());
        QCOMPARE(ogSps.nodes.first().comment, QStringLiteral("存储过程注释"));

        CatalogNode seqNode = viewsNode;
        seqNode.kind = QStringLiteral("sequences");
        const auto ogSeqs = loadCatalog(db, og, seqNode, cancellation());
        QVERIFY2(ogSeqs.error.isEmpty(), qPrintable(ogSeqs.error));
        QCOMPARE(ogSeqs.nodes.first().comment, QStringLiteral("订单序列注释"));

        CatalogNode pkgNode = viewsNode;
        pkgNode.kind = QStringLiteral("packages");
        const auto ogPkgs = loadCatalog(db, og, pkgNode, cancellation());
        QVERIFY2(ogPkgs.error.isEmpty(), qPrintable(ogPkgs.error));
        QCOMPARE(ogPkgs.nodes.first().comment, QStringLiteral("账单包注释"));

        // PostgreSQL native path: database, schema, index comments
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-cmt");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("biz_db");
        const auto pgDbs = loadCatalog(db, pg, root, cancellation());
        QCOMPARE(pgDbs.nodes.first().comment, QStringLiteral("业务库注释"));
        const auto pgSchemas = loadCatalog(db, pg, dbNode, cancellation());
        QCOMPARE(pgSchemas.nodes.first().comment, QStringLiteral("销售模式注释"));
        CatalogNode idxNode = viewsNode;
        idxNode.kind = QStringLiteral("indexes");
        idxNode.object = QStringLiteral("orders");
        const auto pgIdxs = loadCatalog(db, pg, idxNode, cancellation());
        QVERIFY2(pgIdxs.error.isEmpty(), qPrintable(pgIdxs.error));
        QCOMPARE(pgIdxs.nodes.first().comment, QStringLiteral("用户索引注释"));

        // Verify readCatalogObjectDetails queries comments for openGauss views and routines
        CatalogNode viewItem = ogViews.nodes.first();
        viewItem.database = QStringLiteral("biz_db");
        viewItem.schema = QStringLiteral("sales");
        try { (void)readCatalogObjectDetails(db, og, viewItem, cancellation()); } catch (const std::exception &) {}
        CatalogNode fnItem = ogFns.nodes.first();
        fnItem.database = QStringLiteral("biz_db");
        fnItem.schema = QStringLiteral("sales");
        try { (void)readCatalogObjectDetails(db, og, fnItem, cancellation()); } catch (const std::exception &) {}
        bool sawViewOwnerComment = false;
        bool sawFnOwnerComment = false;
        for (const auto &sql : db.seenSqls) {
            if (sql.contains(QStringLiteral("pg_get_userbyid(c.relowner)")))
                sawViewOwnerComment = true;
            if (sql.contains(QStringLiteral("pg_get_userbyid(p.proowner)")))
                sawFnOwnerComment = true;
        }
        QVERIFY(sawViewOwnerComment);
        QVERIFY(sawFnOwnerComment);
    }
};

QTEST_MAIN(JdbcUrlParserTest)
#include "jdbc_url_parser_test.moc"
