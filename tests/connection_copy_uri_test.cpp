// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "connection_copy_menu.hpp"
#include "quesail/connection_uri_format.hpp"
#include "quesail/node_actions.hpp"

#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QTest>

class ConnectionCopyUriTest final : public QObject {
    Q_OBJECT

private slots:
    void formatsCommonDatabaseUrlsAndJdbcUrls() {
        using namespace quesail;

        // MySQL with special characters in password
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MySQL;
            p.host = QStringLiteral("db.example.com");
            p.port = 3306;
            p.database = QStringLiteral("app_db");
            p.user = QStringLiteral("admin");
            p.password = QStringLiteral("p@ss:w/rd#1%");
            QCOMPARE(formatConnectionHostPort(p), QStringLiteral("db.example.com:3306"));
            QCOMPARE(formatConnectionUrl(p, false), QStringLiteral("mysql://admin@db.example.com:3306/app_db"));
            QCOMPARE(formatConnectionUrl(p, true), QStringLiteral("mysql://admin:p%40ss%3Aw%2Frd%231%25@db.example.com:3306/app_db"));
            QCOMPARE(formatConnectionJdbcUrl(p, false), QStringLiteral("jdbc:mysql://db.example.com:3306/app_db"));
            QCOMPARE(formatConnectionJdbcUrl(p, true),
                     QStringLiteral("jdbc:mysql://db.example.com:3306/app_db?user=admin&password=p%40ss%3Aw%2Frd%231%25"));
        }

