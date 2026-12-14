#include "application_settings.hpp"
#include "cell_inspector_drawer.hpp"
#include "connection_categories.hpp"
#include "connection_controller.hpp"
#include "connection_dialog.hpp"
#include "connection_options_editor.hpp"
#include "data_compare_pane.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include "editor_completion.hpp"
#include "editor_diagnostics.hpp"
#include "estimated_plan_view.hpp"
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
#include "workspace_tabs.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/catalog.hpp"
#include "quesail/cloud_auth.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/fk_navigation.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/kafka_commands.hpp"
#include "quesail/keymap_presets.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/mqtt_commands.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/navigation_display.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/oracle_schema_export.hpp"
#include "quesail/pgwire_export.hpp"
#include "quesail/pii_masking.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/query_service.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/result_export.hpp"
#include "quesail/result_filter.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/formatter.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include "quesail/sql_file_task.hpp"
#include "quesail/table_design.hpp"
#include "quesail/third_party_import.hpp"
#include "quesail/team_sync.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/types.hpp"
#include "quesail/xlsx_codec.hpp"
#include "../src/core/ai_protocol.hpp"
#include "../src/drivers/http_json.hpp"

#include <QApplication>
#include <QClipboard>
#include <QColor>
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
#include <QToolButton>
#include <QTreeWidget>
#include <QWheelEvent>
#include <QtTest>

#include <algorithm>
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
    void testSelectedSqlLineBreaks();
    void testCurrentStatementTerminator();
    void testStatementAtLineEnd();
    void testDashedRelationCompletion();
    void testClientParameterCompletion();
    void testTargetColumnComments();
    void testSnippetReplacementBoundaries();
    void testCompletionPopupKeys();
    void testCompletionKeywordCase();
    void testCompletionBomOffsets();
    void testCompletionBeforeClause();
    void testCompletionPrefixTriggers();
    void testSqlFileDirectiveLexing();
    void testLongFailedSqlExport();
    void testDesktopCatalogCompletion();
    void testEditorSyntaxLocations();
    void testSqlServerDatabaseDiagnostics();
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
    QVERIFY(!readRows[1][3].isValid() || readRows[1][3].isNull());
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
        const auto sql = QStringLiteral("/* 流水😀 */ SELECT entry_seq.nextval FROM dual");
        const int begin = int(sql.indexOf("nextval"));
        SqlCompletionController controller([&] { return std::make_pair(sql, begin + 2); });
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
    auto *status = pane.findChild<QLabel *>("sqlCheckStatus");
    QVERIFY(status);
    for (const QString &source : {QString("VALUES (1, 42)"), QString("SELECT 1, 42 FROM src")}) {
        const QString text = "INSERT INTO dst(id, score) " + source;
        pane.editor->setPlainText(text);
        auto caret = pane.editor->textCursor();
        caret.setPosition(int(text.indexOf("42")) + 1);
        pane.editor->setTextCursor(caret);
        QTRY_VERIFY(status->text().contains("score"));
        pane.editor->diagnosticStatusChanged("检查已更新");
        QVERIFY(status->text().contains("score"));
        QVERIFY(status->toolTip().contains("检查已更新"));
        caret.setPosition(0);
        pane.editor->setTextCursor(caret);
        QTRY_COMPARE(status->text(), QString("检查已更新"));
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
        pair(dialect, insert + "SELECT a, t.*, |z FROM src t", -1);
        pair(dialect, insert + "SELECT a,b,c FROM s WHERE a IN (SELECT |x FROM t)", -1);
        pair(dialect, "INSERT INTO dst SELECT |x,y,z FROM s", -1);
    }
    pair(D::SQLServer, insert + "SELECT TOP (10) PERCENT WITH TIES |x, y, z FROM src ORDER BY x", 0, "x");
    pair(D::SQLServer, insert + "SELECT TOP |10 x, y, z FROM src", -1);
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
    QCOMPARE(gridModel.data(gridModel.index(1, 1), Qt::BackgroundRole).value<QColor>(), QColor("#fff2ce"));

    gridModel.deleteRows({2});
    QCOMPARE(gridModel.data(gridModel.index(2, 1), Qt::BackgroundRole).value<QColor>(), QColor("#fbe8e6"));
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
        QCOMPARE(pane.resultTabs->tabText(pane.resultTabs->indexOf(pane.table)), QStringLiteral("工单头表"));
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
        QCOMPARE(pane.resultTabs->tabText(pane.resultTabs->indexOf(pane.table)), QStringLiteral("核心工单"));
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
        QWidget dummyLight;
        quesail::ui::applyTheme(&dummyLight, quesail::ui::ThemeMode::Light);
        QVERIFY(dummyLight.styleSheet().contains(QStringLiteral("#8cbcff")));
        QVERIFY(dummyLight.styleSheet().contains(QStringLiteral("QHeaderView::section:checked")));

        QWidget dummyDark;
        quesail::ui::applyTheme(&dummyDark, quesail::ui::ThemeMode::Dark);
        QVERIFY(dummyDark.styleSheet().contains(QStringLiteral("QHeaderView::section:checked")));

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
                 QStringLiteral("public::DEFAULT_GROUP::app.yaml"));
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
        tabs.resize(800, 300);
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

QTEST_MAIN(WorkbenchRegressionTest)
#include "workbench_regression_test.moc"
