// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "duckdb_catalog.hpp"
#include "duckdb_connection_options.hpp"
#include "duckdb_value_format.hpp"
#include "quesail/duckdb_analytics.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/component_manifest.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/plugin_sdk.hpp"
#include "quesail/duckdb_ops.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/grid_analytics.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql.hpp"
#include "quesail/service_bus_commands.hpp"
#include "quesail/table_design.hpp"
#include "../apps/tools/duckdb_worker/json_mini.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <QTemporaryFile>
#include <QtTest/QtTest>
#include <cstdint>
#include <stdexcept>
#include <vector>

using namespace quesail;

namespace {

class MockDuckDb final : public Database {
public:
    bool multiCatalog = false;
    bool throwOnBrokenView = false;

    QString serverVersion() override { return QStringLiteral("v1.2.0"); }
    QStringList tables() override { return {}; }
    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        QueryResult r;
        const QString s = sql.trimmed();
        if (s.contains(QLatin1String("FROM duckdb_databases()"))) {
            if (s.contains(QLatin1String("database_name <> current_database()"))) {
                r.columns = QStringList{QStringLiteral("database_name")};
                if (multiCatalog)
                    r.rows.push_back({QStringLiteral("analytics")});
                return r;
            }
            r.columns = QStringList{QStringLiteral("database_name"), QStringLiteral("path"), QStringLiteral("readonly")};
            r.rows.push_back({QStringLiteral("main"), QStringLiteral("/tmp/main.duckdb"), false});
            if (multiCatalog) {
                r.rows.push_back({QStringLiteral("analytics"), QStringLiteral("/tmp/analytics.duckdb"), true});
            }
            return r;
        }
        if (s.contains(QLatin1String("FROM duckdb_tables()")) && s.contains(QLatin1String("UNION ALL"))) {
            r.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("table_name"), QStringLiteral("kind")};
            r.rows.push_back({QStringLiteral("mart"), QStringLiteral("dim_customer"), QStringLiteral("table")});
            r.rows.push_back({QStringLiteral("mart"), QStringLiteral("v_broken_remote"), QStringLiteral("view")});
            return r;
        }
        if (s.contains(QLatin1String("FROM duckdb_columns()"))) {
            r.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("table_name"), QStringLiteral("column_name"), QStringLiteral("data_type"), QStringLiteral("column_index")};
            r.rows.push_back({QStringLiteral("mart"), QStringLiteral("dim_customer"), QStringLiteral("customer_id"), QStringLiteral("BIGINT"), 1});
            r.rows.push_back({QStringLiteral("mart"), QStringLiteral("dim_customer"), QStringLiteral("customer_name"), QStringLiteral("VARCHAR"), 2});
            return r;
        }
        if (s.contains(QLatin1String("FROM information_schema.schemata"))) {
            if (s.contains(QLatin1String("'analytics'"))) {
                r.columns = QStringList{QStringLiteral("schema_name")};
                r.rows.push_back({QStringLiteral("mart")});
            } else {
                r.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("catalog_name")};
                r.rows.push_back({QStringLiteral("main"), QStringLiteral("main")});
            }
            return r;
        }
        if (s.contains(QLatin1String("FROM duckdb_views()"))) {
            if (s.contains(QLatin1String("SELECT schema_name, view_name"))) {
                r.columns = QStringList{QStringLiteral("schema_name"), QStringLiteral("view_name")};
                r.rows.push_back({QStringLiteral("main"), QStringLiteral("v_ok")});
                r.rows.push_back({QStringLiteral("main"), QStringLiteral("v_broken")});
            } else {
                r.columns = QStringList{QStringLiteral("view_name"), QStringLiteral("comment")};
                r.rows.push_back({QStringLiteral("v_ok"), QStringLiteral("healthy view")});
                r.rows.push_back({QStringLiteral("v_broken"), QStringLiteral("broken view")});
            }
            return r;
        }
        if (s.startsWith(QLatin1String("EXPLAIN SELECT * FROM "), Qt::CaseInsensitive)) {
            if (s.contains(QLatin1String("v_broken"))) {
                if (throwOnBrokenView)
                    throw std::runtime_error("Catalog Error: Table with name orders does not exist!");
                r.error = QStringLiteral("Catalog Error: Table with name orders does not exist!");
                return r;
            }
            r.columns = QStringList{QStringLiteral("explain_key"), QStringLiteral("explain_value")};
            r.rows.push_back({QStringLiteral("physical_plan"), QStringLiteral("SEQ_SCAN")});
            return r;
        }
        if (s.contains(QLatin1String("FROM duckdb_types()"))) {
            r.columns = QStringList{QStringLiteral("type_name"), QStringLiteral("logical_type"), QStringLiteral("type_oid"), QStringLiteral("comment")};
            r.rows.push_back({QStringLiteral("order_status"), QStringLiteral("ENUM"), QStringLiteral("42"), QStringLiteral("status enum")});
            return r;
        }
        if (s.contains(QLatin1String("FROM duckdb_extensions()"))) {
            r.columns = QStringList{QStringLiteral("extension_name"), QStringLiteral("status"), QStringLiteral("key"), QStringLiteral("description")};
            r.rows.push_back({QStringLiteral("parquet"), QStringLiteral("已加载 · v1.2.0"), QStringLiteral("parquet"), QStringLiteral("Parquet support")});
            return r;
        }
        return r;
    }
};

} // namespace

class DuckDbOpsAndOptionsTest final : public QObject {
    Q_OBJECT
private slots:
    void valueFormatPureHelpers() {
        // UUID with upper MSB flipped: 0x0123456789abcdef => raw upper = 0x8123456789abcdef
        const uint64_t hi = 0x0123456789abcdefULL;
        const int64_t storedUpper = int64_t(hi ^ (uint64_t(1) << 63));
        const uint64_t lower = 0x0123456789abcdefULL;
        const QString uuid = duckdb_fmt::formatDuckDbUuidParts(lower, storedUpper);
        QCOMPARE(uuid, QStringLiteral("01234567-89ab-cdef-0123-456789abcdef"));

        // BITSTRING: padding=3, data byte=0b00010110 => bits "10110"
        const uint8_t bits[] = {3u, 0b00010110u};
        QCOMPARE(duckdb_fmt::formatDuckDbBitstringBytes(bits, sizeof(bits)), QStringLiteral("10110"));
        QCOMPARE(duckdb_fmt::formatDuckDbBitstringBytes(nullptr, 0), QString());

        QCOMPARE(duckdb_fmt::quoteDuckDbJsonString(QStringLiteral("a\"b\\c\nd")),
                 QStringLiteral("\"a\\\"b\\\\c\\nd\""));
    }

