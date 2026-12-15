#include "workbench_regression_test.hpp"

void WorkbenchRegressionTest::testSprintACFeatures() {
    // AC1 (primary-mirror#16484): Spreadsheet formula injection protection in CSV export
    {
        QCOMPARE(quesail::escapeSpreadsheetFormulaCell(QStringLiteral("=SUM(A1:A2)")), QStringLiteral("'=SUM(A1:A2)"));
        QCOMPARE(quesail::escapeSpreadsheetFormulaCell(QStringLiteral("+cmd|' /C calc'!A0")), QStringLiteral("'+cmd|' /C calc'!A0"));
        QCOMPARE(quesail::escapeSpreadsheetFormulaCell(QStringLiteral("-42.5")), QStringLiteral("-42.5"));

        quesail::QueryResult res;
        res.columns = {QStringLiteral("formula"), QStringLiteral("balance")};
        res.rows = {{QStringLiteral("=HYPERLINK(\"http://evil\")"), QStringLiteral("-123.45")}};
        quesail::ExportOptions opts;
        opts.escapeSpreadsheetFormulas = true;
        const QString csv = QString::fromUtf8(quesail::exportResult(
            res, quesail::ResultExportFormat::Csv, quesail::DatabaseKind::MySQL, {}, opts));
        QVERIFY(csv.contains(QStringLiteral("'=HYPERLINK")));
        QVERIFY(csv.contains(QStringLiteral("-123.45")));
    }

    // AC2 (primary-mirror#16482): Relax NOT NULL on text columns when migrating SQL Server/MySQL to Oracle
    {
        quesail::TableDefinition tbl;
        quesail::TableColumn pkCol, strCol, numCol;
        pkCol.name = QStringLiteral("id"); pkCol.type = QStringLiteral("VARCHAR(32)"); pkCol.nullable = false; pkCol.primaryKey = 1;
        strCol.name = QStringLiteral("remark"); strCol.type = QStringLiteral("NVARCHAR(200)"); strCol.nullable = false;
        numCol.name = QStringLiteral("amount"); numCol.type = QStringLiteral("DECIMAL(10,2)"); numCol.nullable = false;
        tbl.columns << pkCol << strCol << numCol;

        QStringList relaxed;
        const quesail::TableDefinition oraTbl = quesail::relaxTextNotNullForOracle(tbl, &relaxed);
        QVERIFY(!oraTbl.columns.at(0).nullable); // PK stays NOT NULL
        QVERIFY(oraTbl.columns.at(1).nullable);  // text relaxed
        QVERIFY(!oraTbl.columns.at(2).nullable); // numeric stays NOT NULL
        QCOMPARE(relaxed, (QStringList{QStringLiteral("remark")}));
    }

    // AC3 (primary-mirror#16456): obclient CLI command parser
    {
        QString err;
        const auto parsed = quesail::parseObClientCommand(
            QStringLiteral("obclient -h10.0.0.5 -P2883 -uroot@tenant1#obcluster -pMySecret -Dshop_db --ssl-mode=REQUIRED"),
            &err);
        QVERIFY2(parsed.has_value(), qPrintable(err));
        QCOMPARE(parsed->driver, quesail::DatabaseKind::OceanBase);
        QCOMPARE(parsed->host, QStringLiteral("10.0.0.5"));
        QCOMPARE(parsed->port, 2883);
        QCOMPARE(parsed->user, QStringLiteral("root@tenant1#obcluster"));
        QCOMPARE(parsed->database, QStringLiteral("shop_db"));
        QVERIFY(parsed->tls);
        QVERIFY(parsed->password.isEmpty());
    }

    // AC4 (primary-mirror#16442): Inline pasted SSH private key validator & normalizer
    {
        QString norm;
        const QString rawKey = QStringLiteral(
            "\r\n-----BEGIN OPENSSH PRIVATE KEY-----\r\n"
            "b3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQ==\r\n"
            "-----END OPENSSH PRIVATE KEY-----\r\n\r\n");
        const auto diag = quesail::validateInlineSshPrivateKeyText(rawKey, false, &norm);
        QCOMPARE(diag.code, quesail::SshKeyDiagnosticCode::Ok);
        QVERIFY(diag.usable);
        QVERIFY(!norm.contains(QLatin1Char('\r')));
        QVERIFY(norm.endsWith(QLatin1Char('\n')));
    }

    // AC5 (primary-mirror#16431): Kafka topic config parser & validator
    {
        QString err;
        const auto cfgs = quesail::parseAndValidateKafkaTopicConfigs(
            QStringLiteral("# comment\nretention.ms=604800000\ncleanup.policy=compact\ncompression.type=zstd\n"), &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(cfgs.value(QStringLiteral("retention.ms")), QStringLiteral("604800000"));
        QCOMPARE(cfgs.value(QStringLiteral("cleanup.policy")), QStringLiteral("compact"));
    }

    // AC6 (primary-mirror#16532 + #16569): MongoDB URI parser & Navicat 17 .ncx MongoDB import
    {
        const auto cfg = quesail::parseMongoConnectionUri(
            QStringLiteral("mongodb+srv://alice:Secret123@n1.example.net,n2.example.net/orders?replicaSet=rs0&authSource=admin"));
        QVERIFY2(cfg.error.isEmpty(), qPrintable(cfg.error));
        QVERIFY(cfg.srv);
        QVERIFY(cfg.tls);
        QVERIFY(cfg.hadEmbeddedPassword);
        QCOMPARE(cfg.username, QStringLiteral("alice"));
        QCOMPARE(cfg.database, QStringLiteral("orders"));
        QCOMPARE(cfg.replicaSet, QStringLiteral("rs0"));
        QCOMPARE(cfg.authSource, QStringLiteral("admin"));
        QCOMPARE(cfg.hosts.size(), 2);

        const QByteArray ncx =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<Connections>\n"
            "  <Connection ConnType=\"MongoDB\" ConnectionName=\"ProdMongo\" "
            "Uri=\"mongodb://dev:pw@mongo1.internal:27018,mongo2.internal:27018/app?replicaSet=rsMain&amp;authSource=admin\" />\n"
            "</Connections>\n";
        quesail::WorkspaceProfiles existing;
        const auto plan = quesail::parseThirdPartyConnections(ncx, QStringLiteral("navicat.ncx"), existing, quesail::ThirdPartyClientKind::Navicat);
        QCOMPARE(plan.items.size(), 1);
        const auto &prof = plan.items.first().profile;
        QCOMPARE(prof.driver, quesail::DatabaseKind::MongoDb);
        QCOMPARE(prof.host, QStringLiteral("mongo1.internal"));
        QCOMPARE(prof.port, 27018);
        QCOMPARE(prof.database, QStringLiteral("app"));
        QVERIFY(prof.advanced.extraOptions.contains(QStringLiteral("replicaSet=rsMain")));
        QVERIFY(prof.advanced.extraOptions.contains(QStringLiteral("authSource=admin")));
        QVERIFY(prof.password.isEmpty());
    }

    // AC7 (primary-mirror#16598): Redis Cluster multi-node aggregate SCAN cursor tracker
    {
        quesail::RedisClusterScanCursor cur = quesail::decodeRedisClusterScanCursor(QStringLiteral("0"));
        cur = quesail::advanceRedisClusterScanCursor(cur, QByteArrayLiteral("42"), 3);
        QCOMPARE(cur.nodeIndex, 0);
        QCOMPARE(cur.nodeCursor, QByteArrayLiteral("42"));
        QVERIFY(!cur.completed);
        QCOMPARE(quesail::encodeRedisClusterScanCursor(cur), QStringLiteral("0:42"));

        cur = quesail::advanceRedisClusterScanCursor(cur, QByteArrayLiteral("0"), 3);
        QCOMPARE(cur.nodeIndex, 1);
        QCOMPARE(cur.nodeCursor, QByteArrayLiteral("0"));
        QVERIFY(!cur.completed);

        cur = quesail::advanceRedisClusterScanCursor({2, QByteArrayLiteral("99"), false}, QByteArrayLiteral("0"), 3);
        QVERIFY(cur.completed);
        QCOMPARE(quesail::encodeRedisClusterScanCursor(cur), QStringLiteral("0"));
    }

    // AC8 (primary-mirror#16601): Db2 LUW user functions catalog SQL
    {
        const QString sql = quesail::db2UserFunctionsCatalogSql(QStringLiteral("APP_SCHEMA"));
        QVERIFY(sql.contains(QStringLiteral("SYSCAT.ROUTINES")));
        QVERIFY(sql.contains(QStringLiteral("ROUTINETYPE = 'F'")));
        QVERIFY(sql.contains(QStringLiteral("ROUTINESCHEMA = 'APP_SCHEMA'")));
    }

    // AC9 (primary-mirror#16421): Neo4j relationship preview Cypher helper
    {
        QVERIFY(quesail::cypherReturnsOnlyNodesHint(QStringLiteral("MATCH (n:User) RETURN n LIMIT 25")));
        QVERIFY(!quesail::cypherReturnsOnlyNodesHint(QStringLiteral("MATCH (n)-[r]->(m) RETURN n, r, m")));
        const QString graphCypher = quesail::buildNeo4jGraphPreviewCypher(QStringLiteral("Person"), 50);
        QVERIFY(graphCypher.contains(QStringLiteral("OPTIONAL MATCH (n)-[r]-(m) RETURN n, r, m LIMIT 50")));
    }

    // AC10 (primary-mirror#16602): Unknown database recovery error matcher
    {
        QString dbName;
        QVERIFY(quesail::isUnknownDatabaseError(QStringLiteral("ERROR 1049 (42000): Unknown database 'legacy_db'"), &dbName));
        QCOMPARE(dbName, QStringLiteral("legacy_db"));
        QVERIFY(quesail::isUnknownDatabaseError(QStringLiteral("FATAL: database \"shop_v2\" does not exist"), &dbName));
        QCOMPARE(dbName, QStringLiteral("shop_v2"));
    }
}

void WorkbenchRegressionTest::testSprintACBugFixesAndRegressions() {
    // AC3 & AC4 & AC5 regressions: invalid CLI/keys/Kafka config rejected cleanly
    {
        QString err;
        QVERIFY(!quesail::parseObClientCommand(QStringLiteral("obclient -P2881 -uroot"), &err).has_value());
        QVERIFY(!err.isEmpty());

        const auto obOra = quesail::parseObClientCommand(QStringLiteral("obclient -h127.0.0.1 -uUSER@oracle"), &err);
        QVERIFY(obOra.has_value());
        QCOMPARE(obOra->driver, quesail::DatabaseKind::OceanBaseOracle);

        QCOMPARE(quesail::validateInlineSshPrivateKeyText(QStringLiteral("PuTTY-User-Key-File-2: ssh-rsa")).code,
                 quesail::SshKeyDiagnosticCode::PuttyPpkUnsupported);
        QCOMPARE(quesail::validateInlineSshPrivateKeyText(
                     QStringLiteral("-----BEGIN ENCRYPTED PRIVATE KEY-----\nABC\n-----END ENCRYPTED PRIVATE KEY-----"), false).code,
                 quesail::SshKeyDiagnosticCode::PassphraseRequired);

        QString kErr;
        QVERIFY(quesail::parseAndValidateKafkaTopicConfigs(QStringLiteral("segment.bytes=128"), &kErr).isEmpty());
        QVERIFY(!kErr.isEmpty());
        QVERIFY(quesail::parseAndValidateKafkaTopicConfigs(QStringLiteral("compression.type=brotli"), &kErr).isEmpty());
        QVERIFY(!kErr.isEmpty());
    }

    // AC7 & AC10 regressions
    {
        QVERIFY(quesail::advanceRedisClusterScanCursor({0, QByteArrayLiteral("0"), false}, QByteArrayLiteral("0"), 0).completed);
        QString missing;
        QVERIFY(!quesail::isUnknownDatabaseError(QStringLiteral("Access denied for user 'root'"), &missing));
        QVERIFY(missing.isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintADFeatures() {
    // AD1 (primary-mirror#16539): Oracle DBMS_OUTPUT enable & fetch PL/SQL builders
    {
        QCOMPARE(quesail::oracleDbmsOutputEnableSql(500000),
                 QStringLiteral("BEGIN DBMS_OUTPUT.ENABLE(500000); END;"));
        const QString fetchSql = quesail::oracleDbmsOutputFetchSql(100);
        QVERIFY(fetchSql.contains(QStringLiteral("DBMS_OUTPUT.GET_LINE")));
        QVERIFY(fetchSql.contains(QStringLiteral("WHILE l_count < 100 LOOP")));
    }

    // AD2 (primary-mirror#16499): Password expiry detection & redacted change password SQL preview
    {
        QVERIFY(quesail::isAccountPasswordExpiredError(quesail::DatabaseKind::Oracle,
                                                       QStringLiteral("ORA-28001: the password has expired")));
        QVERIFY(quesail::isAccountPasswordExpiredError(quesail::DatabaseKind::MySQL,
                                                       QStringLiteral("ERROR 1820 (HY000): You must reset your password")));
        QCOMPARE(quesail::buildPasswordChangePreviewSql(quesail::DatabaseKind::MySQL, QStringLiteral("alice"), QStringLiteral("localhost")),
                 QStringLiteral("ALTER USER 'alice'@'localhost' IDENTIFIED BY '<new_password>';"));
        QCOMPARE(quesail::buildPasswordChangePreviewSql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("alice")),
                 QStringLiteral("ALTER USER \"alice\" WITH PASSWORD '<new_password>';"));
        QCOMPARE(quesail::buildPasswordChangePreviewSql(quesail::DatabaseKind::SQLServer, QStringLiteral("alice")),
                 QStringLiteral("ALTER LOGIN [alice] WITH PASSWORD = N'<new_password>';"));
    }

    // AD3 (primary-mirror#15894 + #16428): MongoDB form auth query builder
    {
        quesail::MongoFormAuthOptions opts;
        opts.authSource = QStringLiteral("app_auth");
        opts.authMechanism = QStringLiteral("scram-sha-256");
        opts.replicaSet = QStringLiteral("rs0");
        opts.tls = true;
        const QString qs = quesail::buildMongoAuthQueryString(opts);
        QVERIFY(qs.contains(QStringLiteral("authSource=app_auth")));
        QVERIFY(qs.contains(QStringLiteral("authMechanism=SCRAM-SHA-256")));
        QVERIFY(qs.contains(QStringLiteral("replicaSet=rs0")));
        QVERIFY(qs.contains(QStringLiteral("tls=true")));
    }

    // AD4 (primary-mirror#16084): Kafka message preview time-range filter
    {
        quesail::KafkaTimeWindow win{1000LL, 5000LL};
        QString err;
        QVERIFY(quesail::validateKafkaTimeWindow(win, &err));
        QVERIFY(quesail::kafkaTimestampInWindow(1000LL, win));
        QVERIFY(quesail::kafkaTimestampInWindow(3500LL, win));
        QVERIFY(!quesail::kafkaTimestampInWindow(999LL, win));
        QVERIFY(!quesail::kafkaTimestampInWindow(5001LL, win));
    }

    // AD5 (primary-mirror#16289): Computed / generated column DDL clauses
    {
        QCOMPARE(quesail::formatGeneratedColumnClause(quesail::DatabaseKind::MySQL, QStringLiteral("price * qty"),
                                                      quesail::GeneratedColumnStorage::Virtual),
                 QStringLiteral("GENERATED ALWAYS AS (price * qty) VIRTUAL"));
        QCOMPARE(quesail::formatGeneratedColumnClause(quesail::DatabaseKind::PostgreSQL, QStringLiteral("price * qty"),
                                                      quesail::GeneratedColumnStorage::Virtual),
                 QStringLiteral("GENERATED ALWAYS AS (price * qty) STORED"));
        QCOMPARE(quesail::formatGeneratedColumnClause(quesail::DatabaseKind::SQLServer, QStringLiteral("price * qty"),
                                                      quesail::GeneratedColumnStorage::Stored),
                 QStringLiteral("AS (price * qty) PERSISTED"));
    }

    // AD6 (primary-mirror#16277): LocalStore integrity quick check & corrupt-DB quarantine recovery
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString validDb = dir.filePath(QStringLiteral("valid.sqlite"));
        {
            quesail::LocalStore store(validDb);
            store.putDocument(QStringLiteral("cfg"), QByteArrayLiteral("{\"v\":1}"));
        }
        const auto okReport = quesail::checkLocalStoreIntegrity(validDb);
        QVERIFY(okReport.exists);
        QVERIFY(okReport.healthy);

        const QString badDb = dir.filePath(QStringLiteral("broken.sqlite"));
        {
            QFile f(badDb);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("not a valid sqlite database image at all");
            QFile wal(badDb + QStringLiteral("-wal"));
            QVERIFY(wal.open(QIODevice::WriteOnly));
            wal.write("orphan wal");
        }
        const QString moved = quesail::quarantineCorruptLocalStore(badDb, QStringLiteral("teststamp"));
        QVERIFY(!moved.isEmpty());
        QVERIFY(!QFileInfo::exists(badDb));
        QVERIFY(QFileInfo::exists(moved));
        QVERIFY(QFileInfo::exists(badDb + QStringLiteral("-wal.corrupt.teststamp")));
    }

    // AD7 (primary-mirror#16160): Informix / GBase 8s 3-part db:owner.table parser & formatter
    {
        const auto ref = quesail::parseInformixQualifiedRef(QStringLiteral("sales_db:informix.orders"));
        QCOMPARE(ref.database, QStringLiteral("sales_db"));
        QCOMPARE(ref.owner, QStringLiteral("informix"));
        QCOMPARE(ref.object, QStringLiteral("orders"));
        QCOMPARE(quesail::formatInformixQualifiedRef(ref), QStringLiteral("sales_db:informix.orders"));
    }

    // AD8 (primary-mirror#16152): MySQL low-MDL batched columns introspection queries
    {
        const QStringList tables{QStringLiteral("t1"), QStringLiteral("t2"), QStringLiteral("t3"),
                                 QStringLiteral("t4"), QStringLiteral("t5"), QStringLiteral("t2")};
        const QStringList batches = quesail::buildMySqlBatchedColumnsIntrospectionSql(
            QStringLiteral("shop"), tables, 2);
        QCOMPARE(batches.size(), 3);
        QVERIFY(batches.first().contains(QStringLiteral("TABLE_NAME IN ('t1', 't2')")));
        QVERIFY(batches.last().contains(QStringLiteral("TABLE_NAME IN ('t5')")));
    }

    // AD9 (primary-mirror#15818): Revert saved row UPDATE SQL generator
    {
        quesail::TableDefinition schema;
        schema.node.schema = QStringLiteral("public");
        schema.node.object = QStringLiteral("accounts");
        quesail::TableColumn pkCol, balCol, noteCol;
        pkCol.name = QStringLiteral("id"); pkCol.type = QStringLiteral("bigint"); pkCol.primaryKey = 1;
        balCol.name = QStringLiteral("balance"); balCol.type = QStringLiteral("integer");
        noteCol.name = QStringLiteral("note"); noteCol.type = QStringLiteral("text");
        schema.columns << pkCol << balCol << noteCol;

        quesail::DataRowChange saved;
        saved.state = quesail::DataRowState::Modified;
        saved.original = {QVariant(10), QVariant(500), QVariant(QStringLiteral("init"))};
        saved.values = {QVariant(10), QVariant(999), QVariant(QStringLiteral("edited"))};
        saved.touched = {1, 2};

        const QString revertSql = quesail::buildRevertRowUpdateSql(quesail::DatabaseKind::PostgreSQL, schema, saved);
        QCOMPARE(revertSql, QStringLiteral("UPDATE \"public\".\"accounts\" SET \"balance\" = 500, \"note\" = 'init' WHERE \"id\" = 10"));
    }

    // AD10 (primary-mirror#16138): Default charset & collation resolver by engine version
    {
        const auto m8 = quesail::defaultCharsetAndCollationForVersion(
            quesail::DatabaseKind::MySQL, quesail::DatabaseVersion::MySQL8_0);
        QCOMPARE(m8.charset, QStringLiteral("utf8mb4"));
        QCOMPARE(m8.collation, QStringLiteral("utf8mb4_0900_ai_ci"));

        const auto m57 = quesail::defaultCharsetAndCollationForVersion(
            quesail::DatabaseKind::MySQL, quesail::DatabaseVersion::MySQL5_7);
        QCOMPARE(m57.collation, QStringLiteral("utf8mb4_general_ci"));

        const auto pg = quesail::defaultCharsetAndCollationForVersion(quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(pg.charset, QStringLiteral("UTF8"));
    }
}

void WorkbenchRegressionTest::testSprintADBugFixesAndRegressions() {
    // AD4 & AD6 & AD9 regressions
    {
        QString err;
        QVERIFY(!quesail::validateKafkaTimeWindow({5000LL, 1000LL}, &err));
        QVERIFY(!err.isEmpty());
        QVERIFY(!quesail::validateKafkaTimeWindow({-5LL, 100LL}, &err));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString corruptPath = dir.filePath(QStringLiteral("corrupt.sqlite"));
        {
            QFile f(corruptPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("garbage bytes not sqlite");
        }
        const auto badReport = quesail::checkLocalStoreIntegrity(corruptPath);
        QVERIFY(badReport.exists);
        QVERIFY(!badReport.healthy);

        quesail::TableDefinition noPkSchema;
        noPkSchema.node.object = QStringLiteral("logs");
        quesail::TableColumn c1;
        c1.name = QStringLiteral("msg"); c1.type = QStringLiteral("text");
        noPkSchema.columns << c1;
        quesail::DataRowChange chg;
        chg.state = quesail::DataRowState::Modified;
        chg.original = {QStringLiteral("old")};
        chg.values = {QStringLiteral("new")};
        chg.touched = {0};
        QVERIFY(quesail::buildRevertRowUpdateSql(quesail::DatabaseKind::MySQL, noPkSchema, chg).isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintAEFeatures() {
    // AE1: Select latest ReleaseManifest per UpdateChannel
    {
        quesail::ReleaseManifest m1;
        m1.version = QStringLiteral("0.58.9");
        m1.channel = quesail::UpdateChannel::Stable;
        quesail::ReleaseManifest m2;
        m2.version = QStringLiteral("0.59.10");
        m2.channel = quesail::UpdateChannel::Stable;
        quesail::ReleaseManifest m3;
        m3.version = QStringLiteral("0.60.0-beta.1");
        m3.channel = quesail::UpdateChannel::Beta;
        const auto latestStable = quesail::selectLatestReleaseManifest({m1, m2, m3}, quesail::UpdateChannel::Stable);
        QVERIFY(latestStable.has_value());
        QCOMPARE(latestStable->version, QStringLiteral("0.59.10"));
        const auto latestBeta = quesail::selectLatestReleaseManifest({m1, m2, m3}, quesail::UpdateChannel::Beta);
        QVERIFY(latestBeta.has_value());
        QCOMPARE(latestBeta->version, QStringLiteral("0.60.0-beta.1"));
    }

    // AE2: Auto-increment / sequence current value query SQL across dialects
    {
        quesail::CatalogNode mysqlNode;
        mysqlNode.database = QStringLiteral("app_db");
        mysqlNode.object = QStringLiteral("orders");
        const QString mySql = quesail::autoIncrementValueQuerySql(quesail::DatabaseKind::MySQL, mysqlNode);
        QVERIFY(mySql.contains(QStringLiteral("information_schema.TABLES")));
        QVERIFY(mySql.contains(QStringLiteral("'app_db'")));
        QVERIFY(mySql.contains(QStringLiteral("'orders'")));

        quesail::CatalogNode pgNode;
        pgNode.schema = QStringLiteral("billing");
        pgNode.object = QStringLiteral("invoices");
        const QString pgSql = quesail::autoIncrementValueQuerySql(quesail::DatabaseKind::PostgreSQL, pgNode);
        QVERIFY(pgSql.contains(QStringLiteral("pg_get_serial_sequence('billing.invoices'")));

        QCOMPARE(quesail::autoIncrementValueQuerySql(quesail::DatabaseKind::SQLite, mysqlNode),
                 QStringLiteral("SELECT seq FROM sqlite_sequence WHERE name = 'orders'"));
    }

    // AE3: Filtered table export subset including FK parents/children in safe topological order
    {
        quesail::TableDefinition users;
        users.node.object = QStringLiteral("users");
        quesail::TableDefinition orders;
        orders.node.object = QStringLiteral("orders");
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.referenceTable = QStringLiteral("users");
        orders.objects << fk;
        quesail::TableDefinition unrelated;
        unrelated.node.object = QStringLiteral("audit_log");

        const QVector<quesail::TableDefinition> all{orders, unrelated, users};
        const auto subset = quesail::selectTablesForExport(all, {QStringLiteral("orders")}, true, false);
        QCOMPARE(subset.orderedIndices.size(), 2);
        QCOMPARE(all.at(subset.orderedIndices.at(0)).node.object, QStringLiteral("users"));
        QCOMPARE(all.at(subset.orderedIndices.at(1)).node.object, QStringLiteral("orders"));
    }

    // AE4: Effective connection pool max sessions cap
    {
        quesail::ConnectionProfile pgProfile;
        pgProfile.driver = quesail::DatabaseKind::PostgreSQL;
        pgProfile.advanced.maxSessions = 0;
        QCOMPARE(quesail::effectiveConnectionMaxSessions(pgProfile), 8);
        pgProfile.advanced.maxSessions = 16;
        QCOMPARE(quesail::effectiveConnectionMaxSessions(pgProfile, 32), 16);

        quesail::ConnectionProfile sqliteProfile;
        sqliteProfile.driver = quesail::DatabaseKind::SQLite;
        sqliteProfile.advanced.maxSessions = 12;
        QCOMPARE(quesail::effectiveConnectionMaxSessions(sqliteProfile), 1);
    }

    // AE5: HTTP tunnel timeout bounded in milliseconds
    {
        quesail::ConnectionProfile httpProfile;
        httpProfile.advanced.readTimeout = 0;
        QCOMPARE(quesail::effectiveHttpTunnelTimeoutMs(httpProfile), 300000);
        httpProfile.advanced.readTimeout = 45;
        QCOMPARE(quesail::effectiveHttpTunnelTimeoutMs(httpProfile), 45000);
    }

    // AE6: Multi-result concise tab title formatting
    {
        quesail::QueryResult res;
        res.columns << QStringLiteral("id") << QStringLiteral("name");
        res.rows << QVector<QVariant>{1, QStringLiteral("a")} << QVector<QVariant>{2, QStringLiteral("b")};
        res.title = QStringLiteral("users");
        QCOMPARE(quesail::formatMultiResultTabTitle(0, res), QStringLiteral("[1] users (2 rows)"));

        quesail::QueryResult errRes;
        errRes.error = QStringLiteral("syntax error");
        QCOMPARE(quesail::formatMultiResultTabTitle(1, errRes), QStringLiteral("[2] Error"));
    }

    // AE7: PostgreSQL view CREATE OR REPLACE vs DROP+CREATE compatibility
    {
        const auto compatible = quesail::analyzePostgresViewReplacement(
            QStringLiteral("CREATE VIEW v_users AS SELECT id, name FROM users"),
            QStringLiteral("CREATE VIEW v_users AS SELECT id, name, email FROM users"));
        QVERIFY(compatible.compatibleWithCreateOrReplace);
        QVERIFY(!compatible.requiresDropAndRecreate);

        const auto renameBreaking = quesail::analyzePostgresViewReplacement(
            QStringLiteral("CREATE VIEW v_users AS SELECT id, name FROM users"),
            QStringLiteral("CREATE VIEW v_users AS SELECT id, full_name FROM users"));
        QVERIFY(!renameBreaking.compatibleWithCreateOrReplace);
        QVERIFY(renameBreaking.requiresDropAndRecreate);
        QCOMPARE(renameBreaking.removedOrRenamedColumns.size(), 1);
        const auto quoted = quesail::analyzePostgresViewReplacement(
            QStringLiteral("CREATE VIEW v (\"Total\", \"a\"\"b\") AS SELECT x,y FROM t"),
            QStringLiteral("CREATE OR REPLACE VIEW v WITH (security_barrier=true) "
                           "AS SELECT x AS \"Total\", t.\"a\"\"b\" FROM t"));
        QCOMPARE(quoted.existingColumns, QStringList({"Total", "a\"b"}));
        QCOMPARE(quoted.candidateColumns, quoted.existingColumns);
        QVERIFY(quoted.compatibleWithCreateOrReplace);
        const auto changedCase = quesail::analyzePostgresViewReplacement(
            QStringLiteral("CREATE VIEW v AS SELECT id AS \"OrderId\" FROM orders"),
            QStringLiteral("CREATE VIEW v AS SELECT id AS OrderId FROM orders"));
        QVERIFY(changedCase.requiresDropAndRecreate);
    }

    // AE8 & AE9: ResultViewStateSnapshot round-trip & trailing column width helper
    {
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns << QStringLiteral("id") << QStringLiteral("name");
        qr.rows << QVector<QVariant>{2, QStringLiteral("beta")}
                << QVector<QVariant>{1, QStringLiteral("alpha")};
        model.setResult(qr);
        model.setFilter(ResultModel::Filter{1, ResultModel::FilterOperator::Contains, QStringLiteral("alp")});
        model.setSortColumn(0, Qt::AscendingOrder, false);

        QTableView grid;
        grid.setModel(&model);
        grid.setCurrentIndex(model.index(0, 1));

        const auto snap = quesail::ui::captureResultViewState(model, grid);
        QVERIFY(snap.filter.has_value());
        QCOMPARE(snap.sortColumns.size(), 1);
        QCOMPARE(snap.currentColumn, 1);

        ResultModel restoredModel;
        restoredModel.setResult(qr);
        QTableView restoredGrid;
        restoredGrid.setModel(&restoredModel);
        quesail::ui::restoreResultViewState(restoredModel, restoredGrid, snap);
        QVERIFY(restoredModel.filter().has_value());
        QCOMPARE(restoredModel.rowCount(), 1);
        QCOMPARE(restoredModel.sortColumns().size(), 1);
        QCOMPARE(restoredGrid.currentIndex().column(), 1);

        QCOMPARE(quesail::ui::computeTrailingColumnExtraWidth(80, 110, 24, 120), 54);
    }

    // AE10: Qualified preview table name across dialects
    {
        quesail::CatalogNode sqlSrv;
        sqlSrv.schema = QStringLiteral("dbo");
        sqlSrv.object = QStringLiteral("Order Items");
        QCOMPARE(quesail::formatQualifiedPreviewTableName(quesail::DatabaseKind::SQLServer, sqlSrv),
                 QStringLiteral("[dbo].[Order Items]"));

        quesail::CatalogNode pg;
        pg.schema = QStringLiteral("analytics");
        pg.object = QStringLiteral("events");
        QCOMPARE(quesail::formatQualifiedPreviewTableName(quesail::DatabaseKind::PostgreSQL, pg),
                 QStringLiteral("\"analytics\".\"events\""));
    }
}

void WorkbenchRegressionTest::testSprintAEBugFixesAndRegressions() {
    // Regression AE1: Empty manifests / unmatched channel returns nullopt
    {
        quesail::ReleaseManifest stable;
        stable.version = QStringLiteral("1.0.0");
        stable.channel = quesail::UpdateChannel::Stable;
        QVERIFY(!quesail::selectLatestReleaseManifest({stable}, quesail::UpdateChannel::Beta).has_value());
        QVERIFY(!quesail::selectLatestReleaseManifest({}, quesail::UpdateChannel::Stable).has_value());
    }

    // Regression AE2 & AE10: Empty table object yields empty SQL / qualified name
    {
        quesail::CatalogNode emptyNode;
        emptyNode.schema = QStringLiteral("public");
        QVERIFY(quesail::autoIncrementValueQuerySql(quesail::DatabaseKind::MySQL, emptyNode).isEmpty());
        QVERIFY(quesail::formatQualifiedPreviewTableName(quesail::DatabaseKind::PostgreSQL, emptyNode).isEmpty());
    }

    // Regression AE3: Unknown root table returns empty subset cleanly
    {
        quesail::TableDefinition t;
        t.node.object = QStringLiteral("users");
        const auto res = quesail::selectTablesForExport({t}, {QStringLiteral("missing_table")});
        QVERIFY(res.orderedIndices.isEmpty());
    }

    // Regression AE4 & AE5: Oversized caps & negative timeouts clamp safely
    {
        quesail::ConnectionProfile p;
        p.driver = quesail::DatabaseKind::MySQL;
        p.advanced.maxSessions = 9999;
        QCOMPARE(quesail::effectiveConnectionMaxSessions(p, 24), 24);
        p.advanced.readTimeout = 999999;
        QCOMPARE(quesail::effectiveHttpTunnelTimeoutMs(p, 300, 600), 600000);
    }

    // Regression AE6: Very long tab title is truncated inside maxLabelChars
    {
        quesail::QueryResult res;
        res.title = QString(80, QLatin1Char('x'));
        res.columns << QStringLiteral("c");
        const QString title = quesail::formatMultiResultTabTitle(2, res, 24);
        QCOMPARE(title.size(), 24);
        QVERIFY(title.endsWith(QStringLiteral("...")));
    }

    // Regression AE7: Dropping a column in PG view triggers DROP+CREATE warning; SELECT * stays safe
    {
        const auto dropped = quesail::analyzePostgresViewReplacement(
            QStringLiteral("CREATE VIEW v AS SELECT a, b FROM t"),
            QStringLiteral("CREATE VIEW v AS SELECT a FROM t"));
        QVERIFY(!dropped.compatibleWithCreateOrReplace);
        QVERIFY(dropped.requiresDropAndRecreate);

        const auto starView = quesail::analyzePostgresViewReplacement(
            QStringLiteral("CREATE VIEW v AS SELECT * FROM t"),
            QStringLiteral("CREATE VIEW v AS SELECT a FROM t"));
        QVERIFY(starView.compatibleWithCreateOrReplace);
    }

    // Regression AE8 & AE9: Trailing extra width clamps to maxExtra and handles negative inputs
    {
        QCOMPARE(quesail::ui::computeTrailingColumnExtraWidth(10, 500, 24, 120), 120);
        QCOMPARE(quesail::ui::computeTrailingColumnExtraWidth(-5, -10, -1, 50), 0);
    }
}

void WorkbenchRegressionTest::testSprintAFFeatures() {
    // AF1: Oracle sequences catalog query
    {
        QCOMPARE(quesail::oracleSequencesCatalogSql(QString()),
                 QStringLiteral("SELECT sequence_name, min_value, max_value, increment_by, last_number, "
                                "cache_size, cycle_flag, order_flag FROM USER_SEQUENCES ORDER BY sequence_name"));
        const QString allSeq = quesail::oracleSequencesCatalogSql(QStringLiteral("hr'app"));
        QVERIFY(allSeq.contains(QStringLiteral("ALL_SEQUENCES")));
        QVERIFY(allSeq.contains(QStringLiteral("UPPER('hr''app')")));
    }

    // AF2: Doris/StarRocks table sizes catalog SQL & human-size parser
    {
        const QString sql = quesail::dorisTableSizesCatalogSql(QStringLiteral("analytics"));
        QVERIFY(sql.contains(QStringLiteral("information_schema.TABLES")));
        QVERIFY(sql.contains(QStringLiteral("'analytics'")));
        QVERIFY(sql.contains(QStringLiteral("BASE TABLE")));

        const auto mb = quesail::parseDorisTableSizeBytes(QStringLiteral("12.5 MB"));
        QVERIFY(mb.has_value());
        QCOMPARE(*mb, static_cast<qint64>(13107200));
        const auto gb = quesail::parseDorisTableSizeBytes(QStringLiteral("2G"));
        QVERIFY(gb.has_value());
        QCOMPARE(*gb, static_cast<qint64>(2LL * 1024 * 1024 * 1024));
    }

    // AF3: Informix UTF-8 codeset locale properties
    {
        const auto props = quesail::buildInformixLocaleProperties(QStringLiteral("en_US.57372"));
        QVERIFY(props.enableGlu);
        QCOMPARE(props.clientLocale, QStringLiteral("en_US.57372"));
        QCOMPARE(props.newCodeset, QStringLiteral("UTF8,8859-1,819"));
        const QString suffix = quesail::formatInformixLocaleJdbcSuffix(props);
        QVERIFY(suffix.contains(QStringLiteral("DB_LOCALE=en_US.57372")));
        QVERIFY(suffix.contains(QStringLiteral("CLIENT_LOCALE=en_US.57372")));
        QVERIFY(suffix.contains(QStringLiteral("GL_USEGLU=1")));
        QVERIFY(suffix.contains(QStringLiteral("NEWCODESET=UTF8,8859-1,819")));
    }

    // AF4: Data compare sync SQL dialect batch formatting
    {
        const QStringList stmts{
            QStringLiteral("UPDATE t SET v = 1 WHERE id = 1;;"),
            QStringLiteral("DELETE FROM t WHERE id = 2;")
        };
        const QString oracleBatch = quesail::formatDataCompareBatchSql(quesail::DatabaseKind::Oracle, stmts, true);
        QVERIFY(oracleBatch.startsWith(QStringLiteral("BEGIN\n")));
        QVERIFY(oracleBatch.contains(QStringLiteral("UPDATE t SET v = 1 WHERE id = 1;")));
        QVERIFY(!oracleBatch.contains(QStringLiteral(";;")));
        QVERIFY(oracleBatch.endsWith(QStringLiteral("COMMIT;\nEND;")));

        const QString mssqlBatch = quesail::formatDataCompareBatchSql(quesail::DatabaseKind::SQLServer, stmts, true);
        QVERIFY(mssqlBatch.startsWith(QStringLiteral("BEGIN TRANSACTION;")));
        QVERIFY(mssqlBatch.endsWith(QStringLiteral("COMMIT TRANSACTION;")));

        const QString mysqlBatch = quesail::formatDataCompareBatchSql(quesail::DatabaseKind::MySQL, stmts, true);
        QVERIFY(mysqlBatch.startsWith(QStringLiteral("START TRANSACTION;")));
    }

    // AF5: SQLite missing virtual table module diagnosis & extension path check
    {
        const auto hint = quesail::diagnoseSqliteMissingModuleError(
            QStringLiteral("SQL logic error: no such module: vec0"));
        QVERIFY(hint.detected);
        QCOMPARE(hint.moduleName, QStringLiteral("vec0"));
        QCOMPARE(hint.suggestedExtension, QStringLiteral("sqlite-vec"));
        QVERIFY(quesail::validateSqliteExtensionPath(QStringLiteral("/opt/sqlite/vec0.dylib")));
        QVERIFY(quesail::validateSqliteExtensionPath(QStringLiteral("/usr/lib/mod_spatialite.so")));
    }

    // AF6: Opaque query pagination cursor round-trip
    {
        quesail::QueryPaginationCursor cursor;
        cursor.queryFingerprint = QStringLiteral("sha256:abc123");
        cursor.offset = 5000;
        cursor.pageSize = 250;
        cursor.sortKey = QStringLiteral("created_at");
        cursor.lastKeyValue = QStringLiteral("2026-12-14T01:02:03Z");

        const QString token = quesail::encodeQueryPaginationCursor(cursor);
        QVERIFY(token.startsWith(QStringLiteral("qcur_v1_")));
        const auto decoded = quesail::decodeQueryPaginationCursor(token);
        QVERIFY(decoded.has_value());
        QCOMPARE(decoded->queryFingerprint, cursor.queryFingerprint);
        QCOMPARE(decoded->offset, static_cast<qint64>(5000));
        QCOMPARE(decoded->pageSize, 250);
        QCOMPARE(decoded->sortKey, cursor.sortKey);
        QCOMPARE(decoded->lastKeyValue, cursor.lastKeyValue);
    }

    // AF7: Script variable declaration & multi-result inline edit safety guard
    {
        const QString tsql = QStringLiteral("DECLARE @so_num VARCHAR(32) = 'SO100';\nSELECT * FROM orders WHERE so_num = @so_num;");
        QVERIFY(quesail::containsScriptVariableDeclarations(quesail::DatabaseKind::SQLServer, tsql));
        QString reason;
        QVERIFY(!quesail::canInlineEditQueryResult(quesail::DatabaseKind::SQLServer, tsql, 1, &reason));
        QVERIFY(!reason.isEmpty());

        QVERIFY(quesail::canInlineEditQueryResult(
            quesail::DatabaseKind::SQLServer,
            QStringLiteral("SELECT id, name FROM users WHERE status = 'active'"),
            1));
    }

    // AF8: Type-aware grid comparator (handles Oracle high-precision NUMBER strings)
    {
        QCOMPARE(quesail::compareGridSortValues(
                     QVariant(QStringLiteral("10")), QVariant(QStringLiteral("2")), QStringLiteral("NUMBER(18)")),
                 1);
        QCOMPARE(quesail::compareGridSortValues(
                     QVariant(QStringLiteral("999999999999999999999999999991")),
                     QVariant(QStringLiteral("999999999999999999999999999992")),
                     QStringLiteral("NUMBER(38)")),
                 -1);
        QCOMPARE(quesail::compareGridSortValues(
                     QVariant(), QVariant(QStringLiteral("1")), QStringLiteral("NUMBER"), true),
                 1);
        QCOMPARE(quesail::compareGridSortValues(
                     QVariant(), QVariant(QStringLiteral("1")), QStringLiteral("NUMBER"), false),
                 -1);
    }

    // AF9: National varchar type adaptation
    {
        QCOMPARE(quesail::adaptNationalVarcharType(
                     quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Oracle, QStringLiteral("NVARCHAR(50)")),
                 QStringLiteral("NVARCHAR2(50)"));
        QCOMPARE(quesail::adaptNationalVarcharType(
                     quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Oracle, QStringLiteral("NVARCHAR(MAX)")),
                 QStringLiteral("NCLOB"));
        QCOMPARE(quesail::adaptNationalVarcharType(
                     quesail::DatabaseKind::Oracle, quesail::DatabaseKind::PostgreSQL, QStringLiteral("NVARCHAR2(120)")),
                 QStringLiteral("VARCHAR(120)"));
    }

    // AF10: Per-table sort order & value-panel word-wrap persistence
    {
        const QString testKey = QStringLiteral("sprint_af_test_connection/public.users");
        const auto cleanup = qScopeGuard([&] { quesail::ui::resetTableViewPreferences(testKey); });
        quesail::ui::TableViewPreferences prefs;
        prefs.sortColumn = 3;
        prefs.sortOrder = Qt::DescendingOrder;
        prefs.valuePanelWordWrap = false;
        quesail::ui::saveTableViewPreferences(testKey, prefs);

        const auto loaded = quesail::ui::loadTableViewPreferences(testKey);
        QCOMPARE(loaded.sortColumn, 3);
        QCOMPARE(loaded.sortOrder, Qt::DescendingOrder);
        QCOMPARE(loaded.valuePanelWordWrap, false);
    }
}

void WorkbenchRegressionTest::testSprintAFBugFixesAndRegressions() {
    // Regression AF1 & AF2: Empty inputs and malformed sizes reject cleanly
    {
        QVERIFY(quesail::oracleSequencesCatalogSql(QStringLiteral("  "), false).isEmpty());
        QVERIFY(quesail::dorisTableSizesCatalogSql(QStringLiteral("   ")).isEmpty());
        QVERIFY(!quesail::parseDorisTableSizeBytes(QStringLiteral("-5 MB")).has_value());
        QVERIFY(!quesail::parseDorisTableSizeBytes(QStringLiteral("12 ZB")).has_value());
    }

    // Regression AF3: Non-UTF-8 Informix locale does not enable GLU unexpectedly
    {
        const auto props = quesail::buildInformixLocaleProperties(QStringLiteral("en_US.819;drop"));
        QVERIFY(!props.enableGlu);
        QVERIFY(!props.dbLocale.contains(QLatin1Char(';')));
    }

    // Regression AF4: Empty statement list returns empty SQL batch
    {
        QVERIFY(quesail::formatDataCompareBatchSql(quesail::DatabaseKind::Oracle, {QString(), QStringLiteral(";")}).isEmpty());
    }

    // Regression AF5: Extension path rejects path traversal and non-library files
    {
        QString reason;
        QVERIFY(!quesail::validateSqliteExtensionPath(QStringLiteral("/opt/plugins/../evil.dylib"), &reason));
        QVERIFY(!reason.isEmpty());
        QVERIFY(!quesail::validateSqliteExtensionPath(QStringLiteral("/tmp/script.sh")));
    }

    // Regression AF6: Malformed/tampered pagination tokens return nullopt
    {
        QVERIFY(!quesail::decodeQueryPaginationCursor(QStringLiteral("bad_token")).has_value());
        QVERIFY(!quesail::decodeQueryPaginationCursor(QStringLiteral("qcur_v1_!!!notbase64!!!")).has_value());
        QVERIFY(!quesail::decodeQueryPaginationCursor(QStringLiteral("qcur_v2_e30")).has_value());
    }

    // Regression AF7: String literals mentioning DECLARE @x do not trigger script-variable block; multi-result does
    {
        const QString literalOnly = QStringLiteral("SELECT 'DECLARE @x INT' AS note FROM dual;");
        QVERIFY(!quesail::containsScriptVariableDeclarations(quesail::DatabaseKind::SQLServer, literalOnly));
        QVERIFY(quesail::canInlineEditQueryResult(quesail::DatabaseKind::SQLServer, literalOnly, 1));
        QVERIFY(!quesail::canInlineEditQueryResult(quesail::DatabaseKind::SQLServer, literalOnly, 2));
    }

    // Regression AF8 & AF9: Unrelated types stay unchanged and negative numbers sort before positives
    {
        QCOMPARE(quesail::adaptNationalVarcharType(
                     quesail::DatabaseKind::MySQL, quesail::DatabaseKind::Oracle, QStringLiteral("BIGINT")),
                 QStringLiteral("BIGINT"));
        QCOMPARE(quesail::compareGridSortValues(
                     QVariant(QStringLiteral("-10")), QVariant(QStringLiteral("-2")), QStringLiteral("DECIMAL(10,2)")),
                 -1);
    }

    // Regression AF10: Empty key returns defaults cleanly
    {
        const auto def = quesail::ui::loadTableViewPreferences(QStringLiteral("   "));
        QCOMPARE(def.sortColumn, -1);
        QCOMPARE(def.sortOrder, Qt::AscendingOrder);
        QCOMPARE(def.valuePanelWordWrap, true);
    }
}

void WorkbenchRegressionTest::testSprintAGFeatures() {
    // AG1: SQLite safe rebuild temp table name & cleanup SQL
    {
        const QString tempName = quesail::sqliteSafeRebuildTempTableName(
            QStringLiteral("users"), {QStringLiteral("__quesail_rebuild_users_1")});
        QCOMPARE(tempName, QStringLiteral("__quesail_rebuild_users_2"));
        QCOMPARE(quesail::sqliteRebuildCleanupSql(tempName),
                 QStringLiteral("DROP TABLE IF EXISTS \"__quesail_rebuild_users_2\";"));
    }

    // AG2: Fast approximate row count queries across dialects
    {
        quesail::CatalogNode node;
        node.schema = QStringLiteral("app");
        node.object = QStringLiteral("events");

        const auto my = quesail::buildFastRowCountQuerySql(quesail::DatabaseKind::MySQL, node);
        QVERIFY(my.approximate);
        QVERIFY(my.sql.contains(QStringLiteral("information_schema.TABLES")));

        const auto pg = quesail::buildFastRowCountQuerySql(quesail::DatabaseKind::PostgreSQL, node);
        QVERIFY(pg.approximate);
        QVERIFY(pg.sql.contains(QStringLiteral("pg_class")));

        const auto sq = quesail::buildFastRowCountQuerySql(quesail::DatabaseKind::SQLite, node);
        QVERIFY(!sq.approximate);
        QVERIFY(sq.sql.contains(QStringLiteral("COUNT(*)")));
    }

    // AG3: Oracle XMLTYPE / CLOB safe text projection wrapper
    {
        QCOMPARE(quesail::oracleSafeSelectColumnExpr(QStringLiteral("\"PAYLOAD\""), QStringLiteral("XMLTYPE"), 2000),
                 QStringLiteral("SUBSTR(XMLSERIALIZE(CONTENT \"PAYLOAD\" AS CLOB), 1, 2000)"));
        QCOMPARE(quesail::oracleSafeSelectColumnExpr(QStringLiteral("\"NOTES\""), QStringLiteral("CLOB"), 1024),
                 QStringLiteral("DBMS_LOB.SUBSTR(\"NOTES\", 1024, 1)"));
        QCOMPARE(quesail::oracleSafeSelectColumnExpr(QStringLiteral("\"ID\""), QStringLiteral("NUMBER(10)"), 1024),
                 QStringLiteral("\"ID\""));
    }

    // AG4: Agent saved-credential empty-password guard
    {
        quesail::ConnectionProfile saved;
        saved.driver = quesail::DatabaseKind::MySQL;
        saved.savePassword = true;
        saved.password.clear();
        QString reason;
        QVERIFY(!quesail::validateAgentConnectionCredentials(saved, &reason));
        QVERIFY(!reason.isEmpty());

        quesail::ConnectionProfile pwLess = saved;
        pwLess.savePassword = false;
        pwLess.credentialSource = quesail::CredentialSource::Passwordless;
        QVERIFY(quesail::validateAgentConnectionCredentials(pwLess));
    }

    // AG5: MCP query structuredContent envelope
    {
        quesail::QueryResult qr;
        qr.columns << QStringLiteral("id") << QStringLiteral("name");
        qr.columnTypes << QStringLiteral("INT") << QStringLiteral("TEXT");
        qr.rows << QVector<QVariant>{1, QStringLiteral("alpha")}
                << QVector<QVariant>{2, QStringLiteral("beta")}
                << QVector<QVariant>{3, QStringLiteral("gamma")};
        qr.elapsedMs = 17;

        const QJsonObject sc = quesail::buildMcpQueryStructuredContent(
            qr, QStringLiteral("qcur_v1_next"), 2);
        QCOMPARE(sc.value(QStringLiteral("rowCount")).toInt(), 3);
        QCOMPARE(sc.value(QStringLiteral("returnedRows")).toInt(), 2);
        QCOMPARE(sc.value(QStringLiteral("truncated")).toBool(), true);
        QCOMPARE(sc.value(QStringLiteral("hasMore")).toBool(), true);
        QCOMPARE(sc.value(QStringLiteral("nextCursor")).toString(), QStringLiteral("qcur_v1_next"));
        QCOMPARE(sc.value(QStringLiteral("rows")).toArray().size(), 2);
    }

    // AG6: SQL Server exact routine definition lookup (prevents prefix collision)
    {
        const QString sql = quesail::sqlServerRoutineDefinitionSql(QStringLiteral("dbo"), QStringLiteral("F_GetEnumName1"));
        QVERIFY(sql.contains(QStringLiteral("sys.sql_modules")));
        QVERIFY(sql.contains(QStringLiteral("o.name = N'F_GetEnumName1'")));
        QVERIFY(!sql.contains(QStringLiteral("LIKE"), Qt::CaseInsensitive));
    }

    // AG7: DML execution feedback message formatting
    {
        quesail::QueryResult ok;
        ok.affectedRows = 4;
        ok.elapsedMs = 12;
        QCOMPARE(quesail::formatDmlExecutionMessage(QStringLiteral("update"), ok),
                 QStringLiteral("UPDATE OK, 4 row(s) affected (12 ms)"));

        quesail::QueryResult err;
        err.error = QStringLiteral("permission denied");
        err.elapsedMs = 3;
        QCOMPARE(quesail::formatDmlExecutionMessage(QStringLiteral("delete"), err),
                 QStringLiteral("DELETE failed (3 ms): permission denied"));
    }

    // AG8: SQLark JSON import with plaintext password stripping
    {
        const QByteArray payload = R"({
            "connections": [
                {"name": "prod_dm", "type": "dm", "host": "10.0.0.8", "port": 5236, "database": "ERP", "user": "SYSDBA", "password": "secret!", "group": "Core"}
            ]
        })";
        QStringList warnings;
        const auto imported = quesail::parseSqlarkConnectionsJson(payload, &warnings);
        QCOMPARE(imported.size(), 1);
        QCOMPARE(imported.at(0).profile.driver, quesail::DatabaseKind::Dameng);
        QCOMPARE(imported.at(0).profile.port, 5236);
        QVERIFY(imported.at(0).profile.password.isEmpty());
        QVERIFY(!imported.at(0).profile.savePassword);
        QCOMPARE(imported.at(0).groupName, QStringLiteral("Core"));
        QVERIFY(!warnings.isEmpty());
    }

    // AG9: Adaptive fetch limits for multiple JSONB/LOB columns
    {
        quesail::QueryLimits base;
        base.maxRows = 1000;
        base.maxCellBytes = 64 * 1024;
        const auto safeLimits = quesail::computeAdaptiveFetchLimits(
            {QStringLiteral("INT"), QStringLiteral("JSONB"), QStringLiteral("JSONB"), QStringLiteral("JSONB")},
            base);
        QCOMPARE(safeLimits.maxRows, 100);
        QCOMPARE(safeLimits.maxCellBytes, 32 * 1024);

        const auto regularLimits = quesail::computeAdaptiveFetchLimits(
            {QStringLiteral("INT"), QStringLiteral("VARCHAR(64)")}, base);
        QCOMPARE(regularLimits.maxRows, 1000);
    }

    // AG10: Primary-screen window geometry clamping when external monitor detached
    {
        const QVector<QRect> screens{QRect(0, 0, 1440, 900)};
        const QRect offscreen(-2500, 120, 1200, 800);
        const QRect clamped = clampWindowGeometryToScreens(offscreen, screens, QSize(800, 560));
        QVERIFY(screens.at(0).contains(clamped));
        QCOMPARE(clamped.size(), QSize(1200, 800));
    }
}

void WorkbenchRegressionTest::testSprintAGBugFixesAndRegressions() {
    // Regression AG1 & AG2: Empty identifiers yield safe defaults or empty SQL
    {
        QVERIFY(quesail::sqliteRebuildCleanupSql(QStringLiteral("   ")).isEmpty());
        quesail::CatalogNode emptyNode;
        QVERIFY(quesail::buildFastRowCountQuerySql(quesail::DatabaseKind::MySQL, emptyNode).sql.isEmpty());
    }

    // Regression AG4 & AG6: SQLite requires no password; empty routine name yields empty SQL
    {
        quesail::ConnectionProfile sqlite;
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.savePassword = true;
        QVERIFY(quesail::validateAgentConnectionCredentials(sqlite));
        QVERIFY(quesail::sqlServerRoutineDefinitionSql(QStringLiteral("dbo"), QStringLiteral("  ")).isEmpty());
    }

    // Regression AG7 & AG8: Cancelled execution & malformed JSON return cleanly
    {
        quesail::QueryResult cancelled;
        cancelled.cancelled = true;
        cancelled.elapsedMs = 99;
        QCOMPARE(quesail::formatDmlExecutionMessage(QString(), cancelled),
                 QStringLiteral("SQL cancelled (99 ms)"));

        QStringList warnings;
        QVERIFY(quesail::parseSqlarkConnectionsJson(QByteArray("{not-json"), &warnings).isEmpty());
        QVERIFY(!warnings.isEmpty());
    }

    // Regression AG10: Oversized saved window shrinks to screen bounds
    {
        const QVector<QRect> screens{QRect(0, 0, 1280, 720)};
        const QRect oversized(20, 20, 3000, 2000);
        const QRect clamped = clampWindowGeometryToScreens(oversized, screens, QSize(800, 560));
        QVERIFY(clamped.width() <= 1280);
        QVERIFY(clamped.height() <= 720);
        QVERIFY(screens.at(0).contains(clamped));
    }
}

void WorkbenchRegressionTest::testSprintAHFeatures() {
    // AH1: YashanDB & Oracle dialect dump transaction / DROP TABLE IF EXISTS helpers
    {
        QCOMPARE(quesail::dialectDumpStartTransactionSql(quesail::DatabaseKind::YashanDb),
                 QStringLiteral("SET TRANSACTION READ ONLY"));
        QCOMPARE(quesail::dialectDumpStartTransactionSql(quesail::DatabaseKind::MySQL),
                 QStringLiteral("START TRANSACTION"));
        QCOMPARE(quesail::dialectDropTableIfExistsSql(quesail::DatabaseKind::YashanDb, QStringLiteral("\"HR\".\"USERS\"")),
                 QStringLiteral("DROP TABLE IF EXISTS \"HR\".\"USERS\";"));
        QVERIFY(quesail::dialectDropTableIfExistsSql(quesail::DatabaseKind::Oracle, QStringLiteral("\"HR\".\"USERS\""))
                    .contains(QStringLiteral("EXCEPTION WHEN OTHERS THEN IF SQLCODE != -942")));
    }

    // AH2: Dameng unquoted uppercase folding vs space quoting
    {
        QCOMPARE(quesail::formatIdentifierWithQuotingPolicy(
                     quesail::DatabaseKind::Dameng, QStringLiteral("abc"), false),
                 QStringLiteral("ABC"));
        QCOMPARE(quesail::formatIdentifierWithQuotingPolicy(
                     quesail::DatabaseKind::Dameng, QStringLiteral("first name"), false),
                 QStringLiteral("\"first name\""));
        QCOMPARE(quesail::formatIdentifierWithQuotingPolicy(
                     quesail::DatabaseKind::Dameng, QStringLiteral("abc"), true),
                 QStringLiteral("\"abc\""));
    }

    // AH3: DuckDB storage version mismatch diagnostics
    {
        const auto hint = quesail::diagnoseDuckDbVersionMismatch(
            QStringLiteral("IO Error: Trying to read a database file with version number 65, but we can only read version 64."));
        QVERIFY(hint.detected);
        QCOMPARE(hint.fileStorageVersion, QStringLiteral("65"));
        QCOMPARE(hint.supportedVersion, QStringLiteral("64"));
        QVERIFY(!hint.remediation.isEmpty());
    }

    // AH4: PostgreSQL SCRAM-SHA-256 detection & MySQL OK packet trailing NUL tolerance
    {
        QVERIFY(quesail::isPostgresScramAuthError(
            QStringLiteral("FATAL: authentication method 10 not supported (scram-sha-256)")));

        // MySQL OK packet: header=0x00, affected=2, last_id=7, status=0x0002, warnings=0x0000, info="ok" + trailing 0x00
        QByteArray okPacket;
        okPacket.append('\x00');
        okPacket.append('\x02');
        okPacket.append('\x07');
        okPacket.append('\x02');
        okPacket.append('\x00');
        okPacket.append('\x00');
        okPacket.append('\x00');
        okPacket.append("ok", 2);
        okPacket.append('\x00');

        quint64 rows = 0, lastId = 0;
        QString info;
        QVERIFY(quesail::parseMysqlOkPacketTolerant(okPacket, &rows, &lastId, &info));
        QCOMPARE(rows, static_cast<quint64>(2));
        QCOMPARE(lastId, static_cast<quint64>(7));
        QCOMPARE(info, QStringLiteral("ok"));

        // Empty info with an extra trailing 0x00 byte (cloud proxy quirk)
        QByteArray emptyInfoQuirk = QByteArray::fromHex("0000000200000000");
        QVERIFY(quesail::parseMysqlOkPacketTolerant(emptyInfoQuirk, &rows, &lastId, &info));
        QVERIFY(info.isEmpty());
    }

    // AH5: BOM / UTF-8 / UTF-16 / GB18030 text encoding detection
    {
        const QByteArray utf8Bom = QByteArray::fromHex("EFBBBF") + QByteArray("id,name\n");
        const auto d1 = quesail::detectTextEncoding(utf8Bom);
        QCOMPARE(d1.codecName, QStringLiteral("UTF-8"));
        QVERIFY(d1.hasBom);
        QCOMPARE(d1.bomLength, 3);

        const QByteArray utf16Le = QByteArray::fromHex("FFFE61006200");
        const auto d2 = quesail::detectTextEncoding(utf16Le);
        QCOMPARE(d2.codecName, QStringLiteral("UTF-16LE"));
        QVERIFY(d2.hasBom);

        // GBK/GB18030 bytes for "中文" (0xD6 0xD0 0xCE 0xC4) are invalid UTF-8
        const QByteArray gbkBytes = QByteArray::fromHex("D6D0CEC4");
        const auto d3 = quesail::detectTextEncoding(gbkBytes);
        QCOMPARE(d3.codecName, QStringLiteral("GB18030"));
        QVERIFY(!d3.hasBom);
    }

    // AH6: TDSQL-PG version recognition & PG10-safe PK query
    {
        QVERIFY(quesail::isTdsqlPgServerVersion(
            QStringLiteral("PostgreSQL 10.23 @ TBase_v5.21.10.4.2")));
        const QString pkSql = quesail::pgwirePrimaryKeyColumnsQuerySql(
            QStringLiteral("app"), QStringLiteral("orders"), true);
        QVERIFY(pkSql.contains(QStringLiteral("pg_index")));
        QVERIFY(pkSql.contains(QStringLiteral("indisprimary")));
    }

    // AH7: Unix timestamp multi-unit preview
    {
        const auto sec = quesail::formatUnixTimestampPreview(QVariant(static_cast<qint64>(1700000000)));
        QVERIFY(sec.valid);
        QCOMPARE(sec.unitLabel, QStringLiteral("seconds"));
        QVERIFY(sec.utcIso.startsWith(QStringLiteral("2023-11-14T22:13:20")));

        const auto ms = quesail::formatUnixTimestampPreview(QVariant(QStringLiteral("1700000000123")));
        QVERIFY(ms.valid);
        QCOMPARE(ms.unitLabel, QStringLiteral("milliseconds"));

        const auto us = quesail::formatUnixTimestampPreview(QVariant(static_cast<qint64>(1700000000123456LL)));
        QVERIFY(us.valid);
        QCOMPARE(us.unitLabel, QStringLiteral("microseconds"));
    }

    // AH8: Concurrent read-only query session policy
    {
        quesail::ConnectionProfile clickhouse;
        clickhouse.driver = quesail::DatabaseKind::ClickHouse;
        clickhouse.advanced.maxSessions = 6;
        QVERIFY(quesail::allowsConcurrentReadOnlyQueries(clickhouse, 2));
        QVERIFY(!quesail::allowsConcurrentReadOnlyQueries(clickhouse, 6));

        quesail::ConnectionProfile sqlite;
        sqlite.driver = quesail::DatabaseKind::SQLite;
        QVERIFY(!quesail::allowsConcurrentReadOnlyQueries(sqlite, 0));
    }

    // AH9: Athena Managed Query Results vs S3 output path validation
    {
        quesail::AthenaQueryResultsConfig managed;
        managed.managedQueryResults = true;
        managed.workgroup = QStringLiteral("analytics_wg");
        QVERIFY(quesail::validateAthenaQueryResultsConfig(managed));

        quesail::AthenaQueryResultsConfig unmanaged;
        unmanaged.managedQueryResults = false;
        unmanaged.s3OutputLocation = QStringLiteral("s3://my-athena-bucket/results/");
        QVERIFY(quesail::validateAthenaQueryResultsConfig(unmanaged));
    }

    // AH10: Bounded editor & ANSI-stripped terminal context for AI assistant
    {
        const QString term = QStringLiteral("\x1B[31mError line 1\x1B[0m\nFinal status line");
        const auto ctx = quesail::buildBoundedEditorAssistantContext(
            QStringLiteral("SELECT * FROM users;"),
            QStringLiteral("users"),
            QStringLiteral("app_db"),
            QStringLiteral("public"),
            term,
            256,
            256);
        QVERIFY(!ctx.truncated);
        QVERIFY(!ctx.terminalExcerpt.contains(QStringLiteral("\x1B")));
        QVERIFY(ctx.terminalExcerpt.contains(QStringLiteral("Final status line")));
    }
}

void WorkbenchRegressionTest::testSprintAHBugFixesAndRegressions() {
    // Regression AH1, AH2, AH3: Empty inputs / non-matching errors behave cleanly
    {
        QVERIFY(quesail::dialectDropTableIfExistsSql(quesail::DatabaseKind::MySQL, QStringLiteral("  ")).isEmpty());
        QVERIFY(quesail::formatIdentifierWithQuotingPolicy(quesail::DatabaseKind::Dameng, QString(), false).isEmpty());
        QVERIFY(!quesail::diagnoseDuckDbVersionMismatch(QStringLiteral("Connection refused")).detected);
        QVERIFY(!quesail::isPostgresScramAuthError(QStringLiteral("password authentication failed")));
    }

    // Regression AH4: ERR packet (0xFF) or truncated MySQL packet returns false
    {
        QByteArray errPacket = QByteArray::fromHex("FF1504");
        QVERIFY(!quesail::parseMysqlOkPacketTolerant(errPacket));
        QVERIFY(!quesail::parseMysqlOkPacketTolerant(QByteArray::fromHex("000102")));
    }

    // Regression AH7: Tiny integer IDs are not misclassified as 1970 timestamps
    {
        QVERIFY(!quesail::formatUnixTimestampPreview(QVariant(42)).valid);
        QVERIFY(!quesail::formatUnixTimestampPreview(QVariant(QStringLiteral("not-a-number"))).valid);
    }

    // Regression AH9 & AH10: Athena without S3/managed fails with reason; long SQL truncates cleanly
    {
        quesail::AthenaQueryResultsConfig bad;
        bad.managedQueryResults = false;
        bad.s3OutputLocation = QStringLiteral("http://not-s3/bucket");
        QString reason;
        QVERIFY(!quesail::validateAthenaQueryResultsConfig(bad, &reason));
        QVERIFY(!reason.isEmpty());

        const auto big = quesail::buildBoundedEditorAssistantContext(
            QString(1000, QLatin1Char('A')), QString(), QStringLiteral("d"), QStringLiteral("s"),
            QStringLiteral("HEAD_") + QString(1000, QLatin1Char('T')), 256, 256);
        QVERIFY(big.truncated);
        QCOMPARE(big.activeSql.size(), 256);
        QCOMPARE(big.terminalExcerpt.size(), 256);
        QVERIFY(!big.terminalExcerpt.contains(QStringLiteral("HEAD_")));
    }
}

void WorkbenchRegressionTest::testSprintAIFeatures() {
    // AI1: SQL Server DATETIME millisecond-rounding safe key predicate
    {
        QCOMPARE(quesail::formatSqlServerDateTimeKeyPredicate(
                     QStringLiteral("[created_at]"),
                     QStringLiteral("2026-12-14T07:45:00.123"),
                     QStringLiteral("DATETIME")),
                 QStringLiteral("[created_at] = CAST('2026-12-14T07:45:00.123' AS DATETIME)"));
        QCOMPARE(quesail::formatSqlServerDateTimeKeyPredicate(
                     QStringLiteral("[updated_at]"),
                     QStringLiteral("2026-12-14T07:45:00.1234567"),
                     QStringLiteral("DATETIME2(7)")),
                 QStringLiteral("[updated_at] = CAST('2026-12-14T07:45:00.1234567' AS DATETIME2)"));
    }

    // AI2: PostgreSQL sequence setval SQL with explicit is_called
    {
        QCOMPARE(quesail::buildPostgresSequenceSetValueSql(
                     QStringLiteral("billing"), QStringLiteral("invoice_seq"), 5, true),
                 QStringLiteral("SELECT setval('\"billing\".\"invoice_seq\"', 5, true);"));
        QCOMPARE(quesail::buildPostgresSequenceSetValueSql(
                     QString(), QStringLiteral("seq1"), 1, false),
                 QStringLiteral("SELECT setval('\"public\".\"seq1\"', 1, false);"));
    }

    // AI3: OpenSSH ~/.ssh/config parser (ignores wildcards, expands ~/ identity path)
    {
        const QString cfg = QStringLiteral(
            "# comment\n"
            "Host prod-db\n"
            "  HostName 10.20.30.40\n"
            "  User ops\n"
            "  Port 2222\n"
            "  IdentityFile ~/.ssh/id_ed25519\n"
            "  ProxyJump bastion\n"
            "Host *\n"
            "  ServerAliveInterval 60\n");
        const auto entries = quesail::parseOpenSshConfigText(cfg);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.at(0).alias, QStringLiteral("prod-db"));
        QCOMPARE(entries.at(0).hostName, QStringLiteral("10.20.30.40"));
        QCOMPARE(entries.at(0).user, QStringLiteral("ops"));
        QCOMPARE(entries.at(0).port, 2222);
        QCOMPARE(entries.at(0).proxyJump, QStringLiteral("bastion"));
        QVERIFY(!entries.at(0).identityFile.startsWith(QLatin1Char('~')));
    }

    // AI4: Custom SSH agent socket (1Password / custom socket) & env fallback
    {
        const QString onePassword = quesail::resolveSshAgentSocketPath(
            QStringLiteral("~/Library/Group Containers/2BUA8C4S2C.com.1password/t/agent.sock"),
            QStringLiteral("/tmp/ssh-fallback.sock"));
        QVERIFY(!onePassword.startsWith(QLatin1Char('~')));
        QVERIFY(onePassword.endsWith(QStringLiteral("/agent.sock")));

        QCOMPARE(quesail::resolveSshAgentSocketPath(QString(), QStringLiteral("/tmp/ssh-fallback.sock")),
                 QStringLiteral("/tmp/ssh-fallback.sock"));
    }

    // AI5: macOS Local Network block, TLS PKIX trust & Oracle unclean shutdown diagnostics
    {
        QVERIFY(quesail::isMacOsLocalNetworkBlockedError(
            QStringLiteral("connect failed: No route to host (errno 65)")));
        QVERIFY(quesail::isTlsCertificateTrustError(
            QStringLiteral("SQL Error [HY000]: PKIX path building failed: SunCertPathBuilderException")));
        QVERIFY(quesail::isOracleUncleanShutdownError(
            QStringLiteral("OracleSQLError(code: uncleanShutdown) ORA-03113 end-of-file on communication channel")));
    }

    // AI6: AWS RDS IAM target validation with automatic hostname region inference
    {
        const auto ok = quesail::validateAwsRdsIamTarget(
            QStringLiteral("mydb.cluster-xyz123.ap-southeast-1.rds.amazonaws.com"),
            5432,
            QStringLiteral("iam_reader"));
        QVERIFY(ok.valid);
        QCOMPARE(ok.inferredRegion, QStringLiteral("ap-southeast-1"));
    }

    // AI7: Dump executable path validator (distinguishes executable vs non-executable / missing)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString binPath = dir.filePath(QStringLiteral("pg_dump_mock"));
        QFile f(binPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("#!/bin/sh\necho ok\n");
        f.close();
        QVERIFY(f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner));

        const auto goodCheck = quesail::validateDumpExecutablePath(binPath);
        QVERIFY(goodCheck.executable);
        QVERIFY(!goodCheck.resolvedPath.isEmpty());
    }

    // AI8: HTTP tunnel stateless CGI session mode check
    {
        QVERIFY(quesail::evaluateHttpTunnelSessionMode(true, false).statelessCompatible);
        const auto txCheck = quesail::evaluateHttpTunnelSessionMode(false, true);
        QVERIFY(!txCheck.statelessCompatible);
        QVERIFY(!txCheck.warning.isEmpty());
    }

    // AI9: Stale tab connection rebinding after cold restart (ID fallback to case-insensitive name)
    {
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("new-uuid-42");
        p.name = QStringLiteral("Production DB2");
        QCOMPARE(quesail::resolveRestoredTabConnectionId(
                     QStringLiteral("stale-uuid-1"), QStringLiteral("production db2"), {p}),
                 QStringLiteral("new-uuid-42"));
    }

    // AI10: Read-only query result editability reason diagnostic
    {
        QVERIFY(quesail::diagnoseQueryResultNotEditableReason(true, true, false, false).isEmpty());
        QVERIFY(quesail::diagnoseQueryResultNotEditableReason(false, false, false, false)
                    .contains(QStringLiteral("single base table")));
        QVERIFY(quesail::diagnoseQueryResultNotEditableReason(true, false, false, false)
                    .contains(QStringLiteral("primary key")));
    }
}

void WorkbenchRegressionTest::testSprintAIBugFixesAndRegressions() {
    // Regression AI1 & AI2: Empty identifiers yield empty SQL safely
    {
        QVERIFY(quesail::formatSqlServerDateTimeKeyPredicate(QString(), QStringLiteral("2026-01-01")).isEmpty());
        QVERIFY(quesail::buildPostgresSequenceSetValueSql(QStringLiteral("public"), QStringLiteral("   "), 1).isEmpty());
    }

    // Regression AI3 & AI4: Port out of range keeps default 22; control chars rejected
    {
        const auto entries = quesail::parseOpenSshConfigText(QStringLiteral("Host badport\n  Port 99999\n"));
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.at(0).port, 22);
        QVERIFY(quesail::resolveSshAgentSocketPath(QStringLiteral("/tmp/sock\n"), QString()).isEmpty());
    }

    // Regression AI5 & AI6: Non-matching errors stay false; custom host without region fails clearly
    {
        QVERIFY(!quesail::isMacOsLocalNetworkBlockedError(QStringLiteral("Access denied for user")));
        QVERIFY(!quesail::isTlsCertificateTrustError(QStringLiteral("Access denied for user")));
        QVERIFY(!quesail::isOracleUncleanShutdownError(QStringLiteral("ORA-00942 table does not exist")));

        const auto missingRegion = quesail::validateAwsRdsIamTarget(
            QStringLiteral("rds.internal.corp"), 5432, QStringLiteral("iam_user"), QString());
        QVERIFY(!missingRegion.valid);
        QVERIFY(!missingRegion.error.isEmpty());
    }

    // Regression AI7 & AI9: Missing dump binary fails cleanly; unknown saved tab yields empty id
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto missingCheck = quesail::validateDumpExecutablePath(dir.filePath(QStringLiteral("missing_pg_dump")));
        QVERIFY(!missingCheck.executable);
        QVERIFY(!missingCheck.error.isEmpty());

        const auto dirCheck = quesail::validateDumpExecutablePath(dir.path());
        QVERIFY(!dirCheck.executable);

        QVERIFY(quesail::resolveRestoredTabConnectionId(
                    QStringLiteral("old-id"), QStringLiteral("missing"), {}).isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintAJFeatures() {
    // AJ1: DDL qualification modes (Unqualified, SchemaOnly, Full)
    {
        quesail::CatalogNode node;
        node.database = QStringLiteral("erp_db");
        node.schema = QStringLiteral("sales");
        node.object = QStringLiteral("orders");
        QCOMPARE(quesail::formatDdlObjectName(quesail::DatabaseKind::PostgreSQL, node,
                                              quesail::DdlQualificationMode::Unqualified),
                 QStringLiteral("\"orders\""));
        QCOMPARE(quesail::formatDdlObjectName(quesail::DatabaseKind::PostgreSQL, node,
                                              quesail::DdlQualificationMode::SchemaOnly),
                 QStringLiteral("\"sales\".\"orders\""));
        QCOMPARE(quesail::formatDdlObjectName(quesail::DatabaseKind::PostgreSQL, node,
                                              quesail::DdlQualificationMode::Full),
                 QStringLiteral("\"erp_db\".\"sales\".\"orders\""));
    }

    // AJ2: Functional / expression index key item formatting
    {
        QCOMPARE(quesail::formatIndexKeyItem(quesail::DatabaseKind::MySQL, QStringLiteral("lower(email)")),
                 QStringLiteral("(lower(email))"));
        QCOMPARE(quesail::formatIndexKeyItem(quesail::DatabaseKind::PostgreSQL, QStringLiteral("created_at desc")),
                 QStringLiteral("\"created_at\" DESC"));
    }

    // AJ3: Bounded header column width considering long column descriptions
    {
        const int narrowWithLongComment = quesail::ui::computeBoundedHeaderColumnWidth(50, 900, 60, true, 64, 320);
        QCOMPARE(narrowWithLongComment, 180);
        const int wideData = quesail::ui::computeBoundedHeaderColumnWidth(50, 900, 260, true, 64, 320);
        QCOMPARE(wideData, 260);
    }

    // AJ4: Dialect safe query cancellation SQL builder
    {
        QCOMPARE(quesail::buildCancelQuerySql(quesail::DatabaseKind::MySQL, QStringLiteral("4215"), true),
                 QStringLiteral("KILL QUERY 4215"));
        QCOMPARE(quesail::buildCancelQuerySql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("9821"), true),
                 QStringLiteral("SELECT pg_cancel_backend(9821)"));
        QCOMPARE(quesail::buildCancelQuerySql(quesail::DatabaseKind::Oracle, QStringLiteral("105, 42"), true),
                 QStringLiteral("ALTER SYSTEM CANCEL SQL '105,42'"));
    }

    // AJ5: Export timeout & empty-output guard
    {
        const auto timeoutChk = quesail::evaluateExportCompletion(true, QString(), 0);
        QVERIFY(!timeoutChk.ok);
        QVERIFY(timeoutChk.shouldDeletePartialFile);

        const auto emptyChk = quesail::evaluateExportCompletion(false, QString(), 0, true);
        QVERIFY(!emptyChk.ok);
        QVERIFY(emptyChk.shouldDeletePartialFile);

        const auto okChk = quesail::evaluateExportCompletion(false, QString(), 2048, true);
        QVERIFY(okChk.ok);
        QVERIFY(!okChk.shouldDeletePartialFile);
    }

    // AJ6: Native CLI missing shared library error diagnosis
    {
        const QString diag = quesail::diagnoseCliSharedLibraryError(
            QStringLiteral("/usr/bin/mysql: error while loading shared libraries: libedit.so.0: cannot open shared object file"));
        QVERIFY(diag.contains(QStringLiteral("libedit.so.0")));
    }

    // AJ7: Client encoding init SQL builder
    {
        QCOMPARE(quesail::buildClientEncodingInitSql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("WIN1252")),
                 QStringLiteral("SET client_encoding TO 'WIN1252'"));
        QCOMPARE(quesail::buildClientEncodingInitSql(quesail::DatabaseKind::MySQL, QStringLiteral("utf8mb4")),
                 QStringLiteral("SET NAMES 'utf8mb4'"));
    }

    // AJ8: ClickHouse Nested(...) flattened column expander
    {
        const auto cols = quesail::expandClickHouseNestedColumn(
            QStringLiteral("events"),
            QStringLiteral("Nested(id UInt64, price Decimal(10, 2), tags Map(String, String))"));
        QCOMPARE(cols.size(), 3);
        QCOMPARE(cols.at(0).fullName, QStringLiteral("events.id"));
        QCOMPARE(cols.at(0).arrayType, QStringLiteral("Array(UInt64)"));
        QCOMPARE(cols.at(1).arrayType, QStringLiteral("Array(Decimal(10, 2))"));
        QCOMPARE(cols.at(2).arrayType, QStringLiteral("Array(Map(String, String))"));
    }

    // AJ9: Millisecond epoch UTC formatting
    {
        QCOMPARE(quesail::formatEpochMillisUtc(1700000000123LL),
                 QStringLiteral("2023-11-14T22:13:20.123Z"));
    }

    // AJ10: Unbounded join performance risk preflight check
    {
        const auto risky = quesail::inspectSelectPerformanceRisk(
            QStringLiteral("SELECT * FROM a JOIN b ON a.id = b.aid"));
        QVERIFY(risky.hasRisk);
        QCOMPARE(risky.code, QStringLiteral("UNBOUNDED_JOIN"));

        const auto safe = quesail::inspectSelectPerformanceRisk(
            QStringLiteral("SELECT * FROM a JOIN b ON a.id = b.aid WHERE a.tenant_id = 7 LIMIT 100"));
        QVERIFY(!safe.hasRisk);
    }
}

void WorkbenchRegressionTest::testSprintAJBugFixesAndRegressions() {
    // Regression AJ1 & AJ4: Empty object / non-numeric injection session IDs return empty safely
    {
        quesail::CatalogNode emptyNode;
        QVERIFY(quesail::formatDdlObjectName(quesail::DatabaseKind::PostgreSQL, emptyNode).isEmpty());
        QVERIFY(quesail::buildCancelQuerySql(quesail::DatabaseKind::MySQL, QStringLiteral("42; DROP TABLE t")).isEmpty());
        QVERIFY(quesail::buildCancelQuerySql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("1 or 1=1")).isEmpty());
    }

    // Regression AJ6 & AJ7: Safe non-matching stderr & invalid encoding chars return empty
    {
        QVERIFY(quesail::diagnoseCliSharedLibraryError(QStringLiteral("normal dump completed")).isEmpty());
        QVERIFY(quesail::buildClientEncodingInitSql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("utf8'; DROP TABLE u;--")).isEmpty());
    }

    // Regression AJ8 & AJ10: Non-Nested ClickHouse types & DML statements stay benign
    {
        QVERIFY(quesail::expandClickHouseNestedColumn(QStringLiteral("arr"), QStringLiteral("Array(String)")).isEmpty());
        QVERIFY(!quesail::inspectSelectPerformanceRisk(QStringLiteral("UPDATE t SET a = 1")).hasRisk);
    }
}

