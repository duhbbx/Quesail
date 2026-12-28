// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "catalog_surface_spec.hpp"
#include "data_pane.hpp"
#include "data_pane_json_view.hpp"
#include "data_surface_spec.hpp"
#include "editor.hpp"
#include "kv_browser_export.hpp"
#include "kv_browser_pane.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "nosql_syntax_highlighter.hpp"
#include "query_pane.hpp"
#include "quesail/database_types.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QComboBox>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>

using namespace quesail;

class MultiEngineSurfaceTest final : public QObject {
    Q_OBJECT
private slots:
    void exhaustiveDataSurfaceSpecInvariants();
    void dataPaneJsonSurfaceVectorFoldingAndCursorPaging();
    void queryScopeAndCatalogActivationSpec();
    void nonSqlSyntaxHighlightingAllLanguages();
    void kvBrowserExportAndDiff();
    void allDatabaseKindsPreserveNavigationScopeAndSchema();
};

void MultiEngineSurfaceTest::exhaustiveDataSurfaceSpecInvariants() {
    CatalogNode tbl;
    tbl.kind = QStringLiteral("table");
    tbl.object = QStringLiteral("items");

    const auto kinds = allDatabaseKinds();
    QVERIFY(!kinds.isEmpty());
    for (DatabaseKind kind : kinds) {
        const auto spec = dataSurfaceSpec(kind, tbl, false, false);
        QVERIFY(!spec.criteriaButtonLabelKey.isEmpty());
        QVERIFY(!spec.filterPlaceholderKey.isEmpty());
        QVERIFY(!spec.viewQueryButtonLabelKey.isEmpty());
        QVERIFY(!spec.pageSizes.isEmpty());
        if (isCqlFamily(kind)) {
            QCOMPARE(spec.pagingStyle, DataPagingStyle::CqlCursor);
            QVERIFY(spec.hideBasicFilterBar);
            QCOMPARE(spec.criteriaButtonLabelKey, QStringLiteral("分区筛选与排序"));
            QCOMPARE(spec.viewQueryButtonLabelKey, QStringLiteral("查看 CQL"));
            QVERIFY(!spec.supportsNewTableQuery);
        } else {
            QVERIFY(!spec.hideBasicFilterBar);
            QCOMPARE(spec.viewQueryButtonLabelKey, QStringLiteral("查看 SQL"));
        }
        if (isMongoFamily(kind) || isGraphDatabase(kind)) {
            QCOMPARE(spec.resultViewMode, DataResultViewMode::TableOrJson);
            QVERIFY(!spec.supportsNewTableQuery);
        }
        if (kind == DatabaseKind::Elasticsearch || kind == DatabaseKind::Qdrant ||
            kind == DatabaseKind::DynamoDb || kind == DatabaseKind::CouchDb) {
            QCOMPARE(spec.resultViewMode, DataResultViewMode::TableOrJson);
        }
        if (kind == DatabaseKind::MySQL || kind == DatabaseKind::PostgreSQL ||
            kind == DatabaseKind::SQLite) {
            QCOMPARE(spec.resultViewMode, DataResultViewMode::TableOnly);
            QVERIFY(spec.supportsNewTableQuery);
        }
    }

    CatalogNode cdc = tbl;
    cdc.tableProperties.insert(QStringLiteral("scyllaCdcLog"), true);
    QVERIFY(dataSurfaceSpec(DatabaseKind::ScyllaDb, cdc, false, false).hideWriteButtons);
    QVERIFY(dataSurfaceSpec(DatabaseKind::Cassandra, tbl, true, false).hideWriteButtons);
}