        // MariaDB
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MariaDB;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 3307;
            p.database = QStringLiteral("maria");
            p.user = QStringLiteral("root");
            QCOMPARE(formatConnectionUrl(p, false), QStringLiteral("mariadb://root@127.0.0.1:3307/maria"));
            QCOMPARE(formatConnectionJdbcUrl(p, false), QStringLiteral("jdbc:mariadb://127.0.0.1:3307/maria"));
        }

        // PostgreSQL with IPv6 host
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            p.host = QStringLiteral("::1");
            p.port = 5432;
            p.database = QStringLiteral("postgres");
            p.user = QStringLiteral("pg");
            p.password = QStringLiteral("s3cr3t");
            QCOMPARE(formatConnectionHostPort(p), QStringLiteral("[::1]:5432"));
            QCOMPARE(formatConnectionUrl(p, false), QStringLiteral("postgresql://pg@[::1]:5432/postgres"));
            QCOMPARE(formatConnectionUrl(p, true), QStringLiteral("postgresql://pg:s3cr3t@[::1]:5432/postgres"));
            QCOMPARE(formatConnectionJdbcUrl(p, false), QStringLiteral("jdbc:postgresql://[::1]:5432/postgres"));
        }

        // Apache Doris
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Doris;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 9030;
            p.database = QStringLiteral("demo_doris");
            p.user = QStringLiteral("root");
            QCOMPARE(formatConnectionUrl(p, false), QStringLiteral("mysql://root@127.0.0.1:9030/demo_doris"));
            QCOMPARE(formatConnectionJdbcUrl(p, false), QStringLiteral("jdbc:mysql://127.0.0.1:9030/demo_doris"));
        }

        // Oracle
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Oracle;
            p.host = QStringLiteral("ora.local");
            p.port = 1521;
            p.database = QStringLiteral("ORCL");
            p.user = QStringLiteral("hr");
            p.password = QStringLiteral("pw");
            p.tls = false;
            QCOMPARE(formatConnectionUrl(p, false), QStringLiteral("oracle://hr@ora.local:1521/ORCL"));
            QVERIFY(formatConnectionJdbcUrl(p, false).startsWith(QStringLiteral("jdbc:oracle:thin:@(DESCRIPTION=")));
            QVERIFY(formatConnectionJdbcUrl(p, false).contains(QStringLiteral("(HOST=ora.local)(PORT=1521)")));
            QVERIFY(formatConnectionJdbcUrl(p, false).contains(QStringLiteral("(SERVICE_NAME=ORCL)")));
            QVERIFY(formatConnectionJdbcUrl(p, true).startsWith(QStringLiteral("jdbc:oracle:thin:hr/pw@(DESCRIPTION=")));
        }

        // SQL Server
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::SQLServer;
            p.host = QStringLiteral("mssql.local");
            p.port = 1433;
            p.database = QStringLiteral("sales");
            p.user = QStringLiteral("sa");
            p.password = QStringLiteral("Strong!1");
            QCOMPARE(formatConnectionUrl(p, false), QStringLiteral("sqlserver://sa@mssql.local:1433/sales"));
            QCOMPARE(formatConnectionJdbcUrl(p, false), QStringLiteral("jdbc:sqlserver://mssql.local:1433;databaseName=sales"));
            QCOMPARE(formatConnectionJdbcUrl(p, true),
                     QStringLiteral("jdbc:sqlserver://mssql.local:1433;databaseName=sales;user=sa;password=Strong!1"));
        }

        // Dameng, ClickHouse, Trino
        {
            ConnectionProfile dm;
            dm.driver = DatabaseKind::Dameng;
            dm.host = QStringLiteral("10.0.0.1");
            dm.port = 5236;
            dm.user = QStringLiteral("SYSDBA");
            QCOMPARE(formatConnectionJdbcUrl(dm, false), QStringLiteral("jdbc:dm://10.0.0.1:5236"));

            ConnectionProfile ch;
            ch.driver = DatabaseKind::ClickHouse;
            ch.host = QStringLiteral("ch.local");
            ch.port = 8123;
            ch.database = QStringLiteral("analytics");
            ch.tls = false;
            QCOMPARE(formatConnectionUrl(ch, false), QStringLiteral("clickhouse://ch.local:8123/analytics"));
            QCOMPARE(formatConnectionJdbcUrl(ch, false), QStringLiteral("jdbc:clickhouse://ch.local:8123/analytics"));

            ConnectionProfile trino;
            trino.driver = DatabaseKind::Trino;
            trino.host = QStringLiteral("trino.local");
            trino.port = 8080;
            trino.database = QStringLiteral("hive");
            QCOMPARE(formatConnectionJdbcUrl(trino, false), QStringLiteral("jdbc:trino://trino.local:8080/hive"));
        }

        // SQLite & DuckDB (file-only: no host:port)
        {
            ConnectionProfile sq;
            sq.driver = DatabaseKind::SQLite;
            sq.database = QStringLiteral("/tmp/test.db");
            QVERIFY(formatConnectionHostPort(sq).isEmpty());
            QCOMPARE(formatConnectionUrl(sq, false), QStringLiteral("sqlite:////tmp/test.db"));
            QCOMPARE(formatConnectionJdbcUrl(sq, false), QStringLiteral("jdbc:sqlite:/tmp/test.db"));

            ConnectionProfile duck;
            duck.driver = DatabaseKind::DuckDb;
            duck.database = QStringLiteral(":memory:");
            QVERIFY(formatConnectionHostPort(duck).isEmpty());
            QCOMPARE(formatConnectionUrl(duck, false), QStringLiteral("duckdb:///:memory:"));
            QCOMPARE(formatConnectionJdbcUrl(duck, false), QStringLiteral("jdbc:duckdb::memory:"));
        }

        // Redis, MongoDB, SSH (no JDBC)
        {
            ConnectionProfile redis;
            redis.driver = DatabaseKind::Redis;
            redis.host = QStringLiteral("127.0.0.1");
            redis.port = 6379;
            redis.database = QStringLiteral("2");
            redis.password = QStringLiteral("pass");
            redis.tls = false;
            QVERIFY(!connectionSupportsJdbcUrl(redis));
            QCOMPARE(formatConnectionUrl(redis, false), QStringLiteral("redis://127.0.0.1:6379/2"));
            QCOMPARE(formatConnectionUrl(redis, true), QStringLiteral("redis://:pass@127.0.0.1:6379/2"));

            ConnectionProfile mongo;
            mongo.driver = DatabaseKind::MongoDb;
            mongo.host = QStringLiteral("mongo.local");
            mongo.port = 27017;
            mongo.database = QStringLiteral("app");
            mongo.mongoAuthDatabase = QStringLiteral("admin");
            mongo.user = QStringLiteral("muser");
            QVERIFY(!connectionSupportsJdbcUrl(mongo));
            QCOMPARE(formatConnectionUrl(mongo, false),
                     QStringLiteral("mongodb://muser@mongo.local:27017/app?authSource=admin"));

            ConnectionProfile ssh;
            ssh.driver = DatabaseKind::Ssh;
            ssh.host = QStringLiteral("bastion.local");
            ssh.port = 22;
            ssh.user = QStringLiteral("ops");
            QVERIFY(!connectionSupportsJdbcUrl(ssh));
            QCOMPARE(formatConnectionUrl(ssh, false), QStringLiteral("ssh://ops@bastion.local:22"));
        }

        // Custom JDBC
        {
            ConnectionProfile custom;
            custom.driver = DatabaseKind::CustomJdbc;
            custom.host.clear();
            custom.jdbcConnectionUrl = QStringLiteral("jdbc:customdb://srv:7777/main");
            custom.user = QStringLiteral("u1");
            custom.password = QStringLiteral("p1");
            QCOMPARE(formatConnectionHostPort(custom), QStringLiteral("srv:7777"));
            QCOMPARE(formatConnectionJdbcUrl(custom, false), QStringLiteral("jdbc:customdb://srv:7777/main"));
            QCOMPARE(formatConnectionJdbcUrl(custom, true),
                     QStringLiteral("jdbc:customdb://srv:7777/main?user=u1&password=p1"));
        }
    }

    void formatsClusterMultiHostUrlsAndExtraOptions() {
        using namespace quesail;

        // OpenGauss cluster with explicit ports
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            p.host = QStringLiteral("127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434");
            p.port = 25432;
            p.database = QStringLiteral("opengauss");
            p.user = QStringLiteral("gaussdb");
            p.password = QStringLiteral("OpenGauss@2026");

            QCOMPARE(formatConnectionHostPort(p),
                     QStringLiteral("127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434"));
            QCOMPARE(formatConnectionUrl(p, false),
                     QStringLiteral("opengauss://gaussdb@127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434/opengauss"));
            QCOMPARE(formatConnectionJdbcUrl(p, false),
                     QStringLiteral("jdbc:opengauss://127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434/opengauss"));
            QCOMPARE(formatConnectionJdbcUrl(p, true),
                     QStringLiteral("jdbc:opengauss://127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434/opengauss?user=gaussdb&password=OpenGauss%402026"));

            p.advanced.extraOptions = QStringLiteral("targetServerType=master\nautoBalance=true");
            QCOMPARE(formatConnectionJdbcUrl(p, true),
                     QStringLiteral("jdbc:opengauss://127.0.0.1:25432,127.0.0.1:25433,127.0.0.1:25434/opengauss?targetServerType=master&autoBalance=true&user=gaussdb&password=OpenGauss%402026"));
        }

        // Mixed / portless cluster hosts
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            p.host = QStringLiteral("10.0.0.1, 10.0.0.2:25433");
            p.port = 25432;
            p.database = QStringLiteral("opengauss");
            QCOMPARE(formatConnectionJdbcUrl(p, false),
                     QStringLiteral("jdbc:opengauss://10.0.0.1:25432,10.0.0.2:25433/opengauss"));
        }

        // IPv6 cluster hosts
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            p.host = QStringLiteral("[::1]:25432, 2001:db8::2");
            p.port = 25432;
            p.database = QStringLiteral("opengauss");
            QCOMPARE(formatConnectionJdbcUrl(p, false),
                     QStringLiteral("jdbc:opengauss://[::1]:25432,[2001:db8::2]:25432/opengauss"));
        }

        // Single host:port without duplicating default port
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::OpenGauss;
            p.host = QStringLiteral("127.0.0.1:25432");
            p.port = 25432;
            p.database = QStringLiteral("opengauss");
            QCOMPARE(formatConnectionJdbcUrl(p, false),
                     QStringLiteral("jdbc:opengauss://127.0.0.1:25432/opengauss"));
        }
    }

    void connectionNodeActionsExposeCopyInfoOnConnectionsDatabasesAndSchemas() {
        using namespace quesail;
        QVERIFY(baseNodeActions(QStringLiteral("connection"), false, DatabaseKind::MySQL)
                    .contains(NodeAction::CopyConnectionInfo));
        QVERIFY(baseNodeActions(QStringLiteral("connection"), true, DatabaseKind::Redis)
                    .contains(NodeAction::CopyConnectionInfo));
        QVERIFY(baseNodeActions(QStringLiteral("connection"), false, DatabaseKind::Ssh)
                    .contains(NodeAction::CopyConnectionInfo));
        QVERIFY(baseNodeActions(QStringLiteral("connection"), false, DatabaseKind::AmazonS3)
                    .contains(NodeAction::CopyConnectionInfo));

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("shop");
        const auto dbActions = nodeActions(dbNode, true, DatabaseKind::MySQL);
        QVERIFY(dbActions.contains(NodeAction::CopyConnectionInfo));
        QCOMPARE(dbActions.indexOf(NodeAction::CopyConnectionInfo),
                 dbActions.indexOf(NodeAction::CopyName) + 1);

        CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.database = QStringLiteral("analytics");
        schemaNode.schema = QStringLiteral("sales");
        const auto schemaActions = nodeActions(schemaNode, true, DatabaseKind::PostgreSQL);
        QVERIFY(schemaActions.contains(NodeAction::CopyConnectionInfo));
        QCOMPARE(schemaActions.indexOf(NodeAction::CopyConnectionInfo),
                 schemaActions.indexOf(NodeAction::CopyName) + 1);

        CatalogNode redisDbNode;
        redisDbNode.kind = QStringLiteral("redisDatabase");
        redisDbNode.name = QStringLiteral("db3");
        QVERIFY(nodeActions(redisDbNode, true, DatabaseKind::Redis).contains(NodeAction::CopyConnectionInfo));

        CatalogNode tableNode;
        tableNode.kind = QStringLiteral("table");
        QVERIFY(!nodeActions(tableNode, true, DatabaseKind::MySQL).contains(NodeAction::CopyConnectionInfo));
        CatalogNode viewNode;
        viewNode.kind = QStringLiteral("view");
        QVERIFY(!nodeActions(viewNode, true, DatabaseKind::PostgreSQL).contains(NodeAction::CopyConnectionInfo));
        CatalogNode colNode;
        colNode.kind = QStringLiteral("column");
        QVERIFY(!nodeActions(colNode, true, DatabaseKind::MySQL).contains(NodeAction::CopyConnectionInfo));
    }

    void formatsDatabaseAndSchemaScopedUrls() {
        using namespace quesail;

        // MySQL database node overrides default database
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MySQL;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 3306;
            p.database = QStringLiteral("default_db");
            p.user = QStringLiteral("root");
            CatalogNode node;
            node.kind = QStringLiteral("database");
            node.database = QStringLiteral("aaa");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionUrl(p, false, scope), QStringLiteral("mysql://root@127.0.0.1:3306/aaa"));
            QCOMPARE(formatConnectionJdbcUrl(p, false, scope), QStringLiteral("jdbc:mysql://127.0.0.1:3306/aaa"));
        }

        // PostgreSQL schema node appends currentSchema
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 5432;
            p.database = QStringLiteral("postgres");
            p.user = QStringLiteral("pg");
            p.password = QStringLiteral("pw");
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.database = QStringLiteral("app");
            node.schema = QStringLiteral("billing");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionUrl(p, false, scope),
                     QStringLiteral("postgresql://pg@127.0.0.1:5432/app?currentSchema=billing"));
            QCOMPARE(formatConnectionJdbcUrl(p, true, scope),
                     QStringLiteral("jdbc:postgresql://127.0.0.1:5432/app?currentSchema=billing&user=pg&password=pw"));
        }

        // Dameng schema node
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Dameng;
            p.host = QStringLiteral("10.0.0.2");
            p.port = 5236;
            p.user = QStringLiteral("SYSDBA");
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.schema = QStringLiteral("testaaa");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionUrl(p, false, scope), QStringLiteral("dm://SYSDBA@10.0.0.2:5236/testaaa"));
            QCOMPARE(formatConnectionJdbcUrl(p, false, scope), QStringLiteral("jdbc:dm://10.0.0.2:5236?schema=testaaa"));
        }

        // Trino catalog + schema
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Trino;
            p.host = QStringLiteral("trino.local");
            p.port = 8080;
            p.user = QStringLiteral("bi");
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.database = QStringLiteral("hive");
            node.schema = QStringLiteral("sales");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionUrl(p, false, scope), QStringLiteral("trino://bi@trino.local:8080/hive/sales"));
            QCOMPARE(formatConnectionJdbcUrl(p, false, scope), QStringLiteral("jdbc:trino://trino.local:8080/hive/sales"));
        }

        // Snowflake database + schema
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Snowflake;
            p.host = QStringLiteral("acct.snowflakecomputing.com");
            p.port = 443;
            p.user = QStringLiteral("u");
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.database = QStringLiteral("DW");
            node.schema = QStringLiteral("PUBLIC");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionUrl(p, false, scope),
                     QStringLiteral("snowflake://u@acct.snowflakecomputing.com:443/DW?schema=PUBLIC"));
            QCOMPARE(formatConnectionJdbcUrl(p, false, scope),
                     QStringLiteral("jdbc:snowflake://acct.snowflakecomputing.com:443/?db=DW&schema=PUBLIC"));
        }

        // Db2 database + schema
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Db2;
            p.host = QStringLiteral("db2.local");
            p.port = 50000;
            p.user = QStringLiteral("db2inst1");
            p.password = QStringLiteral("secret");
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.database = QStringLiteral("SAMPLE");
            node.schema = QStringLiteral("APP");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionJdbcUrl(p, true, scope),
                     QStringLiteral("jdbc:db2://db2.local:50000/SAMPLE:currentSchema=APP;user=db2inst1;password=secret;"));
        }

        // Redis db3 strips "db" prefix
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::Redis;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 6379;
            p.tls = false;
            CatalogNode node;
            node.kind = QStringLiteral("redisDatabase");
            node.name = QStringLiteral("db3");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(scope.database, QStringLiteral("3"));
            QCOMPARE(formatConnectionUrl(p, false, scope), QStringLiteral("redis://127.0.0.1:6379/3"));
        }

        // DuckDB schema preserves local file path
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::DuckDb;
            p.database = QStringLiteral("/tmp/local.duckdb");
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.database = QStringLiteral("local");
            node.schema = QStringLiteral("main");
            const auto scope = connectionCopyScopeForNode(p, node);
            QCOMPARE(formatConnectionUrl(p, false, scope), QStringLiteral("duckdb:////tmp/local.duckdb"));
            QCOMPARE(formatConnectionJdbcUrl(p, false, scope), QStringLiteral("jdbc:duckdb:/tmp/local.duckdb"));
        }
    }

    void submenuMatchesExpectedItemsIconsAndClipboardBehavior() {
        using namespace quesail;
        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.host = QStringLiteral("127.0.0.1");
        mysql.port = 3306;
        mysql.database = QStringLiteral("shop");
        mysql.user = QStringLiteral("root");
        mysql.password = QStringLiteral("secret");
        mysql.secretsLoaded = true;

        QMenu root;
        QString lastStatus;
        auto *sub = quesail::ui::appendConnectionCopyMenu(
            root, mysql, {}, &root, [&](const QString &msg) { lastStatus = msg; },
            {}, [] { return true; });
        QVERIFY(sub != nullptr);
        QCOMPARE(sub->objectName(), QStringLiteral("contextCopyConnectionInfo"));
        QCOMPARE(sub->title(), QStringLiteral("复制连接信息"));
        QVERIFY(!sub->icon().isNull());

        const auto actions = sub->actions();
        QCOMPARE(actions.size(), 6);
        const QStringList expectedLabels{
            QStringLiteral("连接 URL"),
            QStringLiteral("连接 URL（含密码）"),
            QStringLiteral("JDBC URL"),
            QStringLiteral("JDBC URL（含账号密码）"),
            QStringLiteral("主机:端口"),
            QStringLiteral("密码（原文）"),
        };
        for (int i = 0; i < actions.size(); ++i) {
            QCOMPARE(actions.at(i)->text(), expectedLabels.at(i));
            QVERIFY(!actions.at(i)->icon().isNull());
            QVERIFY(actions.at(i)->isEnabled());
        }

        actions.at(0)->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("mysql://root@127.0.0.1:3306/shop"));
        QCOMPARE(lastStatus, QStringLiteral("已复制连接 URL"));

        actions.at(3)->trigger();
        QCOMPARE(QApplication::clipboard()->text(),
                 QStringLiteral("jdbc:mysql://127.0.0.1:3306/shop?user=root&password=secret"));

        actions.at(4)->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("127.0.0.1:3306"));

        actions.at(5)->trigger();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("secret"));

        // Non-JDBC profile disables JDBC entries; file-only profile disables Host:Port.
        ConnectionProfile redis;
        redis.driver = DatabaseKind::Redis;
        redis.host = QStringLiteral("127.0.0.1");
        redis.port = 6379;
        redis.credentialSource = CredentialSource::Passwordless;
        QMenu redisRoot;
        auto *redisSub = quesail::ui::appendConnectionCopyMenu(redisRoot, redis, {}, &redisRoot, {});
        QVERIFY(!redisSub->actions().at(2)->isEnabled());
        QVERIFY(!redisSub->actions().at(3)->isEnabled());
        QVERIFY(redisSub->actions().at(4)->isEnabled());
        QVERIFY(!redisSub->actions().at(5)->isEnabled());

        ConnectionProfile sqlite;
        sqlite.driver = DatabaseKind::SQLite;
        sqlite.database = QStringLiteral("/tmp/demo.sqlite");
        QMenu sqliteRoot;
        auto *sqliteSub = quesail::ui::appendConnectionCopyMenu(sqliteRoot, sqlite, {}, &sqliteRoot, {});
        QVERIFY(sqliteSub->actions().at(0)->isEnabled());
        QVERIFY(sqliteSub->actions().at(2)->isEnabled());
        QVERIFY(!sqliteSub->actions().at(4)->isEnabled());
    }

    void passwordCopyRequiresConfirmationBeforeClipboardWrite() {
        using namespace quesail;
        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.host = QStringLiteral("127.0.0.1");
        mysql.port = 3306;
        mysql.database = QStringLiteral("shop");
        mysql.user = QStringLiteral("root");
        mysql.password = QStringLiteral("topsecret");
        mysql.secretsLoaded = true;

        int promptCount = 0;
        bool allow = false;
        QMenu root;
        auto *sub = quesail::ui::appendConnectionCopyMenu(
            root, mysql, {}, &root, {}, {},
            [&] { ++promptCount; return allow; });
        const auto actions = sub->actions();

        QApplication::clipboard()->setText(QStringLiteral("sentinel"));
        // Non-password items must copy without prompting.
        actions.at(0)->trigger();
        QCOMPARE(promptCount, 0);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("mysql://root@127.0.0.1:3306/shop"));
        actions.at(2)->trigger();
        QCOMPARE(promptCount, 0);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("jdbc:mysql://127.0.0.1:3306/shop"));
        actions.at(4)->trigger();
        QCOMPARE(promptCount, 0);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("127.0.0.1:3306"));

        // Password items cancelled must NOT overwrite clipboard.
        QApplication::clipboard()->setText(QStringLiteral("sentinel"));
        actions.at(1)->trigger();
        QCOMPARE(promptCount, 1);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("sentinel"));
        actions.at(3)->trigger();
        QCOMPARE(promptCount, 2);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("sentinel"));
        actions.at(5)->trigger();
        QCOMPARE(promptCount, 3);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("sentinel"));

        // Password items confirmed copy credentials.
        allow = true;
        actions.at(1)->trigger();
        QCOMPARE(promptCount, 4);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("mysql://root:topsecret@127.0.0.1:3306/shop"));
        actions.at(3)->trigger();
        QCOMPARE(promptCount, 5);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("jdbc:mysql://127.0.0.1:3306/shop?user=root&password=topsecret"));
        actions.at(5)->trigger();
        QCOMPARE(promptCount, 6);
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("topsecret"));
    }
};

QTEST_MAIN(ConnectionCopyUriTest)
#include "connection_copy_uri_test.moc"
