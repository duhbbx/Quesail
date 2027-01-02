// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/catalog_fast_sql.hpp"
#include "quesail/catalog_tree_cache.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/profile_store.hpp"

#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

class CatalogTreeCacheTest final : public QObject {
    Q_OBJECT

private slots:
    void adaptiveTierTransitionsAndRecovery() {
        CatalogScopePerf perf;
        // Default fast small scope stays Standard.
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Standard);

        updateCatalogScopePerf(perf, 250, 120, false, 1000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Standard);

        // Two consecutive >=1000ms loads upgrade to Lightweight.
        updateCatalogScopePerf(perf, 1100, 300, false, 2000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Standard);
        updateCatalogScopePerf(perf, 1150, 320, false, 3000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Lightweight);

        // Explicit Standard mode never degrades.
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Standard, perf), CatalogAdaptiveTier::Standard);
        // Explicit Large mode always stays Large.
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Large, CatalogScopePerf{}), CatalogAdaptiveTier::Large);

        // Fast small refresh recovers back to Standard.
        updateCatalogScopePerf(perf, 200, 80, false, 4000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Standard);

        // Single >=1500ms load upgrades directly to Lightweight.
        updateCatalogScopePerf(perf, 1800, 200, false, 5000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Lightweight);

        // >=2000 nodes upgrades to Lightweight even if fast.
        updateCatalogScopePerf(perf, 300, 2500, false, 6000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Lightweight);

        // >=4000ms, >=10000 nodes, or truncated upgrades to Large.
        updateCatalogScopePerf(perf, 4500, 100, false, 7000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Large);

        updateCatalogScopePerf(perf, 200, 10500, false, 8000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Large);

        // Fast low-limit truncation (200ms, 500 rows) must NOT falsely promote to Large.
        updateCatalogScopePerf(perf, 200, 500, true, 9000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Standard);

        // Heavy truncation (>=500ms or >=1000 rows) promotes to Large.
        updateCatalogScopePerf(perf, 600, 500, true, 10000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Large);
        updateCatalogScopePerf(perf, 200, 1200, true, 11000);
        QCOMPARE(evaluateCatalogAdaptiveTier(CatalogLoadMode::Auto, perf), CatalogAdaptiveTier::Large);
    }

    void perfScopeKeySeparatesFolderKinds() {
        CatalogNode tables;
        tables.kind = QStringLiteral("tables");
        tables.database = QStringLiteral("app");
        tables.schema = QStringLiteral("public");

        CatalogNode views = tables;
        views.kind = QStringLiteral("views");

        QVERIFY(catalogPerfScopeKey(tables) != catalogPerfScopeKey(views));
    }

    void asyncWriteZlibDiskRoundTripAndPerfInvalidation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("async_cache.sqlite"));
        CatalogTreeCache cache(dbPath, 16, 4 * 1024 * 1024);

        CatalogNode parentA;
        parentA.kind = QStringLiteral("tables");
        parentA.database = QStringLiteral("app");
        parentA.schema = QStringLiteral("s1");

        CachedCatalogFolder folderA;
        for (int i = 0; i < 64; ++i) {
            CatalogNode t;
            t.kind = QStringLiteral("table");
            t.database = QStringLiteral("app");
            t.schema = QStringLiteral("s1");
            t.name = QStringLiteral("tbl_%1").arg(i);
            t.object = t.name;
            folderA.nodes.append(t);
        }
        folderA.updatedMs = 12345;
        const QString keyA = catalogTreeScopeKey(parentA);
        const QString perfKeyA = catalogPerfScopeKey(parentA);

        CatalogNode parentB = parentA;
        parentB.schema = QStringLiteral("s2");
        const QString perfKeyB = catalogPerfScopeKey(parentB);

        CatalogScopePerf perfSlow;
        perfSlow.lastElapsedMs = 2200;
        perfSlow.lastNodeCount = 3000;
        perfSlow.updatedMs = 12345;

        cache.saveFolderAsync(QStringLiteral("p1"), keyA, folderA);
        cache.savePerfAsync(QStringLiteral("p1"), perfKeyA, perfSlow);
        cache.savePerfAsync(QStringLiteral("p1"), perfKeyB, perfSlow);
        cache.flush();

        // Bypass in-memory hot cache and verify zlib-compressed SQLite disk round-trip.
        cache.clearMemoryCache();
        const auto diskFolder = cache.loadFolder(QStringLiteral("p1"), keyA);
        QVERIFY(diskFolder.has_value());
        QCOMPARE(int(diskFolder->nodes.size()), 64);
        QCOMPARE(diskFolder->nodes.last().name, QStringLiteral("tbl_63"));
        QCOMPARE(cache.loadPerf(QStringLiteral("p1"), perfKeyA).lastElapsedMs, qint64(2200));

        // Scoped clearPerf resets only s1, keeping s2 perf intact.
        cache.invalidateScope(QStringLiteral("p1"), QStringLiteral("app"), QStringLiteral("s1"), true);
        cache.clearMemoryCache();
        QVERIFY(!cache.loadFolder(QStringLiteral("p1"), keyA).has_value());
        QCOMPARE(cache.loadPerf(QStringLiteral("p1"), perfKeyA).lastElapsedMs, qint64(0));
        QCOMPARE(cache.loadPerf(QStringLiteral("p1"), perfKeyB).lastElapsedMs, qint64(2200));
    }

    void catalogTreeCacheRoundTripAndLruEviction() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("cache.sqlite"));
        CatalogTreeCache cache(dbPath, 2, 1024 * 1024);

        CatalogNode parentA;
        parentA.kind = QStringLiteral("tables");
        parentA.database = QStringLiteral("app");
        parentA.schema = QStringLiteral("public");

        CachedCatalogFolder folderA;
        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.database = QStringLiteral("app");
        tbl.schema = QStringLiteral("public");
        tbl.name = QStringLiteral("orders");
        tbl.object = QStringLiteral("orders");
        tbl.comment = QStringLiteral("订单表");
        folderA.nodes.append(tbl);
        folderA.truncated = true;
        folderA.nextCursor = QStringLiteral("orders");
        folderA.elapsedMs = 320;
        folderA.updatedMs = 1000;

        const QString keyA = catalogTreeScopeKey(parentA);
        QVERIFY(cache.saveFolder(QStringLiteral("p1"), keyA, folderA));

        const auto loadedA = cache.loadFolder(QStringLiteral("p1"), keyA);
        QVERIFY(loadedA.has_value());
        QCOMPARE(int(loadedA->nodes.size()), 1);
        QCOMPARE(loadedA->nodes.first().name, QStringLiteral("orders"));
        QCOMPARE(loadedA->nodes.first().comment, QStringLiteral("订单表"));
        QCOMPARE(loadedA->truncated, true);
        QCOMPARE(loadedA->nextCursor, QStringLiteral("orders"));

        // Save perf profile and verify round-trip.
        CatalogScopePerf perf;
        perf.lastElapsedMs = 2100;
        perf.lastNodeCount = 3400;
        perf.consecutiveSlowCount = 2;
        perf.updatedMs = 1000;
        const QString perfKey = catalogPerfScopeKey(parentA);
        QVERIFY(cache.savePerf(QStringLiteral("p1"), perfKey, perf));
        const CatalogScopePerf loadedPerf = cache.loadPerf(QStringLiteral("p1"), perfKey);
        QCOMPARE(loadedPerf.lastElapsedMs, qint64(2100));
        QCOMPARE(loadedPerf.lastNodeCount, 3400);
        QCOMPARE(loadedPerf.consecutiveSlowCount, 2);

        // Save 2 more newer folders -> oldest (folderA) evicted by LRU cap (2).
        CatalogNode parentB = parentA;
        parentB.schema = QStringLiteral("b");
        CachedCatalogFolder folderB = folderA;
        folderB.updatedMs = 2000;
        QVERIFY(cache.saveFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentB), folderB));

        CatalogNode parentC = parentA;
        parentC.schema = QStringLiteral("c");
        CachedCatalogFolder folderC = folderA;
        folderC.updatedMs = 3000;
        QVERIFY(cache.saveFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentC), folderC));

        QVERIFY(!cache.loadFolder(QStringLiteral("p1"), keyA).has_value());
        QVERIFY(cache.loadFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentB)).has_value());
        QVERIFY(cache.loadFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentC)).has_value());

        // Scope invalidation clears only matching schema.
        cache.invalidateScope(QStringLiteral("p1"), QStringLiteral("app"), QStringLiteral("b"));
        QVERIFY(!cache.loadFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentB)).has_value());
        QVERIFY(cache.loadFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentC)).has_value());

        // Profile invalidation clears remaining cache and perf.
        cache.invalidateProfile(QStringLiteral("p1"));
        QVERIFY(!cache.loadFolder(QStringLiteral("p1"), catalogTreeScopeKey(parentC)).has_value());
        QCOMPARE(cache.loadPerf(QStringLiteral("p1"), perfKey).lastElapsedMs, qint64(0));
    }

    void fastCatalogSqlBuilders() {
        // MySQL: never SELECT *, skips InnoDB stats when !includeTableStats, pushes LIMIT N+1 + cursor + prefix.
        {
            CatalogFastSqlRequest req;
            req.driver = DatabaseKind::MySQL;
            req.kind = QStringLiteral("tables");
            req.databaseLiteral = QStringLiteral("'app_db'");
            req.limit = 500;
            req.cursorName = QStringLiteral("ord'er");
            req.prefixFilter = QStringLiteral("t_100%");

            const QString stdNoStats = buildFastMySqlTablesSql(req);
            QVERIFY(!stdNoStats.contains(QStringLiteral("SELECT *")));
            QVERIFY(stdNoStats.contains(QStringLiteral("TABLE_COMMENT")));
            QVERIFY(!stdNoStats.contains(QStringLiteral("TABLE_ROWS")));
            QVERIFY(stdNoStats.contains(QStringLiteral("LIMIT 501")));
            QVERIFY(stdNoStats.contains(QStringLiteral("table_name > 'ord''er'")));
            QVERIFY(stdNoStats.contains(QStringLiteral("LIKE 't\\\\_100\\\\%%'")));

            req.includeTableStats = true;
            const QString stdWithStats = buildFastMySqlTablesSql(req);
            QVERIFY(stdWithStats.contains(QStringLiteral("TABLE_ROWS")));
            QVERIFY(stdWithStats.contains(QStringLiteral("DATA_LENGTH")));

            req.lightweight = true;
            const QString light = buildFastMySqlTablesSql(req);
            QVERIFY(light.contains(QStringLiteral("SELECT TABLE_NAME, TABLE_TYPE FROM")));
            QVERIFY(!light.contains(QStringLiteral("TABLE_COMMENT")));
            QVERIFY(!light.contains(QStringLiteral("TABLE_ROWS")));

            // MySQL-compatible dialects with varying information_schema columns use SELECT * with stats.
            req.driver = DatabaseKind::Doris;
            req.lightweight = false;
            req.includeTableStats = true;
            const QString dorisStats = buildFastMySqlTablesSql(req);
            QVERIFY(dorisStats.contains(QStringLiteral("SELECT * FROM information_schema.tables")));
            QVERIFY(dorisStats.contains(QStringLiteral("LIMIT 501")));
            req.lightweight = true;
            const QString dorisLight = buildFastMySqlTablesSql(req);
            QVERIFY(dorisLight.contains(QStringLiteral("SELECT TABLE_NAME, TABLE_TYPE FROM")));
        }

        // PostgreSQL: direct pg_catalog.pg_class (no information_schema.tables), optional pg_description, LIMIT N+1.
        {
            CatalogFastSqlRequest req;
            req.driver = DatabaseKind::PostgreSQL;
            req.kind = QStringLiteral("tables");
            req.schemaLiteral = QStringLiteral("'public'");
            req.limit = 1000;
            req.pgExcludeChildPartitions = true;
            req.cursorName = QStringLiteral("tbl_a");

            const QString stdPg = buildFastPostgresRelationsSql(req);
            QVERIFY(stdPg.contains(QStringLiteral("pg_catalog.pg_class")));
            QVERIFY(!stdPg.contains(QStringLiteral("information_schema.tables")));
            QVERIFY(stdPg.contains(QStringLiteral("LEFT JOIN pg_catalog.pg_description")));
            QVERIFY(stdPg.contains(QStringLiteral("c.relname > 'tbl_a'")));
            QVERIFY(stdPg.contains(QStringLiteral("LIMIT 1001")));

            req.lightweight = true;
            const QString lightPg = buildFastPostgresRelationsSql(req);
            QVERIFY(!lightPg.contains(QStringLiteral("pg_description")));
        }

        // SQL Server: TOP (N+1) + optional extended_properties join.
        {
            CatalogFastSqlRequest req;
            req.driver = DatabaseKind::SQLServer;
            req.kind = QStringLiteral("tables");
            req.schemaLiteral = QStringLiteral("N'dbo'");
            req.limit = 200;

            const QString stdMs = buildFastSqlServerTablesSql(req);
            QVERIFY(stdMs.contains(QStringLiteral("TOP (201)")));
            QVERIFY(stdMs.contains(QStringLiteral("sys.extended_properties")));

            req.lightweight = true;
            const QString lightMs = buildFastSqlServerTablesSql(req);
            QVERIFY(lightMs.contains(QStringLiteral("TOP (201)")));
            QVERIFY(!lightMs.contains(QStringLiteral("sys.extended_properties")));
        }

        // Oracle: ROWNUM <= N+1 + optional all_tab_comments join.
        {
            CatalogFastSqlRequest req;
            req.driver = DatabaseKind::Oracle;
            req.kind = QStringLiteral("tables");
            req.schemaLiteral = QStringLiteral("'HR'");
            req.limit = 300;

            const QString stdOra = buildFastOracleRelationsSql(req);
            QVERIFY(stdOra.contains(QStringLiteral("ROWNUM <= 301")));
            QVERIFY(stdOra.contains(QStringLiteral("all_tab_comments")));

            req.lightweight = true;
            const QString lightOra = buildFastOracleRelationsSql(req);
            QVERIFY(lightOra.contains(QStringLiteral("ROWNUM <= 301")));
            QVERIFY(!lightOra.contains(QStringLiteral("all_tab_comments")));
        }

        // Prefix-pushdown capability helper matches actual catalog.cpp fast SQL paths.
        QVERIFY(supportsFastCatalogPrefixPushdown(DatabaseKind::MySQL, QStringLiteral("tables")));
        QVERIFY(!supportsFastCatalogPrefixPushdown(DatabaseKind::MySQL, QStringLiteral("views")));
        QVERIFY(supportsFastCatalogPrefixPushdown(DatabaseKind::PostgreSQL, QStringLiteral("tables")));
        QVERIFY(supportsFastCatalogPrefixPushdown(DatabaseKind::PostgreSQL, QStringLiteral("views")));
        QVERIFY(!supportsFastCatalogPrefixPushdown(DatabaseKind::PostgreSQL, QStringLiteral("functions")));
        QVERIFY(supportsFastCatalogPrefixPushdown(DatabaseKind::SQLServer, QStringLiteral("tables")));
        QVERIFY(supportsFastCatalogPrefixPushdown(DatabaseKind::Oracle, QStringLiteral("tables")));
        QVERIFY(supportsFastCatalogPrefixPushdown(DatabaseKind::Oracle, QStringLiteral("views")));
        QVERIFY(!supportsFastCatalogPrefixPushdown(DatabaseKind::SQLite, QStringLiteral("tables")));
    }

    void connectionOptionsCatalogLoadModeRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(dir.filePath(QStringLiteral("profiles.sqlite")));

        ConnectionProfile pAuto;
        pAuto.id = QStringLiteral("m-auto");
        pAuto.name = QStringLiteral("Auto");
        pAuto.driver = DatabaseKind::PostgreSQL;
        pAuto.advanced.catalogLoadMode = CatalogLoadMode::Auto;

        ConnectionProfile pStd = pAuto;
        pStd.id = QStringLiteral("m-std");
        pStd.advanced.catalogLoadMode = CatalogLoadMode::Standard;

        ConnectionProfile pLarge = pAuto;
        pLarge.id = QStringLiteral("m-large");
        pLarge.advanced.catalogLoadMode = CatalogLoadMode::Large;

        store.save({pAuto, pStd, pLarge});
        const auto loaded = store.load();
        QCOMPARE(int(loaded.size()), 3);
        QCOMPARE(loaded.at(0).advanced.catalogLoadMode, CatalogLoadMode::Auto);
        QCOMPARE(loaded.at(1).advanced.catalogLoadMode, CatalogLoadMode::Standard);
        QCOMPARE(loaded.at(2).advanced.catalogLoadMode, CatalogLoadMode::Large);
    }
};

QTEST_MAIN(CatalogTreeCacheTest)
#include "catalog_tree_cache_test.moc"
