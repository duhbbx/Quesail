// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QHBoxLayout>
#include "main_window.hpp"
#include "mq_workbench_pane.hpp"
#include "query_pane.hpp"
#include "query_result_surface.hpp"
#include "query_surface_spec.hpp"
#include "query_pane_dialect_bar.hpp"
#include <QComboBox>
#include <QHBoxLayout>
#include "query_toolbar_extensions.hpp"
#include "quesail/local_store.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/sql.hpp"
#include "sqlite_fixture.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

namespace {

quesail::ConnectionProfile makeProfile(const QString &id,
                                       const QString &name,
                                       quesail::DatabaseKind driver,
                                       bool httpEnabled = false) {
    quesail::ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = driver;
    p.http.enabled = httpEnabled;
    p.credentialSource = quesail::CredentialSource::Passwordless;
    if (driver == quesail::DatabaseKind::Kafka) {
        p.host = QStringLiteral("127.0.0.1");
        p.port = 9092;
    }
    return p;
}

} // namespace

class QuerySurfaceSpecTest : public QObject {
    Q_OBJECT
private slots:
    void surfaceSpecMatrix() {
        using K = quesail::DatabaseKind;
        using SM = quesail::QuerySessionControlMode;
        using DM = quesail::QueryDiagnosticMode;
        using TF = quesail::QueryTemplateFamily;

        const auto pg = quesail::querySurfaceSpec(K::PostgreSQL, false, true, true);
        QVERIFY(pg.showTransactionBar);
        QVERIFY(pg.showAcidTransactionControls);
        QCOMPARE(pg.sessionControl, SM::Transactions);
        QCOMPARE(pg.diagnostic, DM::SqlExplain);
        QVERIFY(pg.supportsSqlResultTabs);
        QVERIFY(pg.supportsPlanTab);
        QVERIFY(!pg.supportsJsonResultView);
        QCOMPARE(pg.formatActionKey, QStringLiteral("格式化 SQL"));
        QCOMPARE(pg.planTabTitleKey, QStringLiteral("执行计划视图"));

        const auto httpPg = quesail::querySurfaceSpec(K::PostgreSQL, true, false, true);
        QVERIFY(httpPg.showTransactionBar);
        QVERIFY(!httpPg.showAcidTransactionControls);
        QCOMPARE(quesail::querySessionStatusText(K::PostgreSQL, true, false),
                 QStringLiteral("HTTP 无状态会话"));

        const auto mysql = quesail::querySurfaceSpec(K::MySQL, false, true, true);
        QVERIFY(mysql.showAcidTransactionControls);
        QVERIFY(!mysql.hidePrimaryScopeWhenUnselectable);

        const auto cass = quesail::querySurfaceSpec(K::Cassandra, false, false, true);
        QVERIFY(cass.showTransactionBar);
        QVERIFY(!cass.showAcidTransactionControls);
        QCOMPARE(cass.sessionControl, SM::CqlConsistency);
        QCOMPARE(cass.diagnostic, DM::CqlTrace);
        QCOMPARE(cass.diagnosticActionKey, QStringLiteral("查询追踪"));
        QCOMPARE(cass.planTabTitleKey, QStringLiteral("查询追踪视图"));
        QCOMPARE(cass.formatActionKey, QStringLiteral("格式化 CQL"));
        QCOMPARE(cass.secondaryScopePlaceholder, QStringLiteral("默认 Keyspace"));
        QVERIFY(cass.hidePrimaryScopeWhenUnselectable);
        QVERIFY(cass.supportsOptimize);
        QCOMPARE(cass.optimizeActionKey, QStringLiteral("CQL 体检"));
        QCOMPARE(quesail::querySessionStatusText(K::Cassandra, false, false),
                 QStringLiteral("CQL 原生会话 · 无多语句事务"));
        QVERIFY(!quesail::querySessionStatusText(K::Cassandra, false, false).contains(QStringLiteral("HTTP")));

        const auto scylla = quesail::querySurfaceSpec(K::ScyllaDb, false, false, true);
        QCOMPARE(scylla.diagnostic, DM::CqlTrace);
        QVERIFY(scylla.hidePrimaryScopeWhenUnselectable);

        const auto ch = quesail::querySurfaceSpec(K::ClickHouse, false, false, true);
        QVERIFY(ch.showTransactionBar);
        QVERIFY(!ch.showAcidTransactionControls);
        QCOMPARE(ch.diagnostic, DM::SqlExplain);
        QCOMPARE(quesail::querySessionStatusText(K::ClickHouse, false, false),
                 QStringLiteral("无事务会话"));

        const auto td = quesail::querySurfaceSpec(K::Tdengine, false, false, true);
        QVERIFY(td.showTransactionBar);
        QVERIFY(!td.showAcidTransactionControls);
        QVERIFY(!quesail::querySessionStatusText(K::Tdengine, false, false).contains(QStringLiteral("HTTP")));

        const auto es = quesail::querySurfaceSpec(K::Elasticsearch, false, false, false);
        QVERIFY(!es.showTransactionBar);
        QVERIFY(!es.supportsRunStatement);
        QVERIFY(!es.supportsSqlResultTabs);
        QVERIFY(!es.supportsPlanTab);
        QVERIFY(es.supportsJsonResultView);
        QCOMPARE(es.defaultJsonResultViewMode, QStringLiteral("json"));
        QCOMPARE(es.formatActionKey, QStringLiteral("格式化 JSON"));
        QCOMPARE(es.templateFamily, TF::Search);
        QVERIFY(es.hidePrimaryScopeWhenUnselectable);

        const auto meili = quesail::querySurfaceSpec(K::Meilisearch, false, false, false);
        QVERIFY(!meili.showTransactionBar);
        QVERIFY(meili.supportsJsonResultView);
        QCOMPARE(meili.templateFamily, TF::Search);

        const auto mongo = quesail::querySurfaceSpec(K::MongoDb, false, false, false);
        QVERIFY(!mongo.showTransactionBar);
        QVERIFY(!mongo.supportsRunStatement);
        QVERIFY(!mongo.supportsSqlResultTabs);
        QVERIFY(mongo.supportsPlanTab);
        QCOMPARE(mongo.diagnostic, DM::MongoExplain);
        QVERIFY(mongo.supportsJsonResultView);
        QCOMPARE(mongo.defaultJsonResultViewMode, QStringLiteral("document"));
        QCOMPARE(mongo.templateFamily, TF::Document);

        const auto couch = quesail::querySurfaceSpec(K::CouchDb, false, false, false);
        QVERIFY(!couch.showTransactionBar);
        QVERIFY(couch.supportsJsonResultView);
        QCOMPARE(couch.templateFamily, TF::Document);

        const auto qdrant = quesail::querySurfaceSpec(K::Qdrant, false, false, false);
        QVERIFY(!qdrant.showTransactionBar);
        QVERIFY(!qdrant.supportsRunStatement);
        QVERIFY(qdrant.supportsJsonResultView);
        QCOMPARE(qdrant.templateFamily, TF::Vector);
        QCOMPARE(qdrant.diagnostic, DM::None);

        const auto neo4j = quesail::querySurfaceSpec(K::Neo4j, false, false, false);
        QVERIFY(neo4j.showTransactionBar);
        QVERIFY(!neo4j.showAcidTransactionControls);
        QVERIFY(neo4j.supportsJsonResultView);
        QCOMPARE(neo4j.templateFamily, TF::Graph);
        QCOMPARE(quesail::querySessionStatusText(K::Neo4j, false, false),
                 QStringLiteral("图查询会话"));

        const auto nebula = quesail::querySurfaceSpec(K::NebulaGraph, false, false, false);
        QCOMPARE(nebula.primaryScopePlaceholder, QStringLiteral("默认图空间"));
        QCOMPARE(nebula.templateFamily, TF::Graph);

        const auto influx = quesail::querySurfaceSpec(K::InfluxDb, false, false, false);
        QVERIFY(influx.showTransactionBar);
        QVERIFY(!influx.showAcidTransactionControls);
        QVERIFY(influx.prefersChartTab);
        QCOMPARE(influx.templateFamily, TF::TimeSeries);
        QCOMPARE(quesail::querySessionStatusText(K::InfluxDb, false, false),
                 QStringLiteral("时序查询会话"));

        const auto vm = quesail::querySurfaceSpec(K::VictoriaMetrics, false, false, false);
        QVERIFY(vm.prefersChartTab);
        QVERIFY(vm.hidePrimaryScopeWhenUnselectable);
        QCOMPARE(vm.templateFamily, TF::TimeSeries);

        const auto kafka = quesail::querySurfaceSpec(K::Kafka, false, false, false);
        QVERIFY(!kafka.showTransactionBar);
        QVERIFY(!kafka.supportsRunStatement);
        QVERIFY(kafka.hidePrimaryScopeWhenUnselectable);

        const auto rabbit = quesail::querySurfaceSpec(K::RabbitMq, false, false, false);
        QVERIFY(!rabbit.showTransactionBar);
        QVERIFY(!rabbit.supportsRunStatement);

        const auto redis = quesail::querySurfaceSpec(K::Redis, false, false, false);
        QVERIFY(redis.showTransactionBar);
        QVERIFY(!redis.showAcidTransactionControls);
        QVERIFY(quesail::querySessionStatusText(K::Redis, false, false).contains(QStringLiteral("命令会话")));

        const auto etcd = quesail::querySurfaceSpec(K::Etcd, false, false, false);
        QVERIFY(!etcd.showTransactionBar);
        QVERIFY(!etcd.supportsRunStatement);
        QVERIFY(etcd.hidePrimaryScopeWhenUnselectable);
    }