    void optionsJsonRoundTripAndValidation() {
        DuckDbConnectionOptions opt;
        opt.inMemory = true;
        opt.memoryLimit = QStringLiteral("2GB");
        opt.threads = 4;
        opt.tempDirectory = QStringLiteral("/tmp/ducktmp");
        opt.preserveInsertionOrder = false;
        opt.autoLoadExtensions = true;
        opt.autoInstallExtensions = true;
        opt.allowUnsignedExtensions = false;
        opt.preloadExtensions = QStringList{QStringLiteral("httpfs"), QStringLiteral("spatial")};
        opt.attachedDatabases.push_back(qMakePair(QStringLiteral("analytics"), QStringLiteral("/data/a.duckdb:ro")));

        const QJsonObject json = duckDbConnectionOptionsToJson(opt);
        DuckDbConnectionOptions restored;
        readDuckDbConnectionOptions(restored, json);
        QCOMPARE(restored, opt);

        ConnectionProfile p;
        p.driver = DatabaseKind::DuckDb;
        p.tls = false;
        p.database = QStringLiteral(":memory:");
        p.duckdb = opt;
        QVERIFY(validateDuckDbConnectionOptions(p).isEmpty());

        const QStringList boot = buildDuckDbSessionBootstrapSql(p);
        QVERIFY(boot.contains(QStringLiteral("INSTALL httpfs;")));
        QVERIFY(boot.contains(QStringLiteral("LOAD httpfs;")));
        QVERIFY(boot.contains(QStringLiteral("ATTACH '/data/a.duckdb' AS \"analytics\" (READ_ONLY);")));

        // Invalid memory limit
        p.duckdb.memoryLimit = QStringLiteral("lots");
        QVERIFY(!validateDuckDbConnectionOptions(p).isEmpty());
        p.duckdb.memoryLimit = QStringLiteral("2GB");

        // Reserved alias
        p.duckdb.attachedDatabases.push_back(qMakePair(QStringLiteral("main"), QStringLiteral("/data/b.duckdb")));
        QVERIFY(!validateDuckDbConnectionOptions(p).isEmpty());
        p.duckdb.attachedDatabases.pop_back();

        // Duplicate alias
        p.duckdb.attachedDatabases.push_back(qMakePair(QStringLiteral("ANALYTICS"), QStringLiteral("/data/b.duckdb")));
        QVERIFY(!validateDuckDbConnectionOptions(p).isEmpty());
    }

    void opsSqlBuildersAndGuards() {
        DuckDbRuntimeSettings s;
        s.memoryLimit = QStringLiteral("512MiB");
        s.threads = 2;
        s.tempDirectory = QStringLiteral("/tmp/duck_spill");
        s.preserveInsertionOrder = false;
        const QStringList cfgSql = buildDuckDbRuntimeSettingsSql(s);
        QVERIFY(cfgSql.contains(QStringLiteral("SET memory_limit = '512MiB';")));
        QVERIFY(cfgSql.contains(QStringLiteral("SET threads = 2;")));
        QVERIFY(cfgSql.contains(QStringLiteral("SET temp_directory = '/tmp/duck_spill';")));
        QVERIFY(cfgSql.contains(QStringLiteral("SET preserve_insertion_order = false;")));

        QCOMPARE(buildDuckDbExportDatabaseSql(QStringLiteral("/tmp/exp"), DuckDbExportFormat::Parquet, QStringLiteral("zstd")),
                 QStringLiteral("EXPORT DATABASE '/tmp/exp' (FORMAT PARQUET, COMPRESSION ZSTD);"));
        QCOMPARE(buildDuckDbExportDatabaseSql(QStringLiteral("/tmp/exp"), DuckDbExportFormat::Csv),
                 QStringLiteral("EXPORT DATABASE '/tmp/exp' (FORMAT CSV, DELIMITER ',');"));
        QCOMPARE(buildDuckDbImportDatabaseSql(QStringLiteral("/tmp/exp")),
                 QStringLiteral("IMPORT DATABASE '/tmp/exp';"));

        const QStringList compact = buildDuckDbCompactDatabaseSql(QStringLiteral("/tmp/new.duckdb"));
        QCOMPARE(int(compact.size()), 3);
        QVERIFY(compact.at(1).contains(QStringLiteral("COPY FROM DATABASE \"main\" TO")));

        QCOMPARE(buildDuckDbTableToParquetSql(QStringLiteral("main"), QStringLiteral("orders"), QStringLiteral("/tmp/o.parquet"), QStringLiteral("snappy")),
                 QStringLiteral("COPY (SELECT * FROM \"main\".\"orders\") TO '/tmp/o.parquet' (FORMAT PARQUET, COMPRESSION SNAPPY);"));
        QCOMPARE(buildDuckDbImportFileToTableSql(QStringLiteral("main"), QStringLiteral("orders"), QStringLiteral("/tmp/o.parquet"), true),
                 QStringLiteral("CREATE OR REPLACE TABLE \"main\".\"orders\" AS SELECT * FROM read_parquet('/tmp/o.parquet');"));
        QCOMPARE(buildDuckDbImportFileToTableSql(QStringLiteral("main"), QStringLiteral("events"), QStringLiteral("/tmp/e.json"), false),
                 QStringLiteral("CREATE TABLE \"main\".\"events\" AS SELECT * FROM read_json_auto('/tmp/e.json');"));
        QCOMPARE(buildDuckDbImportFileToTableSql(QStringLiteral("main"), QStringLiteral("logs"), QStringLiteral("/tmp/l.csv"), false),
                 QStringLiteral("CREATE TABLE \"main\".\"logs\" AS SELECT * FROM read_csv_auto('/tmp/l.csv');"));

        QCOMPARE(buildDuckDbDropSecretSql(QStringLiteral("my_s3"), true),
                 QStringLiteral("DROP PERSISTENT SECRET IF EXISTS \"my_s3\";"));
        QCOMPARE(buildDuckDbDropSecretSql(QStringLiteral("my_s3"), false),
                 QStringLiteral("DROP SECRET IF EXISTS \"my_s3\";"));

        bool threw = false;
        try { (void)buildDuckDbImportFileToTableSql(QStringLiteral("main"), QStringLiteral("t"), QStringLiteral("/tmp/x.exe"), false); }
        catch (const std::exception &) { threw = true; }
        QVERIFY(threw);
    }

