// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

#include "quesail/compare_hooks.hpp"
#include "quesail/compare_runtime.hpp"
#include "quesail/data_compare.hpp"
#include "quesail/database.hpp"
#include "quesail/er_model.hpp"
#include "quesail/er_routing.hpp"
#include "quesail/er_svg_export.hpp"
#include "quesail/schema_compare.hpp"

using namespace quesail;

class CompareModuleBoundaryTest final : public QObject {
    Q_OBJECT

private slots:
    void hooksStartUnsetAndActivateIdempotently() {
        registerCompareRuntimeHooks({});
        QVERIFY(compareRuntimeHooks().compareSchemas == nullptr);
        QVERIFY(compareRuntimeHooks().generateSchemaSyncSql == nullptr);
        QVERIFY(compareRuntimeHooks().compareTableData == nullptr);
        QVERIFY(compareRuntimeHooks().generateDataSyncSql == nullptr);

        installCompareRuntimeHooks();
        const auto first = compareRuntimeHooks();
        QVERIFY(first.compareSchemas != nullptr);
        QVERIFY(first.generateSchemaSyncSql != nullptr);
        QVERIFY(first.compareTableData != nullptr);
        QVERIFY(first.generateDataSyncSql != nullptr);

        installCompareRuntimeHooks();
        const auto second = compareRuntimeHooks();
        QVERIFY(second.compareSchemas == first.compareSchemas);
        QVERIFY(second.generateSchemaSyncSql == first.generateSchemaSyncSql);
        QVERIFY(second.compareTableData == first.compareTableData);
        QVERIFY(second.generateDataSyncSql == first.generateDataSyncSql);
    }

    void erCompareArrangeRouteAndSvgExportWork() {
        er::Project src;
        src.driver = DatabaseKind::SQLite;
        TableDefinition users;
        users.node.kind = QStringLiteral("table");
        users.node.schema = QStringLiteral("main");
        users.node.object = QStringLiteral("users");
        TableColumn id;
        id.name = QStringLiteral("id");
        id.type = QStringLiteral("INTEGER");
        id.primaryKey = 1;
        users.columns.append(id);
        src.add(users, false);

        er::Project dst = src;
        TableColumn email;
        email.name = QStringLiteral("email");
        email.type = QStringLiteral("TEXT");
        dst.entities[0].table.columns.append(email);

        const auto diffs = er::compare(src, dst);
        QVERIFY(!diffs.isEmpty());

        const auto graph = er::makeGraph(dst);
        const auto arrangement = er::arrange(dst, graph);
        QCOMPARE(int(arrangement.boxes.size()), int(dst.entities.size()));

        const auto svg = er::renderErProjectSvg(dst, graph, arrangement);
        QVERIFY(svg.contains("<svg"));
    }

    void sqliteSchemaAndDataCompareViaHooks() {
        installCompareRuntimeHooks();
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto makeDb = [&](const QString &name, const QString &extraSql) {
            ConnectionProfile p;
            p.id = name;
            p.name = name;
            p.driver = DatabaseKind::SQLite;
            p.database = dir.filePath(name + QStringLiteral(".db"));
            QFile f(p.database);
            (void)f.open(QIODevice::WriteOnly);
            f.close();
            auto db = connectDatabase(p);
            db->execute(QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT)"), {}, cancellation());
            db->execute(extraSql, {}, cancellation());
            return p;
        };

        const auto src = makeDb(QStringLiteral("src"),
                                QStringLiteral("INSERT INTO items VALUES(1, 'alpha')"));
        const auto dst = makeDb(QStringLiteral("dst"),
                                QStringLiteral("INSERT INTO items VALUES(1, 'beta')"));

        const auto hooks = compareRuntimeHooks();
        const auto schemaCmp = hooks.compareSchemas(src, QStringLiteral("main"), dst, QStringLiteral("main"), {}, cancellation());
        QCOMPARE(schemaCmp.identicalCount, 1);

        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.schema = QStringLiteral("main");
        node.object = QStringLiteral("items");
        node.name = QStringLiteral("items");
        const auto dataCmp = hooks.compareTableData(src, node, dst, node, {}, cancellation());
        QCOMPARE(dataCmp.differentCount, 1);
    }
};

QTEST_GUILESS_MAIN(CompareModuleBoundaryTest)
#include "compare_module_boundary_test.moc"