void WorkbenchRegressionTest::testSprintAKFeatures() {
    // AK1: PostgreSQL pg_service.conf parser (excludes password field)
    {
        const QString ini = QStringLiteral(
            "# shared service config\n"
            "[prod_rw]\n"
            "host=pg.internal.net\n"
            "port=5433\n"
            "dbname=billing\n"
            "user=reporter\n"
            "password=ignoreme\n"
            "sslmode=verify-full\n"
            "sslnegotiation=direct\n");
        const auto entries = quesail::parsePgServiceConfigText(ini);
        QCOMPARE(entries.size(), 1);
        QCOMPARE(entries.at(0).serviceName, QStringLiteral("prod_rw"));
        QCOMPARE(entries.at(0).host, QStringLiteral("pg.internal.net"));
        QCOMPARE(entries.at(0).port, 5433);
        QCOMPARE(entries.at(0).dbname, QStringLiteral("billing"));
        QCOMPARE(entries.at(0).user, QStringLiteral("reporter"));
        QCOMPARE(entries.at(0).sslMode, QStringLiteral("verify-full"));
        QCOMPARE(entries.at(0).sslNegotiation, QStringLiteral("direct"));
    }

    // AK2: PG 17+ direct SSL negotiation parameter
    {
        QCOMPARE(quesail::formatPostgresSslNegotiationOption(true, 17),
                 QStringLiteral("sslnegotiation=direct"));
        QCOMPARE(quesail::formatPostgresSslNegotiationOption(true, 16),
                 QStringLiteral("sslnegotiation=postgres"));
    }

    // AK3: Persistent per-table filter history with deduplication
    {
        const QString testKey = QStringLiteral("sprint_ak_test/public.orders");
        const auto cleanup = qScopeGuard([&] { quesail::ui::clearTableFilterHistory(testKey); });
        quesail::ui::recordTableFilterHistory(testKey, QStringLiteral("status = 'open'"), 5);
        quesail::ui::recordTableFilterHistory(testKey, QStringLiteral("total > 100"), 5);
        quesail::ui::recordTableFilterHistory(testKey, QStringLiteral("status = 'open'"), 5);
        const QStringList history = quesail::ui::loadTableFilterHistory(testKey);
        QCOMPARE(history.size(), 2);
        QCOMPARE(history.at(0), QStringLiteral("status = 'open'"));
        QCOMPARE(history.at(1), QStringLiteral("total > 100"));
    }

    // AK4: Typed composite FK jump predicate (UUID cast + partition key)
    {
        const QString whereSql = quesail::buildTypedCompositeFkJumpFilterSql(
            {QStringLiteral("tenant_id"), QStringLiteral("region_day")},
            {QStringLiteral("uuid"), QStringLiteral("integer")},
            {QStringLiteral("550e8400-e29b-41d4-a716-446655440000"), 20261214},
            quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(whereSql,
                 QStringLiteral("\"tenant_id\" = '550e8400-e29b-41d4-a716-446655440000'::uuid AND \"region_day\" = 20261214"));
    }

    // AK5: Partitioned big-table preview query with filter and limit
    {
        quesail::CatalogNode node;
        node.schema = QStringLiteral("analytics");
        node.object = QStringLiteral("events_p2026");
        QCOMPARE(quesail::buildPartitionedTablePreviewSql(
                     quesail::DatabaseKind::PostgreSQL, node, QStringLiteral("tenant_id = 9;"), 50),
                 QStringLiteral("SELECT * FROM \"analytics\".\"events_p2026\" WHERE tenant_id = 9 LIMIT 50"));
        QCOMPARE(quesail::buildPartitionedTablePreviewSql(
                     quesail::DatabaseKind::SQLServer, node, QStringLiteral("tenant_id = 9"), 50),
                 QStringLiteral("SELECT TOP 50 * FROM [analytics].[events_p2026] WHERE tenant_id = 9"));
    }

    // AK6: Iterative bounded WKT geometry nesting depth validator
    {
        const auto ok = quesail::inspectWktGeometryComplexity(
            QStringLiteral("POLYGON((0 0, 10 0, 10 10, 0 10, 0 0))"), 16, 50000);
        QVERIFY(ok.safe);
        QCOMPARE(ok.maxDepth, 2);
        QCOMPARE(ok.coordinatePairs, 5);
    }

    // AK7: Bidirectional table relations summary
    {
        quesail::TableDefinition users;
        users.node.object = QStringLiteral("users");
        quesail::TableDefinition orders;
        orders.node.object = QStringLiteral("orders");
        quesail::TableObject oFk;
        oFk.kind = quesail::TableObjectKind::ForeignKey;
        oFk.name = QStringLiteral("fk_orders_users");
        oFk.columns = {QStringLiteral("user_id")};
        oFk.referenceTable = QStringLiteral("users");
        oFk.referenceColumns = {QStringLiteral("id")};
        orders.objects << oFk;

        quesail::TableDefinition refunds;
        refunds.node.object = QStringLiteral("refunds");
        quesail::TableObject rFk;
        rFk.kind = quesail::TableObjectKind::ForeignKey;
        rFk.name = QStringLiteral("fk_refunds_orders");
        rFk.columns = {QStringLiteral("order_id")};
        rFk.referenceTable = QStringLiteral("orders");
        rFk.referenceColumns = {QStringLiteral("id")};
        refunds.objects << rFk;

        const auto rels = quesail::collectBidirectionalTableRelations({users, orders, refunds}, QStringLiteral("orders"));
        QCOMPARE(rels.size(), 2);
        QVERIFY(rels.at(0).outgoing);
        QCOMPARE(rels.at(0).targetTable, QStringLiteral("users"));
        QVERIFY(!rels.at(1).outgoing);
        QCOMPARE(rels.at(1).sourceTable, QStringLiteral("refunds"));
    }

    // AK8: View ORDER BY top-level detection
    {
        QVERIFY(quesail::viewDefinitionHasTopLevelOrderBy(
            QStringLiteral("CREATE VIEW v_recent AS SELECT id, created_at FROM logs ORDER BY created_at DESC")));
        QVERIFY(!quesail::viewDefinitionHasTopLevelOrderBy(
            QStringLiteral("CREATE VIEW v_ranked AS SELECT ROW_NUMBER() OVER (ORDER BY id) AS rn FROM logs")));
    }

    // AK9: Stale session reconnect-before-retry classification
    {
        QVERIFY(quesail::requiresSessionReconnectBeforeRetry(
            QStringLiteral("FATAL: terminating connection due to administrator command")));
        QVERIFY(quesail::requiresSessionReconnectBeforeRetry(
            QStringLiteral("ERROR 2006 (HY000): MySQL server has gone away")));
    }

    // AK10: Imported connection credential-source normalizer
    {
        quesail::ConnectionProfile imported;
        imported.driver = quesail::DatabaseKind::PostgreSQL;
        imported.credentialSource = quesail::CredentialSource::Prompt;
        quesail::normalizeImportedConnectionForSecretStorage(imported, true);
        QVERIFY(!imported.id.isEmpty());
        QVERIFY(imported.savePassword);
        QCOMPARE(imported.credentialSource, quesail::CredentialSource::SystemStore);
    }
}

void WorkbenchRegressionTest::testSprintAKBugFixesAndRegressions() {
    // Regression AK5: Embedded semicolon in filter string is rejected
    {
        quesail::CatalogNode node;
        node.object = QStringLiteral("orders");
        QVERIFY(quesail::buildPartitionedTablePreviewSql(
                    quesail::DatabaseKind::PostgreSQL, node, QStringLiteral("1=1; DROP TABLE orders"), 100)
                    .isEmpty());
    }

    // Regression AK6: Deep nesting or unbalanced WKT parens fail safely without recursion
    {
        const QString deepWkt = QString(32, QLatin1Char('(')) + QStringLiteral("0 0") + QString(32, QLatin1Char(')'));
        const auto deepChk = quesail::inspectWktGeometryComplexity(deepWkt, 16, 1000);
        QVERIFY(!deepChk.safe);
        QVERIFY(!deepChk.error.isEmpty());

        QVERIFY(!quesail::inspectWktGeometryComplexity(QStringLiteral("POINT((0 0)")).safe);
    }

    // Regression AK9 & AK10: Permission error doesn't trigger reconnect; SQLite stays Passwordless
    {
        QVERIFY(!quesail::requiresSessionReconnectBeforeRetry(QStringLiteral("ERROR: permission denied for table users")));

        quesail::ConnectionProfile sqlite;
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.password = QStringLiteral("should_clear");
        quesail::normalizeImportedConnectionForSecretStorage(sqlite, true);
        QVERIFY(sqlite.password.isEmpty());
        QVERIFY(!sqlite.savePassword);
        QCOMPARE(sqlite.credentialSource, quesail::CredentialSource::Passwordless);
    }
}

void WorkbenchRegressionTest::testSprintALFeatures() {
    // AL1: Image BLOB MIME type detection including WebP & AVIF
    {
        QByteArray webp;
        webp.append("RIFF", 4);
        webp.append("\x24\x00\x00\x00", 4);
        webp.append("WEBP", 4);
        QCOMPARE(quesail::detectBlobImageMimeType(webp), QStringLiteral("image/webp"));

        QByteArray avif = QByteArray::fromHex("00000018") + QByteArray("ftypavif");
        QCOMPARE(quesail::detectBlobImageMimeType(avif), QStringLiteral("image/avif"));
    }

    // AL2: Session manager auto-refresh pause guard on disconnect / repeated errors
    {
        QVERIFY(quesail::shouldPauseMonitorAutoRefresh(false, QString(), 0));
        QVERIFY(quesail::shouldPauseMonitorAutoRefresh(true, QStringLiteral("connection is closed"), 1));
        QVERIFY(quesail::shouldPauseMonitorAutoRefresh(true, QStringLiteral("timeout"), 3, 3));
        QVERIFY(!quesail::shouldPauseMonitorAutoRefresh(true, QString(), 0, 3));
    }

    // AL3: Constraint ENABLE/DISABLE DDL generator
    {
        quesail::CatalogNode node;
        node.schema = QStringLiteral("dbo");
        node.object = QStringLiteral("orders");
        QCOMPARE(quesail::buildToggleConstraintSql(
                     quesail::DatabaseKind::SQLServer, node, QStringLiteral("chk_positive"),
                     quesail::TableObjectKind::Check, false),
                 QStringLiteral("ALTER TABLE [dbo].[orders] NOCHECK CONSTRAINT [chk_positive];"));
        QCOMPARE(quesail::buildToggleConstraintSql(
                     quesail::DatabaseKind::MySQL, node, QStringLiteral("chk_positive"),
                     quesail::TableObjectKind::Check, true),
                 QStringLiteral("ALTER TABLE `dbo`.`orders` ALTER CHECK `chk_positive` ENFORCED;"));
        QCOMPARE(quesail::buildToggleConstraintSql(
                     quesail::DatabaseKind::Oracle, node, QStringLiteral("FK_USER"),
                     quesail::TableObjectKind::ForeignKey, false),
                 QStringLiteral("ALTER TABLE \"dbo\".\"orders\" DISABLE CONSTRAINT \"FK_USER\";"));
    }

    // AL4: Long SQL NOTICE wrapping preserves text instead of dropping/blanking
    {
        const QString longNotice = QString(210, QLatin1Char('N'));
        const QStringList lines = quesail::splitAndWrapServerNoticeLines(longNotice, 100, 50);
        QCOMPARE(lines.size(), 3);
        QCOMPARE(lines.join(QString()), longNotice);
    }

    // AL5: Ubuntu / Java PKIX certification path error match
    {
        QVERIFY(quesail::isTlsCertificateTrustError(
            QStringLiteral("PKIX path building failed: unable to find valid certification path to requested target")));
    }

    // AL6: Selection Markdown table formatter preserves column headers and escapes pipes
    {
        const QString md = quesail::formatSelectionAsMarkdownTable(
            {QStringLiteral("id"), QStringLiteral("title")},
            {{QStringLiteral("1"), QStringLiteral("a|b")}},
            true);
        QVERIFY(md.startsWith(QStringLiteral("| id | title |")));
        QVERIFY(md.contains(QStringLiteral("| --- | --- |")));
        QVERIFY(md.contains(QStringLiteral("| 1 | a\\|b |")));
    }

    // AL7: JSON export cell unwrapper turns JSON text into native JSON object/array
    {
        const QJsonValue objVal = quesail::exportJsonCellValue(
            QVariant(QStringLiteral("{\"k\":123}")), QStringLiteral("JSONB"), true);
        QVERIFY(objVal.isObject());
        QCOMPARE(objVal.toObject().value(QStringLiteral("k")).toInt(), 123);
    }

    // AL8: DuckDB / SQLite embedded file idle auto-disconnect defaults
    {
        QCOMPARE(quesail::recommendedIdleDisconnectSeconds(quesail::DatabaseKind::DuckDb), 120);
        QCOMPARE(quesail::recommendedIdleDisconnectSeconds(quesail::DatabaseKind::PostgreSQL), 0);
        QCOMPARE(quesail::recommendedIdleDisconnectSeconds(quesail::DatabaseKind::PostgreSQL, 600), 600);
    }

    // AL9: SSH tunnel loopback normalization
    {
        QCOMPARE(quesail::normalizeSshTunnelTargetHost(QStringLiteral("localhost"), true),
                 QStringLiteral("127.0.0.1"));
        QCOMPARE(quesail::normalizeSshTunnelTargetHost(QStringLiteral("::1"), true),
                 QStringLiteral("127.0.0.1"));
        QCOMPARE(quesail::normalizeSshTunnelTargetHost(QStringLiteral("10.0.0.5"), true),
                 QStringLiteral("10.0.0.5"));
    }

    // AL10: ClickHouse active-parts row count query in buildFastRowCountQuerySql
    {
        quesail::CatalogNode chNode;
        chNode.database = QStringLiteral("logs");
        chNode.object = QStringLiteral("requests");
        const auto ch = quesail::buildFastRowCountQuerySql(quesail::DatabaseKind::ClickHouse, chNode);
        QVERIFY(!ch.approximate);
        QVERIFY(ch.sql.contains(QStringLiteral("system.parts")));
        QVERIFY(ch.sql.contains(QStringLiteral("active = 1")));
    }
}

void WorkbenchRegressionTest::testSprintALBugFixesAndRegressions() {
    // Regression AL1 & AL3: Random bytes return empty MIME; PG disable returns empty (unsupported safely)
    {
        QVERIFY(quesail::detectBlobImageMimeType(QByteArray("plain text")).isEmpty());
        quesail::CatalogNode pg;
        pg.object = QStringLiteral("users");
        QVERIFY(quesail::buildToggleConstraintSql(
                    quesail::DatabaseKind::PostgreSQL, pg, QStringLiteral("chk_age"),
                    quesail::TableObjectKind::Check, false)
                    .isEmpty());
    }

    // Regression AL6 & AL7: Empty markdown selection returns empty; invalid JSON stays string
    {
        QVERIFY(quesail::formatSelectionAsMarkdownTable({}, {}).isEmpty());
        const QJsonValue broken = quesail::exportJsonCellValue(
            QVariant(QStringLiteral("{not json")), QStringLiteral("JSON"), true);
        QVERIFY(broken.isString());
        QCOMPARE(broken.toString(), QStringLiteral("{not json"));
    }
}

void WorkbenchRegressionTest::testSprintAMFeatures() {
    // AM1: Oracle RAW(16) GUID formatting (standard big-endian vs mixed-endian)
    {
        const QByteArray raw = QByteArray::fromHex("00112233445566778899AABBCCDDEEFF");
        const auto stdGuid = quesail::formatRaw16AsGuid(raw, quesail::RawGuidByteOrder::StandardBigEndian, false);
        QVERIFY(stdGuid.has_value());
        QCOMPARE(*stdGuid, QStringLiteral("00112233-4455-6677-8899-aabbccddeeff"));

        const auto dotNetGuid = quesail::formatRaw16AsGuid(raw, quesail::RawGuidByteOrder::DotNetMixedEndian, true);
        QVERIFY(dotNetGuid.has_value());
        QCOMPARE(*dotNetGuid, QStringLiteral("33221100-5544-7766-8899-AABBCCDDEEFF"));
    }

    // AM2: Azure SQL username normalization & Error 40532 detection
    {
        QCOMPARE(quesail::normalizeAzureSqlLoginUser(
                     QStringLiteral("myorg.database.windows.net"), QStringLiteral("dbadmin")),
                 QStringLiteral("dbadmin@myorg"));
        QCOMPARE(quesail::normalizeAzureSqlLoginUser(
                     QStringLiteral("myorg.database.windows.net"), QStringLiteral("dbadmin@myorg")),
                 QStringLiteral("dbadmin@myorg"));
        QVERIFY(quesail::isAzureSqlServerNameMismatchError(
            QStringLiteral("Msg 40532, Level 20: Cannot open server \"database.windows.net\" requested by the login.")));
    }

    // AM3: Partitioned table child grouping classifier
    {
        const QStringList allTables{
            QStringLiteral("events"),
            QStringLiteral("events_2026_01"),
            QStringLiteral("events_default"),
            QStringLiteral("user_p1"), // standalone table (no "user" parent!)
            QStringLiteral("users")
        };
        const auto grouped = quesail::groupPartitionedTables(allTables);
        QVERIFY(grouped.topLevelTables.contains(QStringLiteral("events")));
        QVERIFY(grouped.topLevelTables.contains(QStringLiteral("user_p1")));
        QVERIFY(grouped.topLevelTables.contains(QStringLiteral("users")));
        QCOMPARE(grouped.partitionsByParent.value(QStringLiteral("events")),
                 (QStringList{QStringLiteral("events_2026_01"), QStringLiteral("events_default")}));
    }

    // AM4: Content-hash exact dirty-state tracking
    {
        const QString orig = QStringLiteral("SELECT 1;\n");
        const QByteArray baseline = quesail::computeScriptContentHash(orig);
        QVERIFY(!quesail::isScriptContentModified(baseline, orig));
        QVERIFY(quesail::isScriptContentModified(baseline, QStringLiteral("SELECT 2;\n")));
        QVERIFY(!quesail::isScriptContentModified(baseline, orig));
    }

    // AM5: JSON colon-path vs SQL named bind parameter extraction
    {
        const QString snowflakeSql = QStringLiteral(
            "SELECT try_parse_json(payload):user:id, val::varchar FROM t "
            "WHERE tenant_id = :tenantId AND region = :regionName AND tag = ':ignored'");
        const QStringList params = quesail::extractNamedBindParameters(quesail::DatabaseKind::Snowflake, snowflakeSql);
        QCOMPARE(params, (QStringList{QStringLiteral("tenantId"), QStringLiteral("regionName")}));
    }

    // AM6: Multi-encoding text export converter
    {
        const QByteArray bomUtf8 = quesail::encodeExportText(QStringLiteral("id,name"), QStringLiteral("UTF-8-BOM"));
        QVERIFY(bomUtf8.startsWith(QByteArray::fromHex("EFBBBF")));
        QCOMPARE(bomUtf8.mid(3), QByteArray("id,name"));

        const QByteArray u16le = quesail::encodeExportText(QStringLiteral("AB"), QStringLiteral("UTF-16LE"), true);
        QCOMPARE(u16le, QByteArray::fromHex("FFFE41004200"));
    }

    // AM7: Redis Cluster loopback NAT host remap & ElastiCache safe SCAN command
    {
        QCOMPARE(quesail::remapRedisClusterRedirectHost(
                     QStringLiteral("127.0.0.1"), QStringLiteral("cache.prod.internal")),
                 QStringLiteral("cache.prod.internal"));
        QCOMPARE(quesail::remapRedisClusterRedirectHost(
                     QStringLiteral("10.0.1.9"), QStringLiteral("cache.prod.internal")),
                 QStringLiteral("10.0.1.9"));

        const QStringList scanCmd = quesail::buildRedisSafeScanCommand(
            QByteArrayLiteral("42"), QStringLiteral("session:*"), 300);
        QCOMPARE(scanCmd, (QStringList{QStringLiteral("SCAN"), QStringLiteral("42"),
                                       QStringLiteral("MATCH"), QStringLiteral("session:*"),
                                       QStringLiteral("COUNT"), QStringLiteral("300")}));
    }

    // AM8: Result column header deduplication preserving __ underscores
    {
        const QStringList raw{
            QStringLiteral("a__b__c"), QStringLiteral("id"), QStringLiteral("ID"), QString()
        };
        QCOMPARE(quesail::deduplicateResultColumnNames(raw),
                 (QStringList{QStringLiteral("a__b__c"), QStringLiteral("id"),
                              QStringLiteral("ID (2)"), QStringLiteral("column_4")}));
    }

    // AM9: Windows NTLM DOMAIN\\user & UPN splitting + untrusted domain error detection
    {
        const auto domUser = quesail::splitWindowsDomainUser(QStringLiteral("CORP\\alice"));
        QCOMPARE(domUser.domain, QStringLiteral("CORP"));
        QCOMPARE(domUser.username, QStringLiteral("alice"));

        const auto upnUser = quesail::splitWindowsDomainUser(QStringLiteral("alice@corp.local"));
        QCOMPARE(upnUser.domain, QStringLiteral("corp.local"));
        QCOMPARE(upnUser.username, QStringLiteral("alice"));

        QVERIFY(quesail::isSqlServerUntrustedDomainError(
            QStringLiteral("Login failed. The login is from an untrusted domain and cannot be used with Integrated authentication.")));
    }

    // AM10: Column sort default toggle & bounded spatial cell preview
    {
        QCOMPARE(quesail::ui::nextGridColumnSortOrder(-1, Qt::AscendingOrder, 2, Qt::DescendingOrder),
                 Qt::DescendingOrder);
        QCOMPARE(quesail::ui::nextGridColumnSortOrder(2, Qt::DescendingOrder, 2, Qt::DescendingOrder),
                 Qt::AscendingOrder);

        const QString giantWkt = QStringLiteral("MULTIPOLYGON(((") + QString(300, QLatin1Char('1')) + QStringLiteral(")))");
        const QString preview = quesail::formatBoundedSpatialCellPreview(giantWkt, 40);
        QVERIFY(preview.contains(QStringLiteral("... (")));
        QVERIFY(preview.size() < giantWkt.size());
    }
}

void WorkbenchRegressionTest::testSprintAMBugFixesAndRegressions() {
    // Regression AM1 & AM2: Wrong RAW size returns nullopt; non-Azure host unchanged
    {
        QVERIFY(!quesail::formatRaw16AsGuid(QByteArray::fromHex("AABB")).has_value());
        QCOMPARE(quesail::normalizeAzureSqlLoginUser(QStringLiteral("10.0.0.5"), QStringLiteral("sa")),
                 QStringLiteral("sa"));
    }

    // Regression AM4 & AM5: Empty baseline & MySQL := assignment never confuse bind params
    {
        QVERIFY(!quesail::isScriptContentModified(QByteArray(), QString()));
        QVERIFY(quesail::isScriptContentModified(QByteArray(), QStringLiteral("SELECT 1")));
        QVERIFY(quesail::extractNamedBindParameters(
                    quesail::DatabaseKind::MySQL, QStringLiteral("SET @x := 1; SELECT @x;"))
                    .isEmpty());
    }

    // Regression AM7 & AM9: Bounds enforced on SCAN COUNT; empty domain user stays empty
    {
        const QStringList minScan = quesail::buildRedisSafeScanCommand(QByteArray(), QString(), 1);
        QCOMPARE(minScan.last(), QStringLiteral("10"));
        const auto emptyWin = quesail::splitWindowsDomainUser(QStringLiteral("   "));
        QVERIFY(emptyWin.domain.isEmpty());
        QVERIFY(emptyWin.username.isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintANFeatures() {
    // AN1: Long ENUM/SET allowed-values parser & bounded type preview
    {
        const QString enumType = QStringLiteral("ENUM('pending','paid','shipped','cancelled','refunded','disputed')");
        QCOMPARE(quesail::parseEnumOrSetColumnValues(enumType).size(), 6);
        const QString preview = quesail::formatBoundedEnumTypePreview(enumType, 3, 120);
        QVERIFY(preview.contains(QStringLiteral("+3 more")));
    }

    // AN2: Post-import PostgreSQL sequence resync SQL
    {
        const QString resyncSql = quesail::buildPostgresPostImportSequenceResyncSql(
            QStringLiteral("billing"), QStringLiteral("invoices"), QStringLiteral("id"));
        QVERIFY(resyncSql.contains(QStringLiteral("pg_get_serial_sequence('\"billing\".\"invoices\"', 'id')")));
        QVERIFY(resyncSql.contains(QStringLiteral("MAX(\"id\")")));
    }

    // AN3: Export/import cell value transformer
    {
        QCOMPARE(quesail::applyExportCellTransform(
                     QStringLiteral("alice@example.com"),
                     {quesail::CellTransformKind::MaskEmail, {}, {}}),
                 QStringLiteral("a***@example.com"));
        QCOMPARE(quesail::applyExportCellTransform(
                     QStringLiteral("  hello "),
                     {quesail::CellTransformKind::Trim, {}, {}}),
                 QStringLiteral("hello"));
    }

    // AN4: Db2 z/OS non-retryable security service diagnostic
    {
        const auto hint = quesail::diagnoseDb2SecurityServiceError(
            QStringLiteral("SQLCODE=-4214: Connection authorization failure: local security service non-retryable error"));
        QVERIFY(hint.nonRetryable);
        QVERIFY(!hint.suggestedSecurityMechanism.isEmpty());
        QVERIFY(!hint.remediation.isEmpty());
    }

    // AN5: Structured JSON pretty preview & serialized array parser
    {
        bool truncated = false;
        const QString jsonPreview = quesail::formatInlineJsonPreview(QStringLiteral("{\"a\":1,\"b\":[2,3]}"), 4096, &truncated);
        QVERIFY(!truncated);
        QVERIFY(jsonPreview.contains(QLatin1Char('\n')));
        QVERIFY(jsonPreview.contains(QStringLiteral("\"a\": 1")));

        const auto pgArr = quesail::parseSerializedArrayPreview(QStringLiteral("{alpha,\"beta,gamma\",NULL}"));
        QVERIFY(pgArr.has_value());
        QCOMPARE(*pgArr, (QStringList{QStringLiteral("alpha"), QStringLiteral("beta,gamma"), QStringLiteral("NULL")}));

        const auto phpArr = quesail::parseSerializedArrayPreview(
            QStringLiteral("a:2:{i:0;s:3:\"foo\";i:1;i:42;}"));
        QVERIFY(phpArr.has_value());
        QCOMPARE(*phpArr, (QStringList{QStringLiteral("foo"), QStringLiteral("42")}));
    }

    // AN6: Query split orientation persistence
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgPath = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings saved;
        saved.querySplitLayout = QStringLiteral("horizontal");
        saveApplicationSettings(cfgPath, saved);
        const ApplicationSettings loaded = loadApplicationSettings(cfgPath);
        QCOMPARE(loaded.querySplitLayout, QStringLiteral("horizontal"));
    }

    // AN7: SQL Server integrated pass-through auth detection
    {
        quesail::ConnectionProfile mssql;
        mssql.driver = quesail::DatabaseKind::SQLServer;
        mssql.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::WindowsIntegrated;
        QString hint;
        QVERIFY(quesail::allowsPasswordlessIntegratedAuth(mssql, &hint));
        QVERIFY(!hint.isEmpty());
    }

    // AN8: Row edit suggestions ranking prefix matches ahead of substring matches
    {
        const QStringList suggestions = quesail::buildRowEditSuggestions(
            QStringLiteral("ENUM('open','closed','reopen')"),
            {QStringLiteral("open"), QStringLiteral("pending_open")},
            QStringLiteral("op"),
            10);
        QVERIFY(!suggestions.isEmpty());
        QCOMPARE(suggestions.at(0), QStringLiteral("open"));
        QVERIFY(suggestions.contains(QStringLiteral("reopen")));
    }

    // AN9: Recent script files LRU & filter
    {
        QStringList recent = quesail::updateRecentScriptFiles(
            {QStringLiteral("/sql/init.sql"), QStringLiteral("/sql/report.sql")},
            QStringLiteral("/sql/report.sql"),
            10);
        QCOMPARE(recent.at(0), QStringLiteral("/sql/report.sql"));
        QCOMPARE(recent.size(), 2);
        QCOMPARE(quesail::filterRecentScriptFiles(recent, QStringLiteral("rep")),
                 QStringList{QStringLiteral("/sql/report.sql")});
    }

    // AN10: Closable query tab policy & step column reorder
    {
        QVERIFY(quesail::ui::canCloseWorkspaceTabAt(0, 1, true));
        QVERIFY(!quesail::ui::canCloseWorkspaceTabAt(0, 1, false));

        quesail::TableColumn c1, c2, c3;
        c1.name = QStringLiteral("id");
        c2.name = QStringLiteral("name");
        c3.name = QStringLiteral("email");
        QVector<quesail::TableColumn> cols{c1, c2, c3};
        QVERIFY(quesail::moveTableColumnByOffset(cols, 2, -1));
        QCOMPARE(cols.at(1).name, QStringLiteral("email"));
        QCOMPARE(cols.at(2).name, QStringLiteral("name"));
    }
}

void WorkbenchRegressionTest::testSprintANBugFixesAndRegressions() {
    // Regression AN1 & AN2: Non-enum types & empty table return safely
    {
        QVERIFY(quesail::parseEnumOrSetColumnValues(QStringLiteral("VARCHAR(64)")).isEmpty());
        QVERIFY(quesail::buildPostgresPostImportSequenceResyncSql(QStringLiteral("public"), QString(), QStringLiteral("id")).isEmpty());
    }

    // Regression AN4 & AN5: Unrecognized error & invalid JSON/array return empty/nullopt
    {
        QVERIFY(!quesail::diagnoseDb2SecurityServiceError(QStringLiteral("Timeout expired")).nonRetryable);
        QVERIFY(quesail::formatInlineJsonPreview(QStringLiteral("plain text")).isEmpty());
        QVERIFY(!quesail::parseSerializedArrayPreview(QStringLiteral("hello world")).has_value());
    }

    // Regression AN7 & AN10: Non-MSSQL auth returns false; out-of-bounds reorder returns false
    {
        quesail::ConnectionProfile pg;
        pg.driver = quesail::DatabaseKind::PostgreSQL;
        QVERIFY(!quesail::allowsPasswordlessIntegratedAuth(pg));

        QVector<quesail::TableColumn> cols;
        QVERIFY(!quesail::moveTableColumnByOffset(cols, 0, 1));
        QVERIFY(!quesail::ui::canCloseWorkspaceTabAt(2, 2, true));
    }
}

void WorkbenchRegressionTest::testSprintAOFeatures() {
    // AO1: MySQL mysql_clear_password TLS/SSH transport guard
    {
        quesail::ConnectionProfile tlsMysql;
        tlsMysql.driver = quesail::DatabaseKind::MySQL;
        tlsMysql.tls = true;
        QVERIFY(quesail::validateMysqlCleartextAuth(tlsMysql, true).allowed);

        quesail::ConnectionProfile sshMysql;
        sshMysql.driver = quesail::DatabaseKind::MySQL;
        sshMysql.tls = false;
        sshMysql.ssh.enabled = true;
        QVERIFY(quesail::validateMysqlCleartextAuth(sshMysql, true).allowed);
    }

    // AO2: Exact 64-bit integer display formatting (avoids 53-bit float rounding)
    {
        const qint64 snowflakeId = 9007199254740993LL;
        QCOMPARE(quesail::formatExactGridIntegerOrDecimal(QVariant(snowflakeId)),
                 QStringLiteral("9007199254740993"));
        QCOMPARE(quesail::formatExactGridIntegerOrDecimal(QVariant(static_cast<quint64>(18446744073709551615ULL))),
                 QStringLiteral("18446744073709551615"));
    }

    // AO3: MySQL SHOW INDEX Non_unique flag interpretation (0 => UNIQUE)
    {
        QVERIFY(quesail::isMysqlIndexUniqueFromNonUniqueFlag(QVariant(0)));
        QVERIFY(quesail::isMysqlIndexUniqueFromNonUniqueFlag(QVariant(QStringLiteral("0"))));
        QVERIFY(!quesail::isMysqlIndexUniqueFromNonUniqueFlag(QVariant(1)));
        QVERIFY(!quesail::isMysqlIndexUniqueFromNonUniqueFlag(QVariant(QStringLiteral("1"))));
    }

    // AO4: Index DDL honoring Unqualified / SchemaOnly / Full qualification mode
    {
        quesail::CatalogNode node;
        node.database = QStringLiteral("app_db");
        node.schema = QStringLiteral("public");
        node.object = QStringLiteral("users");
        QCOMPARE(quesail::buildCreateIndexDdl(
                     quesail::DatabaseKind::PostgreSQL, node, QStringLiteral("idx_users_email"),
                     {QStringLiteral("lower(email)")}, true, quesail::DdlQualificationMode::Unqualified),
                 QStringLiteral("CREATE UNIQUE INDEX \"idx_users_email\" ON \"users\" (lower(email));"));
        QCOMPARE(quesail::buildCreateIndexDdl(
                     quesail::DatabaseKind::PostgreSQL, node, QStringLiteral("idx_users_id"),
                     {QStringLiteral("id desc")}, false, quesail::DdlQualificationMode::SchemaOnly),
                 QStringLiteral("CREATE INDEX \"idx_users_id\" ON \"public\".\"users\" (\"id\" DESC);"));
    }

    // AO5: Multi-result empty tab filter & auto-show server output panel policy
    {
        quesail::QueryResult emptyDdl;
        QVERIFY(!quesail::shouldOpenResultGridTab(emptyDdl, false));
        quesail::QueryResult tabular;
        tabular.columns << QStringLiteral("id");
        QVERIFY(quesail::shouldOpenResultGridTab(tabular, false));

        QVERIFY(quesail::shouldAutoShowServerOutputPanel({QStringLiteral("NOTICE: row count = 4")}, false));
        QVERIFY(!quesail::shouldAutoShowServerOutputPanel({QStringLiteral("NOTICE: x")}, true));
    }

    // AO6: Multi-value FK navigation IN predicate
    {
        QCOMPARE(quesail::buildMultiValueFkInPredicate(
                     QStringLiteral("tag_id"), {QStringLiteral("10"), QStringLiteral("20"), QStringLiteral("10")},
                     quesail::DatabaseKind::PostgreSQL, true),
                 QStringLiteral("\"tag_id\" IN (10, 20)"));
        QCOMPARE(quesail::buildMultiValueFkInPredicate(
                     QStringLiteral("tag_id"), {QStringLiteral("only_one")},
                     quesail::DatabaseKind::MySQL, false),
                 QStringLiteral("`tag_id` = 'only_one'"));
    }

    // AO7: Navigator filter auto-expand safety budget
    {
        const auto small = quesail::evaluateNavigatorFilterAutoExpand(QStringLiteral("order"), 18, 250);
        QVERIFY(small.shouldAutoExpand);
        QCOMPARE(small.maxNodesToExpand, 18);

        const auto huge = quesail::evaluateNavigatorFilterAutoExpand(QStringLiteral("a"), 5000, 250);
        QVERIFY(!huge.shouldAutoExpand);
        QCOMPARE(huge.maxNodesToExpand, 250);
    }

    // AO8: DuckDB session working directory SQL
    {
        QCOMPARE(quesail::buildDuckDbSearchPathSql(QStringLiteral("/data/lake's/csv")),
                 QStringLiteral("SET file_search_path = '/data/lake''s/csv';"));
    }

    // AO9: Redis TLS SNI & ElastiCache detection
    {
        const auto aws = quesail::resolveRedisTlsEndpoint(
            QStringLiteral("clustercfg.prod.abc123.use1.cache.amazonaws.com"), false);
        QVERIFY(aws.useTls);
        QVERIFY(aws.requiresServerNameIndication);
        QCOMPARE(aws.sniHost, QStringLiteral("clustercfg.prod.abc123.use1.cache.amazonaws.com"));
    }

    // AO10: SSH-tunneled dump/restore CLI endpoint resolver
    {
        quesail::ConnectionProfile prof;
        prof.host = QStringLiteral("10.0.2.55");
        prof.port = 3306;
        prof.ssh.enabled = true;
        const auto ep = quesail::resolveDumpRestoreEndpoint(prof, QStringLiteral("localhost"), 49152);
        QVERIFY(ep.viaTunnel);
        QCOMPARE(ep.host, QStringLiteral("127.0.0.1"));
        QCOMPARE(ep.port, 49152);
    }
}

void WorkbenchRegressionTest::testSprintAOBugFixesAndRegressions() {
    // Regression AO1: Plaintext MySQL cleartext auth rejected without TLS/SSH
    {
        quesail::ConnectionProfile insecure;
        insecure.driver = quesail::DatabaseKind::MySQL;
        insecure.tls = false;
        insecure.ssh.enabled = false;
        const auto chk = quesail::validateMysqlCleartextAuth(insecure, true);
        QVERIFY(!chk.allowed);
        QVERIFY(!chk.warning.isEmpty());
    }

    // Regression AO2 & AO3: Null variants format cleanly and return non-unique safely
    {
        QVERIFY(quesail::formatExactGridIntegerOrDecimal(QVariant()).isEmpty());
        QVERIFY(!quesail::isMysqlIndexUniqueFromNonUniqueFlag(QVariant()));
    }

    // Regression AO7, AO8, AO9: Empty queries, control chars & bare IP without SNI override stay safe
    {
        QVERIFY(!quesail::evaluateNavigatorFilterAutoExpand(QStringLiteral("  "), 5).shouldAutoExpand);
        QVERIFY(quesail::buildDuckDbSearchPathSql(QStringLiteral("/tmp/bad\npath")).isEmpty());
        const auto ipRedis = quesail::resolveRedisTlsEndpoint(QStringLiteral("127.0.0.1"), true);
        QVERIFY(ipRedis.sniHost.isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintAPFeatures() {
    // AP1: Data editor SQL expression literal formatter
    {
        QCOMPARE(quesail::formatDataEditCellRhsSql(
                     quesail::DatabaseKind::MySQL, {QStringLiteral("NOW()"), true}),
                 QStringLiteral("NOW()"));
        QCOMPARE(quesail::formatDataEditCellRhsSql(
                     quesail::DatabaseKind::MySQL, {QStringLiteral("O'Reilly"), false}),
                 QStringLiteral("'O''Reilly'"));
        QCOMPARE(quesail::formatDataEditCellRhsSql(
                     quesail::DatabaseKind::PostgreSQL, {QVariant(), false}),
                 QStringLiteral("NULL"));
    }

    // AP2: Oracle CASE WHEN functional index preservation
    {
        const QString expr = QStringLiteral("CASE WHEN status = 'ACTIVE' THEN user_id ELSE NULL END");
        QVERIFY(quesail::isFunctionalIndexExpression(expr));
        QCOMPARE(quesail::formatIndexKeyItem(quesail::DatabaseKind::Oracle, expr), expr);
    }

    // AP3: ClickHouse Map(K, V) ordered key-value preview
    {
        const QString rendered = quesail::formatClickHouseMapPreview({
            {QStringLiteral("env"), QStringLiteral("prod")},
            {QStringLiteral("tier"), QStringLiteral("web's")}
        });
        QCOMPARE(rendered, QStringLiteral("{'env':'prod', 'tier':'web\\'s'}"));
    }

    // AP4: SQL INSERT skipping NULL columns
    {
        const QString sql = quesail::buildSqlInsertRowSkippingNulls(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("\"public\".\"users\""),
            {QStringLiteral("id"), QStringLiteral("nickname"), QStringLiteral("email")},
            {42, QVariant(), QStringLiteral("a@b.com")},
            true);
        QCOMPARE(sql, QStringLiteral("INSERT INTO \"public\".\"users\" (\"id\", \"email\") VALUES (42, E'a@b.com');"));
    }

    // AP5: Table partition data preview SQL
    {
        quesail::CatalogNode node;
        node.schema = QStringLiteral("logs");
        node.object = QStringLiteral("events");
        QCOMPARE(quesail::buildTablePartitionDataQuerySql(
                     quesail::DatabaseKind::MySQL, node, QStringLiteral("p2026_12"), 50),
                 QStringLiteral("SELECT * FROM `logs`.`events` PARTITION (`p2026_12`) LIMIT 50"));
        QCOMPARE(quesail::buildTablePartitionDataQuerySql(
                     quesail::DatabaseKind::PostgreSQL, node, QStringLiteral("events_2026_12"), 50),
                 QStringLiteral("SELECT * FROM \"logs\".\"events_2026_12\" LIMIT 50"));
    }

    // AP6: Trino EXPLAIN ANALYZE DML/query summary parser
    {
        const QString plan = QStringLiteral(
            "Fragment 0 [SINGLE]\n"
            "  Output: 1200 rows\n"
            "  CPU: 1.42s, Wall: 2.15s\n"
            "Fragment 1 [SOURCE]\n");
        const auto parsed = quesail::parseTrinoExplainAnalyzeSummary(plan);
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.fragmentCount, QStringLiteral("2"));
        QCOMPARE(parsed.cpuTime, QStringLiteral("1.42s"));
        QCOMPARE(parsed.wallTime, QStringLiteral("2.15s"));
        QCOMPARE(parsed.outputRows, QStringLiteral("1200 rows"));
    }

    // AP7: Table last-modified metadata SQL builder
    {
        quesail::CatalogNode pgNode;
        pgNode.schema = QStringLiteral("app");
        pgNode.object = QStringLiteral("orders");
        QVERIFY(quesail::buildTableLastModifiedQuerySql(quesail::DatabaseKind::PostgreSQL, pgNode)
                    .contains(QStringLiteral("pg_stat_user_tables")));
        QVERIFY(quesail::buildTableLastModifiedQuerySql(quesail::DatabaseKind::MySQL, pgNode)
                    .contains(QStringLiteral("UPDATE_TIME")));
    }

    // AP8: JDBC META-INF/services/java.sql.Driver class manifest parser
    {
        const QByteArray manifest =
            "# JDBC drivers\n"
            "org.postgresql.Driver\n"
            "com.mysql.cj.jdbc.Driver # trailing note\n"
            "org.postgresql.Driver\n"
            "not-a-valid-class\n";
        QCOMPARE(quesail::parseJdbcDriverServiceManifest(manifest),
                 (QStringList{QStringLiteral("org.postgresql.Driver"),
                              QStringLiteral("com.mysql.cj.jdbc.Driver")}));
    }

    // AP9: FK display label cell formatter
    {
        QCOMPARE(quesail::formatFkCellWithDisplayLabel(QVariant(1042), QStringLiteral("Acme Corp")),
                 QStringLiteral("1042 (Acme Corp)"));
        const QString clipped = quesail::formatFkCellWithDisplayLabel(
            QVariant(1), QString(80, QLatin1Char('X')), 12);
        QCOMPARE(clipped, QStringLiteral("1 (XXXXXXXXX...)"));
    }

    // AP10: External browser SSO error & macOS local network ECONNREFUSED checks
    {
        QVERIFY(quesail::isExternalBrowserSsoUnavailableError(
            QStringLiteral("The BROWSE action is not supported on the current platform!")));
        QVERIFY(quesail::isMacOsLocalNetworkBlockedError(
            QStringLiteral("connect ECONNREFUSED 192.168.1.20:5432 (local network privacy)")));
    }
}

void WorkbenchRegressionTest::testSprintAPBugFixesAndRegressions() {
    // Regression AP1: Raw expression rejects embedded statement/comment injection
    {
        QString reason;
        QVERIFY(quesail::formatDataEditCellRhsSql(
                    quesail::DatabaseKind::PostgreSQL,
                    {QStringLiteral("NOW(); DROP TABLE users"), true},
                    &reason)
                    .isEmpty());
        QVERIFY(!reason.isEmpty());
        QVERIFY(quesail::formatDataEditCellRhsSql(
                    quesail::DatabaseKind::PostgreSQL,
                    {QStringLiteral("NOW() -- inject"), true})
                    .isEmpty());
    }

    // Regression AP4: All-NULL row falls back to DEFAULT VALUES on PostgreSQL
    {
        QCOMPARE(quesail::buildSqlInsertRowSkippingNulls(
                     quesail::DatabaseKind::PostgreSQL,
                     QStringLiteral("\"t\""),
                     {QStringLiteral("a"), QStringLiteral("b")},
                     {QVariant(), QVariant()},
                     true),
                 QStringLiteral("INSERT INTO \"t\" DEFAULT VALUES;"));
    }

    // Regression AP6, AP8 & AP10: Empty plan / blank manifest / unrelated errors behave cleanly
    {
        QVERIFY(!quesail::parseTrinoExplainAnalyzeSummary(QStringLiteral("  ")).valid);
        QVERIFY(quesail::parseJdbcDriverServiceManifest(QByteArray("# empty\n")).isEmpty());
        QVERIFY(!quesail::isExternalBrowserSsoUnavailableError(QStringLiteral("Invalid username or password")));
    }
}

void WorkbenchRegressionTest::testSprintAQFeatures() {
    // AQ1: UPDATE / DELETE dry-run SELECT preview rewriter
    {
        const auto delPrev = quesail::buildDmlDryRunSelectSql(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("DELETE FROM orders WHERE status = 'cancelled' AND age > 30;"),
            50);
        QVERIFY(delPrev.supported);
        QCOMPARE(delPrev.operation, QStringLiteral("DELETE"));
        QCOMPARE(delPrev.countSql,
                 QStringLiteral("SELECT COUNT(*) AS affected_rows FROM orders WHERE status = 'cancelled' AND age > 30"));
        QCOMPARE(delPrev.sampleRowsSql,
                 QStringLiteral("SELECT * FROM orders WHERE status = 'cancelled' AND age > 30 LIMIT 50"));

        const auto updPrev = quesail::buildDmlDryRunSelectSql(
            quesail::DatabaseKind::SQLServer,
            QStringLiteral("UPDATE u SET active = 0 FROM dbo.users u"), 25);
        QVERIFY(!updPrev.supported);

        const auto simpleUpd = quesail::buildDmlDryRunSelectSql(
            quesail::DatabaseKind::SQLServer,
            QStringLiteral("UPDATE dbo.users SET active = 0 WHERE org_id = 9"), 25);
        QVERIFY(simpleUpd.supported);
        QCOMPARE(simpleUpd.sampleRowsSql,
                 QStringLiteral("SELECT TOP 25 * FROM dbo.users WHERE org_id = 9"));
    }

    // AQ2: PostgreSQL routine classifier (Function / Procedure / TriggerFunction)
    {
        QCOMPARE(quesail::classifyPostgresRoutine(QStringLiteral("p"), QStringLiteral("void")),
                 quesail::PgRoutineCategory::Procedure);
        QCOMPARE(quesail::classifyPostgresRoutine(QStringLiteral("f"), QStringLiteral("trigger")),
                 quesail::PgRoutineCategory::TriggerFunction);
        QVERIFY(quesail::postgresRoutinesByCategorySql(
                    QStringLiteral("app"), quesail::PgRoutineCategory::TriggerFunction)
                    .contains(QStringLiteral("'trigger'")));
    }

    // AQ3: LOB payload-aware smooth fetch limits
    {
        quesail::QueryLimits base;
        base.maxRows = 1000;
        const auto smallClobs = quesail::computeLobAwareFetchLimits(
            {QStringLiteral("CLOB"), QStringLiteral("CLOB"), QStringLiteral("CLOB")}, 64, base);
        QCOMPARE(smallClobs.maxRows, 1000);

        const auto hugeClobs = quesail::computeLobAwareFetchLimits(
            {QStringLiteral("CLOB"), QStringLiteral("CLOB"), QStringLiteral("CLOB")}, 4096, base);
        QCOMPARE(hugeClobs.maxRows, 100);
    }

    // AQ4: Virtual grid visible row range calculation (ensures trailing row renders)
    {
        const auto range = quesail::ui::computeVirtualGridRowRange(100, 2100, 400, 25, 2);
        QCOMPARE(range.firstRow, 82);
        QCOMPARE(range.lastRow, 99);
        QVERIFY(range.atBottom);
    }

    // AQ5: Azure Entra ID SQL Server authentication validation
    {
        quesail::ConnectionProfile entra;
        entra.driver = quesail::DatabaseKind::SQLServer;
        entra.tls = true;
        entra.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraPassword;
        entra.user = QStringLiteral("alice@contoso.onmicrosoft.com");
        entra.password = QStringLiteral("ephemeral-token");
        QVERIFY(quesail::validateSqlServerAzureEntraAuth(entra));
    }

    // AQ6: Post-quantum TLS (ML-DSA) error diagnostic
    {
        QVERIFY(quesail::isPostQuantumTlsUnsupportedError(
            QStringLiteral("javax.net.ssl.SSLHandshakeException: unsupported signature algorithm ML-DSA-65")));
    }

    // AQ7: MotherDuck endpoint detection & information_schema tables SQL
    {
        QVERIFY(quesail::isMotherDuckConnectionTarget(QStringLiteral("md:analytics_db")));
        QVERIFY(quesail::isMotherDuckConnectionTarget(QStringLiteral("pg.motherduck.com")));
        QCOMPARE(quesail::buildMotherDuckTablesCatalogSql(QStringLiteral("analytics_db"), QStringLiteral("main")),
                 QStringLiteral("SELECT table_catalog, table_schema, table_name, table_type "
                                "FROM information_schema.tables WHERE table_catalog = 'analytics_db' "
                                "AND table_schema = 'main' ORDER BY table_schema, table_name"));
    }

    // AQ8: ClickHouse external metadata engine classifier
    {
        QVERIFY(quesail::isClickHouseExternalMetadataEngine(QStringLiteral("PostgreSQL")));
        QVERIFY(quesail::isClickHouseExternalMetadataEngine(QStringLiteral("JDBC")));
        QVERIFY(!quesail::isClickHouseExternalMetadataEngine(QStringLiteral("MergeTree")));
    }

    // AQ9: SQLite CSV column type inference & CREATE TABLE DDL builder
    {
        const QString ddl = quesail::buildSqliteCsvCreateTableSql(
            QStringLiteral("customers"),
            {QStringLiteral("id"), QStringLiteral("zip"), QStringLiteral("balance")},
            {{QStringLiteral("101"), QStringLiteral("02139"), QStringLiteral("19.95")},
             {QStringLiteral("102"), QStringLiteral("10001"), QStringLiteral("0.00")}});
        QCOMPARE(ddl,
                 QStringLiteral("CREATE TABLE IF NOT EXISTS \"customers\" (\"id\" INTEGER, \"zip\" TEXT, \"balance\" REAL);"));
    }

    // AQ10: Db2 TIMESTAMP(p) precision normalization
    {
        QCOMPARE(quesail::formatDb2TimestampValue(QStringLiteral("2026-12-14-08.45.12.123456"), 6),
                 QStringLiteral("2026-12-14 08:45:12.123456"));
        QCOMPARE(quesail::formatDb2TimestampValue(QStringLiteral("2026-12-14-08.45.12.12"), 4),
                 QStringLiteral("2026-12-14 08:45:12.1200"));
        QCOMPARE(quesail::formatDb2TimestampValue(QStringLiteral("2026-12-14 08:45:12.99"), 0),
                 QStringLiteral("2026-12-14 08:45:12"));
    }
}

void WorkbenchRegressionTest::testSprintAQBugFixesAndRegressions() {
    // Regression AQ1: CTEs, SELECTs, and multi-statement strings reject dry-run rewrite cleanly
    {
        QVERIFY(!quesail::buildDmlDryRunSelectSql(
                     quesail::DatabaseKind::PostgreSQL,
                     QStringLiteral("SELECT * FROM users")).supported);
        QVERIFY(!quesail::buildDmlDryRunSelectSql(
                     quesail::DatabaseKind::PostgreSQL,
                     QStringLiteral("DELETE FROM users; DROP TABLE audit;")).supported);
    }

    // Regression AQ4 & AQ5: Empty grid returns empty range; Entra without TLS fails with reason
    {
        const auto empty = quesail::ui::computeVirtualGridRowRange(0, 0, 300, 24);
        QCOMPARE(empty.lastRow, -1);
        QVERIFY(empty.atBottom);

        quesail::ConnectionProfile noTls;
        noTls.driver = quesail::DatabaseKind::SQLServer;
        noTls.tls = false;
        noTls.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraInteractive;
        QString err;
        QVERIFY(!quesail::validateSqlServerAzureEntraAuth(noTls, &err));
        QVERIFY(!err.isEmpty());
    }

    // Regression AQ9 & AQ10: Blank samples stay TEXT; unrecognized timestamps pass through
    {
        QCOMPARE(quesail::inferSqliteColumnTypeFromSamples({QString(), QStringLiteral("  ")}),
                 QStringLiteral("TEXT"));
        QCOMPARE(quesail::formatDb2TimestampValue(QStringLiteral("not-a-timestamp"), 6),
                 QStringLiteral("not-a-timestamp"));
    }
}

void WorkbenchRegressionTest::testSprintARFeatures() {
    // AR1: MySQL/MariaDB AUTO_INCREMENT index-key validation
    {
        quesail::TableDefinition tbl;
        quesail::TableColumn c1;
        c1.name = QStringLiteral("id");
        c1.autoIncrement = true;
        c1.primaryKey = 0; // not PK yet
        tbl.columns << c1;
        QCOMPARE(quesail::validateMysqlAutoIncrementDefinition(quesail::DatabaseKind::MySQL, tbl).size(), 1);

        quesail::TableObject idx;
        idx.kind = quesail::TableObjectKind::Index;
        idx.columns = {QStringLiteral("id")};
        tbl.objects << idx;
        QVERIFY(quesail::validateMysqlAutoIncrementDefinition(quesail::DatabaseKind::MySQL, tbl).isEmpty());
    }

    // AR2: Verbatim server temporal display & PostgreSQL BC era preservation
    {
        QVERIFY(quesail::isBcEraTemporalString(QStringLiteral("0044-03-15 BC")));
        QVERIFY(quesail::isBcEraTemporalString(QStringLiteral("0500-01-01 00:00:00 B.C.")));
        QCOMPARE(quesail::formatTemporalCellDisplay(QVariant(QStringLiteral("0044-03-15 BC")), true),
                 QStringLiteral("0044-03-15 BC"));
        QCOMPARE(quesail::formatTemporalCellDisplay(QVariant(QStringLiteral("2026-12-14 08:50:00")), true),
                 QStringLiteral("2026-12-14 08:50:00"));
    }

    // AR3: Parameterized query row count guard
    {
        QCOMPARE(quesail::buildSafeSelectRowCountSql(
                     quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT * FROM users WHERE active = true;")),
                 QStringLiteral("SELECT COUNT(*) AS total_rows FROM (SELECT * FROM users WHERE active = true) AS _q_cnt"));

        QString reason;
        QVERIFY(quesail::buildSafeSelectRowCountSql(
                    quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT * FROM users WHERE org_id = :orgId"), &reason)
                    .isEmpty());
        QVERIFY(!reason.isEmpty());
    }

    // AR4: Sanitized settings bundle export / import
    {
        ApplicationSettings src;
        src.themeMode = QStringLiteral("dark");
        src.editorFontSize = 15;
        src.querySplitLayout = QStringLiteral("horizontal");
        const QByteArray bundle = exportSanitizedSettingsBundle(src);

        ApplicationSettings dst;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, dst, &err));
        QCOMPARE(dst.themeMode, QStringLiteral("dark"));
        QCOMPARE(dst.editorFontSize, 15);
        QCOMPARE(dst.querySplitLayout, QStringLiteral("horizontal"));
    }

    // AR5: CP1251 Cyrillic single-byte decoder
    {
        const QByteArray cp1251 = QByteArray::fromHex("CFF0E8E2E5F2");
        QCOMPARE(quesail::decodeLegacySingleByteText(cp1251, QStringLiteral("WINDOWS-1251")),
                 QStringLiteral("\u041F\u0440\u0438\u0432\u0435\u0442"));
    }

    // AR6: Excel-safe TSV multiline cell quoting
    {
        QCOMPARE(quesail::formatExcelSafeTsvCell(QStringLiteral("line1\r\n\"quote\"\tline2")),
                 QStringLiteral("\"line1\n\"\"quote\"\"\tline2\""));
        QCOMPARE(quesail::formatExcelSafeTsvCell(QStringLiteral("plain")),
                 QStringLiteral("plain"));
    }

    // AR7: Valid XML 1.0 export & element/content sanitization
    {
        QCOMPARE(quesail::sanitizeXmlElementName(QStringLiteral("123 col name")), QStringLiteral("_123_col_name"));
        QCOMPARE(quesail::sanitizeXmlElementName(QStringLiteral("xmlTag")), QStringLiteral("_xmlTag"));
        QCOMPARE(quesail::escapeXmlTextContent(QString::fromLatin1("a<b>&\x07" "c", 7)),
                 QStringLiteral("a&lt;b&gt;&amp;c"));

        quesail::QueryResult qr;
        qr.columns << QStringLiteral("user id") << QStringLiteral("note");
        qr.rows << QVector<QVariant>{1, QVariant()}
                << QVector<QVariant>{2, QStringLiteral("<ok & \"fine\">")};
        const QString xml = quesail::exportQueryResultAsXml(qr);
        QVERIFY(xml.startsWith(QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>")));
        QVERIFY(xml.contains(QStringLiteral("<user_id>1</user_id>")));
        QVERIFY(xml.contains(QStringLiteral("<note nil=\"true\"/>")));
        QVERIFY(xml.contains(QStringLiteral("<note>&lt;ok &amp; &quot;fine&quot;&gt;</note>")));
    }

    // AR8: Copy selection budget guard
    {
        QVERIFY(quesail::ui::checkGridCopySelectionBudget(100, 4096).allowed);
        const auto tooBig = quesail::ui::checkGridCopySelectionBudget(200000, 1024, 100000, 16LL * 1024 * 1024);
        QVERIFY(!tooBig.allowed);
        QVERIFY(!tooBig.warning.isEmpty());
    }

    // AR9: SSH tunnel local port collision guard
    {
        QString warn;
        QVERIFY(!quesail::isSafeSshTunnelLocalPort(3306, 3306, QStringLiteral("db.internal"), &warn));
        QVERIFY(!warn.isEmpty());
        QVERIFY(quesail::isSafeSshTunnelLocalPort(13306, 3306, QStringLiteral("db.internal")));
    }

    // AR10: Restored window state clears minimized bit while keeping maximized
    {
        QCOMPARE(normalizeRestoredWindowState(Qt::WindowMinimized | Qt::WindowMaximized),
                 Qt::WindowStates(Qt::WindowMaximized));
    }
}

void WorkbenchRegressionTest::testSprintARBugFixesAndRegressions() {
    // Regression AR1: Multiple AUTO_INCREMENT columns report error; PostgreSQL ignores MySQL check
    {
        quesail::TableDefinition twoAuto;
        quesail::TableColumn a1, a2;
        a1.name = QStringLiteral("id1"); a1.autoIncrement = true; a1.primaryKey = 1;
        a2.name = QStringLiteral("id2"); a2.autoIncrement = true; a2.primaryKey = 2;
        twoAuto.columns << a1 << a2;
        QVERIFY(!quesail::validateMysqlAutoIncrementDefinition(quesail::DatabaseKind::MySQL, twoAuto).isEmpty());
        QVERIFY(quesail::validateMysqlAutoIncrementDefinition(quesail::DatabaseKind::PostgreSQL, twoAuto).isEmpty());
    }

    // Regression AR3 & AR4: Template ${param} blocks row count; secrets in settings bundle rejected
    {
        QVERIFY(quesail::buildSafeSelectRowCountSql(
                    quesail::DatabaseKind::MySQL, QStringLiteral("SELECT * FROM orders WHERE tenant = ${tenant}"))
                    .isEmpty());

        ApplicationSettings dst;
        QString err;
        QVERIFY(!importSanitizedSettingsBundle(
                    QByteArray("{\"version\":1,\"apiKey\":\"leaked\"}"), dst, &err));
        QVERIFY(!err.isEmpty());
    }

    // Regression AR8 & AR9: Excessive clipboard payload bytes & privileged ports fail safely
    {
        QVERIFY(!quesail::ui::checkGridCopySelectionBudget(10, 32LL * 1024 * 1024, 100000, 16LL * 1024 * 1024).allowed);
        QVERIFY(!quesail::isSafeSshTunnelLocalPort(22, 3306, QStringLiteral("db.internal")));
    }
}

void WorkbenchRegressionTest::testSprintASFeatures() {
    // AS1: Lossless Date/Time/Timestamp & non-finite Float JSON serialization
    {
        QCOMPARE(quesail::serializeCellToJsonValue(QDate(2026, 7, 1)).toString(), QStringLiteral("2026-07-01"));
        QCOMPARE(quesail::serializeCellToJsonValue(QTime(12, 34, 56, 789)).toString(), QStringLiteral("12:34:56.789"));
        const QDateTime utcDt = QDateTime::fromString(QStringLiteral("2026-07-01T12:34:56.789Z"), Qt::ISODateWithMs);
        QCOMPARE(quesail::serializeCellToJsonValue(utcDt).toString(), QStringLiteral("2026-07-01T12:34:56.789Z"));
        QCOMPARE(quesail::serializeCellToJsonValue(std::numeric_limits<double>::quiet_NaN()).toString(),
                 QStringLiteral("NaN"));
        QCOMPARE(quesail::serializeCellToJsonValue(std::numeric_limits<double>::infinity()).toString(),
                 QStringLiteral("Infinity"));
        QCOMPARE(quesail::serializeCellToJsonValue(-std::numeric_limits<double>::infinity()).toString(),
                 QStringLiteral("-Infinity"));
        QCOMPARE(quesail::serializeCellToJsonValue(QVariant::fromValue(9007199254740993LL)).toString(),
                 QStringLiteral("9007199254740993"));
        const QJsonValue exportBigInt = quesail::serializeCellToJsonValue(
            QVariant::fromValue(9007199254740993LL), quesail::DatabaseKind::PostgreSQL, QStringLiteral("BIGINT"), true);
        QVERIFY(exportBigInt.isObject());
        QCOMPARE(exportBigInt.toObject().value(QStringLiteral("integer")).toString(),
                 QStringLiteral("9007199254740993"));
    }

    // AS2 & AS3: Resizable Record Form widths + 100+ digit numeric & ms temporal preservation
    {
        QStandardItemModel model(1, 3);
        model.setHeaderData(0, Qt::Horizontal, QStringLiteral("id"), Qt::UserRole);
        model.setHeaderData(0, Qt::Horizontal, QStringLiteral("bigint"), Qt::UserRole + 2);
        model.setHeaderData(1, Qt::Horizontal, QStringLiteral("big_fact"), Qt::UserRole);
        model.setHeaderData(1, Qt::Horizontal, QStringLiteral("numeric"), Qt::UserRole + 2);
        model.setHeaderData(2, Qt::Horizontal, QStringLiteral("updated_at"), Qt::UserRole);
        model.setHeaderData(2, Qt::Horizontal, QStringLiteral("timestamptz"), Qt::UserRole + 2);

        const QString bigNumeric = QString(160, QLatin1Char('9'));
        const QDateTime dtMs = QDateTime::fromString(QStringLiteral("2026-07-01T12:34:56.321Z"), Qt::ISODateWithMs);
        model.setData(model.index(0, 0), QVariant::fromValue(42LL), Qt::UserRole);
        model.setData(model.index(0, 1), bigNumeric, Qt::UserRole);
        model.setData(model.index(0, 1), bigNumeric.left(64) + QStringLiteral("..."), Qt::DisplayRole);
        model.setData(model.index(0, 2), dtMs, Qt::UserRole);

        const auto fields = quesail::ui::extractRecordFormFields(&model, 0);
        QCOMPARE(fields.size(), 3);
        QCOMPARE(fields.at(1).rawText, bigNumeric);
        QCOMPARE(fields.at(1).rawCharLength, 160);
        QVERIFY(!fields.at(1).summaryTruncated);
        QCOMPARE(fields.at(2).rawText, QStringLiteral("2026-07-01T12:34:56.321Z"));

        const auto noComments = quesail::ui::computeRecordFormColumnWidths(fields, 500);
        QVERIFY(noComments.nameWidth >= 110);
        QCOMPARE(noComments.commentWidth, 0);
        QVERIFY(noComments.summaryWidth >= 140);

        auto withComments = fields;
        withComments[0].comment = QStringLiteral("Primary identifier");
        const auto hasComments = quesail::ui::computeRecordFormColumnWidths(withComments, 500);
        QVERIFY(hasComments.nameWidth >= 110);
        QVERIFY(hasComments.commentWidth >= 80);

        quesail::ui::RecordFormField longField;
        longField.rawText = QString(300, QLatin1Char('a'));
        const QString summary = quesail::ui::formatRecordFormSummaryValue(longField, 240);
        QVERIFY(summary.endsWith(QStringLiteral("（共 300 字符）")));
    }

    // AS4: Aborted-transaction detection without double-retrying failing statement
    {
        const auto pgAbort = quesail::analyzeTransactionAbortError(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("25P02"),
            QStringLiteral("ERROR: current transaction is aborted, commands ignored until end of transaction block"));
        QVERIFY(pgAbort.transactionAborted);
        QVERIFY(pgAbort.requiresRollback);
        QVERIFY(!pgAbort.shouldRetryStatement);
        QCOMPARE(pgAbort.recoverySql, QStringLiteral("ROLLBACK;"));

        const auto mssqlAbort = quesail::analyzeTransactionAbortError(
            quesail::DatabaseKind::SQLServer,
            QStringLiteral("3930"),
            QStringLiteral("The current transaction cannot be committed and cannot support operations that write to the log file."));
        QVERIFY(mssqlAbort.transactionAborted);
        QVERIFY(mssqlAbort.requiresRollback);
        QVERIFY(!mssqlAbort.shouldRetryStatement);
        QCOMPARE(mssqlAbort.recoverySql, QStringLiteral("ROLLBACK TRANSACTION;"));

        const auto syntaxErr = quesail::analyzeTransactionAbortError(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("42601"),
            QStringLiteral("ERROR: syntax error at or near \"FROM\""));
        QVERIFY(!syntaxErr.transactionAborted);
        QVERIFY(!syntaxErr.requiresRollback);
        QVERIFY(!syntaxErr.shouldRetryStatement);
    }

    // AS5: Custom table name + schema-inferred CREATE TABLE DDL on CSV import
    {
        const QList<QStringList> sampleRows = {
            {QStringLiteral("1001"), QStringLiteral("true"), QStringLiteral("98.5"), QStringLiteral("2026-07-01"), QStringLiteral("Alice")},
            {QStringLiteral("1002"), QStringLiteral("false"), QStringLiteral("42.0"), QStringLiteral("2026-07-02"), QStringLiteral("Bob")},
        };
        const auto plan = ImportWizardDialog::planCsvNewTableImport(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("analytics"),
            QStringLiteral("/tmp/raw_export.csv"),
            QStringLiteral("custom_orders"),
            {QStringLiteral("id"), QStringLiteral("active"), QStringLiteral("amount"), QStringLiteral("order_date"), QStringLiteral("id")},
            sampleRows);
        QVERIFY(plan.valid);
        QCOMPARE(plan.tableName, QStringLiteral("custom_orders"));
        QCOMPARE(plan.columnNames, (QStringList{QStringLiteral("id"), QStringLiteral("active"), QStringLiteral("amount"),
                                                QStringLiteral("order_date"), QStringLiteral("id_2")}));
        QCOMPARE(plan.columnTypes, (QStringList{QStringLiteral("BIGINT"), QStringLiteral("BOOLEAN"),
                                                QStringLiteral("DOUBLE PRECISION"), QStringLiteral("DATE"), QStringLiteral("TEXT")}));
        QVERIFY(plan.createTableSql.contains(QStringLiteral("CREATE TABLE \"analytics\".\"custom_orders\"")));
    }

    // AS6a: One-click database bootstrap plan from SQL script
    {
        const auto sqlitePlan = quesail::planSqlFileDatabaseBootstrap(
            quesail::DatabaseKind::SQLite, QStringLiteral("/tmp/sales-2026.sql"));
        QVERIFY(sqlitePlan.valid);
        QCOMPARE(sqlitePlan.databaseName, QStringLiteral("sales_2026"));
        QCOMPARE(sqlitePlan.sqliteFilePath, QStringLiteral("/tmp/sales_2026.db"));
        QVERIFY(sqlitePlan.createDatabaseSql.isEmpty());

        const auto pgPlan = quesail::planSqlFileDatabaseBootstrap(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("/tmp/sales-2026.sql"), QStringLiteral("analytics_db"));
        QVERIFY(pgPlan.valid);
        QCOMPARE(pgPlan.databaseName, QStringLiteral("analytics_db"));
        QCOMPARE(pgPlan.createDatabaseSql, QStringLiteral("CREATE DATABASE \"analytics_db\";"));

        const auto mysqlPlan = quesail::planSqlFileDatabaseBootstrap(
            quesail::DatabaseKind::MySQL, QStringLiteral("/tmp/sales-2026.sql"));
        QVERIFY(mysqlPlan.valid);
        QCOMPARE(mysqlPlan.createDatabaseSql,
                 QStringLiteral("CREATE DATABASE `sales_2026` CHARACTER SET utf8mb4 COLLATE utf8mb4_unicode_ci;"));
    }

    // AS6b: --region / --endregion comment fold blocks
    {
        const QString sql = QStringLiteral(
            "--region Outer Block\n"
            "SELECT 1;\n"
            "-- #region Inner Block\n"
            "SELECT 2;\n"
            "-- #endregion\n"
            "--endregion\n"
            "/* region BlockStyle */\n"
            "SELECT 3;\n"
            "/* endregion */");
        const auto regions = extractCommentFoldRegions(sql);
        QCOMPARE(regions.size(), 3);
        QCOMPARE(regions.at(0).label, QStringLiteral("Outer Block"));
        QCOMPARE(regions.at(0).startLine, 1);
        QCOMPARE(regions.at(0).endLine, 6);
        QCOMPARE(regions.at(0).depth, 0);
        QCOMPARE(regions.at(1).label, QStringLiteral("Inner Block"));
        QCOMPARE(regions.at(1).startLine, 3);
        QCOMPARE(regions.at(1).endLine, 5);
        QCOMPARE(regions.at(1).depth, 1);
        QCOMPARE(regions.at(2).label, QStringLiteral("BlockStyle"));
        QCOMPARE(regions.at(2).startLine, 7);
        QCOMPARE(regions.at(2).endLine, 9);
        QCOMPARE(regions.at(2).depth, 0);
    }
}

void WorkbenchRegressionTest::testSprintASBugFixesAndRegressions() {
    // Regression AS1: Zero-ms timestamps omit .000; QByteArray copy vs export mode differ cleanly
    {
        const QDateTime noMs = QDateTime::fromString(QStringLiteral("2026-07-01T12:34:56Z"), Qt::ISODate);
        QCOMPARE(quesail::serializeCellToJsonValue(noMs).toString(), QStringLiteral("2026-07-01T12:34:56Z"));
        const QByteArray rawBytes("\xAB\xCD", 2);
        QCOMPARE(quesail::serializeCellToJsonValue(rawBytes, quesail::DatabaseKind::PostgreSQL, {}, false).toString(),
                 QStringLiteral("abcd"));
        const QJsonValue exported = quesail::serializeCellToJsonValue(
            rawBytes, quesail::DatabaseKind::PostgreSQL, QStringLiteral("BYTEA"), true);
        QVERIFY(exported.isObject());
        QCOMPARE(exported.toObject().value(QStringLiteral("base64")).toString(),
                 QString::fromLatin1(rawBytes.toBase64()));
    }

    // Regression AS4: Deadlock / serialization errors do not falsely ask for client retry or manual ROLLBACK
    {
        const auto deadlock = quesail::analyzeTransactionAbortError(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("40P01"),
            QStringLiteral("ERROR: deadlock detected"));
        QVERIFY(deadlock.transactionAborted);
        QVERIFY(!deadlock.requiresRollback);
        QVERIFY(!deadlock.shouldRetryStatement);
    }

    // Regression AS5 & AS6a: Empty headers/target or non-SQL engines fail cleanly without crashing
    {
        const auto badCsv = ImportWizardDialog::planCsvNewTableImport(
            quesail::DatabaseKind::MySQL, QString(), QString(), QString(), {}, {});
        QVERIFY(!badCsv.valid);
        QVERIFY(!badCsv.error.isEmpty());

        const auto badBootstrap = quesail::planSqlFileDatabaseBootstrap(
            quesail::DatabaseKind::Redis, QStringLiteral("/tmp/cache.sql"));
        QVERIFY(!badBootstrap.valid);
        QVERIFY(!badBootstrap.error.isEmpty());
    }

    // Regression AS6b: --region inside SQL string literals and unmatched markers are ignored safely
    {
        const QString sql = QStringLiteral(
            "--endregion stray before open\n"
            "SELECT 'line1\n"
            "--region InsideString\n"
            "--endregion InsideString\n"
            "';\n"
            "--region UnclosedOnly\n"
            "SELECT 1;");
        const auto regions = extractCommentFoldRegions(sql);
        QVERIFY(regions.isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintATFeatures() {
    // AT1: ClickHouse WITH CTE + SELECT fetch-size LIMIT injection
    {
        const auto simple = quesail::applyClickHouseFetchLimit(
            QStringLiteral("SELECT * FROM events WHERE ok = 1;"), 200);
        QVERIFY(simple.limitApplied);
        QCOMPARE(simple.sql, QStringLiteral("SELECT * FROM events WHERE ok = 1 LIMIT 200;"));

        const auto cte = quesail::applyClickHouseFetchLimit(
            QStringLiteral("WITH 1 AS ddd SELECT * FROM some.table WHERE TRUE FORMAT JSONEachRow;"), 200);
        QVERIFY(cte.limitApplied);
        QCOMPARE(cte.sql,
                 QStringLiteral("WITH 1 AS ddd SELECT * FROM some.table WHERE TRUE LIMIT 200 FORMAT JSONEachRow;"));

        const auto withSettings = quesail::applyClickHouseFetchLimit(
            QStringLiteral("SELECT id FROM metrics SETTINGS max_threads = 4"), 50);
        QVERIFY(withSettings.limitApplied);
        QCOMPARE(withSettings.sql,
                 QStringLiteral("SELECT id FROM metrics LIMIT 50 SETTINGS max_threads = 4"));
    }

    // AT2: SpatiaLite binary BLOB geometry header + Point/Polygon decode
    {
        auto appendU32 = [](QByteArray& out, quint32 v, bool le) {
            const quint32 enc = le ? qToLittleEndian(v) : qToBigEndian(v);
            out.append(reinterpret_cast<const char*>(&enc), sizeof(enc));
        };
        auto appendF64 = [](QByteArray& out, double d, bool le) {
            quint64 raw = 0;
            std::memcpy(&raw, &d, sizeof(raw));
            raw = le ? qToLittleEndian(raw) : qToBigEndian(raw);
            out.append(reinterpret_cast<const char*>(&raw), sizeof(raw));
        };

        QByteArray ptBlob;
        ptBlob.append(char(0x00));
        ptBlob.append(char(0x01)); // Little endian
        appendU32(ptBlob, 4326, true);
        appendF64(ptBlob, 12.5, true);
        appendF64(ptBlob, 34.25, true);
        appendF64(ptBlob, 12.5, true);
        appendF64(ptBlob, 34.25, true);
        ptBlob.append(char(0x7C));
        appendU32(ptBlob, 1, true); // POINT XY
        appendF64(ptBlob, 12.5, true);
        appendF64(ptBlob, 34.25, true);
        ptBlob.append(char(0xFE));

        const auto pt = quesail::decodeSpatiaLiteBlobGeometry(ptBlob);
        QVERIFY(pt.valid);
        QCOMPARE(pt.srid, 4326);
        QCOMPARE(pt.geometryType, QStringLiteral("POINT"));
        QCOMPARE(pt.minX, 12.5);
        QCOMPARE(pt.minY, 34.25);
        QCOMPARE(pt.wktPreview, QStringLiteral("SRID=4326; POINT (12.5 34.25)"));
    }

    {
        auto appendU32 = [](QByteArray& out, quint32 v, bool le) {
            const quint32 enc = le ? qToLittleEndian(v) : qToBigEndian(v);
            out.append(reinterpret_cast<const char*>(&enc), sizeof(enc));
        };
        auto appendF64 = [](QByteArray& out, double d, bool le) {
            quint64 raw = 0;
            std::memcpy(&raw, &d, sizeof(raw));
            raw = le ? qToLittleEndian(raw) : qToBigEndian(raw);
            out.append(reinterpret_cast<const char*>(&raw), sizeof(raw));
        };

        QByteArray polyBlob;
        polyBlob.append(char(0x00));
        polyBlob.append(char(0x00)); // Big endian
        appendU32(polyBlob, 3857, false);
        appendF64(polyBlob, 1.0, false);
        appendF64(polyBlob, 2.0, false);
        appendF64(polyBlob, 3.0, false);
        appendF64(polyBlob, 4.0, false);
        polyBlob.append(char(0x7C));
        appendU32(polyBlob, 3, false); // POLYGON
        appendU32(polyBlob, 1, false); // ring count payload
        polyBlob.append(char(0xFE));

        const auto poly = quesail::decodeSpatiaLiteBlobGeometry(polyBlob);
        QVERIFY(poly.valid);
        QCOMPARE(poly.srid, 3857);
        QCOMPARE(poly.geometryType, QStringLiteral("POLYGON"));
        QCOMPARE(poly.wktPreview, QStringLiteral("SRID=3857; POLYGON [BBOX(1 2, 3 4)]"));
    }

    // AT3: Dialect-aware quick table query shortcuts
    {
        QCOMPARE(quesail::buildTableQuickQuerySql(
                     quesail::DatabaseKind::PostgreSQL,
                     QStringLiteral("store.subscription_event_types"),
                     quesail::TableQuickQueryKind::SelectTopRows, 100),
                 QStringLiteral("SELECT * FROM \"store\".\"subscription_event_types\" LIMIT 100;"));
        QCOMPARE(quesail::buildTableQuickQuerySql(
                     quesail::DatabaseKind::SQLServer,
                     QStringLiteral("dbo.Orders"),
                     quesail::TableQuickQueryKind::SelectTopRows, 50),
                 QStringLiteral("SELECT TOP (50) * FROM [dbo].[Orders];"));
        QCOMPARE(quesail::buildTableQuickQuerySql(
                     quesail::DatabaseKind::Oracle,
                     QStringLiteral("HR.EMPLOYEES"),
                     quesail::TableQuickQueryKind::SelectTopRows, 25),
                 QStringLiteral("SELECT * FROM \"HR\".\"EMPLOYEES\" FETCH FIRST 25 ROWS ONLY;"));
        QCOMPARE(quesail::buildTableQuickQuerySql(
                     quesail::DatabaseKind::MySQL,
                     QStringLiteral("orders"),
                     quesail::TableQuickQueryKind::CountRows),
                 QStringLiteral("SELECT COUNT(*) AS row_count FROM `orders`;"));
    }

    // AT4: Oracle SQL*Plus &var / &&var substitution inside quotes and with trailing dot
    {
        const QString sql = QStringLiteral(
            "-- &commented_var\n"
            "SELECT * FROM &prefix._orders WHERE employee = '&Employee_name' AND dept = &&dept_id;");
        const auto scan = quesail::extractOracleSubstitutionVariables(sql);
        QVERIFY(!scan.defineDisabled);
        QCOMPARE(scan.variableNames,
                 (QStringList{QStringLiteral("prefix"), QStringLiteral("Employee_name"), QStringLiteral("dept_id")}));

        const QHash<QString, QString> vals{
            {QStringLiteral("prefix"), QStringLiteral("sales")},
            {QStringLiteral("employee_name"), QStringLiteral("Alice")},
            {QStringLiteral("dept_id"), QStringLiteral("42")},
        };
        const QString expanded = quesail::expandOracleSubstitutionVariables(sql, vals);
        QVERIFY(expanded.contains(QStringLiteral("-- &commented_var")));
        QVERIFY(expanded.contains(QStringLiteral("FROM sales_orders")));
        QVERIFY(expanded.contains(QStringLiteral("WHERE employee = 'Alice'")));
        QVERIFY(expanded.contains(QStringLiteral("AND dept = 42;")));
    }

    // AT5: Newline auto-indentation configuration helper
    {
        QCOMPARE(computeNextLineIndentation(QStringLiteral("    SELECT 1"), true, false), QStringLiteral("    "));
        QCOMPARE(computeNextLineIndentation(QStringLiteral("    "), true, false), QString());
        QCOMPARE(computeNextLineIndentation(QStringLiteral("    "), true, true), QStringLiteral("    "));
        QCOMPARE(computeNextLineIndentation(QStringLiteral("    SELECT 1"), false, false), QString());
    }

    // AT6: Per-database separate connection requirement & Azure SQL 40508 detection
    {
        QVERIFY(quesail::requiresSeparateConnectionPerDatabase(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(quesail::requiresSeparateConnectionPerDatabase(
            quesail::DatabaseKind::SQLServer, QStringLiteral("contoso.database.windows.net")));
        QVERIFY(quesail::requiresSeparateConnectionPerDatabase(
            quesail::DatabaseKind::SQLServer, QStringLiteral("contoso.database.chinacloudapi.cn")));
        QVERIFY(!quesail::requiresSeparateConnectionPerDatabase(
            quesail::DatabaseKind::SQLServer, QStringLiteral("10.0.0.15")));
        QVERIFY(!quesail::requiresSeparateConnectionPerDatabase(quesail::DatabaseKind::MySQL));
        QVERIFY(quesail::isAzureSqlUseDatabaseUnsupportedError(
            QStringLiteral("Msg 40508, Level 16: USE statement is not supported to switch between databases.")));
    }
}

void WorkbenchRegressionTest::testSprintATBugFixesAndRegressions() {
    // Regression AT1: Existing top-level LIMIT, inner CTE LIMIT, and DML/multi-statement handling
    {
        const auto alreadyLimited = quesail::applyClickHouseFetchLimit(
            QStringLiteral("SELECT * FROM t LIMIT 10"), 200);
        QVERIFY(!alreadyLimited.limitApplied);
        QCOMPARE(alreadyLimited.sql, QStringLiteral("SELECT * FROM t LIMIT 10"));

        const auto innerCteLimit = quesail::applyClickHouseFetchLimit(
            QStringLiteral("WITH c AS (SELECT * FROM t LIMIT 5) SELECT * FROM c"), 200);
        QVERIFY(innerCteLimit.limitApplied);
        QCOMPARE(innerCteLimit.sql,
                 QStringLiteral("WITH c AS (SELECT * FROM t LIMIT 5) SELECT * FROM c LIMIT 200"));

        const auto insertStmt = quesail::applyClickHouseFetchLimit(
            QStringLiteral("INSERT INTO t VALUES (1)"), 200);
        QVERIFY(!insertStmt.limitApplied);
    }

    // Regression AT2: Truncated or corrupted SpatiaLite BLOBs fail safely
    {
        QVERIFY(!quesail::decodeSpatiaLiteBlobGeometry(QByteArray(10, '\x00')).valid);
        QByteArray badEnd(50, '\x01');
        badEnd[0] = char(0x00);
        badEnd[38] = char(0x7C);
        badEnd[49] = char(0xFF); // wrong terminator (not 0xFE)
        QVERIFY(!quesail::decodeSpatiaLiteBlobGeometry(badEnd).valid);
    }

    // Regression AT3: Table quick query rejects injection / excessive segments
    {
        QVERIFY(quesail::buildTableQuickQuerySql(
                    quesail::DatabaseKind::PostgreSQL, QStringLiteral("users; DROP TABLE users"))
                    .isEmpty());
        QVERIFY(quesail::buildTableQuickQuerySql(
                    quesail::DatabaseKind::PostgreSQL, QStringLiteral("a.b.c.d"))
                    .isEmpty());
        QVERIFY(quesail::buildTableQuickQuerySql(
                    quesail::DatabaseKind::SQLServer, QStringLiteral("[dbo"))
                    .isEmpty());
    }

    // Regression AT4: SET DEFINE OFF disables scanning/expansion; unknown vars remain literal
    {
        const QString disabled = QStringLiteral("SET DEFINE OFF;\nSELECT '&literal_ok' FROM dual;");
        const auto scan = quesail::extractOracleSubstitutionVariables(disabled);
        QVERIFY(scan.defineDisabled);
        QVERIFY(scan.variableNames.isEmpty());
        QCOMPARE(quesail::expandOracleSubstitutionVariables(disabled, {{QStringLiteral("literal_ok"), QStringLiteral("X")}}),
                 disabled);

        const QString kept = quesail::expandOracleSubstitutionVariables(
            QStringLiteral("SELECT '&unknown_var' FROM dual"), {{QStringLiteral("other"), QStringLiteral("1")}});
        QCOMPARE(kept, QStringLiteral("SELECT '&unknown_var' FROM dual"));
    }
}

void WorkbenchRegressionTest::testSprintAUFeatures() {
    // AU1: Bounded text preview disables word wrap on ultra-long lines and truncates > maxPreviewChars safely
    {
        const QString shortText = QStringLiteral("line 1\nline 2");
        const auto normalPlan = quesail::ui::CellInspectorDrawer::prepareBoundedTextPreview(shortText, true);
        QVERIFY(!normalPlan.disableWordWrap);
        QVERIFY(!normalPlan.truncated);
        QCOMPARE(normalPlan.displayText, shortText);

        const QString oneLongLine(10000, QLatin1Char('X'));
        const auto longLinePlan = quesail::ui::CellInspectorDrawer::prepareBoundedTextPreview(
            oneLongLine, true, 256 * 1024, 4096);
        QVERIFY(longLinePlan.disableWordWrap);
        QVERIFY(!longLinePlan.truncated);
        QCOMPARE(longLinePlan.displayText, oneLongLine);

        const QString hugeText(300 * 1024, QLatin1Char('Y'));
        const auto hugePlan = quesail::ui::CellInspectorDrawer::prepareBoundedTextPreview(
            hugeText, true, 256 * 1024, 4096);
        QVERIFY(hugePlan.disableWordWrap);
        QVERIFY(hugePlan.truncated);
        QCOMPARE(hugePlan.originalChars, 300 * 1024);
        QVERIFY(hugePlan.displayText.contains(QStringLiteral("预览已截断")));
    }

    // AU2: PostgreSQL partition-excluding & bounded table catalog SQL
    {
        quesail::PostgresTableListOptions opts;
        opts.excludeChildPartitions = true;
        opts.maxTables = 1000;
        opts.nameFilter = QStringLiteral("orders");
        const QString sql = quesail::buildPostgresTablesCatalogSql(QStringLiteral("public"), opts);
        QVERIFY(sql.contains(QStringLiteral("n.nspname = 'public'")));
        QVERIFY(sql.contains(QStringLiteral("NOT c.relispartition")));
        QVERIFY(sql.contains(QStringLiteral("c.relname ILIKE '%orders%' ESCAPE '\\'")));
        QVERIFY(sql.contains(QStringLiteral("LIMIT 1000;")));

        opts.excludeChildPartitions = false;
        opts.includeForeignTables = false;
        const QString allSql = quesail::buildPostgresTablesCatalogSql(QStringLiteral("sales"), opts);
        QVERIFY(!allSql.contains(QStringLiteral("relispartition")));
        QVERIFY(allSql.contains(QStringLiteral("c.relkind IN ('r', 'p')")));
    }

    // AU3: User-defined SQL macro template expansion
    {
        quesail::SqlMacroContext ctx;
        ctx.selection = QStringLiteral("orders");
        ctx.database = QStringLiteral("app_db");
        ctx.schema = QStringLiteral("public");
        ctx.table = QStringLiteral("users");
        QString err;
        QCOMPARE(quesail::expandSqlMacroTemplate(
                     QStringLiteral("SELECT * FROM ${selection} LIMIT 1000;"), ctx, &err),
                 QStringLiteral("SELECT * FROM orders LIMIT 1000;"));
        QVERIFY(err.isEmpty());
        QCOMPARE(quesail::expandSqlMacroTemplate(
                     QStringLiteral("SELECT * FROM $SELECTION$ -- ${database}.${schema}.${table}"), ctx, &err),
                 QStringLiteral("SELECT * FROM orders -- app_db.public.users"));
    }

    // AU4: External script reload decision policy
    {
        const QByteArray h1("abc123");
        const QByteArray h2("def456");
        QCOMPARE(quesail::decideExternalScriptReload(true, false, h1, h1, true),
                 quesail::ExternalReloadAction::NoChange);
        QCOMPARE(quesail::decideExternalScriptReload(true, false, h1, h2, true),
                 quesail::ExternalReloadAction::AutoReload);
        QCOMPARE(quesail::decideExternalScriptReload(false, false, h1, h2, true),
                 quesail::ExternalReloadAction::PromptConflict);
        QCOMPARE(quesail::decideExternalScriptReload(true, false, h1, h2, false),
                 quesail::ExternalReloadAction::FileRemoved);
    }

    // AU5: Oracle column-name metadata search SQL (11g ROWNUM compatible)
    {
        const QString userSql = quesail::buildOracleColumnMetadataSearchSql(QStringLiteral("tenant_id"));
        QVERIFY(userSql.contains(QStringLiteral("FROM USER_TAB_COLUMNS")));
        QVERIFY(userSql.contains(QStringLiteral("UPPER('%" "tenant\\_id%') ESCAPE '\\'")));
        QVERIFY(userSql.contains(QStringLiteral("WHERE ROWNUM <= 500")));

        const QString allSql = quesail::buildOracleColumnMetadataSearchSql(
            QStringLiteral("email"), QStringLiteral("hr"), false, 200);
        QVERIFY(allSql.contains(QStringLiteral("FROM ALL_TAB_COLUMNS")));
        QVERIFY(allSql.contains(QStringLiteral("owner = UPPER('hr')")));
        QVERIFY(allSql.contains(QStringLiteral("WHERE ROWNUM <= 200")));
    }

    // AU6: formatSqlOnSave & autoReloadExternalScripts settings persistence
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings src;
        src.formatSqlOnSave = true;
        src.autoReloadExternalScripts = true;
        saveApplicationSettings(settingsPath, src);

        const ApplicationSettings loaded = loadApplicationSettings(settingsPath);
        QVERIFY(loaded.formatSqlOnSave);
        QVERIFY(loaded.autoReloadExternalScripts);

        const QByteArray bundle = exportSanitizedSettingsBundle(src);
        ApplicationSettings dst;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, dst, &err));
        QVERIFY(dst.formatSqlOnSave);
        QVERIFY(dst.autoReloadExternalScripts);
    }
}

void WorkbenchRegressionTest::testSprintAUBugFixesAndRegressions() {
    // Regression AU1: Non-wrap content modes (JSON/XML/Hex) always disable word wrap
    {
        const auto noWrapPlan = quesail::ui::CellInspectorDrawer::prepareBoundedTextPreview(
            QStringLiteral("{\"a\":1}"), false);
        QVERIFY(noWrapPlan.disableWordWrap);
        QVERIFY(!noWrapPlan.truncated);
    }

    // Regression AU2: Empty schema returns empty SQL; LIKE wildcards are escaped cleanly
    {
        QVERIFY(quesail::buildPostgresTablesCatalogSql(QString()).isEmpty());
        quesail::PostgresTableListOptions opts;
        opts.nameFilter = QStringLiteral("a_b%c");
        const QString sql = quesail::buildPostgresTablesCatalogSql(QStringLiteral("public"), opts);
        QVERIFY(sql.contains(QStringLiteral("ILIKE '%a\\_b\\%c%' ESCAPE '\\'")));
    }

    // Regression AU3: Missing placeholder error & non-recursive macro expansion
    {
        quesail::SqlMacroContext emptySel;
        emptySel.selection = QString();
        emptySel.table = QStringLiteral("users");
        QString err;
        QVERIFY(quesail::expandSqlMacroTemplate(QStringLiteral("SELECT * FROM ${selection}"), emptySel, &err).isEmpty());
        QVERIFY(!err.isEmpty());

        quesail::SqlMacroContext selfRef;
        selfRef.selection = QStringLiteral("${table}");
        selfRef.table = QStringLiteral("should_not_expand");
        QCOMPARE(quesail::expandSqlMacroTemplate(QStringLiteral("SELECT '${selection}'"), selfRef, &err),
                 QStringLiteral("SELECT '${table}'"));
    }

    // Regression AU4: Local unsaved edits NEVER trigger silent AutoReload even when enabled
    {
        const QByteArray h1("111");
        const QByteArray h2("222");
        QCOMPARE(quesail::decideExternalScriptReload(true, true, h1, h2, true),
                 quesail::ExternalReloadAction::PromptConflict);
    }

    // Regression AU5: Empty column pattern rejected; single quotes escaped
    {
        QVERIFY(quesail::buildOracleColumnMetadataSearchSql(QString()).isEmpty());
        const QString quoted = quesail::buildOracleColumnMetadataSearchSql(
            QStringLiteral("o'clock"), QStringLiteral("hr'1"));
        QVERIFY(quoted.contains(QStringLiteral("o''clock")));
        QVERIFY(quoted.contains(QStringLiteral("hr''1")));
    }
}

void WorkbenchRegressionTest::testSprintAVFeatures() {
    // AV1: SQL Server DROP COLUMN drops default constraint first
    {
        const QString dropDef = quesail::buildSqlServerDropDefaultConstraintSql(
            QStringLiteral("[dbo].[orders]"), QStringLiteral("status"));
        QVERIFY(dropDef.contains(QStringLiteral("sys.default_constraints")));
        QVERIFY(dropDef.contains(QStringLiteral("QUOTENAME(@df)")));

        quesail::ConnectionProfile mssql;
        mssql.driver = quesail::DatabaseKind::SQLServer;
        quesail::TableDefinition before;
        before.exists = true;
        before.node.schema = QStringLiteral("dbo");
        before.node.object = QStringLiteral("orders");
        quesail::TableColumn cId;
        cId.originalName = cId.name = QStringLiteral("id");
        cId.type = QStringLiteral("int");
        cId.nullable = false;
        cId.primaryKey = 1;
        quesail::TableColumn cStatus;
        cStatus.originalName = cStatus.name = QStringLiteral("status");
        cStatus.type = QStringLiteral("nvarchar(32)");
        cStatus.defaultExpression = QStringLiteral("(N'active')");
        before.columns = {cId, cStatus};

        quesail::TableDefinition after = before;
        after.columns = {cId};
        const QStringList stmts = quesail::tableChangeSql(mssql, before, after);
        QCOMPARE(stmts.size(), 2);
        QVERIFY(stmts.at(0).contains(QStringLiteral("sys.default_constraints")));
        QVERIFY(stmts.at(1).contains(QStringLiteral("ALTER TABLE [dbo].[orders] DROP COLUMN [status]")));
    }

    // AV2: Copy selected grid rows as SQL UPDATE
    {
        const QStringList cols{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("score")};
        const QStringList colTypes{QStringLiteral("bigint"), QStringLiteral("text"), QStringLiteral("integer")};
        const QVector<QVector<std::optional<QVariant>>> rows = {
            {QVariant::fromValue(1), QVariant(QStringLiteral("Alice")), QVariant::fromValue(95)},
            {std::nullopt, QVariant(QStringLiteral("Bob")), QVariant::fromValue(80)},
        };
        const QString sql = quesail::ui::formatGridRowsAsSqlUpdate(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("users"), cols, colTypes, rows,
            {QStringLiteral("id")});
        QVERIFY(sql.contains(QStringLiteral("UPDATE \"users\" SET \"name\" = 'Alice', \"score\" = 95 WHERE \"id\" = 1;")));
        QVERIFY(sql.contains(QStringLiteral("UPDATE \"users\" SET \"name\" = 'Bob', \"score\" = 80 WHERE \"id\" IS NULL;")));
    }

    // AV3: MongoDB modal editor preserves structured arrays/objects and valid $oid
    {
        const QString arrText = QStringLiteral("[{\"$oid\":\"507f1f77bcf86cd799439011\"},{\"tag\":\"vip\"}]");
        const auto parsed = quesail::parseMongoEditedCellValue(arrText, true);
        QVERIFY(parsed.valid);
        QVERIFY(parsed.isStructuredJson);
        QVERIFY(parsed.value.isArray());
        QCOMPARE(parsed.value.toArray().size(), 2);
        QCOMPARE(parsed.value.toArray().at(0).toObject().value(QStringLiteral("$oid")).toString(),
                 QStringLiteral("507f1f77bcf86cd799439011"));
    }

    // AV4: PostgreSQL ALTER SUBSCRIPTION splits REFRESH PUBLICATION out of transaction block
    {
        quesail::PostgresSubscriptionChanges ch;
        ch.subscriptionName = QStringLiteral("analytics_sub");
        ch.newOwner = QStringLiteral("repl_admin");
        ch.setPublications = {QStringLiteral("pub_orders")};
        ch.setOptions = {QStringLiteral("slot_name = 'analytics_slot'")};
        ch.refreshPublication = true;

        const auto plan = quesail::buildPostgresAlterSubscriptionPlan(ch);
        QVERIFY(plan.requiresAutocommitSplit);
        QCOMPARE(plan.transactionalStatements.size(), 3);
        QVERIFY(plan.transactionalStatements.at(0).contains(QStringLiteral("OWNER TO \"repl_admin\"")));
        QVERIFY(plan.transactionalStatements.at(1).contains(QStringLiteral("WITH (refresh = false)")));
        QCOMPARE(plan.autocommitStatements,
                 (QStringList{QStringLiteral("ALTER SUBSCRIPTION \"analytics_sub\" REFRESH PUBLICATION;")}));
    }

    // AV5: Batch DROP DATABASE skips protected system databases
    {
        const auto pgPlan = quesail::buildBatchDropDatabasesSql(
            quesail::DatabaseKind::PostgreSQL,
            {QStringLiteral("app_staging"), QStringLiteral("postgres"), QStringLiteral("template1"), QStringLiteral("qa_db")});
        QCOMPARE(pgPlan.dropStatements,
                 (QStringList{QStringLiteral("DROP DATABASE IF EXISTS \"app_staging\";"),
                              QStringLiteral("DROP DATABASE IF EXISTS \"qa_db\";")}));
        QCOMPARE(pgPlan.skippedSystemDatabases, (QStringList{QStringLiteral("postgres"), QStringLiteral("template1")}));
    }

    // AV6: Redis new-key command builder across types + TTL
    {
        quesail::RedisNewKeySpec sSpec;
        sSpec.key = QStringLiteral("session:101");
        sSpec.type = QStringLiteral("string");
        sSpec.value = QStringLiteral("active");
        sSpec.ttlSeconds = 60;
        const auto sPlan = quesail::buildRedisCreateKeyCommands(sSpec);
        QVERIFY(sPlan.valid);
        QCOMPARE(sPlan.commands.size(), 1);
        QCOMPARE(sPlan.commands.at(0),
                 (QStringList{QStringLiteral("SET"), QStringLiteral("session:101"),
                              QStringLiteral("active"), QStringLiteral("EX"), QStringLiteral("60")}));

        quesail::RedisNewKeySpec hSpec;
        hSpec.key = QStringLiteral("user:1");
        hSpec.type = QStringLiteral("hash");
        hSpec.field = QStringLiteral("role");
        hSpec.value = QStringLiteral("admin");
        hSpec.ttlSeconds = 120;
        const auto hPlan = quesail::buildRedisCreateKeyCommands(hSpec);
        QVERIFY(hPlan.valid);
        QCOMPARE(hPlan.commands.size(), 2);
        QCOMPARE(hPlan.commands.at(0),
                 (QStringList{QStringLiteral("HSET"), QStringLiteral("user:1"), QStringLiteral("role"), QStringLiteral("admin")}));
        QCOMPARE(hPlan.commands.at(1),
                 (QStringList{QStringLiteral("EXPIRE"), QStringLiteral("user:1"), QStringLiteral("120")}));
    }
}

void WorkbenchRegressionTest::testSprintAVBugFixesAndRegressions() {
    // Regression AV1: Dropping a SQL Server column without default constraint omits sys.default_constraints block
    {
        quesail::ConnectionProfile mssql;
        mssql.driver = quesail::DatabaseKind::SQLServer;
        quesail::TableDefinition before;
        before.exists = true;
        before.node.schema = QStringLiteral("dbo");
        before.node.object = QStringLiteral("orders");
        quesail::TableColumn cId, cNote;
        cId.originalName = cId.name = QStringLiteral("id");
        cId.type = QStringLiteral("int");
        cId.nullable = false;
        cId.primaryKey = 1;
        cNote.originalName = cNote.name = QStringLiteral("note");
        cNote.type = QStringLiteral("nvarchar(100)");
        before.columns = {cId, cNote};
        quesail::TableDefinition after = before;
        after.columns = {cId};
        const QStringList stmts = quesail::tableChangeSql(mssql, before, after);
        QCOMPARE(stmts, (QStringList{QStringLiteral("ALTER TABLE [dbo].[orders] DROP COLUMN [note]")}));
    }

    // Regression AV2: Empty selection returns empty; single column selection still builds valid UPDATE
    {
        QVERIFY(quesail::ui::formatGridRowsAsSqlUpdate(
                    quesail::DatabaseKind::MySQL, QStringLiteral("t"), {}, {}, {})
                    .isEmpty());
        const QString singleCol = quesail::ui::formatGridRowsAsSqlUpdate(
            quesail::DatabaseKind::MySQL, QStringLiteral("t"), {QStringLiteral("flag")},
            {QStringLiteral("int")}, {{QVariant::fromValue(1)}});
        QCOMPARE(singleCol, QStringLiteral("UPDATE `t` SET `flag` = 1 WHERE `flag` = 1;\n"));
    }

    // Regression AV3: Corrupted buffer ObjectId and malformed $oid are rejected
    {
        const auto bufErr = quesail::parseMongoEditedCellValue(
            QStringLiteral("[{\"buffer\":{\"0\":80,\"11\":17}}]"), true);
        QVERIFY(!bufErr.valid);
        QVERIFY(!bufErr.error.isEmpty());

        const auto oidErr = quesail::parseMongoEditedCellValue(
            QStringLiteral("{\"$oid\":\"not-hex\"}"), true);
        QVERIFY(!oidErr.valid);
    }

    // Regression AV4 & AV5: Refresh-only requires no split; batch drop deduplicates case-insensitively
    {
        quesail::PostgresSubscriptionChanges refreshOnly;
        refreshOnly.subscriptionName = QStringLiteral("sub_a");
        refreshOnly.refreshPublication = true;
        const auto plan = quesail::buildPostgresAlterSubscriptionPlan(refreshOnly);
        QVERIFY(!plan.requiresAutocommitSplit);
        QVERIFY(plan.transactionalStatements.isEmpty());
        QCOMPARE(plan.autocommitStatements.size(), 1);

        const auto dropDedup = quesail::buildBatchDropDatabasesSql(
            quesail::DatabaseKind::MySQL,
            {QStringLiteral("demo"), QStringLiteral("DEMO"), QStringLiteral("mysql"), QStringLiteral("sys")});
        QCOMPARE(dropDedup.dropStatements, (QStringList{QStringLiteral("DROP DATABASE IF EXISTS `demo`;")}));
        QCOMPARE(dropDedup.skippedSystemDatabases, (QStringList{QStringLiteral("mysql"), QStringLiteral("sys")}));
    }

    // Regression AV6: Empty Redis value rejected unless explicitly allowed; invalid hash/zset rejected
    {
        quesail::RedisNewKeySpec emptyVal;
        emptyVal.key = QStringLiteral("k1");
        emptyVal.type = QStringLiteral("string");
        emptyVal.value = QString();
        const auto rejected = quesail::buildRedisCreateKeyCommands(emptyVal);
        QVERIFY(!rejected.valid);
        QVERIFY(!rejected.error.isEmpty());

        emptyVal.allowEmptyValue = true;
        QVERIFY(quesail::buildRedisCreateKeyCommands(emptyVal).valid);

        quesail::RedisNewKeySpec badZset;
        badZset.key = QStringLiteral("z1");
        badZset.type = QStringLiteral("zset");
        badZset.value = QStringLiteral("m1");
        badZset.score = std::numeric_limits<double>::quiet_NaN();
        QVERIFY(!quesail::buildRedisCreateKeyCommands(badZset).valid);
    }
}

void WorkbenchRegressionTest::testSprintAWFeatures() {
    // AW1: Unique sanitized XML element names (ASCII + Unicode deduplication)
    {
        const QStringList asciiUnique = quesail::sanitizeUniqueXmlElementNames(
            {QStringLiteral("user name"), QStringLiteral("user/name"),
             QStringLiteral("姓名"), QStringLiteral("地址")},
            true);
        QCOMPARE(asciiUnique,
                 (QStringList{QStringLiteral("user_name"), QStringLiteral("user_name_2"),
                              QStringLiteral("column_3"), QStringLiteral("column_4")}));

        quesail::QueryResult res;
        res.columns = {QStringLiteral("a b"), QStringLiteral("a/b")};
        res.rows = {{QStringLiteral("x"), QStringLiteral("y")}};
        const QString xml = quesail::exportQueryResultAsXml(res);
        QVERIFY(xml.contains(QStringLiteral("<a_b>x</a_b>")));
        QVERIFY(xml.contains(QStringLiteral("<a_b_2>y</a_b_2>")));
    }

    // AW2: Redshift Serverless host detection & SYS_QUERY_HISTORY active queries SQL
    {
        QVERIFY(quesail::isRedshiftServerlessHost(
            QStringLiteral("workgroup.123456.us-east-1.redshift-serverless.amazonaws.com")));
        QVERIFY(!quesail::isRedshiftServerlessHost(
            QStringLiteral("cluster1.abc.us-east-1.redshift.amazonaws.com")));
        const QString serverlessSql = quesail::buildRedshiftActiveQueriesSql(true, 100);
        QVERIFY(serverlessSql.contains(QStringLiteral("FROM sys_query_history")));
        QVERIFY(serverlessSql.contains(QStringLiteral("LIMIT 100;")));
        const QString provSql = quesail::buildRedshiftActiveQueriesSql(false, 50);
        QVERIFY(provSql.contains(QStringLiteral("FROM stv_recents")));
    }

    // AW3: PostgreSQL WITH (...) storage options emitted even without autovacuum_enabled
    {
        const QString withClause = quesail::formatPostgresTableStorageOptionsClause({
            QStringLiteral("autovacuum_vacuum_threshold=100"),
            QStringLiteral("fillfactor=80"),
            QStringLiteral("toast.autovacuum_enabled=false"),
        });
        QCOMPARE(withClause,
                 QStringLiteral("WITH (autovacuum_vacuum_threshold = 100, fillfactor = 80, toast.autovacuum_enabled = false)"));
    }

    // AW4: PostgreSQL partitioned table row & size aggregation via pg_partition_tree
    {
        const QString statsSql = quesail::buildPostgresPartitionedTableStatsSql(
            QStringLiteral("analytics"), QStringLiteral("events"));
        QVERIFY(statsSql.contains(QStringLiteral("pg_catalog.pg_partition_tree(parent.oid)")));
        QVERIFY(statsSql.contains(QStringLiteral("GREATEST(child.reltuples, 0)")));
        QVERIFY(statsSql.contains(QStringLiteral("pg_catalog.pg_total_relation_size(child.oid)")));
        QVERIFY(statsSql.contains(QStringLiteral("n.nspname = 'analytics' AND parent.relname = 'events'")));
    }

    // AW5: MySQL 9.x native VECTOR(N) type validation
    {
        const auto vecExplicit = quesail::inspectMysqlVectorColumnType(QStringLiteral("VECTOR(1536)"), 9);
        QVERIFY(vecExplicit.isVectorType);
        QVERIFY(vecExplicit.valid);
        QCOMPARE(vecExplicit.dimensions, 1536);
        QCOMPARE(vecExplicit.normalizedType, QStringLiteral("VECTOR(1536)"));

        const auto vecDefault = quesail::inspectMysqlVectorColumnType(QStringLiteral("vector"), 9);
        QVERIFY(vecDefault.isVectorType);
        QVERIFY(vecDefault.valid);
        QCOMPARE(vecDefault.dimensions, 2048);
        QCOMPARE(vecDefault.normalizedType, QStringLiteral("VECTOR(2048)"));
    }

    // AW6a: Doris SHOW CREATE TABLE index extraction
    {
        const QString dorisDdl = QStringLiteral(
            "CREATE TABLE `logs` (\n"
            "  `id` BIGINT,\n"
            "  `msg` TEXT,\n"
            "  `uid` BIGINT,\n"
            "  INDEX idx_msg (`msg`) USING INVERTED PROPERTIES(\"parser\" = \"english\") COMMENT 'fulltext idx',\n"
            "  INDEX idx_uid (`uid`) USING BITMAP\n"
            ") ENGINE=OLAP;");
        const auto idxList = quesail::parseDorisShowCreateTableIndexes(dorisDdl);
        QCOMPARE(idxList.size(), 2);
        QCOMPARE(idxList.at(0).name, QStringLiteral("idx_msg"));
        QCOMPARE(idxList.at(0).columns, (QStringList{QStringLiteral("msg")}));
        QCOMPARE(idxList.at(0).indexType, QStringLiteral("INVERTED"));
        QCOMPARE(idxList.at(0).comment, QStringLiteral("fulltext idx"));
        QCOMPARE(idxList.at(1).name, QStringLiteral("idx_uid"));
        QCOMPARE(idxList.at(1).indexType, QStringLiteral("BITMAP"));
    }

    // AW6b: PostgreSQL COPY ... (mapped columns) FROM STDIN SQL builder
    {
        const QString copySql = quesail::buildPostgresCopyFromStdinSql(
            QStringLiteral("public"), QStringLiteral("orders"),
            {QStringLiteral("id"), QStringLiteral("amount")}, true, true, QLatin1Char(','));
        QCOMPARE(copySql,
                 QStringLiteral("COPY \"public\".\"orders\" (\"id\", \"amount\") FROM STDIN WITH (FORMAT csv, HEADER true, DELIMITER ',');"));
    }
}

void WorkbenchRegressionTest::testSprintAWBugFixesAndRegressions() {
    // Regression AW1: Leading xml/digit names stay valid XML & unique
    {
        const QStringList tags = quesail::sanitizeUniqueXmlElementNames(
            {QStringLiteral("xml_id"), QStringLiteral("xml id"), QStringLiteral("123")}, true);
        QCOMPARE(tags, (QStringList{QStringLiteral("_xml_id"), QStringLiteral("_xml_id_2"), QStringLiteral("_123")}));
    }

    // Regression AW3: Invalid reloptions keys ignored; duplicate keys overwrite cleanly
    {
        QVERIFY(quesail::formatPostgresTableStorageOptionsClause({QStringLiteral("bad key=1"), QStringLiteral("noequals")}).isEmpty());
        const QString deduped = quesail::formatPostgresTableStorageOptionsClause(
            {QStringLiteral("fillfactor=70"), QStringLiteral("fillfactor=90")});
        QCOMPARE(deduped, QStringLiteral("WITH (fillfactor = 90)"));
    }

    // Regression AW4: Empty PG schema/table returns empty; single quotes escaped
    {
        QVERIFY(quesail::buildPostgresPartitionedTableStatsSql(QString(), QStringLiteral("t")).isEmpty());
        const QString quoted = quesail::buildPostgresPartitionedTableStatsSql(
            QStringLiteral("s'1"), QStringLiteral("t'2"));
        QVERIFY(quoted.contains(QStringLiteral("s''1")));
        QVERIFY(quoted.contains(QStringLiteral("t''2")));
    }

    // Regression AW5: Invalid MySQL VECTOR dimensions & MySQL < 9 version errors; non-VECTOR ignored
    {
        QVERIFY(!quesail::inspectMysqlVectorColumnType(QStringLiteral("VECTOR(0)"), 9).valid);
        QVERIFY(!quesail::inspectMysqlVectorColumnType(QStringLiteral("VECTOR(20000)"), 9).valid);
        QVERIFY(!quesail::inspectMysqlVectorColumnType(QStringLiteral("VECTOR(abc)"), 9).valid);
        const auto v8 = quesail::inspectMysqlVectorColumnType(QStringLiteral("VECTOR(512)"), 8);
        QVERIFY(v8.isVectorType);
        QVERIFY(!v8.valid);
        QVERIFY(!v8.error.isEmpty());
        QVERIFY(!quesail::inspectMysqlVectorColumnType(QStringLiteral("VARCHAR(255)"), 9).isVectorType);
    }

    // Regression AW6b: Empty PG copy table returns empty; tab delimiter escaped as E'\t'
    {
        QVERIFY(quesail::buildPostgresCopyFromStdinSql(
                    QStringLiteral("public"), QString(), {QStringLiteral("id")})
                    .isEmpty());
        const QString tsvCopy = quesail::buildPostgresCopyFromStdinSql(
            QString(), QStringLiteral("events"), {}, false, false, QLatin1Char('\t'));
        QCOMPARE(tsvCopy,
                 QStringLiteral("COPY \"events\" FROM STDIN WITH (FORMAT text, DELIMITER E'\\t');"));
    }
}

void WorkbenchRegressionTest::testSprintAXFeatures() {
    // AX1: MySQL functional index expression formatting + regular key formatting
    {
        QCOMPARE(quesail::formatMysqlIndexKeyPart(
                     quesail::DatabaseKind::MySQL, QStringLiteral("email"), {}, 64, QStringLiteral("D")),
                 QStringLiteral("`email`(64) DESC"));
        QCOMPARE(quesail::formatMysqlIndexKeyPart(
                     quesail::DatabaseKind::MySQL, {}, QStringLiteral("lower(`email`)"), {}, QStringLiteral("D")),
                 QStringLiteral("(lower(`email`)) DESC"));
    }

    // AX2: Merge consecutive single-table ALTER TABLE statements for supported dialects
    {
        const QStringList mysqlAlters{
            QStringLiteral("ALTER TABLE `users` ADD COLUMN `age` INT;"),
            QStringLiteral("ALTER TABLE `users` ADD COLUMN `bio` TEXT;"),
            QStringLiteral("ALTER TABLE `users` MODIFY COLUMN `name` VARCHAR(120);"),
            QStringLiteral("CREATE INDEX `idx_age` ON `users` (`age`);"),
            QStringLiteral("ALTER TABLE `users` DROP COLUMN `legacy`;"),
        };
        const QStringList merged = quesail::mergeSingleTableAlterStatements(
            quesail::DatabaseKind::MySQL, mysqlAlters);
        QCOMPARE(merged.size(), 3);
        QVERIFY(merged.at(0).startsWith(QStringLiteral("ALTER TABLE `users`")));
        QVERIFY(merged.at(0).contains(QStringLiteral("ADD COLUMN `age` INT,\n")));
        QVERIFY(merged.at(0).contains(QStringLiteral("MODIFY COLUMN `name` VARCHAR(120);")));
        QCOMPARE(merged.at(1), QStringLiteral("CREATE INDEX `idx_age` ON `users` (`age`);"));
        QCOMPARE(merged.at(2), QStringLiteral("ALTER TABLE `users` DROP COLUMN `legacy`;"));

        // Unsupported dialects (e.g. SQLite / SQLServer) stay unmerged
        const QStringList sqliteStmts{
            QStringLiteral("ALTER TABLE \"t\" ADD COLUMN a INT;"),
            QStringLiteral("ALTER TABLE \"t\" ADD COLUMN b INT;"),
        };
        QCOMPARE(quesail::mergeSingleTableAlterStatements(quesail::DatabaseKind::SQLite, sqliteStmts),
                 sqliteStmts);
    }

    // AX3: Safe PostgreSQL UPDATE ... FROM generator (keyed & keyless)
    {
        const auto keyed = quesail::buildPostgresUpdateFromSql(
            QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("users_stage"),
            {QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("score")},
            {QStringLiteral("id")});
        QVERIFY(keyed.hasExplicitKey);
        QVERIFY(keyed.warning.isEmpty());
        QCOMPARE(keyed.sql,
                 QStringLiteral("UPDATE \"public\".\"users\" AS t\n"
                                "SET \"name\" = s.\"name\", \"score\" = s.\"score\"\n"
                                "FROM \"public\".\"users_stage\" AS s\n"
                                "WHERE t.\"id\" = s.\"id\";"));

        const auto keyless = quesail::buildPostgresUpdateFromSql(
            QStringLiteral("public"), QStringLiteral("logs"), QStringLiteral("logs_stage"),
            {QStringLiteral("ts"), QStringLiteral("msg")});
        QVERIFY(!keyless.hasExplicitKey);
        QVERIFY(!keyless.warning.isEmpty());
        QVERIFY(!keyless.sql.contains(QStringLiteral("srcON")));
        QVERIFY(keyless.sql.contains(QStringLiteral("WHERE /* TODO: specify join condition */ t.\"ts\" = s.\"ts\";")));
    }

    // AX4: PostgreSQL database & schema size catalog SQL
    {
        const QString dbSizes = quesail::buildPostgresDatabaseSizesSql(false);
        QVERIFY(dbSizes.contains(QStringLiteral("pg_catalog.pg_database_size(d.oid)")));
        QVERIFY(dbSizes.contains(QStringLiteral("WHERE NOT d.datistemplate")));

        const QString schemaSizes = quesail::buildPostgresSchemaSizesSql(true);
        QVERIFY(schemaSizes.contains(QStringLiteral("pg_catalog.pg_total_relation_size(c.oid)")));
        QVERIFY(schemaSizes.contains(QStringLiteral("n.nspname NOT IN ('pg_catalog', 'information_schema')")));
    }

    // AX5: ClickHouse join_use_nulls = 0 catalog safety guard
    {
        QCOMPARE(quesail::ensureClickHouseCatalogSafeSettings(
                     QStringLiteral("SELECT name, type FROM system.columns FORMAT JSONEachRow;")),
                 QStringLiteral("SELECT name, type FROM system.columns SETTINGS join_use_nulls = 0 FORMAT JSONEachRow;"));
        QCOMPARE(quesail::ensureClickHouseCatalogSafeSettings(
                     QStringLiteral("SELECT name FROM system.tables SETTINGS max_threads = 2;")),
                 QStringLiteral("SELECT name FROM system.tables SETTINGS max_threads = 2, join_use_nulls = 0;"));
    }

    // AX6: Dialect-specific client application name connection properties
    {
        QCOMPARE(quesail::clientApplicationNameProperty(quesail::DatabaseKind::MySQL),
                 qMakePair(QStringLiteral("program_name"), QStringLiteral("Quesail")));
        QCOMPARE(quesail::clientApplicationNameProperty(quesail::DatabaseKind::PostgreSQL),
                 qMakePair(QStringLiteral("application_name"), QStringLiteral("Quesail")));
        QCOMPARE(quesail::clientApplicationNameProperty(quesail::DatabaseKind::SQLServer),
                 qMakePair(QStringLiteral("Application Name"), QStringLiteral("Quesail")));
        QCOMPARE(quesail::clientApplicationNameProperty(quesail::DatabaseKind::Oracle),
                 qMakePair(QStringLiteral("v$session.program"), QStringLiteral("Quesail")));
    }
}

void WorkbenchRegressionTest::testSprintAXBugFixesAndRegressions() {
    // Regression AX1: Already-parenthesized expression not double-wrapped; empty returns empty
    {
        QCOMPARE(quesail::formatMysqlIndexKeyPart(
                     quesail::DatabaseKind::MySQL, {}, QStringLiteral("(lower(`email`))")),
                 QStringLiteral("(lower(`email`))"));
        QVERIFY(quesail::formatMysqlIndexKeyPart(quesail::DatabaseKind::MySQL, {}, {}).isEmpty());
    }

    // Regression AX2: Different tables are never merged across consecutive ALTER TABLE statements
    {
        const QStringList diffTables{
            QStringLiteral("ALTER TABLE `t1` ADD COLUMN a INT;"),
            QStringLiteral("ALTER TABLE `t2` ADD COLUMN b INT;"),
        };
        QCOMPARE(quesail::mergeSingleTableAlterStatements(quesail::DatabaseKind::MySQL, diffTables),
                 diffTables);
    }

    // Regression AX3 & AX5: Empty PG UPDATE FROM rejected; idempotent join_use_nulls = 0 untouched
    {
        QVERIFY(quesail::buildPostgresUpdateFromSql(
                    QString(), QString(), QStringLiteral("src"), {QStringLiteral("a")})
                    .sql.isEmpty());
        const QString alreadySafe = QStringLiteral("SELECT * FROM system.tables SETTINGS join_use_nulls = 0;");
        QCOMPARE(quesail::ensureClickHouseCatalogSafeSettings(alreadySafe), alreadySafe);
    }

    // Regression AX6: Application name strips injection chars and truncates at 63 chars
    {
        const QString dirty(QStringLiteral("My;App\nName") + QString(80, QLatin1Char('Z')));
        const auto prop = quesail::clientApplicationNameProperty(quesail::DatabaseKind::PostgreSQL, dirty);
        QCOMPARE(prop.first, QStringLiteral("application_name"));
        QCOMPARE(prop.second.size(), 63);
        QVERIFY(!prop.second.contains(QLatin1Char(';')));
        QVERIFY(!prop.second.contains(QLatin1Char('\n')));
    }
}

void WorkbenchRegressionTest::testSprintAYFeatures() {
    // AY1: MySQL DELIMITER $$ / fallback delimiter routine wrapper
    {
        const QString wrapped = quesail::wrapMysqlRoutineWithDelimiter(
            QStringLiteral("CREATE PROCEDURE p() BEGIN SELECT 1; END;"));
        QCOMPARE(wrapped,
                 QStringLiteral("DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 1; END$$\nDELIMITER ;"));

        const QString hasDollar = quesail::wrapMysqlRoutineWithDelimiter(
            QStringLiteral("CREATE PROCEDURE p() BEGIN SELECT '$$'; END;"));
        QVERIFY(hasDollar.startsWith(QStringLiteral("DELIMITER //\n")));
        QVERIFY(hasDollar.endsWith(QStringLiteral("END//\nDELIMITER ;")));
    }

    // AY2: Sorted MySQL privileges with 8.0 dynamic privilege descriptions
    {
        const auto privs = quesail::describeAndSortMysqlPrivileges({
            QStringLiteral("select"),
            QStringLiteral("BACKUP_ADMIN"),
            QStringLiteral("SYSTEM_USER"),
            QStringLiteral("SELECT"),
            QStringLiteral("ALTER"),
        });
        QCOMPARE(privs.size(), 4);
        QCOMPARE(privs.at(0).name, QStringLiteral("ALTER"));
        QVERIFY(!privs.at(0).dynamicPrivilege);
        QCOMPARE(privs.at(1).name, QStringLiteral("BACKUP_ADMIN"));
        QVERIFY(privs.at(1).dynamicPrivilege);
        QVERIFY(!privs.at(1).description.isEmpty());
        QCOMPARE(privs.at(2).name, QStringLiteral("SELECT"));
        QVERIFY(!privs.at(2).dynamicPrivilege);
        QCOMPARE(privs.at(3).name, QStringLiteral("SYSTEM_USER"));
        QVERIFY(privs.at(3).dynamicPrivilege);
    }

    // AY3: PostgreSQL 19+ COPY ... TO STDOUT (FORMAT json, FORCE_ARRAY true)
    {
        const auto plan = quesail::buildPostgresCopyToJsonSql(
            QStringLiteral("public"), QStringLiteral("events"), 19, true,
            {QStringLiteral("id"), QStringLiteral("payload")});
        QVERIFY(plan.supported);
        QCOMPARE(plan.sql,
                 QStringLiteral("COPY \"public\".\"events\" (\"id\", \"payload\") TO STDOUT WITH (FORMAT json, FORCE_ARRAY true);"));
    }

    // AY4: PostgreSQL schema rename DDL builder
    {
        const auto pgRename = quesail::buildRenameSchemaSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("legacy"), QStringLiteral("archive"));
        QVERIFY(pgRename.supported);
        QCOMPARE(pgRename.sql, QStringLiteral("ALTER SCHEMA \"legacy\" RENAME TO \"archive\";"));
    }

    // AY5: Dameng partitioned & sub-partitioned table metadata query
    {
        const QString sql = quesail::damengTablePartitionsMetadataSql(
            QStringLiteral("SALES"), QStringLiteral("ORDERS"), true);
        QVERIFY(sql.contains(QStringLiteral("FROM ALL_TAB_PARTITIONS p")));
        QVERIFY(sql.contains(QStringLiteral("LEFT JOIN ALL_TAB_SUBPARTITIONS sp")));
        QVERIFY(sql.contains(QStringLiteral("p.TABLE_OWNER = 'SALES' AND p.TABLE_NAME = 'ORDERS'")));
    }

    // AY6a & AY6b: Extract CREATE TABLE target & batch table structure refresh planner
    {
        const auto created = quesail::extractCreatedTableFromDdl(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("/* init */\nCREATE TABLE IF NOT EXISTS \"analytics\".\"daily_stats\" (id INT);"));
        QVERIFY(created.has_value());
        QCOMPARE(created->schema, QStringLiteral("analytics"));
        QCOMPARE(created->table, QStringLiteral("daily_stats"));

        const auto tempTbl = quesail::extractCreatedTableFromDdl(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("CREATE TEMP TABLE tmp_users (id INT);"));
        QVERIFY(tempTbl.has_value());
        QVERIFY(tempTbl->schema.isEmpty());
        QCOMPARE(tempTbl->table, QStringLiteral("tmp_users"));

        QStringList manyTables;
        for (int i = 0; i < 120; ++i)
            manyTables << QStringLiteral("tbl_%1").arg(i);
        manyTables << QStringLiteral("TBL_0"); // duplicate case-insensitive
        const auto refresh = quesail::planBatchTableStructureRefresh(manyTables, 50, 2000);
        QCOMPARE(refresh.normalizedTables.size(), 120);
        QCOMPARE(refresh.batchCount, 3);
        QVERIFY(!refresh.truncated);
    }
}

void WorkbenchRegressionTest::testSprintAYBugFixesAndRegressions() {
    // Regression AY1: Already-delimited or empty DDL stays intact
    {
        const QString delimited = QStringLiteral("DELIMITER //\nCREATE PROCEDURE p() BEGIN SELECT 1; END//");
        QCOMPARE(quesail::wrapMysqlRoutineWithDelimiter(delimited), delimited);
        QVERIFY(quesail::wrapMysqlRoutineWithDelimiter(QString()).isEmpty());
    }

    // Regression AY3 & AY4: PG < 19 rejected for COPY JSON; protected schemas / MySQL rejected for ALTER SCHEMA
    {
        const auto pg18 = quesail::buildPostgresCopyToJsonSql(QStringLiteral("public"), QStringLiteral("t"), 18);
        QVERIFY(!pg18.supported);
        QVERIFY(!pg18.error.isEmpty());

        QVERIFY(!quesail::buildRenameSchemaSql(quesail::DatabaseKind::PostgreSQL,
                                               QStringLiteral("public"), QStringLiteral("public2"))
                     .supported);
        QVERIFY(!quesail::buildRenameSchemaSql(quesail::DatabaseKind::PostgreSQL,
                                               QStringLiteral("pg_catalog"), QStringLiteral("sys2"))
                     .supported);
        QVERIFY(!quesail::buildRenameSchemaSql(quesail::DatabaseKind::MySQL,
                                               QStringLiteral("old_db"), QStringLiteral("new_db"))
                     .supported);
    }

    // Regression AY5: Empty Dameng owner/table returns empty; includeSubpartitions=false skips join
    {
        QVERIFY(quesail::damengTablePartitionsMetadataSql(QString(), QStringLiteral("T")).isEmpty());
        const QString partOnly = quesail::damengTablePartitionsMetadataSql(
            QStringLiteral("HR"), QStringLiteral("EMP"), false);
        QVERIFY(partOnly.contains(QStringLiteral("FROM ALL_TAB_PARTITIONS p")));
        QVERIFY(!partOnly.contains(QStringLiteral("ALL_TAB_SUBPARTITIONS")));
    }

    // Regression AY6a & AY6b: Non-table CREATE returns nullopt; refresh caps at maxTables cleanly
    {
        QVERIFY(!quesail::extractCreatedTableFromDdl(
                     quesail::DatabaseKind::PostgreSQL, QStringLiteral("CREATE VIEW v_a AS SELECT 1;"))
                     .has_value());
        const auto capped = quesail::planBatchTableStructureRefresh(
            {QStringLiteral("t1"), QStringLiteral("t2"), QStringLiteral("t3"),
             QStringLiteral("t4"), QStringLiteral("t5"), QStringLiteral("t6")},
            2, 5);
        QVERIFY(capped.truncated);
        QCOMPARE(capped.normalizedTables.size(), 5);
        QCOMPARE(capped.batchCount, 3);
    }
}

void WorkbenchRegressionTest::testSprintAZFeatures() {
    // AZ1: PostgreSQL URL-based multi-DB re-scoping strips credentials cleanly
    {
        QString err;
        const QString rewritten = quesail::rewritePostgresUrlDatabase(
            QStringLiteral("jdbc:postgresql://alice:secret@db.internal:5433/default_db?sslmode=require"),
            QStringLiteral("analytics"), &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(rewritten,
                 QStringLiteral("jdbc:postgresql://alice@db.internal:5433/analytics?sslmode=require"));
        QVERIFY(!rewritten.contains(QStringLiteral("secret")));

        const QString nativeRewritten = quesail::rewritePostgresUrlDatabase(
            QStringLiteral("postgresql://db.internal:5432/postgres"), QStringLiteral("sales"));
        QCOMPARE(nativeRewritten, QStringLiteral("postgresql://db.internal:5432/sales"));
    }

    // AZ2: Kafka message fuzzy search & max result bounding
    {
        const QVector<quesail::KafkaMessageRecord> msgs{
            {0, 10, 1000, QStringLiteral("order-1"), QStringLiteral("created")},
            {0, 11, 2000, QStringLiteral("user-2"), QStringLiteral("order paid")},
            {1, 12, 3000, QStringLiteral("audit-3"), QStringLiteral("noop")},
            {1, 13, 4000, QStringLiteral("ORDER-4"), QStringLiteral("shipped")},
        };
        quesail::KafkaMessageFilterOptions opts;
        opts.query = QStringLiteral("order");
        opts.maxResults = 2;
        const auto res = quesail::filterKafkaMessages(msgs, opts);
        QVERIFY(res.truncated);
        QCOMPARE(res.matches.size(), 2);
        QCOMPARE(res.matches.at(0).offset, 10);
        QCOMPARE(res.matches.at(1).offset, 11);
    }

    // AZ3: Redis inline TTL human labels & persistent/expiring filters
    {
        QCOMPARE(quesail::formatRedisTtlLabel(-1), QStringLiteral("永不过期"));
        QCOMPARE(quesail::formatRedisTtlLabel(-2), QStringLiteral("不存在"));
        QCOMPARE(quesail::formatRedisTtlLabel(45), QStringLiteral("45s"));
        QCOMPARE(quesail::formatRedisTtlLabel(3665), QStringLiteral("1h 1m"));
        QCOMPARE(quesail::formatRedisTtlLabel(90000), QStringLiteral("1d 1h"));

        const QVector<quesail::RedisKeyRowSummary> rows{
            {QStringLiteral("session:1"), QStringLiteral("string"), 120, QStringLiteral("ok")},
            {QStringLiteral("config:global"), QStringLiteral("hash"), -1, QStringLiteral("4 fields")},
            {QStringLiteral("temp:cache"), QStringLiteral("string"), 7200, QStringLiteral("x")},
        };
        const auto persistent = quesail::filterRedisKeyRows(
            rows, {}, quesail::RedisTtlFilter::PersistentOnly);
        QCOMPARE(persistent.size(), 1);
        QCOMPARE(persistent.at(0).key, QStringLiteral("config:global"));

        const auto soon = quesail::filterRedisKeyRows(
            rows, {}, quesail::RedisTtlFilter::ExpiringWithinSeconds, 300);
        QCOMPARE(soon.size(), 1);
        QCOMPARE(soon.at(0).key, QStringLiteral("session:1"));
    }

    // AZ4: Preserve query tabs when disconnecting connection
    {
        const QVector<quesail::ui::WorkspaceTabCloseEntry> tabs{
            {0, QStringLiteral("p1"), true, false},
            {1, QStringLiteral("p1"), false, false},
            {2, QStringLiteral("p2"), true, false},
        };
        const auto plan = quesail::ui::planTabsOnConnectionClose(tabs, QStringLiteral("p1"), true);
        QCOMPARE(plan.size(), 3);
        QCOMPARE(plan.at(0).action, quesail::ui::TabDisconnectAction::DetachPreserveDraft);
        QCOMPARE(plan.at(1).action, quesail::ui::TabDisconnectAction::CloseTransient);
        QCOMPARE(plan.at(2).action, quesail::ui::TabDisconnectAction::KeepUntouched);
    }

    // AZ5: Per-OS-user bastion-host single-instance lock key isolation
    {
        const QString aliceA = computePerUserInstanceLockKey(QStringLiteral("Alice"), QStringLiteral("/home/alice/.quesail"));
        const QString aliceB = computePerUserInstanceLockKey(QStringLiteral("alice"), QStringLiteral("/home/alice/.quesail/"));
        const QString bob = computePerUserInstanceLockKey(QStringLiteral("bob"), QStringLiteral("/home/bob/.quesail"));
        QCOMPARE(aliceA, aliceB);
        QVERIFY(aliceA != bob);
        QVERIFY(aliceA.startsWith(QStringLiteral("quesail-user-alice-")));
    }

    // AZ6: Per-database saved SQL query directories & scoped search
    {
        const QString dirPath = quesail::buildDatabaseQueryDirectoryPath(
            QStringLiteral("/Users/demo/Queries"), QStringLiteral("prod-pg"), QStringLiteral("billing"));
        QCOMPARE(dirPath, QStringLiteral("/Users/demo/Queries/prod-pg/billing"));

        const QVector<quesail::ScopedQueryFileEntry> entries{
            {QStringLiteral("/Users/demo/Queries/prod-pg/billing/monthly_close.sql"),
             QStringLiteral("prod-pg"), QStringLiteral("billing"), {QStringLiteral("finance")}},
            {QStringLiteral("/Users/demo/Queries/prod-pg/users/audit.sql"),
             QStringLiteral("prod-pg"), QStringLiteral("users"), {QStringLiteral("finance")}},
        };
        const auto hits = quesail::searchScopedQueryFiles(
            entries, QStringLiteral("prod-pg"), QStringLiteral("billing"), QStringLiteral("finance"));
        QCOMPARE(hits.size(), 1);
        QCOMPARE(hits.at(0).database, QStringLiteral("billing"));
    }
}

void WorkbenchRegressionTest::testSprintAZBugFixesAndRegressions() {
    // Regression AZ1: Invalid DB name or non-PG URL fails safely
    {
        QString err;
        QVERIFY(quesail::rewritePostgresUrlDatabase(
                    QStringLiteral("postgresql://host:5432/db"), QStringLiteral("bad/db"), &err)
                    .isEmpty());
        QVERIFY(!err.isEmpty());
        QVERIFY(quesail::rewritePostgresUrlDatabase(
                    QStringLiteral("mysql://host:3306/db"), QStringLiteral("other"), &err)
                    .isEmpty());
    }

    // Regression AZ2: searchKey=false ignores key-only matches
    {
        const QVector<quesail::KafkaMessageRecord> msgs{
            {0, 1, 1000, QStringLiteral("needle-key"), QStringLiteral("unrelated-body")},
        };
        quesail::KafkaMessageFilterOptions opts;
        opts.query = QStringLiteral("needle");
        opts.searchKey = false;
        opts.searchValue = true;
        QVERIFY(quesail::filterKafkaMessages(msgs, opts).matches.isEmpty());
    }

    // Regression AZ4: Unsaved edits ALWAYS trigger DetachPreserveDraft even with preserveQueryTabs=false
    {
        const QVector<quesail::ui::WorkspaceTabCloseEntry> tabs{
            {0, QStringLiteral("p1"), false, true},
            {1, QStringLiteral("p1"), true, true},
        };
        const auto plan = quesail::ui::planTabsOnConnectionClose(tabs, QStringLiteral("p1"), false);
        QCOMPARE(plan.at(0).action, quesail::ui::TabDisconnectAction::DetachPreserveDraft);
        QCOMPARE(plan.at(1).action, quesail::ui::TabDisconnectAction::DetachPreserveDraft);
    }

    // Regression AZ5 & AZ6: Unsafe username bounded & path traversal neutralized
    {
        const QString longUser(QStringLiteral("u/ser name;") + QString(50, QLatin1Char('a')));
        const QString lockKey = computePerUserInstanceLockKey(longUser, QStringLiteral("/tmp/d"));
        QVERIFY(lockKey.size() <= 64);
        QVERIFY(!lockKey.contains(QLatin1Char('/')));
        QVERIFY(!lockKey.contains(QLatin1Char(';')));

        const QString safeDir = quesail::buildDatabaseQueryDirectoryPath(
            QStringLiteral("/base/queries"), QStringLiteral("../etc"), QStringLiteral("../../passwd"));
        QVERIFY(safeDir.startsWith(QStringLiteral("/base/queries/")));
        QVERIFY(!safeDir.contains(QStringLiteral("..")));
    }
}
