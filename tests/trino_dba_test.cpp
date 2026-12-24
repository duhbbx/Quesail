// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/trino_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"
#include "trino_tools_dialog.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class TrinoDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineHelpersAndSqlBuilders() {
        QCOMPARE(resolveTrinoDbaEngine(DatabaseKind::Trino), TrinoDbaEngine::Trino);
        QCOMPARE(resolveTrinoDbaEngine(DatabaseKind::PrestoSql), TrinoDbaEngine::PrestoSql);
        QCOMPARE(resolveTrinoDbaEngine(DatabaseKind::Dremio), TrinoDbaEngine::Dremio);
        QCOMPARE(formatTrinoDbaEngineLabel(TrinoDbaEngine::Trino), QStringLiteral("Trino"));
        QCOMPARE(formatTrinoDbaEngineLabel(TrinoDbaEngine::PrestoSql), QStringLiteral("PrestoSQL"));
        QCOMPARE(formatTrinoDbaEngineLabel(TrinoDbaEngine::Dremio), QStringLiteral("Dremio"));

        // Identifier & table quoting
        QCOMPARE(quoteTrinoDbaIdentifier(QStringLiteral("orders")), QStringLiteral("\"orders\""));
        QCOMPARE(quoteTrinoDbaIdentifier(QStringLiteral("my\"col")), QStringLiteral("\"my\"\"col\""));
        QCOMPARE(quoteTrinoDbaTableRef(QStringLiteral("hive.sales.orders")),
                 QStringLiteral("\"hive\".\"sales\".\"orders\""));
        QCOMPARE(quoteTrinoDbaTableRef(QStringLiteral("\"my.cat\".sales.\"ord\"\"ers\"")),
                 QStringLiteral("\"my.cat\".\"sales\".\"ord\"\"ers\""));

        // Nodes SQL
        const QString trinoNodes = buildTrinoDbaNodesSql(TrinoDbaEngine::Trino, 999);
        QVERIFY(trinoNodes.contains(QStringLiteral("FROM system.runtime.nodes")));
        QVERIFY(trinoNodes.contains(QStringLiteral("LIMIT 500")));

        const QString dremioNodes = buildTrinoDbaNodesSql(TrinoDbaEngine::Dremio, 0);
        QVERIFY(dremioNodes.contains(QStringLiteral("FROM sys.nodes")));
        QVERIFY(dremioNodes.contains(QStringLiteral("max_direct_memory")));
        QVERIFY(dremioNodes.contains(QStringLiteral("LIMIT 1")));

        // Tasks / memory pool SQL
        const QString trinoTasks = buildTrinoDbaTasksSql(TrinoDbaEngine::Trino, QStringLiteral("running"), 40);
        QVERIFY(trinoTasks.contains(QStringLiteral("FROM system.runtime.tasks")));
        QVERIFY(trinoTasks.contains(QStringLiteral("WHERE upper(state) = 'RUNNING'")));
        QVERIFY(trinoTasks.contains(QStringLiteral("LIMIT 40")));

        const QString dremioMem = buildTrinoDbaTasksSql(TrinoDbaEngine::Dremio, QStringLiteral("all"), 20);
        QVERIFY(dremioMem.contains(QStringLiteral("FROM sys.memory")));
        QVERIFY(dremioMem.contains(QStringLiteral("direct_current")));
        QVERIFY(dremioMem.contains(QStringLiteral("LIMIT 20")));

        // Active queries SQL
        const QString trinoQueries = buildTrinoDbaQueriesSql(
            TrinoDbaEngine::Trino, QStringLiteral("running"), QStringLiteral("o'brien"), 30);
        QVERIFY(trinoQueries.contains(QStringLiteral("FROM system.runtime.queries")));
        QVERIFY(trinoQueries.contains(QStringLiteral("upper(state) = 'RUNNING'")));
        QVERIFY(trinoQueries.contains(QStringLiteral("\"user\" = 'o''brien'")));
        QVERIFY(trinoQueries.contains(QStringLiteral("LIMIT 30")));

        const QString dremioQueries = buildTrinoDbaQueriesSql(
            TrinoDbaEngine::Dremio, QStringLiteral("completed"), QStringLiteral("alice"), 25);
        QVERIFY(dremioQueries.contains(QStringLiteral("FROM sys.queries")));
        QVERIFY(dremioQueries.contains(QStringLiteral("upper(status) = 'COMPLETED'")));
        QVERIFY(dremioQueries.contains(QStringLiteral("\"user\" = 'alice'")));
        QVERIFY(dremioQueries.contains(QStringLiteral("LIMIT 25")));

        // Kill query SQL
        QCOMPARE(buildTrinoDbaKillQuerySql(
                     QStringLiteral("20261224_040112_00001_abcde"),
                     QStringLiteral("high memory usage"),
                     TrinoDbaEngine::Trino),
                 QStringLiteral("CALL system.runtime.kill_query('20261224_040112_00001_abcde', 'high memory usage')"));
        QCOMPARE(buildTrinoDbaKillQuerySql(
                     QStringLiteral("20261224_040112_00002_xyz"),
                     QString{},
                     TrinoDbaEngine::PrestoSql),
                 QStringLiteral("CALL system.runtime.kill_query('20261224_040112_00002_xyz', 'Cancelled by Quesail DBA')"));
        QCOMPARE(buildTrinoDbaKillQuerySql(
                     QStringLiteral("1a2b3c4d-5e6f-7890-abcd-ef1234567890"),
                     QStringLiteral("ignored"),
                     TrinoDbaEngine::Dremio),
                 QStringLiteral("CANCEL JOB '1a2b3c4d-5e6f-7890-abcd-ef1234567890'"));

        // Catalog & session SQL
        QCOMPARE(buildTrinoDbaShowCatalogsSql(TrinoDbaEngine::Trino), QStringLiteral("SHOW CATALOGS"));
        QCOMPARE(buildTrinoDbaShowCatalogsSql(TrinoDbaEngine::Dremio), QStringLiteral("SHOW SCHEMAS"));
        QVERIFY(buildTrinoDbaCatalogMetadataSql(TrinoDbaEngine::Trino, 50)
                    .contains(QStringLiteral("FROM system.metadata.catalogs")));
        QVERIFY(buildTrinoDbaCatalogMetadataSql(TrinoDbaEngine::Dremio, 50)
                    .contains(QStringLiteral("FROM INFORMATION_SCHEMA.SCHEMATA")));

        QCOMPARE(buildTrinoDbaShowSessionSql(), QStringLiteral("SHOW SESSION"));
        QCOMPARE(buildTrinoDbaShowSessionSql(QStringLiteral("%memory%")),
                 QStringLiteral("SHOW SESSION LIKE '%memory%'"));
        QCOMPARE(buildTrinoDbaSetSessionSql(QStringLiteral("query_max_memory"), QStringLiteral("10GB")),
                 QStringLiteral("SET SESSION query_max_memory = '10GB'"));
        QCOMPARE(buildTrinoDbaSetSessionSql(QStringLiteral("hive.parquet_optimized_reader_enabled"), QStringLiteral("TRUE")),
                 QStringLiteral("SET SESSION hive.parquet_optimized_reader_enabled = true"));
        QCOMPARE(buildTrinoDbaSetSessionSql(QStringLiteral("task_concurrency"), QStringLiteral("16")),
                 QStringLiteral("SET SESSION task_concurrency = 16"));
        QCOMPARE(buildTrinoDbaSetSessionSql(QStringLiteral("join_distribution_type"), QStringLiteral("'PARTITIONED'")),
                 QStringLiteral("SET SESSION join_distribution_type = 'PARTITIONED'"));

        // Explain, analyze & Dremio reflections
        QCOMPARE(buildTrinoDbaExplainSql(QStringLiteral("SELECT * FROM t WHERE a = 'x;y';"),
                                         QStringLiteral("DISTRIBUTED")),
                 QStringLiteral("EXPLAIN (TYPE DISTRIBUTED) SELECT * FROM t WHERE a = 'x;y'"));
        QCOMPARE(buildTrinoDbaExplainSql(QStringLiteral("SELECT 1"),
                                         QStringLiteral("io"),
                                         QStringLiteral("json")),
                 QStringLiteral("EXPLAIN (TYPE IO, FORMAT JSON) SELECT 1"));
        QCOMPARE(buildTrinoDbaExplainSql(QStringLiteral("SELECT count(*) FROM t"),
                                         QStringLiteral("VALIDATE")),
                 QStringLiteral("EXPLAIN (TYPE VALIDATE) SELECT count(*) FROM t"));
        QCOMPARE(buildTrinoDbaAnalyzeTableSql(QStringLiteral("hive.db.events")),
                 QStringLiteral("ANALYZE \"hive\".\"db\".\"events\""));

        const QString refSql = buildTrinoDbaReflectionsSql(QStringLiteral("sales"), 60);
        QVERIFY(refSql.contains(QStringLiteral("FROM sys.reflections")));
        QVERIFY(refSql.contains(QStringLiteral("WHERE dataset_name LIKE '%sales%'")));
        QVERIFY(refSql.contains(QStringLiteral("LIMIT 60")));

        QCOMPARE(buildTrinoDbaRefreshReflectionsSql(QStringLiteral("s3.analytics.orders")),
                 QStringLiteral("ALTER PDS \"s3\".\"analytics\".\"orders\" REFRESH REFLECTIONS"));
    }

    void validationRejectsBadInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaIdentifier(QStringLiteral("   ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaIdentifier(QString(129, QLatin1Char('a'))), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaTableRef(QStringLiteral("a.b.c.d")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaTableRef(QStringLiteral("\"unclosed.tbl")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteTrinoDbaTableRef(QStringLiteral("cat..tbl")), std::runtime_error);

        // Query ID injection rejections
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaQueryId(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaQueryId(QStringLiteral("q1'; DROP TABLE x; --")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaQueryId(QStringLiteral("q1 with space")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaKillQuerySql(QStringLiteral("bad'id"), QStringLiteral("r")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaKillQuerySql(QStringLiteral("q1"), QStringLiteral("bad\nreason")), std::runtime_error);

        // State filter allowlist
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaTasksSql(TrinoDbaEngine::Trino, QStringLiteral("DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaQueriesSql(TrinoDbaEngine::Trino, QStringLiteral("BOGUS")), std::runtime_error);

        // Session validation & credential-key guard
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaSessionKey(QStringLiteral("a.b.c")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaSessionKey(QStringLiteral("bad-key")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaSessionKey(QStringLiteral("hive.aws_secret_key")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateTrinoDbaSessionKey(QStringLiteral("auth_token")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(formatTrinoDbaSessionValue(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(formatTrinoDbaSessionValue(QStringLiteral("1; DROP TABLE t")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(formatTrinoDbaSessionValue(QStringLiteral("1 -- comment")), std::runtime_error);

        // EXPLAIN rejections
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaExplainSql(QStringLiteral("  ;  ")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaExplainSql(QStringLiteral("SELECT 1; SELECT 2")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaExplainSql(QStringLiteral("SELECT 1"), QStringLiteral("INVALID")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaExplainSql(QStringLiteral("SELECT 1"), QStringLiteral("IO"), QStringLiteral("XML")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildTrinoDbaShowSessionSql(QStringLiteral("mem; DROP")), std::runtime_error);
    }

    void queryResultParsers() {
        // Trino nodes
        QueryResult trinoNodesRes;
        trinoNodesRes.columns = QStringList{
            QStringLiteral("node_id"), QStringLiteral("http_uri"),
            QStringLiteral("node_version"), QStringLiteral("coordinator"), QStringLiteral("state")};
        trinoNodesRes.rows.append(QVector<QVariant>{
            QStringLiteral("node-1"), QStringLiteral("http://10.0.0.1:8080"),
            QStringLiteral("460"), true, QStringLiteral("active")});
        const auto tNodes = parseTrinoDbaNodes(trinoNodesRes);
        QCOMPARE(int(tNodes.size()), 1);
        QVERIFY(tNodes.at(0).coordinator);
        QCOMPARE(tNodes.at(0).role, QStringLiteral("Coordinator"));

        // Dremio nodes
        QueryResult dremioNodesRes;
        dremioNodesRes.columns = QStringList{
            QStringLiteral("hostname"), QStringLiteral("ip_address"),
            QStringLiteral("user_port"), QStringLiteral("status"),
            QStringLiteral("is_coordinator"), QStringLiteral("is_executor"),
            QStringLiteral("max_direct_memory"), QStringLiteral("available_cores")};
        dremioNodesRes.rows.append(QVector<QVariant>{
            QStringLiteral("dremio-1"), QStringLiteral("10.0.0.9"),
            31010, QStringLiteral("GREEN"), true, true,
            qint64(17179869184LL), 16});
        const auto dNodes = parseTrinoDbaNodes(dremioNodesRes);
        QCOMPARE(int(dNodes.size()), 1);
        QCOMPARE(dNodes.at(0).httpUri, QStringLiteral("10.0.0.9:31010"));
        QCOMPARE(dNodes.at(0).role, QStringLiteral("Coordinator/Executor"));
        QCOMPARE(dNodes.at(0).availableCores, 16);

        // Trino tasks & Dremio memory pool
        QueryResult taskRes;
        taskRes.columns = QStringList{
            QStringLiteral("node_id"), QStringLiteral("task_id"), QStringLiteral("stage_id"),
            QStringLiteral("state"), QStringLiteral("splits"), QStringLiteral("queued_drivers"),
            QStringLiteral("running_drivers"), QStringLiteral("completed_drivers"),
            QStringLiteral("raw_input_rows"), QStringLiteral("raw_input_bytes"),
            QStringLiteral("output_rows"), QStringLiteral("output_bytes")};
        taskRes.rows.append(QVector<QVariant>{
            QStringLiteral("w1"), QStringLiteral("t1"), QStringLiteral("s0"),
            QStringLiteral("RUNNING"), 12, 2, 4, 6, qint64(50000), qint64(1048576),
            qint64(1000), qint64(4096)});
        const auto tasks = parseTrinoDbaTasks(taskRes);
        QCOMPARE(int(tasks.size()), 1);
        QCOMPARE(tasks.at(0).splits, qint64(12));
        QCOMPARE(tasks.at(0).rawInputBytes, qint64(1048576));

        QueryResult memRes;
        memRes.columns = QStringList{
            QStringLiteral("hostname"), QStringLiteral("direct_current"), QStringLiteral("direct_max")};
        memRes.rows.append(QVector<QVariant>{
            QStringLiteral("dremio-1"), qint64(1048576), qint64(8388608)});
        const auto memPools = parseTrinoDbaTasks(memRes);
        QCOMPARE(int(memPools.size()), 1);
        QCOMPARE(memPools.at(0).taskId, QStringLiteral("memory_pool"));
        QVERIFY(memPools.at(0).memorySummary.contains(QStringLiteral("1.00 MB")));

        // Queries (Trino)
        QueryResult qRes;
        qRes.columns = QStringList{
            QStringLiteral("query_id"), QStringLiteral("state"), QStringLiteral("user"),
            QStringLiteral("source"), QStringLiteral("resource_group_id"),
            QStringLiteral("queued_time_ms"), QStringLiteral("created"), QStringLiteral("query")};
        qRes.rows.append(QVector<QVariant>{
            QStringLiteral("20261224_001"), QStringLiteral("RUNNING"), QStringLiteral("analyst"),
            QStringLiteral("quesail"), QStringLiteral("global.bi"),
            qint64(25), QStringLiteral("2026-12-24 04:00:00"), QStringLiteral("SELECT 1")});
        const auto queries = parseTrinoDbaQueries(qRes);
        QCOMPARE(int(queries.size()), 1);
        QCOMPARE(queries.at(0).queryId, QStringLiteral("20261224_001"));
        QCOMPARE(queries.at(0).queuedTimeMs, qint64(25));

        // Catalogs
        QueryResult catRes;
        catRes.columns = QStringList{
            QStringLiteral("catalog_name"), QStringLiteral("connector_id"), QStringLiteral("connector_name")};
        catRes.rows.append(QVector<QVariant>{
            QStringLiteral("iceberg"), QStringLiteral("iceberg"), QStringLiteral("iceberg")});
        const auto catalogs = parseTrinoDbaCatalogs(catRes);
        QCOMPARE(int(catalogs.size()), 1);
        QCOMPARE(catalogs.at(0).connectorName, QStringLiteral("iceberg"));

        // Session properties
        QueryResult sessRes;
        sessRes.columns = QStringList{
            QStringLiteral("Name"), QStringLiteral("Value"), QStringLiteral("Default"),
            QStringLiteral("Type"), QStringLiteral("Description")};
        sessRes.rows.append(QVector<QVariant>{
            QStringLiteral("query_max_memory"), QStringLiteral("10GB"), QStringLiteral("50GB"),
            QStringLiteral("varchar"), QStringLiteral("Max user memory")});
        const auto props = parseTrinoDbaSessionProps(sessRes);
        QCOMPARE(int(props.size()), 1);
        QCOMPARE(props.at(0).name, QStringLiteral("query_max_memory"));

        // Dremio reflections
        QueryResult refRes;
        refRes.columns = QStringList{
            QStringLiteral("reflection_id"), QStringLiteral("reflection_name"),
            QStringLiteral("dataset_name"), QStringLiteral("type"), QStringLiteral("status"),
            QStringLiteral("num_failures"), QStringLiteral("total_size_bytes"),
            QStringLiteral("last_successful_refresh")};
        refRes.rows.append(QVector<QVariant>{
            QStringLiteral("ref-1"), QStringLiteral("raw_orders"),
            QStringLiteral("s3.sales.orders"), QStringLiteral("RAW"), QStringLiteral("OK"),
            0, qint64(2097152), QStringLiteral("2026-12-24 03:30:00")});
        const auto refs = parseTrinoDbaReflections(refRes);
        QCOMPARE(int(refs.size()), 1);
        QCOMPARE(refs.at(0).totalSizeBytes, qint64(2097152));
    }

    void dialogPagesPreviewsAndThemesTrino() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Trino");
        profile.driver = DatabaseKind::Trino;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 8080;
        profile.database = QStringLiteral("hive");
        profile.user = QStringLiteral("admin");

        QPointer<ui::TrinoToolsDialog> dlg(new ui::TrinoToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("trinoSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("trinoPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("trinoConsole"));
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("trinoEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(engineBadge->text(), QStringLiteral("Trino"));
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 1: Kill query preview button
        dlg->switchToPage(1);
        dlg->setKillQueryFormValues(QStringLiteral("20261224_0001_abc"), QStringLiteral("runaway"));
        auto *killBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewKillQueryBtn"));
        QVERIFY(killBtn != nullptr);
        killBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("CALL system.runtime.kill_query('20261224_0001_abc', 'runaway')")));

        // Page 2: Set session preview button
        dlg->switchToPage(2);
        dlg->setSessionFormValues(QStringLiteral("query_max_memory"), QStringLiteral("12GB"));
        auto *setSessBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewSetSessionBtn"));
        QVERIFY(setSessBtn != nullptr);
        setSessBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("SET SESSION query_max_memory = '12GB'")));

        // Page 3: EXPLAIN & ANALYZE preview buttons
        dlg->switchToPage(3);
        dlg->setExplainFormValues(QStringLiteral("SELECT * FROM hive.sales.orders"),
                                  QStringLiteral("IO"), QStringLiteral("JSON"));
        auto *explainBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewExplainBtn"));
        QVERIFY(explainBtn != nullptr);
        explainBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("EXPLAIN (TYPE IO, FORMAT JSON) SELECT * FROM hive.sales.orders")));

        dlg->setAnalyzeTableValue(QStringLiteral("hive.sales.orders"));
        auto *analyzeBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewAnalyzeBtn"));
        QVERIFY(analyzeBtn != nullptr);
        analyzeBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ANALYZE \"hive\".\"sales\".\"orders\"")));

        // 4-theme live refresh
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }

    void dialogPagesAndPreviewsDremio() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test Dremio");
        profile.driver = DatabaseKind::Dremio;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 31010;
        profile.database = QStringLiteral("s3");
        profile.user = QStringLiteral("dremio_admin");

        QPointer<ui::TrinoToolsDialog> dlg(new ui::TrinoToolsDialog(profile));
        QVERIFY(!dlg.isNull());
        auto *engineBadge = dlg->findChild<QLabel *>(QStringLiteral("trinoEngineBadge"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("trinoConsole"));
        QVERIFY(engineBadge != nullptr);
        QVERIFY(console != nullptr);
        QCOMPARE(engineBadge->text(), QStringLiteral("Dremio"));

        auto *nodesBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewNodesBtn"));
        QVERIFY(nodesBtn != nullptr);
        nodesBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FROM sys.nodes")));

        dlg->switchToPage(1);
        dlg->setKillQueryFormValues(QStringLiteral("job-abc-123"));
        auto *killBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewKillQueryBtn"));
        QVERIFY(killBtn != nullptr);
        killBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("CANCEL JOB 'job-abc-123'")));

        dlg->switchToPage(3);
        auto *refBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewReflectionsBtn"));
        QVERIFY(refBtn != nullptr);
        refBtn->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("FROM sys.reflections")));

        dlg->setRefreshReflectionTableValue(QStringLiteral("s3.analytics.events"));
        auto *refreshRefBtn = dlg->findChild<QPushButton *>(QStringLiteral("trinoPreviewRefreshReflectionsBtn"));
        QVERIFY(refreshRefBtn != nullptr);
        refreshRefBtn->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("ALTER PDS \"s3\".\"analytics\".\"events\" REFRESH REFLECTIONS")));

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(TrinoDbaTest)
#include "trino_dba_test.moc"