    void multiCatalogAndInvalidViewsAndExtendedObjects() {
        auto cancel = std::make_shared<std::atomic<bool>>(false);
        MockDuckDb db;

        // Single-catalog mode: schemas directly under connection
        CatalogNode connNode;
        connNode.kind = QStringLiteral("connection");
        CatalogResult singleRes;
        loadDuckDbConnectionCatalog(db, connNode, singleRes, cancel);
        QCOMPARE(int(singleRes.nodes.size()), 1);
        QCOMPARE(singleRes.nodes.at(0).kind, QStringLiteral("schema"));
        QCOMPARE(singleRes.nodes.at(0).name, QStringLiteral("main"));

        // Multi-catalog mode: database nodes under connection -> schemas under attached DB
        db.multiCatalog = true;
        CatalogResult multiRes;
        loadDuckDbConnectionCatalog(db, connNode, multiRes, cancel);
        QCOMPARE(int(multiRes.nodes.size()), 2);
        QCOMPARE(multiRes.nodes.at(0).kind, QStringLiteral("database"));
        QCOMPARE(multiRes.nodes.at(1).name, QStringLiteral("analytics"));
        QVERIFY(multiRes.nodes.at(1).detail.contains(QStringLiteral("只读")));

        CatalogResult attachedSchemas;
        loadDuckDbDatabaseSchemas(db, multiRes.nodes.at(1), attachedSchemas, cancel);
        QCOMPARE(int(attachedSchemas.nodes.size()), 1);
        QCOMPARE(attachedSchemas.nodes.at(0).name, QStringLiteral("mart"));
        QCOMPARE(attachedSchemas.nodes.at(0).database, QStringLiteral("analytics"));

        // Invalid view detection (both error return and thrown exception paths)
        for (bool shouldThrow : {false, true}) {
            db.throwOnBrokenView = shouldThrow;
            CatalogNode viewsFolder;
            viewsFolder.kind = QStringLiteral("views");
            viewsFolder.database = QStringLiteral("main");
            viewsFolder.schema = QStringLiteral("main");
            CatalogResult viewRes;
            loadDuckDbSchemaViews(db, viewsFolder, viewRes, cancel);
            QCOMPARE(int(viewRes.nodes.size()), 2);
            QCOMPARE(catalogObjectHealth(viewRes.nodes.at(0)), CatalogObjectHealth::Normal);
            QCOMPARE(catalogObjectHealth(viewRes.nodes.at(1)), CatalogObjectHealth::Invalid);
            QVERIFY(viewRes.nodes.at(1).tableProperties.contains(QStringLiteral("invalidReason")));
        }

        const auto invalidList = listDuckDbInvalidViews(db, QStringLiteral("main"), cancel);
        QCOMPARE(int(invalidList.size()), 1);
        QCOMPARE(invalidList.at(0).first, QStringLiteral("main.v_broken"));

        // Extended objects: extensions & types
        ConnectionProfile p;
        p.driver = DatabaseKind::DuckDb;
        p.database = QStringLiteral(":memory:");

        const auto connFolders = extendedObjectFolders(p, connNode);
        bool hasExt = false;
        for (int i = 0; i < int(connFolders.size()); ++i)
            if (connFolders.at(i).kind == QLatin1String("extensions")) hasExt = true;
        QVERIFY(hasExt);

        CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.database = QStringLiteral("main");
        schemaNode.schema = QStringLiteral("main");
        const auto schemaFolders = extendedObjectFolders(p, schemaNode);
        bool hasTypes = false;
        for (int i = 0; i < int(schemaFolders.size()); ++i)
            if (schemaFolders.at(i).kind == QLatin1String("types")) hasTypes = true;
        QVERIFY(hasTypes);
        QCOMPARE(extendedObjectIconCategory(QStringLiteral("types")), QStringLiteral("type"));
        QCOMPARE(extendedObjectIconCategory(QStringLiteral("type")), QStringLiteral("type"));

        CatalogNode typesFolder = schemaNode;
        typesFolder.kind = QStringLiteral("types");
        const auto typesRes = loadExtendedObjectCatalog(db, p, typesFolder, cancel);
        QVERIFY(typesRes.has_value());
        QCOMPARE(int(typesRes->nodes.size()), 1);
        QCOMPARE(typesRes->nodes.at(0).name, QStringLiteral("order_status"));

        CatalogNode extFolder = connNode;
        extFolder.kind = QStringLiteral("extensions");
        const auto extRes = loadExtendedObjectCatalog(db, p, extFolder, cancel);
        QVERIFY(extRes.has_value());
        QCOMPARE(int(extRes->nodes.size()), 1);
        QCOMPARE(extRes->nodes.at(0).name, QStringLiteral("parquet"));

        QVERIFY(extendedObjectCreateTemplate(p, extFolder).contains(QStringLiteral("INSTALL httpfs;")));
        QVERIFY(extendedObjectDefinitionSql(p, typesRes->nodes.at(0)).contains(QStringLiteral("duckdb_types()")));
        QVERIFY(extendedObjectDefinitionSql(p, extRes->nodes.at(0)).contains(QStringLiteral("duckdb_extensions()")));
    }