    void queryPaneAdaptsToEngines() {
        using K = quesail::DatabaseKind;
        const auto pg = makeProfile(QStringLiteral("pg"), QStringLiteral("PG"), K::PostgreSQL);
        QueryPane pane({pg}, quesail::WorkspaceTabKind::Query);
        pane.profileId = pg.id;

        auto *txBar = pane.findChild<QWidget *>(QStringLiteral("queryTransactionToolbar"));
        auto *txStatus = pane.findChild<QLabel *>(QStringLiteral("queryTransactionStatus"));
        auto *autoCommit = pane.findChild<QCheckBox *>(QStringLiteral("queryAutoCommit"));
        auto *continueOnError = pane.findChild<QCheckBox *>(QStringLiteral("queryContinueOnError"));
        auto *cmdBtn = pane.findChild<QToolButton *>(QStringLiteral("searchQuickCommands"));
        QVERIFY(txBar && txStatus && autoCommit && continueOnError && cmdBtn && pane.resultTabs && pane.planView);
        const int planIdx = pane.resultTabs->indexOf(pane.planView);
        const int problemsIdx = pane.resultTabs->indexOf(pane.problemsPane);
        QVERIFY(planIdx >= 0 && problemsIdx >= 0);

        pane.setConnectionCapabilities(K::PostgreSQL, true, false);
        QVERIFY(!txBar->isHidden());
        QVERIFY(!autoCommit->isHidden());
        QCOMPARE(pane.format->text(), QStringLiteral("格式化 SQL"));
        QCOMPARE(pane.explain->text(), QStringLiteral("解释"));
        QCOMPARE(pane.resultTabs->tabText(planIdx), QStringLiteral("执行计划视图"));
        QVERIFY(pane.resultTabs->isTabVisible(planIdx));
        QVERIFY(pane.resultTabs->isTabVisible(problemsIdx));
        QVERIFY(!pane.resultTabs->isTabVisible(pane.resultTabs->indexOf(pane.analysis)));
        QVERIFY(!pane.resultTabs->isTabVisible(pane.resultTabs->indexOf(pane.astView)));
        QVERIFY(!pane.resultTabs->isTabVisible(pane.resultTabs->indexOf(pane.generatedSql->parentWidget())));
        QVERIFY(cmdBtn->isHidden());

        pane.setConnectionCapabilities(K::Cassandra, false, false, QStringLiteral("LOCAL_QUORUM"));
        QVERIFY(!txBar->isHidden());
        QVERIFY(autoCommit->isHidden());
        QVERIFY(!continueOnError->isHidden());
        QCOMPARE(txStatus->text(), QStringLiteral("CQL 原生会话 · 无多语句事务"));
        QCOMPARE(pane.format->text(), QStringLiteral("格式化 CQL"));
        QCOMPARE(pane.explain->text(), QStringLiteral("查询追踪"));
        QCOMPARE(pane.resultTabs->tabText(planIdx), QStringLiteral("查询追踪视图"));
        QVERIFY(pane.resultTabs->isTabVisible(planIdx));
        QVERIFY(!pane.optimize->property("overflowExcluded").toBool());
        QCOMPARE(pane.optimize->text(), QStringLiteral("CQL 体检"));
        auto *cqlSel = pane.findChild<QWidget *>(QStringLiteral("cqlConsistencySelector"));
        QVERIFY(cqlSel && !cqlSel->isHidden());

        pane.setConnectionCapabilities(K::ClickHouse, false, false);
        QVERIFY(!txBar->isHidden());
        QVERIFY(autoCommit->isHidden());
        QCOMPARE(txStatus->text(), QStringLiteral("无事务会话"));
        QVERIFY(!pane.explain->property("overflowExcluded").toBool());

        pane.setConnectionCapabilities(K::Elasticsearch, false, false);
        QVERIFY(txBar->isHidden());
        QVERIFY(pane.runStatement->isHidden());
        QCOMPARE(pane.format->text(), QStringLiteral("格式化 JSON"));
        QVERIFY(!cmdBtn->isHidden());
        QVERIFY(cmdBtn->menu() && !cmdBtn->menu()->actions().isEmpty());
        QVERIFY(!pane.resultTabs->isTabVisible(planIdx));
        QVERIFY(!pane.resultTabs->isTabVisible(problemsIdx));

        pane.setConnectionCapabilities(K::MongoDb, false, false);
        QVERIFY(txBar->isHidden());
        QVERIFY(pane.runStatement->isHidden());
        QCOMPARE(pane.format->text(), QStringLiteral("格式化 JSON"));
        QVERIFY(!cmdBtn->isHidden());
        QVERIFY(cmdBtn->menu() && !cmdBtn->menu()->actions().isEmpty());
        QVERIFY(pane.resultTabs->isTabVisible(planIdx));
        QVERIFY(!pane.resultTabs->isTabVisible(problemsIdx));

        pane.setConnectionCapabilities(K::Qdrant, false, false);
        QVERIFY(txBar->isHidden());
        QVERIFY(pane.runStatement->isHidden());
        QVERIFY(!cmdBtn->isHidden());
        QVERIFY(cmdBtn->menu() && !cmdBtn->menu()->actions().isEmpty());
        QVERIFY(pane.explain->property("overflowExcluded").toBool());

        pane.setConnectionCapabilities(K::Neo4j, false, false);
        QVERIFY(!txBar->isHidden());
        QVERIFY(autoCommit->isHidden());
        QCOMPARE(txStatus->text(), QStringLiteral("图查询会话"));
        QVERIFY(!cmdBtn->isHidden());
        QVERIFY(cmdBtn->menu() && !cmdBtn->menu()->actions().isEmpty());
        QVERIFY(!pane.resultTabs->isTabVisible(problemsIdx));

        pane.setConnectionCapabilities(K::InfluxDb, false, false);
        QVERIFY(!txBar->isHidden());
        QVERIFY(autoCommit->isHidden());
        QCOMPARE(txStatus->text(), QStringLiteral("时序查询会话"));
        QVERIFY(!cmdBtn->isHidden());
        QVERIFY(cmdBtn->menu() && !cmdBtn->menu()->actions().isEmpty());
        QVERIFY(!pane.resultTabs->isTabVisible(problemsIdx));

        pane.setConnectionCapabilities(K::Kafka, false, false);
        QVERIFY(txBar->isHidden());
        QVERIFY(pane.runStatement->isHidden());
        QVERIFY(!pane.resultTabs->isTabVisible(problemsIdx));
    }

