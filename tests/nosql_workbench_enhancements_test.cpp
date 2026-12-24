// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "kv_browser_pane.hpp"
#include "main_window.hpp"
#include "mongo_workbench_pane.hpp"
#include "nosql_editor_completion.hpp"
#include "query_pane.hpp"
#include "query_pane_ts_bar.hpp"
#include "query_result_surface.hpp"
#include "query_surface_spec.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_cursor_paging.hpp"
#include "result_model.hpp"
#include "search_workbench_pane.hpp"

#include <QApplication>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPlainTextEdit>
#include <QSettings>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>

namespace {

quesail::ConnectionProfile makeConn(const QString &id,
                                    const QString &name,
                                    quesail::DatabaseKind driver) {
    quesail::ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = driver;
    p.host = QStringLiteral("127.0.0.1");
    p.credentialSource = quesail::CredentialSource::Passwordless;
    if (driver == quesail::DatabaseKind::Elasticsearch) p.port = 9200;
    else if (driver == quesail::DatabaseKind::MongoDb) p.port = 27017;
    else if (driver == quesail::DatabaseKind::Etcd) p.port = 2379;
    return p;
}

} // namespace

class NoSqlWorkbenchEnhancementsTest : public QObject {
    Q_OBJECT
private slots:
    void item1LabelsUnifiedWorkbenchAndPreference() {
        using K = quesail::DatabaseKind;
        const auto pg = makeConn(QStringLiteral("pg-1"), QStringLiteral("PG"), K::PostgreSQL);
        QueryPane pane({pg}, quesail::WorkspaceTabKind::Query);
        pane.profileId = pg.id;

        auto *openBtn = pane.findChild<QToolButton *>(QStringLiteral("openSqlFile"));
        auto *saveBtn = pane.findChild<QToolButton *>(QStringLiteral("saveSqlFile"));
        QVERIFY(openBtn && saveBtn && pane.optimize);

        pane.setConnectionCapabilities(K::Cassandra, false, false);
        QCOMPARE(openBtn->text(), QStringLiteral("打开 CQL"));
        QCOMPARE(saveBtn->text(), QStringLiteral("保存 CQL"));
        QCOMPARE(pane.optimize->text(), QStringLiteral("CQL 体检"));
        QVERIFY(!pane.optimize->property("overflowExcluded").toBool());

        pane.setConnectionCapabilities(K::Elasticsearch, false, false);
        QCOMPARE(openBtn->text(), QStringLiteral("打开 JSON"));
        QCOMPARE(saveBtn->text(), QStringLiteral("保存 JSON"));
        auto *esWb = pane.findChild<QToolButton *>(QStringLiteral("openSearchWorkbench"));
        QVERIFY(esWb && !esWb->property("overflowExcluded").toBool());
        QCOMPARE(esWb->text(), QStringLiteral("搜索工作台"));

        pane.setConnectionCapabilities(K::MongoDb, false, false);
        auto *mongoWb = pane.findChild<QToolButton *>(QStringLiteral("openMongoWorkbench"));
        QVERIFY(mongoWb && mongoWb == esWb);
        QCOMPARE(mongoWb->text(), QStringLiteral("MongoDB 工作台"));

        pane.setConnectionCapabilities(K::Etcd, false, false);
        auto *kvWb = pane.findChild<QToolButton *>(QStringLiteral("openKvBrowser"));
        QVERIFY(kvWb && kvWb == esWb);
        QCOMPARE(kvWb->text(), QStringLiteral("KV 浏览器"));

        pane.setConnectionCapabilities(K::Neo4j, false, false);
        QCOMPARE(openBtn->text(), QStringLiteral("打开脚本"));
        QCOMPARE(saveBtn->text(), QStringLiteral("保存脚本"));

        // Preference serialization round-trip
        ApplicationSettings s;
        QVERIFY(!s.preferDedicatedWorkbenchOnNewQuery);
        s.preferDedicatedWorkbenchOnNewQuery = true;
        const QByteArray exported = exportSanitizedSettingsBundle(s);
        ApplicationSettings imported;
        QVERIFY(importSanitizedSettingsBundle(exported, imported));
        QVERIFY(imported.preferDedicatedWorkbenchOnNewQuery);
    }