    void explainAnalyzeAndDumpWithDataFlags() {
        QCOMPARE(buildDialectExplainSql(DatabaseKind::DuckDb, QStringLiteral("SELECT 1"), false, false, 0),
                 QStringLiteral("EXPLAIN (FORMAT JSON) SELECT 1"));
        QCOMPARE(buildDialectExplainSql(DatabaseKind::DuckDb, QStringLiteral("SELECT 1"), true, false, 0),
                 QStringLiteral("EXPLAIN (ANALYZE, FORMAT JSON) SELECT 1"));
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::DuckDb, true, false));
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::DuckDb, true, true));
    }

    void analyzePlanDecoderParsesPhysicalAndAnalyzedJson() {
        // Analyzed profile object format
        QueryResult analyzedRes;
        analyzedRes.columns = QStringList{QStringLiteral("explain_key"), QStringLiteral("explain_value")};
        analyzedRes.rows.push_back({
            QStringLiteral("analyzed_plan"),
            QStringLiteral(R"({
                "latency": 0.042,
                "cpu_time": 0.080,
                "rows_returned": 100,
                "children": [
                    {
                        "operator_name": "HASH_GROUP_BY",
                        "operator_timing": 0.030,
                        "operator_cardinality": 100,
                        "children": [
                            {
                                "operator_name": "SEQ_SCAN",
                                "operator_timing": 0.012,
                                "operator_cardinality": 5000,
                                "operator_rows_scanned": 5000,
                                "extra_info": {"Table": "orders"}
                            }
                        ]
                    }
                ]
            })")
        });
        const auto plan = decodeEstimatedPlan(DatabaseKind::DuckDb, analyzedRes, {});
        QVERIFY(plan.warning.isEmpty());
        QVERIFY(plan.complete);
        QCOMPARE(plan.format, QStringLiteral("duckdb-analyze-json"));
        QVERIFY(int(plan.nodes.size()) >= 3);
        QCOMPARE(plan.nodes.at(0).operation, QStringLiteral("QUERY_PROFILE"));
        QVERIFY(plan.nodes.at(0).totalCost.has_value());
        QVERIFY(*plan.nodes.at(0).totalCost > 40.0);
        QCOMPARE(plan.nodes.at(1).operation, QStringLiteral("HASH_GROUP_BY"));
        QCOMPARE(*plan.nodes.at(1).rows, 100.0);
        QCOMPARE(plan.nodes.at(2).object, QStringLiteral("orders"));
        QCOMPARE(*plan.nodes.at(2).rows, 5000.0);
        QVERIFY(plan.nodes.at(2).properties.contains(QStringLiteral("Rows Scanned")));

        // Physical array format backwards compatibility
        QueryResult physRes;
        physRes.columns = QStringList{QStringLiteral("explain_key"), QStringLiteral("explain_value")};
        physRes.rows.push_back({
            QStringLiteral("physical_plan"),
            QStringLiteral(R"([{"name":"SEQ_SCAN","extra_info":{"Table":"items","Estimated Cardinality":"42"}}])")
        });
        const auto physPlan = decodeEstimatedPlan(DatabaseKind::DuckDb, physRes, {});
        QVERIFY(physPlan.warning.isEmpty());
        QVERIFY(physPlan.complete);
        QCOMPARE(physPlan.format, QStringLiteral("duckdb-json"));
        QCOMPARE(int(physPlan.nodes.size()), 1);
        QCOMPARE(physPlan.nodes.at(0).object, QStringLiteral("items"));
    }

    void analyticsLakehouseSpatialAndMotherDuckTests() {
        // Item 2: SUMMARIZE & pragma_storage_info
        QCOMPARE(buildDuckDbSummarizeSql(QStringLiteral("main"), QStringLiteral("orders"), false),
                 QStringLiteral("SUMMARIZE \"main\".\"orders\";"));
        QCOMPARE(buildDuckDbSummarizeSql(QString(), QStringLiteral("SELECT * FROM t;"), true),
                 QStringLiteral("SUMMARIZE (SELECT * FROM t);"));
        QVERIFY(buildDuckDbStorageInfoSql(QStringLiteral("main"), QStringLiteral("orders"))
                    .contains(QStringLiteral("pragma_storage_info('main.orders')")));

        // Item 5: Delta, Iceberg time-travel, Spatial WKT preview
        QCOMPARE(buildDuckDbDeltaQuerySql(QStringLiteral("/data/delta_tbl"), 250),
                 QStringLiteral("SELECT * FROM delta_scan('/data/delta_tbl') LIMIT 250;"));
        QCOMPARE(buildDuckDbIcebergTimeTravelSql(QStringLiteral("s3://bucket/tbl"), 123456, 50),
                 QStringLiteral("SELECT * FROM iceberg_scan('s3://bucket/tbl', version => '123456') LIMIT 50;"));
        QVector<QPair<QString, QString>> cols;
        cols.push_back(qMakePair(QStringLiteral("id"), QStringLiteral("INTEGER")));
        cols.push_back(qMakePair(QStringLiteral("geom"), QStringLiteral("GEOMETRY")));
        const QString spatialSql = buildDuckDbSpatialPreviewSql(QStringLiteral("main"), QStringLiteral("places"), cols, 25);
        QVERIFY(spatialSql.contains(QStringLiteral("\"id\"")));
        QVERIFY(spatialSql.contains(QStringLiteral("ST_AsText")));
        QVERIFY(spatialSql.contains(QStringLiteral("LIMIT 25;")));

        // Item 3: MotherDuck & DuckDB native encryption options
        ConnectionProfile md;
        md.driver = DatabaseKind::DuckDb;
        md.tls = false;
        md.duckdb.motherDuck = true;
        md.database = QStringLiteral("md:my_analytics");
        QVERIFY(validateDuckDbConnectionOptions(md).isEmpty());
        QCOMPARE(effectiveDuckDbTarget(md), QStringLiteral("md:my_analytics"));

        md.duckdb.inMemory = true;
        QVERIFY(!validateDuckDbConnectionOptions(md).isEmpty());
        md.duckdb.inMemory = false;
        md.duckdb.encrypted = true;
        QVERIFY(!validateDuckDbConnectionOptions(md).isEmpty());

        const QString encSql = buildDuckDbEncryptedAttachSql(QStringLiteral("/tmp/sec.duckdb"), QStringLiteral("p'w"), true);
        QVERIFY(encSql.contains(QStringLiteral("ENCRYPTION_KEY 'p''w'")));
        QVERIFY(encSql.contains(QStringLiteral("READ_ONLY")));
        QVERIFY(encSql.contains(QStringLiteral("USE \"main_enc\";")));

        // Item 4: ATTACH/DETACH SQL + appendDuckDbAttachedMetadata
        DuckDbAttachSpec spec;
        spec.alias = QStringLiteral("ext_pg");
        spec.target = QStringLiteral("dbname=app host=127.0.0.1");
        spec.type = QStringLiteral("postgres");
        spec.readOnly = true;
        const QString attachSql = buildDuckDbAttachSql(spec);
        QVERIFY(attachSql.contains(QStringLiteral("TYPE POSTGRES")));
        QVERIFY(attachSql.contains(QStringLiteral("READ_ONLY")));
        QCOMPARE(buildDuckDbDetachSql(QStringLiteral("ext_pg")), QStringLiteral("DETACH \"ext_pg\";"));

        auto cancel = std::make_shared<std::atomic<bool>>(false);
        MockDuckDb db;
        db.multiCatalog = true;
        MetadataSnapshot snap;
        appendDuckDbAttachedMetadata(db, md, snap, cancel);
        QCOMPARE(int(snap.objects.size()), 2);
        QCOMPARE(snap.objects.at(0).database, QStringLiteral("analytics"));
        QCOMPARE(snap.objects.at(0).schema, QStringLiteral("mart"));
        QCOMPARE(snap.objects.at(0).name, QStringLiteral("dim_customer"));
        QCOMPARE(int(snap.objects.at(0).columns.size()), 2);
    }

    void dropFileHelpersAutoWktProgressAndNestedJsonTests() {
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.parquet")));
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.PQ")));
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.csv")));
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.tsv")));
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.json")));
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.jsonl")));
        QVERIFY(isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.ndjson")));
        QVERIFY(!isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.xlsx")));
        QVERIFY(!isSupportedDuckDbDropFile(QStringLiteral("/tmp/a.txt")));

        QCOMPARE(suggestDuckDbObjectNameFromFile(QStringLiteral("/data/2026-Sales Report!.parquet")),
                 QStringLiteral("t_2026_sales_report"));
        QCOMPARE(suggestDuckDbObjectNameFromFile(QStringLiteral("/data/events.jsonl")),
                 QStringLiteral("events"));

        QCOMPARE(buildDuckDbExternalViewSql(QStringLiteral("main"), QStringLiteral("v_pq"), QStringLiteral("/tmp/o'b.parquet"), true),
                 QStringLiteral("CREATE OR REPLACE VIEW \"main\".\"v_pq\" AS SELECT * FROM read_parquet('/tmp/o''b.parquet');"));
        QCOMPARE(buildDuckDbExternalViewSql(QStringLiteral("main"), QStringLiteral("v_csv"), QStringLiteral("/tmp/data.csv"), false),
                 QStringLiteral("CREATE VIEW \"main\".\"v_csv\" AS SELECT * FROM read_csv_auto('/tmp/data.csv');"));
        QCOMPARE(buildDuckDbExternalViewSql(QStringLiteral("main"), QStringLiteral("v_js"), QStringLiteral("/tmp/data.ndjson"), true),
                 QStringLiteral("CREATE OR REPLACE VIEW \"main\".\"v_js\" AS SELECT * FROM read_json_auto('/tmp/data.ndjson');"));

        QStringList select{QStringLiteral("\"id\""), QStringLiteral("\"geom\""), QStringLiteral("\"name\"")};
        QVector<TableColumn> cols(3);
        cols[0].name = QStringLiteral("id"); cols[0].type = QStringLiteral("INTEGER");
        cols[1].name = QStringLiteral("geom"); cols[1].type = QStringLiteral("GEOMETRY");
        cols[2].name = QStringLiteral("name"); cols[2].type = QStringLiteral("VARCHAR");
        QCOMPARE(applyDuckDbGeometryColumnProjections(select, cols), 1);
        QCOMPARE(select.at(0), QStringLiteral("\"id\""));
        QVERIFY(select.at(1).contains(QStringLiteral("ST_AsText")));
        QVERIFY(!cols.at(1).protectedReason.isEmpty());
        QVERIFY(cols.at(0).protectedReason.isEmpty());

        // Database::ProgressGuard lifecycle
        MockDuckDb db;
        double seenPct = -1.0;
        qint64 seenRows = 0;
        {
            Database::ProgressGuard guard(db, [&](double pct, qint64 rows, qint64) {
                seenPct = pct;
                seenRows = rows;
            });
            Q_UNUSED(guard);
        }
        QCOMPARE(seenPct, -1.0);
        QCOMPARE(seenRows, qint64(0));

        // Nested DuckDB types formatted as JSON are recognized for JSON tree inspection
        const auto sInfo = inspectCellValue(QStringLiteral("{\"id\":1,\"tags\":[\"a\",\"b\"]}"), QStringLiteral("STRUCT(id INTEGER, tags VARCHAR[])"));
        QCOMPARE(sInfo.kind, CellContentKind::Json);
        const auto lInfo = inspectCellValue(QStringLiteral("[1,2,3]"), QStringLiteral("LIST<INTEGER>"));
        QCOMPARE(lInfo.kind, CellContentKind::Json);
        const auto mInfo = inspectCellValue(QStringLiteral("{\"k\":\"v\"}"), QStringLiteral("MAP(VARCHAR, VARCHAR)"));
        QCOMPARE(mInfo.kind, CellContentKind::Json);
    }

    void directReleaseChecksumParserTests() {
        const QString assetName = QStringLiteral("Quesail-0.64.0-Worker-DuckDB-macos-arm64.tar.gz");
        const QString hex = QStringLiteral("0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
        const QByteArray expectedDigest = QByteArray::fromHex(hex.toLatin1());

        QVERIFY(releaseAssetSha256Url(assetName).toString().endsWith(assetName + QStringLiteral(".sha256")));
        QVERIFY(releaseSha256SumsUrl().toString().endsWith(QStringLiteral("/SHA256SUMS.txt")));

        DriverDownload base{assetName, {}, {}, 96 * 1024 * 1024, true};

        // Sidecar standard format
        auto parsed = driverAssetFromSha256Text(base, (hex + QStringLiteral("  ") + assetName + QLatin1Char('\n')).toUtf8());
        QCOMPARE(parsed.url, releaseAssetDownloadUrl(assetName));
        QCOMPARE(parsed.sha256, expectedDigest);
        QCOMPARE(parsed.maxBytes, base.maxBytes);

        // Binary '*' prefix and './' prefix
        parsed = driverAssetFromSha256Text(base, (hex + QStringLiteral(" *./") + assetName).toUtf8());
        QCOMPARE(parsed.sha256, expectedDigest);

        // Single bare hash
        parsed = driverAssetFromSha256Text(base, hex.toUtf8());
        QCOMPARE(parsed.sha256, expectedDigest);

        // Multi-line SHA256SUMS selects exact match
        const QByteArray sums = QStringLiteral(
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa  other.tar.gz\n"
            "%1  %2\n").arg(hex, assetName).toUtf8();
        parsed = driverAssetFromSha256Text(base, sums);
        QCOMPARE(parsed.sha256, expectedDigest);

        // Multi-line bare hash must be rejected
        const QByteArray bareMulti = QStringLiteral(
            "%1\n"
            "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n").arg(hex).toUtf8();
        QVERIFY(driverAssetFromSha256Text(base, bareMulti).url.isEmpty());

        // Mismatched filename or bad hex rejected
        QVERIFY(driverAssetFromSha256Text(base, (hex + QStringLiteral("  wrong.tar.gz")).toUtf8()).url.isEmpty());
        QVERIFY(driverAssetFromSha256Text(base, QByteArrayLiteral("not-a-hex  ") + assetName.toUtf8()).url.isEmpty());
    }

    void workerProtocolManifestAndMiniJsonTests() {
        QCOMPARE(workerProtocolSpec(DriverPackage::DuckDbWorker).minProtocolVersion, 2);
        QCOMPARE(workerProtocolSpec(DriverPackage::DuckDbWorker).targetProtocolVersion, 2);
        QCOMPARE(workerProtocolDirSegment(DriverPackage::DuckDbWorker), QStringLiteral("p2"));
        QCOMPARE(workerProtocolSpec(DriverPackage::MongoWorker).minProtocolVersion, 1);
        QCOMPARE(workerProtocolDirSegment(DriverPackage::MongoWorker), QStringLiteral("p1"));
        QVERIFY(driverPackageDirectory(DriverPackage::DuckDbWorker).endsWith(QStringLiteral("/p2")));

        const QByteArray infoJson = R"({"worker":"duckdb","protocolVersion":2,"workerVersion":"0.64.0","engineVersion":"v1.2.2","capabilities":["soft_cancel","progress"]})";
        const auto parsed = parseWorkerInfoJson(infoJson);
        QVERIFY(parsed.valid);
        QCOMPARE(parsed.packageKey, QStringLiteral("duckdb"));
        QCOMPARE(parsed.protocolVersion, 2);
        QCOMPARE(parsed.workerVersion, QStringLiteral("0.64.0"));
        QCOMPARE(parsed.engineVersion, QStringLiteral("v1.2.2"));
        QCOMPARE(int(parsed.capabilities.size()), 2);
        QVERIFY(parsed.capabilities.contains(QStringLiteral("soft_cancel")));

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        WorkerManifest m = parsed;
        m.packageKey = QStringLiteral("duckdb-worker");
        m.platform = QStringLiteral("macos-arm64");
        m.asset = QStringLiteral("Quesail-0.64.0-Worker-DuckDB-macos-arm64.tar.gz");
        QVERIFY(writeWorkerManifest(dir.path(), m));
        const auto readBack = readWorkerManifest(dir.path());
        QVERIFY(readBack.valid);
        QCOMPARE(readBack.packageKey, QStringLiteral("duckdb-worker"));
        QCOMPARE(readBack.protocolVersion, 2);
        QCOMPARE(readBack.asset, m.asset);

        // Zero-Qt json_mini round-trip + base64 codec
        quesail::json_mini::Value obj;
        QVERIFY(quesail::json_mini::parse("{\"op\":\"query\",\"n\":42,\"ok\":true,\"s\":\"hi\\n\\\"世界\\\"\",\"arr\":[1,null,false]}", obj));
        QCOMPARE(QString::fromStdString(obj.getString("op")), QStringLiteral("query"));
        QCOMPARE(obj.getInt64("n"), qint64(42));
        QVERIFY(obj.getBool("ok"));
        QCOMPARE(QString::fromStdString(obj.getString("s")), QStringLiteral("hi\n\"世界\""));
        QCOMPARE(int(obj.getArray("arr").size()), 3);
        const std::string rawBytes = "duckdb\x00\xff!";
        const std::string b64 = quesail::json_mini::base64Encode(
            reinterpret_cast<const unsigned char *>(rawBytes.data()), rawBytes.size());
        QCOMPARE(quesail::json_mini::base64Decode(b64), rawBytes);
    }

    void serviceBusWorkerComponentPackagingTests() {
        QCOMPARE(driverPackageKey(DriverPackage::ServiceBusWorker), QStringLiteral("servicebus-worker"));
        QCOMPARE(managedPackageForDriver(DatabaseKind::ServiceBus),
                 std::optional<DriverPackage>(DriverPackage::ServiceBusWorker));
        QVERIFY(isWorkerPackage(DriverPackage::ServiceBusWorker));
        QCOMPARE(workerProtocolSpec(DriverPackage::ServiceBusWorker).minProtocolVersion, 1);
        QCOMPARE(workerProtocolSpec(DriverPackage::ServiceBusWorker).targetProtocolVersion, 1);
        QCOMPARE(workerProtocolDirSegment(DriverPackage::ServiceBusWorker), QStringLiteral("p1"));
#ifdef Q_OS_WIN
        const QString expectedExe = QStringLiteral("quesail-servicebus-worker.exe");
#else
        const QString expectedExe = QStringLiteral("quesail-servicebus-worker");
#endif
        QCOMPARE(workerExecutableName(DriverPackage::ServiceBusWorker), expectedExe);

        const QString platform = packagePlatform();
        const auto dl = driverDownload(DriverPackage::ServiceBusWorker);
        if (!platform.isEmpty() && platform != QStringLiteral("windows7-x86_64")) {
            QVERIFY(dl.archive);
            QVERIFY(dl.asset.contains(QStringLiteral("-Worker-ServiceBus-")));
            QVERIFY(dl.asset.contains(platform));
        }

        // Connection check must not block Service Bus (ARM HTTP management plane works without AMQP worker).
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ServiceBus;
        profile.host = QStringLiteral("management.azure.com");
        profile.tls = true;
        const auto missing = checkMissingDriverForConnection(profile);
        QCOMPARE(missing.reason, MissingDriverReason::None);

        // Managed worker path lookup honors QUESAIL_DRIVERS_DIR/servicebus-worker/<platform>/p1/.
        if (!platform.isEmpty() && platform != QStringLiteral("windows7-x86_64")) {
            const QByteArray prevEnv = qgetenv("QUESAIL_DRIVERS_DIR");
            const bool hadEnv = qEnvironmentVariableIsSet("QUESAIL_DRIVERS_DIR");
            const auto restoreEnv = qScopeGuard([&] {
                if (hadEnv) qputenv("QUESAIL_DRIVERS_DIR", prevEnv);
                else qunsetenv("QUESAIL_DRIVERS_DIR");
            });

            QTemporaryDir tempDrivers;
            QVERIFY(tempDrivers.isValid());
            qputenv("QUESAIL_DRIVERS_DIR", tempDrivers.path().toUtf8());

            // In an isolated temp drivers dir, worker should only be found if present next to test binary.
            const QString targetDir = driverPackageDirectory(DriverPackage::ServiceBusWorker);
            QVERIFY(targetDir.endsWith(QStringLiteral("/servicebus-worker/") + platform + QStringLiteral("/p1")));
            QVERIFY(QDir().mkpath(targetDir));
            const QString fakeExe = QDir(targetDir).filePath(expectedExe);
            QFile f(fakeExe);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("#!/bin/sh\nexit 0\n");
            f.close();
            QVERIFY(QFile::setPermissions(fakeExe,
                QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner |
                QFile::ReadGroup | QFile::ExeGroup));
            QVERIFY(serviceBusMessageWorkerAvailable());
            QVERIFY(!workerExecutablePath(DriverPackage::ServiceBusWorker).isEmpty());
        }
    }

    void componentManifestParsingSelectionAndSecurityTests() {
        const QString platform = packagePlatform();
        if (platform.isEmpty() || platform == QStringLiteral("windows7-x86_64"))
            QSKIP("No decoupled worker platform for this target");

        const QString sha1 = QStringLiteral("1111111111111111111111111111111111111111111111111111111111111111");
        const QString sha2 = QStringLiteral("2222222222222222222222222222222222222222222222222222222222222222");
        const QString sha3 = QStringLiteral("3333333333333333333333333333333333333333333333333333333333333333");
        const QString rawJson = QStringLiteral(
            "{"
            "\"schemaVersion\": 1,"
            "\"publishedAt\": \"2026-12-24T00:00:00Z\","
            "\"components\": {"
            "\"duckdb-worker\": {"
            "\"p1\": {\"workerVersion\": \"1.0.0\", \"engineVersion\": \"v1.0.0\", \"assets\": {\"%1\": {\"file\": \"duck-p1.tar.gz\", \"url\": \"https://github.com/duhbbx/Quesail/releases/download/worker-duckdb-v1.0.0/duck-p1.tar.gz\", \"sha256\": \"%2\", \"size\": 1000}}},"
            "\"p2\": {\"workerVersion\": \"1.3.0\", \"engineVersion\": \"v1.3.0\", \"assets\": {\"%1\": {\"file\": \"duck-p2.tar.gz\", \"url\": \"https://github.com/duhbbx/Quesail/releases/download/worker-duckdb-v1.3.0/duck-p2.tar.gz\", \"sha256\": \"%3\", \"size\": 2000}}},"
            "\"p3\": {\"workerVersion\": \"2.0.0\", \"engineVersion\": \"v2.0.0\", \"assets\": {\"%1\": {\"file\": \"duck-p3.tar.gz\", \"url\": \"https://github.com/duhbbx/Quesail/releases/download/worker-duckdb-v2.0.0/duck-p3.tar.gz\", \"sha256\": \"%4\", \"size\": 3000}}}"
            "},"
            "\"mongo-worker\": {\"p1\": {\"workerVersion\": \"1.1.0\", \"assets\": {\"%1\": {\"file\": \"mongo-p1.tar.gz\", \"url\": \"https://github.com/duhbbx/Quesail/releases/download/worker-mongo-v1.1.0/mongo-p1.tar.gz\", \"sha256\": \"%2\", \"size\": 1500}}}},"
            "\"kafka-worker\": {\"p1\": {\"workerVersion\": \"1.0.0\", \"assets\": {\"%1\": {\"file\": \"bad-host.tar.gz\", \"url\": \"https://evil.example/duhbbx/Quesail/releases/download/v1/bad-host.tar.gz\", \"sha256\": \"%2\", \"size\": 1000}}}},"
            "\"zookeeper-worker\": {\"p1\": {\"workerVersion\": \"1.0.0\", \"assets\": {\"%1\": {\"file\": \"bad-repo.tar.gz\", \"url\": \"https://github.com/other/repo/releases/download/v1/bad-repo.tar.gz\", \"sha256\": \"%2\", \"size\": 1000}}}},"
            "\"nebula-worker\": {\"p1\": {\"workerVersion\": \"1.0.0\", \"assets\": {\"%1\": {\"file\": \"bad-http.tar.gz\", \"url\": \"http://github.com/duhbbx/Quesail/releases/download/v1/bad-http.tar.gz\", \"sha256\": \"%2\", \"size\": 1000}}}},"
            "\"cassandra-worker\": {\"p1\": {\"workerVersion\": \"1.0.0\", \"assets\": {\"%1\": {\"file\": \"../escape.tar.gz\", \"url\": \"https://github.com/duhbbx/Quesail/releases/download/v1/../escape.tar.gz\", \"sha256\": \"%2\", \"size\": 1000}}}},"
            "\"servicebus-worker\": {\"p1\": {\"workerVersion\": \"1.0.0\", \"assets\": {\"%1\": {\"file\": \"bad-sha.tar.gz\", \"url\": \"https://github.com/duhbbx/Quesail/releases/download/v1/bad-sha.tar.gz\", \"sha256\": \"not-hex\", \"size\": 1000}}}}"
            "}"
            "}"
        ).arg(platform, sha1, sha2, sha3);

        QString parseErr;
        const auto manifest = parseComponentManifest(rawJson.toUtf8(), &parseErr);
        QVERIFY2(manifest.valid, qPrintable(parseErr));

        // Protocol bucketing: DuckDB supports [2, 2], so p2 wins over p1 and p3 is ignored.
        const auto duck = selectComponentAsset(manifest, DriverPackage::DuckDbWorker, platform);
        QVERIFY(duck.has_value());
        QCOMPARE(duck->protocolVersion, 2);
        QCOMPARE(duck->file, QStringLiteral("duck-p2.tar.gz"));
        QCOMPARE(driverDownloadFromManifest(manifest, DriverPackage::DuckDbWorker, platform).asset,
                 QStringLiteral("duck-p2.tar.gz"));

        // Mongo p1 accepted.
        const auto mongo = selectComponentAsset(manifest, DriverPackage::MongoWorker, platform);
        QVERIFY(mongo.has_value());
        QCOMPARE(mongo->file, QStringLiteral("mongo-p1.tar.gz"));

        // Malicious / malformed URLs and hashes rejected.
        QVERIFY(!selectComponentAsset(manifest, DriverPackage::KafkaWorker, platform).has_value());
        QVERIFY(!selectComponentAsset(manifest, DriverPackage::ZooKeeperWorker, platform).has_value());
        QVERIFY(!selectComponentAsset(manifest, DriverPackage::NebulaWorker, platform).has_value());
        QVERIFY(!selectComponentAsset(manifest, DriverPackage::CassandraWorker, platform).has_value());
        QVERIFY(!selectComponentAsset(manifest, DriverPackage::ServiceBusWorker, platform).has_value());

        // Update detection independent of host version.
        WorkerManifest installed;
        installed.valid = true;
        installed.protocolVersion = 2;
        installed.workerVersion = QStringLiteral("0.64.0");
        installed.engineVersion = QStringLiteral("v1.2.2");
        installed.sha256 = sha1;
        QString remoteLabel;
        QVERIFY(isWorkerUpdateAvailableFromManifest(DriverPackage::DuckDbWorker, installed, manifest, &remoteLabel));
        QCOMPARE(remoteLabel, QStringLiteral("v1.3.0"));

        installed.engineVersion = QStringLiteral("v1.3.0");
        installed.workerVersion = QStringLiteral("1.3.0");
        installed.sha256 = sha2;
        QVERIFY(!isWorkerUpdateAvailableFromManifest(DriverPackage::DuckDbWorker, installed, manifest));

        // Same version with different sha256 still flags rebuild update.
        installed.sha256 = sha1;
        QVERIFY(isWorkerUpdateAvailableFromManifest(DriverPackage::DuckDbWorker, installed, manifest));

        // Higher installed engine version must not downgrade.
        installed.engineVersion = QStringLiteral("v1.4.0");
        installed.sha256 = sha1;
        QVERIFY(!isWorkerUpdateAvailableFromManifest(DriverPackage::DuckDbWorker, installed, manifest));

        // Active worker process delta tracking.
        const int baseActive = activeWorkerProcessCount(DriverPackage::DuckDbWorker);
        recordActiveWorkerProcessDelta(DriverPackage::DuckDbWorker, 1);
        QCOMPARE(activeWorkerProcessCount(DriverPackage::DuckDbWorker), baseActive + 1);
        recordActiveWorkerProcessDelta(DriverPackage::DuckDbWorker, -1);
        QCOMPARE(activeWorkerProcessCount(DriverPackage::DuckDbWorker), baseActive);

#ifdef QUESAIL_HAS_OPENSSL_CRYPTO
        const auto kp = generateEd25519KeyPair();
        if (!kp.privateKeyHex.isEmpty() && !kp.publicKeyHex.isEmpty()) {
            const QByteArray payload = rawJson.toUtf8();
            QString sigErr;
            const QString sigHex = signEd25519Hex(payload, kp.privateKeyHex, &sigErr);
            QVERIFY2(!sigHex.isEmpty(), qPrintable(sigErr));
            QVERIFY(verifyComponentManifestSignature(payload, sigHex.toLatin1() + '\n', kp.publicKeyHex));
            QVERIFY(!verifyComponentManifestSignature(payload + " ", sigHex.toLatin1(), kp.publicKeyHex));
            QVERIFY(!verifyComponentManifestSignature(payload, "deadbeef", kp.publicKeyHex));
        }
#endif
    }

    void duckDbBeginAndBeginTransactionScripts() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("duckdb-tx-test");
        profile.driver = DatabaseKind::DuckDb;
        profile.database = QStringLiteral(":memory:");
        const auto dialect = connectionScriptDialect(profile);
        const auto checkSplit = [&](const QString &script, int expectedCount) {
            const QByteArray utf8 = script.toUtf8();
            const std::string_view src(utf8.constData(), std::size_t(utf8.size()));
            const auto spans = sql::splitStatements(src, dialect);
            QCOMPARE(int(spans.size()), expectedCount);
            for (int i = 0; i < int(spans.size()); ++i) {
                QVERIFY2(!spans[std::size_t(i)].compound,
                         "DuckDB BEGIN/BEGIN TRANSACTION must not be treated as a compound block");
            }
            return spans;
        };

        const QString beginScript = QStringLiteral(
            "CREATE TABLE orders (id INTEGER, item VARCHAR); "
            "INSERT INTO orders VALUES (1, 'pen'), (2, 'book'), (3, 'lamp'); "
            "BEGIN; "
            "DELETE FROM orders WHERE id = 1; "
            "ROLLBACK;");
        checkSplit(beginScript, 5);

        const QString beginTxScript = QStringLiteral(
            "CREATE TABLE orders (id INTEGER, item VARCHAR); "
            "INSERT INTO orders VALUES (1, 'pen'), (2, 'book'), (3, 'lamp'); "
            "BEGIN TRANSACTION; "
            "DELETE FROM orders WHERE id = 1; "
            "ROLLBACK;");
        checkSplit(beginTxScript, 5);

        const QString commentedTxScript = QStringLiteral(
            "-- start tx\n"
            "BEGIN TRANSACTION;\n"
            "DELETE FROM orders WHERE id = 1;\n"
            "/* undo */ ROLLBACK;\n"
            "/* abort */ ABORT;");
        checkSplit(commentedTxScript, 4);

        // Live end-to-end execution check if DuckDB runtime (embedded or worker) is present.
        std::unique_ptr<Database> probe;
        try {
            probe = connectDatabase(profile);
        } catch (const std::exception &) {
            QSKIP("No live DuckDB runtime available in test environment; script-splitting assertions passed");
        }
        probe.reset();

        auto runCheck = [&](const QString &txBeginStmt, const QString &txEndStmt) {
            auto db = connectDatabase(profile);
            const auto token = cancellation();
            const QString script = QStringLiteral(
                "CREATE TABLE orders (id INTEGER, item VARCHAR);\n"
                "INSERT INTO orders VALUES (1, 'pen'), (2, 'book'), (3, 'lamp');\n"
                "%1\n"
                "DELETE FROM orders WHERE id = 1;\n"
                "%2\n"
                "SELECT COUNT(*) FROM orders;").arg(txBeginStmt, txEndStmt);
            const QByteArray utf8 = script.toUtf8();
            const std::string_view src(utf8.constData(), std::size_t(utf8.size()));
            const auto spans = sql::splitStatements(src, dialect);
            QCOMPARE(int(spans.size()), 6);
            QueryResult last;
            for (const auto &sp : spans) {
                QVERIFY(!sp.compound);
                const auto sv = sql::statementSource(src, sp, dialect);
                const QString stmt = QString::fromUtf8(sv.data(), int(sv.size()));
                last = db->execute(stmt, {}, token);
                QVERIFY2(last.error.isEmpty(), qPrintable(last.error));
            }
            QCOMPARE(last.rows.size(), 1);
            QCOMPARE(last.rows.first().first().toInt(), 3);
        };
        runCheck(QStringLiteral("BEGIN;"), QStringLiteral("ROLLBACK;"));
        runCheck(QStringLiteral("BEGIN TRANSACTION;"), QStringLiteral("ROLLBACK;"));
        runCheck(QStringLiteral("-- start tx\nBEGIN TRANSACTION;"), QStringLiteral("/* undo */ ROLLBACK;"));

        // Verify comment-prefixed transaction state transitions directly on Database.
        auto db = connectDatabase(profile);
        const auto token = cancellation();
        QCOMPARE(db->transactionState(), TransactionState::Idle);
        QVERIFY(db->execute(QStringLiteral("-- start\nBEGIN TRANSACTION;"), {}, token).error.isEmpty());
        QCOMPARE(db->transactionState(), TransactionState::Active);
        QVERIFY(db->execute(QStringLiteral("/* undo */ ROLLBACK;"), {}, token).error.isEmpty());
        QCOMPARE(db->transactionState(), TransactionState::Idle);
        QVERIFY(db->execute(QStringLiteral("BEGIN;"), {}, token).error.isEmpty());
        QCOMPARE(db->transactionState(), TransactionState::Active);
        QVERIFY(db->execute(QStringLiteral("/* abort */ ABORT;"), {}, token).error.isEmpty());
        QCOMPARE(db->transactionState(), TransactionState::Idle);
    }
};

QTEST_MAIN(DuckDbOpsAndOptionsTest)
#include "duckdb_ops_and_options_test.moc"