    void generalizedJsonAndLwtResultSurface() {
        using K = quesail::DatabaseKind;
        const auto pg = makeProfile(QStringLiteral("pg"), QStringLiteral("PG"), K::PostgreSQL);
        QueryPane pane({pg}, quesail::WorkspaceTabKind::Query);
        auto *viewBar = pane.findChild<QWidget *>(QStringLiteral("mongoViewSwitchBar"));
        auto *btnJson = pane.findChild<QToolButton *>(QStringLiteral("mongoViewJson"));
        auto *jsonPanel = pane.findChild<QWidget *>(QStringLiteral("mongoJsonPanel"));
        auto *jsonStatus = pane.findChild<QLabel *>(QStringLiteral("mongoJsonStatus"));
        QVERIFY(viewBar && btnJson && jsonPanel && jsonStatus);

        for (K kind : {K::Elasticsearch, K::Qdrant, K::CouchDb, K::Neo4j}) {
            pane.setConnectionCapabilities(kind, false, false);
            QVERIFY(!viewBar->isHidden());
            btnJson->click();
            QVERIFY(!jsonPanel->isHidden());
            QCOMPARE(jsonStatus->text(), QStringLiteral("当前页暂无结果"));
        }

        pane.setConnectionCapabilities(K::MongoDb, false, false);
        QVERIFY(!viewBar->isHidden());
        btnJson->click();
        QVERIFY(!jsonPanel->isHidden());
        QCOMPARE(jsonStatus->text(), QStringLiteral("当前页暂无文档"));

        quesail::QueryResult lwtFalse;
        lwtFalse.columns = QStringList{QStringLiteral("[applied]"), QStringLiteral("id")};
        lwtFalse.rows.push_back(QVector<QVariant>{false, 1});
        QVERIFY(!quesail::detectQueryResultSurfaceNotice(K::Cassandra, lwtFalse).isEmpty());
        QVERIFY(quesail::detectQueryResultSurfaceNotice(K::PostgreSQL, lwtFalse).isEmpty());

        quesail::QueryResult lwtTrue;
        lwtTrue.columns = QStringList{QStringLiteral("[applied]"), QStringLiteral("id")};
        lwtTrue.rows.push_back(QVector<QVariant>{true, 1});
        QVERIFY(quesail::detectQueryResultSurfaceNotice(K::Cassandra, lwtTrue).isEmpty());

        quesail::QueryResult tsResult;
        tsResult.columns = QStringList{QStringLiteral("time"), QStringLiteral("value")};
        tsResult.rows.push_back(QVector<QVariant>{QStringLiteral("2026-01-01T00:00:00Z"), 42.0});
        QVERIFY(quesail::shouldPreferChartTab(quesail::querySurfaceSpec(K::InfluxDb, false, false, false), tsResult));
        QVERIFY(quesail::shouldPreferChartTab(quesail::querySurfaceSpec(K::VictoriaMetrics, false, false, false), tsResult));
        QVERIFY(!quesail::shouldPreferChartTab(quesail::querySurfaceSpec(K::PostgreSQL, false, true, true), tsResult));
    }