void MultiEngineSurfaceTest::dataPaneJsonSurfaceVectorFoldingAndCursorPaging() {
    DataPageResult page;
    page.schema.node.kind = QStringLiteral("table");
    page.schema.node.object = QStringLiteral("docs");
    page.schema.columns = {
        TableColumn{QStringLiteral("_id"), QStringLiteral("_id"), QStringLiteral("string")},
        TableColumn{QStringLiteral("payload"), QStringLiteral("payload"), QStringLiteral("json")},
        TableColumn{QStringLiteral("embedding"), QStringLiteral("embedding"), QStringLiteral("vector")},
    };
    page.result.columns = QStringList{
        QStringLiteral("_id"),
        QStringLiteral("payload"),
        QStringLiteral("embedding"),
    };
    page.result.rows = {
        {QStringLiteral("doc-1"),
         QStringLiteral("{\"user\":{\"name\":\"Alice\"},\"score\":42}"),
         QStringLiteral("[0.1, 0.2, 0.3, 0.4, 0.5, 0.6, 0.7, 0.8]")},
    };
    page.result.nextPageCursor = QByteArray("opaque-cursor-1");

    const QString jsonText = formatDataPageResultJson(page);
    QVERIFY(jsonText.contains(QStringLiteral("\"name\": \"Alice\"")));
    QVERIFY(jsonText.contains(QStringLiteral("\"score\": 42")));

    DataJsonSurfaceWidget jsonView;
    jsonView.setPageData(page);
    auto *tree = jsonView.findChild<QTreeWidget *>(QStringLiteral("dataJsonTree"));
    auto *text = jsonView.findChild<QPlainTextEdit *>(QStringLiteral("dataJsonText"));
    QVERIFY(tree && text);
    QCOMPARE(tree->topLevelItemCount(), 1);
    QVERIFY(jsonView.isTreeMode());
    auto *root = tree->topLevelItem(0);
    QVERIFY(root && root->childCount() >= 3);
    tree->setCurrentItem(root->child(2));
    QCOMPARE(jsonView.selectedJsonPath(), QStringLiteral("$[0].payload"));
    jsonView.showTextMode();
    QVERIFY(!jsonView.isTreeMode());
    QVERIFY(text->toPlainText().contains(QStringLiteral("doc-1")));

    // Vector folding in DataGridModel preserves raw EditRole while folding DisplayRole.
    DataGridModel model;
    model.setPage(page);
    const QModelIndex vecIdx = model.index(0, 2);
    QCOMPARE(model.data(vecIdx, Qt::DisplayRole).toString(), QStringLiteral("[vec: 8d]"));
    QVERIFY(model.data(vecIdx, Qt::ToolTipRole).toString().contains(QStringLiteral("8")));
    QVERIFY(model.data(vecIdx, Qt::EditRole).toString().startsWith(QLatin1Char('[')));

    // Cursor pagination text includes cursor marker.
    const QString progress = formatDataPageProgressText(2, 100, -1, true);
    QVERIFY(progress.contains(QStringLiteral("2")));
    QVERIFY(progress.contains(QStringLiteral("游标分页")));

    // DataPane wires JSON view toggle for MongoDB and hides it for SQLite.
    QueryService service;
    ConnectionProfile mongo;
    mongo.id = QStringLiteral("m1");
    mongo.driver = DatabaseKind::MongoDb;
    CatalogNode coll;
    coll.kind = QStringLiteral("mongoCollection");
    coll.database = QStringLiteral("app");
    coll.object = QStringLiteral("orders");
    DataPane mongoPane(mongo, coll, service, [&] { return std::optional<ConnectionProfile>(mongo); });
    auto *toggle = mongoPane.findChild<QToolButton *>(QStringLiteral("dataJsonViewToggle"));
    auto *stack = mongoPane.findChild<QStackedWidget *>(QStringLiteral("dataViewStack"));
    QVERIFY(toggle && stack);
    QCOMPARE(stack->currentIndex(), 0);
    toggle->setChecked(true);
    QCOMPARE(stack->currentIndex(), 1);
    auto *surface = mongoPane.findChild<DataJsonSurfaceWidget *>(QStringLiteral("dataJsonSurface"));
    QVERIFY(surface);
    auto *tableBtn = surface->findChild<QToolButton *>(QStringLiteral("dataViewModeTable"));
    QVERIFY(tableBtn);
    tableBtn->click();
    QVERIFY(!toggle->isChecked());
    QCOMPARE(stack->currentIndex(), 0);

    ConnectionProfile sqlite;
    sqlite.id = QStringLiteral("s1");
    sqlite.driver = DatabaseKind::SQLite;
    sqlite.database = QStringLiteral(":memory:");
    CatalogNode tbl;
    tbl.kind = QStringLiteral("table");
    tbl.object = QStringLiteral("users");
    DataPane sqlitePane(sqlite, tbl, service, [&] { return std::optional<ConnectionProfile>(sqlite); });
    QVERIFY(!sqlitePane.findChild<QToolButton *>(QStringLiteral("dataJsonViewToggle")));
}