    void item1And2NewQueryRouting() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto es = makeConn(QStringLiteral("es-1"), QStringLiteral("ES"), quesail::DatabaseKind::Elasticsearch);
        const auto mongo = makeConn(QStringLiteral("mongo-1"), QStringLiteral("Mongo"), quesail::DatabaseKind::MongoDb);
        const auto etcd = makeConn(QStringLiteral("etcd-1"), QStringLiteral("Etcd"), quesail::DatabaseKind::Etcd);
        quesail::ProfileStore(quesail::localStorePath(dir.path())).save({es, mongo, etcd});

        MainWindow window(dir.path());
        window.resize(1100, 760);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);

        // Etcd defaults to KvBrowserPane; forceSqlEditor opens QueryPane
        window.newQuery({}, etcd.id, {});
        QVERIFY(qobject_cast<KvBrowserPane *>(tabs->currentWidget()) != nullptr);
        window.newQuery({}, etcd.id, {}, quesail::WorkspaceTabKind::Query, {}, /*forceSqlEditor=*/true);
        QVERIFY(qobject_cast<QueryPane *>(tabs->currentWidget()) != nullptr);

        // Default preference=false opens QueryPane for ES/Mongo
        window.preferences_.preferDedicatedWorkbenchOnNewQuery = false;
        window.newQuery({}, es.id, {});
        QVERIFY(qobject_cast<QueryPane *>(tabs->currentWidget()) != nullptr);

        // Preference=true opens SearchWorkbenchPane / MongoWorkbenchPane
        window.preferences_.preferDedicatedWorkbenchOnNewQuery = true;
        window.newQuery({}, es.id, {});
        QVERIFY(qobject_cast<SearchWorkbenchPane *>(tabs->currentWidget()) != nullptr);
        window.newQuery({}, mongo.id, {});
        QVERIFY(qobject_cast<MongoWorkbenchPane *>(tabs->currentWidget()) != nullptr);
        window.close();
    }

    void item2KvHelpersAndBrowserWidget() {
        using K = quesail::DatabaseKind;
        QVERIFY(quesail::supportsKvBrowser(K::Etcd));
        QVERIFY(quesail::supportsKvBrowser(K::EtcdV2));
        QVERIFY(quesail::supportsKvBrowser(K::ZooKeeper));
        QVERIFY(quesail::supportsKvBrowser(K::Consul));
        QVERIFY(quesail::supportsKvBrowser(K::Nacos));
        QVERIFY(!quesail::supportsKvBrowser(K::PostgreSQL));

        QVERIFY(quesail::kvListCommandJson(K::Etcd, QStringLiteral("/app/")).contains(QStringLiteral("\"prefix\":\"/app/\"")));
        QVERIFY(quesail::kvListCommandJson(K::ZooKeeper, QStringLiteral("/services")).contains(QStringLiteral("\"children\"")));
        QVERIFY(quesail::kvPutCommandJson(K::Nacos, QStringLiteral("app.yml"), QStringLiteral("a: 1"), QStringLiteral("PROD"))
                    .contains(QStringLiteral("publishConfig")));
        QVERIFY(quesail::kvDeleteCommandJson(K::Consul, QStringLiteral("cfg/a")).contains(QStringLiteral("\"delete\"")));

        quesail::QueryResult listRes;
        listRes.columns = QStringList{QStringLiteral("key"), QStringLiteral("value"), QStringLiteral("version")};
        listRes.rows.push_back(QVector<QVariant>{QStringLiteral("/app/db/host"), QStringLiteral("10.0.0.1"), QStringLiteral("3")});
        listRes.rows.push_back(QVector<QVariant>{QStringLiteral("/app/cache/url"), QStringLiteral("redis://127.0.0.1"), QStringLiteral("1")});
        const auto entries = quesail::parseKvListResult(K::Etcd, listRes);
        QCOMPARE(entries.size(), 2);
        QCOMPARE(quesail::splitKvTreeSegments(K::Etcd, entries.first()),
                 (QStringList{QStringLiteral("app"), QStringLiteral("db"), QStringLiteral("host")}));

        auto roEtcd = makeConn(QStringLiteral("etcd-ro"), QStringLiteral("Etcd RO"), K::Etcd);
        roEtcd.readOnly = true;
        quesail::QueryService service;
        KvBrowserPane browser(roEtcd, service, [&] { return roEtcd; }, {}, {});
        browser.populateEntries(entries);
        auto *tree = browser.findChild<QTreeWidget *>(QStringLiteral("kvKeyTree"));
        auto *saveBtn = browser.findChild<QToolButton *>(QStringLiteral("kvSaveBtn"));
        auto *newBtn = browser.findChild<QToolButton *>(QStringLiteral("kvNewKeyBtn"));
        QVERIFY(tree && saveBtn && newBtn);
        QCOMPARE(tree->topLevelItemCount(), 1);
        QVERIFY(!saveBtn->isEnabled());
        QVERIFY(!newBtn->isEnabled());

        browser.applyFilter(QStringLiteral("cache"));
        QCOMPARE(tree->topLevelItem(0)->childCount(), 1);
    }

    void item3CursorPagingInjectionAndExtraction() {
        using K = quesail::DatabaseKind;
        QVERIFY(quesail::supportsQueryCursorPaging(K::Cassandra));
        QVERIFY(quesail::supportsQueryCursorPaging(K::Elasticsearch));
        QVERIFY(quesail::supportsQueryCursorPaging(K::MongoDb));
        QVERIFY(quesail::supportsQueryCursorPaging(K::DynamoDb));

        const QString esCmd = QStringLiteral(R"({"operation":"search","index":"logs","body":{"size":2,"from":0,"sort":[{"ts":"desc"}]}})");
        const QString esInjected = quesail::injectCursorIntoCommand(K::Elasticsearch, esCmd, QByteArrayLiteral("[1700000000,\"doc-2\"]"));
        QVERIFY(esInjected.contains(QStringLiteral("search_after")));
        QVERIFY(!esInjected.contains(QStringLiteral("\"from\"")));

        quesail::QueryLimits limits;
        limits.maxRows = 2;
        quesail::QueryResult esRes;
        esRes.columns = QStringList{QStringLiteral("_id"), QStringLiteral("sort")};
        esRes.rows.push_back(QVector<QVariant>{QStringLiteral("1"), QStringLiteral("[10,\"a\"]")});
        esRes.rows.push_back(QVector<QVariant>{QStringLiteral("2"), QStringLiteral("[20,\"b\"]")});
        quesail::extractNextCursorFromResult(K::Elasticsearch, esCmd, limits, esRes);
        QCOMPARE(esRes.nextPageCursor, QByteArrayLiteral("[20,\"b\"]"));
        QCOMPARE(esRes.nextPageCursorKind, QStringLiteral("search_after"));

        const QString mongoCmd = QStringLiteral(R"({"find":"orders","limit":2})");
        const QString mongoNext = quesail::injectCursorIntoCommand(K::MongoDb, mongoCmd, QByteArrayLiteral("2"));
        QVERIFY(mongoNext.contains(QStringLiteral("\"skip\":2")));
        quesail::QueryResult mongoRes;
        mongoRes.columns = QStringList{QStringLiteral("_id")};
        mongoRes.rows.push_back(QVector<QVariant>{QStringLiteral("1")});
        mongoRes.rows.push_back(QVector<QVariant>{QStringLiteral("2")});
        quesail::extractNextCursorFromResult(K::MongoDb, mongoCmd, limits, mongoRes);
        QCOMPARE(mongoRes.nextPageCursor, QByteArrayLiteral("2"));
        QCOMPARE(mongoRes.nextPageCursorKind, QStringLiteral("mongo"));

        const QString dynCmd = QStringLiteral(R"({"operation":"scan","table":"items"})");
        const QString dynNext = quesail::injectCursorIntoCommand(K::DynamoDb, dynCmd, QByteArrayLiteral(R"({"pk":"42"})"));
        QVERIFY(dynNext.contains(QStringLiteral("exclusiveStartKey")));
        quesail::QueryResult dynRes;
        dynRes.columns = QStringList{QStringLiteral("pk"), QStringLiteral("LastEvaluatedKey")};
        dynRes.rows.push_back(QVector<QVariant>{QStringLiteral("42"), QStringLiteral(R"({"pk":"42"})")});
        quesail::extractNextCursorFromResult(K::DynamoDb, dynCmd, limits, dynRes);
        QCOMPARE(dynRes.nextPageCursorKind, QStringLiteral("dynamodb"));

        // QueryPane footer loadMoreCursorPage signal
        const auto cass = makeConn(QStringLiteral("cass-1"), QStringLiteral("Cass"), K::Cassandra);
        QueryPane pane({cass}, quesail::WorkspaceTabKind::Query);
        pane.setConnectionCapabilities(K::Cassandra, false, false);
        QSignalSpy spy(&pane, &QueryPane::loadNextCursorPageRequested);
        quesail::QueryOutcome outcome;
        outcome.result.columns = QStringList{QStringLiteral("id")};
        outcome.result.rows.push_back(QVector<QVariant>{1});
        outcome.result.nextPageCursor = QByteArrayLiteral("tok-123");
        outcome.results.push_back(outcome.result);
        pane.applyOutcome(outcome, QStringLiteral("OK"), &cass);
        auto *moreBtn = pane.findChild<QToolButton *>(QStringLiteral("loadMoreCursorPage"));
        QVERIFY(moreBtn && !moreBtn->isHidden() && moreBtn->isEnabled());
        moreBtn->click();
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.first().at(1).toByteArray(), QByteArrayLiteral("tok-123"));
    }

    void item4NoSqlFieldLevelCompletion() {
        auto meta = std::make_shared<quesail::MetadataSnapshot>();
        quesail::MetadataObject orders;
        orders.name = QStringLiteral("orders");
        orders.kind = QStringLiteral("collection");
        quesail::MetadataColumn statusCol;
        statusCol.name = QStringLiteral("status");
        statusCol.type = QStringLiteral("string");
        orders.columns.push_back(statusCol);
        meta->objects.push_back(orders);

        const QString mCol = QStringLiteral("{\"find\": \"ord");
        const auto mColRes = quesail::completeNoSqlQuery(quesail::DatabaseKind::MongoDb, mCol, int(mCol.size()), meta);
        QVERIFY(mColRes.has_value());
        bool foundOrders = false;
        for (const auto &it : mColRes->items)
            if (it.label == QLatin1String("orders")) foundOrders = true;
        QVERIFY(foundOrders);

        const QString mFilter = QStringLiteral("{\"find\": \"orders\", \"filter\": {\"stat");
        const auto mFilterRes = quesail::completeNoSqlQuery(quesail::DatabaseKind::MongoDb, mFilter, int(mFilter.size()), meta);
        QVERIFY(mFilterRes.has_value());
        bool foundStatus = false;
        for (const auto &it : mFilterRes->items)
            if (it.label == QLatin1String("status")) foundStatus = true;
        QVERIFY(foundStatus);

        const QString cypherLabel = QStringLiteral("MATCH (o:ord");
        const auto cRes = quesail::completeNoSqlQuery(quesail::DatabaseKind::Neo4j, cypherLabel, int(cypherLabel.size()), meta);
        QVERIFY(cRes.has_value());
        bool foundLabel = false;
        for (const auto &it : cRes->items)
            if (it.label == QLatin1String("orders")) foundLabel = true;
        QVERIFY(foundLabel);

        const QString cypherProp = QStringLiteral("MATCH (o:orders) RETURN o.stat");
        const auto pRes = quesail::completeNoSqlQuery(quesail::DatabaseKind::Neo4j, cypherProp, int(cypherProp.size()), meta);
        QVERIFY(pRes.has_value());
        bool foundProp = false;
        for (const auto &it : pRes->items)
            if (it.label == QLatin1String("status")) foundProp = true;
        QVERIFY(foundProp);

        EditorCompletionResult esResult;
        const QString esText = QStringLiteral(R"({"operation":"search","index":"orders","body":{"query":{"term":{"stat"}}}})");
        quesail::appendSearchMappingFieldCompletions(esText, QStringLiteral("stat"), 60, 64, true, true, meta, esResult);
        bool foundEsField = false;
        for (const auto &it : esResult.items)
            if (it.label == QLatin1String("status")) foundEsField = true;
        QVERIFY(foundEsField);
    }

    void item5JsonTreeVectorFoldingAndTsBar() {
        // Collapsible JSON tree with JSONPath
        QTreeWidget tree;
        quesail::populateQueryJsonTree(&tree, QStringLiteral(R"([{"user":{"name":"Alice","age":30}}])"));
        QCOMPARE(tree.topLevelItemCount(), 1);
        auto *rootItem = tree.topLevelItem(0);
        QCOMPARE(rootItem->data(0, Qt::UserRole + 1).toString(), QStringLiteral("$[0]"));
        auto *userItem = rootItem->child(0);
        QVERIFY(userItem != nullptr);
        QCOMPARE(userItem->text(0), QStringLiteral("user"));
        auto *nameItem = userItem->child(1);
        QVERIFY(nameItem != nullptr);
        QCOMPARE(nameItem->data(0, Qt::UserRole + 1).toString(), QStringLiteral("$[0].user.name"));
        QCOMPARE(nameItem->data(0, Qt::UserRole + 2).toString(), QStringLiteral("Alice"));

        // Vector folding in ResultModel while preserving raw Qt::UserRole
        QStringList dims;
        for (int i = 0; i < 16; ++i)
            dims << QString::number(i * 0.1, 'f', 1);
        const QString rawVec = QLatin1Char('[') + dims.join(QStringLiteral(", ")) + QLatin1Char(']');
        quesail::QueryResult vecRes;
        vecRes.columns = QStringList{QStringLiteral("embedding")};
        vecRes.columnTypes = QStringList{QStringLiteral("vector(16)")};
        vecRes.rows.push_back(QVector<QVariant>{rawVec});
        ResultModel model;
        model.setResult(vecRes);
        QCOMPARE(model.data(model.index(0, 0), Qt::DisplayRole).toString(), QStringLiteral("[vec: 16d]"));
        QCOMPARE(model.data(model.index(0, 0), Qt::UserRole).toString(), rawVec);
        QVERIFY(model.data(model.index(0, 0), Qt::ToolTipRole).toString().contains(QStringLiteral("16")));

        // Time-series quick bar visibility & range rewriting
        const auto influx = makeConn(QStringLiteral("inf-1"), QStringLiteral("Influx"), quesail::DatabaseKind::InfluxDb);
        QueryPane pane({influx}, quesail::WorkspaceTabKind::Query);
        auto *rangeSel = pane.findChild<QComboBox *>(QStringLiteral("tsTimeRangeSelector"));
        auto *refreshSel = pane.findChild<QComboBox *>(QStringLiteral("tsAutoRefreshSelector"));
        QVERIFY(rangeSel && refreshSel);

        pane.setConnectionCapabilities(quesail::DatabaseKind::InfluxDb, false, false);
        QVERIFY(!rangeSel->isHidden());
        QVERIFY(!refreshSel->isHidden());

        pane.setConnectionCapabilities(quesail::DatabaseKind::PostgreSQL, true, false);
        QVERIFY(rangeSel->isHidden());
        QVERIFY(refreshSel->isHidden());

        QCOMPARE(quesail::applyTimeSeriesRangeToQuery(
                     quesail::DatabaseKind::InfluxDb,
                     QStringLiteral("from(bucket: \"b\") |> range(start: -1h)"),
                     QStringLiteral("24h")),
                 QStringLiteral("from(bucket: \"b\") |> range(start: -24h)"));
        QCOMPARE(quesail::applyTimeSeriesRangeToQuery(
                     quesail::DatabaseKind::VictoriaMetrics,
                     QStringLiteral("rate(http_requests_total[5m])"),
                     QStringLiteral("6h")),
                 QStringLiteral("rate(http_requests_total[6h])"));
        QCOMPARE(quesail::applyTimeSeriesRangeToQuery(
                     quesail::DatabaseKind::Tdengine,
                     QStringLiteral("SELECT * FROM m WHERE ts > now() - 1h"),
                     QStringLiteral("7d")),
                 QStringLiteral("SELECT * FROM m WHERE ts > now() - 7d"));
    }
};

QTEST_MAIN(NoSqlWorkbenchEnhancementsTest)
#include "nosql_workbench_enhancements_test.moc"