    void cqlBatchSplittingAndValidation() {
        const std::string logged =
            "BEGIN BATCH\n"
            "  INSERT INTO users (id, name) VALUES (1, 'a');\n"
            "  UPDATE users SET name = 'b' WHERE id = 1;\n"
            "APPLY BATCH;\n"
            "SELECT * FROM users;";
        const auto spans = quesail::sql::splitStatements(logged, quesail::sql::Dialect::Cassandra);
        QCOMPARE(int(spans.size()), 2);
        QVERIFY(spans[0].compound);
        QVERIFY(!spans[1].compound);

        std::string err;
        for (const std::string &kind : {std::string("BEGIN BATCH"),
                                        std::string("begin unlogged batch"),
                                        std::string("BEGIN /* comment */ COUNTER BATCH")}) {
            const std::string single = kind + "\n  INSERT INTO t (k, v) VALUES (1, 'x');\n  DELETE FROM t WHERE k = 2;\nAPPLY BATCH;";
            const auto s = quesail::sql::splitStatements(single, quesail::sql::Dialect::Cassandra);
            QCOMPARE(int(s.size()), 1);
            QVERIFY(s[0].compound);
            err.clear();
            QVERIFY2(quesail::sql::isSingleStatement(single, quesail::sql::Dialect::Cassandra, err), err.c_str());
        }

        const std::string twoBatches =
            "BEGIN BATCH INSERT INTO t (k) VALUES (1); APPLY BATCH; "
            "BEGIN BATCH INSERT INTO t (k) VALUES (2); APPLY BATCH;";
        QVERIFY(!quesail::sql::isSingleStatement(twoBatches, quesail::sql::Dialect::Cassandra, err));

        bool threw = false;
        try {
            (void)quesail::sql::splitStatements("BEGIN BATCH INSERT INTO t (k) VALUES (1);",
                                                quesail::sql::Dialect::Cassandra);
        } catch (const std::exception &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    void mqNewQueryRoutesToMqWorkbench() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto kafka = makeProfile(QStringLiteral("kafka-1"), QStringLiteral("Kafka Local"), quesail::DatabaseKind::Kafka);
        quesail::ProfileStore(quesail::localStorePath(dir.path())).save({kafka});

        MainWindow window(dir.path());
        window.resize(1100, 760);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);

        window.newQuery({}, kafka.id, {});
        QVERIFY(qobject_cast<MqWorkbenchPane *>(tabs->currentWidget()) != nullptr);

        window.newQuery({}, kafka.id, {}, quesail::WorkspaceTabKind::Query, {}, /*forceSqlEditor=*/true);
        auto *pane = qobject_cast<QueryPane *>(tabs->currentWidget());
        QVERIFY(pane != nullptr);
        QVERIFY(pane->findChild<QWidget *>(QStringLiteral("queryTransactionToolbar"))->isHidden());
        QVERIFY(pane->runStatement->isHidden());
        window.close();
    }