void MultiEngineSurfaceTest::queryScopeAndCatalogActivationSpec() {
    ConnectionProfile pg;
    pg.driver = DatabaseKind::PostgreSQL;
    pg.database = QStringLiteral("postgres");
    QVERIFY(queryTransactionsSupported(pg));
    const auto pgScope = queryScopeSpec(pg, true);
    QVERIFY(pgScope.schemaOnDatabase);
    QVERIFY(pgScope.primarySelectable);
    QVERIFY(pgScope.secondarySelectable);
    QVERIFY(opensQueryOnNamespaceExpand(pg.driver));

    ConnectionProfile mysql;
    mysql.driver = DatabaseKind::MySQL;
    const auto mysqlScope = queryScopeSpec(mysql, true);
    QVERIFY(!mysqlScope.secondarySelectable);
    QVERIFY(mysqlScope.secondaryHelpKey.contains(QStringLiteral("MySQL")));

    ConnectionProfile mongo;
    mongo.driver = DatabaseKind::MongoDb;
    QVERIFY(!queryTransactionsSupported(mongo));

    ConnectionProfile nacos;
    nacos.driver = DatabaseKind::Nacos;
    QCOMPARE(queryCatalogRequestNodeKind(nacos, false), QStringLiteral("nacosNamespaces"));
    QCOMPARE(queryCatalogLoadingStatusKey(nacos.driver, false), QStringLiteral("正在读取命名空间…"));

    ConnectionProfile consul;
    consul.driver = DatabaseKind::Consul;
    const auto consulScope = queryScopeSpec(consul, true);
    QVERIFY(!consulScope.primaryVisible);

    ConnectionProfile spark;
    spark.driver = DatabaseKind::SparkSql;
    QCOMPARE(defaultPrimaryDatabaseForConnection(spark), QStringLiteral("spark_catalog"));

    ConnectionProfile redis;
    redis.driver = DatabaseKind::Redis;
    QVERIFY(!opensQueryOnNamespaceExpand(redis.driver));

    ConnectionProfile httpPg = pg;
    httpPg.http.enabled = true;
    QVERIFY(!queryTransactionsSupported(httpPg));
    QVERIFY(queryScopeSpec(httpPg, true).clearSchema);

    // Double-click activation routing
    CatalogNode node;
    node.kind = QStringLiteral("table");
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::PostgreSQL, false), CatalogActivationAction::PreviewNode);
    node.kind = QStringLiteral("mongoCollection");
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::MongoDb, false), CatalogActivationAction::PreviewNode);
    node.kind = QStringLiteral("trigger");
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::PostgreSQL, true), CatalogActivationAction::OpenSource);
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::SQLite, false), CatalogActivationAction::OpenTableChild);
    node.kind = QStringLiteral("function");
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::MySQL, false), CatalogActivationAction::OpenSource);
    node.kind = QStringLiteral("querySnippet");
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::MySQL, false), CatalogActivationAction::OpenSnippet);
    node.kind = QStringLiteral("connection");
    node.expandable = false;
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::Ssh, false), CatalogActivationAction::ExpandAndOpenSsh);
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::SQLite, false), CatalogActivationAction::OpenConnection);
    node.expandable = true;
    QCOMPARE(resolveCatalogActivation(node, DatabaseKind::PostgreSQL, false), CatalogActivationAction::ToggleExpandAndOpenObjects);
    for (const QString &tsKind : QStringList{QStringLiteral("tablespaces"), QStringLiteral("filegroups"),
                                             QStringLiteral("tablespace"), QStringLiteral("filegroup")}) {
        node.kind = tsKind;
        QCOMPARE(resolveCatalogActivation(node, DatabaseKind::Dameng, false), CatalogActivationAction::OpenTablespaces);
    }
}

