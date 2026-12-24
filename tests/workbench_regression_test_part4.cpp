#include "workbench_regression_test.hpp"
#include "mongo_workbench_pane.hpp"
#include <QListWidget>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTreeWidget>

void WorkbenchRegressionTest::testSprintBAFeatures() {
    // BA1: Dynamic SQL execution plan (\gexec)
    {
        const QVector<QStringList> rows{
            {QStringLiteral("1"), QStringLiteral("ANALYZE public.orders;")},
            {QStringLiteral("2"), QStringLiteral("   ")},
            {QStringLiteral("3"), QStringLiteral("-- cleanup\nDROP TABLE temp_old;")},
            {QStringLiteral("4")},
        };
        const auto plan = quesail::buildDynamicSqlExecutionPlan(
            quesail::DatabaseKind::PostgreSQL, rows, 1, 50, 1024 * 1024);
        QVERIFY(plan.valid);
        QCOMPARE(plan.statements.size(), 2);
        QCOMPARE(plan.skippedEmptyCells, 2);
        QVERIFY(!plan.truncated);
        QVERIFY(plan.hasDestructiveOrDdl);
        QVERIFY(!plan.warning.isEmpty());
    }

    // BA2: Cassandra CQL consistency level parsing, formatting & write validation
    {
        const auto lvl = quesail::parseCqlConsistencyLevel(QStringLiteral("local quorum"));
        QVERIFY(lvl.has_value());
        QCOMPARE(*lvl, quesail::CqlConsistencyLevel::LocalQuorum);
        QCOMPARE(quesail::formatCqlConsistencyLevel(*lvl), QStringLiteral("LOCAL_QUORUM"));
        QString reason;
        QVERIFY(quesail::isValidCqlWriteConsistency(*lvl, &reason));
        QVERIFY(reason.isEmpty());
        QCOMPARE(quesail::buildCqlConsistencyCommand(*lvl), QStringLiteral("CONSISTENCY LOCAL_QUORUM;"));

        const auto serial = quesail::parseCqlConsistencyLevel(QStringLiteral("SERIAL"));
        QVERIFY(serial.has_value());
        QVERIFY(!quesail::isValidCqlWriteConsistency(*serial, &reason));
        QVERIFY(!reason.isEmpty());
    }

    // BA3: ApplicationSettings persistence, bundle roundtrip & SqlEditor cursor advance
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString cfgPath = dir.filePath(QStringLiteral("settings.json"));

        ApplicationSettings s;
        s.themeMode = QStringLiteral("dark");
        s.advanceCursorOnLineComment = true;
        s.showResultTabTooltips = false;
        s.objectNavigation.showColumnNullability = true;
        s.objectNavigation.sortObjectsAlphabetically = true;
        s.objectNavigation.sortColumnsAlphabetically = false;
        s.objectNavigation.sortCaseInsensitive = false;
        saveApplicationSettings(cfgPath, s);

        const ApplicationSettings loaded = loadApplicationSettings(cfgPath);
        QVERIFY(loaded.advanceCursorOnLineComment);
        QVERIFY(!loaded.showResultTabTooltips);
        QVERIFY(loaded.objectNavigation.showColumnNullability);
        QVERIFY(loaded.objectNavigation.sortObjectsAlphabetically);
        QVERIFY(!loaded.objectNavigation.sortColumnsAlphabetically);
        QVERIFY(!loaded.objectNavigation.sortCaseInsensitive);

        const QByteArray bundle = exportSanitizedSettingsBundle(loaded);
        ApplicationSettings imported;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, imported, &err));
        QCOMPARE(imported.themeMode, QStringLiteral("dark"));
        QVERIFY(imported.advanceCursorOnLineComment);
        QVERIFY(!imported.showResultTabTooltips);

        QCOMPARE(quesail::ui::formatResultTabTooltip(QStringLiteral("SELECT * FROM t"), false), QString());
        QCOMPARE(quesail::ui::formatResultTabTooltip(QStringLiteral("SELECT  1\nFROM  t"), true, 32),
                 QStringLiteral("SELECT 1 FROM t"));
        QCOMPARE(quesail::ui::formatResultTabTooltip(QString(30, QLatin1Char('x')), true, 16),
                 QString(16, QLatin1Char('x')) + QStringLiteral("..."));

        SqlEditor ed;
        ed.setPlainText(QStringLiteral("SELECT 1;\nSELECT 2;\nSELECT 3;"));
        auto cursor = ed.textCursor();
        cursor.setPosition(3); // line 0, col 3
        ed.setTextCursor(cursor);
        ed.setAdvanceCursorOnLineComment(true);
        ed.toggleLineComment();
        QVERIFY(ed.toPlainText().startsWith(QStringLiteral("-- SELECT 1;")));
        QCOMPARE(ed.textCursor().blockNumber(), 1);
    }

    // BA4: BigQuery scheduled jobs & dataset routines INFORMATION_SCHEMA queries
    {
        quesail::BigQuerySavedQueryInspectOptions opts;
        opts.projectId = QStringLiteral("analytics-prod");
        opts.region = QStringLiteral("us");
        opts.dataset = QStringLiteral("billing_ds");
        opts.scheduledOnly = true;
        opts.lookbackDays = 14;
        opts.limit = 50;
        const QString jobsSql = quesail::buildBigQueryScheduledJobsSql(opts);
        QVERIFY(jobsSql.contains(QStringLiteral("`analytics-prod`.`region-us`.INFORMATION_SCHEMA.JOBS_BY_PROJECT")));
        QVERIFY(jobsSql.contains(QStringLiteral("scheduled_query_%")));
        QVERIFY(jobsSql.contains(QStringLiteral("destination_table.dataset_id = 'billing_ds'")));
        QVERIFY(jobsSql.contains(QStringLiteral("LIMIT 50;")));

        const QString routinesSql = quesail::buildBigQueryDatasetRoutinesSql(
            QStringLiteral("analytics-prod"), QStringLiteral("billing_ds"));
        QVERIFY(routinesSql.contains(QStringLiteral("`analytics-prod`.`billing_ds`.INFORMATION_SCHEMA.ROUTINES")));
    }

    // BA5: Consistent schema & connection resolution for opened .sql scripts
    {
        const QVector<quesail::ScriptFolderBinding> bindings{
            {QStringLiteral("/repo/sql/pg"), QStringLiteral("p_pg"), QStringLiteral("app_db"), QString{}},
        };
        const quesail::ScriptContextTarget active{
            QStringLiteral("p_pg"), QStringLiteral("app_db"), QStringLiteral("analytics")};
        const auto resolved = quesail::resolveOpenedScriptContext(
            QStringLiteral("/repo/sql/pg/report.sql"),
            bindings,
            active,
            {QStringLiteral("p_pg"), QStringLiteral("p_mysql")});
        QCOMPARE(resolved.source, quesail::ScriptContextSource::FolderBinding);
        QCOMPARE(resolved.target.profileId, QStringLiteral("p_pg"));
        QCOMPARE(resolved.target.database, QStringLiteral("app_db"));
        QCOMPARE(resolved.target.schema, QStringLiteral("analytics"));
        QVERIFY(resolved.preservedActiveSchema);

        const auto fallback = quesail::resolveOpenedScriptContext(
            QStringLiteral("/other/ad_hoc.sql"),
            bindings,
            active,
            {QStringLiteral("p_pg"), QStringLiteral("p_mysql")});
        QCOMPARE(fallback.source, quesail::ScriptContextSource::ActiveContext);
        QCOMPARE(fallback.target.schema, QStringLiteral("analytics"));
    }

    // BA6: MongoDB SSH tunnel URI rewrite & directConnection
    {
        const auto res = quesail::rewriteMongoUriForSshTunnel(
            QStringLiteral("mongodb+srv://alice:s3cr3t@cluster0.internal.net/orders?replicaSet=rs0&authSource=admin&tls=true"),
            QStringLiteral("127.0.0.1"), 27018, true);
        QVERIFY(res.valid);
        QVERIFY(res.forcedDirectConnection);
        QVERIFY(res.rewrittenUri.startsWith(QStringLiteral("mongodb://alice@127.0.0.1:27018/orders?")));
        QVERIFY(!res.rewrittenUri.contains(QStringLiteral("s3cr3t")));
        QVERIFY(!res.rewrittenUri.contains(QStringLiteral("replicaSet=")));
        QVERIFY(res.rewrittenUri.contains(QStringLiteral("directConnection=true")));
        QVERIFY(res.rewrittenUri.contains(QStringLiteral("authSource=admin")));
    }

    // BA7: Reserved keyword column name matching in editable result grid
    {
        QCOMPARE(quesail::normalizeEditableColumnLookupName(QStringLiteral("`t`.`level`")), QStringLiteral("level"));
        QCOMPARE(quesail::normalizeEditableColumnLookupName(QStringLiteral("[dbo].[order]")), QStringLiteral("order"));
        QCOMPARE(quesail::normalizeEditableColumnLookupName(QStringLiteral("\"schema\".\"GROUP\"")), QStringLiteral("GROUP"));

        quesail::TableDefinition schema;
        quesail::TableColumn c1;
        c1.name = QStringLiteral("id");
        quesail::TableColumn c2;
        c2.name = QStringLiteral("level");
        quesail::TableColumn c3;
        c3.name = QStringLiteral("Order");
        schema.columns = {c1, c2, c3};

        QCOMPARE(quesail::resolveEditableTableColumnIndex(schema, QStringLiteral("`level`"), quesail::DatabaseKind::MySQL), 1);
        QCOMPARE(quesail::resolveEditableTableColumnIndex(schema, QStringLiteral("\"t\".\"order\""), quesail::DatabaseKind::PostgreSQL), 2);
        QCOMPARE(quesail::resolveEditableTableColumnIndex(schema, QStringLiteral("missing_col")), -1);
    }

    // BA9: Navigator column nullability label & separate object/column sorting
    {
        quesail::NavigatorColumnLabelOptions opts;
        opts.showType = true;
        opts.showNullability = true;
        opts.showComment = true;
        QCOMPARE(quesail::formatNavigatorColumnLabel(QStringLiteral("status"), QStringLiteral("varchar(32)"), false, QStringLiteral("状态"), opts),
                 QStringLiteral("status (varchar(32), NOT NULL, 状态)"));
        QCOMPARE(quesail::formatNavigatorColumnLabel(QStringLiteral("note"), QStringLiteral("text"), true, QString{}, opts),
                 QStringLiteral("note (text, NULL)"));

        quesail::NavigatorSortPolicy sortPolicy;
        sortPolicy.sortObjectsAlphabetically = true;
        sortPolicy.sortColumnsAlphabetically = false;
        sortPolicy.caseInsensitive = true;

        const QStringList objects{QStringLiteral("zeta"), QStringLiteral("Alpha"), QStringLiteral("beta")};
        QCOMPARE(quesail::sortNavigatorEntries(objects, false, sortPolicy),
                 (QStringList{QStringLiteral("Alpha"), QStringLiteral("beta"), QStringLiteral("zeta")}));

        const QStringList cols{QStringLiteral("id"), QStringLiteral("user_id"), QStringLiteral("amount")};
        QCOMPARE(quesail::sortNavigatorEntries(cols, true, sortPolicy), cols);
    }

    // BA10-BA12: SQLite load_extension SQL, SQL file tab launch decision, schema-qualified COMMENT DDL
    {
        QString err;
        const QString loadSql = quesail::buildSqliteLoadExtensionSql(
            {QStringLiteral("/opt/fts/lib's_tok.so"), QStringLiteral("sqlite3_custom_fts_init")}, &err);
        QCOMPARE(loadSql, QStringLiteral("SELECT load_extension('/opt/fts/lib''s_tok.so', 'sqlite3_custom_fts_init');"));

        const auto tabDecision = quesail::decideSqlFileExecutionTarget(true, 128 * 1024, 1);
        QCOMPARE(tabDecision.target, quesail::SqlFileExecutionTarget::NewQueryTab);
        QVERIFY(tabDecision.openInNewTabAllowed);

        const QStringList ddl = quesail::buildTableCommentDdlStatements(
            quesail::DatabaseKind::Oracle,
            QStringLiteral("hr"),
            QStringLiteral("employees"),
            QStringLiteral("员工主表"),
            {{QStringLiteral("emp_no"), QStringLiteral("工号 '主键'")}},
            true);
        QCOMPARE(ddl.size(), 2);
        QVERIFY(ddl.at(0).contains(QStringLiteral("COMMENT ON TABLE \"hr\".\"employees\" IS '员工主表';")));
        QVERIFY(ddl.at(1).contains(QStringLiteral("COMMENT ON COLUMN \"hr\".\"employees\".\"emp_no\" IS '工号 ''主键''';")));
    }
}

void WorkbenchRegressionTest::testSprintBABugFixesAndRegressions() {
    // Regression BA1: Truncation & negative column index safety for \gexec
    {
        QVERIFY(!quesail::buildDynamicSqlExecutionPlan(quesail::DatabaseKind::PostgreSQL, {{QStringLiteral("SELECT 1")}}, -1).valid);
        const QVector<QStringList> rows{{QStringLiteral("SELECT 1")}, {QStringLiteral("SELECT 2")}, {QStringLiteral("SELECT 3")}};
        const auto capped = quesail::buildDynamicSqlExecutionPlan(quesail::DatabaseKind::PostgreSQL, rows, 0, 2);
        QVERIFY(capped.valid);
        QCOMPARE(capped.statements.size(), 2);
        QVERIFY(capped.truncated);
    }

    // Regression BA2/BA4/BA6: Invalid CQL consistency, BigQuery project validation, Mongo tunnel validation
    {
        QVERIFY(!quesail::parseCqlConsistencyLevel(QStringLiteral("INVALID_QUORUM")).has_value());
        quesail::BigQuerySavedQueryInspectOptions badBq;
        badBq.projectId = QStringLiteral("INVALID PROJECT!");
        QVERIFY(quesail::buildBigQueryScheduledJobsSql(badBq).isEmpty());
        QVERIFY(!quesail::rewriteMongoUriForSshTunnel(QStringLiteral("mysql://host/db"), QStringLiteral("127.0.0.1"), 27017).valid);
        QVERIFY(!quesail::rewriteMongoUriForSshTunnel(QStringLiteral("mongodb://h/db"), QStringLiteral("127.0.0.1"), 0).valid);
        const auto ipv6 = quesail::rewriteMongoUriForSshTunnel(QStringLiteral("mongodb://h/db"), QStringLiteral("::1"), 27019, false);
        QVERIFY(ipv6.valid);
        QVERIFY(ipv6.rewrittenUri.startsWith(QStringLiteral("mongodb://[::1]:27019/db")));
    }

    // Regression BA8: Stale / timed-out connection recovery diagnosis vs regular SQL syntax error
    {
        const auto mysqlGone = quesail::diagnoseStaleConnectionError(
            quesail::DatabaseKind::MySQL, QStringLiteral("2006"), QStringLiteral("MySQL server has gone away"));
        QVERIFY(mysqlGone.isStaleConnection);
        QVERIFY(mysqlGone.shouldInvalidateMetadata);
        QCOMPARE(mysqlGone.category, QStringLiteral("server_gone"));

        const auto pgAdminStop = quesail::diagnoseStaleConnectionError(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("57P01"), QStringLiteral("terminating connection due to administrator command"));
        QVERIFY(pgAdminStop.isStaleConnection);
        QVERIFY(pgAdminStop.shouldInvalidateMetadata);

        const auto sshLost = quesail::diagnoseStaleConnectionError(
            quesail::DatabaseKind::PostgreSQL, QString{}, QStringLiteral("SSH tunnel channel closed: EOF while reading"));
        QVERIFY(sshLost.isStaleConnection);
        QCOMPARE(sshLost.category, QStringLiteral("tunnel_closed"));

        const auto syntaxErr = quesail::diagnoseStaleConnectionError(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("42601"), QStringLiteral("syntax error at or near \"FROM\""));
        QVERIFY(!syntaxErr.isStaleConnection);
        QVERIFY(!syntaxErr.shouldInvalidateMetadata);
    }

    // Regression BA10-BA12: SQLite path/entry rejection, oversized SQL file forced background, GBase8c/GBase8a comment DDL
    {
        QString err;
        QVERIFY(quesail::buildSqliteLoadExtensionSql({QStringLiteral("../evil.so"), QString{}}, &err).isEmpty());
        QVERIFY(quesail::buildSqliteLoadExtensionSql({QStringLiteral("/ok/fts.dll"), QStringLiteral("bad;entry()")}, &err).isEmpty());

        const auto bigFileDecision = quesail::decideSqlFileExecutionTarget(true, 16LL * 1024 * 1024, 1, 4LL * 1024 * 1024);
        QCOMPARE(bigFileDecision.target, quesail::SqlFileExecutionTarget::BackgroundTask);
        QVERIFY(!bigFileDecision.openInNewTabAllowed);

        const QStringList gbase8c = quesail::buildTableCommentDdlStatements(
            quesail::DatabaseKind::GBase8c, QStringLiteral("fin"), QStringLiteral("ledger"), QStringLiteral("总账"),
            {{QStringLiteral("amt"), QStringLiteral("金额")}}, true);
        QCOMPARE(gbase8c.size(), 2);
        QVERIFY(gbase8c.at(1).contains(QStringLiteral("COMMENT ON COLUMN")));

        const QStringList gbase8a = quesail::buildTableCommentDdlStatements(
            quesail::DatabaseKind::GBase8a, QStringLiteral("fin"), QStringLiteral("ledger"), QStringLiteral("总账"),
            {{QStringLiteral("amt"), QStringLiteral("金额")}}, true);
        QCOMPARE(gbase8a.size(), 1);
        QVERIFY(gbase8a.at(0).contains(QStringLiteral("ALTER TABLE")));
    }
}

void WorkbenchRegressionTest::testSprintBBFeatures() {
    // BB1: Binary hex paste parser, dialect SQL literal formatter & Oracle RAW display
    {
        const auto parsed = quesail::parsePastedBinaryHex(QStringLiteral("0xdead-beef 01"));
        QVERIFY(parsed.has_value());
        QCOMPARE(*parsed, QByteArray::fromHex("deadbeef01"));

        QCOMPARE(quesail::formatBinarySqlLiteral(QByteArray::fromHex("cafe01"), quesail::DatabaseKind::Oracle),
                 QStringLiteral("HEXTORAW('CAFE01')"));
        QCOMPARE(quesail::formatBinarySqlLiteral(QByteArray::fromHex("cafe01"), quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("E'\\\\xcafe01'"));
        QCOMPARE(quesail::formatBinarySqlLiteral(QByteArray::fromHex("cafe01"), quesail::DatabaseKind::MySQL),
                 QStringLiteral("X'CAFE01'"));
        QCOMPARE(quesail::formatBinarySqlLiteral(QByteArray::fromHex("cafe01"), quesail::DatabaseKind::SQLServer),
                 QStringLiteral("0xCAFE01"));

        const QByteArray raw16 = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        QCOMPARE(quesail::formatOracleRawDisplay(raw16, false),
                 QStringLiteral("00112233445566778899AABBCCDDEEFF"));
        QCOMPARE(quesail::formatOracleRawDisplay(raw16, true),
                 QStringLiteral("00112233-4455-6677-8899-AABBCCDDEEFF"));
    }

    // BB2: Base64 / data URI image decoder
    {
        // Minimal valid 1x1 PNG bytes
        const QByteArray pngHeader = QByteArray::fromHex("89504E470D0A1A0A0000000D49484452");
        const QString uriCell = QStringLiteral("data:image/png;base64,") + QString::fromLatin1(pngHeader.toBase64());
        const auto decoded = quesail::decodeBase64ImageCell(uriCell);
        QVERIFY(decoded.valid);
        QVERIFY(decoded.hadDataUriPrefix);
        QCOMPARE(decoded.mimeType, QStringLiteral("image/png"));
        QCOMPARE(decoded.imageBytes, pngHeader);

        const QByteArray svg("<svg xmlns=\"http://www.w3.org/2000/svg\"></svg>");
        const auto svgDecoded = quesail::decodeBase64ImageCell(QString::fromLatin1(svg.toBase64()));
        QVERIFY(svgDecoded.valid);
        QVERIFY(!svgDecoded.hadDataUriPrefix);
        QCOMPARE(svgDecoded.mimeType, QStringLiteral("image/svg+xml"));
    }

    // BB3: SQLite ATTACH / DETACH DATABASE & PRAGMA database_list parsing
    {
        QString err;
        const QString attach = quesail::buildSqliteAttachDatabaseSql(
            QStringLiteral("/data/archive'2026.db"), QStringLiteral("archive_db"), &err);
        QCOMPARE(attach, QStringLiteral("ATTACH DATABASE '/data/archive''2026.db' AS \"archive_db\";"));
        const QString detach = quesail::buildSqliteDetachDatabaseSql(QStringLiteral("archive_db"), &err);
        QCOMPARE(detach, QStringLiteral("DETACH DATABASE \"archive_db\";"));

        const auto list = quesail::parseSqliteDatabaseListRows({
            {QStringLiteral("0"), QStringLiteral("main"), QStringLiteral("/data/app.db")},
            {QStringLiteral("2"), QStringLiteral("archive_db"), QStringLiteral("/data/archive.db")},
        });
        QCOMPARE(list.size(), 2);
        QVERIFY(list.at(0).isMainOrTemp);
        QVERIFY(!list.at(1).isMainOrTemp);
        QCOMPARE(list.at(1).alias, QStringLiteral("archive_db"));
    }

    // BB4: ClickHouse dictionaries SQL + HTTP proxy error unwrapping
    {
        const QString catSql = quesail::buildClickHouseDictionariesCatalogSql(QStringLiteral("analytics"));
        QVERIFY(catSql.contains(QStringLiteral("system.dictionaries")));
        QVERIFY(catSql.contains(QStringLiteral("WHERE database = 'analytics'")));

        QCOMPARE(quesail::buildClickHouseShowCreateDictionarySql(QStringLiteral("analytics"), QStringLiteral("geo_ip")),
                 QStringLiteral("SHOW CREATE DICTIONARY `analytics`.`geo_ip`;"));
        QCOMPARE(quesail::buildClickHouseReloadDictionarySql(QStringLiteral("analytics"), QStringLiteral("geo_ip")),
                 QStringLiteral("SYSTEM RELOAD DICTIONARY `analytics`.`geo_ip`;"));

        const QString unwrapped = quesail::extractClickHouseHttpErrorMessage(
            500,
            QStringLiteral("<html><body>Code: 60. DB::Exception: Table default.missing does not exist. Stack trace: 0x1</body></html>"),
            QStringLiteral("60"));
        QVERIFY(unwrapped.contains(QStringLiteral("DB::Exception: Table default.missing does not exist")));
        QVERIFY(!unwrapped.contains(QStringLiteral("<html>")));
        QVERIFY(!unwrapped.contains(QStringLiteral("Stack trace:")));
    }

    // BB5: Oracle package call target resolution
    {
        const auto twoPart = quesail::resolveOraclePackageCallTarget(
            QStringLiteral("pkg_billing.calc_tax(100, 'USD')"), QStringLiteral("HR"));
        QVERIFY(twoPart.valid);
        QCOMPARE(twoPart.schema, QStringLiteral("HR"));
        QCOMPARE(twoPart.packageName, QStringLiteral("pkg_billing"));
        QCOMPARE(twoPart.memberName, QStringLiteral("calc_tax"));

        const auto threePart = quesail::resolveOraclePackageCallTarget(
            QStringLiteral("\"FIN\".\"PKG_LEDGER\".\"POST_ENTRY\""), QStringLiteral("HR"));
        QVERIFY(threePart.valid);
        QCOMPARE(threePart.schema, QStringLiteral("FIN"));
        QCOMPARE(threePart.packageName, QStringLiteral("PKG_LEDGER"));
        QCOMPARE(threePart.memberName, QStringLiteral("POST_ENTRY"));
    }

    // BB6: Oracle NLS mapping & safe connection env vars
    {
        const auto tw = quesail::mapUiLocaleToOracleNls(QStringLiteral("zh-TW"));
        QCOMPARE(tw.nlsLanguage, QStringLiteral("TRADITIONAL CHINESE"));
        QCOMPARE(tw.nlsTerritory, QStringLiteral("TAIWAN"));
        QCOMPARE(tw.nlsLangEnv, QStringLiteral("TRADITIONAL CHINESE_TAIWAN.AL32UTF8"));

        const auto env = quesail::parseConnectionEnvVars(QStringLiteral(
            "# comment\nTZ=UTC\nNLS_DATE_FORMAT=\"YYYY-MM-DD\"\nLD_PRELOAD=/tmp/hook.so\nPATH=/evil\n"));
        QCOMPARE(env.entries.size(), 2);
        QCOMPARE(env.entries.at(0), qMakePair(QStringLiteral("TZ"), QStringLiteral("UTC")));
        QCOMPARE(env.entries.at(1), qMakePair(QStringLiteral("NLS_DATE_FORMAT"), QStringLiteral("YYYY-MM-DD")));
        QCOMPARE(env.blockedKeys, (QStringList{QStringLiteral("LD_PRELOAD"), QStringLiteral("PATH")}));
    }

    // BB7: Auto-generated / identity column filtering on INSERT
    {
        quesail::TableDefinition tbl;
        quesail::TableColumn cId;
        cId.name = QStringLiteral("id");
        cId.autoIncrement = true;
        cId.generation = QStringLiteral("GENERATED ALWAYS AS IDENTITY");
        quesail::TableColumn cName;
        cName.name = QStringLiteral("name");
        quesail::TableColumn cFull;
        cFull.name = QStringLiteral("full_label");
        cFull.generatedExpression = QStringLiteral("CONCAT(name, '')");
        tbl.columns = {cId, cName, cFull};

        const auto sel = quesail::selectInsertableColumns(
            quesail::DatabaseKind::SapHana, tbl, {999, QStringLiteral("Alice"), QStringLiteral("ignored")});
        QCOMPARE(sel.includedColumnIndices, QVector<int>({1}));
        QCOMPARE(sel.omittedAutoColumns, (QStringList{QStringLiteral("id"), QStringLiteral("full_label")}));
    }

    // BB8 & BB9: Vim motion / replace mode & editor vertical indent guide columns
    {
        const auto rWait = quesail::applyVimNormalKey(QStringLiteral("abc"), 1, quesail::VimMode::Normal, QStringLiteral("r"));
        QVERIFY(rWait.handled);
        QCOMPARE(rWait.nextMode, quesail::VimMode::PendingReplace);

        const auto replaced = quesail::applyVimNormalKey(rWait.newText, rWait.newCursorPos, rWait.nextMode, QStringLiteral("Z"));
        QVERIFY(replaced.handled);
        QCOMPARE(replaced.nextMode, quesail::VimMode::Normal);
        QCOMPARE(replaced.newText, QStringLiteral("aZc"));
        QCOMPARE(replaced.newCursorPos, 1);

        const auto guides = computeIndentGuideColumns(QStringLiteral("SELECT *\n    FROM (\n\n        SELECT 1\n    )"), 4);
        QCOMPARE(guides.size(), 5);
        QVERIFY(guides.at(0).isEmpty());
        QCOMPARE(guides.at(1), QVector<int>({4}));
        QCOMPARE(guides.at(2), QVector<int>({4})); // blank line bridges min(4, 8)
        QCOMPARE(guides.at(3), QVector<int>({4, 8}));
        QCOMPARE(guides.at(4), QVector<int>({4}));
    }

    // BB10: XML column read projection & bounded XML pretty preview
    {
        QCOMPARE(quesail::buildXmlColumnReadProjection(quesail::DatabaseKind::SQLServer, QStringLiteral("payload"), QStringLiteral("xml")),
                 QStringLiteral("CAST([payload] AS NVARCHAR(MAX)) AS [payload]"));
        QCOMPARE(quesail::buildXmlColumnReadProjection(quesail::DatabaseKind::Oracle, QStringLiteral("DOC"), QStringLiteral("SYS.XMLTYPE")),
                 QStringLiteral("CASE WHEN \"DOC\" IS NULL THEN NULL ELSE (\"DOC\").getClobVal() END AS \"DOC\""));

        bool trunc = false;
        const QString pretty = quesail::formatBoundedXmlPreview(QStringLiteral("<root><item id=\"1\">ok</item></root>"), 4096, &trunc);
        QVERIFY(!trunc);
        QVERIFY(pretty.contains(QStringLiteral("\n  <item id=\"1\">ok</item>")));
    }

    // BB11-BB15: Updater policy, NVARCHAR half-length, subtree preservation, UUID v7, presets & terminal sync
    {
        quesail::UpdateReminderPolicy pol{QStringLiteral("0.60.0"), 2000, true};
        QVERIFY(!quesail::shouldNotifyAboutUpdate(QStringLiteral("0.60.1"), pol, 1500)); // snoozed
        QVERIFY(!quesail::shouldNotifyAboutUpdate(QStringLiteral("0.60.0"), pol, 2500)); // skipped
        QVERIFY(quesail::shouldNotifyAboutUpdate(QStringLiteral("0.60.1"), pol, 2500));
        QCOMPARE(quesail::computeUpdateSnoozeDeadlineMs(1000, 7), 1000LL + 7LL * 86400LL * 1000LL);

        QCOMPARE(quesail::normalizeSqlServerCharacterMaxLength(QStringLiteral("nvarchar"), 200), 100);
        QCOMPARE(quesail::normalizeSqlServerCharacterMaxLength(QStringLiteral("varchar"), 200), 200);
        QCOMPARE(quesail::normalizeSqlServerCharacterMaxLength(QStringLiteral("nvarchar"), -1), -1);

        const auto captured = quesail::captureNavigatorSubtreeState(
            QStringLiteral("conn1"),
            {QStringLiteral("conn1"), QStringLiteral("conn1/db/public"), QStringLiteral("conn2/db")},
            QStringLiteral("conn1/db/public/orders"));
        QCOMPARE(captured.expandedNodeKeys, (QStringList{QStringLiteral("conn1/db/public")}));
        QCOMPARE(captured.activeNodeKey, QStringLiteral("conn1/db/public/orders"));
        const auto merged = quesail::mergeRestoredSubtreeExpandedKeys({QStringLiteral("conn2/db")}, captured);
        QVERIFY(merged.contains(QStringLiteral("conn1")));
        QVERIFY(merged.contains(QStringLiteral("conn1/db/public")));

        const QString uuidV7A = quesail::generateQuickUuid(quesail::QuickUuidVersion::V7, 1700000000000LL);
        const QString uuidV7B = quesail::generateQuickUuid(quesail::QuickUuidVersion::V7, 1700000005000LL);
        QCOMPARE(uuidV7A.length(), 36);
        QCOMPARE(uuidV7A.at(14), QLatin1Char('7'));
        QVERIFY(QStringLiteral("89ab").contains(uuidV7A.at(19)));
        QVERIFY(uuidV7A < uuidV7B);
        QCOMPARE(quesail::formatQuickTimestampLiteral(
                     QDateTime::fromString(QStringLiteral("2026-12-14T08:00:00Z"), Qt::ISODate),
                     quesail::DatabaseKind::Oracle, false),
                 QStringLiteral("TO_TIMESTAMP('2026-12-14 08:00:00', 'YYYY-MM-DD HH24:MI:SS')"));

        QJsonArray unsafeArr{QJsonObject{
            {QStringLiteral("label"), QStringLiteral("readonly")},
            {QStringLiteral("username"), QStringLiteral("analyst")},
            {QStringLiteral("password"), QStringLiteral("MUST_NEVER_BE_STORED")},
        }};
        QString warn;
        const auto presets = quesail::parseConnectionAccountPresets(unsafeArr, &warn);
        QCOMPARE(presets.size(), 1);
        QCOMPARE(presets.at(0).username, QStringLiteral("analyst"));
        QVERIFY(!warn.isEmpty());
        const QByteArray presetJson = QJsonDocument(quesail::serializeConnectionAccountPresets(presets)).toJson();
        QVERIFY(!presetJson.contains("\"password\""));
        QVERIFY(!presetJson.contains("MUST_NEVER_BE_STORED"));

        QVector<quesail::TerminalSessionDescriptor> targets{
            {QStringLiteral("s1"), QStringLiteral("prod-1"), true},
            {QStringLiteral("s2"), QStringLiteral("stage-1"), false},
        };
        QVERIFY(quesail::syncRenamedTerminalSessionLabel(targets, QStringLiteral("s1"), QStringLiteral("prod-primary")));
        QCOMPARE(targets.at(0).displayName, QStringLiteral("prod-primary"));
        QVERIFY(targets.at(0).selectedForBroadcast);
    }
}

void WorkbenchRegressionTest::testSprintBBBugFixesAndRegressions() {
    // Regression BB1: Reject odd-length or invalid hex strings safely
    {
        QVERIFY(!quesail::parsePastedBinaryHex(QStringLiteral("0x123")).has_value());
        QVERIFY(!quesail::parsePastedBinaryHex(QStringLiteral("not-hex-bytes")).has_value());
        QVERIFY(quesail::parsePastedBinaryHex(QStringLiteral("HEXTORAW('0A0B')")).has_value());
    }

    // Regression BB2 & BB10: Reject invalid/non-image Base64 & truncate oversized XML cleanly
    {
        QVERIFY(!quesail::decodeBase64ImageCell(QString::fromLatin1(QByteArray("just plain text").toBase64())).valid);
        QVERIFY(!quesail::decodeBase64ImageCell(QStringLiteral("!!!not_base64!!!")).valid);

        bool truncated = false;
        const QString bigXml = QStringLiteral("<root>") + QString(600, QLatin1Char('a')) + QStringLiteral("</root>");
        const QString clipped = quesail::formatBoundedXmlPreview(bigXml, 256, &truncated);
        QVERIFY(truncated);
        QVERIFY(clipped.toUtf8().size() <= 256);
    }

    // Regression BB3 & BB5: Protect SQLite main/temp and '..' traversal; reject invalid package calls
    {
        QString err;
        QVERIFY(quesail::buildSqliteAttachDatabaseSql(QStringLiteral("../secret.db"), QStringLiteral("ext"), &err).isEmpty());
        QVERIFY(quesail::buildSqliteAttachDatabaseSql(QStringLiteral("/ok.db"), QStringLiteral("main"), &err).isEmpty());
        QVERIFY(quesail::buildSqliteDetachDatabaseSql(QStringLiteral("temp"), &err).isEmpty());
        QVERIFY(!quesail::resolveOraclePackageCallTarget(QStringLiteral("only_identifier"), QStringLiteral("HR")).valid);
        QVERIFY(!quesail::resolveOraclePackageCallTarget(QStringLiteral("a.b.c.d"), QStringLiteral("HR")).valid);
    }

    // Regression BB6 & BB7: By-default identity honors explicit value, always-generated never does; blocked env vars
    {
        quesail::TableDefinition tbl;
        quesail::TableColumn cByDef;
        cByDef.name = QStringLiteral("id");
        cByDef.autoIncrement = true;
        cByDef.generation = QStringLiteral("GENERATED BY DEFAULT AS IDENTITY");
        tbl.columns = {cByDef};
        const auto withVal = quesail::selectInsertableColumns(quesail::DatabaseKind::Oracle, tbl, {42});
        QCOMPARE(withVal.includedColumnIndices, QVector<int>({0}));
        const auto withoutVal = quesail::selectInsertableColumns(quesail::DatabaseKind::Oracle, tbl, {QVariant()});
        QVERIFY(withoutVal.includedColumnIndices.isEmpty());
    }

    // Regression BB8 & BB14 & BB15: Vim Esc moves left 1 in insert mode; invalid QDateTime returns empty; empty terminal name rejected
    {
        const auto esc = quesail::applyVimNormalKey(QStringLiteral("SELECT"), 4, quesail::VimMode::Insert, QString{}, true);
        QCOMPARE(esc.nextMode, quesail::VimMode::Normal);
        QCOMPARE(esc.newCursorPos, 3);

        QVERIFY(quesail::formatQuickTimestampLiteral(QDateTime(), quesail::DatabaseKind::MySQL, false).isEmpty());

        QVector<quesail::TerminalSessionDescriptor> targets{{QStringLiteral("s1"), QStringLiteral("old"), true}};
        QVERIFY(!quesail::syncRenamedTerminalSessionLabel(targets, QStringLiteral("s1"), QStringLiteral("   ")));
        QCOMPARE(targets.at(0).displayName, QStringLiteral("old"));
    }
}

void WorkbenchRegressionTest::testSprintBCFeatures() {
    // BC1: PostgreSQL URL schema extraction & rewrite (currentSchema / search_path)
    {
        QCOMPARE(quesail::extractPostgresSchemaFromUrl(
                     QStringLiteral("postgresql://user@db.local:5432/app?currentSchema=analytics")),
                 QStringLiteral("analytics"));
        QCOMPARE(quesail::extractPostgresSchemaFromUrl(
                     QStringLiteral("jdbc:postgresql://db.local:5432/app?options=-c%20search_path%3Dbilling%2Cpublic")),
                 QStringLiteral("billing"));

        QString err;
        const QString rewritten = quesail::rewritePostgresUrlSchema(
            QStringLiteral("postgresql://alice:s3cr3t@db.local:5432/app?sslmode=require"),
            QStringLiteral("reporting"), &err);
        QVERIFY(!rewritten.contains(QStringLiteral("s3cr3t")));
        QCOMPARE(quesail::extractPostgresSchemaFromUrl(rewritten), QStringLiteral("reporting"));
    }

    // BC2: Cell raw SQL expression edit (=NOW(), =UUID(), =DEFAULT)
    {
        const auto plainStr = quesail::evaluateCellSqlExpressionEdit(QStringLiteral("NOW()"), quesail::DatabaseKind::MySQL);
        QVERIFY(!plainStr.isExpression);

        const auto nowSqlServer = quesail::evaluateCellSqlExpressionEdit(QStringLiteral("=NOW()"), quesail::DatabaseKind::SQLServer);
        QVERIFY(nowSqlServer.isExpression && nowSqlServer.valid);
        QCOMPARE(nowSqlServer.sqlExpression, QStringLiteral("GETDATE()"));

        const auto uuidPg = quesail::evaluateCellSqlExpressionEdit(QStringLiteral("=UUID()"), quesail::DatabaseKind::PostgreSQL);
        QVERIFY(uuidPg.isExpression && uuidPg.valid);
        QCOMPARE(uuidPg.sqlExpression, QStringLiteral("GEN_RANDOM_UUID()"));

        const auto defVal = quesail::evaluateCellSqlExpressionEdit(QStringLiteral("=default"), quesail::DatabaseKind::MySQL);
        QVERIFY(defVal.valid);
        QCOMPARE(defVal.sqlExpression, QStringLiteral("DEFAULT"));
    }

    // BC3: Jinja-SQL template renderer
    {
        QHash<QString, QVariant> vars;
        vars.insert(QStringLiteral("schema"), QStringLiteral(" analytics "));
        vars.insert(QStringLiteral("include_deleted"), false);
        vars.insert(QStringLiteral("cols"), QStringList{QStringLiteral("id"), QStringLiteral("total")});
        const QString tpl = QStringLiteral(
            "{# report #}SELECT {% for c in cols %}{{ c | upper }}{% if not loop.last %}, {% endif %}{% endfor %} "
            "FROM {{ schema | trim }}.orders WHERE status = {{ env | quote }}"
            "{% if include_deleted %} AND 1=1{% else %} AND deleted_at IS NULL{% endif %};");
        vars.insert(QStringLiteral("env"), QStringLiteral("prod's"));
        const auto rendered = quesail::renderJinjaSqlTemplate(tpl, vars);
        QVERIFY(rendered.ok);
        QCOMPARE(rendered.renderedSql,
                 QStringLiteral("SELECT ID, TOTAL FROM analytics.orders WHERE status = 'prod''s' AND deleted_at IS NULL;"));
    }

    // BC4: Related data FK-graph export closure
    {
        quesail::TableDefinition users;
        users.node.name = users.node.object = QStringLiteral("users");
        quesail::TableDefinition orders;
        orders.node.name = orders.node.object = QStringLiteral("orders");
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("fk_orders_user");
        fk.columns = {QStringLiteral("user_id")};
        fk.referenceTable = QStringLiteral("users");
        fk.referenceColumns = {QStringLiteral("id")};
        orders.objects = {fk};

        const auto plan = quesail::planRelatedDataExport(
            {users, orders}, QStringLiteral("orders"), QStringLiteral("id"),
            {QStringLiteral("101"), QStringLiteral("102")}, quesail::DatabaseKind::PostgreSQL, 2, 16);
        QCOMPARE(plan.steps.size(), 2);
        QCOMPARE(plan.steps.at(0).tableName, QStringLiteral("orders"));
        QCOMPARE(plan.steps.at(1).tableName, QStringLiteral("users"));
        QVERIFY(plan.steps.at(1).selectSql.contains(QStringLiteral("SELECT * FROM \"users\" WHERE \"id\" IN (SELECT \"user_id\" FROM \"orders\"")));
    }

    // BC5 & BC6: DocumentDB IAM query & Oracle TCPS descriptor
    {
        quesail::DocumentDbIamOptions iam;
        iam.tlsEnabled = true;
        iam.retryWrites = false;
        const auto q = quesail::buildDocumentDbIamQuery(iam);
        QVERIFY(q.valid);
        QVERIFY(q.queryString.contains(QStringLiteral("authMechanism=MONGODB-AWS")));
        QVERIFY(q.queryString.contains(QStringLiteral("authSource=%24external")));
        QVERIFY(q.queryString.contains(QStringLiteral("retryWrites=false")));

        quesail::OracleTcpsConfig tcps;
        tcps.host = QStringLiteral("ora-tls.corp.local");
        tcps.port = 2484;
        tcps.serviceName = QStringLiteral("ORCLPDB1");
        tcps.serverCertDn = QStringLiteral("CN=ora-tls.corp.local");
        tcps.matchServerDn = true;
        QString err;
        const QString tns = quesail::buildOracleTcpsDescriptor(tcps, &err);
        QVERIFY(tns.contains(QStringLiteral("(PROTOCOL=TCPS)(HOST=ora-tls.corp.local)(PORT=2484)")));
        QVERIFY(tns.contains(QStringLiteral("SSL_SERVER_DN_MATCH=yes")));
        QVERIFY(!quesail::diagnoseOracleTcpsError(QStringLiteral("IO Error: Connection reset by peer")).isEmpty());
    }

    // BC7-BC9: SQLCipher header check & pragmas, DB2 z/OS SYSROUTINES, Quick Alter View
    {
        const QByteArray encryptedHeader("\x91\xf4\x12\x88\xa2\x01\xfe\x7c\x30\x11\x99\xaa\xbb\xcc\xdd\xee", 16);
        QVERIFY(quesail::looksLikeEncryptedSqliteHeader(encryptedHeader, 4096));
        QVERIFY(!quesail::looksLikeEncryptedSqliteHeader(QByteArray("SQLite format 3\0", 16), 4096));
        QString err;
        const auto pragmas = quesail::buildSqlCipherSessionPragmas({4, 256000, 4096}, &err);
        QCOMPARE(pragmas.size(), 4);
        QCOMPARE(pragmas.at(0), QStringLiteral("PRAGMA cipher_compatibility = 4;"));

        const QString db2Sql = quesail::buildDb2ZosNativeRoutineSourceSql(QStringLiteral("SYSPROC"), QStringLiteral("MY_SP"));
        QVERIFY(db2Sql.contains(QStringLiteral("SYSIBM.SYSROUTINES")));
        QVERIFY(db2Sql.contains(QStringLiteral("ORIGIN = 'Q'")));

        QCOMPARE(quesail::buildQuickAlterViewStatements(
                     quesail::DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("v_orders"), QStringLiteral("SELECT 1;")).size(), 1);
        QVERIFY(quesail::buildQuickAlterViewStatements(
                    quesail::DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("v_orders"), QStringLiteral("SELECT 1"))
                    .first().startsWith(QStringLiteral("CREATE OR ALTER VIEW")));
        QCOMPARE(quesail::buildQuickAlterViewStatements(
                     quesail::DatabaseKind::SQLite, QString{}, QStringLiteral("v_orders"), QStringLiteral("SELECT 1")).size(), 2);
    }

    // BC10-BC16: Runaway task watchdog, chunked view source, table stats, linked server skip, mysqldump DDL, Milvus filter, Kafka SOCKS5, multi-cursor paste, F2 & fixed decimal
    {
        const QDateTime now = QDateTime::fromString(QStringLiteral("2026-12-14T10:00:00Z"), Qt::ISODate);
        quesail::TaskInfo t1;
        t1.id = QStringLiteral("t1");
        t1.spec.title = QStringLiteral("Export Big Table");
        t1.state = quesail::TaskState::Cancelling;
        t1.submittedAt = now.addSecs(-30);
        const auto alerts = quesail::detectRunawayBackgroundTasks({t1}, now, 300000, 15000);
        QCOMPARE(alerts.size(), 1);
        QVERIFY(alerts.at(0).stuckCancelling);
        QVERIFY(quesail::shouldReuseOpenCursorForNextPage(true, true, true, 5000, 100000));

        QCOMPARE(quesail::assembleChunkedObjectSource({QStringLiteral("CREATE VIEW v AS "), QStringLiteral("SELECT 1")}),
                 QStringLiteral("CREATE VIEW v AS SELECT 1"));
        const auto stats = quesail::formatTableStatsCell(12500000, 1024LL * 1024 * 1024, 512LL * 1024 * 1024);
        QVERIFY(stats.exactTooltip.contains(QStringLiteral("12,500,000")));

        quesail::ConnectionProfile sqlSrv;
        sqlSrv.driver = quesail::DatabaseKind::SQLServer;
        sqlSrv.host = QStringLiteral("sql.corp.internal");
        QVERIFY(quesail::shouldEnumerateSqlServerLinkedServers(sqlSrv, false));
        QVERIFY(!quesail::shouldEnumerateSqlServerLinkedServers(sqlSrv, true));

        const QString dumpSql = QStringLiteral(
            "/*!40101 SET NAMES utf8mb4 */;\n"
            "DROP TABLE IF EXISTS `users`;\n"
            "CREATE TABLE `users` (`id` bigint NOT NULL, `note` varchar(50) DEFAULT ';') ENGINE=InnoDB;\n"
            "UNLOCK TABLES;");
        const auto dumpDdls = quesail::extractCreateTableDdlsFromMysqlDump(dumpSql);
        QCOMPARE(dumpDdls.size(), 1);
        QCOMPARE(dumpDdls.at(0).tableName, QStringLiteral("users"));

        QString err;
        const QString milvusExpr = quesail::buildMilvusFilterExpression({
            {QStringLiteral("category"), QStringLiteral("=="), QStringLiteral("tech"), {}, false},
            {QStringLiteral("score"), QStringLiteral(">="), QStringLiteral("0.85"), {}, true},
            {QStringLiteral("region"), QStringLiteral("in"), {}, {QStringLiteral("cn"), QStringLiteral("us")}, false},
        }, true, &err);
        QCOMPARE(milvusExpr, QStringLiteral("category == \"tech\" and score >= 0.85 and region in [\"cn\", \"us\"]"));

        const auto socks = quesail::buildKafkaSocksProxyConfig({QStringLiteral("127.0.0.1"), 1080, true, QStringLiteral("ops")});
        QVERIFY(socks.valid);
        QCOMPARE(socks.proxyUrl, QStringLiteral("socks5h://ops@127.0.0.1:1080"));

        const auto edits = planMultiCursorPaste({{10, 10}, {10, 10}, {25, 25}}, QStringLiteral("A\nB"));
        QCOMPARE(edits.size(), 2); // Duplicate identical carets deduplicated
        QCOMPARE(edits.at(0).text, QStringLiteral("A"));
        QCOMPARE(edits.at(1).text, QStringLiteral("B"));

        QVERIFY(quesail::ui::shouldEnterCellEditOnKey(Qt::Key_F2, Qt::NoModifier, true));
        QCOMPARE(quesail::ui::formatFixedPrecisionDecimal(QStringLiteral("1.5e-5"), 2, 8, true),
                 QStringLiteral("0.000015"));
    }
}

void WorkbenchRegressionTest::testSprintBCBugFixesAndRegressions() {
    // Regression BC1 & BC2: Invalid PG URL schema rejected; unsafe SQL expression in cell rejected
    {
        QString err;
        QVERIFY(quesail::rewritePostgresUrlSchema(QStringLiteral("postgresql://h/db"), QStringLiteral("bad;schema"), &err).isEmpty());
        QVERIFY(!quesail::evaluateCellSqlExpressionEdit(QStringLiteral("=DROP TABLE users"), quesail::DatabaseKind::MySQL).valid);
        QVERIFY(!quesail::evaluateCellSqlExpressionEdit(QStringLiteral("=NOW();SELECT 1"), quesail::DatabaseKind::MySQL).valid);
    }

    // Regression BC3 & BC5 & BC6: Unclosed Jinja tag fails cleanly; DocumentDB requires TLS; TNS parentheses blocked
    {
        QVERIFY(!quesail::renderJinjaSqlTemplate(QStringLiteral("SELECT {% if x %}1"), {}).ok);
        QVERIFY(!quesail::buildDocumentDbIamQuery({false, false, {}, {}, false}).valid);
        QString err;
        QVERIFY(quesail::buildOracleTcpsDescriptor({QStringLiteral("bad)(host"), 2484, QStringLiteral("svc"), {}, {}, false}, &err).isEmpty());
    }

    // Regression BC7 & BC10 & BC12: Non-power-of-2 SQLCipher page size rejected; cursor reuse stops at cap; Azure skips linked servers
    {
        QString err;
        QVERIFY(quesail::buildSqlCipherSessionPragmas({4, 0, 3000}, &err).isEmpty());
        QVERIFY(!quesail::shouldReuseOpenCursorForNextPage(true, true, true, 500000, 500000));
        QVERIFY(!quesail::shouldReuseOpenCursorForNextPage(true, false, true, 10, 500000));

        quesail::ConnectionProfile azure;
        azure.driver = quesail::DatabaseKind::SQLServer;
        azure.host = QStringLiteral("demo.database.windows.net");
        QVERIFY(!quesail::shouldEnumerateSqlServerLinkedServers(azure, false));
    }

    // Regression BC14 & BC15 & BC16: Invalid Milvus field rejected; bad Kafka proxy port rejected; non-editable F2 ignored & zero-pad rate formatted
    {
        QString err;
        QVERIFY(quesail::buildMilvusFilterExpression({{QStringLiteral("bad;field"), QStringLiteral("=="), QStringLiteral("x"), {}, false}}, true, &err).isEmpty());
        QVERIFY(!quesail::buildKafkaSocksProxyConfig({QStringLiteral("proxy host"), 1080, true, {}}).valid);
        QVERIFY(!quesail::buildKafkaSocksProxyConfig({QStringLiteral("127.0.0.1"), 0, true, {}}).valid);
        QVERIFY(!quesail::ui::shouldEnterCellEditOnKey(Qt::Key_F2, Qt::NoModifier, false));
        QCOMPARE(quesail::ui::formatFixedPrecisionDecimal(QStringLiteral("0.045"), 4, 6, false),
                 QStringLiteral("0.0450"));
    }
}

void WorkbenchRegressionTest::testSprintBDFeatures() {
    // BD1: Automated FK suggestion engine
    {
        quesail::TableDefinition users;
        users.node.name = users.node.object = QStringLiteral("users");
        quesail::TableColumn uId;
        uId.name = QStringLiteral("id");
        uId.type = QStringLiteral("bigint");
        uId.primaryKey = 1;
        users.columns = {uId};

        quesail::TableDefinition orders;
        orders.node.name = orders.node.object = QStringLiteral("orders");
        quesail::TableColumn oId;
        oId.name = QStringLiteral("id");
        oId.type = QStringLiteral("bigint");
        oId.primaryKey = 1;
        quesail::TableColumn oUserId;
        oUserId.name = QStringLiteral("user_id");
        oUserId.type = QStringLiteral("bigint");
        orders.columns = {oId, oUserId};

        const auto suggestions = quesail::suggestMissingForeignKeys(
            {users, orders}, quesail::DatabaseKind::PostgreSQL, 80, 50);
        QCOMPARE(suggestions.size(), 1);
        QCOMPARE(suggestions.at(0).sourceTable, QStringLiteral("orders"));
        QCOMPARE(suggestions.at(0).sourceColumn, QStringLiteral("user_id"));
        QCOMPARE(suggestions.at(0).targetTable, QStringLiteral("users"));
        QCOMPARE(suggestions.at(0).confidence, 95);
        QVERIFY(suggestions.at(0).alterAddSql.contains(QStringLiteral("FOREIGN KEY (\"user_id\") REFERENCES \"users\" (\"id\")")));
    }

    // BD2: ER layout undo/redo snapshot stack
    {
        quesail::er::Project proj;
        quesail::TableDefinition t1;
        t1.node.name = t1.node.object = QStringLiteral("t1");
        const auto id1 = proj.add(t1);
        proj.entities[0].position = QPointF(10.0, 20.0);

        quesail::er::LayoutUndoStack stack;
        stack.pushSnapshot(quesail::er::captureLayoutSnapshot(proj));
        proj.entities[0].position = QPointF(200.0, 300.0);

        QVERIFY(stack.canUndo());
        const auto undone = stack.undo(quesail::er::captureLayoutSnapshot(proj));
        QVERIFY(undone.has_value());
        quesail::er::applyLayoutSnapshot(proj, *undone);
        QCOMPARE(proj.entities.at(0).position->x(), 10.0);
        QVERIFY(stack.canRedo());

        const auto redone = stack.redo(quesail::er::captureLayoutSnapshot(proj));
        QVERIFY(redone.has_value());
        quesail::er::applyLayoutSnapshot(proj, *redone);
        QCOMPARE(proj.entities.at(0).position->x(), 200.0);
        Q_UNUSED(id1);
    }

    // BD3: MRU Ctrl+Tab switcher & disambiguated tab titles
    {
        quesail::ui::MruTabOrder mru;
        mru.recordActivation(1);
        mru.recordActivation(2);
        mru.recordActivation(3); // order: [3, 2, 1]
        QCOMPARE(mru.nextTab(3, 1), 2);
        QCOMPARE(mru.nextTab(3, -1), 1);

        const QStringList titles = quesail::ui::computeDisambiguatedTabTitles({
            {QStringLiteral("users"), QStringLiteral("prod_db"), QStringLiteral("pg-prod")},
            {QStringLiteral("users"), QStringLiteral("stage_db"), QStringLiteral("pg-prod")},
            {QStringLiteral("orders"), QStringLiteral("prod_db"), QStringLiteral("pg-prod")},
        });
        QCOMPARE(titles.at(0), QStringLiteral("users (prod_db)"));
        QCOMPARE(titles.at(1), QStringLiteral("users (stage_db)"));
        QCOMPARE(titles.at(2), QStringLiteral("orders"));
    }

    // BD4: Pre-execution crash-recovery draft persistence
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::PreExecutionRecoveryDraft draft{
            QStringLiteral("tab-9"), QStringLiteral("pg1"), QStringLiteral("app"),
            QStringLiteral("public"), QStringLiteral("UPDATE t SET ok = true;"), 1700000000123LL};
        QString err;
        QVERIFY(quesail::savePreExecutionRecoveryDraft(dir.path(), draft, 1024 * 1024, &err));
        const auto loaded = quesail::loadPreExecutionRecoveryDraft(dir.path(), QStringLiteral("tab-9"));
        QVERIFY(loaded.has_value());
        QCOMPARE(loaded->sql, draft.sql);
        QVERIFY(quesail::clearPreExecutionRecoveryDraft(dir.path(), QStringLiteral("tab-9")));
        QVERIFY(!quesail::loadPreExecutionRecoveryDraft(dir.path(), QStringLiteral("tab-9")).has_value());
    }

    // BD5 & BD6 & BD7: Pinned objects, connected-only filter, PG paginated schemas, filter restore & context switch
    {
        QVector<quesail::PinnedCatalogObject> pins;
        const quesail::PinnedCatalogObject tbl{QStringLiteral("p1"), QStringLiteral("db"), QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("table"), QStringLiteral("orders")};
        QVERIFY(quesail::togglePinnedCatalogObject(pins, tbl));
        QCOMPARE(pins.size(), 1);
        const auto parsed = quesail::parsePinnedCatalogObjects(quesail::serializePinnedCatalogObjects(pins));
        QCOMPARE(parsed.size(), 1);
        QVERIFY(!quesail::togglePinnedCatalogObject(pins, tbl));
        QVERIFY(pins.isEmpty());

        quesail::ConnectionProfile c1, c2;
        c1.id = QStringLiteral("p1");
        c2.id = QStringLiteral("p2");
        QCOMPARE(quesail::filterQuerySelectorProfiles({c1, c2}, {QStringLiteral("p2")}, true).size(), 1);

        const QString pgSchemas = quesail::buildPostgresSchemasCatalogSql({true, false, false, QStringLiteral("sales"), 100, 200});
        QVERIFY(pgSchemas.contains(QStringLiteral("ILIKE '%sales%'")));
        QVERIFY(pgSchemas.contains(QStringLiteral("LIMIT 100 OFFSET 200;")));

        quesail::ui::GridFilterRestoreHistory hist;
        hist.recordClearedFilter(QStringLiteral("status = 'active'"));
        QCOMPARE(hist.popLastClearedFilter(), QStringLiteral("status = 'active'"));
        QVERIFY(!hist.canRestore());

        QStandardItemModel model(2, 3);
        model.setItem(0, 0, new QStandardItem(QStringLiteral("1")));
        model.setItem(1, 0, new QStandardItem(QStringLiteral("2")));
        model.setItem(0, 1, new QStandardItem(QStringLiteral("<NULL>")));
        model.setItem(0, 2, new QStandardItem(QStringLiteral("x")));
        QCOMPARE(quesail::ui::findAllNullColumnIndices(&model), QVector<int>({1}));

        const auto transferred = quesail::resolveContextAfterDataSourceSwitch(
            {QStringLiteral("orders"), QStringLiteral("analytics")},
            {QStringLiteral("Orders"), QStringLiteral("postgres")},
            {QStringLiteral("public"), QStringLiteral("Analytics")},
            {QStringLiteral("postgres"), QStringLiteral("public")});
        QVERIFY(transferred.preservedDatabase && transferred.preservedSchema);
        QCOMPARE(transferred.database, QStringLiteral("Orders"));
        QCOMPARE(transferred.schema, QStringLiteral("Analytics"));
    }

    // BD8-BD14: Redis sort, DuckDB Iceberg, Dameng dexp redaction, font chain, startup auto-connect & timeout, cloned routine & URL extractor
    {
        const auto sortedTtl = quesail::sortRedisKeyRows({
            {QStringLiteral("perm"), QStringLiteral("string"), -1, QString{}},
            {QStringLiteral("soon"), QStringLiteral("string"), 30, QString{}},
            {QStringLiteral("later"), QStringLiteral("string"), 120, QString{}},
        }, quesail::RedisKeySortField::Ttl, true);
        QCOMPARE(sortedTtl.at(0).key, QStringLiteral("soon"));
        QCOMPARE(sortedTtl.at(2).key, QStringLiteral("perm"));

        const QString iceSql = quesail::buildDuckDbIcebergQuerySql(
            QStringLiteral("s3://warehouse/orders"), quesail::DuckDbIcebergQueryKind::Snapshots, 200);
        QCOMPARE(iceSql, QStringLiteral("SELECT * FROM iceberg_snapshots('s3://warehouse/orders') LIMIT 200;"));

        const auto dexp = quesail::formatDamengDexpUserIdArg({
            QStringLiteral("SYSDBA"), QStringLiteral("p@ss/w\"ord:1"), QStringLiteral("10.0.0.5"), 5236});
        QVERIFY(dexp.valid);
        QVERIFY(dexp.cliArgument.contains(QStringLiteral("\"\"\"p@ss/w\\\"ord:1\"\"\"")));
        QVERIFY(!dexp.redactedPreview.contains(QStringLiteral("p@ss")));
        QCOMPARE(dexp.redactedPreview, QStringLiteral("USERID=SYSDBA/******@10.0.0.5:5236"));

        const QStringList fonts = parseEditorFontFamilyChain(
            QStringLiteral("'JetBrains Mono', \"PingFang SC\", jetbrains mono, Menlo"));
        QCOMPARE(fonts, (QStringList{QStringLiteral("JetBrains Mono"), QStringLiteral("PingFang SC"), QStringLiteral("Menlo")}));

        quesail::ConnectionProfile pgProf;
        pgProf.driver = quesail::DatabaseKind::PostgreSQL;
        QVERIFY(!quesail::canAutoConnectProfileOnStartup(pgProf, true, false));
        QVERIFY(quesail::canAutoConnectProfileOnStartup(pgProf, true, true));

        const auto advice = quesail::recommendTimeoutAdjustment(15, QStringLiteral("ORA-12170: TNS:Connect timeout occurred"));
        QVERIFY(advice.isTimeoutError);
        QCOMPARE(advice.recommendedTimeoutSeconds, 30);

        const QString cloneName = quesail::nextClonedRoutineName(
            QStringLiteral("sp_sync"), {QStringLiteral("sp_sync"), QStringLiteral("SP_SYNC_COPY")});
        QCOMPARE(cloneName, QStringLiteral("sp_sync_copy_2"));
        const QString clonedDdl = quesail::rewriteClonedRoutineDdl(
            quesail::DatabaseKind::MySQL,
            QStringLiteral("CREATE PROCEDURE `hr`.`sp_sync`(IN p_id INT) BEGIN SELECT p_id; END"),
            QStringLiteral("sp_sync"), cloneName);
        QVERIFY(clonedDdl.contains(QStringLiteral("CREATE PROCEDURE `hr`.`sp_sync_copy_2`(")));
        QVERIFY(quesail::requiresRoutineSaveConfirmation(true, true, true));

        const QStringList urls = quesail::extractUrlsFromStructuredCell(
            QStringLiteral("{\"items\":[{\"link\":\"https:\\/\\/docs.example.com\\/a?x=1\"},{\"link\":\"https://api.example.com/v2\"}]}"));
        QCOMPARE(urls, (QStringList{QStringLiteral("https://docs.example.com/a?x=1"), QStringLiteral("https://api.example.com/v2")}));
    }
}

void WorkbenchRegressionTest::testSprintBDBugFixesAndRegressions() {
    // Regression BD1: Already-declared FK must NOT be suggested again
    {
        quesail::TableDefinition users, orders;
        users.node.name = users.node.object = QStringLiteral("users");
        orders.node.name = orders.node.object = QStringLiteral("orders");
        quesail::TableColumn pk;
        pk.name = QStringLiteral("id");
        pk.type = QStringLiteral("bigint");
        pk.primaryKey = 1;
        users.columns = {pk};
        quesail::TableColumn fkCol;
        fkCol.name = QStringLiteral("user_id");
        fkCol.type = QStringLiteral("bigint");
        orders.columns = {fkCol};
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.columns = {QStringLiteral("user_id")};
        fk.referenceTable = QStringLiteral("users");
        fk.referenceColumns = {QStringLiteral("id")};
        orders.objects = {fk};
        QVERIFY(quesail::suggestMissingForeignKeys({users, orders}, quesail::DatabaseKind::MySQL, 50, 20).isEmpty());
    }

    // Regression BD4 & BD9 & BD10: Reject oversized draft, reject Iceberg '..' traversal & invalid dexp port
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QString err;
        quesail::PreExecutionRecoveryDraft bigDraft{QStringLiteral("t1"), {}, {}, {}, QString(2048, QLatin1Char('a')), 1};
        QVERIFY(!quesail::savePreExecutionRecoveryDraft(dir.path(), bigDraft, 1024, &err));
        QVERIFY(quesail::buildDuckDbIcebergQuerySql(QStringLiteral("../../etc/passwd"), quesail::DuckDbIcebergQueryKind::ScanData, 10, &err).isEmpty());
        QVERIFY(!quesail::formatDamengDexpUserIdArg({QStringLiteral("u"), QStringLiteral("p"), QStringLiteral("127.0.0.1"), 0}).valid);
    }

    // Regression BD12 & BD13: Embedded SQLite auto-connects; non-modified routine requires no confirm; unmodified save returns false if confirm disabled
    {
        quesail::ConnectionProfile sqliteProf;
        sqliteProf.driver = quesail::DatabaseKind::SQLite;
        QVERIFY(quesail::canAutoConnectProfileOnStartup(sqliteProf, true, false));
        QVERIFY(!quesail::canAutoConnectProfileOnStartup(sqliteProf, false, true));
        QVERIFY(!quesail::requiresRoutineSaveConfirmation(true, false, true));
        QVERIFY(!quesail::requiresRoutineSaveConfirmation(true, true, false));
    }
}

void WorkbenchRegressionTest::testSprintBEFeatures() {
    // BE1: AI model list HTML error detection & OpenAI/Ollama parsing + AI history persistence/search
    {
        const auto htmlErr = quesail::parseAiModelListResponse(
            QByteArray("<!DOCTYPE html><html><head><title>Login Required</title></head><body>SSO</body></html>"), 401);
        QVERIFY(!htmlErr.ok);
        QVERIFY(htmlErr.receivedHtmlInsteadOfJson);
        QVERIFY(htmlErr.error.contains(QStringLiteral("Login Required")));

        const auto parsedModels = quesail::parseAiModelListResponse(
            QByteArray(R"({"data":[{"id":"gpt-4o-mini"},{"id":"qwen2.5-coder:14b"}]})"), 200);
        QVERIFY(parsedModels.ok);
        QCOMPARE(parsedModels.modelIds, (QStringList{QStringLiteral("gpt-4o-mini"), QStringLiteral("qwen2.5-coder:14b")}));

        const QVector<quesail::AiHistoryEntry> hist{
            {QStringLiteral("h1"), QStringLiteral("2026-12-14T10:00:00Z"), QStringLiteral("prod-pg"),
             QStringLiteral("orders"), QStringLiteral("Find slow orders"), QStringLiteral("SELECT * FROM orders;")},
            {QStringLiteral("h2"), QStringLiteral("2026-12-14T10:01:00Z"), QStringLiteral("dev-mysql"),
             QStringLiteral("users"), QStringLiteral("Count signups"), QStringLiteral("SELECT COUNT(*) FROM users;")},
        };
        const auto roundtrip = quesail::parseAiHistoryEntries(quesail::serializeAiHistoryEntries(hist));
        QCOMPARE(roundtrip.size(), 2);
        const auto found = quesail::searchAiHistoryEntries(roundtrip, QStringLiteral("slow"), QStringLiteral("prod-pg"));
        QCOMPARE(found.size(), 1);
        QCOMPARE(found.at(0).id, QStringLiteral("h1"));
    }

    // BE2: IPv6 host authority formatting/parsing & CLI --connect parser (password stripped!)
    {
        QCOMPARE(quesail::formatHostPortAuthority(QStringLiteral("2001:db8::1"), 5432),
                 QStringLiteral("[2001:db8::1]:5432"));
        QString h;
        int p = 0;
        QVERIFY(quesail::parseHostPortAuthority(QStringLiteral("[::1]:3306"), h, p, 3306));
        QCOMPARE(h, QStringLiteral("::1"));
        QCOMPARE(p, 3306);
        QVERIFY(quesail::parseHostPortAuthority(QStringLiteral("2001:db8::42"), h, p, 5432));
        QCOMPARE(h, QStringLiteral("2001:db8::42"));
        QCOMPARE(p, 5432);

        const auto cli = quesail::parseCliConnectArguments({
            QStringLiteral("--connect"),
            QStringLiteral("postgresql://alice:topsecret@[2001:db8::1]:5433/appdb?currentSchema=analytics"),
            QStringLiteral("--read-only")
        });
        QVERIFY(cli.valid);
        QCOMPARE(cli.driver, quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(cli.host, QStringLiteral("2001:db8::1"));
        QCOMPARE(cli.port, 5433);
        QCOMPARE(cli.database, QStringLiteral("appdb"));
        QCOMPARE(cli.schema, QStringLiteral("analytics"));
        QVERIFY(cli.readOnly);
        QVERIFY(cli.strippedEmbeddedPassword);
    }

    // BE3 & BE4: Redshift Spectrum / Datashare catalog SQL & ClickHouse Nullable/LowCardinality unwrap
    {
        QVERIFY(quesail::buildRedshiftExternalSchemasSql(QStringLiteral("dev")).contains(QStringLiteral("svv_external_schemas")));
        QVERIFY(quesail::buildRedshiftExternalTablesSql(QStringLiteral("spectrum_s3")).contains(QStringLiteral("svv_external_tables")));
        QVERIFY(quesail::buildRedshiftDatasharesCatalogSql(true).contains(QStringLiteral("share_type = 'INBOUND'")));

        const auto unwrapped = quesail::unwrapOlapColumnType(QStringLiteral("LowCardinality(Nullable(Decimal(18, 4)))"));
        QVERIFY(unwrapped.lowCardinality);
        QVERIFY(unwrapped.nullable);
        QCOMPARE(unwrapped.baseType, QStringLiteral("Decimal(18, 4)"));
    }

    // BE5 & BE6: CSV quoting policy & JSON/NDJSON bulk import inference
    {
        QCOMPARE(quesail::formatCsvFieldWithPolicy(QStringLiteral("alice"), false, false, QLatin1Char(','), quesail::CsvQuotingPolicy::StringsOnly),
                 QStringLiteral("\"alice\""));
        QCOMPARE(quesail::formatCsvFieldWithPolicy(QStringLiteral("42.5"), true, false, QLatin1Char(','), quesail::CsvQuotingPolicy::StringsOnly),
                 QStringLiteral("42.5"));
        QCOMPARE(quesail::formatCsvFieldWithPolicy(QString{}, false, true, QLatin1Char(','), quesail::CsvQuotingPolicy::StringsOnly, QStringLiteral("NULL")),
                 QStringLiteral("NULL"));

        const QByteArray ndjson("{\"id\":1,\"price\":10,\"meta\":{\"ok\":true}}\n{\"id\":2,\"price\":12.5,\"name\":\"a\"}\n");
        const auto preview = quesail::parseJsonBulkImportPreview(ndjson);
        QVERIFY(preview.valid);
        QVERIFY(preview.isNdjson);
        QCOMPARE(preview.columns, (QStringList{QStringLiteral("id"), QStringLiteral("meta"), QStringLiteral("price"), QStringLiteral("name")}));
        QCOMPARE(preview.inferredTypes.at(0), QStringLiteral("INTEGER"));
        QCOMPARE(preview.inferredTypes.at(1), QStringLiteral("JSON"));
        QCOMPARE(preview.inferredTypes.at(2), QStringLiteral("DOUBLE"));
        QCOMPARE(preview.inferredTypes.at(3), QStringLiteral("TEXT"));
    }

    // BE7 & BE8 & BE9: Session temp table extraction, view source literal preservation & script label
    {
        const QString sql = QStringLiteral(
            "CREATE TEMP TABLE tmp_orders (order_id BIGINT PRIMARY KEY, total NUMERIC(12,2));\n"
            "CREATE TABLE #stage_items (item_id INT, sku VARCHAR(64));");
        const auto temps = quesail::extractSessionTempTablesFromSql(sql, quesail::DatabaseKind::SQLServer, QStringLiteral("app"), QStringLiteral("dbo"));
        QCOMPARE(temps.size(), 2);
        QCOMPARE(temps.at(0).name, QStringLiteral("tmp_orders"));
        QCOMPARE(temps.at(0).columns.size(), 2);
        QCOMPARE(temps.at(1).name, QStringLiteral("#stage_items"));

        const QString normalized = quesail::normalizeViewSourcePreservingLiterals(
            QStringLiteral("SELECT * FROM t   \r\nWHERE msg = 'keep   spaces'   \nAND note = $$line \n keep$$  "));
        QVERIFY(normalized.contains(QStringLiteral("'keep   spaces'")));
        QVERIFY(normalized.contains(QStringLiteral("$$line \n keep$$")));
        QVERIFY(!normalized.contains(QStringLiteral("t   \n")));

        QCOMPARE(quesail::formatScriptPickerEntryLabel(QStringLiteral("daily.sql"), QStringLiteral("pg-prod"), QStringLiteral("analytics"), QStringLiteral("public")),
                 QStringLiteral("daily.sql  [pg-prod / analytics.public]"));
    }

    // BE10-BE13: Oracle DB links, Quick DDL SQL, PG privilege schema filter, lazy expand, table overview, tab dedup, updater timeout & backup dir
    {
        QVERIFY(quesail::buildOracleDbLinksCatalogSql(QStringLiteral("fin"), true)
                    .contains(QStringLiteral("UPPER(OWNER) IN (UPPER('fin'), 'PUBLIC')")));
        QCOMPARE(quesail::buildQuickObjectDdlPreviewSql(quesail::DatabaseKind::MySQL, QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("table")),
                 QStringLiteral("SHOW CREATE TABLE `shop`.`orders`;"));

        const QString pgPriv = quesail::buildPostgresSchemasCatalogSql({true, false, true, {}, 200, 0});
        QVERIFY(pgPriv.contains(QStringLiteral("has_schema_privilege(current_user, n.oid, 'USAGE')")));

        QVERIFY(!quesail::shouldFetchChildrenOnNodeExpand(true, false, false));
        QVERIFY(quesail::shouldFetchChildrenOnNodeExpand(true, false, true));

        const auto overview = quesail::filterAndSortTableOverview({
            {QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("订单主表"), QStringLiteral("InnoDB"), 50000, 10485760},
            {QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("用户"), QStringLiteral("InnoDB"), 120000, 4096000},
        }, QStringLiteral("订单"), quesail::TableOverviewSortField::RowCount, false);
        QCOMPARE(overview.size(), 1);
        QCOMPARE(overview.at(0).name, QStringLiteral("orders"));

        const QString tabKey = quesail::ui::makeWorkspaceObjectTabKey(
            QStringLiteral("p1"), QStringLiteral("AppDb"), QStringLiteral("Public"), QStringLiteral("Definition"), QStringLiteral("Orders"));
        QCOMPARE(quesail::ui::findExistingWorkspaceTabByKey({QStringLiteral("other"), tabKey}, tabKey), 1);

        const auto timeouts = quesail::normalizeUpdateTransferTimeouts({100, 9999999});
        QCOMPARE(timeouts.connectTimeoutMs, 2000);
        QCOMPARE(timeouts.readTimeoutMs, 600000);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(quesail::ui::resolvePersistentBackupDirectory(QStringLiteral("/nonexistent/path/xyz"), dir.path(), QStringLiteral("/tmp")),
                 QFileInfo(dir.path()).absoluteFilePath());
    }
}

void WorkbenchRegressionTest::testSprintBEBugFixesAndRegressions() {
    // Regression BE1 & BE2: Invalid JSON model list rejected; bad CLI protocol & missing host rejected cleanly
    {
        QVERIFY(!quesail::parseAiModelListResponse(QByteArray("{not_json"), 502).ok);
        QVERIFY(!quesail::parseCliConnectArguments({QStringLiteral("--read-only")}).valid);
        QVERIFY(!quesail::parseCliConnectArguments({QStringLiteral("--connect"), QStringLiteral("ftp://host/db")}).valid);
        QVERIFY(!quesail::parseCliConnectArguments({QStringLiteral("--connect"), QStringLiteral("postgresql:///onlydb")}).valid);
    }

    // Regression BE3 & BE4: Empty Redshift schema returns empty; non-wrapped OLAP type unchanged
    {
        QVERIFY(quesail::buildRedshiftExternalTablesSql(QStringLiteral("   ")).isEmpty());
        const auto plain = quesail::unwrapOlapColumnType(QStringLiteral("UInt64"));
        QVERIFY(!plain.nullable && !plain.lowCardinality);
        QCOMPARE(plain.baseType, QStringLiteral("UInt64"));
    }

    // Regression BE5 & BE6 & BE7: CSV All quoting quotes numeric/null too; empty/bad JSON returns invalid; temp table skips CONSTRAINT lines
    {
        QCOMPARE(quesail::formatCsvFieldWithPolicy(QStringLiteral("42"), true, false, QLatin1Char(','), quesail::CsvQuotingPolicy::All),
                 QStringLiteral("\"42\""));
        QVERIFY(!quesail::parseJsonBulkImportPreview(QByteArray("   ")).valid);
        QVERIFY(!quesail::parseJsonBulkImportPreview(QByteArray("[1, 2, 3]")).valid);

        const auto temps = quesail::extractSessionTempTablesFromSql(
            QStringLiteral("CREATE TEMPORARY TABLE t1 (id INT, CONSTRAINT pk_t1 PRIMARY KEY (id));"),
            quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(temps.size(), 1);
        QCOMPARE(temps.at(0).columns.size(), 1);
    }

    // Regression BE12 & BE13: Empty profile/object returns empty key; control chars rejected in backup dir
    {
        QVERIFY(quesail::ui::makeWorkspaceObjectTabKey(QString{}, QStringLiteral("db"), QStringLiteral("s"), QStringLiteral("table"), QStringLiteral("t")).isEmpty());
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(quesail::ui::resolvePersistentBackupDirectory(QStringLiteral("/bad\npath"), dir.path(), QStringLiteral("/tmp")),
                 QFileInfo(dir.path()).absoluteFilePath());
    }
}

void WorkbenchRegressionTest::testSprintBFFeatures() {
    // BF1: PostgreSQL RLS SQL generation & MySQL schema grant wildcard escaping
    {
        const QString listSql = quesail::buildPgListPoliciesSql(QStringLiteral("public"), QStringLiteral("orders"));
        QVERIFY(listSql.contains(QStringLiteral("pg_catalog.pg_policies")));
        QVERIFY(listSql.contains(QStringLiteral("schemaname = 'public'")));
        QVERIFY(listSql.contains(QStringLiteral("tablename = 'orders'")));

        const QString enableSql = quesail::buildPgToggleRlsSql(QStringLiteral("public"), QStringLiteral("orders"), true, true);
        QVERIFY(enableSql.contains(QStringLiteral("ENABLE ROW LEVEL SECURITY")));
        QVERIFY(enableSql.contains(QStringLiteral("FORCE ROW LEVEL SECURITY")));

        quesail::PgRlsPolicyEntry pol;
        pol.policyName = QStringLiteral("tenant_isolation");
        pol.command = QStringLiteral("SELECT");
        pol.permissive = true;
        pol.roles = QStringList{QStringLiteral("app_user")};
        pol.usingExpr = QStringLiteral("tenant_id = current_setting('app.tenant_id')::int");
        const QString createSql = quesail::buildPgCreateRlsPolicySql(QStringLiteral("public"), QStringLiteral("orders"), pol);
        QVERIFY(createSql.contains(QStringLiteral("CREATE POLICY \"tenant_isolation\" ON \"public\".\"orders\"")));
        QVERIFY(createSql.contains(QStringLiteral("FOR SELECT TO \"app_user\"")));
        QVERIFY(createSql.contains(QStringLiteral("USING (tenant_id = current_setting('app.tenant_id')::int)")));

        QCOMPARE(quesail::buildPgDropRlsPolicySql(QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("tenant_isolation"), true),
                 QStringLiteral("DROP POLICY IF EXISTS \"tenant_isolation\" ON \"public\".\"orders\";"));

        QCOMPARE(quesail::escapeMysqlGrantSchemaPattern(QStringLiteral("app_prod%")),
                 QStringLiteral("app\\_prod\\%"));
        const QString grantSql = quesail::buildMysqlSchemaGrantSql(
            QStringLiteral("'alice'@'%'"), QStringLiteral("app_prod"),
            QStringList{QStringLiteral("SELECT"), QStringLiteral("INSERT")}, false, true);
        QVERIFY(grantSql.contains(QStringLiteral("ON `app\\_prod`.* TO 'alice'@'%'")));
        QVERIFY(grantSql.contains(QStringLiteral("INSERT, SELECT")) || grantSql.contains(QStringLiteral("SELECT")));
    }

    // BF2: PostgreSQL materialized view indexes introspection SQL
    {
        const QString mvIdxSql = quesail::buildPostgresMaterializedViewIndexesSql(
            QStringLiteral("analytics"), QStringLiteral("mv_daily_sales"));
        QVERIFY(mvIdxSql.contains(QStringLiteral("tbl.relkind = 'm'")));
        QVERIFY(mvIdxSql.contains(QStringLiteral("pg_catalog.pg_get_indexdef")));
        QVERIFY(mvIdxSql.contains(QStringLiteral("mv_daily_sales")));
    }

    // BF3: Result grid find-and-replace preview planner & Excel drag-fill series generator
    {
        QStandardItemModel model(3, 2);
        model.setData(model.index(0, 0), QStringLiteral("foo_1"));
        model.setData(model.index(1, 0), QStringLiteral("bar_2"));
        model.setData(model.index(2, 0), QStringLiteral("FOO_3"));
        model.setData(model.index(0, 1), QVariant()); // NULL must not be overwritten

        const auto plan = quesail::ui::planGridFindAndReplace(
            &model, QStringLiteral("foo"), QStringLiteral("baz"), false, false, 0, 100);
        QCOMPARE(plan.scannedCells, 3);
        QCOMPARE(plan.matchedCount, 2);
        QCOMPARE(plan.previewEdits.size(), 2);
        QCOMPARE(plan.previewEdits.at(0).afterText, QStringLiteral("baz_1"));
        QCOMPARE(plan.previewEdits.at(1).afterText, QStringLiteral("baz_3"));

        QCOMPARE(quesail::ui::generateExcelDragFillSeries(QStringList{QStringLiteral("10"), QStringLiteral("20")}, 5),
                 (QStringList{QStringLiteral("10"), QStringLiteral("20"), QStringLiteral("30"), QStringLiteral("40"), QStringLiteral("50")}));
        QCOMPARE(quesail::ui::generateExcelDragFillSeries(QStringList{QStringLiteral("2026-01-01"), QStringLiteral("2026-01-08")}, 3),
                 (QStringList{QStringLiteral("2026-01-01"), QStringLiteral("2026-01-08"), QStringLiteral("2026-01-15")}));
        QCOMPARE(quesail::ui::generateExcelDragFillSeries(QStringList{QStringLiteral("row_01"), QStringLiteral("row_02")}, 4),
                 (QStringList{QStringLiteral("row_01"), QStringLiteral("row_02"), QStringLiteral("row_03"), QStringLiteral("row_04")}));
    }

    // BF4 & BF5 & BF6: MySQL dump transaction flags, MONEY edit precision, structured diagnostic notice
    {
        const QStringList innodbFlags = quesail::buildMysqlDumpTransactionFlags(
            quesail::MysqlDumpConsistencyMode::Auto, QStringLiteral("InnoDB"), true, 1);
        QVERIFY(innodbFlags.contains(QStringLiteral("--single-transaction")));
        QVERIFY(!innodbFlags.contains(QStringLiteral("--lock-tables")));
        QVERIFY(innodbFlags.contains(QStringLiteral("--flush-logs")));
        QVERIFY(innodbFlags.contains(QStringLiteral("--set-gtid-purged=OFF")));

        const QStringList myisamFlags = quesail::buildMysqlDumpTransactionFlags(
            quesail::MysqlDumpConsistencyMode::Auto, QStringLiteral("MyISAM"), false, 0);
        QVERIFY(myisamFlags.contains(QStringLiteral("--lock-tables")));
        QVERIFY(!myisamFlags.contains(QStringLiteral("--single-transaction")));

        const auto m1 = quesail::parseMoneyColumnEditValue(QStringLiteral("($1,234.5678)"), 4);
        QVERIFY(m1.valid);
        QVERIFY(m1.isNegative);
        QCOMPARE(m1.normalizedDecimal, QStringLiteral("-1234.5678"));
        QCOMPARE(m1.sqlLiteral, QStringLiteral("CAST('-1234.5678' AS MONEY)"));

        const auto mLarge = quesail::parseMoneyColumnEditValue(QStringLiteral("99999999999999.1234"), 4);
        QVERIFY(mLarge.valid);
        QCOMPARE(mLarge.normalizedDecimal, QStringLiteral("99999999999999.1234"));

        quesail::ServerDiagnosticNotice notice;
        notice.severity = QStringLiteral("ERROR");
        notice.sqlState = QStringLiteral("23505");
        notice.message = QStringLiteral("duplicate key value violates unique constraint");
        notice.detail = QStringLiteral("Key (id)=(42) already exists.");
        notice.hint = QStringLiteral("Choose a distinct primary key.");
        notice.position = QStringLiteral("15");
        const QString formatted = quesail::formatServerDiagnosticNotice(notice);
        QVERIFY(formatted.contains(QStringLiteral("[ERROR 23505] duplicate key value")));
        QVERIFY(formatted.contains(QStringLiteral("Detail: Key (id)=(42)")));
        QVERIFY(formatted.contains(QStringLiteral("Hint: Choose a distinct primary key.")));
        QVERIFY(formatted.contains(QStringLiteral("Position: 15")));
    }

    // BF7 & BF8 & BF9: PHP serialized NUL-byte safe preview/round-trip, navigator filter empty-state, kubectl port-forward
    {
        QByteArray rawPhp("O:3:\"Foo\":1:{s:8:\"");
        rawPhp.append('\0');
        rawPhp.append("Foo");
        rawPhp.append('\0');
        rawPhp.append("bar\";i:1;}");
        const auto preview = quesail::inspectPhpSerializedRedisValue(rawPhp);
        QVERIFY(preview.looksLikePhpSerialized);
        QVERIFY(preview.containsNullBytes);
        QVERIFY(preview.displayPreview.contains(QStringLiteral("\\0Foo\\0bar")));
        QCOMPARE(quesail::decodePhpSerializedNulEscapes(preview.displayPreview), rawPhp);

        const auto emptyState = quesail::evaluateNavigatorEmptyFilterState(QStringLiteral("missing_tbl"), 120, 0);
        QVERIFY(emptyState.hasActiveFilter);
        QVERIFY(emptyState.shouldOfferClearFilter);
        QVERIFY(!emptyState.hintMessage.isEmpty());

        const auto merged = quesail::mergeRefreshedSchemaDropdown(
            QStringList{QStringLiteral("zeta"), QStringLiteral("public"), QStringLiteral("alpha")},
            QStringLiteral("zeta"), QStringLiteral("public"));
        QCOMPARE(merged.sortedSchemas, (QStringList{QStringLiteral("alpha"), QStringLiteral("public"), QStringLiteral("zeta")}));
        QCOMPARE(merged.selectedSchema, QStringLiteral("zeta"));
        QVERIFY(!merged.previousSelectionLost);

        quesail::KubePortForwardSpec spec;
        spec.contextName = QStringLiteral("prod-eks");
        spec.namespaceName = QStringLiteral("db");
        spec.resourceType = QStringLiteral("svc");
        spec.resourceName = QStringLiteral("pg-primary");
        spec.localPort = 15432;
        spec.remotePort = 5432;
        const auto cmd = quesail::buildKubePortForwardCommand(spec);
        QVERIFY(cmd.valid);
        QCOMPARE(cmd.arguments, (QStringList{
            QStringLiteral("--context"), QStringLiteral("prod-eks"),
            QStringLiteral("-n"), QStringLiteral("db"),
            QStringLiteral("port-forward"),
            QStringLiteral("--address"), QStringLiteral("127.0.0.1"),
            QStringLiteral("svc/pg-primary"),
            QStringLiteral("15432:5432")
        }));
    }

    // BF10 & BF11 & BF12: App idle screen-lock hashed passcode, DBF binary preview, Snippets sync bundle
    {
        const AppLockConfig lockCfg = configureAppLockPasscode(QStringLiteral("2580"), true, true, 10);
        QVERIFY(lockCfg.enabled);
        QVERIFY(lockCfg.lockOnColdStart);
        QVERIFY(!lockCfg.passcodeSaltHex.isEmpty());
        QVERIFY(!lockCfg.passcodeHashHex.isEmpty());
        QVERIFY(lockCfg.passcodeHashHex != QStringLiteral("2580"));
        QVERIFY(verifyAppLockPasscode(lockCfg, QStringLiteral("2580")));
        QVERIFY(!verifyAppLockPasscode(lockCfg, QStringLiteral("0000")));
        QVERIFY(!shouldTriggerIdleScreenLock(lockCfg, 599, false));
        QVERIFY(shouldTriggerIdleScreenLock(lockCfg, 600, false));
        QVERIFY(!shouldTriggerIdleScreenLock(lockCfg, 1200, true));

        ApplicationSettings s;
        s.appLockEnabled = true;
        s.appLockOnColdStart = true;
        s.appLockIdleMinutes = 20;
        s.autoDetectUniqueKey = false;
        s.appLockSaltHex = lockCfg.passcodeSaltHex;
        s.appLockHashHex = lockCfg.passcodeHashHex;
        const QByteArray exportedSettings = exportSanitizedSettingsBundle(s);
        ApplicationSettings importedSettings;
        QVERIFY(importSanitizedSettingsBundle(exportedSettings, importedSettings));
        QCOMPARE(importedSettings.autoDetectUniqueKey, false);
        QCOMPARE(importedSettings.appLockIdleMinutes, 20);
        QVERIFY(importedSettings.appLockHashHex.isEmpty());

        // Minimal valid DBF v3 file with 2 fields (ID Numeric 4, FLAG Logical 1) & 1 active + 1 deleted record
        QByteArray dbf(32 + 64 + 1 + 2 * 6, '\0');
        dbf[0] = 0x03;
        qToLittleEndian<quint32>(2, reinterpret_cast<uchar *>(dbf.data() + 4));
        qToLittleEndian<quint16>(97, reinterpret_cast<uchar *>(dbf.data() + 8));
        qToLittleEndian<quint16>(6, reinterpret_cast<uchar *>(dbf.data() + 10));
        memcpy(dbf.data() + 32, "ID\0\0\0\0\0\0\0\0\0", 11);
        dbf[32 + 11] = 'N';
        dbf[32 + 16] = 4;
        memcpy(dbf.data() + 64, "OK\0\0\0\0\0\0\0\0\0", 11);
        dbf[64 + 11] = 'L';
        dbf[64 + 16] = 1;
        dbf[96] = 0x0D;
        // Record 0: active ' ', ID ' 123', OK 'T' (6 bytes total)
        memcpy(dbf.data() + 97, "  123T", 6);
        // Record 1: deleted '*', ID ' 999', OK 'F' (6 bytes total)
        memcpy(dbf.data() + 103, "* 999F", 6);
        const auto dbfPreview = quesail::parseDbfPreview(dbf);
        QVERIFY(dbfPreview.valid);
        QCOMPARE(dbfPreview.fields.size(), 2);
        QCOMPARE(dbfPreview.fields.at(0).name, QStringLiteral("ID"));
        QCOMPARE(dbfPreview.rows.size(), 1);
        QCOMPARE(dbfPreview.rows.at(0), (QStringList{QStringLiteral("123"), QStringLiteral("true")}));

        quesail::QuerySnippetLibrary srcLib;
        srcLib.groups.append({QStringLiteral("g1"), QStringLiteral("p1"), QStringLiteral("db1"), QString{}, QStringLiteral("Core")});
        srcLib.snippets.append({QStringLiteral("s1"), QStringLiteral("p1"), QStringLiteral("db1"), QStringLiteral("g1"),
                                QStringLiteral("active_users"), QStringLiteral("Count"), QStringLiteral("SELECT count(*) FROM users;"), false});
        const QJsonObject syncBundle = quesail::exportSnippetsSyncBundle(srcLib, QStringLiteral("team-a"));
        quesail::QuerySnippetLibrary dstLib;
        const auto syncRes = quesail::importSnippetsSyncBundle(dstLib, syncBundle, true);
        QCOMPARE(syncRes.added, 1);
        QCOMPARE(dstLib.snippets.size(), 1);
        QCOMPARE(dstLib.snippets.at(0).name, QStringLiteral("active_users"));
    }

    // BF13 & BF14: Supavisor pooler mode validation, unified text diff, Elasticsearch search DSL
    {
        const auto poolWarn = quesail::evaluateSupabaseSupavisorPooler(
            QStringLiteral("aws-0-ap-southeast-1.pooler.supabase.com"),
            6543, QStringLiteral("postgres"), quesail::SupavisorPoolMode::Transaction);
        QVERIFY(poolWarn.isSupabasePooler);
        QCOMPARE(poolWarn.mode, quesail::SupavisorPoolMode::Transaction);
        QVERIFY(!poolWarn.usernameHasProjectRef);
        QVERIFY(!poolWarn.warnings.isEmpty());

        const auto poolOk = quesail::evaluateSupabaseSupavisorPooler(
            QStringLiteral("aws-0-us-east-1.pooler.supabase.com"),
            5432, QStringLiteral("postgres.projref123"), quesail::SupavisorPoolMode::Session);
        QVERIFY(poolOk.isSupabasePooler);
        QVERIFY(poolOk.usernameHasProjectRef);
        QVERIFY(poolOk.warnings.isEmpty());

        const auto diff = quesail::computeUnifiedTextDiff(
            QStringLiteral("line1\nold_line\nline3"),
            QStringLiteral("line1\nnew_line\nline3"),
            QStringLiteral("v1.sql"), QStringLiteral("v2.sql"));
        QCOMPARE(diff.removedLines, 1);
        QCOMPARE(diff.addedLines, 1);
        QCOMPARE(diff.unchangedLines, 2);
        QVERIFY(diff.unifiedText.contains(QStringLiteral("--- v1.sql")));
        QVERIFY(diff.unifiedText.contains(QStringLiteral("+++ v2.sql")));
        QVERIFY(diff.unifiedText.contains(QStringLiteral("-old_line")));
        QVERIFY(diff.unifiedText.contains(QStringLiteral("+new_line")));

        const QJsonObject esBody = quesail::buildElasticsearchSearchBody(
            QStringLiteral("status:500"), QStringList{QStringLiteral("@timestamp"), QStringLiteral("message")},
            QStringLiteral("@timestamp"), true, 20, 50);
        QCOMPARE(esBody.value(QStringLiteral("from")).toInt(), 20);
        QCOMPARE(esBody.value(QStringLiteral("size")).toInt(), 50);
        QCOMPARE(esBody.value(QStringLiteral("query")).toObject().value(QStringLiteral("query_string")).toObject().value(QStringLiteral("query")).toString(),
                 QStringLiteral("status:500"));
        QCOMPARE(esBody.value(QStringLiteral("_source")).toArray().size(), 2);
    }
}

void WorkbenchRegressionTest::testSprintBFBugFixesAndRegressions() {
    // Regression BF1 & BF2: Reject invalid PG/MySQL identifiers & NUL injection
    {
        bool threw = false;
        try {
            (void)quesail::buildPgDropRlsPolicySql(QStringLiteral("public"), QString(), QStringLiteral("p1"), true);
        } catch (const std::exception &) {
            threw = true;
        }
        QVERIFY(threw);

        bool threwMatView = false;
        try {
            (void)quesail::buildPostgresMaterializedViewIndexesSql(QStringLiteral("bad") + QChar::Null + QStringLiteral("s"), QStringLiteral("mv"));
        } catch (const std::exception &) {
            threwMatView = true;
        }
        QVERIFY(threwMatView);
    }

    // Regression BF3 & BF5: Find/replace honors targetColumn and cap; MONEY rejects invalid alpha & extra precision
    {
        QStandardItemModel model(2, 2);
        model.setData(model.index(0, 0), QStringLiteral("hit"));
        model.setData(model.index(0, 1), QStringLiteral("hit"));
        model.setData(model.index(1, 0), QStringLiteral("hit"));
        const auto cappedPlan = quesail::ui::planGridFindAndReplace(
            &model, QStringLiteral("hit"), QStringLiteral("done"), true, true, 0, 1);
        QCOMPARE(cappedPlan.matchedCount, 2);
        QCOMPARE(cappedPlan.previewEdits.size(), 1);
        QVERIFY(cappedPlan.capped);

        QVERIFY(!quesail::parseMoneyColumnEditValue(QStringLiteral("12.34567"), 4).valid);
        QVERIFY(!quesail::parseMoneyColumnEditValue(QStringLiteral("abc"), 4).valid);
        const auto zeroNeg = quesail::parseMoneyColumnEditValue(QStringLiteral("-0.00"), 4);
        QVERIFY(zeroNeg.valid);
        QVERIFY(!zeroNeg.isNegative);
        QCOMPARE(zeroNeg.normalizedDecimal, QStringLiteral("0.00"));
    }

    // Regression BF9 & BF10 & BF11: Reject kubectl shell injection, empty passcode unlock, truncated DBF header
    {
        quesail::KubePortForwardSpec badKube;
        badKube.resourceName = QStringLiteral("pg;rm -rf /");
        badKube.localPort = 5432;
        badKube.remotePort = 5432;
        QVERIFY(!quesail::buildKubePortForwardCommand(badKube).valid);

        const AppLockConfig emptyPassCfg = configureAppLockPasscode(QStringLiteral("   "), true, true, 5);
        QVERIFY(!emptyPassCfg.enabled);
        QVERIFY(!verifyAppLockPasscode(emptyPassCfg, QStringLiteral("anything")));

        QVERIFY(!quesail::parseDbfPreview(QByteArray("BAD")).valid);
    }

    // Regression BF12 & BF13 & BF14: Skip conflicting snippet when overwrite=false; non-Supabase host ignored; empty ES query defaults match_all
    {
        quesail::QuerySnippetLibrary lib;
        lib.snippets.append({QStringLiteral("s1"), QStringLiteral("p1"), QStringLiteral("db1"), QString{},
                             QStringLiteral("q1"), QStringLiteral("old"), QStringLiteral("SELECT 1;"), false});
        quesail::QuerySnippetLibrary updatedSrc = lib;
        updatedSrc.snippets[0].sql = QStringLiteral("SELECT 2;");
        const QJsonObject bundle = quesail::exportSnippetsSyncBundle(updatedSrc);
        const auto skipRes = quesail::importSnippetsSyncBundle(lib, bundle, false);
        QCOMPARE(skipRes.unchanged, 1);
        QCOMPARE(lib.snippets.at(0).sql, QStringLiteral("SELECT 1;"));

        const auto nonSupabase = quesail::evaluateSupabaseSupavisorPooler(
            QStringLiteral("db.internal"), 5432, QStringLiteral("postgres"), quesail::SupavisorPoolMode::None);
        QVERIFY(!nonSupabase.isSupabasePooler);
        QVERIFY(nonSupabase.warnings.isEmpty());

        const QJsonObject esMatchAll = quesail::buildElasticsearchSearchBody(QStringLiteral("   "));
        QVERIFY(esMatchAll.value(QStringLiteral("query")).toObject().contains(QStringLiteral("match_all")));
    }
}

void WorkbenchRegressionTest::testSprintBGFeatures() {
    // BG1 & BG15b: pg_cron scheduler SQL & DuckDB extension INSTALL/LOAD SQL
    {
        const QString listSql = quesail::buildPgCronListJobsSql(true);
        QVERIFY(listSql.contains(QStringLiteral("cron.job")));
        QVERIFY(listSql.contains(QStringLiteral("cron.job_run_details")));

        const QString schedSql = quesail::buildPgCronScheduleJobSql(
            QStringLiteral("nightly_vacuum"),
            QStringLiteral("0 3 * * *"),
            QStringLiteral("VACUUM ANALYZE public.events;"),
            QStringLiteral("analytics"));
        QVERIFY(schedSql.contains(QStringLiteral("cron.schedule_in_database")));
        QVERIFY(schedSql.contains(QStringLiteral("'nightly_vacuum'")));
        QCOMPARE(quesail::buildPgCronUnscheduleSql(QStringLiteral("42"), true),
                 QStringLiteral("SELECT cron.unschedule(42);"));

        const QStringList duckExt = quesail::buildDuckDbExtensionSql(
            QStringLiteral("postgres_scanner"), true, QStringLiteral("core"));
        QCOMPARE(duckExt, (QStringList{
            QStringLiteral("INSTALL postgres_scanner FROM core;"),
            QStringLiteral("LOAD postgres_scanner;")
        }));
    }

    // BG2 & BG3: FDW password redaction, PG table ACL SQL, MySQL/MariaDB roles
    {
        const QString redacted = quesail::redactPgUserMappingOptions(QStringList{
            QStringLiteral("user='alice'"),
            QStringLiteral("password='super_secret_pw'"),
            QStringLiteral("sslmode='require'")
        });
        QVERIFY(redacted.contains(QStringLiteral("user='alice'")));
        QVERIFY(redacted.contains(QStringLiteral("password='******'")));
        QVERIFY(!redacted.contains(QStringLiteral("super_secret_pw")));

        const QString grantTbl = quesail::buildPgTablePrivilegeSql(
            QStringLiteral("public"), QStringLiteral("invoices"),
            QStringLiteral("analyst"),
            QStringList{QStringLiteral("SELECT"), QStringLiteral("INSERT")},
            true, true, false);
        QVERIFY(grantTbl.contains(QStringLiteral("GRANT SELECT, INSERT ON TABLE \"public\".\"invoices\" TO \"analyst\" WITH GRANT OPTION;")));

        QVERIFY(quesail::buildMysqlListRolesSql(quesail::DatabaseKind::MariaDB).contains(QStringLiteral("is_role = 'Y'")));
        QVERIFY(quesail::buildMysqlListRolesSql(quesail::DatabaseKind::MySQL).contains(QStringLiteral("mysql.role_edges")));
        QCOMPARE(quesail::buildMysqlRoleMembershipSql(QStringLiteral("'app_ro'@'%'"), QStringLiteral("'alice'@'%'"), true, true),
                 QStringLiteral("GRANT 'app_ro'@'%' TO 'alice'@'%' WITH ADMIN OPTION;"));
        QCOMPARE(quesail::buildMysqlSetDefaultRoleSql(QStringLiteral("'alice'@'%'"), QStringList{QStringLiteral("'app_ro'@'%'")}, false, false),
                 QStringLiteral("SET DEFAULT ROLE 'app_ro'@'%' TO 'alice'@'%';"));
    }

    // BG4, BG5, BG6: Agent propose-only, multi-target execution plan, PG DO block txn check
    {
        QJsonObject policy;
        QVERIFY(!quesail::agentProposeActionOnly(policy));
        quesail::setAgentProposeActionOnly(policy, true);
        QVERIFY(quesail::agentProposeActionOnly(policy));
        QVERIFY(quesail::agentToolRequiresUserApproval(policy, QStringLiteral("run_query"), quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT 1;")));

        QVector<quesail::MultiTargetSqlTarget> targets{
            {QStringLiteral("c1"), QStringLiteral("db_dev"), false, false},
            {QStringLiteral("c2"), QStringLiteral("db_ro"), true, false},
            {QStringLiteral("c3"), QStringLiteral("db_prod"), false, true}
        };
        const auto writePlan = quesail::planMultiDatabaseSqlExecution(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("DELETE FROM audit WHERE id = 1;"), targets, false);
        QVERIFY(writePlan.allowed);
        QCOMPARE(writePlan.runnableTargets.size(), 1);
        QCOMPARE(writePlan.blockedTargets, 2);
        QVERIFY(writePlan.requiresConfirmation);

        const auto doCheck = quesail::inspectPostgresDoBlockTransactions(
            QStringLiteral("DO $$ BEGIN INSERT INTO t VALUES (1); COMMIT; END $$; DO $$ BEGIN INSERT INTO t VALUES (2); COMMIT; END $$;"));
        QCOMPARE(doCheck.doBlockCount, 2);
        QVERIFY(doCheck.containsInternalTransactionControl);
        QVERIFY(doCheck.requiresAutocommitPerBlock);
        QVERIFY(doCheck.warning.contains(QStringLiteral("2D000")));
    }

    // BG7 & BG8 & BG9: Non-printable Unicode, PostGIS spatial projection, PG partition tree & MySQL partitions, jump to column
    {
        const QString weirdText = QStringLiteral("ab") + QChar(0x0002) + QChar(0x200B) + QStringLiteral("cd") + QChar(0xFEFF);
        const auto uniReport = quesail::visualizeNonPrintableUnicode(weirdText);
        QVERIFY(uniReport.hasHiddenChars);
        QCOMPARE(uniReport.controlCharCount, 1);
        QCOMPARE(uniReport.zeroWidthCharCount, 2);
        QCOMPARE(uniReport.visualizedText, QStringLiteral("ab<0x02><ZWSP>cd<BOM>"));

        QCOMPARE(quesail::buildPostGisSpatialReadProjection(QStringLiteral("location"), QStringLiteral("geography"), true),
                 QStringLiteral("ST_AsEWKT(\"location\"::geometry) AS \"location\""));

        const QString pgTreeSql = quesail::buildPostgresPartitionTreeMetadataSql(QStringLiteral("public"), QStringLiteral("events"));
        QVERIFY(pgTreeSql.contains(QStringLiteral("WITH RECURSIVE part_tree")));
        QVERIFY(pgTreeSql.contains(QStringLiteral("pg_catalog.pg_inherits")));

        QCOMPARE(quesail::buildMysqlAlterPartitionSql(QStringLiteral("shop"), QStringLiteral("orders"),
                                                      quesail::MysqlPartitionOperation::AddRange,
                                                      QStringLiteral("p2027"), QStringLiteral("2028")),
                 QStringLiteral("ALTER TABLE `shop`.`orders` ADD PARTITION (PARTITION `p2027` VALUES LESS THAN (2028));"));
        QCOMPARE(quesail::buildMysqlAlterPartitionSql(QStringLiteral("shop"), QStringLiteral("orders"),
                                                      quesail::MysqlPartitionOperation::Coalesce,
                                                      QStringLiteral("2"), QStringLiteral("2")),
                 QStringLiteral("ALTER TABLE `shop`.`orders` COALESCE PARTITION 2;"));

        QStandardItemModel colModel(0, 4);
        colModel.setHorizontalHeaderLabels({QStringLiteral("id"), QStringLiteral("created_at"), QStringLiteral("user_email"), QStringLiteral("email")});
        const auto jumpMatches = quesail::ui::searchGridColumnsForJump(&colModel, QStringLiteral("email"));
        QCOMPARE(jumpMatches.size(), 2);
        QCOMPARE(jumpMatches.at(0).columnName, QStringLiteral("email"));
        QCOMPARE(jumpMatches.at(1).columnName, QStringLiteral("user_email"));
    }

    // BG10 & BG11: Chunked batch delete SQL, PG INSTEAD OF views, Multi-regex schema compare filter
    {
        QVector<QVariant> keys{1, 2, 3, 4, 5};
        const auto delPlan = quesail::buildChunkedBatchDeleteSql(
            quesail::DatabaseKind::MySQL, QStringLiteral("`app`.`logs`"), QStringLiteral("id"), keys, 2);
        QCOMPARE(delPlan.totalKeys, 5);
        QCOMPARE(delPlan.chunkCount, 3);
        QCOMPARE(delPlan.statements.at(0), QStringLiteral("DELETE FROM `app`.`logs` WHERE `id` IN (1, 2);"));
        QCOMPARE(delPlan.statements.at(2), QStringLiteral("DELETE FROM `app`.`logs` WHERE `id` IN (5);"));

        const auto viewCap = quesail::evaluatePostgresViewEditability(
            false, QStringList{QStringLiteral("UPDATE"), QStringLiteral("DELETE")});
        QVERIFY(!viewCap.canInsert);
        QVERIFY(viewCap.canUpdate);
        QVERIFY(viewCap.canDelete);
        QVERIFY(viewCap.editableViaInsteadOfTrigger);

        quesail::SchemaCompareRegexFilter regexFilter;
        regexFilter.includeTablePatterns = QStringList{QStringLiteral("^user_"), QStringLiteral("^order_")};
        regexFilter.excludeTablePatterns = QStringList{QStringLiteral("_bak$"), QStringLiteral("_tmp$")};
        regexFilter.excludeColumnPatterns = QStringList{QStringLiteral("^updated_at$")};
        QVERIFY(quesail::schemaCompareMatchesTable(regexFilter, QStringLiteral("user_profiles")));
        QVERIFY(!quesail::schemaCompareMatchesTable(regexFilter, QStringLiteral("user_profiles_bak")));
        QVERIFY(!quesail::schemaCompareMatchesTable(regexFilter, QStringLiteral("audit_logs")));
        QVERIFY(!quesail::schemaCompareMatchesColumn(regexFilter, QStringLiteral("updated_at")));
        QVERIFY(quesail::schemaCompareMatchesColumn(regexFilter, QStringLiteral("username")));
    }

    // BG12 & BG13 & BG14 & BG15a: DDL from import preview, txn wrap, Redis bitmap preview, UI prefs, group badge
    {
        const QString ddl = quesail::generateCreateTableDdlFromPreview(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("imported_sales"),
            QStringList{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("paid")},
            QStringList{QStringLiteral("INTEGER"), QStringLiteral("DOUBLE"), QStringLiteral("BOOLEAN")});
        QVERIFY(ddl.contains(QStringLiteral("CREATE TABLE \"public\".\"imported_sales\"")));
        QVERIFY(ddl.contains(QStringLiteral("\"amount\" DOUBLE PRECISION")));

        const QStringList wrapped = quesail::wrapImportStatementsInTransaction(
            quesail::DatabaseKind::PostgreSQL, QStringList{QStringLiteral("INSERT INTO t VALUES (1);")}, true);
        QCOMPARE(wrapped, (QStringList{
            QStringLiteral("BEGIN;"),
            QStringLiteral("INSERT INTO t VALUES (1);"),
            QStringLiteral("COMMIT;")
        }));

        // 0x81 = 10000001 -> MSB offsets 0 and 7
        const QByteArray bmpBytes = QByteArray::fromHex("8100");
        const auto bmp = quesail::formatBoundedRedisBitmapPreview(bmpBytes, 64, 16);
        QCOMPARE(bmp.totalBytes, 2);
        QCOMPARE(bmp.totalBits, 16);
        QCOMPARE(bmp.setBitCount, 2);
        QCOMPARE(bmp.firstSetOffsets, (QVector<qint64>{0, 7}));
        QCOMPARE(bmp.bitStringPreview, QStringLiteral("10000001 00000000"));

        ApplicationSettings s;
        s.prettyPrintJsonByDefault = false;
        s.preservePostgresSearchPath = true;
        s.caseInsensitiveTableSort = false;
        s.gridFontFamily = QStringLiteral("JetBrains Mono");
        s.gridFontSize = 14;
        s.lastExportFormat = QStringLiteral("json");
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings loaded;
        QVERIFY(importSanitizedSettingsBundle(bundle, loaded));
        QCOMPARE(loaded.prettyPrintJsonByDefault, false);
        QCOMPARE(loaded.preservePostgresSearchPath, true);
        QCOMPARE(loaded.caseInsensitiveTableSort, false);
        QCOMPARE(loaded.gridFontFamily, QStringLiteral("JetBrains Mono"));
        QCOMPARE(loaded.gridFontSize, 14);
        QCOMPARE(loaded.lastExportFormat, QStringLiteral("json"));

        const auto badge = quesail::normalizeConnectionGroupVisualBadge(QStringLiteral("#3aF"), QStringLiteral("prod_db"));
        QVERIFY(badge.valid);
        QCOMPARE(badge.normalizedColorHex, QStringLiteral("#33AAFF"));
        QCOMPARE(badge.iconKey, QStringLiteral("prod_db"));
    }
}

void WorkbenchRegressionTest::testSprintBGBugFixesAndRegressions() {
    // Regression BG1 & BG2 & BG8: Reject bad cron schedules / DuckDB injections / bad MySQL partition count
    {
        bool badCronThrew = false;
        try {
            (void)quesail::buildPgCronScheduleJobSql(QStringLiteral("job1"), QStringLiteral("bad cron"), QStringLiteral("SELECT 1;"));
        } catch (const std::exception &) {
            badCronThrew = true;
        }
        QVERIFY(badCronThrew);

        bool badDuckThrew = false;
        try {
            (void)quesail::buildDuckDbExtensionSql(QStringLiteral("httpfs; DROP TABLE x"), true);
        } catch (const std::exception &) {
            badDuckThrew = true;
        }
        QVERIFY(badDuckThrew);

        bool badCoalesceThrew = false;
        try {
            (void)quesail::buildMysqlAlterPartitionSql(QStringLiteral("db"), QStringLiteral("t"),
                                                        quesail::MysqlPartitionOperation::Coalesce,
                                                        QStringLiteral("0"), QStringLiteral("0"));
        } catch (const std::exception &) {
            badCoalesceThrew = true;
        }
        QVERIFY(badCoalesceThrew);
    }

    // Regression BG5 & BG6 & BG7: All-readonly targets pass for SELECT; non-DO string literal ignores COMMIT; empty Unicode safe
    {
        QVector<quesail::MultiTargetSqlTarget> targets{
            {QStringLiteral("c1"), QStringLiteral("ro_replica"), true, true}
        };
        const auto roSelectPlan = quesail::planMultiDatabaseSqlExecution(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT count(*) FROM orders;"), targets, false);
        QVERIFY(roSelectPlan.allowed);
        QCOMPARE(roSelectPlan.runnableTargets.size(), 1);

        const auto nonDoTxn = quesail::inspectPostgresDoBlockTransactions(
            QStringLiteral("SELECT 'DO $$ BEGIN COMMIT; END $$;' AS example;"));
        QCOMPARE(nonDoTxn.doBlockCount, 0);
        QVERIFY(!nonDoTxn.requiresAutocommitPerBlock);

        const auto cleanUni = quesail::visualizeNonPrintableUnicode(QStringLiteral("plain\tline\n"));
        QVERIFY(!cleanUni.hasHiddenChars);
        QCOMPARE(cleanUni.visualizedText, QStringLiteral("plain\tline\n"));
    }

    // Regression BG10 & BG11 & BG13: Batch delete skips nulls cleanly; invalid regex doesn't crash; huge bitmap bounded
    {
        const auto nullOnlyPlan = quesail::buildChunkedBatchDeleteSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("\"t\""), QStringLiteral("id"),
            QVector<QVariant>{QVariant(), QVariant()}, 100);
        QCOMPARE(nullOnlyPlan.totalKeys, 0);
        QVERIFY(nullOnlyPlan.statements.isEmpty());

        quesail::SchemaCompareRegexFilter badFilter;
        badFilter.includeTablePatterns = QStringList{QStringLiteral("[unclosed"), QStringLiteral("^orders$")};
        QStringList invalidPats;
        QVERIFY(quesail::schemaCompareMatchesTable(badFilter, QStringLiteral("orders"), &invalidPats));
        QCOMPARE(invalidPats.size(), 1);

        const QByteArray hugeBmp(20000, '\xFF');
        const auto bmpPreview = quesail::formatBoundedRedisBitmapPreview(hugeBmp, 64, 10);
        QVERIFY(bmpPreview.truncated);
        QCOMPARE(bmpPreview.firstSetOffsets.size(), 10);
        QCOMPARE(bmpPreview.setBitCount, qint64(20000) * 8);
    }
}

void WorkbenchRegressionTest::testSprintBHFeatures() {
    // BH1 & BH2: SSH multi-hop jump chain & safe password/IAM exec command splitting
    {
        const auto jump = quesail::parseSshJumpHostChain(QStringLiteral("ops@bastion1.internal:2222, dba@[2001:db8::1]:2200"));
        QVERIFY(jump.valid);
        QCOMPARE(jump.hops.size(), 2);
        QCOMPARE(jump.hops.at(0).user, QStringLiteral("ops"));
        QCOMPARE(jump.hops.at(0).host, QStringLiteral("bastion1.internal"));
        QCOMPARE(jump.hops.at(0).port, 2222);
        QCOMPARE(jump.hops.at(1).host, QStringLiteral("2001:db8::1"));
        QCOMPARE(jump.proxyJumpSpec, QStringLiteral("ops@bastion1.internal:2222,dba@[2001:db8::1]:2200"));

        const auto cmd = quesail::parseSafePasswordExecCommand(
            QStringLiteral("aws rds generate-db-auth-token --hostname \"db.example.com\" --port 5432"), true);
        QVERIFY(cmd.valid);
        QVERIFY(!cmd.shouldMaskInputUi);
        QCOMPARE(cmd.program, QStringLiteral("aws"));
        QCOMPARE(cmd.arguments.at(3), QStringLiteral("db.example.com"));
    }

    // BH3 & BH4 & BH5: Oracle object grants DDL, PG idle-in-transaction detector, Custom AI endpoint & CA
    {
        const QString grantsSql = quesail::oracleObjectGrantsCatalogSql(QStringLiteral("app"), QStringLiteral("orders"));
        QVERIFY(grantsSql.contains(QStringLiteral("ALL_TAB_PRIVS")));
        QCOMPARE(quesail::buildOracleObjectGrantDdl(QStringLiteral("APP"), QStringLiteral("ORDERS"),
                                                    QStringLiteral("REPORT_ROLE"), QStringLiteral("SELECT"), true, true),
                 QStringLiteral("GRANT SELECT ON \"APP\".\"ORDERS\" TO \"REPORT_ROLE\" WITH GRANT OPTION;"));

        QVector<quesail::DbSessionInfo> sessions{
            {QStringLiteral("101"), QStringLiteral("app"), QString{}, QStringLiteral("prod"), QString{}, QStringLiteral("idle in transaction"), 95000, {}, {}, {}},
            {QStringLiteral("102"), QStringLiteral("app"), QString{}, QStringLiteral("prod"), QString{}, QStringLiteral("active"), 200, {}, {}, {}}
        };
        const auto idle = quesail::detectIdleInTransactionSessions(sessions, 60000);
        QCOMPARE(idle.totalIdleInTxn, 1);
        QCOMPARE(idle.maxIdleMs, 95000);
        QVERIFY(idle.exceedsThreshold);
        QCOMPARE(idle.offendingSessionIds, QStringList{QStringLiteral("101")});
        QCOMPARE(quesail::buildPostgresIdleInTransactionTimeoutSql(30000, true),
                 QStringLiteral("SET SESSION idle_in_transaction_session_timeout = 30000;"));

        const auto aiEndpoint = quesail::validateCustomAiEndpoint(
            QStringLiteral("https://llm.corp.internal/v1"), true, QStringLiteral("/etc/ssl/certs/corp-ca.pem"));
        QVERIFY(aiEndpoint.valid);
        QVERIFY(aiEndpoint.usesHttps);
        QVERIFY(aiEndpoint.allowCustomCaBundle);
        QVERIFY(aiEndpoint.normalizedEndpoint.endsWith(QStringLiteral("/v1/completions")));
    }

    // BH6 & BH7 & BH14b: Bounded cell undo stack, JSON cell format, type-aware DML, flat-file UPDATE SQL
    {
        quesail::CellEditUndoStack stack(2);
        stack.push({0, 1, QStringLiteral("a"), QStringLiteral("b")});
        stack.push({0, 1, QStringLiteral("b"), QStringLiteral("c")});
        stack.push({0, 1, QStringLiteral("c"), QStringLiteral("d")});
        QCOMPARE(stack.undoDepth(), 2);
        const auto u1 = stack.undo();
        QVERIFY(u1.has_value());
        QCOMPARE(u1->afterValue.toString(), QStringLiteral("d"));
        QVERIFY(stack.canRedo());
        const auto r1 = stack.redo();
        QVERIFY(r1.has_value());
        QCOMPARE(r1->afterValue.toString(), QStringLiteral("d"));

        const auto pgJsonb = quesail::formatJsonCellUpdateLiteral(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("{ \"ok\" : true }"), true);
        QVERIFY(pgJsonb.valid);
        QCOMPARE(pgJsonb.sqlValueExpr, QStringLiteral("'{\"ok\":true}'::jsonb"));

        QCOMPARE(quesail::formatDmlValueRespectingType(quesail::DatabaseKind::PostgreSQL, 42, QStringLiteral("INTEGER")),
                 QStringLiteral("42"));
        QCOMPARE(quesail::formatDmlValueRespectingType(quesail::DatabaseKind::SQLServer, true, QStringLiteral("BIT")),
                 QStringLiteral("1"));

        const auto updPlan = quesail::buildUpdateFromFlatFileSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users"),
            QStringList{QStringLiteral("id"), QStringLiteral("email"), QStringLiteral("note")},
            {
                QStringList{QStringLiteral("10"), QStringLiteral("a@x.io"), QString{}},
                QStringList{QString{}, QStringLiteral("skip@x.io"), QStringLiteral("bad")}
            },
            QStringList{QStringLiteral("id")}, true, 100);
        QCOMPARE(updPlan.generatedStatements, 1);
        QCOMPARE(updPlan.skippedRowsMissingKey, 1);
        QCOMPARE(updPlan.statements.at(0),
                 QStringLiteral("UPDATE \"public\".\"users\" SET \"email\" = 'a@x.io' WHERE \"id\" = '10';"));
    }

    // BH8, BH9, BH11, BH15a: Multi-DB backup flags, restore progress, SQLite ext, SQLCipher PRAGMAs, ordered schema DDL, TDengine catalog
    {
        QCOMPARE(quesail::buildMultiDatabaseBackupFlags(quesail::DatabaseKind::MySQL, {QStringLiteral("db1"), QStringLiteral("db2")}, false),
                 (QStringList{QStringLiteral("--databases"), QStringLiteral("db1"), QStringLiteral("db2")}));
        QCOMPARE(quesail::buildMultiDatabaseBackupFlags(quesail::DatabaseKind::PostgreSQL, {}, true),
                 QStringList{QStringLiteral("--all")});

        const auto prog = quesail::computeRestoreProgressSnapshot(500, 1000, 250, 2000);
        QCOMPARE(prog.percent, 50.0);
        QCOMPARE(prog.etaSeconds, qint64(2));
        QVERIFY(prog.formattedSummary.contains(QStringLiteral("50.0%")));

        const auto extSpec = quesail::validateSqliteExtensionSpec(QStringLiteral("/opt/sqlite/vec0.dylib"), QStringLiteral("sqlite3_vec_init"));
        QVERIFY(extSpec.valid);

        const QStringList cipherPragmas = quesail::buildSqlCipherSessionPragmaPlan(256000, 4096, 4);
        QCOMPARE(cipherPragmas.size(), 3);
        QVERIFY(!cipherPragmas.join(QLatin1Char(' ')).contains(QLatin1String("PRAGMA key"), Qt::CaseInsensitive));

        const QString tdSql = quesail::buildTdengineAllTablesCatalogSql(QStringLiteral("power"));
        QVERIFY(tdSql.contains(QStringLiteral("information_schema.ins_tables")));
        QVERIFY(tdSql.contains(QStringLiteral("information_schema.ins_stables")));

        quesail::SchemaExportObjectBundle bundle;
        bundle.tableDdls << QStringLiteral("CREATE TABLE t(id INT)");
        bundle.viewDdls << QStringLiteral("CREATE VIEW v AS SELECT * FROM t");
        const QString script = quesail::assembleOrderedSchemaExportScript(bundle, true, false, true, false);
        QVERIFY(script.contains(QStringLiteral("-- Tables")));
        QVERIFY(script.contains(QStringLiteral("-- Views")));
        QVERIFY(!script.contains(QStringLiteral("-- Indexes")));
    }

    // BH10, BH12, BH13, BH14a, BH15b: Cleartext guard, TLS audit, timeout clamp, localhost socket, Snowflake, alphabetical filter, page size, multi-row edit
    {
        QVERIFY(!quesail::evaluateMysqlCleartextAuthPlugin(true, false, false).allowed);
        QVERIFY(quesail::evaluateMysqlCleartextAuthPlugin(true, true, false).allowed);

        const auto tlsOld = quesail::auditConnectionTlsMinVersion(quesail::DatabaseKind::SQLServer, QStringLiteral("1.0"));
        QVERIFY(!tlsOld.secure);
        QCOMPARE(tlsOld.normalizedMinVersion, QStringLiteral("TLSv1.0"));

        const auto tBounds = quesail::normalizeDriverTimeoutBounds(quesail::DatabaseKind::MongoDb, 100, 9999999);
        QVERIFY(tBounds.clamped);
        QCOMPARE(tBounds.connectTimeoutMs, 1000);
        QCOMPARE(tBounds.socketTimeoutMs, 3600000);

        QVERIFY(quesail::shouldPreserveLocalhostHost(quesail::DatabaseKind::MySQL, QStringLiteral("localhost"), true));
        QVERIFY(!quesail::shouldPreserveLocalhostHost(quesail::DatabaseKind::MySQL, QStringLiteral("127.0.0.1"), true));

        const auto sf = quesail::validateSnowflakeConnectionParams(
            QStringLiteral("xy12345.us-east-1.snowflakecomputing.com"),
            QStringLiteral("COMPUTE_WH"), QStringLiteral("SYSADMIN"), QStringLiteral("ANALYTICS"));
        QVERIFY(sf.valid);
        QCOMPARE(sf.normalizedAccount, QStringLiteral("xy12345.us-east-1"));
        QCOMPARE(sf.normalizedHost, QStringLiteral("xy12345.us-east-1.snowflakecomputing.com"));

        QCOMPARE(quesail::filterTablesPreservingAlphabeticalOrder(
                     {QStringLiteral("z_user"), QStringLiteral("a_user"), QStringLiteral("orders")},
                     QStringLiteral("user")),
                 (QStringList{QStringLiteral("a_user"), QStringLiteral("z_user")}));
        QVERIFY(quesail::shouldThrottleSchemaDiscoveryRefresh(10000, 20000, 30, false));
        QVERIFY(!quesail::shouldThrottleSchemaDiscoveryRefresh(10000, 20000, 30, true));

        ApplicationSettings s;
        s.promptOnProductionDml = false;
        s.preserveLocalhostSocketHostname = false;
        s.defaultTablePageSize = 500;
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings loaded;
        QVERIFY(importSanitizedSettingsBundle(bundle, loaded));
        QCOMPARE(loaded.promptOnProductionDml, false);
        QCOMPARE(loaded.preserveLocalhostSocketHostname, false);
        QCOMPARE(loaded.defaultTablePageSize, 500);

        QStandardItemModel model(3, 2);
        model.setData(model.index(0, 1), QStringLiteral("draft"));
        model.setData(model.index(1, 1), QStringLiteral("published"));
        model.setData(model.index(2, 1), QStringLiteral("draft"));
        const auto rowEditPlan = quesail::ui::planSelectedRowsBatchEdit(
            &model, {2, 0, 2}, 1, QStringLiteral("published"));
        QCOMPARE(rowEditPlan.matchedCount, 2);
        QCOMPARE(rowEditPlan.previewEdits.size(), 2);
        QCOMPARE(rowEditPlan.previewEdits.at(0).row, 0);
        QCOMPARE(rowEditPlan.previewEdits.at(1).row, 2);
    }
}

void WorkbenchRegressionTest::testSprintBHBugFixesAndRegressions() {
    // Regression BH1 & BH2: Reject jump loop / shell injection in proxyJump and PasswordExec
    {
        QVERIFY(!quesail::parseSshJumpHostChain(QStringLiteral("jump1:22, jump1:22")).valid);
        QVERIFY(!quesail::parseSshJumpHostChain(QStringLiteral("jump1;rm -rf /")).valid);
        QVERIFY(!quesail::parseSafePasswordExecCommand(QStringLiteral("op read op://v/i/f | sh")).valid);
        QVERIFY(!quesail::parseSafePasswordExecCommand(QStringLiteral("\"unterminated")).valid);
    }

    // Regression BH5 & BH6 & BH11: Reject non-HTTPS or path traversal CA, bad JSON edit, traversal SQLite extension
    {
        const auto plainHttpRemote = quesail::validateCustomAiEndpoint(QStringLiteral("http://api.example.com/v1"), false);
        QVERIFY(plainHttpRemote.valid);
        QVERIFY(!plainHttpRemote.warning.isEmpty());

        QVERIFY(!quesail::validateCustomAiEndpoint(QStringLiteral("https://api.example.com"), false, QStringLiteral("../ca.pem")).valid);
        QVERIFY(!quesail::formatJsonCellUpdateLiteral(quesail::DatabaseKind::PostgreSQL, QStringLiteral("{bad"), true).valid);
        QVERIFY(!quesail::validateSqliteExtensionSpec(QStringLiteral("/tmp/../evil.so")).valid);
    }

    // Regression BH10 & BH15: Invalid TLS string falls back safely to TLSv1.2; TDengine rejects invalid DB identifier
    {
        const auto fallbackTls = quesail::auditConnectionTlsMinVersion(quesail::DatabaseKind::Cassandra, QStringLiteral("SSLv3"));
        QCOMPARE(fallbackTls.normalizedMinVersion, QStringLiteral("TLSv1.2"));
        QVERIFY(!fallbackTls.warning.isEmpty());

        bool threwTd = false;
        try {
            (void)quesail::buildTdengineAllTablesCatalogSql(QStringLiteral("db; DROP DATABASE x"));
        } catch (const std::exception &) {
            threwTd = true;
        }
        QVERIFY(threwTd);
    }
}

void WorkbenchRegressionTest::testSprintBIFeatures() {
    // BI1 & BI2 & BI3: AWS SSM bastion, .pgpass safe metadata match, Transaction state consistency
    {
        quesail::AwsSsmPortForwardSpec ssm;
        ssm.instanceId = QStringLiteral("i-0123456789abcdef0");
        ssm.region = QStringLiteral("us-east-1");
        ssm.profileName = QStringLiteral("prod-sso");
        ssm.remoteHost = QStringLiteral("rds-pg.internal");
        ssm.remotePort = 5432;
        ssm.localPort = 15432;
        const QStringList ssmArgs = quesail::buildAwsSsmPortForwardArgs(ssm);
        QVERIFY(ssmArgs.contains(QStringLiteral("AWS-StartPortForwardingSessionToRemoteHost")));
        QVERIFY(ssmArgs.contains(QStringLiteral("--profile")));

        const QString pgPassData = QStringLiteral(
            "# comment\n"
            "db.internal:5432:*:app_user:NEVER_LEAK_THIS_SECRET\n");
        const auto pgMatch = quesail::matchPgPassRuleMetadata(
            pgPassData, QStringLiteral("DB.INTERNAL"), 5432, QStringLiteral("billing"), QStringLiteral("app_user"));
        QVERIFY(pgMatch.matched);
        QCOMPARE(pgMatch.matchedLine, 2);
        QCOMPARE(pgMatch.matchedDatabase, QStringLiteral("*"));

        QCOMPARE(quesail::buildTransactionCommitModeSql(quesail::DatabaseKind::MySQL, quesail::TransactionCommitMode::ManualCommit),
                 QStringLiteral("SET autocommit = 0;"));
        const auto txnState = quesail::resolveDisplayedTransactionState(
            quesail::TransactionCommitMode::ManualCommit, true, true, 3);
        QCOMPARE(txnState.configuredMode, quesail::TransactionCommitMode::ManualCommit);
        QVERIFY(txnState.inActiveTransaction);
        QVERIFY(txnState.statusLabel.contains(QStringLiteral("手动提交")));
    }

    // BI4 & BI5 & BI6: ClickHouse type inspector, preview ORDER BY skip, Mongo UUID/ExtJSON, EXPLAIN dialect
    {
        const auto chSimpleAgg = quesail::inspectClickHouseColumnType(
            QStringLiteral("Array(SimpleAggregateFunction(anyLast, Nullable(UInt256)))"));
        QVERIFY(chSimpleAgg.isArray);
        QVERIFY(chSimpleAgg.isSimpleAggregate);
        QVERIFY(chSimpleAgg.isNullable);
        QVERIFY(chSimpleAgg.isBigInt256);
        QCOMPARE(chSimpleAgg.aggregateFunction, QStringLiteral("anyLast"));
        QCOMPARE(chSimpleAgg.baseType, QStringLiteral("UInt256"));

        const auto chJson = quesail::inspectClickHouseColumnType(QStringLiteral("Dynamic"));
        QVERIFY(chJson.isJsonOrDynamic);
        QVERIFY(quesail::shouldSkipDefaultOrderByForPreview(quesail::DatabaseKind::ClickHouse, 500000, false));
        QVERIFY(!quesail::shouldSkipDefaultOrderByForPreview(quesail::DatabaseKind::ClickHouse, 500000, true));

        // RFC 4122 subtype 4 UUID bytes: 00112233-4455-6677-8899-aabbccddeeff
        const QByteArray uuidBytes = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        const auto decodedUuid = quesail::decodeMongoBinaryUuidBase64(QString::fromLatin1(uuidBytes.toBase64()), 4);
        QVERIFY(decodedUuid.has_value());
        QCOMPARE(*decodedUuid, QStringLiteral("00112233-4455-6677-8899-aabbccddeeff"));

        const QJsonObject extDoc{
            {QStringLiteral("_id"), QJsonObject{{QStringLiteral("$oid"), QStringLiteral("65f1a2b3c4d5e6f708192a3b")}}},
            {QStringLiteral("note"), QStringLiteral("中文文档正常显示")}
        };
        const QString extDisplay = quesail::formatMongoExtendedJsonForDisplay(extDoc, true);
        QVERIFY(extDisplay.contains(QStringLiteral("ObjectId(65f1a2b3c4d5e6f708192a3b)")));
        QVERIFY(extDisplay.contains(QStringLiteral("中文文档正常显示")));

        QCOMPARE(quesail::buildDialectExplainSql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT $1"), true, true, 16),
                 QStringLiteral("EXPLAIN (GENERIC_PLAN) SELECT $1"));
        QCOMPARE(quesail::buildDialectExplainSql(quesail::DatabaseKind::Dameng, QStringLiteral("SELECT 1 FROM DUAL"), false),
                 QStringLiteral("EXPLAIN SELECT 1 FROM DUAL"));
        const QJsonObject mongoExp = quesail::buildMongoExplainCommand(
            QStringLiteral("orders"), QJsonObject{{QStringLiteral("status"), QStringLiteral("paid")}}, QStringLiteral("executionStats"));
        QCOMPARE(mongoExp.value(QStringLiteral("verbosity")).toString(), QStringLiteral("executionStats"));
    }

    // BI7 & BI8 & BI9: CBOR decode, Redis JSON array format, List range DESC, MySQL 8 collations & DB copy, UPSERT & duplicate safety
    {
        // CBOR map {"k": [1, true]} -> a1 61 6b 82 01 f5
        const QByteArray cborBytes = QByteArray::fromHex("a1616b8201f5");
        const auto cbor = quesail::decodeCborToJsonPreview(cborBytes);
        QVERIFY(cbor.valid);
        QVERIFY(cbor.jsonPreview.contains(QStringLiteral("\"k\"")));
        QVERIFY(cbor.jsonPreview.contains(QStringLiteral("true")));

        const QString arrJson = quesail::formatRedisJsonValueOrArray(QStringLiteral("[{\"id\":1},{\"id\":2}]"), true);
        QVERIFY(arrJson.contains(QLatin1Char('\n')));
        QVERIFY(arrJson.contains(QStringLiteral("\"id\": 2")));

        const auto descWin = quesail::computeRedisListRangeWindow(25, 0, 10, true);
        QCOMPARE(descWin.startIndex, qint64(15));
        QCOMPARE(descWin.stopIndex, qint64(24));
        QVERIFY(descWin.reverseDisplay);

        QVERIFY(quesail::buildMysqlCollationsForCharsetSql(QStringLiteral("utf8mb4"), true).contains(QStringLiteral("information_schema.COLLATIONS")));
        const QString dupDbSql = quesail::buildMysqlDuplicateDatabasePlanSql(
            QStringLiteral("prod_db"), QStringLiteral("prod_clone"),
            QStringList{QStringLiteral("users"), QStringLiteral("orders")}, true);
        QVERIFY(dupDbSql.contains(QStringLiteral("CREATE DATABASE IF NOT EXISTS `prod_clone`;")));
        QVERIFY(dupDbSql.contains(QStringLiteral("CREATE TABLE `prod_clone`.`users` LIKE `prod_db`.`users`;")));

        QCOMPARE(quesail::buildUpsertFromRowSql(
                     quesail::DatabaseKind::MySQL, QStringLiteral("`shop`.`users`"),
                     QStringList{QStringLiteral("id"), QStringLiteral("name")},
                     {QVariant(7), QVariant(QStringLiteral("Alice"))},
                     QStringList{QStringLiteral("id")}),
                 QStringLiteral("INSERT INTO `shop`.`users` (`id`, `name`) VALUES ('7', 'Alice') ON DUPLICATE KEY UPDATE `name` = VALUES(`name`);"));

        const auto dupGuard = quesail::evaluateRowUpdateDuplicateSafety(
            quesail::DatabaseKind::PostgreSQL, false, QStringLiteral("(0,5)"));
        QVERIFY(dupGuard.safe);
        QCOMPARE(dupGuard.safeWhereSupplement, QStringLiteral("ctid = '(0,5)'::tid"));
    }

    // BI10 & BI11 & BI12: ERD ENUM/SQLite composite PK/FK arrow, Markdown/DateTime picker/bytea hex copy, Shortcut reassign
    {
        QCOMPARE(quesail::er::formatErColumnTypeForDiagram(
                     QStringLiteral("ENUM('pending','paid','shipped','delivered','cancelled')"), 20),
                 QStringLiteral("ENUM(5)"));

        const QStringList sqlitePks = quesail::er::extractSqliteTableLevelPrimaryKeys(
            QStringLiteral("CREATE TABLE order_items (order_id INT, line_no INT, qty INT, CONSTRAINT pk_oi PRIMARY KEY (\"order_id\" ASC, line_no DESC));"));
        QCOMPARE(sqlitePks, (QStringList{QStringLiteral("order_id"), QStringLiteral("line_no")}));

        const auto arrow = quesail::er::resolveErFkArrowStyle(false, true, false);
        QCOMPARE(arrow.sourceEndMarker, QStringLiteral("0..*"));
        QCOMPARE(arrow.targetEndMarker, QStringLiteral("0..1"));
        QVERIFY(arrow.dashed);

        QVERIFY(quesail::looksLikeMarkdownCell(QStringLiteral("## Release Notes\n- Added feature **X**")));
        const auto dt = quesail::parseDateTimeForPicker(QStringLiteral("2026-12-14T10:55:30.12+08:00"));
        QVERIFY(dt.valid);
        QCOMPARE(dt.year, 2026);
        QCOMPARE(dt.millisecond, 120);
        QCOMPARE(dt.timezoneOffset, QStringLiteral("+08:00"));

        QCOMPARE(quesail::formatByteaForSafeClipboardCopy(QByteArray::fromHex("deadbeef"), true),
                 QStringLiteral("\\xdeadbeef"));

        quesail::KeymapProfile kp = quesail::builtinKeymapProfile(quesail::KeymapPreset::Default);
        if (kp.bindings.size() >= 2) {
            const QString targetId = kp.bindings.at(0).actionId;
            const QString conflictId = kp.bindings.at(1).actionId;
            kp.bindings[1].sequence = QStringLiteral("Ctrl+Shift+K");
            const auto assignRes = quesail::assignShortcutResolvingConflict(
                kp, targetId, QStringLiteral("Ctrl+Shift+K"), true);
            QVERIFY(assignRes.updated);
            QVERIFY(assignRes.clearedConflictingActions.contains(conflictId));
        }
    }

    // BI13 & BI14 & BI15: Large catalog paging, Settings preferences, Editor line duplicate, New-row draft preserve
    {
        const auto pagePlan = quesail::computeLargeCatalogPagingPlan(32000, 2, 500, 5000);
        QCOMPARE(pagePlan.totalPages, 64);
        QCOMPARE(pagePlan.offset, 1000);
        QVERIFY(pagePlan.lazyDetailsRecommended);

        ApplicationSettings s;
        s.autoConnectOnStartup = true;
        s.showConnectionLostWarning = false;
        s.stackedMultiQueryResults = true;
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings loaded;
        QVERIFY(importSanitizedSettingsBundle(bundle, loaded));
        QCOMPARE(loaded.autoConnectOnStartup, true);
        QCOMPARE(loaded.showConnectionLostWarning, false);
        QCOMPARE(loaded.stackedMultiQueryResults, true);

        const auto dupEdit = quesail::duplicateEditorLineAtCursor(QStringLiteral("SELECT 1;\nSELECT 2;"), 3, true);
        QCOMPARE(dupEdit.newText, QStringLiteral("SELECT 1;\nSELECT 1;\nSELECT 2;"));
        QCOMPARE(dupEdit.newCursorPos, 13);

        QCOMPARE(quesail::ui::retainPendingNewRowDraftEdit(QStringLiteral("custom_val"), QStringLiteral("DEFAULT_X"), true).toString(),
                 QStringLiteral("custom_val"));
    }
}

void WorkbenchRegressionTest::testSprintBIBugFixesAndRegressions() {
    // Regression BI1 & BI2: Reject SSM shell injection; .pgpass non-match returns matched=false
    {
        bool badSsmThrew = false;
        try {
            quesail::AwsSsmPortForwardSpec bad;
            bad.instanceId = QStringLiteral("not-an-instance");
            bad.region = QStringLiteral("us-east-1");
            (void)quesail::buildAwsSsmPortForwardArgs(bad);
        } catch (const std::exception &) {
            badSsmThrew = true;
        }
        QVERIFY(badSsmThrew);

        const auto miss = quesail::matchPgPassRuleMetadata(
            QStringLiteral("db1:5432:prod:alice:pw123"), QStringLiteral("other"), 5432, QStringLiteral("prod"), QStringLiteral("alice"));
        QVERIFY(!miss.matched);
    }

    // Regression BI6 & BI7 & BI9: PG EXPLAIN ignores ANALYZE when GENERIC_PLAN active; bad/truncated CBOR rejected; no-key table warns
    {
        const QString pgGeneric = quesail::buildDialectExplainSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT * FROM t WHERE id = $1"), true, true, 16);
        QVERIFY(!pgGeneric.contains(QStringLiteral("ANALYZE")));

        QVERIFY(!quesail::decodeCborToJsonPreview(QByteArray::fromHex("9f")).valid);
        QVERIFY(!quesail::decodeCborToJsonPreview(QByteArray::fromHex("6561")).valid);

        const auto noKeyGuard = quesail::evaluateRowUpdateDuplicateSafety(
            quesail::DatabaseKind::MySQL, false, {});
        QVERIFY(!noKeyGuard.safe);
        QVERIFY(noKeyGuard.requiresUniqueKeyWarning);
        QCOMPARE(noKeyGuard.safeWhereSupplement, QStringLiteral("LIMIT 1"));
    }

    // Regression BI11 & BI13: Reject invalid calendar dates like Feb 30; empty catalog has 0 pages
    {
        QVERIFY(!quesail::parseDateTimeForPicker(QStringLiteral("2026-02-30 12:00:00")).valid);
        const auto emptyCatalog = quesail::computeLargeCatalogPagingPlan(0, 5, 500, 5000);
        QCOMPARE(emptyCatalog.totalPages, 0);
        QCOMPARE(emptyCatalog.offset, 0);
        QVERIFY(!emptyCatalog.lazyDetailsRecommended);
    }
}

void WorkbenchRegressionTest::testSprintBJFeatures() {
    // BJ1 & BJ2: Redshift fallback catalog SQL, BigQuery table metadata, nested struct preview, Drive OAuth scope
    {
        const QString rsFallback = quesail::buildRedshiftTablesFallbackSql(QStringLiteral("analytics"), false);
        QVERIFY(rsFallback.contains(QStringLiteral("pg_catalog.pg_class")));
        QVERIFY(!rsFallback.contains(QStringLiteral("svv_table_info")));

        const QString bqSql = quesail::buildBigQueryTableDetailsSql(QStringLiteral("my-proj"), QStringLiteral("sales"), QStringLiteral("orders"));
        QVERIFY(bqSql.contains(QStringLiteral("INFORMATION_SCHEMA.TABLE_STORAGE")));

        const QJsonObject nestedObj{
            {QStringLiteral("user"), QJsonObject{{QStringLiteral("id"), 9}, {QStringLiteral("tags"), QJsonArray{QStringLiteral("vip")}}}}
        };
        const QString nestedPreview = quesail::formatBigQueryNestedValuePreview(nestedObj, 4, 256);
        QVERIFY(nestedPreview.contains(QStringLiteral("\"tags\":[\"vip\"]")));

        const QStringList bqScopes = quesail::bigQueryRequiredOAuthScopes(true);
        QVERIFY(bqScopes.contains(QStringLiteral("https://www.googleapis.com/auth/drive.readonly")));
    }

    // BJ3 & BJ4 & BJ14: SQL Server routine DDL, EXEC params, GaussDB slashes, multi-schema MSSQL, Azure DBs, view cols, Oracle RPC strip
    {
        QVERIFY(quesail::buildSqlServerRoutineSourceSql(QStringLiteral("sales"), QStringLiteral("usp_Refresh"))
                    .contains(QStringLiteral("OBJECT_DEFINITION(OBJECT_ID(N'[sales].[usp_Refresh]'))")));

        const QString execSql = quesail::buildSqlServerExecProcedureSql(
            QStringLiteral("dbo"), QStringLiteral("usp_FindUser"),
            {{QStringLiteral("UserId"), 42}, {QStringLiteral("@Email"), QStringLiteral("a@b.com")}});
        QCOMPARE(execSql, QStringLiteral("EXEC [dbo].[usp_FindUser] @UserId = 42, @Email = N'a@b.com';"));

        QCOMPARE(quesail::normalizeGaussDbRoutineSlashes(QStringLiteral("BEGIN NULL; END;\n//\n")),
                 QStringLiteral("BEGIN NULL; END;\n/\n"));

        QCOMPARE(quesail::formatSqlServerIdentityClause(100, 5), QStringLiteral("IDENTITY(100, 5)"));
        QVERIFY(quesail::buildSqlServerAllSchemasMetadataSql(QStringLiteral("tenant")).contains(QStringLiteral("JOIN sys.schemas")));
        QVERIFY(quesail::buildSqlServerBackupDatabaseSql(QStringLiteral("erp"), QStringLiteral("/var/opt/mssql/erp.bak"), false, true, true)
                    .contains(QStringLiteral("WITH COPY_ONLY, COMPRESSION, STATS = 5;")));
        QVERIFY(quesail::buildAzureSqlDatabasesCatalogSql(false).contains(QStringLiteral("AND state = 0")));
        QVERIFY(quesail::buildViewColumnsCatalogSql(quesail::DatabaseKind::Snowflake, QStringLiteral("αβ"), QStringLiteral("V_TEST"))
                    .contains(QStringLiteral("TABLE_SCHEMA = 'αβ'")));
        QCOMPARE(quesail::stripTrailingSemicolonsForOracleRpc(QStringLiteral("SELECT * FROM dual; ")),
                 QStringLiteral("SELECT * FROM dual"));
        QCOMPARE(quesail::stripTrailingSemicolonsForOracleRpc(QStringLiteral("BEGIN NULL; END;")),
                 QStringLiteral("BEGIN NULL; END;"));
    }

    // BJ5 & BJ6 & BJ7 & BJ8: DB2 short names & DECIMAL clamp, Auto IDs (ULID/CUID2/NanoID), FK related filter, rNacos endpoint
    {
        QVERIFY(quesail::buildDb2SystemShortNamesCatalogSql(QStringLiteral("MYLIB"), QStringLiteral("ORDERS"))
                    .contains(QStringLiteral("QSYS2.SYSCOLUMNS")));
        QCOMPARE(quesail::normalizeDb2DecimalColumnType(40, 12), QStringLiteral("DECIMAL(31, 12)"));

        const QString ulid = quesail::generateAutoRecordId(quesail::AutoIdKind::Ulid);
        QCOMPARE(ulid.size(), 26);
        const QString cuid = quesail::generateAutoRecordId(quesail::AutoIdKind::Cuid2, 16);
        QCOMPARE(cuid.size(), 16);
        QVERIFY(cuid.at(0).isLetter() && cuid.at(0).isLower());
        const QString nano = quesail::generateAutoRecordId(quesail::AutoIdKind::NanoId, 12);
        QCOMPARE(nano.size(), 12);

        const QString fkFilter = quesail::buildFkRelatedFieldFilterSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("o"), QStringLiteral("customer_id"),
            QStringLiteral("public"), QStringLiteral("customers"), QStringLiteral("id"),
            QStringLiteral("name"), QStringLiteral("Acme"), true);
        QVERIFY(fkFilter.contains(QStringLiteral("EXISTS (SELECT 1 FROM \"public\".\"customers\" _fk")));
        QVERIFY(fkFilter.contains(QStringLiteral("_fk.\"name\" LIKE '%Acme%'")));

        const auto rNacos = quesail::normalizeNacosApiPaths(QStringLiteral("/"), true);
        QVERIFY(rNacos.isRnacosCompatible);
        QCOMPARE(rNacos.configApiPath, QStringLiteral("/v1/cs/configs"));
        QCOMPARE(rNacos.authApiPath, QStringLiteral("/v1/auth/login"));
    }

    // BJ9 & BJ10 & BJ11: Script progress, routine script bypass, generated column RO, SQLite STRICT, PG constraints, quick SELECT
    {
        const auto prog = quesail::computeSqlScriptProgress(3, 10, 45, QStringLiteral("UPDATE   users   SET active = 1;"));
        QCOMPARE(prog.percent, 30.0);
        QCOMPARE(prog.currentPreview, QStringLiteral("UPDATE users SET active = 1;"));

        QVERIFY(quesail::shouldBypassStandardSplitForRoutineScript(
            quesail::DatabaseKind::SQLServer, QStringLiteral("CREATE PROCEDURE dbo.p1 AS BEGIN SELECT 1; SELECT 2; END;")));
        QVERIFY(!quesail::shouldBypassStandardSplitForRoutineScript(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT 1; SELECT 2;")));

        quesail::TableColumn genCol;
        genCol.name = QStringLiteral("full_name");
        genCol.generatedExpression = QStringLiteral("first_name || ' ' || last_name");
        QVERIFY(quesail::isColumnGeneratedReadOnly(genCol));

        QCOMPARE(quesail::appendSqliteStrictTableOption(QStringLiteral("CREATE TABLE kv (k TEXT PRIMARY KEY, v ANY);"), true, true),
                 QStringLiteral("CREATE TABLE kv (k TEXT PRIMARY KEY, v ANY) WITHOUT ROWID, STRICT;"));
        QVERIFY(quesail::buildPostgresConstraintsPropertiesSql(QStringLiteral("public"), QStringLiteral("orders"))
                    .contains(QStringLiteral("pg_catalog.pg_constraint")));

        QCOMPARE(quesail::buildQuickTableSelectSql(
                     quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("events"), {}, 100, true),
                 QStringLiteral("select * from `app`.`events` limit 100;"));
    }

    // BJ12 & BJ13 & BJ15: Auto-fit column pixel width, structure search, settings prefs, SQL Server auth hints
    {
        const int colPx = quesail::ui::computeAutoFitColumnPixelWidth(
            QStringLiteral("description"),
            QStringList{QStringLiteral("short"), QStringLiteral("longer descriptive cell value")}, 8, 64, 640);
        QVERIFY(colPx >= 29 * 8 + 32);

        const auto idxList = quesail::ui::filterStructureRowsByQuery(
            {QStringLiteral("id"), QStringLiteral("created_at"), QStringLiteral("tenant_key")},
            {QStringLiteral("bigint"), QStringLiteral("timestamp"), QStringLiteral("varchar")},
            {QString{}, QStringLiteral("审计时间"), QStringLiteral("租户")},
            QStringLiteral("审计"));
        QCOMPARE(idxList, QVector<int>{1});

        ApplicationSettings s;
        s.disableFkDictionaryOnEdit = true;
        s.useMonospaceGridFont = true;
        s.prominentConnectionColorBanner = false;
        s.lowercaseGeneratedSqlKeywords = true;
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings loaded;
        QVERIFY(importSanitizedSettingsBundle(bundle, loaded));
        QCOMPARE(loaded.disableFkDictionaryOnEdit, true);
        QCOMPARE(loaded.useMonospaceGridFont, true);
        QCOMPARE(loaded.prominentConnectionColorBanner, false);
        QCOMPARE(loaded.lowercaseGeneratedSqlKeywords, true);

        const auto winAuth = quesail::evaluateSqlServerAuthOptions(true, false, QStringLiteral("SQLEXPRESS"), 10);
        QVERIFY(!winAuth.requiresUserPassword);
        QVERIFY(!winAuth.requiresExplicitPort);
        QCOMPARE(winAuth.hints.size(), 2);

        const auto mfaAuth = quesail::evaluateSqlServerAuthOptions(false, true, {}, 16);
        QVERIFY(mfaAuth.reuseMfaBrowserTokenCache);
    }
}

void WorkbenchRegressionTest::testSprintBJBugFixesAndRegressions() {
    // Regression BJ4 & BJ5 & BJ6: Zero IDENTITY increment rejected; DB2 decimal scale clamped <= precision; generated normal col is writable
    {
        bool badIdentThrew = false;
        try {
            (void)quesail::formatSqlServerIdentityClause(1, 0);
        } catch (const std::exception &) {
            badIdentThrew = true;
        }
        QVERIFY(badIdentThrew);

        QCOMPARE(quesail::normalizeDb2DecimalColumnType(5, 10), QStringLiteral("DECIMAL(5, 5)"));
        quesail::TableColumn normalCol;
        normalCol.name = QStringLiteral("email");
        QVERIFY(!quesail::isColumnGeneratedReadOnly(normalCol));
    }

    // Regression BJ2 & BJ10 & BJ11: BigQuery rejects invalid project id; SQLite STRICT avoids double keyword; SQLServer quick SELECT uses TOP
    {
        QVERIFY(quesail::buildBigQueryTableDetailsSql(QStringLiteral("BAD_PROJECT"), QStringLiteral("ds"), QStringLiteral("tbl")).isEmpty());
        QCOMPARE(quesail::appendSqliteStrictTableOption(QStringLiteral("CREATE TABLE x (id INT) STRICT;"), true, false),
                 QStringLiteral("CREATE TABLE x (id INT) STRICT;"));
        QCOMPARE(quesail::buildQuickTableSelectSql(quesail::DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("logs"), {}, 50, false),
                 QStringLiteral("SELECT TOP (50) * FROM [dbo].[logs];"));
    }
}

void WorkbenchRegressionTest::testSprintBKFeatures() {
    // BK1 & BK2 & BK3: Export aliases/timestamps/decimal locale, XLSX chunking/OpenOffice A1 refs, pg_dump table filter & per-table files
    {
        QCOMPARE(quesail::resolveExportColumnHeaders({QStringLiteral("c1"), QStringLiteral("c2")},
                                                     {QStringLiteral("order_total"), QString{}}),
                 (QStringList{QStringLiteral("order_total"), QStringLiteral("c2")}));
        QCOMPARE(quesail::formatCsvTimestampForExcel(QStringLiteral("2026-12-14 11:10:05.123456"), true),
                 QStringLiteral("2026-12-14 11:10:05"));
        QCOMPARE(quesail::formatLocalizedCsvDecimal(QStringLiteral("-1234.56"), QLatin1Char(',')),
                 QStringLiteral("-1234,56"));

        const auto chunk = quesail::planXlsxRowChunking(120001, 50000);
        QCOMPARE(chunk.sheetCount, 3);
        QVERIFY(chunk.splitRequired);
        QCOMPARE(quesail::formatOpenOfficeCompatibleXlsxCellRef(0, 0), QStringLiteral("A1"));
        QCOMPARE(quesail::formatOpenOfficeCompatibleXlsxCellRef(9, 27), QStringLiteral("AB10"));

        QCOMPARE(quesail::buildPgDumpSelectedTableArgs({QStringLiteral("public.orders")}, {QStringLiteral("public.audit_tmp")}),
                 (QStringList{QStringLiteral("--table=public.orders"), QStringLiteral("--exclude-table=public.audit_tmp")}));
        const auto sepFiles = quesail::planSeparateTableDumpFiles(
            QStringLiteral("/tmp/dumps"), {QStringLiteral("users"), QStringLiteral("orders")}, QStringLiteral("sql"));
        QCOMPARE(sepFiles.size(), 2);
        QVERIFY(sepFiles.at(1).filePath.endsWith(QStringLiteral("/orders.sql")));
    }

    // BK4 & BK5 & BK6: In-place tab context update, unsaved close confirm, single-table SELECT edit target, integer coercion, tree state & Firebird/IRIS
    {
        QVector<quesail::ui::TabConnectionContext> tabs{
            {1, QStringLiteral("p1"), QStringLiteral("db1"), quesail::ConnectionEnvironment::Development, QColor{}},
            {2, QStringLiteral("p1"), QStringLiteral("db2"), quesail::ConnectionEnvironment::Production, QColor{}}
        };
        QVERIFY(quesail::ui::updateTabConnectionContextInPlace(
            tabs, 2, QStringLiteral("p2"), QStringLiteral("prod_new"), quesail::ConnectionEnvironment::Production, false));
        QCOMPARE(tabs.at(0).databaseName, QStringLiteral("db1"));
        QCOMPARE(tabs.at(1).databaseName, QStringLiteral("prod_new"));
        QVERIFY(quesail::ui::shouldConfirmBeforeClosingQueryTab(true, QStringLiteral("SELECT 1;"), true));

        const auto selTarget = quesail::detectEditableSingleTableFromSelect(
            QStringLiteral("SELECT id, name FROM \"public\".\"customers\" WHERE active = true;"));
        QVERIFY(selTarget.editable);
        QCOMPARE(selTarget.schema, QStringLiteral("public"));
        QCOMPARE(selTarget.table, QStringLiteral("customers"));

        const auto iv = quesail::coerceIntegerCellSafely(QVariant(QStringLiteral("  4096 ")));
        QVERIFY(iv.has_value());
        QCOMPARE(*iv, qint64(4096));

        const QSet<QString> kept = quesail::intersectExpandedTreeKeysOnRefresh(
            {QStringLiteral("db1/public"), QStringLiteral("db1/dropped")},
            {QStringLiteral("db1/public"), QStringLiteral("db1/new_s")});
        QCOMPARE(kept, QSet<QString>{QStringLiteral("db1/public")});

        QCOMPARE(quesail::fuzzyRankTableFilterMatches({QStringLiteral("z_ord"), QStringLiteral("ord"), QStringLiteral("app_orders")}, QStringLiteral("ord")).first(),
                 QStringLiteral("ord"));
        QCOMPARE(quesail::preserveExactQuotedObjectName(QStringLiteral("\" leading_space\""), true),
                 QStringLiteral(" leading_space"));
        QVERIFY(quesail::isIrisSystemSchemaOrTable(QStringLiteral("%Library")));
        QVERIFY(quesail::isIrisSystemSchemaOrTable(QStringLiteral("Ens_Config")));
    }

    // BK7, BK8, BK9, BK10, BK11: PG ENUM values/ADD VALUE, template vars (no password!), IANA tz, ORA-17820, zoom clamp, fetch budget, shortcut norm
    {
        QVERIFY(quesail::buildPostgresEnumValuesCatalogSql(QStringLiteral("public"), QStringLiteral("order_status"))
                    .contains(QStringLiteral("pg_catalog.pg_enum")));
        QCOMPARE(quesail::buildPostgresAddEnumValueSql(QStringLiteral("public"), QStringLiteral("order_status"),
                                                       QStringLiteral("refunded"), QStringLiteral("paid"), true),
                 QStringLiteral("ALTER TYPE \"public\".\"order_status\" ADD VALUE IF NOT EXISTS 'refunded' AFTER 'paid';"));

        QCOMPARE(quesail::expandConnectionTemplateVariables(
                     QStringLiteral("jdbc:postgresql://${host}:${port}/${database}?currentSchema=${schema}&user=${user}&pw=${password}"),
                     QStringLiteral("pg.internal"), 5432, QStringLiteral("core"), QStringLiteral("app"), QStringLiteral("alice")),
                 QStringLiteral("jdbc:postgresql://pg.internal:5432/core?currentSchema=app&user=alice&pw=${password}"));

        QVERIFY(quesail::isValidIanaTimezoneSetting(QStringLiteral("Asia/Shanghai")));
        QVERIFY(!quesail::isValidIanaTimezoneSetting(QStringLiteral("Mars/Olympus/Mons/Extra")));
        QVERIFY(quesail::diagnoseOracleConnectionDescriptorError(QStringLiteral("ORA-17820: Invalid service name"))
                    .contains(QStringLiteral("Service Name")));

        const auto zoom = quesail::clampDashboardChartZoom(128.0, 300, 0.25, 16.0);
        QVERIFY(zoom.clamped);
        QCOMPARE(zoom.zoomFactor, 16.0);
        QCOMPARE(zoom.visibleWindowSeconds, 19);

        const auto budget = quesail::computeSafeFetchBatchBudget(1024 * 1024, 16 * 1024 * 1024, 1000);
        QVERIFY(budget.reducedForWideRow);
        QCOMPARE(budget.recommendedRowsPerFetch, 16);

        QCOMPARE(quesail::normalizeShortcutSequenceInput(QStringLiteral("ctrl + tab")), QStringLiteral("Ctrl+Tab"));
    }

    // BK12, BK13, BK14, BK15: Preferences, batched multi-row INSERT, query history dedup, data compare equal
    {
        ApplicationSettings s;
        s.autofocusEditorOnNewTab = false;
        s.colorCodeTabsByConnection = true;
        s.confirmCloseUnsavedQueryTab = false;
        s.alwaysPrettyPrintJsonCells = true;
        s.displayTimezone = QStringLiteral("America/New_York");
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings loaded;
        QVERIFY(importSanitizedSettingsBundle(bundle, loaded));
        QCOMPARE(loaded.autofocusEditorOnNewTab, false);
        QCOMPARE(loaded.alwaysPrettyPrintJsonCells, true);
        QCOMPARE(loaded.displayTimezone, QStringLiteral("America/New_York"));

        const QStringList batchSql = quesail::buildBatchedMultiRowInsertSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("items"),
            QStringList{QStringLiteral("id"), QStringLiteral("name")},
            {{QStringLiteral("1"), QStringLiteral("a")}, {QStringLiteral("2"), QStringLiteral("b")}}, 500);
        QCOMPARE(batchSql.size(), 1);
        QVERIFY(batchSql.at(0).contains(QStringLiteral("('1', 'a'),\n('2', 'b');")));

        QVector<quesail::QueryHistoryEntry> entries(3);
        entries[0].executedAtUtcMs = 100;
        entries[0].profileId = QStringLiteral("p1");
        entries[0].database = QStringLiteral("d1");
        entries[0].sql = QStringLiteral("SELECT   * FROM t;");
        entries[1].executedAtUtcMs = 200;
        entries[1].profileId = QStringLiteral("p1");
        entries[1].database = QStringLiteral("d1");
        entries[1].sql = QStringLiteral("SELECT * FROM t;");
        entries[2].executedAtUtcMs = 150;
        entries[2].profileId = QStringLiteral("p1");
        entries[2].database = QStringLiteral("d1");
        entries[2].sql = QStringLiteral("SELECT 2;");
        const auto deduped = quesail::deduplicateRecentHistoryEntries(entries, 10);
        QCOMPARE(deduped.size(), 2);
        QCOMPARE(deduped.at(0).executedAtUtcMs, qint64(200));

        quesail::DataCompareOptions cmpOpts;
        cmpOpts.trimStrings = true;
        cmpOpts.caseInsensitiveStrings = true;
        cmpOpts.nullEqualsEmpty = true;
        QVERIFY(quesail::dataCompareValuesEqual(QStringLiteral("  Hello "), QStringLiteral("hello"), cmpOpts));
        QVERIFY(quesail::dataCompareValuesEqual(QVariant(), QStringLiteral(" "), cmpOpts));
    }
}

void WorkbenchRegressionTest::testSprintBKBugFixesAndRegressions() {
    // Regression BK1 & BK2 & BK5: Non-decimal IP strings untouched; Excel bounds enforced; JOIN SELECT rejected for editing
    {
        QCOMPARE(quesail::formatLocalizedCsvDecimal(QStringLiteral("192.168.1.1"), QLatin1Char(',')),
                 QStringLiteral("192.168.1.1"));
        QVERIFY(quesail::formatOpenOfficeCompatibleXlsxCellRef(2000000, 0).isEmpty());
        QVERIFY(!quesail::detectEditableSingleTableFromSelect(
                     QStringLiteral("SELECT u.id FROM users u JOIN orders o ON o.uid = u.id;")).editable);
        QVERIFY(!quesail::coerceIntegerCellSafely(QStringLiteral("abc")).has_value());
    }

    // Regression BK3 & BK9 & BK15: pg_dump rejects semicolon; NaN chart zoom resets to 1.0; strict DataCompare rejects NULL==empty
    {
        bool badTableThrew = false;
        try {
            (void)quesail::buildPgDumpSelectedTableArgs({QStringLiteral("t; DROP TABLE x")});
        } catch (const std::exception &) {
            badTableThrew = true;
        }
        QVERIFY(badTableThrew);

        const auto nanZoom = quesail::clampDashboardChartZoom(std::numeric_limits<double>::quiet_NaN(), 300);
        QVERIFY(nanZoom.clamped);
        QCOMPARE(nanZoom.zoomFactor, 1.0);

        quesail::DataCompareOptions strictOpts;
        strictOpts.nullEqualsEmpty = false;
        QVERIFY(!quesail::dataCompareValuesEqual(QVariant(), QStringLiteral(""), strictOpts));
    }
}

void WorkbenchRegressionTest::testSprintBLFeatures() {
    // BL1 & BL2 & BL3: Binary PK predicate, PK value update, PG composite literal, DEFINER strip, safe mysqldump flags, CSV line endings & column defaults
    {
        const QByteArray pkBytes = QByteArray::fromHex("0102aabb");
        QCOMPARE(quesail::formatBinaryPrimaryKeyPredicate(quesail::DatabaseKind::MariaDB, QStringLiteral("uid"), pkBytes),
                 QStringLiteral("`uid` = UNHEX('0102AABB')"));
        QCOMPARE(quesail::formatBinaryPrimaryKeyPredicate(quesail::DatabaseKind::PostgreSQL, QStringLiteral("uid"), pkBytes),
                 QStringLiteral("\"uid\" = '\\x0102aabb'::bytea"));

        QCOMPARE(quesail::buildPrimaryKeyChangeUpdateSql(
                     quesail::DatabaseKind::MySQL, QStringLiteral("`app`.`users`"),
                     QStringLiteral("id"), QVariant(10), QVariant(20), QStringLiteral("INT")),
                 QStringLiteral("UPDATE `app`.`users` SET `id` = 20 WHERE `id` = 10;"));

        QCOMPARE(quesail::formatPostgresCompositeTypeLiteral({QStringLiteral("10 Main"), QStringLiteral("Austin")}, QStringLiteral("public.addr_t")),
                 QStringLiteral("'(\"10 Main\",\"Austin\")'::\"public\".\"addr_t\""));

        const QString stripped = quesail::stripMysqlDefinerClauses(
            QStringLiteral("CREATE /*!50013 DEFINER=`admin`@`%` SQL SECURITY DEFINER */ VIEW v1 AS SELECT 'DEFINER=`keep`' AS txt;"));
        QVERIFY(!stripped.contains(QStringLiteral("DEFINER=`admin`")));
        QVERIFY(stripped.contains(QStringLiteral("'DEFINER=`keep`'")));

        QStringList rejected;
        const QStringList safeFlags = quesail::filterSafeMysqlDumpExtraFlags(
            {QStringLiteral("--single-transaction"), QStringLiteral("--routines"), QStringLiteral("--tab=/tmp;rm -rf /")}, &rejected);
        QCOMPARE(safeFlags, (QStringList{QStringLiteral("--single-transaction"), QStringLiteral("--routines")}));
        QCOMPARE(rejected.size(), 1);

        QCOMPARE(quesail::sanitizeCsvRecordTrailingLineEndings({QStringLiteral("a"), QStringLiteral("b\r\n")}),
                 (QStringList{QStringLiteral("a"), QStringLiteral("b")}));

        const auto mapped = quesail::projectImportRowsWithDefaults(
            {QStringList{QStringLiteral("101")}},
            {{QStringLiteral("id"), 0, QString{}}, {QStringLiteral("status"), -1, QStringLiteral("pending")}});
        QCOMPARE(mapped.at(0), (QStringList{QStringLiteral("101"), QStringLiteral("pending")}));
    }

    // BL4 & BL5 & BL6: Native SSH CLI args (socket/Kerberos/Tailscale), PEM DER decode & sslmode, AI proxy without secret leak
    {
        quesail::SshCliTunnelSpec ssh;
        ssh.sshUser = QStringLiteral("ops");
        ssh.sshHost = QStringLiteral("bastion.tailnet.ts.net");
        ssh.localPort = 15432;
        ssh.remoteUnixSocketPath = QStringLiteral("/var/run/postgresql/.s.PGSQL.5432");
        ssh.enableGssapiKerberos = true;
        QVERIFY(quesail::isTailscaleSshHost(ssh.sshHost));
        QVERIFY(quesail::isTailscaleSshHost(QStringLiteral("100.80.12.5")));
        const QStringList sshArgs = quesail::buildNativeSshCliTunnelArgs(ssh);
        QVERIFY(sshArgs.contains(QStringLiteral("GSSAPIAuthentication=yes")));
        QVERIFY(sshArgs.contains(QStringLiteral("127.0.0.1:15432:/var/run/postgresql/.s.PGSQL.5432")));

        QString pemErr;
        const QString validPem = QStringLiteral(
            "-----BEGIN CERTIFICATE-----\nAQIDBA==\n-----END CERTIFICATE-----\n");
        const QByteArray der = quesail::extractPemCertificateDerBytes(validPem, &pemErr);
        QCOMPARE(der, QByteArray::fromHex("01020304"));
        QCOMPARE(quesail::normalizePostgresSslMode(QStringLiteral("verify-full")), QStringLiteral("verify-full"));

        const auto proxy = quesail::validateAiAssistantProxyUrl(QStringLiteral("socks5://alice:s3cret@proxy.internal:1080"));
        QVERIFY(proxy.valid);
        QVERIFY(proxy.hasAuth);
        QCOMPARE(proxy.sanitizedDisplayUrl, QStringLiteral("socks5://proxy.internal:1080"));
        QVERIFY(!proxy.sanitizedDisplayUrl.contains(QStringLiteral("s3cret")));
    }

    // BL7, BL8, BL9, BL10: Invisible column, MariaDB BASE TABLE, SQL Server version-safe is_external, PG lock timeout, LIKE escape & ProxySQL
    {
        QVERIFY(quesail::isColumnMarkedInvisible(QStringLiteral("STORED GENERATED INVISIBLE")));
        QVERIFY(quesail::buildMariaDbTablesExcludingSequencesSql(QStringLiteral("app")).contains(QStringLiteral("TABLE_TYPE = 'BASE TABLE'")));
        QVERIFY(quesail::buildSqlServerTablesVersionSafeSql(QStringLiteral("dbo"), 11).contains(QStringLiteral("CAST(0 AS BIT) AS is_external")));
        QVERIFY(quesail::buildSqlServerTablesVersionSafeSql(QStringLiteral("dbo"), 15).contains(QStringLiteral("t.is_external")));
        QCOMPARE(quesail::buildPostgresMetadataLockSafePrefix(1500, 4000),
                 QStringLiteral("SET LOCAL lock_timeout = '1500ms';\nSET LOCAL statement_timeout = '4000ms';"));

        QCOMPARE(quesail::escapeLikePatternForDialect(quesail::DatabaseKind::SQLServer, QStringLiteral("[foo]_100%")),
                 QStringLiteral("[[]foo][_]100[%]"));
        QVERIFY(quesail::isProxySqlAdminEndpoint(quesail::DatabaseKind::MySQL, 6032));
        QCOMPARE(quesail::buildProxySqlAdminTablesCatalogSql(QStringLiteral("stats")),
                 QStringLiteral("SHOW TABLES FROM `stats`;"));
    }

    // BL11, BL12, BL13, BL14, BL15: Grid layout reconciliation, pinned tables & search history, dropped SQL/ZIP queue, prefs, ERD comment merge
    {
        quesail::ui::GridColumnLayoutState saved;
        saved.orderedColumns = {QStringLiteral("email"), QStringLiteral("id"), QStringLiteral("dropped")};
        saved.hiddenColumns = {QStringLiteral("dropped"), QStringLiteral("email")};
        saved.columnWidthsPx.insert(QStringLiteral("email"), 220);
        saved.columnWidthsPx.insert(QStringLiteral("dropped"), 150);
        const auto reconciled = quesail::ui::reconcileGridColumnLayoutOnRefresh(
            saved, {QStringLiteral("id"), QStringLiteral("email"), QStringLiteral("created_at")});
        QCOMPARE(reconciled.orderedColumns, (QStringList{QStringLiteral("email"), QStringLiteral("id"), QStringLiteral("created_at")}));
        QCOMPARE(reconciled.hiddenColumns, QSet<QString>{QStringLiteral("email")});
        QVERIFY(!reconciled.columnWidthsPx.contains(QStringLiteral("dropped")));

        QCOMPARE(quesail::sortTablesWithPinnedFirst({QStringLiteral("users"), QStringLiteral("audit"), QStringLiteral("orders")},
                                                    {QStringLiteral("users")}, true),
                 (QStringList{QStringLiteral("users"), QStringLiteral("audit"), QStringLiteral("orders")}));
        QCOMPARE(quesail::upsertSavedSearchPattern({QStringLiteral("log"), QStringLiteral("user")}, QStringLiteral("user"), 5),
                 (QStringList{QStringLiteral("user"), QStringLiteral("log")}));

        const auto dropQueue = quesail::classifyDroppedSqlImportPaths(
            {QStringLiteral("/a/1.sql"), QStringLiteral("/a/bundle.zip"), QStringLiteral("/a/readme.txt"), QStringLiteral("/a/1.sql")});
        QCOMPARE(dropQueue.sqlFiles.size(), 1);
        QCOMPARE(dropQueue.zipArchives.size(), 1);
        QCOMPARE(dropQueue.ignoredFiles.size(), 1);

        ApplicationSettings s;
        s.disableAutoPkOrderOnPreview = true;
        s.showColumnTypeInGridHeader = true;
        s.capitalizeGeneratedTableAliases = true;
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings loaded;
        QVERIFY(importSanitizedSettingsBundle(bundle, loaded));
        QCOMPARE(loaded.disableAutoPkOrderOnPreview, true);
        QCOMPARE(loaded.showColumnTypeInGridHeader, true);
        QCOMPARE(loaded.capitalizeGeneratedTableAliases, true);

        quesail::er::Project proj;
        quesail::TableDefinition td;
        td.node.object = QStringLiteral("orders");
        quesail::TableColumn col;
        col.name = QStringLiteral("status");
        td.columns.append(col);
        proj.add(td);
        const int updated = quesail::er::mergeCommentsIntoErProject(
            proj,
            {{QStringLiteral("ORDERS"), QStringLiteral("Customer Orders")}},
            {{QStringLiteral("orders"), {{QStringLiteral("status"), QStringLiteral("Order State")}}}});
        QCOMPARE(updated, 2);
        QCOMPARE(proj.entities.at(0).table.comment, QStringLiteral("Customer Orders"));
        QCOMPARE(proj.entities.at(0).table.columns.at(0).comment, QStringLiteral("Order State"));
    }
}

void WorkbenchRegressionTest::testSprintBLBugFixesAndRegressions() {
    // Regression BL4 & BL5 & BL6: Reject SSH path traversal/shell injection; reject hyphen '2d' in PEM base64; invalid AI proxy scheme rejected
    {
        bool badSshThrew = false;
        try {
            quesail::SshCliTunnelSpec bad;
            bad.sshHost = QStringLiteral("bastion;id");
            bad.localPort = 5432;
            bad.remotePort = 5432;
            (void)quesail::buildNativeSshCliTunnelArgs(bad);
        } catch (const std::exception &) {
            badSshThrew = true;
        }
        QVERIFY(badSshThrew);
        QVERIFY(!quesail::isTailscaleSshHost(QStringLiteral("192.168.1.50")));

        QString err;
        const QByteArray badDer = quesail::extractPemCertificateDerBytes(
            QStringLiteral("-----BEGIN CERTIFICATE-----\nAQID-BAD\n-----END CERTIFICATE-----"), &err);
        QVERIFY(badDer.isEmpty());
        QVERIFY(err.contains(QStringLiteral("0x2d")));

        QVERIFY(!quesail::validateAiAssistantProxyUrl(QStringLiteral("ftp://proxy.internal:21")).valid);
    }

    // Regression BL1 & BL9: Reject null binary PK; non-MySQL endpoint is never ProxySQL
    {
        bool badBinThrew = false;
        try {
            (void)quesail::formatBinaryPrimaryKeyPredicate(quesail::DatabaseKind::PostgreSQL, QStringLiteral("id"), QByteArray{});
        } catch (const std::exception &) {
            badBinThrew = true;
        }
        QVERIFY(badBinThrew);
        QVERIFY(!quesail::isProxySqlAdminEndpoint(quesail::DatabaseKind::PostgreSQL, 6032));
    }
}

void WorkbenchRegressionTest::testDamengLiveDiagnosticsAndInsertHelperFastPath() {
    const auto cancel = std::make_shared<std::atomic_bool>(false);

    // 1. Valid Dameng SQL parses with no syntax errors (not bypassed to empty "由服务器校验").
    const auto okRes = checkEditorSql(
        QStringLiteral("SELECT 1 FROM DUAL"), quesail::DatabaseKind::Dameng, {}, {}, cancel);
    QVERIFY2(!okRes.status.contains(QStringLiteral("由服务器校验")), qPrintable(okRes.status));
    QVERIFY(std::none_of(okRes.diagnostics.cbegin(), okRes.diagnostics.cend(),
                         [](const SqlEditorDiagnostic &d) { return d.error; }));

    // 2. Broken Dameng SQL reports syntax diagnostics with underline range.
    const auto errRes = checkEditorSql(
        QStringLiteral("SELECT * FROM"), quesail::DatabaseKind::Dameng, {}, {}, cancel);
    QVERIFY(std::any_of(errRes.diagnostics.cbegin(), errRes.diagnostics.cend(),
                        [](const SqlEditorDiagnostic &d) { return d.error; }));

    // 3. findInsertColumnValuePair fast-path skips non-INSERT SQL cleanly and slices large multi-statement scripts.
    const auto noInsert = quesail::findInsertColumnValuePair(
        QStringLiteral("SELECT a, b FROM users WHERE id = 1"), 10, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(!noInsert.valid);

    const QString bigPrefix = QString(20000, QLatin1Char(' ')) + QStringLiteral("SELECT 1;\n");
    const QString stmt = QStringLiteral("INSERT INTO items (code, label) VALUES ('k1', 'v1');");
    const QString fullSql = bigPrefix + stmt;
    const int labelPos = bigPrefix.size() + stmt.indexOf(QStringLiteral("label"));
    const auto hit = quesail::findInsertColumnValuePair(fullSql, labelPos, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(hit.valid);
    QCOMPARE(hit.columnName, QStringLiteral("label"));
    QCOMPARE(hit.columnIndex, 1);
    QCOMPARE(fullSql.mid(hit.valStart, hit.valLength), QStringLiteral("'v1'"));
}

void WorkbenchRegressionTest::testSprintBMFeatures() {
    // BM1: mysqldump compression, export header descriptions, safe grid selection CSV, stateless temporal formatting
    {
        const QStringList args1 = quesail::appendMysqlDumpCompressionFlag({QStringLiteral("--single-transaction")}, true);
        QCOMPARE(args1, QStringList({QStringLiteral("--single-transaction"), QStringLiteral("--compress")}));
        const QStringList args2 = quesail::appendMysqlDumpCompressionFlag({QStringLiteral("-C"), QStringLiteral("mydb")}, true);
        QCOMPARE(args2.count(QStringLiteral("--compress")), 0);

        const QStringList names{QStringLiteral("usr_id"), QStringLiteral("email"), QStringLiteral("raw_col")};
        const QStringList descs{QStringLiteral("User ID"), QStringLiteral("email"), QString()};
        QCOMPARE(quesail::formatExportColumnHeadersWithDescriptions(names, descs, quesail::ExportHeaderFormat::DescriptionOnly),
                 QStringList({QStringLiteral("User ID"), QStringLiteral("email"), QStringLiteral("raw_col")}));
        QCOMPARE(quesail::formatExportColumnHeadersWithDescriptions(names, descs, quesail::ExportHeaderFormat::NameAndDescription),
                 QStringList({QStringLiteral("usr_id (User ID)"), QStringLiteral("email"), QStringLiteral("raw_col")}));

        const QString csv = quesail::formatGridSelectionAsCsvSafely(
            {QStringLiteral("id"), QStringLiteral("name")},
            {{QStringLiteral("1"), QStringLiteral("Alice, Bob")}, {QStringLiteral("2"), QStringLiteral("Carol")}},
            {1}, {0, 1}, true);
        QCOMPARE(csv, QStringLiteral("id,name\n2,Carol"));

        bool validTs = false;
        const QString formatted = quesail::formatExportTemporalCellThreadSafe(2024, 2, 29, 9, 5, 3, &validTs);
        QVERIFY(validTs);
        QCOMPARE(formatted, QStringLiteral("2024-02-29 09:05:03"));
    }

    // BM2: PostgreSQL 17/18+ dump version check & local client AArch64 paths
    {
        const auto okSame = quesail::validatePgDumpVersionCompatibility(17, 17);
        QVERIFY(okSame.compatible);
        QVERIFY(!okSame.warningOnly);
        const auto okNewer = quesail::validatePgDumpVersionCompatibility(18, 17);
        QVERIFY(okNewer.compatible);
        QVERIFY(okNewer.warningOnly);

        const QStringList macArm = quesail::candidateLocalClientBinaryDirs(
            QStringLiteral("pg_dump"), QStringLiteral("macos"), QStringLiteral("arm64"));
        QVERIFY(!macArm.isEmpty());
        QCOMPARE(macArm.first(), QStringLiteral("/opt/homebrew/bin"));
        const QStringList linuxArm = quesail::candidateLocalClientBinaryDirs(
            QStringLiteral("pg_dump"), QStringLiteral("linux"), QStringLiteral("aarch64"));
        QVERIFY(linuxArm.contains(QStringLiteral("/usr/lib/postgresql/17/bin")));
    }

    // BM3: ClickHouse ALTER UPDATE, JSON dirty check, ClickHouse UTC Date normalization
    {
        const QString sql = quesail::buildClickHouseAlterUpdateSql(
            QStringLiteral("analytics"), QStringLiteral("events"),
            {{QStringLiteral("status"), QStringLiteral("'processed'")}},
            QStringLiteral("id = 42"));
        QVERIFY(sql.contains(QStringLiteral("ALTER TABLE `analytics`.`events` UPDATE `status` = 'processed' WHERE id = 42;")));

        QVERIFY(quesail::isGridCellValueModified(
            QStringLiteral("{\"a\":1}"), QStringLiteral("{\"a\":2}"), QStringLiteral("jsonb")));
        QVERIFY(!quesail::isGridCellValueModified(
            QStringLiteral("{\"a\": 1}"), QStringLiteral("{\"a\":1}"), QStringLiteral("json")));

        QCOMPARE(quesail::normalizeClickHouseDateLiteral(QStringLiteral("2023-10-17T00:00:00Z"), QStringLiteral("Date32")),
                 QStringLiteral("2023-10-17"));
        QCOMPARE(quesail::normalizeClickHouseDateLiteral(QStringLiteral("2023-10-17T08:15:30Z"), QStringLiteral("DateTime32")),
                 QStringLiteral("2023-10-17 08:15:30"));
    }

    // BM4: Binary BYTEA hex preview, full small array preview, Redis filter patterns
    {
        const QByteArray payload = QByteArray::fromHex("deadbeef01");
        QCOMPARE(quesail::formatBinaryCellHexPreview(payload, 64, true), QStringLiteral("\\xdeadbeef01"));
        QCOMPARE(quesail::formatBinaryCellHexPreview(payload, 2, false), QStringLiteral("0xdead... (5 bytes)"));

        QCOMPARE(quesail::formatArrayCellPreview({QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")}, 10),
                 QStringLiteral("[a, b, c]"));
        QCOMPARE(quesail::buildRedisKeyFilterPattern(QStringLiteral("session"), quesail::RedisKeyFilterMode::StartsWith),
                 QStringLiteral("session*"));
    }

    // BM5 & BM6: ClickHouse query cancel/scoped tables/Point WKT & DuckDB S3 endpoint/WKT projection
    {
        QCOMPARE(quesail::buildClickHouseKillQuerySql(QStringLiteral("q-123"), true),
                 QStringLiteral("KILL QUERY WHERE query_id = 'q-123' SYNC"));
        const QString tablesSql = quesail::buildClickHouseScopedTablesSql(QStringLiteral("metrics"));
        QVERIFY(tablesSql.contains(QStringLiteral("WHERE database = 'metrics'")));
        QVERIFY(quesail::isClickHouseGeoTypeName(QStringLiteral("Nullable(Point)")));
        QCOMPARE(quesail::formatClickHousePointValueAsWkt(QStringLiteral("(12.5, -3.25)")),
                 QStringLiteral("POINT(12.5 -3.25)"));

        quesail::DuckDbS3EndpointSpec s3;
        s3.secretName = QStringLiteral("corp_s3");
        s3.endpoint = QStringLiteral("https://s3storage.internal:9000/");
        s3.region = QStringLiteral("us-east-1");
        s3.useSsl = true;
        s3.pathStyle = true;
        const QString secretSql = quesail::buildDuckDbS3SecretSql(s3);
        QVERIFY(secretSql.contains(QStringLiteral("ENDPOINT 's3storage.internal:9000'")));
        QVERIFY(secretSql.contains(QStringLiteral("PROVIDER CREDENTIAL_CHAIN")));
        QVERIFY(quesail::isDuckDbSpatialGeometryType(QStringLiteral("GEOMETRY")));
        QCOMPARE(quesail::buildDuckDbGeometryWktProjectionExpr(QStringLiteral("geom"), QStringLiteral("GEOMETRY")),
                 QStringLiteral("ST_AsText(\"geom\")"));
    }

    // BM7: Table designer column sorting, MySQL partitions SQL, PG version capabilities, Kingbase ADD COLUMN
    {
        quesail::TableColumn c1; c1.name = QStringLiteral("zeta"); c1.type = QStringLiteral("varchar(20)");
        quesail::TableColumn c2; c2.name = QStringLiteral("alpha"); c2.type = QStringLiteral("bigint");
        const QVector<int> byName = quesail::sortTableDesignerColumnIndices({c1, c2}, quesail::TableDesignerColumnSortKey::Name, true);
        QCOMPARE(byName, QVector<int>({1, 0}));

        const QString partSql = quesail::buildMysqlTablePartitionsMetadataSql(QStringLiteral("shop"), QStringLiteral("orders"));
        QVERIFY(partSql.contains(QStringLiteral("information_schema.PARTITIONS")));

        QVERIFY(quesail::detectPostgresDdlCapabilities(16).supportsGeneratedStored);
        QVERIFY(!quesail::detectPostgresDdlCapabilities(9, 2).supportsIdentityColumns);

        quesail::TableColumn kbCol;
        kbCol.name = QStringLiteral("status");
        kbCol.type = QStringLiteral("VARCHAR(20)");
        kbCol.nullable = false;
        kbCol.comment = QStringLiteral("Row state");
        const QStringList kbSql = quesail::buildKingbaseAddColumnStatements(QStringLiteral("public"), QStringLiteral("users"), kbCol);
        QCOMPARE(kbSql.size(), 2);
        QCOMPARE(kbSql.at(0), QStringLiteral("ALTER TABLE \"public\".\"users\" ADD COLUMN \"status\" VARCHAR(20) NOT NULL;"));
        QCOMPARE(kbSql.at(1), QStringLiteral("COMMENT ON COLUMN \"public\".\"users\".\"status\" IS 'Row state';"));
    }

    // BM8: ER INHERITS clause, FK JOIN SQL generator, case-insensitive FK target lookup
    {
        QCOMPARE(quesail::er::buildPostgresTableInheritsClause({QStringLiteral("public.base_events")}, QStringLiteral("public.audit_events")),
                 QStringLiteral("INHERITS (\"public\".\"base_events\")"));

        quesail::er::Project proj;
        proj.driver = quesail::DatabaseKind::PostgreSQL;

        quesail::TableDefinition usersDef;
        usersDef.node.schema = QStringLiteral("public");
        usersDef.node.object = QStringLiteral("users");
        quesail::TableColumn uId; uId.name = QStringLiteral("id"); uId.primaryKey = 1;
        usersDef.columns.append(uId);
        const auto uid = proj.add(usersDef, true);

        quesail::TableDefinition ordersDef;
        ordersDef.node.schema = QStringLiteral("public");
        ordersDef.node.object = QStringLiteral("orders");
        quesail::TableColumn oId; oId.name = QStringLiteral("id"); oId.primaryKey = 1;
        quesail::TableColumn oUid; oUid.name = QStringLiteral("user_id");
        ordersDef.columns = {oId, oUid};
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.columns = {QStringLiteral("user_id")};
        fk.referenceTable = QStringLiteral("USERS");
        fk.referenceColumns = {QStringLiteral("id")};
        ordersDef.objects.append(fk);
        const auto oid = proj.add(ordersDef, true);

        const QString joinSql = quesail::er::generateErJoinSelectSql(proj, {oid, uid}, true);
        QVERIFY(joinSql.contains(QStringLiteral("INNER JOIN \"public\".\"users\"")));
        QVERIFY(joinSql.contains(QStringLiteral("\"user_id\" = u.\"id\"")));
        QCOMPARE(quesail::er::resolveErRelationTargetEntityIndex(proj, QStringLiteral("PUBLIC"), QStringLiteral("USERS")), 0);
    }

    // BM9 & BM10 & BM11: SSH key inspection, known_hosts, Unix socket, Mongo TLS CA, Snowflake keypair, OpenAI URL
    {
        const QString pkcs8Unenc = QStringLiteral("-----BEGIN PRIVATE KEY-----\nMIIBVQIBADANBgkqhkiG9w0B\n-----END PRIVATE KEY-----");
        const auto keyInfo = quesail::inspectSshPrivateKeyPem(pkcs8Unenc);
        QVERIFY(keyInfo.validPem);
        QVERIFY(!keyInfo.encrypted);

        const QString kh = QStringLiteral("# comment\ndb.example.com ssh-ed25519 AAAA\n[bastion.internal]:2222 ssh-ed25519 BBBB\n");
        QVERIFY(quesail::knownHostsContainsServerEntry(kh, QStringLiteral("DB.EXAMPLE.COM"), 22));
        QVERIFY(quesail::knownHostsContainsServerEntry(kh, QStringLiteral("bastion.internal"), 2222));

        const auto sock = quesail::validateMysqlUnixSocketEndpoint(QStringLiteral("/opt/homebrew/var/mysql/mysql.sock"), true);
        QVERIFY(sock.valid);
        QVERIFY(sock.passwordlessAllowed);
        QVERIFY(!quesail::defaultMysqlUnixSocketCandidates().isEmpty());

        const QString mongoUri = quesail::buildMongoTlsCaUriQuery(QStringLiteral("/etc/ssl/rds-ca.pem"));
        QVERIFY(mongoUri.startsWith(QStringLiteral("tls=true&tlsCAFile=%2Fetc%2Fssl%2Frds-ca.pem")));

        const auto sf = quesail::validateSnowflakeKeyPairAuthOptions(QStringLiteral("xy12345.us-east-1"), QStringLiteral("svc_bi"), QStringLiteral("/keys/rsa_key.p8"));
        QVERIFY(sf.valid);
        QCOMPARE(sf.authenticator, QStringLiteral("SNOWFLAKE_JWT"));

        const auto aiPlan = quesail::resolveOpenAiCompatibleRequestUrl(QStringLiteral("http://127.0.0.1:1234/v1/"), QStringLiteral("/v1/models"));
        QVERIFY(aiPlan.valid);
        QVERIFY(aiPlan.bypassSystemProxy);
        QCOMPARE(aiPlan.resolvedUrl, QStringLiteral("http://127.0.0.1:1234/v1/models"));
    }

    // BM12 & BM13 & BM14 & BM15: Large SQL plan, statement span, connection reorder/group/quick-switch, paths, row band, settings
    {
        const auto bigPlan = quesail::planLargeSqlScriptExecution(10LL * 1024 * 1024, 15000);
        QCOMPARE(bigPlan.batchStatementCount, 500);
        QVERIFY(bigPlan.disablePerStatementUiEcho);
        QVERIFY(bigPlan.disableLiveEditorFolding);

        const QStringList reordered = quesail::reorderConnectionIds(
            {QStringLiteral("c1"), QStringLiteral("c2"), QStringLiteral("c3")}, QStringLiteral("c3"), 0);
        QCOMPARE(reordered, QStringList({QStringLiteral("c3"), QStringLiteral("c1"), QStringLiteral("c2")}));

        QVector<quesail::ConnectionSidebarEntry> entries{
            {QStringLiteral("1"), QStringLiteral("Orders DB"), QStringLiteral("Prod"), QStringLiteral("pg.prod"), QStringLiteral("PostgreSQL"), 1},
            {QStringLiteral("2"), QStringLiteral("Local Scratch"), QString(), QStringLiteral("127.0.0.1"), QStringLiteral("SQLite"), 0},
            {QStringLiteral("3"), QStringLiteral("Analytics"), QStringLiteral("BI"), QStringLiteral("ch.prod"), QStringLiteral("ClickHouse"), 2},
        };
        const auto grouped = quesail::groupAndSortConnections(entries);
        QCOMPARE(grouped.first().group, QStringLiteral("BI"));
        QCOMPARE(grouped.last().group, QString());

        const auto quick = quesail::rankConnectionsForQuickSwitch(entries, QStringLiteral("ord"), {QStringLiteral("1")}, 5);
        QVERIFY(!quick.isEmpty());
        QCOMPARE(quick.first().id, QStringLiteral("1"));

        QCOMPARE(quesail::ui::computeAlternatingRowGroupBand(0, 3), 0);
        QCOMPARE(quesail::ui::computeAlternatingRowGroupBand(3, 3), 1);
        QCOMPARE(quesail::ui::computeAlternatingRowGroupBand(6, 3), 0);
    }
}

void WorkbenchRegressionTest::testSprintBMBugFixesAndRegressions() {
    // Regression BM1: Out-of-bounds/empty grid CSV selection returns empty safely; impossible dates rejected
    {
        QCOMPARE(quesail::formatGridSelectionAsCsvSafely(
                     {QStringLiteral("a")}, {{QStringLiteral("1")}}, {99, -1}, {0}, true),
                 QString());
        QCOMPARE(quesail::formatGridSelectionAsCsvSafely(
                     {QStringLiteral("a")}, {}, {0}, {0}, true),
                 QString());

        bool valid = true;
        QCOMPARE(quesail::formatExportTemporalCellThreadSafe(2026, 4, 31, -1, -1, -1, &valid), QString());
        QVERIFY(!valid);
        valid = true;
        QCOMPARE(quesail::formatExportTemporalCellThreadSafe(2025, 2, 29, -1, -1, -1, &valid), QString());
        QVERIFY(!valid);
    }

    // Regression BM2 & BM5 & BM6: Reject older pg_dump; reject empty/control ClickHouse query_id; reject unsafe DuckDB S3 endpoint
    {
        const auto badPg = quesail::validatePgDumpVersionCompatibility(16, 17);
        QVERIFY(!badPg.compatible);

        bool chThrew = false;
        try {
            (void)quesail::buildClickHouseKillQuerySql(QStringLiteral("q1\nDROP TABLE x"));
        } catch (const std::exception &) {
            chThrew = true;
        }
        QVERIFY(chThrew);

        bool duckThrew = false;
        try {
            quesail::DuckDbS3EndpointSpec badS3;
            badS3.secretName = QStringLiteral("s3_bad");
            badS3.endpoint = QStringLiteral("user@s3.internal");
            (void)quesail::buildDuckDbS3SecretSql(badS3);
        } catch (const std::exception &) {
            duckThrew = true;
        }
        QVERIFY(duckThrew);
    }

    // Regression BM3 & BM4 & BM7 & BM8: ClickHouse empty WHERE rejected; Redis glob escaped; Kingbase reserved keyword quoted; ER self-inherit rejected
    {
        bool chUpdateThrew = false;
        try {
            (void)quesail::buildClickHouseAlterUpdateSql(
                QStringLiteral("db"), QStringLiteral("tbl"), {{QStringLiteral("a"), QStringLiteral("1")}}, QString());
        } catch (const std::exception &) {
            chUpdateThrew = true;
        }
        QVERIFY(chUpdateThrew);

        QCOMPARE(quesail::buildRedisKeyFilterPattern(QStringLiteral("user:*?[a]"), quesail::RedisKeyFilterMode::Contains),
                 QStringLiteral("*user:\\*\\?\\[a\\]*"));

        quesail::TableColumn reservedCol;
        reservedCol.name = QStringLiteral("column");
        reservedCol.type = QStringLiteral("VARCHAR(20)");
        const QStringList kbReserved = quesail::buildKingbaseAddColumnStatements(
            QString(), QStringLiteral("table"), reservedCol);
        QVERIFY(!kbReserved.isEmpty());
        QVERIFY(kbReserved.first().startsWith(QStringLiteral("ALTER TABLE \"table\" ADD COLUMN \"column\"")));

        QString err;
        QCOMPARE(quesail::er::buildPostgresTableInheritsClause(
                     {QStringLiteral("public.orders")}, QStringLiteral("public.orders"), &err),
                 QString());
        QVERIFY(!err.isEmpty());
    }

    // Regression BM9 & BM10 & BM12: OpenSSH none vs encrypted; socket rejects traversal; keep-alive clamps 1s->10s; CLI escaping round-trip; trailing ';' span
    {
        // Base64 of "openssh-key-v1\0" (15) + "\0\0\0\x04" + "none" (4) = 23 bytes
        const QByteArray rawUnenc = QByteArray("openssh-key-v1\0\0\0\0\x04none", 23);
        const QString pemUnenc = QStringLiteral("-----BEGIN OPENSSH PRIVATE KEY-----\n%1\n-----END OPENSSH PRIVATE KEY-----")
                                     .arg(QString::fromLatin1(rawUnenc.toBase64()));
        const auto infoUnenc = quesail::inspectSshPrivateKeyPem(pemUnenc);
        QVERIFY(infoUnenc.validPem);
        QVERIFY(!infoUnenc.encrypted);

        QVERIFY(!quesail::validateMysqlUnixSocketEndpoint(QStringLiteral("relative/mysql.sock")).valid);
        QVERIFY(!quesail::validateMysqlUnixSocketEndpoint(QStringLiteral("/tmp/../etc/mysql.sock")).valid);
        QCOMPARE(quesail::normalizeKeepAliveIntervalSeconds(1), 10);
        QCOMPARE(quesail::normalizeKeepAliveIntervalSeconds(0), 0);

        const QString escapedVal = quesail::formatEscapedCliConnectionParamValue(QStringLiteral("a|b=c\\d"));
        const auto parsedCli = quesail::parseEscapedCliConnectionParams(
            QStringLiteral("host=localhost|secret_hint=%1").arg(escapedVal));
        QCOMPARE(parsedCli.value(QStringLiteral("secret_hint")), QStringLiteral("a|b=c\\d"));

        const QString script = QStringLiteral("SELECT 'a;b' FROM t WHERE x = 1;  \n");
        const auto span = quesail::resolveCurrentStatementSpanWithTrailingSemicolon(script, script.size());
        QVERIFY(span.valid);
        QCOMPARE(script.mid(span.start, span.length), QStringLiteral("SELECT 'a;b' FROM t WHERE x = 1"));
    }

    // Regression BM14 & BM15: Volatile Cache dir rejected; original opened path preserved; fetchSize=0 round-trips without becoming 1
    {
        QCOMPARE(quesail::ui::resolveOpenedSqlFileSavePath(
                     QStringLiteral("/Users/dev/scripts/test.sql"),
                     QStringLiteral("/tmp/quesail_work_123.sql")),
                 QStringLiteral("/Users/dev/scripts/test.sql"));
        QVERIFY(quesail::ui::isVolatileCacheDirectoryPath(QStringLiteral("/Users/dev/Library/Caches/Quesail/queries")));
        QCOMPARE(quesail::ui::resolvePersistentQueryStorageDir(
                     QStringLiteral("/Users/dev/Library/Caches/Quesail/queries"),
                     QStringLiteral("/Users/dev/Library/Application Support/Quesail")),
                 QStringLiteral("/Users/dev/Library/Application Support/Quesail/saved_queries"));

        ApplicationSettings s;
        s.lastFileDialogDirectory = QStringLiteral("/Users/dev/exports");
        s.defaultResultFetchSize = 0;
        s.disableBackgroundMetadataQueries = true;
        s.autoCloseConnectionOnLastTabClose = true;
        s.displayBinaryAsHex = true;
        s.gridAlternatingRowGroupSize = 5;

        const QByteArray json = exportSanitizedSettingsBundle(s);
        ApplicationSettings restored;
        restored.defaultResultFetchSize = 1;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(json, restored, &err));
        QCOMPARE(restored.lastFileDialogDirectory, QStringLiteral("/Users/dev/exports"));
        QCOMPARE(restored.defaultResultFetchSize, 0);
        QVERIFY(restored.disableBackgroundMetadataQueries);
        QVERIFY(restored.autoCloseConnectionOnLastTabClose);
        QVERIFY(restored.displayBinaryAsHex);
        QCOMPARE(restored.gridAlternatingRowGroupSize, 5);
    }
}

void WorkbenchRegressionTest::testSprintBNFeatures() {
    // BN1 & BN2: Export row limits, JSONB SQL literal, CSV array style, staging commit, RFC-4180 CSV integrity audit
    {
        QCOMPARE(quesail::buildExportRowLimitClause(quesail::DatabaseKind::MySQL, 500),
                 QStringLiteral("LIMIT 500"));
        QCOMPARE(quesail::buildExportRowLimitClause(quesail::DatabaseKind::SQLServer, 250),
                 QStringLiteral("TOP 250"));
        QCOMPARE(quesail::buildExportRowLimitClause(quesail::DatabaseKind::Oracle, 100),
                 QStringLiteral("FETCH FIRST 100 ROWS ONLY"));

        QCOMPARE(quesail::formatPostgresJsonbSqlLiteral(QStringLiteral("{\"a\":\"it's ok\"}")),
                 QStringLiteral("'{\"a\":\"it''s ok\"}'::jsonb"));
        QCOMPARE(quesail::formatPostgresJsonbSqlLiteral(QVariant()),
                 QStringLiteral("NULL::jsonb"));

        QCOMPARE(quesail::formatArrayValueForCsvExport(QStringLiteral("{foo,bar}"), quesail::CsvArrayExportStyle::SquareBrackets),
                 QStringLiteral("[foo,bar]"));
        QCOMPARE(quesail::formatArrayValueForCsvExport(QStringLiteral("[foo,bar]"), quesail::CsvArrayExportStyle::BareCsv),
                 QStringLiteral("foo,bar"));
        QVERIFY(quesail::shouldCommitExportStagingFile(true, 1024, false));

        const QString csv = QStringLiteral("id,note\r\n1,\"hello\nworld\"\r\n\r\n2,\"quoted \"\"x\"\"\"\r\n");
        const auto audit = quesail::auditCsvRecordStreamIntegrity(csv);
        QVERIFY(audit.consistent);
        QCOMPARE(audit.parsedRows, qint64(3));
        QCOMPARE(audit.skippedBlankRows, qint64(1));
        QCOMPARE(audit.malformedQuoteRows, qint64(0));
    }

    // BN3 & BN4: Named query params ignoring PG ::casts; production manual commit; non-fatal server warnings
    {
        const QString pgSql = QStringLiteral(
            "SELECT id::bigint, payload::jsonb, :user_id AS uid "
            "FROM events WHERE org_id = :org_id AND note <> ':ignored' /* :in_comment */");
        QCOMPARE(quesail::extractNamedQueryParamsIgnoringPgCasts(pgSql),
                 QStringList({QStringLiteral("user_id"), QStringLiteral("org_id")}));

        QVERIFY(quesail::enforceProductionDefaultCommitMode(quesail::ConnectionEnvironment::Production) ==
                quesail::TransactionCommitMode::ManualCommit);
        QVERIFY(quesail::enforceProductionDefaultCommitMode(quesail::ConnectionEnvironment::Development) ==
                quesail::TransactionCommitMode::AutoCommit);

        const auto warnings = quesail::extractServerExecutionWarnings(
            quesail::DatabaseKind::Oracle,
            {QStringLiteral("ORA-24344: success with compilation error"), QStringLiteral("WARNING: partial result")});
        QCOMPARE(warnings.size(), 2);
        QCOMPARE(warnings.at(0).code, QStringLiteral("ORA-24344"));
        QVERIFY(warnings.at(0).nonFatal);
    }

    // BN5 & BN6: PG TOAST storage, SQLite composite FK & PK, MySQL 8 DESC index, MariaDB VECTOR, PG function drop/recreate & SchemaDiff CLI
    {
        QCOMPARE(quesail::buildPostgresAlterColumnStorageSql(
                     QStringLiteral("public"), QStringLiteral("docs"), QStringLiteral("body"), quesail::PostgresToastStorage::External),
                 QStringLiteral("ALTER TABLE \"public\".\"docs\" ALTER COLUMN \"body\" SET STORAGE EXTERNAL;"));

        const QVector<quesail::SqliteForeignKeyPragmaRow> fkRows{
            {0, 1, QStringLiteral("tenants"), QStringLiteral("org_id"), QStringLiteral("id"), QStringLiteral("CASCADE"), QStringLiteral("RESTRICT")},
            {0, 0, QStringLiteral("tenants"), QStringLiteral("region_id"), QStringLiteral("region_id"), QStringLiteral("CASCADE"), QStringLiteral("RESTRICT")},
        };
        const auto assembledFks = quesail::assembleSqliteCompositeForeignKeys(fkRows);
        QCOMPARE(assembledFks.size(), 1);
        QCOMPARE(assembledFks.at(0).columns, QStringList({QStringLiteral("region_id"), QStringLiteral("org_id")}));
        QCOMPARE(assembledFks.at(0).referenceColumns, QStringList({QStringLiteral("region_id"), QStringLiteral("id")}));

        quesail::TableColumn pk1; pk1.name = QStringLiteral("tenant_id"); pk1.primaryKey = 1;
        quesail::TableColumn pk2; pk2.name = QStringLiteral("item_id"); pk2.primaryKey = 2;
        bool emitInline = true;
        QCOMPARE(quesail::buildSqliteSafePrimaryKeyClause({pk1, pk2}, &emitInline),
                 QStringLiteral("PRIMARY KEY (\"tenant_id\", \"item_id\")"));
        QVERIFY(!emitInline);

        QCOMPARE(quesail::buildMysql8CreateIndexSql(
                     QStringLiteral("shop"), QStringLiteral("orders"), QStringLiteral("idx_created_desc"),
                     {{QStringLiteral("user_id"), false}, {QStringLiteral("created_at"), true}}, false),
                 QStringLiteral("CREATE INDEX `idx_created_desc` ON `shop`.`orders` (`user_id`, `created_at` DESC);"));

        int vecDim = 0;
        QVERIFY(quesail::isMariaDbVectorColumnType(QStringLiteral("VECTOR(1536)"), &vecDim));
        QCOMPARE(vecDim, 1536);
        QVERIFY(quesail::isTableOrViewLikeObjectKind(QStringLiteral("materialized view")));
        QVERIFY(quesail::isTableOrViewLikeObjectKind(QStringLiteral("m")));

        quesail::SchemaDiffCliSpec diffSpec;
        diffSpec.sourceProfile = QStringLiteral("staging_pg");
        diffSpec.targetProfile = QStringLiteral("prod_pg");
        diffSpec.sourceSchema = QStringLiteral("public");
        diffSpec.outputSqlPath = QStringLiteral("/tmp/diff.sql");
        const QStringList cliArgs = quesail::buildSchemaDiffCliArgs(diffSpec);
        QVERIFY(cliArgs.contains(QStringLiteral("--source")));
        QVERIFY(cliArgs.contains(QStringLiteral("--ignore-whitespace")));
    }

    // BN7 & BN8 & BN9 & BN10: Redis TimeSeries & Redisson {}, Mongo fast count & shell XJSON, Firebird & Dameng catalog
    {
        QVERIFY(quesail::isRedisTimeSeriesType(QStringLiteral("TSDB-TYPE")));
        QCOMPARE(quesail::buildRedisTimeSeriesRangeArgs(QStringLiteral("metrics:cpu"), QStringLiteral("-"), QStringLiteral("+"), 100),
                 QStringList({QStringLiteral("TS.RANGE"), QStringLiteral("metrics:cpu"), QStringLiteral("-"), QStringLiteral("+"), QStringLiteral("COUNT"), QStringLiteral("100")}));
        QCOMPARE(quesail::extractRedisClusterHashTag(QStringLiteral("redisson:{orders:v1}:queue")), QStringLiteral("orders:v1"));
        QCOMPARE(quesail::splitRedisKeyTreeSegmentsPreservingHashTags(QStringLiteral("redisson:{orders:v1}:queue")),
                 QStringList({QStringLiteral("redisson"), QStringLiteral("{orders:v1}"), QStringLiteral("queue")}));

        QCOMPARE(quesail::chooseMongoCollectionCountStrategy(QStringLiteral("{}"), 5000000, false),
                 QStringLiteral("estimatedDocumentCount"));
        const QString xjson = quesail::normalizeMongoShellQueryToExtendedJson(
            QStringLiteral("{ _id: ObjectId('507f1f77bcf86cd799439011'), ts: ISODate('2026-01-01T00:00:00Z') }"));
        QVERIFY(xjson.contains(QStringLiteral("{\"$oid\":\"507f1f77bcf86cd799439011\"}")));
        QVERIFY(xjson.contains(QStringLiteral("{\"$date\":\"2026-01-01T00:00:00Z\"}")));

        QVERIFY(quesail::buildFirebirdDomainsCatalogSql(false).contains(QStringLiteral("RDB$FIELDS")));
        QVERIFY(quesail::buildFirebirdViewsCatalogSql(false).contains(QStringLiteral("RDB$VIEW_BLR IS NOT NULL")));

        QVERIFY(quesail::isDamengSystemInternalIndex(QStringLiteral("INDEX33555512"), QString()));
        const QString dmIdxSql = quesail::buildDamengUserIndexesCatalogSql(QStringLiteral("SYSDBA"), QStringLiteral("USERS"));
        QVERIFY(dmIdxSql.contains(QStringLiteral("INDEX_NAME NOT LIKE 'INDEX3355%'")));
    }

    // BN11 & BN12 & BN13 & BN14: Oracle DBLink/objects, OceanBase port adapt, MSSQL states, MySQL 5 auth, SQLite multi-open, PKCS11
    {
        const auto ref = quesail::parseOracleDbLinkTableRef(QStringLiteral("FIN.LEDGER@ERP_PROD.WORLD"));
        QVERIFY(ref.valid);
        QVERIFY(ref.hasDbLink);
        QCOMPARE(ref.schema, QStringLiteral("FIN"));
        QCOMPARE(ref.table, QStringLiteral("LEDGER"));
        QCOMPARE(ref.dbLink, QStringLiteral("ERP_PROD.WORLD"));
        QVERIFY(quesail::buildOracleFastObjectsCatalogSql(QStringLiteral("APP"), QStringLiteral("VIEW")).contains(QStringLiteral("LAST_DDL_TIME")));

        QCOMPARE(quesail::adaptOceanBasePortOnModeSwitch(3306, quesail::DatabaseKind::MySQL, quesail::DatabaseKind::OceanBaseOracle, false), 2881);
        QCOMPARE(quesail::adaptOceanBasePortOnModeSwitch(2881, quesail::DatabaseKind::OceanBase, quesail::DatabaseKind::OceanBaseOracle, true), 2883);
        QCOMPARE(quesail::postgresFallbackMaintenanceDatabases(QString(), QStringLiteral("alice")),
                 QStringList({QStringLiteral("postgres"), QStringLiteral("template1"), QStringLiteral("alice")}));
        QCOMPARE(quesail::classifySqlServerDatabaseState(QStringLiteral("OFFLINE")), quesail::SqlServerDatabaseState::Offline);
        QVERIFY(quesail::isSqlServerDatabaseBrowsable(quesail::SqlServerDatabaseState::Online));

        QVERIFY(quesail::needsLegacyMysqlNativeAuthFallback(QStringLiteral("CLIENT_PLUGIN_AUTH is required")));
        const auto cliPlan = quesail::planCliDatabaseFileOpen(QStringLiteral("/tmp/sample.sqlite"), true);
        QVERIFY(cliPlan.delegateToExistingInstance);
        QCOMPARE(cliPlan.inferredKind, quesail::DatabaseKind::SQLite);

        const QStringList pkcsArgs = quesail::appendSshPkcs11ProviderArgs(
            {QStringLiteral("-N")}, QStringLiteral("/usr/local/lib/opensc-pkcs11.dylib"));
        QCOMPARE(pkcsArgs, QStringList({QStringLiteral("-N"), QStringLiteral("-o"), QStringLiteral("PKCS11Provider=/usr/local/lib/opensc-pkcs11.dylib")}));
    }

    // BN15 & BN16 & BN17 & BN18: Color priority, distinct filter, grouping sep, fit viewport, copy shortcut, bookmarks, dialog clamp
    {
        const QString sanitizedNum = quesail::sanitizeNumericGroupingSeparators(
            QStringLiteral("1") + QChar(0x00A0) + QStringLiteral("234") + QChar(0x202F) + QStringLiteral("567,89"));
        QCOMPARE(sanitizedNum, QStringLiteral("1 234 567,89"));

        const QVector<int> fitted = quesail::ui::computeFitToViewportColumnWidths({400, 400}, 500, 64);
        QCOMPARE(fitted.at(0) + fitted.at(1), 500);
        QCOMPARE(quesail::ui::buildVisibleColumnsProjection(
                     {QStringLiteral("a"), QStringLiteral("b"), QStringLiteral("c")},
                     {QStringLiteral("c"), QStringLiteral("a")}),
                 QStringList({QStringLiteral("a"), QStringLiteral("c")}));

        QCOMPARE(quesail::defaultCopyCellValueShortcut(true), QStringLiteral("Meta+Shift+C"));
        QCOMPARE(quesail::defaultCopyCellValueShortcut(false), QStringLiteral("Ctrl+Shift+C"));

        quesail::ui::TableFilterBookmark b1{QStringLiteral("1"), QStringLiteral("orders"), QStringLiteral("Failed"), QStringLiteral("status='ERR'"), QStringLiteral("id DESC")};
        quesail::ui::TableFilterBookmark b2{QStringLiteral("2"), QStringLiteral("orders"), QStringLiteral("Paid"), QStringLiteral("status='PAID'"), QStringLiteral("id DESC")};
        QVERIFY(quesail::ui::computeTableFilterBookmarkKey(b1) != quesail::ui::computeTableFilterBookmarkKey(b2));
    }
}

void WorkbenchRegressionTest::testSprintBNBugFixesAndRegressions() {
    // Regression BN1 & BN2: JSONB non-null string != NULL::jsonb; failed export blocks commit; unclosed CSV quote detected
    {
        QVERIFY(quesail::formatPostgresJsonbSqlLiteral(QStringLiteral("{}")) != QStringLiteral("NULL::jsonb"));
        QVERIFY(!quesail::shouldCommitExportStagingFile(false, 1024, true));
        QVERIFY(!quesail::shouldCommitExportStagingFile(true, 0, false));

        const auto badCsv = quesail::auditCsvRecordStreamIntegrity(QStringLiteral("id,name\n1,\"unclosed"));
        QVERIFY(!badCsv.consistent);
        QCOMPARE(badCsv.malformedQuoteRows, qint64(1));
    }

    // Regression BN3 & BN4 & BN5: PG ::cast never parsed as :param; prod explicit override honored; SQLite single AI PK avoids duplicate PK
    {
        QVERIFY(quesail::extractNamedQueryParamsIgnoringPgCasts(
                    QStringLiteral("SELECT '2026-01-01'::date, data::jsonb->'x' FROM logs")).isEmpty());

        QVERIFY(quesail::enforceProductionDefaultCommitMode(
                    quesail::ConnectionEnvironment::Production,
                    quesail::TransactionCommitMode::AutoCommit) == quesail::TransactionCommitMode::AutoCommit);

        quesail::TableColumn aiPk; aiPk.name = QStringLiteral("id"); aiPk.primaryKey = 1; aiPk.autoIncrement = true;
        bool emitInline = false;
        QCOMPARE(quesail::buildSqliteSafePrimaryKeyClause({aiPk}, &emitInline), QString());
        QVERIFY(emitInline);
    }

    // Regression BN6 & BN7 & BN8: PG function OUT param change requires DROP+CREATE; Redisson {} preserved; Redis COMMAND fallback; Mongo 3.x large count
    {
        QVERIFY(quesail::postgresRoutineChangeRequiresDropAndRecreate(
            QStringLiteral("integer"), QStringLiteral("integer"),
            {QStringLiteral("OUT total int")}, {QStringLiteral("OUT total bigint")}));
        QVERIFY(!quesail::postgresRoutineChangeRequiresDropAndRecreate(
            QStringLiteral("INT"), QStringLiteral(" int "),
            {QStringLiteral("OUT x text")}, {QStringLiteral("out x TEXT")}));

        QCOMPARE(quesail::splitRedisKeyTreeSegmentsPreservingHashTags(QStringLiteral("a:{b:c}:d")),
                 QStringList({QStringLiteral("a"), QStringLiteral("{b:c}"), QStringLiteral("d")}));
        QVERIFY(quesail::shouldFallbackFromRedisCommandIntrospection(
            QStringLiteral("ERR wrong number of arguments for 'command' command")));
        QCOMPARE(quesail::chooseMongoCollectionCountStrategy(QString(), 20000000, true),
                 QStringLiteral("fastMetadataCount"));
    }

    // Regression BN12 & BN13 & BN14: '0000-00-00' detected; TDS 8 strict forces trustServerCert=false; PKCS11 rejects traversal
    {
        QVERIFY(quesail::isZeroDatePlaceholder(QStringLiteral("0000-00-00 00:00:00")));
        QVERIFY(!quesail::isZeroDatePlaceholder(QStringLiteral("2026-12-14")));
        QVERIFY(quesail::wrapSqlServerExecProcWithNocount(QStringLiteral("SET NOCOUNT ON;\nEXEC p;"))
                    .count(QStringLiteral("NOCOUNT"), Qt::CaseInsensitive) == 1);
        QVERIFY(!quesail::isSqlServerDatabaseBrowsable(quesail::classifySqlServerDatabaseState(QStringLiteral("OFFLINE"))));

        const auto strictCfg = quesail::normalizeSqlServerEncryptionConfig(QStringLiteral("strict"), true, QStringLiteral("sql.internal"));
        QCOMPARE(strictCfg.encryptMode, QStringLiteral("strict"));
        QVERIFY(!strictCfg.trustServerCertificate);

        QString pkcsErr;
        const QStringList unchanged = quesail::appendSshPkcs11ProviderArgs({}, QStringLiteral("../bad/lib.dylib"), &pkcsErr);
        QVERIFY(unchanged.isEmpty());
        QVERIFY(!pkcsErr.isEmpty());
    }

    // Regression BN15 & BN16 & BN18: Row color priority deterministic; distinct filter search past cap; big JSON truncated; ER focus waits; settings round-trip
    {
        const QVector<quesail::RowColorizationRule> rules{
            {QStringLiteral("r_low"), 20, QStringLiteral("env"), QStringLiteral("prod"), QStringLiteral("infoTint")},
            {QStringLiteral("r_high"), 5, QStringLiteral("env"), QStringLiteral("prod"), QStringLiteral("dangerTint")},
        };
        QCOMPARE(quesail::resolveWinningRowColorToken(rules, {{QStringLiteral("env"), QStringLiteral("prod")}}),
                 QStringLiteral("dangerTint"));

        const auto page = quesail::collectBoundedDistinctColumnValues(
            {QStringLiteral("a1"), QStringLiteral("a2"), QStringLiteral("needle_999")},
            QStringLiteral("needle"), 2);
        QCOMPARE(page.values, QStringList({QStringLiteral("needle_999")}));
        QVERIFY(!page.truncated);

        const auto bigJson = quesail::formatBoundedJsonCellPreview(QString(5000, QLatin1Char('a')), 128);
        QVERIFY(bigJson.truncated);
        QCOMPARE(bigJson.fullByteLength, 5000);
        QCOMPARE(bigJson.previewText.size(), 131);

        quesail::er::Project proj;
        quesail::TableDefinition td; td.node.object = QStringLiteral("invoices");
        proj.add(td, true);
        const auto typingState = quesail::er::updateErDiagramSearchState(proj, QStringLiteral("inv"), false);
        QCOMPARE(typingState.matchedEntityIds.size(), 1);
        QVERIFY(!typingState.shouldFocusViewport);
        const auto confirmState = quesail::er::updateErDiagramSearchState(proj, QStringLiteral("inv"), true);
        QVERIFY(confirmState.shouldFocusViewport);

        const QSize clamped = clampDialogSizeToMonitor(QSize(1920, 1400), QRect(0, 0, 1280, 720));
        QCOMPARE(clamped, QSize(1280, 720));

        ApplicationSettings s;
        s.disableResultDataExport = true;
        s.keepOutputTabsOpenAfterExport = false;
        s.skipInitialDataTypeCatalogRead = true;
        s.showMultiQueryStatisticsPane = false;
        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings restored;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, restored, &err));
        QVERIFY(restored.disableResultDataExport);
        QVERIFY(!restored.keepOutputTabsOpenAfterExport);
        QVERIFY(restored.skipInitialDataTypeCatalogRead);
        QVERIFY(!restored.showMultiQueryStatisticsPane);
    }
}

void WorkbenchRegressionTest::testSprintBOFeatures() {
    // BO1: mariadb-dump order, binary JSON cell encoding, fractional timestamp preservation, filename templates, batch size
    {
        QCOMPARE(quesail::preferredMysqlFamilyDumpBinaries(quesail::DatabaseKind::MariaDB).first(),
                 QStringLiteral("mariadb-dump"));
        QCOMPARE(quesail::preferredMysqlFamilyDumpBinaries(quesail::DatabaseKind::MySQL).first(),
                 QStringLiteral("mysqldump"));

        const QByteArray rawBytes("AB", 2);
        QCOMPARE(quesail::formatBinaryCellForJsonExport(rawBytes, true),
                 QString::fromLatin1(rawBytes.toBase64()));
        QCOMPARE(quesail::formatTimestampPreservingFractionalSeconds(QStringLiteral("2026-12-14T15:30:01.123456Z"), 3),
                 QStringLiteral("2026-12-14 15:30:01.123"));
        QCOMPARE(quesail::expandExportFilenameTemplate(
                     QStringLiteral("${schema}_${table}_${date}.csv"), QStringLiteral("orders"), QStringLiteral("sales"),
                     QStringLiteral("erp"), QStringLiteral("2026-12-14")),
                 QStringLiteral("sales_orders_2026-12-14.csv"));
        QVERIFY(quesail::recommendedMultiRowInsertBatchSize(quesail::DatabaseKind::Redshift, 10) >= 200);
        QVERIFY(quesail::recommendedMultiRowInsertBatchSize(quesail::DatabaseKind::SQLite, 50) <= 20);
    }

    // BO2 & BO3 & BO4: ClickHouse CSV mapping/unwrapping/USE/mTLS, TDengine supertable SQL, MariaDB DELIMITER trigger
    {
        QCOMPARE(quesail::mapCsvInferredTypeToClickHouse(QStringLiteral("string"), true),
                 QStringLiteral("Nullable(String)"));
        QCOMPARE(quesail::unwrapClickHouseWrapperType(QStringLiteral("LowCardinality(Nullable(Int32))")),
                 QStringLiteral("Int32"));
        QCOMPARE(quesail::buildClickHouseUseDatabaseSql(QStringLiteral("metrics")),
                 QStringLiteral("USE `metrics`;"));
        const auto mtlsOk = quesail::validateClickHouseClientCertAuth(
            QStringLiteral("/certs/client.crt"), QStringLiteral("/certs/client.key"), QStringLiteral("/certs/ca.crt"));
        QVERIFY(mtlsOk.valid);
        QVERIFY(mtlsOk.mutualTlsEnabled);

        QVERIFY(quesail::isTdengineSupertableType(QStringLiteral("SUPER_TABLE")));
        QVERIFY(quesail::shouldSkipTdengineSupertableDirectDataExport(true));
        const QString tdInsert = quesail::buildTdengineSubtableInsertSql(
            QStringLiteral("iot"), QStringLiteral("meter_01"), QStringLiteral("meters"),
            {QStringLiteral("'shanghai'")}, {QStringLiteral("ts"), QStringLiteral("v")},
            {QStringLiteral("'2026-12-14 00:00:00'"), QStringLiteral("42.5")});
        QCOMPARE(tdInsert, QStringLiteral("INSERT INTO `iot`.`meter_01` USING `iot`.`meters` TAGS ('shanghai') (`ts`, `v`) VALUES ('2026-12-14 00:00:00', 42.5);"));

        const QString trig = quesail::wrapMysqlTriggerExportWithDelimiter(
            QStringLiteral("CREATE TRIGGER tr_audit AFTER INSERT ON t FOR EACH ROW BEGIN SET @x = 1; END;"),
            QStringLiteral("$$"));
        QVERIFY(trig.startsWith(QStringLiteral("DELIMITER $$\n")));
        QVERIFY(trig.endsWith(QStringLiteral("END$$\nDELIMITER ;")));
    }

    // BO5 & BO6 & BO7 & BO8: Grid JSON display, SQLite jsonb, comments strip, server filter, paste sanitize, numeric separators, process TSV
    {
        QCOMPARE(quesail::formatJsonCellForGridDisplay(QStringLiteral("[]"), false), QStringLiteral("[]"));
        QCOMPARE(quesail::formatJsonCellForGridDisplay(QVariantList{}, false), QStringLiteral("[]"));
        QCOMPARE(quesail::formatSqliteJsonbSqlLiteral(QStringLiteral("{\"msg\":\"it's \\\"ok\\\"\"}")),
                 QStringLiteral("jsonb('{\"msg\":\"it''s \\\"ok\\\"\"}')"));
        QCOMPARE(quesail::stripLeadingSqlCommentsForEditCheck(QStringLiteral("/* lead */\n-- c\nSELECT * FROM users")),
                 QStringLiteral("SELECT * FROM users"));
        QCOMPARE(quesail::buildSanitizedServerSideTableFilterWhere(QStringLiteral("status = 'ok'\n-- disabled = 1;")),
                 QStringLiteral("status = 'ok'"));

        const QString pasted = quesail::sanitizeClipboardTextForSqlEditorPaste(
            QStringLiteral("SELECT") + QChar(0x00A0) + QStringLiteral("1") + QChar(0x200B) + QStringLiteral(";\r\n"));
        QCOMPARE(pasted, QStringLiteral("SELECT 1;\n"));

        QCOMPARE(quesail::formatNumericCellWithSeparators(QStringLiteral("-1234567.89"), QLatin1Char('.'), QLatin1Char(',')),
                 QStringLiteral("-1,234,567.89"));

        const quesail::DbSessionInfo sess{QStringLiteral("101"), QStringLiteral("app"), QStringLiteral("10.0.0.5"),
                                          QStringLiteral("prod"), QStringLiteral("Query"), QStringLiteral("active"), 250,
                                          QString(), QString(), QStringLiteral("SELECT\n1")};
        const QString tsv = quesail::formatSessionsAsTsvForClipboard({sess}, true);
        QVERIFY(tsv.contains(QStringLiteral("101\tapp\t10.0.0.5\tprod\tactive\t250\tSELECT 1")));
    }

    // BO9 & BO10 & BO11: Redshift external cols, libSQL tables, SQLite ciphers, PG force drop, reconnect DB, PK+FK badge
    {
        QVERIFY(quesail::buildRedshiftExternalColumnsSql(QStringLiteral("spectrum"), QStringLiteral("events"))
                    .contains(QStringLiteral("svv_external_columns")));
        QVERIFY(quesail::buildLibSqlUserTablesCatalogSql().contains(QStringLiteral("NOT LIKE 'libsql_%'")));
        QCOMPARE(quesail::classifySqliteEncryptionCipherFamily(QStringLiteral("sqlcipher4")),
                 quesail::SqliteEncryptionCipherFamily::SqlCipherV4);

        QCOMPARE(quesail::buildPostgresForceDropDatabaseSql(QStringLiteral("staging"), 16),
                 QStringList({QStringLiteral("DROP DATABASE \"staging\" WITH (FORCE);")}));
        QCOMPARE(quesail::resolveDatabaseNameOnReconnect(QStringLiteral("MyMixedDb"), QStringLiteral("defaultdb")),
                 QStringLiteral("MyMixedDb"));
        QVERIFY(quesail::buildPostgresDatabasesCatalogSql(false, false).contains(QStringLiteral("datistemplate = false")));
        QCOMPARE(quesail::resolveColumnKeyBadgeRole(true, true, true), QStringLiteral("PK+FK"));
        QCOMPARE(quesail::resolveColumnKeyBadgeRole(true, false, false), QStringLiteral("PK"));
    }

    // BO12 & BO13 & BO14 & BO15: PEM bundle, dual-stack, Azure MySQL, SSH config/agent/backoff, Databricks/Cloud, LLM URL
    {
        QCOMPARE(quesail::recommendedAzureMysqlSslMode(QStringLiteral("db1.mysql.database.azure.com")),
                 QStringLiteral("verify-ca"));
        QVERIFY(quesail::formatConnectionTimeoutDiagnostic(QStringLiteral("db.internal"), 5432, 30)
                    .contains(QStringLiteral("db.internal:5432")));

        QVERIFY(quesail::shouldParsePrivateKeyForSshAuth(quesail::SshAuthentication::PublicKey));
        const QString sshCfg = QStringLiteral(
            "Host prod-*\n  HostName 10.20.0.10\n  User bastion\n  Port 2222\n  ProxyJump jump.corp\n");
        const auto m = quesail::resolveSshConfigForHostAlias(sshCfg, QStringLiteral("prod-pg"));
        QVERIFY(m.matched);
        QCOMPARE(m.hostName, QStringLiteral("10.20.0.10"));
        QCOMPARE(m.user, QStringLiteral("bastion"));
        QCOMPARE(m.port, 2222);
        QCOMPARE(m.proxyJump, QStringLiteral("jump.corp"));

        QCOMPARE(quesail::resolveEffectiveSshUsername(QString(), QStringLiteral("cfg_user"), QStringLiteral("os_user")),
                 QStringLiteral("cfg_user"));
        const auto b0 = quesail::computeSshTunnelReconnectPlan(0, 5, 1000);
        QVERIFY(b0.shouldRetry);
        QCOMPARE(b0.delayMs, 1000);

        const auto dbrOauth = quesail::validateDatabricksOAuthU2mConfig(
            QStringLiteral("adb-123.azuredatabricks.net"), QStringLiteral("/sql/1.0/warehouses/abc"));
        QVERIFY(dbrOauth.valid);
        QCOMPARE(dbrOauth.authorizationEndpoint, QStringLiteral("https://adb-123.azuredatabricks.net/oidc/v1/authorize"));
        QVERIFY(quesail::resolveCloudAuthPromptKind(true, false, false) == quesail::CloudAuthPromptKind::AwsProfileOrIam);

        const auto llm = quesail::parseFlexibleLlmHostUrl(QStringLiteral("localhost:11434"));
        QVERIFY(llm.valid);
        QVERIFY(llm.bypassSystemProxy);
        QCOMPARE(llm.resolvedUrl, QStringLiteral("http://localhost:11434/v1/models"));
    }

    // BO16 & BO17 & BO18: Filter+sort tables, fallback filter cols, pinned tab guard, copy with header / IN list
    {
        QCOMPARE(quesail::filterAndSortTableNames({QStringLiteral("user_roles"), QStringLiteral("audit_users"), QStringLiteral("orders")},
                                                  QStringLiteral("user"), true),
                 QStringList({QStringLiteral("audit_users"), QStringLiteral("user_roles")}));
        QCOMPARE(quesail::populateFilterColumnCandidates({}, {QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("id")}),
                 QStringList({QStringLiteral("id"), QStringLiteral("name")}));

        QCOMPARE(quesail::ui::selectTargetResultTabIndexForNewQuery(1, {false, false, false}), 1);
        QCOMPARE(quesail::ui::formatGridCopyWithOptionalHeader({QStringLiteral("id"), QStringLiteral("name")},
                                                               {{QStringLiteral("1"), QStringLiteral("Alice")}}, true),
                 QStringLiteral("id\tname\n1\tAlice"));
        QCOMPARE(quesail::ui::formatColumnValuesForClipboard({QStringLiteral("a"), QStringLiteral("O'Reilly")}, true),
                 QStringLiteral("'a', 'O''Reilly'"));
    }
}

void WorkbenchRegressionTest::testSprintBOBugFixesAndRegressions() {
    // Regression BO1 & BO2 & BO3: No bare 0x JSON token; no Enum(50) ClickHouse CSV inference; half mTLS rejected; supertable skipped
    {
        const QString jsonBin = quesail::formatBinaryCellForJsonExport(QByteArray::fromHex("1234"), false);
        QCOMPARE(jsonBin, QStringLiteral("0x1234"));
        QCOMPARE(quesail::expandExportFilenameTemplate(QStringLiteral("${table}.sql"), QStringLiteral("../../etc/passwd")),
                 QStringLiteral("______etc_passwd.sql"));

        QVERIFY(!quesail::mapCsvInferredTypeToClickHouse(QStringLiteral("enum"), false).contains(QLatin1String("Enum"), Qt::CaseInsensitive));
        QVERIFY(!quesail::validateClickHouseClientCertAuth(QStringLiteral("/only/cert.pem"), QString()).valid);
        QVERIFY(quesail::shouldSkipTdengineSupertableDirectDataExport(true));
    }

    // Regression BO5 & BO11 & BO12: NULL vs []; MSSQL active tx DB switch blocked; PG <13 force drop terminates; multi-cert PEM & IPv4 order
    {
        QCOMPARE(quesail::formatJsonCellForGridDisplay(QVariant(), true), QStringLiteral("(NULL)"));
        QVERIFY(quesail::formatJsonCellForGridDisplay(QStringLiteral("[]"), false) != QStringLiteral("(NULL)"));
        QCOMPARE(quesail::buildSanitizedServerSideTableFilterWhere(QStringLiteral("-- only a comment\n# second comment")),
                 QString());

        QString txReason;
        QVERIFY(!quesail::canSwitchDatabaseInCurrentSession(quesail::DatabaseKind::SQLServer, true, &txReason));
        QVERIFY(!txReason.isEmpty());
        QCOMPARE(quesail::buildPostgresForceDropDatabaseSql(QStringLiteral("legacy_db"), 12).size(), 2);

        const QString bundlePem = QStringLiteral(
            "-----BEGIN CERTIFICATE-----\nAQID\n-----END CERTIFICATE-----\n"
            "-----BEGIN CERTIFICATE-----\nBAUG\n-----END CERTIFICATE-----\n");
        QCOMPARE(quesail::extractAllPemCertificatesDer(bundlePem).size(), 2);

        QCOMPARE(quesail::orderDualStackConnectAddresses({QStringLiteral("::1"), QStringLiteral("127.0.0.1"), QStringLiteral("::1")}, true),
                 QStringList({QStringLiteral("127.0.0.1"), QStringLiteral("::1")}));
    }

    // Regression BO13 & BO14 & BO15 & BO17 & BO18: SSH Agent skips key parse; backoff stops; HTTP Databricks rejected; RDS SSL hint; pinned tab safe; settings round-trip
    {
        QVERIFY(!quesail::shouldParsePrivateKeyForSshAuth(quesail::SshAuthentication::Agent));
        QVERIFY(!quesail::shouldParsePrivateKeyForSshAuth(quesail::SshAuthentication::Password));
        QVERIFY(!quesail::computeSshTunnelReconnectPlan(5, 5, 1000).shouldRetry);

        QVERIFY(!quesail::validateDatabricksOAuthU2mConfig(QStringLiteral("http://insecure.example.com"), QStringLiteral("/sql/1.0/a")).valid);
        const QString rdsHint = quesail::diagnoseAwsRdsPgHbaNoEncryptionError(
            QStringLiteral("FATAL: no pg_hba.conf entry for host \"1.2.3.4\", user \"u\", no encryption"),
            QStringLiteral("mydb.xyz.us-east-1.rds.amazonaws.com"));
        QVERIFY(rdsHint.contains(QStringLiteral("AWS RDS")));

        const auto ipv6Llm = quesail::parseFlexibleLlmHostUrl(QStringLiteral("[::1]:11434"));
        QVERIFY(ipv6Llm.valid);
        QVERIFY(ipv6Llm.bypassSystemProxy);

        QCOMPARE(quesail::ui::selectTargetResultTabIndexForNewQuery(0, {true, false}), -1);

        ApplicationSettings s;
        s.alwaysShowTabBar = false;
        s.quoteSnowflakeIdentifiers = true;
        s.tableDescriptionFontSize = 15;
        s.gridHeaderSortIconStyle = QStringLiteral("minimal");
        s.connectionListSortMode = QStringLiteral("name_asc");

        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings restored;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, restored, &err));
        QVERIFY(!restored.alwaysShowTabBar);
        QVERIFY(restored.quoteSnowflakeIdentifiers);
        QCOMPARE(restored.tableDescriptionFontSize, 15);
        QCOMPARE(restored.gridHeaderSortIconStyle, QStringLiteral("minimal"));
        QCOMPARE(restored.connectionListSortMode, QStringLiteral("name_asc"));
    }
}

void WorkbenchRegressionTest::testSprintBPFeatures() {
    // BP1 & BP2: Dialect SQL string escaping, mysqldump flags, pattern ext, XML/comma CSV, XLSX precision, PG unique/dump/order
    {
        QCOMPARE(quesail::escapeSqlStringLiteralForDialect(quesail::DatabaseKind::MySQL, QStringLiteral("a\\b'c")),
                 QStringLiteral("'a\\\\b''c'"));
        QCOMPARE(quesail::escapeSqlStringLiteralForDialect(quesail::DatabaseKind::PostgreSQL, QStringLiteral("a\\b'c")),
                 QStringLiteral("'a\\b''c'"));

        const QStringList mFlags = quesail::buildMysqlDumpOptionalFlags(false, true, false, true);
        QVERIFY(!mFlags.contains(QStringLiteral("--routines")));
        QVERIFY(mFlags.contains(QStringLiteral("--skip-comments")));
        QCOMPARE(quesail::preserveExportPatternExtension(QStringLiteral("prod_${date}.backup"), QStringLiteral("orders_${date}")),
                 QStringLiteral("orders_${date}.backup"));
        QCOMPARE(quesail::formatCsvCellPreservingXmlAndCommas(QStringLiteral("<tag k=\"1\">a,b</tag>")),
                 QStringLiteral("\"<tag k=\"\"1\"\">a,b</tag>\""));
        QVERIFY(quesail::formatExactDecimalCellForXlsx(QStringLiteral("123456789012345678.90")).storeAsTextToPreservePrecision);
        QVERIFY(!quesail::formatExactDecimalCellForXlsx(QStringLiteral("0.00123")).storeAsTextToPreservePrecision);

        QCOMPARE(quesail::buildPostgresUniqueConstraintDdl(QStringLiteral("public"), QStringLiteral("users"), QStringLiteral("uq_email"), {QStringLiteral("email")}),
                 QStringLiteral("ALTER TABLE ONLY \"public\".\"users\" ADD CONSTRAINT \"uq_email\" UNIQUE (\"email\");"));
        QVERIFY(quesail::buildPgDumpWholeDatabaseArgs(QStringLiteral("app"), QStringLiteral("c"), true).contains(QStringLiteral("-d")));
        QCOMPARE(quesail::buildDeterministicPagedExportOrderBy({QStringLiteral("tenant_id"), QStringLiteral("id")}),
                 QStringLiteral("ORDER BY \"tenant_id\", \"id\""));
    }

    // BP3 & BP4 & BP5: Savepoint rollback, transaction classification, read browse, safe mode, DML EXPLAIN & EXPLAIN WITH CTEs, PG serial & schema
    {
        QCOMPARE(quesail::buildRollbackToSavepointSql(quesail::DatabaseKind::PostgreSQL, QStringLiteral("sp1")),
                 QStringLiteral("ROLLBACK TO SAVEPOINT \"sp1\";"));
        QVERIFY(quesail::classifyTransactionControlStatement(QStringLiteral("/* c */ COMMIT;")) ==
                quesail::TransactionBoundaryAction::Commit);
        QVERIFY(quesail::classifyTransactionControlStatement(QStringLiteral("ROLLBACK TO SAVEPOINT sp1;")) ==
                quesail::TransactionBoundaryAction::RollbackToSavepoint);
        QVERIFY(quesail::shouldUseAutoCommitForReadOnlyTableBrowse(true, true));
        QVERIFY(!quesail::requiresSafeModeUnlockForStatement(QStringLiteral("-- read\nSELECT 1")));

        QVERIFY(quesail::statementSupportsExecutionPlan(quesail::DatabaseKind::MySQL, QStringLiteral("UPDATE t SET x=1")));
        QCOMPARE(quesail::extractTopLevelCteNamesFromExplainOrQuery(
                     QStringLiteral("EXPLAIN ANALYZE WITH a AS (SELECT 1), b(col) AS MATERIALIZED (SELECT 2) SELECT * FROM a JOIN b")),
                 QStringList({QStringLiteral("a"), QStringLiteral("b")}));

        QCOMPARE(quesail::normalizePostgresSerialEquivalentType(QStringLiteral("bigint"), QStringLiteral("nextval('seq'::regclass)")),
                 QStringLiteral("serial8"));
        QCOMPARE(quesail::buildPostgresSchemaEnsureAndOwnerDdl(QStringLiteral("reporting"), QStringLiteral("bi_owner")).size(), 2);
    }

    // BP6 & BP7 & BP8: Oracle trigger qual, cross-DB FK, MSSQL trigger drop, Oracle partition, Doris/GBase, FK WHERE, enum[], precision, UUID, insertable cols, 1:1 & SVG XML
    {
        QCOMPARE(quesail::normalizeOracleTriggerQualifiedName(QStringLiteral("HR"), QStringLiteral("\"HR\".\"TR_EMP\"")),
                 QStringLiteral("\"HR\".\"TR_EMP\""));
        QCOMPARE(quesail::formatCrossDatabaseForeignKeyTarget(quesail::DatabaseKind::MySQL, QStringLiteral("auth"), QString(), QStringLiteral("users")),
                 QStringLiteral("`auth`.`users`"));
        QCOMPARE(quesail::buildSqlServerDropTriggerSql(QStringLiteral("dbo"), QStringLiteral("tr_u"), false),
                 QStringLiteral("DROP TRIGGER IF EXISTS [dbo].[tr_u];"));
        QVERIFY(quesail::buildOracleRangePartitionClause(QStringLiteral("created_at"), {{QStringLiteral("p2026"), QStringLiteral("DATE '2027-01-01'")}})
                    .contains(QStringLiteral("PARTITION BY RANGE")));
        QVERIFY(quesail::buildDorisCreateIndexSql(QStringLiteral("analytics"), QStringLiteral("logs"), QStringLiteral("idx_msg"), {QStringLiteral("msg")}, QStringLiteral("INVERTED"))
                    .contains(QStringLiteral("USING INVERTED")));
        QCOMPARE(quesail::buildInformixOrGbaseCommentSql(QStringLiteral("orders"), QStringLiteral("amount"), QStringLiteral("total")),
                 QStringLiteral("COMMENT ON COLUMN \"orders\".\"amount\" IS 'total';"));

        QCOMPARE(quesail::buildCompositeFkLookupWhereSql(quesail::DatabaseKind::MySQL, {QStringLiteral("org_id"), QStringLiteral("user_id")}, {QStringLiteral("10"), QStringLiteral("'u1'")}),
                 QStringLiteral("`org_id` = 10 AND `user_id` = 'u1'"));
        QCOMPARE(quesail::formatPostgresEnumArrayLiteral({QStringLiteral("open"), QStringLiteral("closed")}, QStringLiteral("public.ticket_state")),
                 QStringLiteral("ARRAY['open', 'closed']::\"public\".\"ticket_state\"[]"));
        QCOMPARE(quesail::preserveSmallDecimalPrecisionText(QStringLiteral("0.00000012")), QStringLiteral("0.00000012"));
        QCOMPARE(quesail::formatUuidFilterLiteralForDialect(quesail::DatabaseKind::PostgreSQL, QStringLiteral("550E8400-E29B-41D4-A716-446655440000")),
                 QStringLiteral("'550e8400-e29b-41d4-a716-446655440000'::uuid"));

        quesail::TableColumn cId; cId.name = QStringLiteral("id"); cId.primaryKey = 1; cId.autoIncrement = true;
        quesail::TableColumn cName; cName.name = QStringLiteral("name");
        QCOMPARE(quesail::filterInsertableNonGeneratedColumns({cId, cName}), QStringList({QStringLiteral("name")}));

        quesail::TableDefinition td;
        td.columns = {cId, cName};
        quesail::TableObject fk; fk.kind = quesail::TableObjectKind::ForeignKey; fk.columns = {QStringLiteral("id")};
        QVERIFY(quesail::er::isOneToOneForeignKeyRelationship(td, fk));
        QCOMPARE(quesail::er::sanitizeErSvgExportXmlText(QStringLiteral("A & B <C>") + QChar(0x0007)),
                 QStringLiteral("A &amp; B &lt;C&gt;"));
    }

    // BP9 & BP10 & BP11: Oracle '/' blocks + seq, Timescale size/timestamp, DuckDB nested/hex/copy/tz/disconnect
    {
        const QString oraScript = QStringLiteral("BEGIN\n  NULL;\nEND;\n/\nSELECT 1 FROM DUAL;\n");
        const QStringList stmts = quesail::splitOracleScriptPreservingSlashBlocks(oraScript);
        QCOMPARE(stmts.size(), 2);
        QCOMPARE(stmts.at(1), QStringLiteral("SELECT 1 FROM DUAL"));
        QVERIFY(quesail::buildOracleCreateSequenceDdl(QStringLiteral("APP"), QStringLiteral("SEQ_ID"), 1, 1, 100, 0, false)
                    .contains(QStringLiteral("NOCACHE NOCYCLE;")));

        QVERIFY(quesail::buildTimescaleHypertableSizeSql(QStringLiteral("telemetry"), QStringLiteral("cpu"))
                    .contains(QStringLiteral("hypertable_detailed_size")));
        QCOMPARE(quesail::normalizeTimescaleTimestampValue(qint64(1700000000)), QStringLiteral("2023-11-14T22:13:20.000Z"));

        QVERIFY(quesail::isDuckDbNestedDisplayType(QStringLiteral("STRUCT(a INT, b VARCHAR)")));
        QCOMPARE(quesail::buildDuckDbBlobHexProjectionExpr(QStringLiteral("payload"), QStringLiteral("BLOB")),
                 QStringLiteral("hex(\"payload\")"));
        QCOMPARE(quesail::buildDuckDbBulkCopyFromSql(QStringLiteral("events"), QStringLiteral("/data/events.parquet")),
                 QStringLiteral("COPY \"events\" FROM '/data/events.parquet' (FORMAT PARQUET);"));
        QCOMPARE(quesail::formatDuckDbTimestamptzWithUtcOffset(QStringLiteral("2026-12-14 10:00:00")),
                 QStringLiteral("2026-12-14 10:00:00+00:00"));
        QVERIFY(quesail::shouldCloseDuckDbHandleOnDisconnect(QStringLiteral("/tmp/analytics.duckdb")));
    }

    // BP12 & BP13 & BP14: Engine helpers, Redis/Mongo limits & CLI URI, OceanBase tenant, SM3, Okta, Cassandra, PG UTF8, SQLite lock
    {
        QVERIFY(quesail::isProxySqlHostgroupLockError(QStringLiteral("ERROR 9006: connection is locked to hostgroup 0")));
        QCOMPARE(quesail::buildPostgresSafePreviewCastExpr(QStringLiteral("\"doc\""), QStringLiteral("xml"), 200),
                 QStringLiteral("left((\"doc\")::text, 200)"));
        QCOMPARE(quesail::kingbaseFallbackDefaultDatabases(QStringLiteral("app")).mid(0, 2),
                 QStringList({QStringLiteral("app"), QStringLiteral("test")}));
        QCOMPARE(quesail::buildStarRocksDropViewOrMViewSql(QStringLiteral("bi"), QStringLiteral("mv_sales"), true),
                 QStringLiteral("DROP MATERIALIZED VIEW IF EXISTS `bi`.`mv_sales`;"));
        QVERIFY(quesail::starRocksTableSupportsRowUpdate(QStringLiteral("PRIMARY_KEYS")));
        QCOMPARE(quesail::quoteDamengObjectPreservingCase(QStringLiteral("sales"), QStringLiteral("order_items")),
                 QStringLiteral("\"sales\".\"order_items\""));
        QCOMPARE(quesail::appendSqlServerTableHint(QStringLiteral("[dbo].[orders]"), QStringLiteral("nolock")),
                 QStringLiteral("[dbo].[orders] WITH (NOLOCK)"));
        QVERIFY(!quesail::canApplyClickHouseSessionSetting(true, QStringLiteral("output_format_binary_write_json_as_string")));

        QCOMPARE(quesail::clampRedisScanMaxKeysLimit(50), 100);
        QVERIFY(!quesail::shouldSendRedisSelectDbCommand(1, true));
        QCOMPARE(quesail::computeBoundedMongoSchemaSampleSize(500000, 100), 100);
        QCOMPARE(quesail::formatMongoDocumentAsInsertOneSql(QStringLiteral("orders"), QStringLiteral("{\"a\":1}")),
                 QStringLiteral("db.getCollection(\"orders\").insertOne({\"a\":1});"));
        const auto uri = quesail::parseCliNoSqlConnectionUri(QStringLiteral("mongodb://u:p@mongo.internal:27018/shop?authSource=admin"));
        QVERIFY(uri.valid);
        QCOMPARE(uri.database, QStringLiteral("shop"));
        QVERIFY(!uri.sanitizedDisplayUri.contains(QStringLiteral("u:p@")));

        QCOMPARE(quesail::formatOceanBaseUserWithTenant(QStringLiteral("root"), QStringLiteral("mysql"), QStringLiteral("ob1")),
                 QStringLiteral("root@mysql#ob1"));
        QVERIFY(quesail::requiresGaussDbSm3AuthDriver(QStringLiteral("authentication type 13 (sm3) not supported")));
        QVERIFY(quesail::isValidSnowflakeOktaAuthenticatorUrl(QStringLiteral("https://corp.okta.com")));
        const auto cass = quesail::normalizeCassandraSocketOptions({10, 999999, true, true});
        QCOMPARE(cass.connectTimeoutMs, 500);
        QCOMPARE(cass.readTimeoutMs, 120000);
        QCOMPARE(quesail::buildPostgresUtf8ClientEncodingSql(), QStringLiteral("SET client_encoding TO 'UTF8';"));
    }

    // BP15 & BP16 & BP17 & BP18: Alt+Up SQL nav, non-recursive snippet placeholders, monitor SQLs, tabs/grid nav, elide, settings
    {
        const QString sql = QStringLiteral("SELECT 1;\n\n-- blank above comment\nSELECT 2;");
        QCOMPARE(quesail::findPreviousSqlStatementOffset(sql, sql.size()), 0);
        QCOMPARE(quesail::replaceSnippetPlaceholdersSafely(
                     QStringLiteral("SELECT ${a}, ${b}"),
                     {{QStringLiteral("a"), QStringLiteral("${b}")}, {QStringLiteral("b"), QStringLiteral("2")}}),
                 QStringLiteral("SELECT ${b}, 2"));
        QVERIFY(quesail::buildOracleLocksAndSessionsCatalogSql().contains(QStringLiteral("V$LOCKED_OBJECT")));
        QCOMPARE(quesail::extractPostgresRaiseNoticeMessages({QStringLiteral("NOTICE: hello"), QStringLiteral("ok")}),
                 QStringList({QStringLiteral("NOTICE: hello")}));
        QVERIFY(quesail::buildFirebirdTriggersCatalogSql(false).contains(QStringLiteral("RDB$TRIGGERS")));

        QVERIFY(quesail::ui::shouldOpenSeparateResultTabsForMultiQuery(3, true));
        QCOMPARE(quesail::ui::pushClosedTabHistory({}, {QStringLiteral("Q1"), QStringLiteral("SELECT 1"), QString(), QString()}).size(), 1);
        const auto navBack = quesail::ui::navigateDataEditorHistory({{QStringLiteral("a=1"), QStringLiteral("b=2")}, 1}, -1);
        QCOMPARE(navBack.currentIndex, 0);
        QCOMPARE(quesail::ui::elideExportTableNameMiddle(QStringLiteral("very_long_table_name_in_schema"), 16).size(), 16);
    }
}

void WorkbenchRegressionTest::testSprintBPBugFixesAndRegressions() {
    // Regression BP1 & BP3 & BP4: ANSI SQL preserves backslashes; FULL ROLLBACK vs SAVEPOINT; DML read-only check; EXPLAIN CTE skips nested parens
    {
        QCOMPARE(quesail::escapeSqlStringLiteralForDialect(quesail::DatabaseKind::PostgreSQL, QStringLiteral("C:\\temp\\a")),
                 QStringLiteral("'C:\\temp\\a'"));
        QVERIFY(quesail::classifyTransactionControlStatement(QStringLiteral("ROLLBACK TRANSACTION sp_one;")) ==
                quesail::TransactionBoundaryAction::RollbackToSavepoint);
        QVERIFY(quesail::classifyTransactionControlStatement(QStringLiteral("/* note */ ROLLBACK;")) ==
                quesail::TransactionBoundaryAction::Rollback);
        QVERIFY(quesail::requiresSafeModeUnlockForStatement(QStringLiteral("WITH d AS (SELECT 1) DELETE FROM t")));

        QCOMPARE(quesail::extractTopLevelCteNamesFromExplainOrQuery(
                     QStringLiteral("WITH c1 AS (SELECT (1 + 2)), c2 AS (SELECT '(x)' FROM t) SELECT * FROM c2")),
                 QStringList({QStringLiteral("c1"), QStringLiteral("c2")}));
    }

    // Regression BP6 & BP7 & BP8 & BP9 & BP11: No double Oracle schema; invalid UUID rejected; autoInc excluded; non-unique FK not 1:1; :memory: DuckDB stays open
    {
        QCOMPARE(quesail::normalizeOracleTriggerQualifiedName(QStringLiteral("APP"), QStringLiteral("APP.TR_TEST")),
                 QStringLiteral("APP.TR_TEST"));
        QCOMPARE(quesail::formatUuidFilterLiteralForDialect(quesail::DatabaseKind::PostgreSQL, QStringLiteral("not-a-uuid")),
                 QString());

        quesail::TableColumn cPk; cPk.name = QStringLiteral("id"); cPk.primaryKey = 1;
        quesail::TableColumn cFkCol; cFkCol.name = QStringLiteral("other_id");
        quesail::TableDefinition td; td.columns = {cPk, cFkCol};
        quesail::TableObject fk; fk.kind = quesail::TableObjectKind::ForeignKey; fk.columns = {QStringLiteral("other_id")};
        QVERIFY(!quesail::er::isOneToOneForeignKeyRelationship(td, fk));

        QVERIFY(!quesail::shouldCloseDuckDbHandleOnDisconnect(QStringLiteral(":memory:")));
        QCOMPARE(quesail::formatDuckDbTimestamptzWithUtcOffset(QStringLiteral("2026-12-14 10:00:00+08:00")),
                 QStringLiteral("2026-12-14 10:00:00+08:00"));
    }

    // Regression BP12 & BP13 & BP14 & BP15 & BP18: Drop MView vs View; Okta rejects http; SQLite lock message; settings round-trip
    {
        QCOMPARE(quesail::buildStarRocksDropViewOrMViewSql(QStringLiteral("db"), QStringLiteral("v1"), false),
                 QStringLiteral("DROP VIEW IF EXISTS `db`.`v1`;"));
        QVERIFY(!quesail::isValidSnowflakeOktaAuthenticatorUrl(QStringLiteral("http://corp.okta.com")));
        QVERIFY(!quesail::diagnoseSqliteDatabaseLockedError(QStringLiteral("SQLITE_BUSY: database is locked"), QStringLiteral("app.db")).isEmpty());
        QCOMPARE(quesail::normalizeQueryHistoryRetentionPolicy({5, 99999, false, true}).maxEntries, 50);

        ApplicationSettings s;
        s.openMultiQueryResultsInSeparateTabs = false;
        s.autoCommitReadOnlyTableBrowse = false;
        s.queryHistoryRetentionDays = 180;
        s.commentEditorVisibleLines = 10;

        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings restored;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, restored, &err));
        QVERIFY(!restored.openMultiQueryResultsInSeparateTabs);
        QVERIFY(!restored.autoCommitReadOnlyTableBrowse);
        QCOMPARE(restored.queryHistoryRetentionDays, 180);
        QCOMPARE(restored.commentEditorVisibleLines, 10);
    }
}

void WorkbenchRegressionTest::testSprintBQFeatures() {
    // BQ1 & BQ2 & BQ3: Roles/privileges/passwords, MySQL expired reset/plugins, MCP per-connection, CLI redaction, key mode, UNC
    {
        QVERIFY(quesail::buildPgDefaultPrivilegesCatalogSql(QStringLiteral("public")).contains(QStringLiteral("pg_default_acl")));
        QCOMPARE(quesail::includePostgresPublicMetaRole({QStringLiteral("reader")}),
                 QStringList({QStringLiteral("reader"), QStringLiteral("PUBLIC")}));
        QCOMPARE(quesail::formatPostgresPolicyRolesDisplay({QStringLiteral("app_ro"), QStringLiteral("app_rw")}),
                 QStringLiteral("app_ro, app_rw"));
        QVERIFY(quesail::shouldShowPostgresRoleMembersTab(true));
        QVERIFY(quesail::buildOracleTablePrivilegesCatalogSql(QStringLiteral("APP"), QStringLiteral("ORDERS"), true)
                    .contains(QStringLiteral("ALL_TAB_PRIVS")));
        QCOMPARE(quesail::buildMariaDbCreateRoleSql(QStringLiteral("auditor"), QStringLiteral("sec_admin")),
                 QStringLiteral("CREATE ROLE IF NOT EXISTS 'auditor' WITH ADMIN 'sec_admin';"));
        QVERIFY(quesail::isForcedPasswordChangeLoginError(quesail::DatabaseKind::MySQL, QStringLiteral("ERROR 1820: You must reset your password")));

        QCOMPARE(quesail::buildMysqlExpiredPasswordResetSql(quesail::DatabaseKind::MySQL, QStringLiteral("u"), QStringLiteral("%"), true),
                 QStringLiteral("ALTER USER USER() IDENTIFIED BY ?;"));
        QCOMPARE(quesail::buildMysqlCreateUserWithAuthPluginSql(QStringLiteral("app"), QStringLiteral("localhost"), QStringLiteral("mysql_native_password")),
                 QStringLiteral("CREATE USER IF NOT EXISTS 'app'@'localhost' IDENTIFIED WITH mysql_native_password BY ?;"));
        QVERIFY(quesail::mysqlAccountExistsInCatalog({{QStringLiteral("root"), QStringLiteral("localhost")}}, QStringLiteral("root"), QStringLiteral("LOCALHOST")));
        QCOMPARE(quesail::buildMariaDbFallbackCurrentDatabaseSql(QStringLiteral("app_db")),
                 QStringLiteral("SELECT 'app_db' AS database_name;"));

        QVERIFY(quesail::resolveMcpPermissionForConnection(
                    {{QStringLiteral("p1"), quesail::McpConnectionPermissionLevel::ReadWriteWithApproval}},
                    QStringLiteral("p1")) == quesail::McpConnectionPermissionLevel::ReadWriteWithApproval);
        QCOMPARE(quesail::requiredPrivateKeyFilePosixMode(), 0600);
        QVERIFY(!quesail::shouldMaskPasswordFieldInput(true));
        QCOMPARE(quesail::normalizeWindowsUncProfilePath(QStringLiteral("\\\\fileserver\\profiles\\user\\p.json")),
                 QStringLiteral("\\\\fileserver\\profiles\\user\\p.json"));
    }

    // BQ4 & BQ5 & BQ6: PG routines & Yugabyte MVs, Oracle overload dedup & scheduler run log, tablespaces, DDL fixes
    {
        const QString callSql = quesail::buildPostgresProcedureCallPreviewSql(
            QStringLiteral("public"), QStringLiteral("sync_order"),
            {{QStringLiteral("p_id"), QStringLiteral("IN"), QStringLiteral("int")},
             {QStringLiteral("p_state"), QStringLiteral("INOUT"), QStringLiteral("text")},
             {QStringLiteral("p_err"), QStringLiteral("OUT"), QStringLiteral("text")}});
        QVERIFY(callSql.startsWith(QStringLiteral("CALL \"public\".\"sync_order\"(:p_id, NULL /* p_state INOUT text */);")));
        QVERIFY(quesail::buildPostgresRoutinesCatalogSql(QStringLiteral("public"), true, true).contains(QStringLiteral("'p'")));
        QVERIFY(quesail::buildYugabyteMaterializedViewsCatalogSql(QStringLiteral("public")).contains(QStringLiteral("pg_matviews")));

        QCOMPARE(quesail::deduplicateOraclePackageOverloadMembers({
                     {QStringLiteral("CALC"), QStringLiteral("1"), QStringLiteral("1")},
                     {QStringLiteral("CALC"), QStringLiteral("1"), QStringLiteral("1")},
                     {QStringLiteral("CALC"), QStringLiteral("2"), QStringLiteral("2")}}),
                 QStringList({QStringLiteral("CALC#1"), QStringLiteral("CALC#2")}));

        QVERIFY(quesail::buildOracleCreateTablespaceDdl(QStringLiteral("TS_DATA"), QStringLiteral("/u01/ts_data.dbf"), QStringLiteral("500M"), true)
                    .contains(QStringLiteral("AUTOEXTEND ON")));
        QCOMPARE(quesail::buildPostgresCreateTablespaceDdl(QStringLiteral("fast_ssd"), QStringLiteral("/mnt/ssd/pg"), QStringLiteral("dba")),
                 QStringLiteral("CREATE TABLESPACE \"fast_ssd\" OWNER \"dba\" LOCATION '/mnt/ssd/pg';"));
        QVERIFY(quesail::buildOracleSchedulerRunLogSql(QStringLiteral("APP"), QStringLiteral("NIGHTLY"), true)
                    .contains(QStringLiteral("ALL_SCHEDULER_JOB_RUN_DETAILS")));

        QVERIFY(quesail::buildMariaDbCheckConstraintsCatalogSql(QStringLiteral("shop"), QStringLiteral("items"))
                    .contains(QStringLiteral("CHECK_CONSTRAINTS")));
        QCOMPARE(quesail::formatMysqlFunctionalIndexExpression(QStringLiteral("LOWER(email)")),
                 QStringLiteral("(LOWER(email))"));
        QVERIFY(quesail::supportsPostgresGeneratedColumnsForEngine(quesail::DatabaseKind::TimescaleDb, 15));
        QCOMPARE(quesail::normalizeDamengNvarcharColumnTypeDdl(QStringLiteral("NVARCHAR2"), 128),
                 QStringLiteral("NVARCHAR2(128)"));
        const QString strippedPk = quesail::deduplicateSqliteTablePrimaryKeyDdl(
            QStringLiteral("CREATE TABLE \"t\" (\"id\" INTEGER PRIMARY KEY AUTOINCREMENT, \"name\" TEXT, PRIMARY KEY (\"id\"));"));
        QCOMPARE(strippedPk.count(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive), 1);
    }

    // BQ7 & BQ8 & BQ9: ClickHouse settings/AggFunc, script quoting/ordering/CSV CRLF, Oracle TZ literal, MSSQL count, PG text[], MySQL sha2
    {
        QCOMPARE(quesail::appendClickHouseTableSettingsClause(
                     QStringLiteral("CREATE TABLE t (id Int32) ENGINE = MergeTree ORDER BY id;"),
                     {{QStringLiteral("index_granularity"), QStringLiteral("8192")}}),
                 QStringLiteral("CREATE TABLE t (id Int32) ENGINE = MergeTree ORDER BY id SETTINGS index_granularity = 8192;"));
        QVERIFY(quesail::isClickHouseAggregateFunctionType(QStringLiteral("AggregateFunction(uniq, String)")));

        QCOMPARE(quesail::quotePostgresColumnWithEmbeddedDoubleQuotes(QStringLiteral("col\"a")),
                 QStringLiteral("\"col\"\"a\""));
        QCOMPARE(quesail::escapeSnowflakeSqlStringLiteral(QStringLiteral("a\\b'c")),
                 QStringLiteral("'a\\\\b''c'"));
        QCOMPARE(quesail::formatSqlInsertValueOrNull(quesail::DatabaseKind::Db2, QVariant()),
                 QStringLiteral("NULL"));
        QCOMPARE(quesail::sanitizeCsvOutputLineEndings(QStringLiteral("a,b\n1,2\r3,4"), true),
                 QStringLiteral("a,b\r\n1,2\r\n3,4"));

        QCOMPARE(quesail::formatOracleTimestampWithTimeZoneLiteral(QStringLiteral("2026-12-14T16:00:00Z")),
                 QStringLiteral("TIMESTAMP '2026-12-14 16:00:00 +00:00'"));
        QCOMPARE(quesail::buildSafeTotalRowCountSql(quesail::DatabaseKind::SQLServer, QStringLiteral("SELECT id FROM orders ORDER BY id DESC;")),
                 QStringLiteral("SELECT COUNT_BIG(*) FROM (SELECT id FROM orders) AS _quesail_cnt;"));
        QVERIFY(quesail::canEditNotNullColumnWithNonEmptyInput(true, QStringLiteral("active")));
        QVERIFY(quesail::postgresColumnTypeNeedsTextCastForLeft(QStringLiteral("text[]")));
    }

    // BQ10–BQ17: Kafka/ZK/Neo4j, GPT-5 temp, monitor non-negative delta, keymap tooltip, tab save/badge, grid pairs/int, settings
    {
        QCOMPARE(quesail::normalizeKafkaBootstrapServers(QStringLiteral("PLAINTEXT://b1:9092, b2:9093")),
                 QStringList({QStringLiteral("b1:9092"), QStringLiteral("b2:9093")}));
        QVERIFY(quesail::kafkaVersionUsesLegacyZookeeperDiscovery(QStringLiteral("1.1.0")));
        QCOMPARE(quesail::rewriteZooKeeperConnectStringForTunnel(QStringLiteral("zk1:2181,zk2:2181/kafka"), QStringLiteral("127.0.0.1"), 22181),
                 QStringLiteral("127.0.0.1:22181/kafka"));

        const auto bolt3 = quesail::resolveNeo4jBoltCompatibility(QStringLiteral("3.5.34"));
        QCOMPARE(bolt3.majorProtocol, 3);
        QVERIFY(!bolt3.supportsMultiDatabase);

        QVERIFY(quesail::aiModelRejectsCustomTemperature(QStringLiteral("gpt-5")));
        QVERIFY(quesail::aiModelRejectsCustomTemperature(QStringLiteral("o3-mini")));
        QCOMPARE(quesail::computeSafeNonNegativeCounterDelta(500.0, 525.0), 25.0);

        quesail::KeymapProfile kp;
        kp.bindings.append({QStringLiteral("edit.redo"), QStringLiteral("Redo"), QStringLiteral("Edit"), QStringLiteral("Ctrl+Y")});
        QCOMPARE(quesail::formatActionTooltipWithActiveShortcut(QStringLiteral("Redo"), kp, QStringLiteral("edit.redo")),
                 QStringLiteral("Redo (Ctrl+Y)"));

        QCOMPARE(quesail::ui::resolveSavedQueryTargetPathWithoutDuplicate(QStringLiteral("/work/q1.sql"), QStringLiteral("/work/q1 copy.sql")),
                 QStringLiteral("/work/q1.sql"));
        const auto prodBadge = quesail::ui::buildStatusBarConnectionBadge(QStringLiteral("MainProd"), quesail::ConnectionEnvironment::Production, true);
        QVERIFY(prodBadge.showProductionWarningFrame);
        QVERIFY(!quesail::ui::clearConnectionDeleteActionLabel().isEmpty());

        const auto vert = quesail::ui::buildVerticalRecordViewPairs({QStringLiteral("id"), QStringLiteral("qty")}, {QStringLiteral("1"), QStringLiteral("1500")});
        QCOMPARE(vert.size(), 2);
        QCOMPARE(quesail::ui::formatUnformattedIntegerCellSafely(123456), QStringLiteral("123456"));
    }
}

void WorkbenchRegressionTest::testSprintBQBugFixesAndRegressions() {
    // Regression BQ1 & BQ2 & BQ3: Secret redaction in CLI logging; forced password error detection; duplicate MySQL account detected
    {
        const QString safeLog = quesail::redactCliConnectionArgForLogging(
            QStringLiteral("driver=mysql|host=db.internal|user=alice|password=\"sup3r|sec\"|database=app"));
        QVERIFY(!safeLog.contains(QStringLiteral("sup3r")));
        QVERIFY(safeLog.contains(QStringLiteral("password=******")));

        QVERIFY(quesail::buildPostgresSchemaEnsureAndOwnerDdl(QStringLiteral("analytics")).size() == 1);
        QVERIFY(!quesail::diagnoseMysqlCachingSha2PasswordError(QStringLiteral("Plugin caching_sha2_password requires Public Key Retrieval")).isEmpty());
    }

    // Regression BQ6 & BQ8 & BQ9 & BQ10: ClickHouse SETTINGS deduplication; PG DDL dependency order; MSSQL top-level ORDER BY strip; Kafka timestamp sort & TLS pairing
    {
        QCOMPARE(quesail::orderPostgresSchemaDdlObjects(
                     {QStringLiteral("S")}, {QStringLiteral("T_ENUM")}, {QStringLiteral("SEQ")},
                     {QStringLiteral("TBL")}, {QStringLiteral("IDX")}, {QStringLiteral("VW")}, {QStringLiteral("TRG")}),
                 QStringList({QStringLiteral("S"), QStringLiteral("T_ENUM"), QStringLiteral("SEQ"),
                              QStringLiteral("TBL"), QStringLiteral("IDX"), QStringLiteral("VW"), QStringLiteral("TRG")}));

        QString err;
        QVERIFY(quesail::buildKafkaSslClientProperties(
                    {QStringLiteral("/ca.pem"), QStringLiteral("/client.pem"), QString()}, &err).isEmpty());
        QVERIFY(!err.isEmpty());

        const auto sortedKafka = quesail::sortKafkaMessagesByTimestamp({
            {0, 1, 1000, QStringLiteral("k1"), QStringLiteral("old")},
            {0, 2, 3000, QStringLiteral("k2"), QStringLiteral("newest")},
            {1, 1, 2000, QStringLiteral("k3"), QStringLiteral("mid")}}, true);
        QCOMPARE(sortedKafka.first().key, QStringLiteral("k2"));
    }

    // Regression BQ12–BQ17: Dashboard negative delta clamped to 0; AltGr shortcut detected; Settings persistence round-trip
    {
        QCOMPARE(quesail::computeSafeNonNegativeCounterDelta(9000.0, 12.0), 0.0);
        QVERIFY(!quesail::aiModelRejectsCustomTemperature(QStringLiteral("gpt-4o")));
        QVERIFY(quesail::isAltGrPrintableConflictSequence(QStringLiteral("Ctrl+Alt+8")));

        ApplicationSettings s;
        s.closeAllTabsOnDisconnect = true;
        s.deferPasswordPromptUntilStartupComplete = false;
        s.lockProtectedConnectionEdits = true;

        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings restored;
        QString err;
        QVERIFY(importSanitizedSettingsBundle(bundle, restored, &err));
        QVERIFY(restored.closeAllTabsOnDisconnect);
        QVERIFY(!restored.deferPasswordPromptUntilStartupComplete);
        QVERIFY(restored.lockProtectedConnectionEdits);
    }
}

void WorkbenchRegressionTest::testSprintBRFeatures() {
    // Group 1: Redshift catalog
    QVERIFY(quesail::buildRedshiftSetDefaultSchemaSql("analytics").contains("SET search_path TO \"analytics\", \"$user\", public"));
    QVERIFY(quesail::buildRedshiftExternalTablesTreeSql("ext_s").contains("svv_external_tables"));
    QVERIFY(quesail::buildRedshiftMaterializedViewsSql("public").contains("c.relkind = 'm'"));
    QCOMPARE(quesail::formatRedshiftExtendedColumnType("com.amazon.redshift.util.RedshiftObject"), QStringLiteral("SUPER"));

    // Group 2: Snowflake, BigQuery & Databricks
    QVERIFY(quesail::buildSnowflakeDynamicTablesSql("PROD_DB", "ANALYTICS").contains("SHOW DYNAMIC TABLES IN SCHEMA \"PROD_DB\".\"ANALYTICS\""));
    QVERIFY(quesail::buildSnowflakeDynamicTableDdlSql("PROD_DB", "ANALYTICS", "DT_ORDERS").contains("GET_DDL('DYNAMIC TABLE'"));
    {
        quesail::BigQuerySessionConfig cfg;
        cfg.createSession = true;
        QVERIFY(quesail::buildBigQuerySessionJobProperties(cfg).value("createSession").toBool());
        cfg.createSession = false;
        cfg.sessionId = QStringLiteral("sess-123");
        const auto props = quesail::buildBigQuerySessionJobProperties(cfg).value("connectionProperties").toArray();
        QCOMPARE(props.size(), 1);
        QCOMPARE(props.at(0).toObject().value("value").toString(), QStringLiteral("sess-123"));
    }
    QCOMPARE(quesail::buildAzureDatabricksSchemasSql("main_cat"), QStringLiteral("SHOW SCHEMAS IN `main_cat`;"));

    // Group 3: DB2 & SAP HANA
    {
        const auto props = quesail::buildDb2ApplicationNameProperties(QStringLiteral("Quesail;Studio"));
        QCOMPARE(props.size(), 2);
        QCOMPARE(props.at(0).second, QStringLiteral("QuesailStudio"));
        QVERIFY(quesail::isHanaVectorColumnType(QStringLiteral("REAL_VECTOR(1536)")));
        QCOMPARE(quesail::formatHanaVectorTypeDdl(QStringLiteral("REAL_VECTOR"), 1536), QStringLiteral("REAL_VECTOR(1536)"));
    }

    // Group 4: Hive / Spark / Transwarp & Analytical JDBC
    QCOMPARE(quesail::formatHiveBinaryEditLiteral(QByteArray("\xAB\xCD", 2), true), QStringLiteral("unhex('ABCD')"));
    QCOMPARE(quesail::buildHiveAndInceptorRoutineCatalogSqls("dw", true).size(), 2);
    QCOMPARE(quesail::buildSparkSql3CatalogTablesSql("iceberg", "sales"), QStringLiteral("SHOW TABLES IN `iceberg`.`sales`;"));
    QVERIFY(quesail::applyTeradataPreviewRowLimitSql("SELECT DISTINCT col1 FROM big_tbl", 500).contains("TOP 500"));

    // Group 5: DynamoDB & Cloudflare D1
    {
        const auto req = quesail::buildDynamoListTablesRequest(QStringLiteral("tbl_a"), 50);
        QCOMPARE(req.action, QByteArrayLiteral("ListTables"));
        QCOMPARE(req.body.value("ExclusiveStartTableName").toString(), QStringLiteral("tbl_a"));
    }

    // Group 6: Third-Party Connection Import & Archive
    {
        const QByteArray ideaXml = R"xml(
            <project><component name="DataSourceManagerImpl">
              <data-source name="SF Prod">
                <jdbc-driver>net.snowflake.client.jdbc.SnowflakeDriver</jdbc-driver>
                <jdbc-url>jdbc:snowflake://acct.snowflakecomputing.com:443/?db=ANALYTICS</jdbc-url>
                <user-name>analyst</user-name>
              </data-source>
            </component></project>
        )xml";
        const auto imported = quesail::parseIdeaNonStandardDataSourcesXml(ideaXml);
        QCOMPARE(imported.size(), 1);
        QCOMPARE(imported.at(0).profile.driver, quesail::DatabaseKind::Snowflake);
        QCOMPARE(imported.at(0).profile.database, QStringLiteral("ANALYTICS"));
        QVERIFY(imported.at(0).profile.password.isEmpty());
        QCOMPARE(quesail::resolveDbeaverImportedDatabaseKind("ibm_db2", "jdbc:db2://host:50000/SAMPLE"), quesail::DatabaseKind::Db2);
        QCOMPARE(quesail::remapImportedCrossPlatformPath("C:\\Users\\alice\\.ssh\\id_ed25519", "/home/alice", true),
                 QStringLiteral("/home/alice/.ssh/id_ed25519"));
        quesail::ConnectionProtectionExportMeta meta{true, true, QStringLiteral("production")};
        const auto restoredMeta = quesail::parseConnectionProtectionMeta(quesail::serializeConnectionProtectionMeta(meta));
        QVERIFY(restoredMeta.readOnly && restoredMeta.safeModeEnabled);
        QCOMPARE(restoredMeta.environmentTag, QStringLiteral("production"));
    }

    // Group 7: SSH Tunnel, Proxy & SSL/Reconnect
    {
        const auto agentRes = quesail::resolveSshAgentSocketResolution("/tmp/bitwarden-agent.sock", "/tmp/default.sock");
        QVERIFY(agentRes.valid && agentRes.isCustomOverride);
        const auto hops = quesail::parseSshProxyJumpChain("ops@bastion1.example:2222,[::1]:2200");
        QCOMPARE(hops.size(), 2);
        QCOMPARE(hops.at(0).port, 2222);
        QCOMPARE(hops.at(1).host, QStringLiteral("::1"));
        QVERIFY(quesail::supportsSocksProxyForDatabase(quesail::DatabaseKind::Oracle));
        QVERIFY(quesail::supportsSocksProxyForDatabase(quesail::DatabaseKind::Redshift));
        QCOMPARE(quesail::formatSocks5ProxyEndpoint("127.0.0.1", 1080), QStringLiteral("socks5://127.0.0.1:1080"));
        const auto rec = quesail::evaluateSqlServerAutoReconnect("TCP Provider: Communication link failure", 0, 3);
        QVERIFY(rec.shouldReconnect && rec.delayMs >= 500);
    }

    // Group 8: Table Design & SQL Server / PG / ClickHouse DDL
    {
        QVERIFY(quesail::buildMariaDbSystemVersioningClause(true).contains("WITH SYSTEM VERSIONING"));
        QVERIFY(quesail::buildMariaDbSystemTimeAsOfQuery("`orders`", "2026-01-01 00:00:00").contains("FOR SYSTEM_TIME AS OF"));
        QVERIFY(quesail::appendMariaDbCompressedColumnAttribute("`payload` TEXT", true).contains("COMPRESSED"));
        QVERIFY(quesail::buildSqlServerComputedColumnDdl("total", "qty * price", true, true).contains("PERSISTED NOT NULL"));
        QVERIFY(quesail::buildSqlServerExtendedPropertyDdl("dbo", "orders", "status", "Order state").contains("sp_addextendedproperty"));
        quesail::SqlServerIndexDdlSpec ix;
        ix.schema = QStringLiteral("dbo");
        ix.tableName = QStringLiteral("orders");
        ix.indexName = QStringLiteral("ix_orders_cust");
        ix.keyColumns << QStringLiteral("customer_id");
        ix.includeColumns << QStringLiteral("total");
        ix.unique = true;
        const QString ixDdl = quesail::buildSqlServerIndexSourceDdl(ix);
        QVERIFY(ixDdl.contains("CREATE UNIQUE NONCLUSTERED INDEX [ix_orders_cust]") && ixDdl.contains("INCLUDE ([total])"));
        QVERIFY(quesail::buildPostgresTableConstraintsCatalogSql("public", "orders").contains("pg_get_constraintdef"));
    }

    // Group 9: DuckDB & Oracle Introspection
    QVERIFY(quesail::buildDuckDbAllSchemasCatalogSql(false).contains("NOT IN ('information_schema', 'pg_catalog')"));
    QCOMPARE(quesail::buildDuckDbGeometryWktAliasedProjectionExpr("geom", "GEOMETRY"), QStringLiteral("ST_AsText(\"geom\") AS \"geom\""));
    QVERIFY(quesail::buildDuckDbImportParquetSql("events", "/tmp/events.parquet", true).contains("read_parquet"));
    QVERIFY(quesail::isOracleSystemSchemaName("MDSYS"));
    QVERIFY(!quesail::buildOracleSchemasCatalogSql(false).isEmpty());
    QStringList wideOracleCols;
    wideOracleCols.reserve(260);
    for (int i = 0; i < 260; ++i)
        wideOracleCols.append(QStringLiteral("C"));
    QCOMPARE(quesail::splitOracleWideTableColumnsForSafeFetch(wideOracleCols, 128).size(), 3);

    // Group 10: Export, Import & Backup Tools
    {
        QVERIFY(quesail::buildPostgresDatabaseExportHeaderSql("app_db", true).contains("CREATE DATABASE \"app_db\""));
        QCOMPARE(quesail::wrapExportDefaultFunctionExpression(quesail::DatabaseKind::MySQL, "CURRENT_TIMESTAMP()"),
                 QStringLiteral("(CURRENT_TIMESTAMP())"));
        QCOMPARE(quesail::normalizeExportCodePageName("WIN1250"), QStringLiteral("Windows-1250"));
        QVector<quesail::DatabaseOverviewRow> ov{{"app", 12, 4096, "utf8mb4"}};
        QVERIFY(quesail::exportDatabaseOverviewReport("prod", ov, "markdown").contains("| app | 12 |"));
        quesail::SavedExportPreset preset{"daily", "sql", "/tmp/out", "win1250", true, true, true};
        const auto parsedPreset = quesail::parseSavedExportPreset(quesail::serializeSavedExportPreset(preset));
        QCOMPARE(parsedPreset.encoding, QStringLiteral("Windows-1250"));
        QVERIFY(parsedPreset.singleFilePerDatabase);
        QVERIFY(quesail::buildConsolidatedDatabaseSqlExport("app", {"CREATE TABLE t(id INT)"}, {"INSERT INTO t VALUES (1)"}).contains("BEGIN;"));
        QVERIFY(quesail::formatQueryResultForClipboard({"id", "name"}, {{"1", "Alice"}}, "markdown").contains("| Alice |"));
        QCOMPARE(quesail::parsePgToolMajorVersion("pg_dump (PostgreSQL) 18.1"), 18);
        QVERIFY(quesail::isPgDumpVersionCompatible(18, 18));
        QCOMPARE(quesail::resolveRestoreTargetDatabase("", "", {"template0", "app_main"}), QStringLiteral("app_main"));
        QCOMPARE(quesail::filterExportScopeDatabases({"db1", "db2"}, "db2", false), QStringList{QStringLiteral("db2")});
        QVERIFY(quesail::buildImportUpsertSql(quesail::DatabaseKind::PostgreSQL, "items", {"id", "qty"}, {"id"}, {"1", "5"})
                    .contains("ON CONFLICT (\"id\") DO UPDATE SET"));
        QCOMPARE(quesail::formatSqlServerUnicodeImportLiteral("中文", true), QStringLiteral("N'中文'"));
        QVERIFY(quesail::planStreamingJsonImport(177394857).requiresStreaming);
    }

    // Group 11: Filter, SQL Helpers, Metadata Cache & Navigator
    {
        quesail::NamedFilterPreset nf{"active", "public.users", "active = true", "id DESC"};
        QCOMPARE(quesail::parseNamedFilterPreset(quesail::serializeNamedFilterPreset(nf)).whereClause, QStringLiteral("active = true"));
        QCOMPARE(quesail::suggestFirstLetterTableAlias("order_items", {"oi"}), QStringLiteral("oi2"));
        quesail::MetadataSnapshot snap;
        quesail::MetadataObject tbl;
        tbl.schema = QStringLiteral("public");
        tbl.name = QStringLiteral("new_tbl");
        tbl.kind = QStringLiteral("table");
        QVERIFY(quesail::upsertMetadataObjectIncrementally(snap, tbl));
        QCOMPARE(snap.objects.size(), 1);
        QVERIFY(quesail::removeMetadataObjectIncrementally(snap, "public", "new_tbl", "table"));
        QCOMPARE(snap.objects.size(), 0);
        QCOMPARE(quesail::formatNavigatorIdentifierLabel("MixedCase", quesail::DatabaseKind::PostgreSQL, true),
                 QStringLiteral("\"MixedCase\""));
        QCOMPARE(quesail::sortSchemasDeterministically({"zeta", "Alpha", "public"}, "public", true).first(),
                 QStringLiteral("public"));
        auto groups = quesail::assignTableToVirtualGroup({}, "Billing", "invoices");
        groups = quesail::assignTableToVirtualGroup(groups, "Billing", "INVOICES");
        QCOMPARE(groups.at(0).tableNames.size(), 1);
        QCOMPARE(quesail::sliceNavigatorDatabaseWindow({"d1", "d2", "d3"}, "", 1, 2).visibleItems.size(), 2);
    }

    // Group 12: Desktop Grid, Workspace Tabs & Settings
    {
        const auto fields = quesail::ui::buildSortedVerticalRecordFormFields(
            {"zebra", "alpha", "beta"}, {"3", "1", "2"}, true, "");
        QCOMPARE(fields.at(0).fieldName, QStringLiteral("alpha"));
        quesail::ui::WorkspaceSplitLayoutState split;
        split.primaryTabIds << QStringLiteral("tab1") << QStringLiteral("tab2");
        split = quesail::ui::moveTabToSplitPane(split, "tab2", 1, quesail::ui::WorkspaceSplitOrientation::Vertical);
        QCOMPARE(split.orientation, quesail::ui::WorkspaceSplitOrientation::Vertical);
        QCOMPARE(split.secondaryTabIds, QStringList{QStringLiteral("tab2")});
        quesail::ui::DetachedWindowContext ctx{"c1", "db_a", "public", "ord"};
        QCOMPARE(quesail::ui::syncDetachedWindowContext(ctx, "db_b", "sales").activeDatabase, QStringLiteral("db_b"));
        QCOMPARE(quesail::ui::preserveOpenEditorTabsAcrossReconnect({"t1", "t2", "t1"}, "c1", true).size(), 2);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath("settings.json");
        ApplicationSettings app;
        app.navigatorRowHeightPx = 30;
        app.navigatorFontSizePt = 15;
        app.defaultTablePropertiesTab = QStringLiteral("indexes");
        app.hideFilterDropHint = true;
        saveApplicationSettings(settingsPath, app);
        const auto reloaded = loadApplicationSettings(settingsPath);
        QCOMPARE(reloaded.navigatorRowHeightPx, 30);
        QCOMPARE(reloaded.navigatorFontSizePt, 15);
        QCOMPARE(reloaded.defaultTablePropertiesTab, QStringLiteral("indexes"));
        QVERIFY(reloaded.hideFilterDropHint);
        const QVector<PreferenceSearchEntry> entries{{"k1", "Grid", "Row Height", {"navigator", "density"}}};
        QCOMPARE(filterPreferenceEntries(entries, "density").size(), 1);
    }
}

void WorkbenchRegressionTest::testSprintBRBugFixesAndRegressions() {
    // Redshift DROP MATERIALIZED VIEW & isolated schemas
    QVERIFY(quesail::buildRedshiftDropMaterializedViewSql("analytics", "mv_sales", true, true)
                .startsWith("DROP MATERIALIZED VIEW IF EXISTS"));
    QVERIFY(quesail::buildRedshiftDatabaseIsolatedSchemasSql("warehouse_b").contains("database_name = 'warehouse_b'"));

    // Snowflake PAT never persists secret & externalbrowser forces OS browser
    const auto pat = quesail::buildSnowflakeCreatePatSql("alice", "ci_tok", 14, "ANALYST");
    QVERIFY(pat.mustNeverPersistSecret);
    QVERIFY(pat.sql.contains("PROGRAMMATIC ACCESS TOKEN"));
    QVERIFY(quesail::snowflakeAuthenticatorRequiresSystemBrowser("ExternalBrowser"));

    // Exasol views UNION ORDER BY stays outside derived subquery
    const QString exaSql = quesail::buildExasolViewsCatalogSql("APP", true);
    QVERIFY(exaSql.contains("UNION ALL") && exaSql.endsWith("ORDER BY v.VIEW_NAME;"));

    // DynamoDB ListTables pagination preserves LastEvaluatedTableName
    QJsonObject dynResp;
    dynResp.insert("TableNames", QJsonArray{QStringLiteral("t1")});
    dynResp.insert("LastEvaluatedTableName", QStringLiteral("t1"));
    const auto page = quesail::parseDynamoListTablesResponse(dynResp);
    QVERIFY(page.hasMore && page.lastEvaluatedTableName == QStringLiteral("t1"));

    // Cloudflare D1 preserves declared SELECT column order instead of QJsonObject alphabetical order
    QJsonObject d1Row;
    d1Row.insert("alpha", 1);
    d1Row.insert("zeta", 2);
    QCOMPARE(quesail::resolveCloudflareD1ColumnOrder(d1Row, {"zeta", "alpha"}),
             QStringList({QStringLiteral("zeta"), QStringLiteral("alpha")}));

    // SSH explicit port overrides ~/.ssh/config port
    QCOMPARE(quesail::resolveEffectiveSshPort(2222, 2200, 22), 2222);

    // PostgreSQL default sslmode must be 'prefer' (never 'disable') when unspecified
    QCOMPARE(quesail::resolvePostgresDefaultSslMode(quesail::DatabaseKind::PostgreSQL, ""), QStringLiteral("prefer"));

    // MySQL should NOT force group_concat_max_len unless explicitly configured
    QVERIFY(!quesail::shouldOverrideMysqlGroupConcatMaxLen(0));

    // MySQL CREATE TABLE strips inline PK when table-level PK exists (no Multiple primary key defined)
    const QString fixedMysqlDdl = quesail::preventDuplicateMysqlPrimaryKeyDdl(
        "CREATE TABLE `t` (`id` BIGINT NOT NULL PRIMARY KEY, `v` INT, PRIMARY KEY (`id`));");
    QCOMPARE(fixedMysqlDdl.count("PRIMARY KEY", Qt::CaseInsensitive), 1);

    // ClickHouse LowCardinality(Nullable(...)), Map formatting & Nullable filter operators
    QCOMPARE(quesail::wrapClickHouseLowCardinalityType("Nullable(String)", true),
             QStringLiteral("LowCardinality(Nullable(String))"));
    QVERIFY(quesail::clickHouseLowCardinalityNeedsSuspiciousSetting("Int64"));
    QCOMPARE(quesail::formatClickHouseMapValueDisplay({{"k", "v"}}), QStringLiteral("{'k': 'v'}"));
    QCOMPARE(quesail::extractClickHouseArrayElementType("Nullable(Array(Int32))"), QStringLiteral("Int32"));
    QVERIFY(quesail::clickHouseColumnSupportsValueFilterOperators("LowCardinality(Nullable(String))"));

    // Data Edit: JSON default '{}' + PostgreSQL ::jsonb cast + SQLite null BLOB length 0 + ClickHouse timestamp
    QCOMPARE(quesail::defaultInsertLiteralForColumnType(quesail::DatabaseKind::PostgreSQL, "jsonb", false),
             QStringLiteral("{}"));
    QCOMPARE(quesail::formatJsonbCellUpdateLiteral(quesail::DatabaseKind::PostgreSQL, "{\"a\":1}"),
             QStringLiteral("'{\"a\":1}'::jsonb"));
    QCOMPARE(quesail::safeBlobByteLength(QVariant()), 0);
    QCOMPARE(quesail::normalizeClickHouseTimestampInputForWrite("2026/05/01T12:30:00Z"),
             QStringLiteral("2026-05-01 12:30:00"));

    // Export / Import fixes: UnknownTable avoided, Html nbsp off by default, CSV breaks, multi-char delim, TSV all rows
    QCOMPARE(quesail::resolveSqlInsertExportTableName("UnknownTable", "SELECT * FROM sales.orders WHERE id > 1"),
             QStringLiteral("sales.orders"));
    QCOMPARE(quesail::formatHtmlExportCellText("", false), QString());
    QCOMPARE(quesail::formatCsvCellWithLineBreakPolicy("a\nb", quesail::CsvLineBreakPolicy::ReplaceWithSpace),
             QStringLiteral("a b"));
    QCOMPARE(quesail::splitDelimitedImportLine("a||\"b||c\"||d", "||"),
             QStringList({QStringLiteral("a"), QStringLiteral("b||c"), QStringLiteral("d")}));
    QCOMPARE(quesail::parseTsvImportRows("r1c1\tr1c2\nr2c1\tr2c2\nr3c1\tr3c2\n").size(), 3);

    // Filter ILIKE %, Duplicate alias guard, Desktop Ctrl+A scope & no auto-uppercasing default
    QCOMPARE(quesail::buildPostgresIlikeFilterPattern("acme"), QStringLiteral("%acme%"));
    QVERIFY(quesail::sqlTableReferenceAlreadyHasAlias("FROM customers c WHERE c.id = 1"));
    QVERIFY(!quesail::sqlTableReferenceAlreadyHasAlias("FROM customers WHERE id = 1"));
    QVERIFY(!quesail::ui::shouldShowFilterDropHint(true, false));
    QCOMPARE(quesail::ui::resolveScopedSelectAllTarget(true, true), quesail::ui::SelectAllScope::ActiveTextInput);
    QCOMPARE(quesail::ui::resolveScopedSelectAllTarget(false, true), quesail::ui::SelectAllScope::ResultGrid);
    ApplicationSettings defSettings;
    QVERIFY(!defSettings.autoUppercaseTableIdentifiers);
}

void WorkbenchRegressionTest::testSprintBSFeatures() {
    // Group 1: ER Diagrams & Charting
    {
        QCOMPARE(quesail::er::filterErDiagramSourceSchemas({"public", "sales", "pg_catalog", "information_schema"},
                                                         quesail::DatabaseKind::PostgreSQL, false),
                 QStringList({QStringLiteral("public"), QStringLiteral("sales")}));
        const QJsonArray hiddenArr = quesail::er::serializeHiddenErRelationships({QStringLiteral("fk_2"), QStringLiteral("fk_1")});
        QCOMPARE(quesail::er::parseHiddenErRelationships(hiddenArr).size(), 2);
        QVERIFY(quesail::er::resolveLiveErSchemaColorSlot("sales", "public", true, 6) >= 1);
        auto types = quesail::er::upsertErCustomDataType({}, {"public", "mood", "ENUM('happy','ok')"});
        types = quesail::er::upsertErCustomDataType(types, {"public", "mood", "ENUM('happy','sad')"});
        QCOMPARE(types.size(), 1);
        QVERIFY(quesail::computePieChartLabelLeftMarginPx({"VeryLongCategoryNameHere"}) >= 24);
        QCOMPARE(quesail::computeChartXAxisTickPositions(2, 50.0, 200.0),
                 QVector<double>({100.0, 200.0}));
    }

    // Group 2: Schema Compare, Data Compare & FK Cross-Schema
    {
        quesail::Cancellation cancel = std::make_shared<std::atomic_bool>(true);
        QVERIFY(quesail::isSchemaCompareCancellationRequested(cancel));
        const auto hunks = quesail::computeDdlLineDiffHunks("a\nb\n", "a\nc\n");
        QVERIFY(hunks.size() >= 3);
        using ColPairs = QVector<QPair<int, int>>;
        QCOMPARE(quesail::mapColumnsByNameForTableCopy({"id", "email", "name"}, {"name", "id"}),
                 ColPairs({{0, 1}, {2, 0}}));
        QCOMPARE(quesail::formatCrossSchemaFkTargetLabel("sales", "billing", "invoices", "id"),
                 QStringLiteral("billing.invoices(id)"));
    }

    // Group 3: PG & MySQL Routines, Partitions & Rollback Timer
    {
        QVERIFY(quesail::buildPostgresRefreshMaterializedViewSql("analytics", "mv_daily", true, true)
                    .contains("REFRESH MATERIALIZED VIEW CONCURRENTLY \"analytics\".\"mv_daily\""));
        QVERIFY(quesail::buildPostgresPartitionsCatalogSql("public", "events").contains("pg_inherits"));
        QVERIFY(quesail::isPostgresUnloggedPersistenceFlag("u"));
        QVERIFY(quesail::buildMysqlPartitionsCatalogSql("app", "events").contains("information_schema.PARTITIONS"));
        QVERIFY(quesail::buildMariaDbDatabaseEventPrivilegeSql("app", "alice", "localhost", true)
                    .contains("GRANT EVENT ON `app`.*"));
        QCOMPARE(quesail::formatStableRollbackTimerLabel(65900), QStringLiteral("01:05"));
    }

    // Group 4: MSSQL, Oracle & OceanBase Oracle
    {
        QVERIFY(quesail::normalizeSqlServerCreateOrAlterProcDdl("CREATE PROCEDURE dbo.p AS SELECT 1;")
                    .startsWith("CREATE OR ALTER PROCEDURE"));
        QCOMPARE(quesail::buildSqlServerSpatialWktSelectExpr("geo", "GEOGRAPHY"),
                 QStringLiteral("[geo].STAsText() AS [geo]"));
        QCOMPARE(quesail::formatSqlServerGeographyWktLiteral("POINT(1 2)", 4326),
                 QStringLiteral("geography::STGeomFromText('POINT(1 2)', 4326)"));
        QVERIFY(quesail::wrapOracleProcedureCallWithSavepoint("BEGIN my_proc; END;").contains("SAVEPOINT quesail_sp_call;"));
        QVERIFY(quesail::buildOracleUniqueConstraintDdl("APP", "USERS", "UQ_EMAIL", {"EMAIL"}, true)
                    .contains("ADD CONSTRAINT \"UQ_EMAIL\" UNIQUE (\"EMAIL\")"));
        QVERIFY(quesail::buildOceanBaseOracleRoutineSearchSql("APP", "ORD_PROC").contains("ALL_OBJECTS"));
        quesail::OceanBaseQueryDiagnosticRecord rec{"tr-42", 18, 250, "SUCCESS"};
        QVERIFY(quesail::formatOceanBaseDiagnosticSummary(rec).contains("trace=tr-42"));
        QCOMPARE(quesail::buildOracleRolePrivilegeDiffSql("ALICE", {"SELECT ANY"}, {"CREATE SESSION"}).size(), 2);
        QVERIFY(quesail::buildOracleBlockingSessionsCatalogSql(false).contains("GV$SESSION"));
    }

    // Group 5: Doris, KingbaseES, Informix & Firebird
    {
        QVERIFY(quesail::buildDorisAlterTableCommentSql("dw", "fact_sales", "Daily facts").contains("MODIFY COMMENT"));
        QCOMPARE(quesail::buildDorisCatalogTablesSql("iceberg_cat", "sales"), QStringLiteral("SHOW TABLES FROM `iceberg_cat`.`sales`;"));
        QCOMPARE(quesail::quoteKingbaseQualifiedObjectName("my-schema", "my-table"), QStringLiteral("\"my-schema\".\"my-table\""));
        QCOMPARE(quesail::formatKingbaseExtendedTypeName("com.kingbase8.util.KBobject"), QStringLiteral("KBOBJECT"));
        QCOMPARE(quesail::classifyInformixObjectFolder("E"), QStringLiteral("External Tables"));
        QVERIFY(quesail::buildFirebirdExecuteBlockWithParamsSql({{"p1", "INTEGER"}}, "SELECT :p1 FROM RDB$DATABASE;").contains("EXECUTE BLOCK (p1 INTEGER = ?)"));
    }

    // Group 6: MongoDB, Redis, Cassandra & Elasticsearch
    {
        const auto insCmd = quesail::buildMongoInsertCommand("users", QJsonArray{QJsonObject{{"name", "Ada"}}}, true);
        QCOMPARE(insCmd.value("insert").toString(), QStringLiteral("users"));
        QVERIFY(quesail::buildMongoArrayFieldUpdateDoc("tags", QJsonArray{QStringLiteral("vip")}, "push").contains("$push"));
        QCOMPARE(quesail::filterAndCollectRedisKeys({"user:1", "order:2", "user:2"}, {"user:*"}),
                 QStringList({QStringLiteral("user:1"), QStringLiteral("user:2")}));
        const auto awsRedis = quesail::detectManagedRedisEndpointProfile("clustercfg.prod.abc.cache.amazonaws.com");
        QVERIFY(awsRedis.clusterMode && awsRedis.tlsRequired);
        const auto azureRedis = quesail::detectManagedRedisEndpointProfile("appcache.redis.cache.windows.net");
        QCOMPARE(azureRedis.defaultPort, 6380);
        const auto esBody = quesail::enableElasticsearchSearchProfiling(QJsonObject{{"size", 10}});
        QVERIFY(esBody.value("profile").toBool());
        QJsonObject esShard;
        esShard.insert("id", "[idx][0]");
        esShard.insert("searches", QJsonArray{QJsonObject{{"rewrite_time", 500000.0},
                                                          {"query", QJsonArray{QJsonObject{{"type", "TermQuery"}, {"time_in_nanos", 2000000.0}}}}}});
        QJsonObject esRoot;
        esRoot.insert("profile", QJsonObject{{"shards", QJsonArray{esShard}}});
        const auto parsedShards = quesail::parseElasticsearchProfileShards(esRoot);
        QCOMPARE(parsedShards.size(), 1);
        QVERIFY(parsedShards.at(0).queryTimeMs >= 1.9);
    }

    // Group 7: Grid Formatting, TLS & Data Dictionary
    {
        QCOMPARE(quesail::formatUtcOffsetLabel(8 * 3600), QStringLiteral("UTC+08:00"));
        QCOMPARE(quesail::formatLazyBlobGridPlaceholder(2048, "image/png"), QStringLiteral("[BLOB 2.0 KB (image/png)]"));
        QCOMPARE(quesail::classifyGridCellNullState(QVariant()), quesail::GridNullClassification::SqlNull);
        QCOMPARE(quesail::classifyGridCellNullState(QStringLiteral("")), quesail::GridNullClassification::EmptyString);
        QCOMPARE(quesail::classifyGridCellNullState(QStringLiteral("NULL")), quesail::GridNullClassification::LiteralNullText);
        QCOMPARE(quesail::formatQueryManagerMetric(12345.0, 0), QStringLiteral("12,345"));
        QVERIFY(quesail::buildPrintableDataDictionaryHtml("app", {{"users", {"id", "email"}}}).contains("@media print"));
    }

    // Group 8: Keymap, Explain Zoom, Theme Contrast & Desktop Settings
    {
        const auto sc = quesail::defaultDialogAndCopyShortcuts(false, "markdown");
        QCOMPARE(sc.value("dialog.apply"), QStringLiteral("Ctrl+Return"));
        QCOMPARE(sc.value("copy.defaultFormat"), QStringLiteral("markdown"));
        QCOMPARE(quesail::computeExplainGraphZoomScale(2.0, 3.0, 0.25, 3.0), 3.0);
        QVERIFY(quesail::hasSufficientChartContrast(QColor(0, 0, 0), QColor(255, 255, 255), 4.5));
        QCOMPARE(quesail::ui::buildQuickSelectAllTableSql(quesail::DatabaseKind::SQLServer, "dbo", "orders", 50),
                 QStringLiteral("SELECT TOP 50 * FROM [dbo].[orders];"));
        QVERIFY(quesail::ui::computeBindVariablesDialogMinHeightPx(20, 4) > 250);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ApplicationSettings app;
        app.highContrastThemeMode = true;
        app.enableAiFeatures = false;
        app.defaultCopyFormat = QStringLiteral("json");
        saveApplicationSettings(dir.filePath("s.json"), app);
        const auto reloaded = loadApplicationSettings(dir.filePath("s.json"));
        QVERIFY(reloaded.highContrastThemeMode && !reloaded.enableAiFeatures);
        QCOMPARE(reloaded.defaultCopyFormat, QStringLiteral("json"));
        QCOMPARE(clampReadableUiFontSizePt(5), 9);
    }
}

void WorkbenchRegressionTest::testSprintBSBugFixesAndRegressions() {
    // ERD Crow's Foot 0..n vs 1..n & public schema FK match
    QCOMPARE(quesail::er::resolveFkChildMultiplicity(true, false), quesail::er::CrowsFootMultiplicity::ZeroOrMore);
    QCOMPARE(quesail::er::resolveFkChildMultiplicity(false, false), quesail::er::CrowsFootMultiplicity::OneOrMore);
    QVERIFY(quesail::er::erForeignKeyTargetsTable("", "users", "public", "USERS", "public"));

    // MariaDB CHECK strictly scoped to table + schema
    const QString checkSql = quesail::buildScopedMariaDbCheckConstraintsSql("app", "orders");
    QVERIFY(checkSql.contains("CONSTRAINT_SCHEMA = 'app'") && checkSql.contains("TABLE_NAME = 'orders'"));

    // PG BEGIN ATOMIC, MySQL safe replace & DELIMITER strip, PG read-only CTE
    QVERIFY(quesail::containsPostgresBeginAtomicRoutineBody("CREATE FUNCTION f() RETURNS int BEGIN ATOMIC RETURN 1; END;"));
    QVERIFY(!quesail::isSafeToReplaceMysqlRoutineBody("CREATE PROCEDURE p() SELECT (1;"));
    QCOMPARE(quesail::stripMysqlDelimiterDirectivesForWireExec("DELIMITER //\nCREATE PROCEDURE p() BEGIN SELECT 1; END //\nDELIMITER ;"),
             QStringLiteral("CREATE PROCEDURE p() BEGIN SELECT 1; END ;"));
    QVERIFY(quesail::isReadOnlyPostgresCteQuery("WITH cte AS (SELECT 1) SELECT * FROM cte"));
    QVERIFY(!quesail::isReadOnlyPostgresCteQuery("WITH d AS (DELETE FROM t RETURNING id) SELECT * FROM d"));

    // SQL Server CASE WHEN balanced check & Firebird DECIMAL param preservation
    QVERIFY(quesail::hasBalancedSqlServerCaseBlocks("SELECT CASE WHEN x = 1 THEN 'CASE' ELSE 'END' END -- CASE\nFROM t"));
    QCOMPARE(quesail::formatFirebirdProcedureParamType(16, 2, -2, 12), QStringLiteral("DECIMAL(12, 2)"));

    // Kingbase V8R6 UNION cast & OceanBase DECIMAL scale & DBMS_OUTPUT fallback
    QVERIFY(quesail::buildKingbaseV8R6SchemaObjectsUnionSql("public").contains("::text") &&
            quesail::buildKingbaseV8R6SchemaObjectsUnionSql("public").contains("::boolean"));
    QVERIFY(!quesail::oceanBaseSupportsDbmsOutput("ORA-00904: DBMS_OUTPUT not supported"));
    QVERIFY(!quesail::isOraclePackageBodyEditable("SYS", "CREATE OR REPLACE PACKAGE BODY p AS END;", false));
    QCOMPARE(quesail::formatOceanBaseDecimalPreservingScale("123.450000"), QStringLiteral("123.450000"));
    QVERIFY(quesail::buildOceanBaseDatabaseSizeFallbackSql("app").contains("CDB_OB_TABLET_REPLICAS"));

    // MongoDB insertOne without _id by default & Cassandra canonical UUID
    const QString insOne = quesail::formatMongoDocumentAsInsertOneSnippet(
        "orders", QJsonObject{{"_id", "secret_oid"}, {"total", 10}}, false);
    QVERIFY(insOne.contains("insertOne(") && !insOne.contains("_id"));
    QCOMPARE(quesail::formatCqlUuidCanonicalString(QStringLiteral("0x550E8400E29B41D4A716446655440000")),
             QStringLiteral("550e8400-e29b-41d4-a716-446655440000"));
    QCOMPARE(quesail::normalizeRedisKeySearchPattern("sess:user*"), QStringLiteral("sess:user*"));

    // Timestamp precision, 4 MiB edit ceiling, Pool Key Isolation, TLS Truststore & Redaction
    QCOMPARE(quesail::formatTimestampPreservingPrecision("2026-01-01T12:00:00.12", 6),
             QStringLiteral("2026-01-01 12:00:00.120000"));
    QVERIFY(quesail::isTextCellSafelyEditableWithoutTruncation(512 * 1024));
    QCOMPARE(quesail::formatUtf8JsonValueForInspector(QByteArray("{\"k\":\"中文\"}")).contains("中文"), true);
    QVERIFY(quesail::buildIsolatedConnectionPoolKey("p1", "db", 5432, "u", "app", "fp1") !=
            quesail::buildIsolatedConnectionPoolKey("p2", "db", 5432, "u", "app", "fp2"));
    QVERIFY(!quesail::validateTlsCertificateAndProtocol("verify-ca", "", "TLSv1.2").valid);
    QVERIFY(quesail::validateTlsCertificateAndProtocol("require", "", "TLSv1.0").legacyProtocolWarning);
    const auto redacted = quesail::redactSensitiveFieldsFromJsonObject(
        QJsonObject{{"host", "db"}, {"password", "hunter2"}, {"nested", QJsonObject{{"apiKey", "sk-123"}}}});
    QCOMPARE(redacted.value("password").toString(), QStringLiteral("******"));
    QCOMPARE(redacted.value("nested").toObject().value("apiKey").toString(), QStringLiteral("******"));

    // Shortcuts Ctrl+Enter/Ctrl+F + AltGr reject + AI toggle off
    QVERIFY(quesail::isAllowedCustomActionShortcut("Ctrl+Enter", true, true));
    QVERIFY(quesail::isAllowedCustomActionShortcut("Ctrl+F", true, true));
    QVERIFY(!quesail::isAllowedCustomActionShortcut("Ctrl+Alt+8", true, true));
    QVERIFY(!quesail::ui::shouldDisplayAiUiAffordances(false, true));
}

void WorkbenchRegressionTest::testSprintBTFeatures() {
    // Group 1: SQL Parameters, Script Splitting & Editor Helpers
    {
        const auto params = quesail::extractAllBindParametersForDialog("SELECT * FROM t WHERE id = :id AND org = $1 AND tag = @tag AND x = ?");
        QCOMPARE(params.size(), 4);
        QCOMPARE(quesail::wrapPastedTextToColumnWidth("alpha beta gamma delta epsilon zeta", 12).split('\n').size(), 3);
        QVERIFY(quesail::isClickHouseWithFillReadQuery("SELECT d FROM (SELECT day AS d FROM t ORDER BY day WITH FILL)"));
    }

    // Group 2: DDL & Engine Compatibility
    {
        const QString uqDdl = quesail::appendPostgresUniqueConstraintsToCreateTableDdl(
            "CREATE TABLE \"users\" (\"id\" int, \"email\" text);",
            {{QStringLiteral("uq_users_email"), {QStringLiteral("email")}}});
        QVERIFY(uqDdl.contains("CONSTRAINT \"uq_users_email\" UNIQUE (\"email\")"));
        QCOMPARE(quesail::buildPostgresDropIndexOrConstraintDdl("public", "users", "uq_users_email", true),
                 QStringLiteral("ALTER TABLE \"public\".\"users\" DROP CONSTRAINT \"uq_users_email\";"));
        QVERIFY(quesail::isPgVectorExtensionType("vector(1536)"));
        QVERIFY(quesail::isOracle23cNativeJsonType("JSON"));
        QCOMPARE(quesail::buildOracleJsonColumnDdl("payload", 23), QStringLiteral("\"payload\" JSON"));
        QCOMPARE(quesail::buildOracleJsonColumnDdl("payload", 19, true),
                 QStringLiteral("\"payload\" CLOB CHECK (\"payload\" IS JSON FORMAT JSON STRICT)"));
        QVERIFY(quesail::isClickHouseJsonColumnType("Object('json')"));
        QVERIFY(quesail::clickHouseLowCardinalitySupportsFilterMenu("LowCardinality(String)"));
        QCOMPARE(quesail::buildSqliteReplaceViewStatements("v_active", "SELECT 1").size(), 2);
        QString pathErr;
        QVERIFY(quesail::isValidNewSqliteDatabasePath("/tmp/app.sqlite", &pathErr));
        QCOMPARE(quesail::buildTdengineCloudRestDisplayUrl("cloud.tdengine.net", "iot_db"),
                 QStringLiteral("https://cloud.tdengine.net/rest/sql/iot_db"));
        QCOMPARE(quesail::resolveNacosConfigListApiPath("/nacos", 3), QStringLiteral("/nacos/v3/admin/cs/config/list"));
        QVERIFY(quesail::shouldResetDuckDbConnectionAfterCancel("TransactionContext Error: transaction is aborted"));
        QCOMPARE(quesail::buildSqlServerXmlSafeSelectExpr("doc", "XML"),
                 QStringLiteral("CAST([doc] AS NVARCHAR(MAX)) AS [doc]"));
    }

    // Group 3: Data Edit, Filter, Grid & History
    {
        const auto updates = quesail::buildBulkCellUpdateStatements(
            quesail::DatabaseKind::PostgreSQL, "\"public\".\"items\"",
            {{"\"id\" = 1", "name", "'A'"}, {"\"id\" = 1", "qty", "5"}, {"\"id\" = 2", "name", "'B'"}});
        QCOMPARE(updates.size(), 2);
        QCOMPARE(quesail::resolveEditableRowKeyColumns(quesail::DatabaseKind::PostgreSQL, {"id"}, {}, {"ctid", "name"}),
                 QStringList{QStringLiteral("ctid")});
        QCOMPARE(quesail::buildDateBetweenFilterSql(quesail::DatabaseKind::PostgreSQL, "created_at", "2026-01-01", "2026-01-31", true),
                 QStringLiteral("\"created_at\" BETWEEN '2026-01-01' AND '2026-01-31 23:59:59.999999'"));
        QCOMPARE(quesail::buildCleanFullTextSearchWhereClause("body @@ 'hello'", "status = 'archived'", false),
                 QStringLiteral("body @@ 'hello'"));
        QCOMPARE(quesail::trimRecentFiltersHistory({"a=1", "a=1", "b=2", "c=3"}, 2).size(), 2);
        QCOMPARE(quesail::buildQuotedFetchLimitedSelectSql(quesail::DatabaseKind::PostgreSQL, "my-schema", "my table", 25),
                 QStringLiteral("SELECT * FROM \"my-schema\".\"my table\" LIMIT 25;"));
        QCOMPARE(quesail::formatArrayCellWithLengthBadge({"x", "y", "z"}), QStringLiteral("[3] [x, y, z]"));
        QCOMPARE(quesail::formatConsistentGeometryPreview(QByteArray(), "POINT(10 20)"), QStringLiteral("POINT(10 20)"));
    }

    // Group 4: Export, Import, GeoJSON, MongoDB CSV & Backup
    {
        const auto fc = quesail::exportRowsAsGeoJsonFeatureCollection(
            {"id", "geom"}, {{"1", "POINT(120.5 31.2)"}}, 1);
        QCOMPARE(fc.value("type").toString(), QStringLiteral("FeatureCollection"));
        QCOMPARE(quesail::exportRowsAsJsonArray({"id"}, {{"7"}}).size(), 1);
        QCOMPARE(quesail::formatColumnAsSqlInList({"a", "O'Reilly"}, true), QStringLiteral("('a', 'O''Reilly')"));
        quesail::CopyAsParameters cp{",", '"', "NULL", "\n", true};
        QVERIFY(quesail::formatRowsWithCopyAsParameters({"a", "b"}, {{"1", "hello, world"}}, cp).contains("\"hello, world\""));
        QCOMPARE(quesail::buildSafeOverwriteStagingPath("/tmp/metrics.csv"), QStringLiteral("/tmp/.metrics.csv.quesail.tmp"));
        const auto docs = quesail::parseCsvToMongoDocuments("name,age,active\nAda,30,true\n", true);
        QCOMPARE(docs.size(), 1);
        QCOMPARE(docs.at(0).toObject().value("age").toInt(), 30);
        QVERIFY(docs.at(0).toObject().value("active").toBool());
        QCOMPARE(quesail::normalizeBackupFileExtensions({"SQL", ".dump", "sql"}),
                 QStringList({QStringLiteral(".sql"), QStringLiteral(".dump")}));
        QVERIFY(quesail::validateLocalDumpOutputPath("/tmp/backup.sql"));
        QCOMPARE(quesail::validateCsvImportRowWidths("a,b\n1,2\n3\n").size(), 1);
    }

    // Group 5: SSH, AWS SSM/Profiles & Connection Sorting
    {
        const auto ssmArgs = quesail::buildAwsSsmPortForwardCommandArgs("i-0123", "10.0.0.5", 5432, 15432, "prod", "us-east-1");
        QVERIFY(ssmArgs.contains("AWS-StartPortForwardingSessionToRemoteHost"));
        QCOMPARE(quesail::resolveSshConfigHostnameAlias("Host prod-bastion\n  HostName 10.20.30.40\n", "prod-bastion"),
                 QStringLiteral("10.20.30.40"));
        QCOMPARE(quesail::resolveSshTunnelLocalEndpointHost("localhost", true), QStringLiteral("localhost"));
        QCOMPARE(quesail::resolveSshTunnelLocalEndpointHost("localhost", false), QStringLiteral("127.0.0.1"));
        QVERIFY(quesail::sshPrivateKeyRequiresPassphrasePrompt("-----BEGIN ENCRYPTED PRIVATE KEY-----"));
        QCOMPARE(quesail::resolveEffectiveSshUsername("", "cfguser", "sysuser"), QStringLiteral("cfguser"));
        QCOMPARE(quesail::formatWallixBastionSshUsername("oracle", "db01", "ops"), QStringLiteral("oracle@db01:SSH:ops"));
        const auto cli = quesail::parseCliSshTunnelFlags({"--ssh-host", "jump.internal", "--ssh-port", "2222", "--ssh-pass", "s3cr3t"});
        QCOMPARE(cli.sshHost, QStringLiteral("jump.internal"));
        QCOMPARE(cli.sshPort, 2222);
        QVERIFY(cli.passwordFlagRedacted);
        QVERIFY(quesail::clickHouseRequiresExternalBrowserAuth("ExternalBrowser"));

        quesail::ConnectionProfile p1, p2;
        p1.name = QStringLiteral("Zeta");
        p2.name = QStringLiteral("Alpha");
        const auto sorted = quesail::sortSavedConnectionsByName({p1, p2}, true, false);
        QCOMPARE(sorted.first().name, QStringLiteral("Alpha"));
    }

    // Group 6: Desktop Grid, Tabs & Settings UX
    {
        QCOMPARE(quesail::ui::preserveTableColumnOrderForFilterDialog({"id", "email", "created_at"}, {"created_at", "id"}),
                 QStringList({QStringLiteral("id"), QStringLiteral("created_at")}));
        QCOMPARE(quesail::ui::alignFilterDialogSortArrow(Qt::DescendingOrder), Qt::DescendingOrder);
        QVERIFY(quesail::ui::shouldApplyFilterDialogOnKey(Qt::Key_Return, Qt::NoModifier));
        QCOMPARE(quesail::ui::recommendedFilterDebounceMs(50000), 300);
        const auto pageState = quesail::ui::computeGridPaginationState(250, 2, 100);
        QCOMPARE(pageState.totalPages, 3);
        QCOMPARE(pageState.offset, 100);
        QVERIFY(pageState.hasPrev && pageState.hasNext);
        QVERIFY(quesail::ui::shouldAutoOpenEnumComboOnFocus(true, true));
        QCOMPARE(quesail::ui::parseTabularClipboardTextForNewRows("a\tb\n1\t2\n").size(), 2);
        QVERIFY(quesail::ui::shouldShowTabBarQuickActionButtons(2));
        QCOMPARE(quesail::ui::resolvePasteTargetTabId("detached-tab", "main-tab"), QStringLiteral("detached-tab"));
    }
}

void WorkbenchRegressionTest::testSprintBTBugFixesAndRegressions() {
    // Bind parameters ignore ::cast, strings & comments; Snowflake trailing comments after ';' stripped
    {
        const auto params = quesail::extractAllBindParametersForDialog(
            "SELECT ':ignored'::text, col FROM t -- :commented\nWHERE id = :user_id AND flag := 1 /* :block */");
        QCOMPARE(params.size(), 1);
        QCOMPARE(params.at(0).name, QStringLiteral("user_id"));

        QCOMPARE(quesail::stripTrailingCommentsAfterSemicolon("SELECT 1;\n-- trailing comment"),
                 QStringLiteral("SELECT 1;"));
        QCOMPARE(quesail::splitSqlScriptByBlankLines("SELECT 1;\n\nSELECT 2;").size(), 2);
    }

    // PG vs MySQL DROP FK, PG UNIQUE NULLS NOT DISTINCT, MariaDB <10.2.5 GENERATION_EXPRESSION omit
    {
        QVERIFY(quesail::buildDropForeignKeyDdl(quesail::DatabaseKind::PostgreSQL, "public", "orders", "fk_user")
                    .contains("DROP CONSTRAINT"));
        QVERIFY(quesail::buildPostgresUniqueNullsDistinctClause("uq_code", {"code"}, true)
                    .contains("NULLS NOT DISTINCT"));
        QVERIFY(!quesail::buildMariaDbVersionAwareColumnsCatalogSql("app", "orders", 10, 1, 48)
                     .contains(", GENERATION_EXPRESSION,"));
    }

    // ClickHouse IP leading slash strip, numeric array unquoted, nested array
    {
        QCOMPARE(quesail::stripClickHouseIpLeadingSlash("/10.0.0.1"), QStringLiteral("10.0.0.1"));
        QCOMPARE(quesail::formatClickHouseNumericArrayLiteral({"10", "20", "30"}), QStringLiteral("[10, 20, 30]"));
        QCOMPARE(quesail::formatClickHouseNestedStringArrayDisplay({{"a", "b"}, {"c"}}),
                 QStringLiteral("[['a', 'b'], ['c']]"));
    }

    // Data Edit & Grid: MSSQL BIT literal, locale-independent hex PK, parenthesized filter, NUMERIC(18,0), BIGSERIAL sort, history duration, Redis unicode
    {
        QCOMPARE(quesail::formatSqlServerBitLiteral(true), QStringLiteral("1"));
        QCOMPARE(quesail::formatSqlServerBitLiteral("false"), QStringLiteral("0"));
        QCOMPARE(quesail::formatLocaleIndependentBinaryPkLiteral(quesail::DatabaseKind::Oracle, QByteArray("\x0A\x1B", 2)),
                 QStringLiteral("HEXTORAW('0A1B')"));
        QCOMPARE(quesail::appendParenthesizedResultSetFilter("a = 1 OR b = 2", "c = 3"),
                 QStringLiteral("(a = 1 OR b = 2) AND (c = 3)"));
        QCOMPARE(quesail::formatExactNumericGridValue(QStringLiteral("123456789012345678")),
                 QStringLiteral("123456789012345678"));
        QVERIFY(quesail::compareAdaptiveOrderValues(QStringLiteral("9"), QStringLiteral("10"), QStringLiteral("bigserial")) < 0);

        quesail::QueryHistoryEntry e1, e2;
        e1.id = 1; e1.durationMs = 50;
        e2.id = 2; e2.durationMs = 500;
        QCOMPARE(quesail::sortQueryHistoryByDuration({e1, e2}, true).first().id, 2);
        QCOMPARE(quesail::unescapeJsonUnicodeEscapesToUtf8(QStringLiteral("{\"city\":\"\\u4e0a\\u6d77\"}")),
                 QStringLiteral("{\"city\":\"上海\"}"));
    }

    // XLSX binary hex, strict UTF-8 fallback, AWS profile names without secrets, verify-full SSL, >5 schema rules, preference "whitespace" -> "Grid"
    {
        QCOMPARE(quesail::formatBinaryCellForXlsxExport(QByteArray("\xDE\xAD", 2)), QStringLiteral("0xDEAD"));
        bool fallback = false;
        QCOMPARE(quesail::decodeSpreadsheetImportTextSafely("\xEF\xBB\xBF中文", &fallback), QStringLiteral("中文"));
        QVERIFY(!fallback);

        const QString awsIni = "[default]\naws_access_key_id = AKIAEXAMPLE\n[profile analytics-ro]\nregion = us-west-2\n";
        QCOMPARE(quesail::parseAwsCredentialsProfileNames(awsIni),
                 QStringList({QStringLiteral("default"), QStringLiteral("analytics-ro")}));
        QVERIFY(quesail::expandSshProxyCommandTokens("nc -X connect %h %p", "bad;host", 22).isEmpty());
        QCOMPARE(quesail::expandSshProxyCommandTokens("nc -X connect %h %p", "db.internal", 22),
                 QStringList({QStringLiteral("nc"), QStringLiteral("-X"), QStringLiteral("connect"),
                              QStringLiteral("db.internal"), QStringLiteral("22")}));
        QCOMPARE(quesail::normalizeServerImportSslMode("verify-full"), QStringLiteral("verify-full"));

        QStringList rules;
        for (int i = 0; i < 8; ++i)
            rules = quesail::addSchemaIncludeFilterRule(rules, QStringLiteral("schema_%1").arg(i));
        QCOMPARE(rules.size(), 8);

        const auto hits = filterPreferenceEntries(buildBuiltinPreferenceSearchCatalog(), QStringLiteral("whitespace"));
        QVERIFY(!hits.isEmpty());
        QCOMPARE(hits.first().section, QStringLiteral("Grid"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ApplicationSettings s;
        s.jsonViewerWordWrap = false;
        s.compactDataGridHeader = true;
        saveApplicationSettings(dir.filePath("prefs.json"), s);
        const auto reloaded = loadApplicationSettings(dir.filePath("prefs.json"));
        QVERIFY(!reloaded.jsonViewerWordWrap && reloaded.compactDataGridHeader);
    }
}

void WorkbenchRegressionTest::testSprintBUFeatures() {
    // Group 1: AI Profiles (Ollama, Azure OpenAI, Responses API, Text-to-SQL)
    {
        QCOMPARE(quesail::normalizeOllamaOrCompatibleChatUrl("localhost:11434"),
                 QStringLiteral("http://localhost:11434/v1/chat/completions"));
        QCOMPARE(quesail::buildAzureOpenAiChatCompletionsUrl("https://myorg.openai.azure.com", "gpt4o-dep"),
                 QStringLiteral("https://myorg.openai.azure.com/openai/deployments/gpt4o-dep/chat/completions?api-version=2024-06-01"));
        const auto respReq = quesail::buildOpenAiResponsesApiRequest("gpt-5", "list users", "Be concise");
        QCOMPARE(respReq.value("model").toString(), QStringLiteral("gpt-5"));
        const QString prompt = quesail::buildTextToSqlPromptEnvelope(quesail::DatabaseKind::PostgreSQL, {"users(id, email)"}, "top 5");
        QVERIFY(prompt.contains("users(id, email)") && prompt.contains("top 5"));
        QVERIFY(quesail::diagnoseAiEndpointHttpError(404, "http://localhost:11434/chat", "not found").contains("404"));
    }

    // Group 2: MCP Server Tools & Scope
    {
        const auto schema = quesail::ensureMcpToolDefinitionCompatibility(QJsonObject{{"name", "query"}}, true);
        QCOMPARE(schema.value("resultType").toString(), QStringLiteral("json"));
        QVERIFY(schema.contains("inputSchema"));
        const auto env = quesail::buildMcpToolStructuredEnvelope("list_tables", QJsonArray{QStringLiteral("users")}, false);
        QCOMPARE(env.value("structuredContent").toObject().value("tool").toString(), QStringLiteral("list_tables"));
        QCOMPARE(quesail::clampMcpQueryMaxRows(0, 200, 5000), 200);
        QCOMPARE(quesail::clampMcpQueryMaxRows(99999, 200, 5000), 5000);
        QCOMPARE(quesail::resolveMcpTargetConnectionId("Analytics DB", {{"id-1", "Main DB"}, {"id-2", "Analytics DB"}}),
                 QStringLiteral("id-2"));
    }

    // Group 3: DDL, Indexes & Multi-Engine Compatibility
    {
        QCOMPARE(quesail::buildSqlServerAlterColumnDdl("dbo", "users", "bio", "NVARCHAR(500)", true),
                 QStringLiteral("ALTER TABLE [dbo].[users] ALTER COLUMN [bio] NVARCHAR(500) NULL;"));
        QVERIFY(quesail::buildCompositeIndexCreateDdl(quesail::DatabaseKind::PostgreSQL, "public", "events",
                                                      "ix_events_tags", {"tags"}, false, "gin").contains("USING gin"));
        QCOMPARE(quesail::extractSqliteCheckConstraintsFromDdl("CREATE TABLE t(age INT, CHECK (age >= 0), CHECK (age < 150));").size(), 2);
        QVERIFY(quesail::buildTableIndexSizesCatalogSql(quesail::DatabaseKind::PostgreSQL, "public", "orders").contains("pg_relation_size"));
        QVERIFY(quesail::buildObjectCommentDdl(quesail::DatabaseKind::PostgreSQL, "TABLE", "public", "orders", "Orders")
                    .contains("COMMENT ON TABLE \"public\".\"orders\" IS 'Orders';"));
        QCOMPARE(quesail::qualifySqlServerIndexTargetTable("", "orders"), QStringLiteral("[dbo].[orders]"));
        QCOMPARE(quesail::applyDuckDbDefaultDataViewLimit("SELECT * FROM events;", 500),
                 QStringLiteral("SELECT * FROM events LIMIT 500;"));
        QCOMPARE(quesail::buildFirebirdAlterColumnTypeDdl("orders", "note", "VARCHAR(512)"),
                 QStringLiteral("ALTER TABLE \"orders\" ALTER COLUMN \"note\" TYPE VARCHAR(512);"));
        QCOMPARE(quesail::buildMysqlAccountLockDdl("temp_user", "localhost", true),
                 QStringLiteral("ALTER USER 'temp_user'@'localhost' ACCOUNT LOCK;"));
    }

    // Group 4: Connection URLs, Cloud SQL, Kerberos, Join Builder, Dependencies & Monitor
    {
        const auto gss = quesail::buildPostgresKerberosGssOptions("require", "postgres");
        QCOMPARE(gss.size(), 2);
        QCOMPARE(quesail::buildVisualJoinClauseSql(quesail::DatabaseKind::SQLServer, "INNER", "[dbo].[orders]", "o", "o.uid = u.id", "HASH"),
                 QStringLiteral("INNER HASH JOIN [dbo].[orders] o ON o.uid = u.id"));
        QCOMPARE(quesail::formatHumanReadableDependencyKind("S0"), QStringLiteral("Sequence"));
        QCOMPARE(quesail::formatHumanReadableDependencyKind("y"), QStringLiteral("Synonym"));
        QCOMPARE(quesail::formatRunningQueryElapsedTime(450), QStringLiteral("450 ms"));
        QCOMPARE(quesail::formatRunningQueryElapsedTime(3665000), QStringLiteral("1h 01m 05s"));
        QVERIFY(quesail::buildSafeSessionProcessListSql(quesail::DatabaseKind::PostgreSQL).contains("pg_stat_activity"));
        quesail::Cancellation cancel = std::make_shared<std::atomic_bool>(true);
        QVERIFY(quesail::shouldAbortSessionManagerRefresh(cancel));
    }

    // Group 5: Data Editor, Snippets & Navigator
    {
        QCOMPARE(quesail::buildSetNullColumnAssignmentSql(quesail::DatabaseKind::PostgreSQL, "deleted_at", true),
                 QStringLiteral("\"deleted_at\" = NULL"));
        QCOMPARE(quesail::buildSetNullColumnAssignmentSql(quesail::DatabaseKind::PostgreSQL, "id", false), QString());
        QCOMPARE(quesail::previewSerializedValueText(QByteArray("a:1:{s:1:\"k\";i:42;}")).left(16),
                 QStringLiteral("[PHP Serialized]"));
        quesail::QuerySnippetLibrary lib;
        quesail::QuerySnippet s1{"s1", "", "", "", "top_users", "", "SELECT 1;"};
        QVERIFY(quesail::upsertQuerySnippetInPlace(lib, s1));
        s1.sql = QStringLiteral("SELECT 2;");
        QVERIFY(quesail::upsertQuerySnippetInPlace(lib, s1));
        QCOMPARE(lib.snippets.size(), 1);
        QCOMPARE(lib.snippets.at(0).sql, QStringLiteral("SELECT 2;"));
        QCOMPARE(quesail::insertCatalogNodeIntoSortedList({"alpha", "zeta"}, "Beta", true),
                 QStringList({QStringLiteral("alpha"), QStringLiteral("Beta"), QStringLiteral("zeta")}));
        QVERIFY(!quesail::findNavigatorNodeIndexSafe({"public.a", "public.b"}, "public.missing").has_value());
    }

    // Group 6: Desktop Grid, Tabs & Settings
    {
        QCOMPARE(quesail::ui::normalizeCustomWorkspaceTabTitle("Analytics\nTab", "Fallback", 32),
                 QStringLiteral("AnalyticsTab"));
        QCOMPARE(quesail::ui::formatStickyDatabaseHeaderLabel("ProdPG", "app", "analytics"),
                 QStringLiteral("ProdPG / app / analytics"));
        const quesail::TableOverviewSortState sortSt{2, Qt::DescendingOrder};
        QCOMPARE(quesail::preserveTableOverviewSortOnRefresh(sortSt).sortColumn, 2);
    }
}

void WorkbenchRegressionTest::testSprintBUBugFixesAndRegressions() {
    // AI stream "Thinking..." never overwrites generated SQL; Responses API output_text extracted cleanly
    {
        QCOMPARE(quesail::mergeAiStreamChunkPreservingAnswer("SELECT * FROM users;", "Thinking..."),
                 QStringLiteral("SELECT * FROM users;"));
        QCOMPARE(quesail::mergeAiStreamChunkPreservingAnswer("SELECT 1", "Rest AI Error"),
                 QStringLiteral("SELECT 1"));
        QJsonObject respRoot;
        respRoot.insert("output", QJsonArray{QJsonObject{{"content", QJsonArray{QJsonObject{{"text", "SELECT 42;"}}}}}});
        QCOMPARE(quesail::extractOpenAiResponsesOutputText(respRoot), QStringLiteral("SELECT 42;"));
    }

    // MCP CTE reference is NOT falsely flagged as cross-DB; silent mode NEVER bypasses unsafe approval; passwordless check explicit
    {
        QString offending;
        QVERIFY(quesail::validateMcpQueryDatabaseScope(
            "WITH cte_orders AS (SELECT id FROM analytics.public.orders) SELECT cte_orders.id FROM cte_orders",
            "analytics", &offending));
        QVERIFY(!quesail::validateMcpQueryDatabaseScope("SELECT * FROM other_db.public.secrets", "analytics", &offending));
        QCOMPARE(offending, QStringLiteral("other_db"));
        QVERIFY(quesail::mcpSilentModeMustStillRequireApproval(true, true, "DROP TABLE users"));
        QVERIFY(quesail::isStrictlyReadOnlyMcpQueryToolCall("WITH t AS (SELECT 1) SELECT * FROM t;"));
        QVERIFY(!quesail::evaluateMcpConnectionAuthReadiness(quesail::DatabaseKind::MySQL, quesail::CredentialSource::SystemStore, false).ready);
        QVERIFY(quesail::evaluateMcpConnectionAuthReadiness(quesail::DatabaseKind::MySQL, quesail::CredentialSource::Passwordless, false).ready);
    }

    // Cross-schema CREATE TABLE rewrite, PG MERGE SET RHS-only alias, SQL Server BEGIN/END with nested CASE, Oracle RAW16 & SDE wrap
    {
        QCOMPARE(quesail::rewriteCreateTableDdlTargetSchema("CREATE TABLE [src_schema].[users] ([id] INT);", "tgt_schema", quesail::DatabaseKind::SQLServer),
                 QStringLiteral("CREATE TABLE [tgt_schema].[users] ([id] INT);"));
        const QString mergeSql = quesail::buildPostgresMergeIntoSql(
            "public.users", "t", "SELECT id, name FROM staging", "s", "t.id = s.id", {"t.name = s.name"});
        QVERIFY(mergeSql.contains("UPDATE SET name = s.name"));
        QVERIFY(!mergeSql.contains("SET t.name"));
        const QString tsqlBlock = "BEGIN IF 1=1 SELECT CASE WHEN x=1 THEN 1 ELSE 2 END; SELECT 99; END";
        QCOMPARE(quesail::findSqlServerBeginEndBlockEndOffset(tsqlBlock, 0), tsqlBlock.size());
        QVERIFY(quesail::hasCompletePostgresDollarQuotedBlock("DO $$ BEGIN RAISE NOTICE 'ok'; END $$;"));
        QCOMPARE(quesail::formatOracleRaw16Global(QByteArray::fromHex("00112233445566778899AABBCCDDEEFF"), true, false),
                 QStringLiteral("00112233-4455-6677-8899-aabbccddeeff"));
        QCOMPARE(quesail::buildOracleSafeSpatialColumnExpr("shape", "SDE.ST_GEOMETRY"),
                 QStringLiteral("SDE.ST_ASTEXT(\"shape\") AS \"shape\""));
        QCOMPARE(quesail::formatOracleDateTimeCopyLiteral("2026-05-01 12:30:00", false),
                 QStringLiteral("TO_DATE('2026-05-01 12:30:00', 'YYYY-MM-DD HH24:MI:SS')"));
    }

    // PG # password percent-encoding, MySQL socket URI, Cloud SQL instance target, SQL Server reserved [top] quoting
    {
        QVERIFY(!quesail::encodePostgresConnStringComponent("pass#word@1").contains('#'));
        const auto sock = quesail::parseMysqlSocketUri("mysql://root@localhost/app?socket=/var/run/mysqld/mysqld.sock");
        QVERIFY(sock.valid && sock.database == QStringLiteral("app"));
        QCOMPARE(sock.socketPath, QStringLiteral("/var/run/mysqld/mysqld.sock"));
        const auto csql = quesail::normalizeCloudSqlPostgresTarget("my-proj:us-central1:pg-main", 5432);
        QVERIFY(csql.valid && csql.isInstanceConnectionName && csql.instance == QStringLiteral("pg-main"));
        QCOMPARE(quesail::quoteSqlServerIdentifierAlways("top"), QStringLiteral("[top]"));
        QVERIFY(!quesail::diagnoseDockerPostgresConnectionError("connection refused", "localhost", 5432).isEmpty());
    }

    // Wide BIT(16) without 8-bit truncation, CASE WHEN partial row editability, PostGIS transform, toggle comments, UTF-8 BOM recovery
    {
        QCOMPARE(quesail::formatWideBitColumnValue(QByteArray("\x01\xFF", 2), 16),
                 QStringLiteral("b'0000000111111111'"));
        QCOMPARE(quesail::resolveUpdatableColumnsForQueryResult({"id", "name", "tier_label"}, {"id", "name"}, {QStringLiteral("tier_label")}),
                 QStringList({QStringLiteral("id"), QStringLiteral("name")}));
        QCOMPARE(quesail::buildPostGisTransformToWgs84Expr("geom", 32188),
                 QStringLiteral("ST_AsGeoJSON(ST_Transform(ST_SetSRID(\"geom\", 32188), 4326)) AS \"geom\""));
        QCOMPARE(quesail::toggleSqlLineComments("SELECT 1;\nSELECT 2;", true),
                 QStringLiteral("-- SELECT 1;\n-- SELECT 2;"));
        bool bom = false;
        QCOMPARE(quesail::decodeSavedSqlScriptSafely("\xEF\xBB\xBFSELECT '中文';\r\n", &bom),
                 QStringLiteral("SELECT '中文';\n"));
        QVERIFY(bom);
    }

    // Shift+Wheel horizontal scroll, HiDPI header height, projection order preserve & Sprint BU settings persistence
    {
        QCOMPARE(quesail::ui::resolveHorizontalWheelDelta(0, -120, Qt::ShiftModifier), -120);
        QVERIFY(quesail::ui::computeScaledGridHeaderHeightPx(14, 2.0, 1) >= 28);
        QCOMPARE(quesail::ui::preserveResultColumnDisplayOrder({"b", "a"}, {"a", "b", "c"}),
                 QStringList({QStringLiteral("b"), QStringLiteral("a"), QStringLiteral("c")}));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ApplicationSettings s;
        s.detachResultsIntoSeparateWindow = true;
        s.alternatingPropertiesRowColors = false;
        s.sqlLineCommentInsertSpace = false;
        s.persistCustomKeymapAcrossSessions = false;
        saveApplicationSettings(dir.filePath("bu.json"), s);
        const auto r = loadApplicationSettings(dir.filePath("bu.json"));
        QVERIFY(r.detachResultsIntoSeparateWindow);
        QVERIFY(!r.alternatingPropertiesRowColors && !r.sqlLineCommentInsertSpace && !r.persistCustomKeymapAcrossSessions);
    }
}

void WorkbenchRegressionTest::testSprintBVFeatures() {
    // Group 1: PG17 MAINTAIN, PG default privileges FOR ROLE, MySQL object privileges, Oracle ANALYZE/Triggers/User, CockroachDB STORING
    {
        const QString pg17Grant = quesail::formatPostgresTablePrivilegeGrantDdl(
            "public", "orders", "maint_role", {"SELECT", "MAINTAIN"}, 17, false);
        QVERIFY(pg17Grant.contains("MAINTAIN") && pg17Grant.contains("\"public\".\"orders\""));
        const QString pg16Grant = quesail::formatPostgresTablePrivilegeGrantDdl(
            "public", "orders", "maint_role", {"SELECT", "MAINTAIN"}, 16, false);
        QVERIFY(!pg16Grant.contains("MAINTAIN") && pg16Grant.contains("SELECT"));

        const QString defPriv = quesail::formatPostgresDefaultPrivilegesDdl(
            "app_owner", "analytics", "TABLES", {"SELECT", "INSERT"}, "bi_reader");
        QVERIFY(defPriv.contains("FOR ROLE \"app_owner\"") && defPriv.contains("IN SCHEMA \"analytics\""));

        QVERIFY(quesail::buildMySqlObjectPrivilegesQuery("shop", "orders").contains("COLUMN_PRIVILEGES"));

        QVERIFY(quesail::buildOracleAnalyzeObjectSql("hr", "employees", false, true, 10)
                    .contains("DBMS_STATS.GATHER_TABLE_STATS"));
        QVERIFY(quesail::buildOracleTriggersMetadataSql("hr", "employees").contains("ALL_TRIGGERS"));
        QVERIFY(quesail::formatOracleTriggerCreateDdl(
                    "hr", "trg_audit", "\"HR\".\"TRG_AUDIT\" BEFORE INSERT ON \"HR\".\"EMPLOYEES\"",
                    "NEW.ID IS NULL", "BEGIN NULL; END;")
                    .contains("CREATE OR REPLACE TRIGGER"));

        quesail::OracleUserAlterSpec uSpec;
        uSpec.username = "app_user";
        uSpec.defaultTablespace = "USERS";
        uSpec.quotaTablespace = "USERS";
        uSpec.quotaSpec = "UNLIMITED";
        uSpec.changeAccountLock = true;
        uSpec.lockAccount = false;
        const QString alterUserSql = quesail::buildOracleAlterUserPreviewSql(uSpec);
        QVERIFY(alterUserSql.contains("ALTER USER \"app_user\"") && alterUserSql.contains("QUOTA UNLIMITED ON \"USERS\""));

        const auto crdbIdx = quesail::parseCockroachIndexStoringClause(
            "CREATE UNIQUE INDEX idx_orders_cust ON orders (customer_id) STORING (total_cents, status) WHERE deleted_at IS NULL;");
        QVERIFY(crdbIdx.unique && crdbIdx.storingColumns == QStringList({"total_cents", "status"}));
        QVERIFY(quesail::formatCockroachCreateIndexSql("orders", crdbIdx).contains("STORING (\"total_cents\", \"status\")"));
    }

    // Group 2: China DBs & Enterprise RDBMS
    {
        QVERIFY(quesail::isDamengLegacyV6Version("DM Database Server 6.02"));
        QVERIFY(quesail::buildDamengVersionAwareTablesSql("SYSDBA", "DM6").contains("SYSOBJECTS"));
        QVERIFY(quesail::buildDamengAccessibleSchemasSql().contains("TYPE$ = 'SCH'"));
        QVERIFY(quesail::buildDamengFastTableDdlFromColumns(
                    "OA", "USERS", {{"ID", "BIGINT"}, {"NAME", "VARCHAR(64)"}}, {"ID"})
                    .contains("PRIMARY KEY (\"ID\")"));
        QVERIFY(quesail::didDamengNativeExportSucceed(0, "成功终止导出，没有出现警告。", ""));

        QVERIFY(quesail::buildGaussDbMultiNodeJdbcParams(
                    {"10.0.0.1:26000", "10.0.0.2:26000"}, "appdb", true)
                    .contains("compatibleMode=M"));
        QVERIFY(quesail::buildHanaSortedTriggersSql("SAPABAP1").contains("ORDER BY TRIGGER_NAME ASC"));

        const auto fbEmbedded = quesail::buildFirebirdConnectionDsn(true, "", 0, "/var/data/app.fdb");
        QVERIFY(fbEmbedded.embedded && fbEmbedded.formattedDsn == QStringLiteral("/var/data/app.fdb"));
        const auto fbWinExt = quesail::buildFirebirdConnectionDsn(false, "10.0.0.5", 3050, "C:\\fb\\prod.fdb");
        QCOMPARE(fbWinExt.formattedDsn, QStringLiteral("10.0.0.5/3050:C:\\fb\\prod.fdb"));
    }

    // Group 3: Redis, MongoDB, Kafka, RabbitMQ, NATS, Nacos/Consul, ZooKeeper, TDengine, Doris, Trino, Ping, AWS SSO, SSH
    {
        const auto rPlan = quesail::planRedisHierarchicalScan("session", ":", 2);
        QVERIFY(rPlan.shouldLoadChildren && rPlan.matchPattern == QStringLiteral("session:*"));
        const auto hStep = quesail::buildRedisHScanNextStep("h:users", "42", "u_*", 100);
        QVERIFY(hStep.hasMore && hStep.commandArgs.contains("HSCAN"));
        QVERIFY(quesail::planRedisFuzzySearchScanStep("token", "17", 10, 500).shouldContinue);
        const auto rEp = quesail::resolveRedisEffectiveEndpoint("10.1.0.5", 6379, true, "127.0.0.1", 55123);
        QCOMPARE(rEp.second, 55123);
        QVERIFY(quesail::formatPortableRedisRestoreScript({{"k1", "v1\nline2"}}).contains("SET \"k1\""));

        QByteArray legacyUuidBytes = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        QCOMPARE(quesail::formatMongoLegacyUuidBinarySubtype3(legacyUuidBytes),
                 QStringLiteral("33221100-5544-7766-8899-aabbccddeeff"));
        const auto mUri = quesail::parseDetailedMongoConnectionUri(
            "mongodb://db1.internal:27017,db2.internal:27017/orders?replicaSet=rs0&authSource=admin&tls=true");
        QVERIFY(mUri.valid && mUri.hosts.size() == 2 && mUri.replicaSet == QStringLiteral("rs0") && mUri.tls);
        const auto projected = quesail::projectMongoDocumentFieldsForExport(
            {QJsonObject{{"_id", "1"}, {"name", "Alice"}, {"secret", "hide"}}}, {"_id", "name"});
        QVERIFY(projected.size() == 1 && projected.first().contains("name") && !projected.first().contains("secret"));
        QVERIFY(quesail::mongoCompatibilityProfileForVersion(4, 0).legacyWireMode);

        const auto msk = quesail::buildKafkaAwsMskIamConfig("us-east-1", "prod-profile");
        QVERIFY(msk.valid && msk.saslMechanism == QStringLiteral("AWS_MSK_IAM"));
        const QJsonArray groupsJson{QJsonObject{
            {"groupId", "cg-orders"}, {"members", 3},
            {"topics", QJsonArray{QJsonObject{{"topic", "orders.v1"}, {"lag", 42}}}}
        }};
        const auto cgSummary = quesail::aggregateKafkaTopicConsumerGroups(groupsJson, "orders.v1");
        QVERIFY(cgSummary.size() == 1 && cgSummary.first().totalLag == 42);
        QCOMPARE(quesail::clampKafkaBootstrapTimeoutMs(100), 3000);

        quesail::RabbitMqAmqpProperties amqp;
        amqp.contentType = "application/json";
        amqp.deliveryMode = 2;
        amqp.expirationMs = "60000";
        const auto amqpBack = quesail::parseRabbitMqAmqpProperties(quesail::serializeRabbitMqAmqpProperties(amqp));
        QCOMPARE(amqpBack.contentType, QStringLiteral("application/json"));
        QCOMPARE(amqpBack.deliveryMode, 2);

        quesail::NatsPublishSpec natsSpec;
        natsSpec.subject = "orders.created";
        natsSpec.payload = QByteArray("{\"id\":1}");
        natsSpec.headers = {{"Nats-Msg-Id", "msg-1"}};
        QVERIFY(quesail::formatNatsProtocolCommand(natsSpec).startsWith("HPUB orders.created "));

        QJsonValue structured;
        QVERIFY(quesail::extractStructuredJsonPayload("Result: {\"ok\":true}", &structured));
        QVERIFY(structured.isObject() && structured.toObject().value("ok").toBool());
        QVERIFY(quesail::extractConsulStructuredJsonPayload("[\"node1\"]", &structured) && structured.isArray());

        const auto zkTune = quesail::normalizeZooKeeperConnectionTuning(2000, 1000, true);
        QVERIFY(zkTune.sessionTimeoutMs >= 4000 && zkTune.lazyLoadChildren);

        const auto td2 = quesail::resolveTdengineRestEndpointCompat("2.6.0.18", "metrics");
        QVERIFY(td2.isLegacyV2 && !td2.requiresDatabaseInUrl);
        QVERIFY(quesail::olapMysqlCompatProfile(quesail::DatabaseKind::StarRocks, "2.5.4").legacyHandshake);
        QVERIFY(quesail::buildDorisUsersAndGrantsCatalogSql().contains("GRANTS"));
        QCOMPARE(quesail::formatDorisExternalCatalogTableRef("iceberg_ctl", "dw", "events"),
                 QStringLiteral("`iceberg_ctl`.`dw`.`events`"));
        QCOMPARE(quesail::parseDorisMultiColumnUniqueKey("CREATE TABLE t (a INT, b INT) UNIQUE KEY(`a`, `b`);"),
                 QStringList({"a", "b"}));

        QCOMPARE(quesail::buildTrinoUseCatalogSchemaSql("hive", "analytics"),
                 QStringLiteral("USE \"hive\".\"analytics\";"));
        QCOMPARE(quesail::keepAlivePingQueryForKind(quesail::DatabaseKind::Oracle), QStringLiteral("SELECT 1 FROM DUAL"));
        QVERIFY(quesail::evaluateAwsSsoGetRoleCredentialsResult(0, "request timed out", 2000).timedOut);

        const auto keyCheck = quesail::validateSshPrivateKeyContent(
            "-----BEGIN OPENSSH PRIVATE KEY-----\nbcrypt\n-----END OPENSSH PRIVATE KEY-----", false);
        QVERIFY(!keyCheck.valid && keyCheck.requiresPassphrase);
        QVERIFY(quesail::isSshAgentSocketUsable("/tmp/ssh-agent.sock", false));
        QCOMPARE(quesail::normalizeSshTunnelBindHost("localhost", true), QStringLiteral("127.0.0.1"));
    }

    // Group 4: Backup/Export/Grid/Editor/Bookmarks/Tabs & 5 Settings Round-Trip
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto preflight = quesail::validateAndPrepareBackupTarget(
            quesail::DatabaseKind::PostgreSQL, dir.filePath("sub/dump.sql"), "", true);
        QVERIFY(preflight.ready && preflight.createdMissingDirectory);
        QVERIFY(quesail::buildOptimizedMySqlDumpArgs("appdb", {"users"}, true, true, true, true)
                    .contains("--single-transaction"));

        const auto sqlExport = quesail::buildSingleTableSqlExport(
            quesail::DatabaseKind::MySQL,
            "CREATE TABLE `users` (`id` INT NOT NULL, `name` VARCHAR(50), PRIMARY KEY (`id`))",
            "users", {"id", "name"}, {{1, "Alice"}},
            {true, true, false, true});
        QVERIFY(sqlExport.contains("DROP TABLE IF EXISTS `users`") && !sqlExport.contains("PRIMARY KEY") &&
                sqlExport.contains("INSERT INTO `users`"));

        const auto dupGroups = quesail::findDuplicateGroupsInGrid(
            {{"alice@a.com"}, {"bob@b.com"}, {"alice@a.com"}}, {0});
        QVERIFY(dupGroups.size() == 1 && dupGroups.first().count == 2);

        int ns = 0, ne = 0;
        QCOMPARE(quesail::duplicateEditorSelectionOrLine("SELECT 1\nSELECT 2", 0, 0, &ns, &ne),
                 QStringLiteral("SELECT 1\nSELECT 1\nSELECT 2"));
        QCOMPARE(quesail::trimTrailingSpacesPerLine("SELECT 1   \n  FROM dual\t "),
                 QStringLiteral("SELECT 1\n  FROM dual"));
        QCOMPARE(quesail::sanitizePlainTextForClipboardCopy("SELECT\u00A01\r\nFROM dual\u200B"),
                 QStringLiteral("SELECT 1\nFROM dual"));
        QCOMPARE(quesail::transformTextForAdvancedPaste("a\nb\nc", quesail::AdvancedPasteMode::SqlInClause),
                 QStringLiteral("('a', 'b', 'c')"));
        QCOMPARE(quesail::computeRoutineEditorNextLineIndent("  BEGIN", 4), QStringLiteral("      "));
        QVERIFY(!quesail::redoShortcutsForPreset("default", true).isEmpty());
        QVERIFY(!quesail::redoShortcutsForPreset("default", false).isEmpty());

        const QVector<quesail::NavigatorBookmark> bms = {
            {"1", "c1", "db1", "public", "orders", "TABLE", "Daily Orders", true},
            {"2", "c1", "db1", "public", "old_tmp", "TABLE", "Old Temp", false},
        };
        QCOMPARE(quesail::filterNavigatorBookmarks(bms, "orders", true).size(), 1);
        QCOMPARE(quesail::pruneStaleNavigatorBookmarks(bms, {"c1/db1/public/orders"}).size(), 1);
        const auto vfolders = quesail::groupTablesIntoVirtualFolders(
            {"ord_items", "ord_headers", "users"}, {}, true);
        QCOMPARE(vfolders.size(), 2);
        QCOMPARE(quesail::filterObjectOverviewRows(
                     {{"users", "TABLE", "InnoDB", 100, "accounts"}, {"v_users", "VIEW", "", -1, ""}},
                     "users", "VIEW").size(),
                 1);

        const auto reordered = quesail::ui::reorderPinnedResultTabs({
            {"t1", "Res 1", false}, {"t2", "Res 2", true}, {"t3", "Res 3", false}
        });
        QCOMPARE(reordered.first().tabId, QStringLiteral("t2"));
        QCOMPARE(quesail::ui::closableResultTabIds(reordered, "t1"), QStringList({QStringLiteral("t3")}));
        QCOMPARE(quesail::ui::defaultDraftExtensionForTabKind("procedure"), QStringLiteral(".proc.sql"));
        QHash<QString, quesail::ui::SchemaTabViewState> schemaCache;
        schemaCache.insert("public", {"public", {"users", "orders"}, "us", 12});
        QCOMPARE(quesail::ui::restoreSchemaTabViewStateAfterChildTab(schemaCache, "PUBLIC").scrollRow, 12);

        ApplicationSettings s;
        s.showIndentationGuides = true;
        s.showGutterExecutionStatus = false;
        s.rememberWindowSize = false;
        s.compactCollapsedSidebar = false;
        s.nonBlockingMqttSubscriptionEditor = false;
        saveApplicationSettings(dir.filePath("bv.json"), s);
        const auto r = loadApplicationSettings(dir.filePath("bv.json"));
        QVERIFY(r.showIndentationGuides);
        QVERIFY(!r.showGutterExecutionStatus && !r.rememberWindowSize &&
                !r.compactCollapsedSidebar && !r.nonBlockingMqttSubscriptionEditor);
    }
}

void WorkbenchRegressionTest::testSprintBVBugFixesAndRegressions() {
    // PG connection limit -1, MySQL GRANT EXECUTE parsing, MariaDB catalog fallback, generated col/CHECK charset/float default
    {
        QCOMPARE(quesail::formatPostgresRoleConnectionLimitClause(-1), QStringLiteral("CONNECTION LIMIT -1"));
        const auto routineGrant = quesail::parseMySqlGrantStatementSafe(
            "GRANT EXECUTE ON PROCEDURE `app`.`sp_sync` TO 'svc'@'%';");
        QVERIFY(routineGrant.isRoutineGrant && routineGrant.objectType == QStringLiteral("PROCEDURE") &&
                routineGrant.privileges == QStringList({QStringLiteral("EXECUTE")}));
        QVERIFY(quesail::buildMariaDbCatalogPrivilegesFallbackSql(true).contains("SCHEMA_PRIVILEGES"));
        QCOMPARE(quesail::formatMySqlGeneratedColumnExpression("((price * qty))", false),
                 QStringLiteral("GENERATED ALWAYS AS (price * qty) VIRTUAL"));
        QCOMPARE(quesail::normalizeMySqlCheckConstraintExpression("(`status` in (_utf8mb4'open', _utf8mb4'closed'))"),
                 QStringLiteral("(`status` in ('open', 'closed'))"));
        QCOMPARE(quesail::formatFloatDefaultLiteralExact("3.1415926535"), QStringLiteral("3.1415926535"));
        QCOMPARE(quesail::buildBatchDropTablesSql(quesail::DatabaseKind::PostgreSQL, "public", {"t1", "t2"}, true, true).size(), 2);
    }

    // Oracle view vs table resolution, ZHS16GBK diagnostic, OceanBase Oracle partitions, Redshift svv_table_info fallback, PG deduplication & case-insensitive existence
    {
        QVERIFY(quesail::buildOracleObjectTypeResolveSql("HR", "V_EMP").contains("ALL_OBJECTS"));
        QCOMPARE(quesail::resolveOracleDdlObjectType("VIEW"), QStringLiteral("VIEW"));
        QCOMPARE(quesail::formatOracleTemporalExportLiteral("DATE", "2026-04-12T08:30:00Z", true),
                 QStringLiteral("TO_DATE('2026-04-12 08:30:00', 'YYYY-MM-DD HH24:MI:SS')"));
        QVERIFY(quesail::diagnoseOracleCharsetOrEmptyCatalog("Unsupported character set ZHS16GBK").contains("orai18n"));
        QVERIFY(quesail::buildOceanBaseOraclePartitionsSql("HR", "SALES", true).contains("USER_TAB_PARTITIONS"));
        QVERIFY(quesail::isRedshiftSvvTableInfoPermissionError("ERROR: permission denied for relation svv_table_info"));
        QVERIFY(quesail::buildRedshiftTableInfoFallbackSql("public").contains("pg_catalog.pg_class"));

        quesail::MetadataObject a; a.schema = "public"; a.kind = "table"; a.name = "Users";
        const auto deduped = quesail::deduplicatePostgresCatalogObjects({a, a});
        QCOMPARE(deduped.size(), 1);
        QVERIFY(quesail::catalogObjectExistsNormalized(deduped, "", "\"public\".\"users\"", "table"));
        QVERIFY(quesail::buildEdbCompatibleFunctionsCatalogSql("public", 14).contains("prokind"));
        QVERIFY(quesail::isValidPostgresDefaultPrivilegesDdl("ALTER DEFAULT PRIVILEGES IN SCHEMA app GRANT SELECT ON TABLES TO ro;"));
        QVERIFY(quesail::shouldSkipImplicitTransactionOpen(quesail::DatabaseKind::Dameng, "/* read */ SELECT COUNT(*) FROM t"));
        QVERIFY(quesail::rewriteSelectRowLimitForDialect(quesail::DatabaseKind::Teradata, "SELECT * FROM emp LIMIT 50;", 50)
                    .startsWith("SELECT TOP 50 "));
    }

    // China DBs, Enterprise RDBMS, Redis/TongRDS, Mongo, Trino, SSL/URL, Backup/CSV/Dump/Filter/Duration/Dialog
    {
        QVERIFY(quesail::isDamengDbmsMetadataPermissionError("-5504: 没有权限执行 DBMS_METADATA"));
        QVERIFY(quesail::buildDamengTriggerDictionaryFallbackSql("SYSDBA", "TRG1").contains("ALL_TRIGGERS"));
        QVERIFY(quesail::buildDamengTableAndColumnCommentsFallbackSql("SYSDBA", "T1", false).contains("ALL_COL_COMMENTS"));
        QVERIFY(quesail::buildGaussDbColumnMetadataFallbackSql("public", "orders").contains("format_type"));
        QVERIFY(!quesail::buildGaussDbColumnMetadataFallbackSql("public", "orders").contains("udt_name"));
        QVERIFY(quesail::buildKingbaseTableAndColumnCommentsSql("public", "orders", true).contains("sys_catalog"));
        QVERIFY(quesail::buildChineseRdbmsAlterColumnSql(
                    quesail::DatabaseKind::Dameng, "OA", "T", "C", "VARCHAR2(128)", false)
                    .contains("MODIFY (\"C\" VARCHAR2(128) NOT NULL)"));
        QVERIFY(quesail::formatStoredProcedureCallSql(quesail::DatabaseKind::Oracle, "HR", "P_SYNC", {"1"}).contains("BEGIN"));
        QVERIFY(quesail::buildGBase8aProceduresCatalogSql("app").contains("ROUTINE_TYPE = 'PROCEDURE'"));
        QCOMPARE(quesail::normalizeHanaEditionName("   "), QStringLiteral("Standard"));
        QVERIFY(quesail::applyFirebird25RowLimitGuard("SELECT * FROM BIG_TBL", 200, "2.5.9").startsWith("SELECT FIRST 200 "));
        QVERIFY(quesail::detectInterSystemsCompatibility("Cache for UNIX 2016.2").isCacheLegacy);
        QVERIFY(quesail::buildDb2DirectCatalogSearchSql("DB2INST1", "CALC", true).contains("SYSCAT.ROUTINES"));

        QVERIFY(quesail::isRedisGetRangeOutOfBoundsError("ERR 0-65536 is out of bounds"));
        QCOMPARE(quesail::buildRedisBoundedStringPreviewCommand("k", 12, 65536),
                 QStringList({"GETRANGE", "k", "0", "11"}));
        QVERIFY(quesail::isRedisClientSetNameUnsupportedError("ERR unknown command `CLIENT SETNAME`"));

        const auto mongo34 = quesail::analyzeMongoShellStatement("db.logs.createIndexes([{a:1}])", 3, 4);
        QVERIFY(mongo34.recognized && mongo34.normalizedCommand == QStringLiteral("createIndex"));
        const auto trinoErr = quesail::extractTrinoJsonResponseError(
            "{\"error\":{\"errorCode\":1,\"errorName\":\"SYNTAX_ERROR\",\"message\":\"line 1:1: mismatched input\"}}");
        QVERIFY(trinoErr.hasError && trinoErr.errorName == QStringLiteral("SYNTAX_ERROR"));

        QVERIFY(!quesail::normalizeMariaDb106SslOptions("10.6.18-MariaDB", "trust", true).isEmpty());
        const auto mysqlUrl = quesail::parseMySqlConnectionUrlSafe("jdbc:mysql://db.example.com:3307/app?useSSL=false&password=omit");
        QVERIFY(mysqlUrl.valid && mysqlUrl.port == 3307 && !mysqlUrl.queryParams.contains("password"));
        QCOMPARE(quesail::normalizeRemoteSqlitePathOverSsh("C:\\var\\lib\\app.db"), QStringLiteral("C:/var/lib/app.db"));

        QVERIFY(quesail::isBackupProcessPotentiallyStuck(200, 180));
        QVERIFY(!quesail::shouldPrefixSpreadsheetFormulaGuard("2026-04-12 08:30:00"));
        QVERIFY(quesail::shouldPrefixSpreadsheetFormulaGuard("=SUM(A1:A2)"));
        QCOMPARE(quesail::escapeMySqlCopyAsSqlLiteral("C:\\dir\\o'reilly"), QStringLiteral("'C:\\\\dir\\\\o\\'reilly'"));
        QVERIFY(!quesail::verifyNonEmptyCsvExportPayload("", 3, 1));
        QCOMPARE(quesail::splitResilientDumpSqlStatements(
                     QString(QChar(0xFEFF)) + QStringLiteral("DELIMITER $$\nCREATE PROCEDURE p() BEGIN SELECT 1; END$$\nDELIMITER ;\nSELECT 2;")).size(),
                 2);
        QCOMPARE(QString::fromUtf8(quesail::normalizeNavicatConnectionFileContent("\xEF\xBB\xBF  <Connections></Connections>")),
                 QStringLiteral("<Connections></Connections>"));

        const QByteArray uuidBytes = QByteArray::fromHex("00112233445566778899aabbccddeeff");
        QCOMPARE(quesail::ui::formatBinary16AsUuidIfApplicable(uuidBytes, "binary(16)", true),
                 QStringLiteral("00112233-4455-6677-8899-aabbccddeeff"));
        QCOMPARE(quesail::ui::findTextInResultGridByColumnIndex({"id", "id"}, {{10, 42}}, "42").size(), 1);
        QCOMPARE(quesail::formatResultFilterValueLiteral("0000000", "varchar(16)"), QStringLiteral("'0000000'"));
        QCOMPARE(quesail::formatSqlDurationValue(QStringLiteral("-12:34:56"), "time"), QStringLiteral("-12:34:56"));
        QVERIFY(!quesail::shouldShowErrorDialogMessage("   "));
        QVERIFY(quesail::shouldClearLoadingSpinnerAfterTimeout(true, true, false, false));
        QVERIFY(!quesail::canManageServerConnections("viewer", false));
        QVERIFY(!quesail::canAccessSharedServerSavedCredentials("user_a", "user_b", true));
    }
}

void WorkbenchRegressionTest::testSprintBWFeatures() {
    // Group 1: ClickHouse, DuckDB 2.0, libSQL/SQLite, Redshift, Snowflake, Hive, Databricks, InfluxDB
    {
        QCOMPARE(quesail::formatClickHouseDateTimeNormalized("2026-04-12T08:30:00Z", "Nullable(DateTime)"),
                 QStringLiteral("2026-04-12 08:30:00"));
        QCOMPARE(quesail::formatClickHouseUnsignedIntNormalized(QVariant::fromValue<qulonglong>(18446744073709551615ULL), "UInt64"),
                 QStringLiteral("18446744073709551615"));
        QVERIFY(quesail::formatClickHouseComplexValueForDisplay(QJsonObject{{"k", "v"}}, "Map(String, String)").contains("\"k\""));
        QCOMPARE(quesail::formatClickHouseDateTime64Exact("2026-04-12T08:30:00.123456Z", 3),
                 QStringLiteral("2026-04-12 08:30:00.123"));
        QVERIFY(quesail::isClickHouseBFloat16Type("Array(BFloat16)"));
        QVERIFY(quesail::buildClickHouseDeleteWhereDateTimeExpr("ts", "2026-04-12T08:30:00Z").contains("parseDateTimeBestEffort"));
        const auto chCfg = quesail::normalizeClickHouseConnectionConfig("https://ch.cloud.internal/", 0, true, true);
        QVERIFY(chCfg.useTls && chCfg.port == 8443 && chCfg.disableLz4Compression);

        const auto duck2 = quesail::detectDuckDbVersionCapabilities("v2.0.1");
        QVERIFY(duck2.isV2OrNewer && duck2.supportsVariantType && duck2.supportsDuckLake);
        QVERIFY(quesail::isDuckDbVariantType("VARIANT"));
        QVERIFY(quesail::buildDuckDbTableCreationFallbackSql("main", "events").contains("duckdb_tables()"));

        bool intOk = false;
        QCOMPARE(quesail::decodeLibSqlIntegerValue(QJsonValue(QStringLiteral("9007199254740995")), &intOk), 9007199254740995LL);
        QVERIFY(intOk);
        const auto libUri = quesail::parseLibSqlFileUri("file:/var/data/app.db?mode=rw");
        QVERIFY(libUri.valid && libUri.queryParams.value("mode") == QStringLiteral("rw"));
        QVERIFY(!quesail::buildSqliteCipherInitPragmas("sqlcipher-v4", 64000, 4096).isEmpty());

        QVERIFY(quesail::buildRedshiftTableCreateFallbackSql("public", "orders").contains("SHOW TABLE"));
        QVERIFY(quesail::validateRedshiftAuthOptions("iam", "", "wg-prod").contains("Region"));
        QVERIFY(quesail::hasBalancedSnowflakeForLoopBlocks("FOR r IN c DO RETURN 1; END FOR;"));
        QVERIFY(!quesail::buildHiveKerberosJdbcOptions("hive/_HOST@REALM", "REALM", "auth-conf").isEmpty());
        QCOMPARE(quesail::resolveDatabricksSafeCatalogName("", "hive_metastore"), QStringLiteral("hive_metastore"));
        QCOMPARE(quesail::detectInfluxDbMajorVersion("v2.7.5"), 2);
        QStringList fluxCols;
        const auto fluxRows = quesail::parseInfluxDb2FluxCsvTable(
            "#datatype,string,long,double\n,result,table,_value\n,,0,42.5\n", &fluxCols);
        QCOMPARE(fluxRows.size(), 1);
        QCOMPARE(fluxCols.last(), QStringLiteral("_value"));
    }

    // Group 2 & 3: SQL Server, Data Compare, Vitess/Batch Export, AI Gemini/DeepSeek, Connections/SSH/MasterPwd/Updater/Watchdog
    {
        QCOMPARE(quesail::formatSqlServerBitExportLiteral(true), QStringLiteral("1"));
        QVERIFY(quesail::buildSqlServerExplicitInsertSql("dbo", "users", {"id", "name"}, {"1", "'Alice'"}).contains("[id], [name]"));
        QVERIFY(quesail::buildCrossDialectDataCompareSelectSql(
                    quesail::DatabaseKind::SQLServer, "dbo", "users", {"id"}, {"name"})
                    .contains("ORDER BY [id]"));
        QVERIFY(quesail::buildVitessSafeTablesCatalogSql("commerce").contains("information_schema.TABLES"));
        QVERIFY(quesail::formatAccurateTableSizeAndRows(120, 100, 2048).contains("120 rows"));
        QCOMPARE(quesail::planChunkedCrossDbExportBatches(2500, 1000).totalBatches, 3);

        QCOMPARE(quesail::buildGeminiGenerateContentUrl("https://generativelanguage.googleapis.com", "gemini-2.5-flash"),
                 QStringLiteral("https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-flash:generateContent"));
        const auto gemErr = quesail::parseGeminiApiError(
            "{\"error\":{\"status\":\"INVALID_ARGUMENT\",\"message\":\"bad model\"}}", 400);
        QVERIFY(gemErr.contains("INVALID_ARGUMENT"));
        QCOMPARE(quesail::buildDeepSeekChatEndpointUrl("https://api.deepseek.com"),
                 QStringLiteral("https://api.deepseek.com/chat/completions"));
        const auto dsDraft = quesail::normalizeCustomAiProfileForEdit(
            QJsonObject{{"name", "DS"}, {"provider", "deepseek"}, {"baseUrl", "https://api.deepseek.com"}, {"model", "deepseek-chat"}});
        QVERIFY(dsDraft.valid && dsDraft.model == QStringLiteral("deepseek-chat"));

        const QString redUrl = quesail::formatCopyableRedactedConnectionUrl(
            quesail::DatabaseKind::PostgreSQL, "db.internal", 5432, "prod", "appuser");
        QCOMPARE(redUrl, QStringLiteral("postgres://appuser@db.internal:5432/prod"));
        QVERIFY(!quesail::formatMissingDriverLibraryHint(quesail::DatabaseKind::Oracle).isEmpty());
        QVERIFY(quesail::verifyMasterPasswordRotation(true, "NewStrongPass!1", "NewStrongPass!1"));
        QCOMPARE(quesail::selectPlatformSecretBackend("linux", true), QStringLiteral("linux-secret-service"));
        QVERIFY(quesail::formatManualUpdateCheckStatus(true, true, "0.61.0", "").contains("0.61.0"));
        QVERIFY(quesail::shouldPresentUpdateNoticeNonModally(true));
        QVERIFY(quesail::evaluateOperationWatchdogTimeout("Query", 120, 60).shouldAutoCancel);
    }

    // Group 4: Grid, Editor, Quick Search, ER, Theme Contrast & 6 Settings Round-Trip
    {
        QCOMPARE(quesail::findEmptyOrNullColumnIndices({{"a", "", QVariant()}}, 3, true),
                 QVector<int>({1, 2}));
        QVERIFY(quesail::isRightAlignedNumericColumnType("DECIMAL(12,2)"));
        QCOMPARE(quesail::computeResultRowDisplayNumber(0, 200), 201);
        QVERIFY(!quesail::formatLocalizedDecimalNumber(1234.5, 2, "pt_BR").isEmpty());
        QCOMPARE(quesail::formatCopiedColumnNames({"id", "email"}, ", ", true),
                 QStringLiteral("\"id\", \"email\""));
        QCOMPARE(quesail::formatRowsWithCustomRowDelimiter({{"1", "a"}, {"2", "b"}}, "|", ","),
                 QStringLiteral("1|a,2|b"));
        QCOMPARE(quesail::extractSelectedSqlStatementsInclusive("SELECT 1;\nSELECT 2", 10, 18),
                 QStringLiteral("SELECT 2"));
        QCOMPARE(quesail::selectSqlWordIncludingTempPrefix("SELECT * FROM #tmp_orders;", 16),
                 QStringLiteral("#tmp_orders"));
        QVERIFY(quesail::buildSqlOpenDialogFilters(true).contains(QStringLiteral("所有文件 (*)")));

        QHash<QString, QString> keys = {{"editor.run", "Ctrl+Enter"}};
        QVERIFY(quesail::unbindActionShortcut(keys, "editor.run") && !keys.contains("editor.run"));
        QVERIFY(quesail::shouldAllowGlobalShortcutInMode("Ctrl+P", true, true));

        const auto hits = quesail::searchObjectsAcrossSchemasFuzzy(
            {{"public", "orders", "TABLE"}, {"sales", "order_items", "TABLE"}, {"sales", "sp_calc", "PROCEDURE"}},
            "order", true, 10);
        QCOMPARE(hits.size(), 2);
        QSet<QString> expanded{"c1/db1"};
        QVERIFY(!quesail::toggleNavigatorBranchExpanded(expanded, "c1/db1"));
        const auto sortedMeta = quesail::sortMetadataPanelRows({{"z_col", "int"}, {"a_col", "text"}}, 0, true);
        QCOMPARE(sortedMeta.first().first(), QStringLiteral("a_col"));
        QVERIFY(quesail::computeDragAutoscrollDeltaPx(5, 400, 28) < 0);
        QCOMPARE(quesail::filterDatabaseSwitcherItems({"analytics", "app_db"}, "db", "app_db"),
                 QStringList({QStringLiteral("app_db")}));

        QStringList erWarn;
        QVERIFY(quesail::er::validateErDiagramBuildInputs({"orders", "users"}, {{"orders", "missing_tbl"}}, &erWarn));
        QCOMPARE(erWarn.size(), 1);
        QCOMPARE(quesail::resolveEffectiveEditorThemeMode("dark", true), QStringLiteral("dark"));
        QVERIFY(quesail::verifyThemeContrastAccessibility(QColor(0, 0, 0), QColor(255, 255, 255), 4.5));
        QVERIFY(quesail::shouldPipeFormatterPayloadViaStdin(8192, 4096));

        QCOMPARE(quesail::ui::preparePastedCellValue("  hello  ", false), QStringLiteral("  hello  "));
        QCOMPARE(quesail::ui::resolveResultColumnThemeRole(true, false, "int"), QStringLiteral("foreignKey"));
        QVERIFY(quesail::ui::shouldClearCellSelectionOverlayAfterEditorClose(true, true));
        QCOMPARE(quesail::ui::resolvePaginatedTableOpenLimit(250), 250);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ApplicationSettings s;
        s.sqlEditorWordWrap = true;
        s.autoTriggerAutocomplete = false;
        s.insertSpaceAfterCompletion = true;
        s.trimPastedCellWhitespace = true;
        s.keepQuickLookWindowOnAppSwitch = true;
        s.showResultRowNumbers = false;
        saveApplicationSettings(dir.filePath("bw.json"), s);
        const auto r = loadApplicationSettings(dir.filePath("bw.json"));
        QVERIFY(r.sqlEditorWordWrap && !r.autoTriggerAutocomplete && r.insertSpaceAfterCompletion &&
                r.trimPastedCellWhitespace && r.keepQuickLookWindowOnAppSwitch && !r.showResultRowNumbers);
        QVERIFY(resolveDefaultMainWindowSize(QRect(0, 0, 1920, 1080)).width() >= 1024);
    }
}

void WorkbenchRegressionTest::testSprintBWBugFixesAndRegressions() {
    // ClickHouse Safe Catalog & Version, DuckDB Cancel, SQLite Paths/Quotes/Recreated, SQL Server FK/FastCatalog/CTE/TLS
    {
        QCOMPARE(quesail::parseClickHouseServerVersionLoose("ClickHouse 0.8.5"), QStringLiteral("0.8.5"));
        QCOMPARE(quesail::formatClickHouseSpecialColumnPlaceholder("AggregateFunction(uniq, UInt64)", QByteArray(8, '\x01')),
                 QStringLiteral("<AggregateFunction(uniq, UInt64): 8 bytes>"));
        QVERIFY(quesail::buildClickHouseSafeTablesCatalogSql("default").contains("is_temporary = 0"));
        QVERIFY(quesail::shouldIssueDuckDbInterrupt(false, 5000, 3000));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QVERIFY(!quesail::validateSqliteDatabasePath(dir.filePath("missing_file.db"), false).valid);
        QVERIFY(quesail::validateSqliteDatabasePath(dir.filePath(".hidden_dir/empty_new.db"), true).valid);
        QVERIFY(quesail::didSqliteFileGetRecreated(100, 1000, 50, 2000, true, true));

        const auto stmts = quesail::splitSqliteStatementsPreservingEscapedQuotes(
            "INSERT INTO notes VALUES ('it''s fine; keep'); SELECT 2;");
        QCOMPARE(stmts.size(), 2);
        const auto inlineFks = quesail::parseSqliteShorthandForeignKeys(
            "CREATE TABLE items (id INTEGER PRIMARY KEY, order_id INTEGER REFERENCES orders(id));");
        QCOMPARE(inlineFks.size(), 1);
        QCOMPARE(inlineFks.first().referencedTable, QStringLiteral("orders"));

        QCOMPARE(quesail::buildSqlServerDropForeignKeySql("dbo", "items", "FK_items_orders"),
                 QStringLiteral("ALTER TABLE [dbo].[items] DROP CONSTRAINT [FK_items_orders];"));
        QCOMPARE(quesail::mapSqlServerTypeToMySql("NVARCHAR(MAX)"), QStringLiteral("LONGTEXT"));
        QVERIFY(quesail::applyHiveSparkFetchLimitSql("SELECT * FROM events", 200).contains("LIMIT 200"));
        QVERIFY(!quesail::buildSqlServerFastCatalogTablesSql("dbo", false).contains("extended_properties"));
        QCOMPARE(quesail::ensureSqlServerCteLeadingSemicolon("WITH c AS (SELECT 1) SELECT * FROM c"),
                 QStringLiteral(";WITH c AS (SELECT 1) SELECT * FROM c"));
        QVERIFY(quesail::isSqlServerDisconnectError("Communication link failure"));
        QVERIFY(quesail::diagnoseSqlServerTlsOrNtlmError("The login is from an untrusted domain").contains("NTLM"));
        QVERIFY(!quesail::buildSqlServerNtlmAuthProperties("CORP", true).isEmpty());
    }

    // Fast Execute / Restore / Row Mutation / Cancel / Connection Resume / SSH Negotiation / Passfile / Script Save
    {
        QVERIFY(quesail::shouldSkipSlowResultMetadataLookup(quesail::DatabaseKind::MySQL, 8, true));
        QVERIFY(quesail::diagnoseMySqlRestoreExitCode(12, "packet too large").contains("12"));
        QString err;
        QVERIFY(!quesail::validateCrossDialectBackupOptions(quesail::DatabaseKind::MySQL, "sql", false, false, &err));
        QVERIFY(!quesail::validateSingleRowMutationSafety({}, {}, 1, &err));
        QVERIFY(quesail::isQueryInterruptedByUserError(quesail::DatabaseKind::MySQL, "ERROR 1317 (70100): Query execution was interrupted"));
        QCOMPARE(quesail::deriveResultTabTitleFromStatement("SELECT * FROM HR.EMPLOYEES WHERE ID = 1", 1),
                 QStringLiteral("EMPLOYEES"));

        QVERIFY(!quesail::evaluateConnectionHealthAfterResume(10, true, 300));
        QVERIFY(quesail::canForceCloseUnreachableConnection(true, false, 2000));
        QVERIFY(quesail::diagnoseMalformedPacketError(quesail::DatabaseKind::MySQL, "Malformed packet").contains("MySQL"));
        QVERIFY(!quesail::validatePreConnectCommandHook("   ", &err));
        QVERIFY(quesail::diagnoseAlgorithmNegotiationFailure("Algorithm negotiation fail").contains("SSH"));
        QCOMPARE(quesail::resolveSshTunnelTargetHostPort(quesail::DatabaseKind::SQLServer, "10.0.0.8", 0).second, 1433);
        QVERIFY(!quesail::resolveSharedServerPassfilePolicy(true, false, true));

        QVERIFY(quesail::requiresSavePromptOnClose(false, "SELECT 1;", true));
        QVERIFY(!quesail::validateSavedScriptFileReference("/nonexistent/missing_script.sql", &err));
        QVERIFY(!quesail::validateExternalEditorCommand("", &err));
    }
}

void WorkbenchRegressionTest::testQueryResultViewingAndEditingParity() {
    using namespace quesail;
    using Op = ResultModel::FilterOperator;

    // 1. ResultModel: numeric range filtering (<, <=, >, >=), multi-condition AND/OR, multi-column sort.
    {
        ResultModel model;
        QueryResult res;
        res.columns = {"id", "name", "score"};
        res.columnTypes = {"INTEGER", "TEXT", "DOUBLE"};
        res.rows = {
            {1, QStringLiteral("alpha"), 10.5},
            {2, QStringLiteral("beta"), 25.0},
            {10, QStringLiteral("gamma"), 5.5},
            {QVariant{}, QStringLiteral("delta"), QVariant{}}
        };
        model.setResult(res);

        model.setFilter(ResultModel::Filter{0, Op::Greater, QStringLiteral("2")});
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.index(0, 0).data(Qt::UserRole).toInt(), 10);

        model.setFilter(ResultModel::Filter{2, Op::AtLeast, QStringLiteral("10.5")});
        QCOMPARE(model.rowCount(), 2);

        model.setFilters({
            {0, Op::Greater, QStringLiteral("1")},
            {2, Op::Less, QStringLiteral("20")}
        }, false);
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.index(0, 1).data(Qt::UserRole).toString(), QStringLiteral("gamma"));

        model.setFilters({
            {0, Op::Equals, QStringLiteral("1")},
            {0, Op::IsNull, {}}
        }, true);
        QCOMPARE(model.rowCount(), 2);

        model.setFilters({});
        model.setSortColumns({{2, Qt::DescendingOrder}, {0, Qt::AscendingOrder}});
        QCOMPARE(model.index(0, 1).data(Qt::UserRole).toString(), QStringLiteral("beta"));
        QCOMPARE(model.index(3, 1).data(Qt::UserRole).toString(), QStringLiteral("delta"));
    }

    // 2. QueryPane inline filter/sort bar + multi-condition filter dialog + language switch.
    {
        QueryPane pane({}, WorkspaceTabKind::Query);
        pane.resize(1100, 700);
        pane.show();

        auto* bar = pane.findChild<QWidget*>("queryResultFilterBar");
        auto* filterCol = pane.findChild<QComboBox*>("queryResultInlineFilterColumn");
        auto* filterOp = pane.findChild<QComboBox*>("queryResultInlineFilterOp");
        auto* filterVal = pane.findChild<QLineEdit*>("queryResultInlineFilterValue");
        auto* applyBtn = pane.findChild<QToolButton*>("applyQueryResultInlineFilter");
        auto* clearBtn = pane.findChild<QToolButton*>("clearQueryResultInlineFilter");
        auto* sortCol = pane.findChild<QComboBox*>("queryResultInlineSortColumn");
        auto* sortDir = pane.findChild<QComboBox*>("queryResultInlineSortDirection");
        auto* advBtn = pane.findChild<QToolButton*>("queryResultAdvancedCriteria");
        QVERIFY(bar && filterCol && filterOp && filterVal && applyBtn && clearBtn && sortCol && sortDir && advBtn);
        QVERIFY(bar->isHidden());

        QueryResult res;
        res.columns = {"id", "label", "amount"};
        res.columnTypes = {"INTEGER", "TEXT", "DOUBLE"};
        res.rows = {
            {1, QStringLiteral("one"), 15.0},
            {2, QStringLiteral("two"), 40.0},
            {10, QStringLiteral("ten"), 8.0}
        };
        pane.model->setResult(res);
        QVERIFY(bar->isVisible());
        QCOMPARE(filterCol->count(), 4);

        filterCol->setCurrentIndex(filterCol->findData(0));
        filterOp->setCurrentIndex(filterOp->findData(int(DataFilter::Greater)));
        filterVal->setText(QStringLiteral("2"));
        applyBtn->click();
        QCOMPARE(pane.model->rowCount(), 1);
        QCOMPARE(pane.model->index(0, 1).data(Qt::UserRole).toString(), QStringLiteral("ten"));

        clearBtn->click();
        QCOMPARE(pane.model->rowCount(), 3);

        sortCol->setCurrentIndex(sortCol->findData(2));
        sortDir->setCurrentIndex(1);
        emit sortCol->activated(sortCol->currentIndex());
        QCOMPARE(pane.model->index(0, 0).data(Qt::UserRole).toInt(), 2);

        // Multi-condition OR via filter dialog.
        bool dialogVerified = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dialog = pane.findChild<QDialog*>("queryResultFilterDialog");
            if (!dialog) return;
            auto* c0 = dialog->findChild<QComboBox*>("queryResultFilterColumn");
            auto* o0 = dialog->findChild<QComboBox*>("queryResultFilterOperator");
            auto* v0 = dialog->findChild<QLineEdit*>("queryResultFilterValue");
            auto* addCond = dialog->findChild<QToolButton*>("addQueryResultCondition");
            auto* matchCombo = dialog->findChild<QComboBox*>("queryResultFilterMatch");
            auto* okBtn = dialog->findChild<QPushButton*>("applyQueryResultFilter");
            if (!c0 || !o0 || !v0 || !addCond || !matchCombo || !okBtn) {
                dialog->reject();
                return;
            }
            c0->setCurrentIndex(0);
            o0->setCurrentIndex(o0->findData(int(Op::Equals)));
            v0->setText(QStringLiteral("1"));
            addCond->click();
            auto extraCols = dialog->findChildren<QComboBox*>("queryResultFilterColumnExtra");
            auto extraOps = dialog->findChildren<QComboBox*>("queryResultFilterOperatorExtra");
            auto extraVals = dialog->findChildren<QLineEdit*>("queryResultFilterValueExtra");
            if (extraCols.size() == 1 && extraOps.size() == 1 && extraVals.size() == 1) {
                extraCols.first()->setCurrentIndex(0);
                extraOps.first()->setCurrentIndex(extraOps.first()->findData(int(Op::Greater)));
                extraVals.first()->setText(QStringLiteral("5"));
                matchCombo->setCurrentIndex(1); // OR
                dialogVerified = true;
                okBtn->click();
            } else {
                dialog->reject();
            }
        });
        advBtn->click();
        QVERIFY(dialogVerified);
        QCOMPARE(pane.model->rowCount(), 2);

        // Language switch retranslates inline sort defaults cleanly.
        const auto savedLang = quesail::currentUiLanguage();
        quesail::ui::installUiAutoTranslator(qApp);
        quesail::setCurrentUiLanguage(quesail::UiLanguage::EnUs);
        QEvent langEv(QEvent::LanguageChange);
        QApplication::sendEvent(&pane, &langEv);
        QApplication::sendPostedEvents();
        QVERIFY(!sortCol->itemText(0).contains(QStringLiteral("默认")));
        quesail::setCurrentUiLanguage(savedLang);
        QApplication::sendEvent(&pane, &langEv);
        QApplication::sendPostedEvents();
    }

    // 3. DataGridModel: duplicateRows, theme-safe backgrounds, search highlight, commit result patch.
    {
        TableDefinition schema;
        schema.node.object = QStringLiteral("orders");
        TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("INTEGER");
        idCol.primaryKey = 1;
        idCol.autoIncrement = true;
        TableColumn nameCol;
        nameCol.name = QStringLiteral("title");
        nameCol.type = QStringLiteral("TEXT");
        TableColumn genCol;
        genCol.name = QStringLiteral("computed");
        genCol.type = QStringLiteral("TEXT");
        genCol.generatedExpression = QStringLiteral("upper(title)");
        schema.columns = {idCol, nameCol, genCol};

        DataPageResult page;
        page.schema = schema;
        page.editable = true;
        page.result.columns = {"id", "title", "computed"};
        page.result.rows = {
            {1, QStringLiteral("alpha"), QStringLiteral("ALPHA")},
            {2, QStringLiteral("beta"), QStringLiteral("BETA")}
        };

        DataGridModel dm;
        dm.setPage(page);
        QCOMPARE(dm.duplicateRows({0}), 1);
        QCOMPARE(dm.rowCount(), 3);
        QCOMPARE(dm.rows.at(2).state, DataRowState::Inserted);
        QCOMPARE(dm.index(2, 0).data(Qt::DisplayRole).toString(), QStringLiteral("DEFAULT"));
        QCOMPARE(dm.index(2, 1).data(Qt::EditRole).toString(), QStringLiteral("alpha"));
        QCOMPARE(dm.index(2, 2).data(Qt::DisplayRole).toString(), QStringLiteral("DEFAULT"));

        const QString savedTheme = quesail::currentThemeId();
        quesail::setCurrentThemeId(QStringLiteral("light"));
        const QColor lightInserted = dm.index(2, 1).data(Qt::BackgroundRole).value<QColor>();
        quesail::setCurrentThemeId(QStringLiteral("dark"));
        const QColor darkInserted = dm.index(2, 1).data(Qt::BackgroundRole).value<QColor>();
        quesail::setCurrentThemeId(savedTheme);
        QVERIFY(lightInserted.isValid() && darkInserted.isValid() && lightInserted != darkInserted);

        dm.setSearchHighlight(QStringLiteral("beta"));
        QCOMPARE(dm.searchMatches().size(), 2); // title="beta" + computed="BETA" (case-insensitive)
        QCOMPARE(dm.currentSearchMatchIndex(), 0);
        QVERIFY(dm.navigateSearchMatch(1).has_value());
        QCOMPARE(dm.currentSearchMatchIndex(), 1);

        QVERIFY(dm.setData(dm.index(0, 1), QStringLiteral("alpha-v2")));
        QVERIFY(dm.setData(dm.index(2, 0), 99));
        dm.deleteRows({1});
        QueryResult base = page.result;
        dm.applyCommittedChangesToResult(base, {0, 1});
        QCOMPARE(base.rows.size(), 2);
        QCOMPARE(base.rows.at(0).at(1).toString(), QStringLiteral("alpha-v2"));
        QCOMPARE(base.rows.at(1).at(0).toInt(), 99);
    }

    // 4. CachedQueryRowsEditor + QueryPane parity: duplicate, paste, editable viewCell,
    // search highlight in edit mode, inspector drawer types/comments, and committed patch.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-parity");
        profile.name = QStringLiteral("Parity SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());

        auto db = connectDatabase(profile);
        const auto cancel = cancellation();
        QVERIFY(db->execute("CREATE TABLE items (id INTEGER PRIMARY KEY AUTOINCREMENT, title TEXT NOT NULL, note TEXT)", {}, cancel).error.isEmpty());
        QVERIFY(db->execute("INSERT INTO items (id, title, note) VALUES (1, 'first', 'memo-1'), (2, 'second', NULL)", {}, cancel).error.isEmpty());
        const auto rawRes = db->execute("SELECT * FROM items;", {}, cancel);
        QVERIFY(rawRes.error.isEmpty());
        const auto resolvedDs = queryDataSource(*db, profile, QStringLiteral("SELECT * FROM items;"), cancel, &rawRes);
        QVERIFY(resolvedDs && resolvedDs->editableSnapshot);
        db.reset();

        QueryService service;
        QueryPane pane({profile}, WorkspaceTabKind::Query);
        pane.profileId = profile.id;
        pane.database = profile.database;
        pane.resize(1200, 800);
        pane.show();

        QueryOutcome outcome;
        outcome.results << rawRes;
        outcome.result = rawRes;
        outcome.dataSource = resolvedDs;
        pane.applyOutcome(outcome, QStringLiteral("2 行"), &profile, {});

        auto resolve = [profile] { return std::optional<ConnectionProfile>(profile); };
        pane.editResultRows(service, profile, *resolvedDs->editableSnapshot, resolve, false);
        QVERIFY(pane.editingResultRows());

        auto* editor = pane.findChild<CachedQueryRowsEditor*>("queryResultEditor");
        QVERIFY(editor);
        auto* dupBtn = editor->findChild<QToolButton*>("duplicateCachedQueryRow");
        auto* pasteBtn = editor->findChild<QToolButton*>("pasteCachedQueryRows");
        auto* cellBtn = editor->findChild<QToolButton*>("viewCachedQueryCell");
        auto* refreshBtn = editor->findChild<QToolButton*>("refreshCachedQueryRows");
        auto* openSourceBtn = editor->findChild<QToolButton*>("openCachedQuerySourceTable");
        auto* commitBtn = editor->findChild<QToolButton*>("commitCachedQueryRows");
        QVERIFY(dupBtn && pasteBtn && cellBtn && refreshBtn && openSourceBtn && commitBtn);

        QSignalSpy openSourceSpy(&pane, &QueryPane::openSourceDataPaneRequested);
        openSourceBtn->click();
        QCOMPARE(openSourceSpy.size(), 1);

        // Inspector drawer works during edit mode with column types and comments.
        auto* inspectorBtn = pane.findChild<QToolButton*>("queryResultInspector");
        QVERIFY(inspectorBtn);
        inspectorBtn->click();
        auto* drawer = pane.findChild<quesail::ui::CellInspectorDrawer*>("cellInspectorDrawer");
        QVERIFY(drawer && drawer->isVisible());
        pane.table->setCurrentIndex(editor->model()->index(0, 1));
        QApplication::processEvents();

        // Search highlight works in edit mode.
        auto* locateBtn = pane.findChild<QToolButton*>("queryResultLocateSearch");
        auto* searchInput = pane.findChild<QLineEdit*>("queryResultSearchInput");
        auto* searchCount = pane.findChild<QLabel*>("queryResultSearchCount");
        QVERIFY(locateBtn && searchInput && searchCount && locateBtn->isEnabled());
        locateBtn->setChecked(true);
        searchInput->setText(QStringLiteral("memo-1"));
        QCOMPARE(searchCount->text(), QStringLiteral("1 / 1"));
        locateBtn->setChecked(false);

        // Editable cell dialog writes back to DataGridModel.
        pane.table->setCurrentIndex(editor->model()->index(0, 1));
        bool cellEdited = false;
        QTimer::singleShot(0, &pane, [&] {
            auto* dlg = pane.findChild<QDialog*>("resultCellDialog");
            if (!dlg) return;
            auto* txt = dlg->findChild<QPlainTextEdit*>("resultCellText");
            auto* applyCell = dlg->findChild<QPushButton*>("resultCellApply");
            if (txt && !txt->isReadOnly() && applyCell) {
                txt->setPlainText(QStringLiteral("first-via-dialog"));
                cellEdited = true;
                applyCell->click();
            } else {
                dlg->reject();
            }
        });
        cellBtn->click();
        QVERIFY(cellEdited);
        QCOMPARE(editor->model()->index(0, 1).data(Qt::EditRole).toString(), QStringLiteral("first-via-dialog"));

        // Duplicate row copies values into a staged new row, then commit updates pane->model.
        dupBtn->click();
        QCOMPARE(editor->model()->rowCount(), 3);
        QCOMPARE(editor->model()->index(2, 1).data(Qt::EditRole).toString(), QStringLiteral("first-via-dialog"));
        QVERIFY(editor->model()->setData(editor->model()->index(2, 0), 3));

        QSignalSpy commitSpy(&service, &QueryService::dataCommitCompleted);
        commitBtn->click();
        QTRY_COMPARE_WITH_TIMEOUT(commitSpy.size(), 1, 5000);
        QVERIFY2(qvariant_cast<DataCommitResult>(commitSpy.first().at(1)).error.isEmpty(),
                 qPrintable(qvariant_cast<DataCommitResult>(commitSpy.first().at(1)).error));
        QTRY_COMPARE(editor->model()->pendingCount(), 0);
        QVERIFY(pane.editingResultRows());
        QCOMPARE(pane.model->rowCount(), 3);
        QCOMPARE(pane.model->index(0, 1).data(Qt::UserRole).toString(), QStringLiteral("first-via-dialog"));
        QCOMPARE(pane.model->index(2, 0).data(Qt::UserRole).toInt(), 3);

        // Editor stays attached and ready for consecutive edits and commits.
        QVERIFY(editor->model()->setData(editor->model()->index(2, 1), QStringLiteral("third-continued")));
        commitBtn->click();
        QTRY_COMPARE_WITH_TIMEOUT(commitSpy.size(), 2, 5000);
        QVERIFY2(qvariant_cast<DataCommitResult>(commitSpy.at(1).at(1)).error.isEmpty(),
                 qPrintable(qvariant_cast<DataCommitResult>(commitSpy.at(1).at(1)).error));
        QTRY_COMPARE(editor->model()->pendingCount(), 0);
        QVERIFY(pane.editingResultRows());
        QCOMPARE(pane.model->index(2, 1).data(Qt::UserRole).toString(), QStringLiteral("third-continued"));
    }

    // 5. MongoDB workbench core command helpers & explain reply summarizer.
    {
        QString err;
        const QJsonObject findCmd = quesail::mongoFindCommand(
            QStringLiteral("orders"),
            QStringLiteral("{\"status\":\"paid\"}"),
            QStringLiteral("{\"total\":1}"),
            QStringLiteral("{\"_id\":-1}"),
            5000, -10, &err);
        QVERIFY2(!findCmd.isEmpty(), qPrintable(err));
        QCOMPARE(findCmd.value(QStringLiteral("find")).toString(), QStringLiteral("orders"));
        QCOMPARE(findCmd.value(QStringLiteral("limit")).toInt(), 1000);
        QCOMPARE(findCmd.value(QStringLiteral("skip")).toInt(), 0);
        QCOMPARE(findCmd.value(QStringLiteral("filter")).toObject().value(QStringLiteral("status")).toString(),
                 QStringLiteral("paid"));

        QVERIFY(quesail::mongoFindCommand(QStringLiteral("orders"), QStringLiteral("{bad"), {}, {}, 10, 0, &err).isEmpty());
        QVERIFY(!err.isEmpty());

        const QJsonArray stages{
            QJsonObject{{QStringLiteral("$match"), QJsonObject{{QStringLiteral("active"), true}}}},
            QJsonObject{{QStringLiteral("$group"), QJsonObject{{QStringLiteral("_id"), QStringLiteral("$region")},
                                                                {QStringLiteral("cnt"), QJsonObject{{QStringLiteral("$sum"), 1}}}}}}
        };
        const QJsonObject aggCmd = quesail::mongoAggregateCommand(QStringLiteral("orders"), stages, false, 200, &err);
        QVERIFY2(!aggCmd.isEmpty(), qPrintable(err));
        QCOMPARE(aggCmd.value(QStringLiteral("aggregate")).toString(), QStringLiteral("orders"));
        QCOMPARE(aggCmd.value(QStringLiteral("pipeline")).toArray().size(), 2);

        const QJsonObject aggExplain = quesail::mongoAggregateCommand(QStringLiteral("orders"), stages, true, 200, &err);
        QVERIFY(aggExplain.contains(QStringLiteral("explain")));
        QCOMPARE(aggExplain.value(QStringLiteral("verbosity")).toString(), QStringLiteral("executionStats"));

        QVERIFY(quesail::mongoAggregateCommand(
                    QStringLiteral("orders"), QJsonArray{QJsonObject{{QStringLiteral("notDollar"), 1}}}, false, 100, &err)
                    .isEmpty());

        const QJsonObject idxCmd = quesail::mongoCreateIndexCommand(
            QStringLiteral("orders"), QStringLiteral("{\"email\":1,\"createdAt\":-1}"),
            QString(), true, true, 3600, QStringLiteral("{\"active\":true}"), &err);
        QVERIFY2(!idxCmd.isEmpty(), qPrintable(err));
        QCOMPARE(idxCmd.value(QStringLiteral("createIndexes")).toString(), QStringLiteral("orders"));
        const QJsonObject idxSpec = idxCmd.value(QStringLiteral("indexes")).toArray().first().toObject();
        QCOMPARE(idxSpec.value(QStringLiteral("name")).toString(), QStringLiteral("createdAt_-1_email_1"));
        QVERIFY(idxSpec.value(QStringLiteral("unique")).toBool());
        QVERIFY(idxSpec.value(QStringLiteral("sparse")).toBool());
        QCOMPARE(idxSpec.value(QStringLiteral("expireAfterSeconds")).toInt(), 3600);
        QVERIFY(idxSpec.contains(QStringLiteral("partialFilterExpression")));

        const QJsonObject namedIdxCmd = quesail::mongoCreateIndexCommand(
            QStringLiteral("orders"), QStringLiteral("{\"email\":1}"),
            QStringLiteral("idx_custom_email"), false, false, -1, QString(), &err);
        QVERIFY2(!namedIdxCmd.isEmpty(), qPrintable(err));
        QCOMPARE(namedIdxCmd.value(QStringLiteral("indexes")).toArray().first().toObject()
                     .value(QStringLiteral("name")).toString(),
                 QStringLiteral("idx_custom_email"));

        QVERIFY(quesail::mongoDropIndexCommand(QStringLiteral("orders"), QStringLiteral("_id_"), &err).isEmpty());
        QVERIFY(!err.isEmpty());
        QVERIFY(quesail::mongoDropIndexCommand(QStringLiteral("orders"), QStringLiteral("*"), &err).isEmpty());
        const QJsonObject dropIdx = quesail::mongoDropIndexCommand(QStringLiteral("orders"), QStringLiteral("email_1"), &err);
        QCOMPARE(dropIdx.value(QStringLiteral("dropIndexes")).toString(), QStringLiteral("orders"));
        QCOMPARE(dropIdx.value(QStringLiteral("index")).toString(), QStringLiteral("email_1"));

        const QJsonObject insCmd = quesail::mongoInsertDocumentCommand(
            QStringLiteral("orders"), QStringLiteral("{\"sku\":\"A1\",\"qty\":2}"), &err);
        QVERIFY2(!insCmd.isEmpty(), qPrintable(err));
        QCOMPARE(insCmd.value(QStringLiteral("insert")).toString(), QStringLiteral("orders"));

        const QJsonObject repCmd = quesail::mongoReplaceDocumentCommand(
            QStringLiteral("orders"), QStringLiteral("doc-1"), QStringLiteral("{\"sku\":\"A2\"}"), &err);
        QVERIFY2(!repCmd.isEmpty(), qPrintable(err));
        QCOMPARE(repCmd.value(QStringLiteral("updates")).toArray().first().toObject()
                     .value(QStringLiteral("u")).toObject().value(QStringLiteral("_id")).toString(),
                 QStringLiteral("doc-1"));
        QVERIFY(quesail::mongoReplaceDocumentCommand(
                    QStringLiteral("orders"), QStringLiteral("doc-1"), QStringLiteral("{\"$set\":{\"a\":1}}"), &err)
                    .isEmpty());
        QVERIFY(quesail::mongoReplaceDocumentCommand(
                    QStringLiteral("orders"), QStringLiteral("doc-1"), QStringLiteral("{\"_id\":\"doc-2\"}"), &err)
                    .isEmpty());

        const QJsonObject delCmd = quesail::mongoDeleteDocumentCommand(QStringLiteral("orders"), QStringLiteral("doc-1"), &err);
        QVERIFY2(!delCmd.isEmpty(), qPrintable(err));
        QVERIFY(quesail::mongoDeleteDocumentCommand(QStringLiteral("orders"), QJsonValue::Null, &err).isEmpty());

        const QJsonObject expCmd = quesail::mongoExplainCommand(
            QStringLiteral("{\"find\":\"orders\",\"filter\":{\"status\":\"paid\"}}"),
            QStringLiteral("executionStats"), &err);
        QVERIFY2(!expCmd.isEmpty(), qPrintable(err));
        QVERIFY(quesail::mongoExplainCommand(
                    QStringLiteral("{\"find\":\"orders\",\"$db\":\"admin\"}"), QStringLiteral("executionStats"), &err)
                    .isEmpty());

        const QString ixExplainReply = QStringLiteral(R"({
            "queryPlanner": {
                "winningPlan": {
                    "stage": "FETCH",
                    "inputStage": { "stage": "IXSCAN", "indexName": "status_1" }
                }
            },
            "executionStats": {
                "nReturned": 12,
                "executionTimeMillis": 3,
                "totalKeysExamined": 12,
                "totalDocsExamined": 12
            }
        })");
        const auto ixSummary = quesail::summarizeMongoExplainReply(ixExplainReply);
        QVERIFY(ixSummary.valid);
        QCOMPARE(ixSummary.winningStage, QStringLiteral("FETCH"));
        QCOMPARE(ixSummary.indexName, QStringLiteral("status_1"));
        QCOMPARE(ixSummary.nReturned, 12LL);
        QCOMPARE(ixSummary.keysExamined, 12LL);
        QCOMPARE(ixSummary.docsExamined, 12LL);
        QCOMPARE(ixSummary.executionTimeMillis, 3LL);
        QVERIFY(!ixSummary.isCollectionScan);

        const QString aggExplainReply = QStringLiteral(R"({
            "stages": [
                {
                    "$cursor": {
                        "queryPlanner": { "winningPlan": { "stage": "COLLSCAN" } },
                        "executionStats": { "nReturned": 50, "totalDocsExamined": 500, "totalKeysExamined": 0, "executionTimeMillis": 9 }
                    }
                },
                { "$group": { "_id": "$status" } }
            ]
        })");
        const auto aggSummary = quesail::summarizeMongoExplainReply(aggExplainReply);
        QVERIFY(aggSummary.valid);
        QVERIFY(aggSummary.isCollectionScan);
        QVERIFY(aggSummary.stages.contains(QStringLiteral("$group")));
        QCOMPARE(aggSummary.docsExamined, 500LL);
        QVERIFY(!quesail::summarizeMongoExplainReply(QStringLiteral("{}")).valid);
    }

    // 6. MongoDB nodeActions, QueryPane quick button, and MongoWorkbenchPane UI & session round-trip.
    {
        QVERIFY(quesail::nodeActions(QStringLiteral("connection"), true, DatabaseKind::MongoDb).contains(NodeAction::OpenMongoWorkbench));
        QVERIFY(quesail::nodeActions(QStringLiteral("database"), true, DatabaseKind::MongoDb).contains(NodeAction::OpenMongoWorkbench));
        const auto collActions = quesail::nodeActions(QStringLiteral("mongoCollection"), true, DatabaseKind::MongoDb);
        QVERIFY(collActions.contains(NodeAction::OpenMongoWorkbench));
        QVERIFY(collActions.contains(NodeAction::GenerateTableData));
        QVERIFY(quesail::nodeActions(QStringLiteral("index"), true, DatabaseKind::MongoDb).contains(NodeAction::OpenMongoWorkbench));

        ConnectionProfile mongoProfile;
        mongoProfile.id = QStringLiteral("mongo-wb-test");
        mongoProfile.name = QStringLiteral("Local Mongo");
        mongoProfile.driver = DatabaseKind::MongoDb;
        mongoProfile.host = QStringLiteral("127.0.0.1");
        mongoProfile.port = 27017;
        mongoProfile.database = QStringLiteral("appdb");

        QueryPane qPane({mongoProfile}, WorkspaceTabKind::Query);
        qPane.profileId = mongoProfile.id;
        qPane.database = mongoProfile.database;
        qPane.resize(1280, 720); qPane.show();
        auto *mongoBtn = qPane.findChild<QToolButton *>(QStringLiteral("openEngineWorkbench"));
        QVERIFY(mongoBtn && !mongoBtn->isVisibleTo(&qPane));
        qPane.updateMongoWorkbenchAction(DatabaseKind::MongoDb);
        QCOMPARE(qPane.findChild<QToolButton *>(QStringLiteral("openMongoWorkbench")), mongoBtn);
        QTRY_VERIFY(mongoBtn->isVisibleTo(&qPane));
        QVERIFY(mongoBtn->isEnabled());

        QSignalSpy wbReqSpy(&qPane, &QueryPane::mongoWorkbenchRequested);
        mongoBtn->click();
        QCOMPARE(wbReqSpy.size(), 1);
        QCOMPARE(wbReqSpy.first().at(0).toString(), mongoProfile.id);

        QueryService service;
        QString draftedSql;
        QString draftedDb;
        MongoWorkbenchPane wb(
            mongoProfile,
            service,
            [mongoProfile] { return std::optional<ConnectionProfile>(mongoProfile); },
            [&](const QString &sql, const QString &db) { draftedSql = sql; draftedDb = db; },
            [] {});
        wb.resize(1100, 760);
        wb.show();

        auto *wbTabs = wb.findChild<QTabWidget *>(QStringLiteral("mongoWorkbenchTabs"));
        QVERIFY(wbTabs && wbTabs->count() == 4);

        wb.openSection(QStringLiteral("documents"), QStringLiteral("analytics"), QStringLiteral("events"));
        QCOMPARE(wbTabs->currentIndex(), 1);
        QCOMPARE(wb.currentDatabase(), QStringLiteral("analytics"));
        QCOMPARE(wb.currentCollection(), QStringLiteral("events"));

        // Verify 3-mode viewer stack switches cleanly.
        auto *viewStack = wb.findChild<QStackedWidget *>(QStringLiteral("mongoDocsViewStack"));
        auto *treeBtn = wb.findChild<QToolButton *>(QStringLiteral("mongoDocsViewTreeBtn"));
        auto *jsonBtn = wb.findChild<QToolButton *>(QStringLiteral("mongoDocsViewJsonBtn"));
        auto *tableBtn = wb.findChild<QToolButton *>(QStringLiteral("mongoDocsViewTableBtn"));
        QVERIFY(viewStack && treeBtn && jsonBtn && tableBtn);
        treeBtn->click();
        QCOMPARE(viewStack->currentIndex(), 1);
        jsonBtn->click();
        QCOMPARE(viewStack->currentIndex(), 2);
        tableBtn->click();
        QCOMPARE(viewStack->currentIndex(), 0);

        // Verify aggregation pipeline builder: add, toggle enable/disable, move, preview, open draft.
        wb.openSection(QStringLiteral("aggregation"), QStringLiteral("analytics"), QStringLiteral("events"));
        QCOMPARE(wbTabs->currentIndex(), 2);
        auto *stageList = wb.findChild<QListWidget *>(QStringLiteral("mongoAggStageList"));
        auto *moveUpBtn = wb.findChild<QToolButton *>(QStringLiteral("mongoAggMoveUpBtn"));
        auto *openQueryBtn = wb.findChild<QToolButton *>(QStringLiteral("mongoAggOpenQueryBtn"));
        auto *previewEditor = wb.findChild<SqlEditor *>(QStringLiteral("mongoAggPipelinePreview"));
        QVERIFY(stageList && moveUpBtn && openQueryBtn && previewEditor);
        QCOMPARE(stageList->count(), 1); // Initial $match
        wb.addAggregationStagePreset(QStringLiteral("$group"));
        wb.addAggregationStagePreset(QStringLiteral("$limit"));
        QCOMPARE(stageList->count(), 3);
        QCOMPARE(wb.buildAggregationPipeline(true).size(), 3);

        // Disable middle stage ($group) and verify enabled pipeline has 2 stages.
        stageList->item(1)->setCheckState(Qt::Unchecked);
        QCOMPARE(wb.buildAggregationPipeline(true).size(), 2);
        QCOMPARE(wb.buildAggregationPipeline(false).size(), 3);

        stageList->setCurrentRow(2);
        moveUpBtn->click();
        QCOMPARE(stageList->currentRow(), 1);
        openQueryBtn->click();
        QVERIFY(draftedSql.contains(QStringLiteral("\"aggregate\"")));
        QCOMPARE(draftedDb, QStringLiteral("analytics"));

        // Verify sessionState & restoreView round-trip.
        wb.openSection(QStringLiteral("indexes"), QStringLiteral("analytics"), QStringLiteral("events"));
        QCOMPARE(wbTabs->currentIndex(), 3);
        const QJsonObject saved = wb.sessionState();
        QCOMPARE(saved.value(QStringLiteral("kind")).toString(), QStringLiteral("mongoWorkbench"));
        QCOMPARE(saved.value(QStringLiteral("database")).toString(), QStringLiteral("analytics"));
        QCOMPARE(saved.value(QStringLiteral("selectedCollection")).toString(), QStringLiteral("events"));
        QCOMPARE(saved.value(QStringLiteral("activeTab")).toInt(), 3);

        MongoWorkbenchPane restored(
            mongoProfile,
            service,
            [mongoProfile] { return std::optional<ConnectionProfile>(mongoProfile); },
            nullptr,
            [] {});
        restored.restoreView(saved);
        auto *restoredTabs = restored.findChild<QTabWidget *>(QStringLiteral("mongoWorkbenchTabs"));
        QVERIFY(restoredTabs);
        QCOMPARE(restoredTabs->currentIndex(), 3);
        QCOMPARE(restored.currentDatabase(), QStringLiteral("analytics"));
        QCOMPARE(restored.currentCollection(), QStringLiteral("events"));

        // Verify context menus on Collections, Documents, and Indexes tables instantiate cleanly.
        for (const auto &pair : {
                 qMakePair(QStringLiteral("mongoCollectionsTable"), QStringLiteral("mongoCollectionsContextMenu")),
                 qMakePair(QStringLiteral("mongoDocsTable"), QStringLiteral("mongoDocsContextMenu")),
                 qMakePair(QStringLiteral("mongoIndexesTable"), QStringLiteral("mongoIndexesContextMenu"))}) {
            auto *tbl = wb.findChild<QTableWidget *>(pair.first);
            QVERIFY(tbl);
            bool menuShown = false;
            QTimer::singleShot(0, &wb, [&] {
                if (auto *menu = wb.findChild<QMenu *>(pair.second)) {
                    menuShown = !menu->actions().isEmpty();
                    menu->close();
                }
            });
            QContextMenuEvent ctxEv(QContextMenuEvent::Mouse, QPoint(4, 4), tbl->viewport()->mapToGlobal(QPoint(4, 4)));
            QApplication::sendEvent(tbl->viewport(), &ctxEv);
            QVERIFY2(menuShown, qPrintable(pair.second));
        }

        wb.disconnect();
        restored.disconnect();
    }
}
