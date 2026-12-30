// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "object_filter_dialog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/catalog_filter.hpp"
#include "quesail/database.hpp"
#include "quesail/local_database_create.hpp"
#include "quesail/ui_theme.hpp"

#include <QDir>
#include <QJsonObject>
#include <QPixmap>
#include <QTemporaryDir>
#include <QTest>

using namespace quesail;

class CatalogFilterTest : public QObject {
    Q_OBJECT

private slots:
    void wildcardAndRegexMatching() {
        CatalogObjectFilter f;
        f.includePatterns = QStringList{QStringLiteral("ord_*"), QStringLiteral("pay_%")};
        f.excludePatterns = QStringList{QStringLiteral("*_bak"), QStringLiteral("ord_tmp_?")};

        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("ord_items"), f));
        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("ORD_HEADER"), f));
        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("pay_records"), f));
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("ord_items_bak"), f));
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("ord_tmp_1"), f));
        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("ord_tmp_12"), f));
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("users"), f));

        // Escaped wildcard matches literal underscore/percent.
        CatalogObjectFilter escaped;
        escaped.includePatterns = QStringList{QStringLiteral("a\\_b")};
        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("a_b"), escaped));
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("axb"), escaped));

        // Case-sensitive mode.
        f.caseSensitive = true;
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("ORD_HEADER"), f));

        // Regex mode + invalid regex validation.
        CatalogObjectFilter rx;
        rx.useRegex = true;
        rx.excludePatterns = QStringList{QStringLiteral(".*_20\\d{2}(0[1-9]|1[0-2])(\\d{2})?$")};
        QString err;
        QVERIFY(validateCatalogObjectFilter(rx, &err));
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("orders_202501"), rx));
        QVERIFY(!matchesCatalogObjectFilter(QStringLiteral("orders_20250131"), rx));
        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("orders_core"), rx));

        CatalogObjectFilter bad;
        bad.useRegex = true;
        bad.includePatterns = QStringList{QStringLiteral("[unclosed")};
        QVERIFY(!validateCatalogObjectFilter(bad, &err));
        QVERIFY(!err.isEmpty());

        // Disabled filter lets everything through.
        f.enabled = false;
        QVERIFY(matchesCatalogObjectFilter(QStringLiteral("users"), f));

        // Prefix suggestion helper.
        QCOMPARE(suggestPrefixPatternForObject(QStringLiteral("tmp_orders")), QStringLiteral("tmp_*"));
        QCOMPARE(suggestPrefixPatternForObject(QStringLiteral("sys-audit")), QStringLiteral("sys-*"));
        QCOMPARE(suggestPrefixPatternForObject(QStringLiteral("users")), QStringLiteral("user*"));
    }

    void scopeInheritanceAndPersistence() {
        QJsonObject settings;
        CatalogFilterScope connScope;
        connScope.profileId = QStringLiteral("conn-1");
        connScope.folderKind = QStringLiteral("tables");

        CatalogObjectFilter connFilter;
        connFilter.excludePatterns = QStringList{QStringLiteral("tmp_*")};
        saveCatalogObjectFilter(settings, connScope, connFilter);

        CatalogNode folder;
        folder.kind = QStringLiteral("tables");
        folder.database = QStringLiteral("app");
        folder.schema = QStringLiteral("public");

        bool inherited = false;
        const CatalogObjectFilter resolved =
            resolveCatalogObjectFilter(settings, QStringLiteral("conn-1"), folder,
                                       DatabaseKind::PostgreSQL, &inherited);
        QVERIFY(inherited);
        QCOMPARE(resolved.excludePatterns, connFilter.excludePatterns);

        // Folder override wins over connection default.
        CatalogFilterScope folderScope = connScope;
        folderScope.database = QStringLiteral("app");
        folderScope.schema = QStringLiteral("public");
        CatalogObjectFilter folderFilter;
        folderFilter.includePatterns = QStringList{QStringLiteral("ord_*")};
        saveCatalogObjectFilter(settings, folderScope, folderFilter);

        const CatalogObjectFilter overridden =
            resolveCatalogObjectFilter(settings, QStringLiteral("conn-1"), folder,
                                       DatabaseKind::PostgreSQL, &inherited);
        QVERIFY(!inherited);
        QCOMPARE(overridden.includePatterns, folderFilter.includePatterns);

        QVERIFY(hasAnyConnectionCatalogFilters(settings, QStringLiteral("conn-1")));
        clearCatalogObjectFilter(settings, folderScope);
        QVERIFY(hasAnyConnectionCatalogFilters(settings, QStringLiteral("conn-1")));
        clearAllConnectionCatalogFilters(settings, QStringLiteral("conn-1"));
        QVERIFY(!hasAnyConnectionCatalogFilters(settings, QStringLiteral("conn-1")));
    }

    void sqlPushdownDialectsAndSafety() {
        CatalogObjectFilter f;
        f.includePatterns = QStringList{QStringLiteral("ord_*"), QStringLiteral("pay's_*")};
        f.excludePatterns = QStringList{QStringLiteral("*_bak")};

        const QString pg = buildCatalogSqlPushdownClause(DatabaseKind::PostgreSQL, QStringLiteral("t.table_name"), f);
        QVERIFY(pg.contains(QStringLiteral("ILIKE")));
        QVERIFY(pg.contains(QStringLiteral("ESCAPE '!'")));
        QVERIFY(pg.contains(QStringLiteral("pay''s_%")));
        QVERIFY(pg.contains(QStringLiteral("NOT (")));

        const QString ch = buildCatalogSqlPushdownClause(DatabaseKind::ClickHouse, QStringLiteral("name"), f);
        QVERIFY(ch.contains(QStringLiteral("ILIKE")));
        QVERIFY(!ch.contains(QStringLiteral("ESCAPE '!'")));

        CatalogObjectFilter cs = f;
        cs.caseSensitive = true;
        const QString my = buildCatalogSqlPushdownClause(DatabaseKind::MySQL, QStringLiteral("table_name"), cs);
        QVERIFY(my.contains(QStringLiteral("BINARY table_name LIKE")));

        CatalogObjectFilter ssBracket;
        ssBracket.includePatterns = QStringList{QStringLiteral("a[1]*")};
        const QString ss = buildCatalogSqlPushdownClause(DatabaseKind::SQLServer, QStringLiteral("o.name"), ssBracket);
        QVERIFY(ss.contains(QStringLiteral("![1")));

        const QString ora = buildCatalogSqlPushdownClause(DatabaseKind::Oracle, QStringLiteral("o.object_name"), f);
        QVERIFY(ora.contains(QStringLiteral("LOWER(o.object_name) LIKE")));

        const QString sq = buildCatalogSqlPushdownClause(DatabaseKind::SQLite, QStringLiteral("name"), f);
        QVERIFY(sq.contains(QStringLiteral("LOWER(name) LIKE")));

        // Regex mode falls back to worker post-filtering.
        CatalogObjectFilter rx = f;
        rx.useRegex = true;
        QVERIFY(buildCatalogSqlPushdownClause(DatabaseKind::PostgreSQL, QStringLiteral("table_name"), rx).isEmpty());

        // Control chars fall back safely.
        CatalogObjectFilter ctrl;
        ctrl.includePatterns = QStringList{QStringLiteral("ord\nDROP TABLE x")};
        QVERIFY(buildCatalogSqlPushdownClause(DatabaseKind::PostgreSQL, QStringLiteral("table_name"), ctrl).isEmpty());
    }

    void realSqliteEndToEndFilterAndCount() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalDatabaseCreateOptions createOpts;
        createOpts.driver = DatabaseKind::SQLite;
        createOpts.targetPath = dir.filePath(QStringLiteral("filter_test.db"));
        const auto created = createLocalDatabase(createOpts, cancellation());
        QVERIFY2(created.ok, qPrintable(created.message));

        ConnectionProfile p;
        p.driver = DatabaseKind::SQLite;
        p.database = created.normalizedPath;
        auto db = connectDatabase(p);
        QVERIFY(db != nullptr);
        const QStringList ddl = QStringList{
            QStringLiteral("CREATE TABLE ord_header (id INT)"),
            QStringLiteral("CREATE TABLE ord_items (id INT)"),
            QStringLiteral("CREATE TABLE ord_items_bak (id INT)"),
            QStringLiteral("CREATE TABLE tmp_cache (id INT)"),
            QStringLiteral("CREATE TABLE users_202501 (id INT)"),
            QStringLiteral("CREATE TABLE users (id INT)")
        };
        for (const QString &stmt : ddl) {
            const auto res = db->execute(stmt, {}, cancellation());
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        }

        // Phase 2 SQL pushdown via wildcard filter.
        CatalogNode folder;
        folder.kind = QStringLiteral("tables");
        folder.database = QStringLiteral("main");
        folder.schema = QStringLiteral("main");
        CatalogObjectFilter wild;
        wild.includePatterns = QStringList{QStringLiteral("ord_*")};
        wild.excludePatterns = QStringList{QStringLiteral("*_bak")};
        attachCatalogFilterToNode(folder, wild);

        const CatalogResult r1 = loadCatalog(*db, p, folder, cancellation());
        QVERIFY(r1.error.isEmpty());
        QVERIFY(r1.filterApplied);
        QCOMPARE(int(r1.nodes.size()), 2);
        QCOMPARE(r1.nodes.at(0).name, QStringLiteral("ord_header"));
        QCOMPARE(r1.nodes.at(1).name, QStringLiteral("ord_items"));

        // Phase 1 regex post-filter via loadCatalog + countCatalogChildren.
        CatalogNode rxFolder = folder;
        CatalogObjectFilter rx;
        rx.useRegex = true;
        rx.excludePatterns = QStringList{QStringLiteral(".*_(bak|20\\d{4})$"), QStringLiteral("^tmp_.*")};
        attachCatalogFilterToNode(rxFolder, rx);

        const CatalogResult r2 = loadCatalog(*db, p, rxFolder, cancellation());
        QVERIFY(r2.error.isEmpty());
        QVERIFY(r2.filterApplied);
        QCOMPARE(int(r2.nodes.size()), 3);
        QCOMPARE(r2.filteredOutCount, 3);

        const auto counts = countCatalogChildren(*db, p, {rxFolder}, true, cancellation());
        QCOMPARE(int(counts.size()), 1);
        QCOMPARE(counts.at(0).count, 3);
    }

    void dialogLivePreviewAndThemes() {
        const QStringList candidates = QStringList{
            QStringLiteral("ord_header"),
            QStringLiteral("ord_items"),
            QStringLiteral("tmp_orders"),
            QStringLiteral("orders_bak"),
            QStringLiteral("orders_202501"),
            QStringLiteral("users")
        };

        ObjectFilterDialog dlg(DatabaseKind::PostgreSQL,
                               QStringLiteral("demo / public"),
                               QStringLiteral("tables"),
                               {},
                               candidates,
                               true,
                               false);
        QCOMPARE(dlg.previewShownCount(), 6);
        QCOMPARE(dlg.previewHiddenCount(), 0);

        dlg.applyPresetById(QStringLiteral("exclude_tmp_bak"));
        QCOMPARE(dlg.previewShownCount(), 4);
        QCOMPARE(dlg.previewHiddenCount(), 2);

        dlg.setIncludeText(QStringLiteral("ord_*"));
        QCOMPARE(dlg.previewShownCount(), 3);
        QCOMPARE(dlg.previewHiddenCount(), 3);

        dlg.setUseRegex(true);
        dlg.setIncludeText(QStringLiteral("[invalid"));
        QString err;
        QVERIFY(!validateCatalogObjectFilter(dlg.filter(), &err));

        for (const QString &themeId : QStringList{
                 QStringLiteral("light"), QStringLiteral("dark"),
                 QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            setCurrentThemeId(themeId);
            QPixmap pix(dlg.size());
            dlg.render(&pix);
            QVERIFY(!pix.isNull());
        }
        setCurrentThemeId(QStringLiteral("light"));
    }
};

QTEST_MAIN(CatalogFilterTest)
#include "catalog_filter_test.moc"
