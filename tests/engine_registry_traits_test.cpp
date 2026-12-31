// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/database_types.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/engine_dialect_profile.hpp"
#include "quesail/engine_registry.hpp"
#include "quesail/table_crud_templates.hpp"

#include <QFile>
#include <QTemporaryDir>

using namespace quesail;

namespace {

class StubDatabase final : public Database {
public:
    QueryResult execute(const QString &, QueryLimits, const Cancellation &) override { return {}; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("stub-1.0"); }
};

} // namespace

class EngineRegistryTraitsTest final : public QObject {
    Q_OBJECT

private slots:
    void sqliteDriverExposesStorageInspectorTrait() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("trait_test.sqlite"));
        {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.close();
        }

        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-trait");
        profile.name = QStringLiteral("Trait SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;

        auto db = connectDatabase(profile);
        QVERIFY(db != nullptr);
        QVERIFY(db->hasTrait(DriverTraitId::StorageInspector));
        QVERIFY(!db->hasTrait(DriverTraitId::CatalogProvider));
        QVERIFY(db->hasTrait(DriverTraitId::TableDesigner));
        QVERIFY(db->asTrait<ICatalogProvider>() == nullptr);

        auto *designer = db->asTrait<ITableDesigner>();
        QVERIFY(designer != nullptr);
        QVERIFY(designer->supportsTransactionalDdl());
        QCOMPARE(designer->quoteIdentifier(QStringLiteral("a\"b")), QStringLiteral("\"a\"\"b\""));

        // Verify EngineRegistry drives supportsDatabaseStorageUsage
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::PostgreSQL));
        QVERIFY(supportsDatabaseStorageUsage(DatabaseKind::OpenGauss));

        auto *inspector = db->asTrait<IStorageInspector>();
        QVERIFY(inspector != nullptr);

        StorageInspectionRequest req;
        req.profile = profile;
        DatabaseStorageSnapshot viaTrait;
        QVERIFY(inspector->inspectStorageUsage(req, cancellation(), viaTrait));
        QVERIFY(!viaTrait.databases.isEmpty());

        const DatabaseStorageSnapshot viaService =
            collectDatabaseStorageUsage(profile, {}, {}, false, cancellation());
        QVERIFY(viaService.error.isEmpty());
        QCOMPARE(viaService.totalBytes, viaTrait.totalBytes);
        QCOMPARE(int(viaService.databases.size()), int(viaTrait.databases.size()));
    }

    void customDatabaseDefaultQueryTraitReturnsNull() {
        StubDatabase stub;
        QVERIFY(!stub.hasTrait(DriverTraitId::StorageInspector));
        QVERIFY(!stub.hasTrait(DriverTraitId::CatalogProvider));
        QVERIFY(!stub.hasTrait(DriverTraitId::TableDesigner));
        QVERIFY(stub.asTrait<IStorageInspector>() == nullptr);
    }

    void builtinPostgresFamilyManifestMatchesCppTruth() {
        const auto &registry = EngineRegistry::instance();
        QVERIFY2(registry.loadErrors().isEmpty(), qPrintable(registry.loadErrors().join(QStringLiteral("; "))));
        const auto pgEngines = registry.enginesInFamily(QStringLiteral("postgres"));
        QCOMPARE(int(pgEngines.size()), 19);

        for (int i = 0; i < int(pgEngines.size()); ++i) {
            const EngineManifest &m = pgEngines.at(i);
            QVERIFY2(m.kind != DatabaseKind::Unknown, qPrintable(m.key));
            QCOMPARE(databaseKindKey(m.kind), m.key);
            QVERIFY2(m.defaultPort > 0, qPrintable(m.key));
            QVERIFY2(!m.protocol.isEmpty(), qPrintable(m.key));
            QVERIFY2(!m.dialect.isEmpty(), qPrintable(m.key));
            QVERIFY2(!m.scopeMode.isEmpty(), qPrintable(m.key));

            QVERIFY2(m.capabilities.typedPgwire == usesNativePostgres(m.kind), qPrintable(m.key));
            QVERIFY2(m.capabilities.catalogDdl == usesPostgresCatalogDdl(m.kind), qPrintable(m.key));
            QVERIFY2(m.capabilities.gaussCatalog == usesGaussCatalog(m.kind), qPrintable(m.key));
            QVERIFY2(m.capabilities.renamedCatalog == usesRenamedPostgresCatalog(m.kind), qPrintable(m.key));
            QVERIFY2(m.capabilities.distributed == isDistributedPostgres(m.kind), qPrintable(m.key));
            QVERIFY2(m.capabilities.tableDesignJdbc == usesPostgresTableDesignJdbc(m.kind), qPrintable(m.key));
            QVERIFY2(m.capabilities.storageUsage == supportsDatabaseStorageUsage(m.kind), qPrintable(m.key));
        }

        const auto gauss = registry.find(DatabaseKind::GaussDb);
        QVERIFY(gauss.has_value());
        QCOMPARE(gauss->defaultPort, 8000);
        QCOMPARE(gauss->inherits, QStringLiteral("opengauss"));
        QCOMPARE(gauss->protocol, QStringLiteral("jdbc"));
        QVERIFY(gauss->capabilities.tableDesignJdbc);

        const auto uxdb = registry.find(DatabaseKind::UxDb);
        QVERIFY(uxdb.has_value());
        QCOMPARE(uxdb->defaultPort, 5432);
        QCOMPARE(uxdb->inherits, QStringLiteral("kingbase"));
        QVERIFY(uxdb->capabilities.renamedCatalog);
        QVERIFY(uxdb->capabilities.tableDesignJdbc);
    }

    void manifestInheritanceOverridesAndCycleRejection() {
        EngineRegistry reg;
        QString err;
        const QByteArray validJson = R"JSON({
            "schemaVersion": 1,
            "family": "test-family",
            "engines": [
                {
                    "key": "postgres",
                    "protocol": "pgwire",
                    "dialect": "postgresql",
                    "scopeMode": "database_and_schema",
                    "defaultPort": 5432,
                    "capabilities": {
                        "transactions": true,
                        "catalogDdl": true,
                        "distributed": false
                    }
                },
                {
                    "key": "custom-base",
                    "abstract": true,
                    "inherits": "postgres",
                    "defaultPort": 6543,
                    "capabilities": {
                        "distributed": true
                    }
                },
                {
                    "key": "cockroachdb",
                    "inherits": "custom-base",
                    "defaultPort": 26257
                }
            ]
        })JSON";
        QVERIFY2(reg.loadManifestJson(validJson, &err), qPrintable(err));
        QCOMPARE(reg.count(), 3);
        const auto crdb = reg.find(DatabaseKind::CockroachDb);
        QVERIFY(crdb.has_value());
        QCOMPARE(crdb->defaultPort, 26257);
        QCOMPARE(crdb->protocol, QStringLiteral("pgwire"));
        QVERIFY(crdb->capabilities.transactions);
        QVERIFY(crdb->capabilities.catalogDdl);
        QVERIFY(crdb->capabilities.distributed);

        // Missing parent fails atomically without altering existing registry.
        const QByteArray missingParent = R"JSON({
            "engines": [
                { "key": "postgres", "inherits": "does-not-exist" }
            ]
        })JSON";
        err.clear();
        QVERIFY(!reg.loadManifestJson(missingParent, &err));
        QVERIFY(err.contains(QStringLiteral("Missing parent")));
        QCOMPARE(reg.count(), 3);
        QCOMPARE(reg.find(DatabaseKind::CockroachDb)->defaultPort, 26257);

        // Cycle detection fails atomically.
        const QByteArray cycleJson = R"JSON({
            "engines": [
                { "key": "cycle-a", "abstract": true, "inherits": "cycle-b" },
                { "key": "cycle-b", "abstract": true, "inherits": "cycle-a" }
            ]
        })JSON";
        err.clear();
        QVERIFY(!reg.loadManifestJson(cycleJson, &err));
        QVERIFY(err.contains(QStringLiteral("cycle")));
        QCOMPARE(reg.count(), 3);
        QVERIFY(!reg.containsKey(QStringLiteral("cycle-a")));
    }

    void multiFamilyManifestsAndCrudTemplateDelegation() {
        const auto &registry = EngineRegistry::instance();
        QVERIFY2(registry.loadErrors().isEmpty(),
                 qPrintable(registry.loadErrors().join(QStringLiteral("; "))));
        QCOMPARE(registry.count(), 95);
        QCOMPARE(int(registry.allEngines().size()), registry.count());

        const QStringList families = registry.families();
        for (const char *expected : {"postgres", "mysql", "oracle", "sqlite", "sqlserver",
                                     "redis", "db2", "firebird", "saphana", "clickhouse",
                                     "mongodb", "cassandra", "messaging", "graph", "timeseries", "search", "kv"}) {
            QVERIFY2(families.contains(QString::fromLatin1(expected)), expected);
        }

        QCOMPARE(registry.defaultPortFor(DatabaseKind::MySQL), 3306);
        QCOMPARE(registry.defaultPortFor(DatabaseKind::TiDB), 4000);
        QCOMPARE(registry.defaultPortFor(DatabaseKind::Oracle), 1521);
        QCOMPARE(registry.defaultPortFor(DatabaseKind::Dameng), 5236);
        QCOMPARE(registry.defaultPortFor(DatabaseKind::SQLServer), 1433);
        QCOMPARE(registry.defaultPortFor(DatabaseKind::AliyunTair), 6379);
        QCOMPARE(registry.defaultPortFor(DatabaseKind::Kvrocks), 6666);

        QVERIFY(registry.isInFamily(DatabaseKind::MariaDB, QStringLiteral("mysql")));
        QVERIFY(registry.isInFamily(DatabaseKind::Dameng, QStringLiteral("oracle")));
        QVERIFY(registry.isInFamily(DatabaseKind::AliyunTair, QStringLiteral("redis")));

        // Verify every loaded manifest resolves to its canonical DatabaseKind key.
        const auto all = registry.allEngines();
        for (int i = 0; i < int(all.size()); ++i) {
            const auto &m = all.at(i);
            QVERIFY2(m.kind != DatabaseKind::Unknown, qPrintable(m.key));
            QCOMPARE(databaseKindKey(m.kind), m.key);
            if (!m.capabilities.isNoSql && !m.capabilities.isTimeSeries && m.family != QLatin1String("analytical"))
                QVERIFY2(!m.upsertStyle.isEmpty(), qPrintable(m.key));
        }

        // Verify expanded EngineDialectProfile helpers driven by EngineRegistry manifests.
        QCOMPARE(engineFamilyKind(DatabaseKind::PostgreSQL), SqlDialectFamily::Postgres);
        QCOMPARE(engineFamilyKind(DatabaseKind::OpenGauss), SqlDialectFamily::Postgres);
        QCOMPARE(engineFamilyKind(DatabaseKind::MariaDB), SqlDialectFamily::MySql);
        QCOMPARE(engineFamilyKind(DatabaseKind::Dameng), SqlDialectFamily::Oracle);
        QCOMPARE(engineFamilyKind(DatabaseKind::DuckDb), SqlDialectFamily::DuckDb);
        QCOMPARE(engineFamilyKind(DatabaseKind::MongoDb), SqlDialectFamily::Mongo);
        QCOMPARE(engineFamilyKind(DatabaseKind::Kafka), SqlDialectFamily::MessageQueue);
        QCOMPARE(engineFamilyKind(DatabaseKind::Neo4j), SqlDialectFamily::Graph);
        QCOMPARE(quoteEngineIdentifier(DatabaseKind::PostgreSQL, QStringLiteral("my\"col")),
                 QStringLiteral("\"my\"\"col\""));
        QCOMPARE(quoteEngineIdentifier(DatabaseKind::MySQL, QStringLiteral("col`x")),
                 QStringLiteral("`col``x`"));
        QCOMPARE(quoteEngineIdentifier(DatabaseKind::SQLServer, QStringLiteral("a]b")),
                 QStringLiteral("[a]]b]"));
        QCOMPARE(formatEngineLimitClause(DatabaseKind::PostgreSQL, QStringLiteral("SELECT * FROM t;"), 10, 5),
                 QStringLiteral("SELECT * FROM t LIMIT 10 OFFSET 5"));
        QCOMPARE(formatEngineLimitClause(DatabaseKind::Oracle, QStringLiteral("SELECT * FROM t"), 10, 0),
                 QStringLiteral("SELECT * FROM t FETCH FIRST 10 ROWS ONLY"));
        QCOMPARE(formatEngineLimitClause(DatabaseKind::SQLServer, QStringLiteral("SELECT * FROM t"), 10, 0),
                 QStringLiteral("SELECT TOP 10 * FROM (SELECT * FROM t) AS q"));
        QCOMPARE(engineUriScheme(DatabaseKind::PostgreSQL), QStringLiteral("postgresql"));
        QCOMPARE(engineDefaultSchema(DatabaseKind::PostgreSQL), QStringLiteral("public"));
        QCOMPARE(engineDefaultSchema(DatabaseKind::SQLServer), QStringLiteral("dbo"));
        QVERIFY(engineSupportsTransactionalDdl(DatabaseKind::PostgreSQL));
        QVERIFY(!engineSupportsTransactionalDdl(DatabaseKind::MySQL));

        // Verify manifest-driven UPSERT / MERGE SQL matches legacy behavior.
        TableDefinition def;
        def.node.schema = QStringLiteral("app");
        def.node.name = QStringLiteral("orders");
        TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("bigint");
        idCol.primaryKey = 1;
        TableColumn totalCol;
        totalCol.name = QStringLiteral("total");
        totalCol.type = QStringLiteral("decimal(10,2)");
        def.columns = QVector<TableColumn>{idCol, totalCol};

        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::MySQL, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON DUPLICATE KEY UPDATE")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::TiDB, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON DUPLICATE KEY UPDATE")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::MariaDB, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON DUPLICATE KEY UPDATE")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::PostgreSQL, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON CONFLICT")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::SQLite, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON CONFLICT")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::Turso, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON CONFLICT")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::RisingWave, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("ON CONFLICT")));

        const QString oracleMerge =
            buildTableCrudTemplateSql(def, DatabaseKind::Oracle, TableCrudTemplateKind::UpsertMerge);
        QVERIFY(oracleMerge.contains(QStringLiteral("MERGE INTO")));
        QVERIFY(oracleMerge.contains(QStringLiteral("FROM DUAL")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::Dameng, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("FROM DUAL")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::YashanDb, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("FROM DUAL")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::Db2, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("FROM SYSIBM.SYSDUMMY1")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::Firebird, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("FROM RDB$DATABASE")));
        QVERIFY(buildTableCrudTemplateSql(def, DatabaseKind::SapHana, TableCrudTemplateKind::UpsertMerge)
                    .contains(QStringLiteral("FROM DUMMY")));

        const QString sqlServerMerge =
            buildTableCrudTemplateSql(def, DatabaseKind::SQLServer, TableCrudTemplateKind::UpsertMerge);
        QVERIFY(sqlServerMerge.contains(QStringLiteral("MERGE INTO")));
        QVERIFY(!sqlServerMerge.contains(QStringLiteral("FROM DUAL")));
    }

    void transactionAndSavepointCapabilitiesFromManifests() {
        // PG-family engines: savepoints supported + statement error aborts transaction + RELEASE SAVEPOINT.
        for (DatabaseKind k : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss, DatabaseKind::MogDb,
                               DatabaseKind::GaussDb, DatabaseKind::Kingbase, DatabaseKind::UxDb,
                               DatabaseKind::CockroachDb, DatabaseKind::YugabyteDb,
                               DatabaseKind::Hologres, DatabaseKind::KwDb}) {
            QVERIFY2(engineSupportsSavepoints(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(engineStatementErrorAbortsTransaction(k), qPrintable(databaseKindKey(k)));
            QCOMPARE(engineSavepointSql(k, QStringLiteral("sp")), QStringLiteral("SAVEPOINT sp"));
            QCOMPARE(engineRollbackToSavepointSql(k, QStringLiteral("sp")), QStringLiteral("ROLLBACK TO SAVEPOINT sp"));
            QCOMPARE(engineReleaseSavepointSql(k, QStringLiteral("sp")), QStringLiteral("RELEASE SAVEPOINT sp"));
        }

        // Abort-on-error engines without savepoint support.
        for (DatabaseKind k : {DatabaseKind::DuckDb, DatabaseKind::Redshift, DatabaseKind::Materialize,
                               DatabaseKind::Netezza, DatabaseKind::SpannerPostgres}) {
            QVERIFY2(!engineSupportsSavepoints(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(engineStatementErrorAbortsTransaction(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(engineSavepointSql(k, QStringLiteral("sp")).isEmpty(), qPrintable(databaseKindKey(k)));
            QVERIFY2(engineRollbackToSavepointSql(k, QStringLiteral("sp")).isEmpty(), qPrintable(databaseKindKey(k)));
            QVERIFY2(engineReleaseSavepointSql(k, QStringLiteral("sp")).isEmpty(), qPrintable(databaseKindKey(k)));
        }

        // DB2 requires ON ROLLBACK RETAIN CURSORS and has no RELEASE SAVEPOINT.
        QVERIFY(engineSupportsSavepoints(DatabaseKind::Db2));
        QVERIFY(!engineStatementErrorAbortsTransaction(DatabaseKind::Db2));
        QCOMPARE(engineSavepointSql(DatabaseKind::Db2, QStringLiteral("sp")),
                 QStringLiteral("SAVEPOINT sp ON ROLLBACK RETAIN CURSORS"));
        QCOMPARE(engineRollbackToSavepointSql(DatabaseKind::Db2, QStringLiteral("sp")),
                 QStringLiteral("ROLLBACK TO SAVEPOINT sp"));
        QVERIFY(engineReleaseSavepointSql(DatabaseKind::Db2, QStringLiteral("sp")).isEmpty());

        // SQL Server uses SAVE TRANSACTION / ROLLBACK TRANSACTION.
        QVERIFY(engineSupportsSavepoints(DatabaseKind::SQLServer));
        QVERIFY(!engineStatementErrorAbortsTransaction(DatabaseKind::SQLServer));
        QCOMPARE(engineSavepointSql(DatabaseKind::SQLServer, QStringLiteral("sp")),
                 QStringLiteral("SAVE TRANSACTION sp"));
        QCOMPARE(engineRollbackToSavepointSql(DatabaseKind::SQLServer, QStringLiteral("sp")),
                 QStringLiteral("ROLLBACK TRANSACTION sp"));
        QVERIFY(engineReleaseSavepointSql(DatabaseKind::SQLServer, QStringLiteral("sp")).isEmpty());

        // Oracle-family & Informix/SAP HANA: savepoints without RELEASE SAVEPOINT.
        for (DatabaseKind k : {DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle, DatabaseKind::Dameng,
                               DatabaseKind::YashanDb, DatabaseKind::Oscar, DatabaseKind::SunDb,
                               DatabaseKind::XuguDb, DatabaseKind::SapHana,
                               DatabaseKind::Informix, DatabaseKind::GBase8s}) {
            QVERIFY2(engineSupportsSavepoints(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(!engineStatementErrorAbortsTransaction(k), qPrintable(databaseKindKey(k)));
            QCOMPARE(engineSavepointSql(k, QStringLiteral("sp")), QStringLiteral("SAVEPOINT sp"));
            QCOMPARE(engineRollbackToSavepointSql(k, QStringLiteral("sp")), QStringLiteral("ROLLBACK TO SAVEPOINT sp"));
            QVERIFY2(engineReleaseSavepointSql(k, QStringLiteral("sp")).isEmpty(), qPrintable(databaseKindKey(k)));
        }

        // Standard savepoint engines with RELEASE SAVEPOINT.
        for (DatabaseKind k : {DatabaseKind::MySQL, DatabaseKind::TiDB, DatabaseKind::SQLite,
                               DatabaseKind::Firebird, DatabaseKind::H2, DatabaseKind::H2Legacy,
                               DatabaseKind::HsqlDb, DatabaseKind::Derby,
                               DatabaseKind::Vertica, DatabaseKind::Exasol}) {
            QVERIFY2(engineSupportsSavepoints(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(!engineStatementErrorAbortsTransaction(k), qPrintable(databaseKindKey(k)));
            QCOMPARE(engineSavepointSql(k, QStringLiteral("sp")), QStringLiteral("SAVEPOINT sp"));
            QCOMPARE(engineReleaseSavepointSql(k, QStringLiteral("sp")), QStringLiteral("RELEASE SAVEPOINT sp"));
        }

        // Non-savepoint / non-aborting engines.
        for (DatabaseKind k : {DatabaseKind::ClickHouse, DatabaseKind::Doris, DatabaseKind::StarRocks,
                               DatabaseKind::SingleStore, DatabaseKind::Snowflake, DatabaseKind::Teradata,
                               DatabaseKind::Turso, DatabaseKind::CloudflareD1, DatabaseKind::Rqlite,
                               DatabaseKind::RisingWave}) {
            QVERIFY2(!engineSupportsSavepoints(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(!engineStatementErrorAbortsTransaction(k), qPrintable(databaseKindKey(k)));
        }

        // SAP ASE (T-SQL SAVE TRANSACTION), MonetDB (abort-on-error + standard savepoint), InterSystems IRIS/Cache.
        QVERIFY(engineSupportsSavepoints(DatabaseKind::SapAse));
        QVERIFY(!engineStatementErrorAbortsTransaction(DatabaseKind::SapAse));
        QCOMPARE(engineSavepointSql(DatabaseKind::SapAse, QStringLiteral("sp")),
                 QStringLiteral("SAVE TRANSACTION sp"));
        QCOMPARE(engineRollbackToSavepointSql(DatabaseKind::SapAse, QStringLiteral("sp")),
                 QStringLiteral("ROLLBACK TRANSACTION sp"));
        QVERIFY(engineReleaseSavepointSql(DatabaseKind::SapAse, QStringLiteral("sp")).isEmpty());

        QVERIFY(engineSupportsSavepoints(DatabaseKind::MonetDb));
        QVERIFY(engineStatementErrorAbortsTransaction(DatabaseKind::MonetDb));
        QCOMPARE(engineSavepointSql(DatabaseKind::MonetDb, QStringLiteral("sp")),
                 QStringLiteral("SAVEPOINT sp"));
        QCOMPARE(engineReleaseSavepointSql(DatabaseKind::MonetDb, QStringLiteral("sp")),
                 QStringLiteral("RELEASE SAVEPOINT sp"));

        for (DatabaseKind k : {DatabaseKind::Iris, DatabaseKind::Cache}) {
            QVERIFY2(engineSupportsSavepoints(k), qPrintable(databaseKindKey(k)));
            QVERIFY2(!engineStatementErrorAbortsTransaction(k), qPrintable(databaseKindKey(k)));
            QCOMPARE(engineSavepointSql(k, QStringLiteral("sp")), QStringLiteral("SAVEPOINT sp"));
            QVERIFY2(engineReleaseSavepointSql(k, QStringLiteral("sp")).isEmpty(), qPrintable(databaseKindKey(k)));
        }
    }
};

QTEST_MAIN(EngineRegistryTraitsTest)
#include "engine_registry_traits_test.moc"