void MultiEngineSurfaceTest::nonSqlSyntaxHighlightingAllLanguages() {
    const auto ed = activeThemeSpec().editor;
    auto collectColors = [&](DatabaseKind kind, const QString &line) {
        QList<std::tuple<int, int, QString>> spans;
        const bool handled = highlightNonSqlBlock(kind, line, 0, ed, [&](int s, int l, const QColor &c) {
            spans.append({s, l, c.name()});
        });
        return std::pair<bool, QList<std::tuple<int, int, QString>>>{handled, spans};
    };

    const auto cypher = collectColors(DatabaseKind::Neo4j, QStringLiteral("MATCH (n:User) WHERE n.age > 18 RETURN count(n)"));
    QVERIFY(cypher.first);
    QVERIFY(!cypher.second.isEmpty());

    const auto ngql = collectColors(DatabaseKind::NebulaGraph, QStringLiteral("GO 2 STEPS FROM \"v1\" OVER follow YIELD $^.player.name | LIMIT 10"));
    QVERIFY(ngql.first);
    QVERIFY(!ngql.second.isEmpty());

    const auto prom = collectColors(DatabaseKind::VictoriaMetrics, QStringLiteral("sum by (env) (rate(http_requests_total{code=~\"5..\"}[5m]))"));
    QVERIFY(prom.first);
    QVERIFY(!prom.second.isEmpty());

    QCOMPARE(nonSqlHighlightLanguage(DatabaseKind::InfluxDb, QStringLiteral("from(bucket: \"telegraf\") |> range(start: -1h)")),
             NonSqlHighlightLanguage::Flux);
    QCOMPARE(nonSqlHighlightLanguage(DatabaseKind::InfluxDb, QStringLiteral("SELECT * FROM cpu LIMIT 10")),
             NonSqlHighlightLanguage::None);

    const auto flux = collectColors(DatabaseKind::InfluxDb, QStringLiteral("from(bucket: \"telegraf\") |> range(start: -1h) |> mean()"));
    QVERIFY(flux.first);
    QVERIFY(!flux.second.isEmpty());

    const auto esHttp = collectColors(DatabaseKind::Elasticsearch, QStringLiteral("POST /orders/_search?size=10"));
    QVERIFY(esHttp.first);
    QCOMPARE(esHttp.second.size(), 3);

    const auto mongo = collectColors(DatabaseKind::MongoDb, QStringLiteral("  \"$match\": { \"status\": \"paid\" }"));
    QVERIFY(mongo.first);
    bool foundFuncColor = false;
    const QString fnColor = QColor(ed.functionName).name();
    for (const auto &sp : mongo.second) {
        if (std::get<2>(sp) == fnColor)
            foundFuncColor = true;
    }
    QVERIFY(foundFuncColor);

    const auto redis = collectColors(DatabaseKind::Redis, QStringLiteral("EXPIRE \"session:1\" 300"));
    QVERIFY(redis.first);
    QCOMPARE(redis.second.size(), 3);

    QCOMPARE(nonSqlHighlightLanguage(DatabaseKind::PostgreSQL, QStringLiteral("SELECT 1")),
             NonSqlHighlightLanguage::None);
}

