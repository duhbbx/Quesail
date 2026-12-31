// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "quesail/database.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/database_types.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/engine_registry.hpp"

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
        QVERIFY(!db->hasTrait(DriverTraitId::TableDesigner));
        QVERIFY(db->asTrait<ICatalogProvider>() == nullptr);
        QVERIFY(db->asTrait<ITableDesigner>() == nullptr);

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
        QCOMPARE(int(pgEngines.size()), 18);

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
};

QTEST_MAIN(EngineRegistryTraitsTest)
#include "engine_registry_traits_test.moc"