    void exhaustiveDatabaseKindSurfaceInvariants() {
        using K = quesail::DatabaseKind;
        int checkedCount = 0;
        for (const K kind : quesail::allDatabaseKinds()) {
            if (kind == K::Unknown || quesail::isNonDatabaseConnection(kind))
                continue;
            ++checkedCount;
            const bool hasCompiler = quesail::hasQuerySurfaceCompiler(kind);
            for (const bool httpEnabled : {false, true}) {
                for (const bool txSupported : {false, true}) {
                    const auto spec = quesail::querySurfaceSpec(kind, httpEnabled, txSupported, hasCompiler);
                    QVERIFY(!spec.languageName.isEmpty());
                    QVERIFY(!spec.openScriptActionKey.isEmpty());
                    QVERIFY(!spec.saveScriptActionKey.isEmpty());
                    QVERIFY(!spec.formatActionKey.isEmpty());
                    QVERIFY(!spec.optimizeActionKey.isEmpty());
                    QVERIFY(!spec.explainedResultTabTitleKey.isEmpty());
                    if (!httpEnabled)
                        QVERIFY(!quesail::querySessionStatusText(kind, false, false).contains(QStringLiteral("HTTP")));
                    if (!txSupported)
                        QVERIFY(!spec.showAcidTransactionControls);
                    QCOMPARE(spec.diagnostic != quesail::QueryDiagnosticMode::None, spec.supportsPlanTab);
                    if (spec.diagnostic != quesail::QueryDiagnosticMode::None) {
                        QVERIFY(!spec.diagnosticActionKey.isEmpty());
                        QVERIFY(!spec.planTabTitleKey.isEmpty());
                    }
                    if (spec.workbenchKind != quesail::QueryWorkbenchKind::None) {
                        QVERIFY(!spec.workbenchActionKey.isEmpty());
                        QVERIFY(!spec.workbenchObjectName.isEmpty());
                    }
                    if (quesail::isCommandDatabase(kind) && kind != K::InfluxDb3) {
                        QVERIFY(!spec.supportsAst);
                        QVERIFY(!spec.supportsSqlResultTabs);
                    }
                    if (spec.supportsJsonResultView) {
                        QVERIFY(spec.defaultJsonResultViewMode == QLatin1String("table") ||
                                spec.defaultJsonResultViewMode == QLatin1String("document") ||
                                spec.defaultJsonResultViewMode == QLatin1String("json"));
                    }
                }
            }
        }
        QVERIFY(checkedCount >= 80);

        for (const K kvKind : {K::Etcd, K::EtcdV2, K::ZooKeeper, K::Consul, K::Nacos})
            QVERIFY(quesail::baseNodeActions(QStringLiteral("connection"), true, kvKind).contains(quesail::NodeAction::OpenKvBrowser));
        for (const K nonKv : {K::PostgreSQL, K::MySQL, K::Redis})
            QVERIFY(!quesail::baseNodeActions(QStringLiteral("connection"), true, nonKv).contains(quesail::NodeAction::OpenKvBrowser));
    }