void MultiEngineSurfaceTest::kvBrowserExportAndDiff() {
    QVector<KvTreeEntry> entries;
    entries.push_back({QStringLiteral("app/name"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("quesail"), QStringLiteral("v1")});
    entries.push_back({QStringLiteral("app/multiline"), QStringLiteral("PROD_GROUP"), QStringLiteral("line1\nline2"), QStringLiteral("v2")});
    entries.push_back({QStringLiteral("app/port"), QStringLiteral("DEFAULT_GROUP"), QStringLiteral("8080"), QStringLiteral("v3")});

    const QString json = serializeKvEntries(entries, KvExportFormat::Json, DatabaseKind::Nacos);
    QJsonParseError err{};
    const auto doc = QJsonDocument::fromJson(json.toUtf8(), &err);
    QCOMPARE(err.error, QJsonParseError::NoError);
    QCOMPARE(doc.object().value(QStringLiteral("PROD_GROUP/app/multiline")).toString(),
             QStringLiteral("line1\nline2"));

    const QString yaml = serializeKvEntries(entries, KvExportFormat::Yaml, DatabaseKind::Etcd);
    QVERIFY(yaml.contains(QStringLiteral("app/name: quesail")));
    QVERIFY(yaml.contains(QStringLiteral("app/multiline: |\n  line1\n  line2")));
    QVERIFY(yaml.contains(QStringLiteral("app/port: \"8080\"")));

    const QString props = serializeKvEntries(entries, KvExportFormat::Properties, DatabaseKind::Consul);
    QVERIFY(props.contains(QStringLiteral("app/name=quesail")));
    QVERIFY(props.contains(QStringLiteral("app/multiline=line1\\nline2")));

    const auto diff = computeKvLineDiff(QStringLiteral("a\nb\nc"), QStringLiteral("a\nB\nc\nd"));
    int added = 0, removed = 0, equal = 0;
    for (const auto &line : diff) {
        if (line.kind == KvDiffLine::Kind::Added) ++added;
        else if (line.kind == KvDiffLine::Kind::Removed) ++removed;
        else ++equal;
    }
    QCOMPARE(equal, 2);
    QCOMPARE(removed, 1);
    QCOMPARE(added, 2);

    const QString unified = formatKvUnifiedDiff(QStringLiteral("left"), QStringLiteral("a\nb"),
                                                QStringLiteral("right"), QStringLiteral("a\nc"));
    QVERIFY(unified.contains(QStringLiteral("--- left")));
    QVERIFY(unified.contains(QStringLiteral("+++ right")));
    QVERIFY(unified.contains(QStringLiteral("- b")));
    QVERIFY(unified.contains(QStringLiteral("+ c")));

    // Wire check on KvBrowserPane
    QueryService service;
    ConnectionProfile etcd;
    etcd.id = QStringLiteral("e1");
    etcd.name = QStringLiteral("Local Etcd");
    etcd.driver = DatabaseKind::Etcd;
    KvBrowserPane pane(etcd, service, [&] { return std::optional<ConnectionProfile>(etcd); }, {}, {});
    auto *exportBtn = pane.findChild<QToolButton *>(QStringLiteral("kvExportBatchBtn"));
    auto *compareBtn = pane.findChild<QToolButton *>(QStringLiteral("kvCompareBtn"));
    QVERIFY(exportBtn && compareBtn);
    QVERIFY(!exportBtn->isEnabled());
    pane.populateEntries(entries);
    QVERIFY(exportBtn->isEnabled());
    QVERIFY(compareBtn->isEnabled());
    pane.applyFilter(QStringLiteral("port"));
    QCOMPARE(pane.visibleEntries().size(), 1);
    QVERIFY(pane.exportVisibleEntries(KvExportFormat::Properties).contains(QStringLiteral("app/port=8080")));
}

void MultiEngineSurfaceTest::allDatabaseKindsPreserveNavigationScopeAndSchema() {
    using K = DatabaseKind;
    for (const K kind : allDatabaseKinds()) {
        ConnectionProfile p;
        p.driver = kind;
        p.database = QStringLiteral("app");
        const auto spec = queryScopeSpec(p, true);
        if (spec.schemaOnly) {
            QVERIFY2(!spec.primaryVisible, qPrintable(databaseKindKey(kind)));
            QVERIFY2(!spec.clearSchema, qPrintable(databaseKindKey(kind)));
            QVERIFY2(spec.secondarySelectable, qPrintable(databaseKindKey(kind)));
        }
        if ((spec.schemaOnDatabase || spec.usesSchemaCatalogAtConnection) &&
            kind != K::Cache && !isSpanner(kind)) {
            QVERIFY2(!spec.clearSchema, qPrintable(databaseKindKey(kind)));
            QVERIFY2(spec.secondarySelectable, qPrintable(databaseKindKey(kind)));
        }
    }

    const QVector<K> schemaPreservingKinds{
        K::Dameng, K::YashanDb, K::SunDb, K::Oscar, K::Oracle, K::OceanBaseOracle,
        K::PostgreSQL, K::Kingbase, K::UxDb, K::OpenGauss, K::GaussDb, K::Db2,
        K::Snowflake, K::DatabricksSql, K::SapHana, K::Vertica, K::Exasol,
        K::Trino, K::DuckDb, K::Hive, K::SparkSql, K::Inceptor, K::ArgoDb,
        K::CustomJdbc, K::H2, K::Derby, K::HsqlDb
    };
    for (int i = 0; i < int(schemaPreservingKinds.size()); ++i) {
        const K kind = schemaPreservingKinds.at(i);
        ConnectionProfile p;
        p.driver = kind;
        p.database = QStringLiteral("app");
        const auto spec = queryScopeSpec(p, true);
        QVERIFY2(!spec.clearSchema, qPrintable(databaseKindKey(kind)));
        QVERIFY2(spec.secondarySelectable, qPrintable(databaseKindKey(kind)));
    }

    QCOMPARE(formatSessionSchemaSwitchSql(K::SapHana, QStringLiteral("TEST")),
             QStringLiteral("SET SCHEMA \"TEST\""));

    auto makeProf = [](const QString &id, K kind, const QString &db) {
        ConnectionProfile p;
        p.id = id;
        p.name = id;
        p.driver = kind;
        p.database = db;
        return p;
    };
    QCOMPARE(queryTabNamespaceName(makeProf(QStringLiteral("dm"), K::Dameng, {}), QStringLiteral("ignored"), QStringLiteral("TEST")),
             QStringLiteral("TEST"));
    QCOMPARE(queryTabNamespaceName(makeProf(QStringLiteral("sun"), K::SunDb, {}), QStringLiteral("ignored"), QStringLiteral("TEST")),
             QStringLiteral("TEST"));
    QCOMPARE(queryTabNamespaceName(makeProf(QStringLiteral("osc"), K::Oscar, {}), QStringLiteral("ignored"), QStringLiteral("TEST")),
             QStringLiteral("TEST"));
    QCOMPARE(queryTabNamespaceName(makeProf(QStringLiteral("pg"), K::PostgreSQL, QStringLiteral("app")), QStringLiteral("app"), QStringLiteral("public")),
             QStringLiteral("app.public"));
    QCOMPARE(queryTabNamespaceName(makeProf(QStringLiteral("ora"), K::Oracle, QStringLiteral("ORCL")), QString{}, QStringLiteral("HR")),
             QStringLiteral("HR"));
    QCOMPARE(queryTabNamespaceName(makeProf(QStringLiteral("my"), K::MySQL, QStringLiteral("app")), QStringLiteral("app"), QString{}),
             QStringLiteral("app"));

    // Verify MainWindow query panes keep exact database/schema from navigation actions
    QTemporaryDir dir;
    const auto dm = makeProf(QStringLiteral("dm-test"), K::Dameng, {});
    const auto pg = makeProf(QStringLiteral("pg-test"), K::PostgreSQL, QStringLiteral("postgres"));
    const auto sf = makeProf(QStringLiteral("sf-test"), K::Snowflake, QStringLiteral("ANALYTICS"));
    const auto my = makeProf(QStringLiteral("my-test"), K::MySQL, QStringLiteral("mysql"));
    ProfileStore(localStorePath(dir.path())).save({dm, pg, sf, my});

    MainWindow window(dir.path());
    window.resize(1100, 760);
    window.show();
    auto *tree = window.findChild<QTreeWidget *>(QStringLiteral("connectionTree"));
    auto *tabs = window.findChild<QTabWidget *>(QStringLiteral("queryTabs"));
    auto *navigation = window.findChild<NavigationPane *>();
    QVERIFY(tree && tabs && navigation);

    auto *dmConn = navigation->connectionItem(dm.id);
    QVERIFY(dmConn);
    CatalogNode schemaNode;
    schemaNode.kind = QStringLiteral("schema");
    schemaNode.schema = QStringLiteral("TEST");
    schemaNode.name = QStringLiteral("TEST");
    schemaNode.expandable = true;
    auto *schemaItem = new QTreeWidgetItem(dmConn, {QStringLiteral("TEST")});
    schemaItem->setData(0, Qt::UserRole, dm.id);
    schemaItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(schemaNode));

    CatalogNode seqFolder;
    seqFolder.kind = QStringLiteral("sequences");
    seqFolder.schema = QStringLiteral("TEST");
    seqFolder.name = QStringLiteral("sequences");
    seqFolder.expandable = true;
    auto *seqFolderItem = new QTreeWidgetItem(schemaItem, {QStringLiteral("sequences")});
    seqFolderItem->setData(0, Qt::UserRole, dm.id);
    seqFolderItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(seqFolder));

    CatalogNode seqNode;
    seqNode.kind = QStringLiteral("sequence");
    seqNode.schema = QStringLiteral("TEST");
    seqNode.name = QStringLiteral("NEW_SEQUENCE");
    seqNode.object = QStringLiteral("NEW_SEQUENCE");
    auto *seqItem = new QTreeWidgetItem(seqFolderItem, {QStringLiteral("NEW_SEQUENCE")});
    seqItem->setData(0, Qt::UserRole, dm.id);
    seqItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(seqNode));
    dmConn->setExpanded(true);
    schemaItem->setExpanded(true);
    seqFolderItem->setExpanded(true);

    bool triggeredCurr = false;
    QTimer::singleShot(30, &window, [&] {
        auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
        if (!menu)
            return;
        if (auto *act = menu->findChild<QAction *>(QStringLiteral("contextGenerateSequenceCurrentValueSql"))) {
            triggeredCurr = true;
            act->trigger();
        }
        menu->close();
    });
    tree->scrollToItem(seqItem);
    QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                              Q_ARG(QPoint, tree->visualItemRect(seqItem).center()));
    QVERIFY(triggeredCurr);
    auto *dmPane = qobject_cast<QueryPane *>(tabs->currentWidget());
    QVERIFY(dmPane != nullptr);
    QCOMPARE(dmPane->schema, QStringLiteral("TEST"));
    QCOMPARE(dmPane->schemaContext->currentText(), QStringLiteral("TEST"));
    QVERIFY(tabs->tabText(tabs->currentIndex()).contains(QStringLiteral("TEST")));
    QCOMPARE(dmPane->editor->toPlainText().trimmed(),
             QStringLiteral("SELECT LAST_NUMBER FROM ALL_SEQUENCES WHERE SEQUENCE_NAME = 'NEW_SEQUENCE' AND SEQUENCE_OWNER = 'TEST';"));

    auto openQueryFromNode = [&](const ConnectionProfile &prof, const QString &kind,
                                 const QString &db, const QString &schema, const QString &name) -> QueryPane * {
        auto *connItem = navigation->connectionItem(prof.id);
        if (!connItem) return nullptr;
        CatalogNode node;
        node.kind = kind;
        node.database = db;
        node.schema = schema;
        node.name = name;
        node.object = name;
        auto *nodeItem = new QTreeWidgetItem(connItem, {name});
        nodeItem->setData(0, Qt::UserRole, prof.id);
        nodeItem->setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        connItem->setExpanded(true);
        bool triggered = false;
        QTimer::singleShot(30, &window, [&] {
            auto *menu = qobject_cast<QMenu *>(QApplication::activePopupWidget());
            if (!menu) return;
            if (auto *act = menu->findChild<QAction *>(QStringLiteral("contextNewQuery"))) {
                triggered = true;
                act->trigger();
            }
            menu->close();
        });
        tree->scrollToItem(nodeItem);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(nodeItem).center()));
        return triggered ? qobject_cast<QueryPane *>(tabs->currentWidget()) : nullptr;
    };

    auto *pgPane = openQueryFromNode(pg, QStringLiteral("schema"), QStringLiteral("app"), QStringLiteral("sales"), QStringLiteral("sales"));
    QVERIFY(pgPane != nullptr);
    QCOMPARE(pgPane->database, QStringLiteral("app"));
    QCOMPARE(pgPane->schema, QStringLiteral("sales"));
    QCOMPARE(pgPane->databaseContext->currentText(), QStringLiteral("app"));
    QCOMPARE(pgPane->schemaContext->currentText(), QStringLiteral("sales"));

    auto *sfPane = openQueryFromNode(sf, QStringLiteral("schema"), QStringLiteral("ANALYTICS"), QStringLiteral("PUBLIC"), QStringLiteral("PUBLIC"));
    QVERIFY(sfPane != nullptr);
    QCOMPARE(sfPane->database, QStringLiteral("ANALYTICS"));
    QCOMPARE(sfPane->schema, QStringLiteral("PUBLIC"));
    QCOMPARE(sfPane->databaseContext->currentText(), QStringLiteral("ANALYTICS"));
    QCOMPARE(sfPane->schemaContext->currentText(), QStringLiteral("PUBLIC"));

    auto *myPane = openQueryFromNode(my, QStringLiteral("database"), QStringLiteral("shop"), QString{}, QStringLiteral("shop"));
    QVERIFY(myPane != nullptr);
    QCOMPARE(myPane->database, QStringLiteral("shop"));
    QCOMPARE(myPane->databaseContext->currentText(), QStringLiteral("shop"));
}

QTEST_MAIN(MultiEngineSurfaceTest)
#include "multi_engine_surface_test.moc"