    void queryDialectSelectorIsScopedToMultiDialectDrivers() {
        using K = quesail::DatabaseKind;
        QVERIFY(quesail::querySurfaceSpec(K::Kyuubi, false, false, true).supportsDialectSelector);
        for (const K single : {K::MySQL, K::PostgreSQL, K::Oracle, K::SQLServer, K::Hive, K::SparkSql, K::Dameng})
            QVERIFY(!quesail::querySurfaceSpec(single, false, true, true).supportsDialectSelector);

        QWidget pane;
        QWidget toolbar(&pane);
        auto *layout = new QHBoxLayout(&toolbar);
        quesail::attachQueryDialectControl(&pane, &toolbar, layout);
        auto *selector = pane.findChild<QComboBox *>(QStringLiteral("queryDialectSelector"));
        QVERIFY(selector != nullptr);

        quesail::ConnectionProfile kyuubi;
        kyuubi.id = QStringLiteral("k1");
        kyuubi.driver = K::Kyuubi;
        kyuubi.jdbcConnectionUrl = QStringLiteral("jdbc:kyuubi://zk1:2181/iceberg;serviceDiscoveryMode=zooKeeper");
        quesail::syncQueryDialectControl(&pane, kyuubi, true);
        QVERIFY(!selector->isHidden());
        QVERIFY(selector->findData(QStringLiteral("sparksql")) > 0);
        selector->setCurrentIndex(selector->findData(QStringLiteral("sparksql")));
        pane.setProperty("queryDialectOverride", QStringLiteral("sparksql"));
        QCOMPARE(quesail::currentQueryDialectOverride(&pane), QStringLiteral("sparksql"));

        // Switching to another connection resets the temporary override.
        quesail::ConnectionProfile kyuubi2 = kyuubi;
        kyuubi2.id = QStringLiteral("k2");
        quesail::syncQueryDialectControl(&pane, kyuubi2, true);
        QCOMPARE(quesail::currentQueryDialectOverride(&pane), QString{});

        // Non-multi-dialect drivers hide the selector.
        quesail::ConnectionProfile pg;
        pg.id = QStringLiteral("pg1");
        pg.driver = K::PostgreSQL;
        quesail::syncQueryDialectControl(&pane, pg, true);
        QVERIFY(selector->isHidden());
    }
};

QTEST_MAIN(QuerySurfaceSpecTest)
#include "query_surface_spec_test.moc"
