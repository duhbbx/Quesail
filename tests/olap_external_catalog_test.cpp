// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "olap_table_design_pane.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/node_action_policy.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/olap_designer.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/query_context.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/table_design.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QLineEdit>
#include <QSpinBox>
#include <QTest>
#include <stdexcept>

using namespace quesail;

namespace {

CatalogNode makeExternalNode(const QString &kind,
                             const QString &cat,
                             const QString &db = {},
                             const QString &tbl = {}) {
    CatalogNode n;
    n.kind = kind;
    n.database = db;
    n.object = tbl;
    n.name = !tbl.isEmpty() ? tbl : (!db.isEmpty() ? db : cat);
    n.key = cat;
    n.tableProperties.insert(QStringLiteral("catalogName"), cat);
    return n;
}

} // namespace

class OlapExternalCatalogTest final : public QObject {
    Q_OBJECT

private slots:
    void codecAndThreePartNaming() {
        QVERIFY(isOlapInternalCatalogName(QString{}));
        QVERIFY(isOlapInternalCatalogName(QStringLiteral("internal")));
        QVERIFY(isOlapInternalCatalogName(QStringLiteral("default_catalog")));
        QVERIFY(!isOlapInternalCatalogName(QStringLiteral("iceberg")));

        const auto p1 = parseOlapCatalogDatabase(QStringLiteral("iceberg.demo_db"));
        QCOMPARE(p1.catalog, QStringLiteral("iceberg"));
        QCOMPARE(p1.database, QStringLiteral("demo_db"));

        const auto p2 = parseOlapCatalogDatabase(QStringLiteral("iceberg."));
        QCOMPARE(p2.catalog, QStringLiteral("iceberg"));
        QVERIFY(p2.database.isEmpty());

        const auto p3 = parseOlapCatalogDatabase(QStringLiteral("internal.demo_db"));
        QVERIFY(p3.catalog.isEmpty());
        QCOMPARE(p3.database, QStringLiteral("demo_db"));

        const auto p4 = parseOlapCatalogDatabase(QStringLiteral("demo_db"));
        QVERIFY(p4.catalog.isEmpty());
        QCOMPARE(p4.database, QStringLiteral("demo_db"));

        QCOMPARE(encodeOlapCatalogDatabase(QStringLiteral("iceberg"), QStringLiteral("demo_db")),
                 QStringLiteral("iceberg.demo_db"));
        QCOMPARE(encodeOlapCatalogDatabase(QStringLiteral("iceberg"), QString{}),
                 QStringLiteral("iceberg."));
        QCOMPARE(encodeOlapCatalogDatabase(QStringLiteral("internal"), QStringLiteral("demo_db")),
                 QStringLiteral("demo_db"));

        ConnectionProfile doris;
        doris.driver = DatabaseKind::Doris;
        const CatalogNode extTbl = makeExternalNode(QStringLiteral("externalCatalogTable"),
                                                    QStringLiteral("iceberg"),
                                                    QStringLiteral("demo_db"),
                                                    QStringLiteral("t_user"));
        QCOMPARE(olapName(doris, extTbl), QStringLiteral("`iceberg`.`demo_db`.`t_user`"));
        QCOMPARE(tableQualifiedName(doris, extTbl), QStringLiteral("`iceberg`.`demo_db`.`t_user`"));

        const ConnectionProfile scopedCat = scopeDatabase(doris, makeExternalNode(QStringLiteral("externalCatalog"),
                                                                                  QStringLiteral("iceberg")));
        QCOMPARE(scopedCat.database, QStringLiteral("iceberg."));

        const ConnectionProfile scopedDb = scopeDatabase(doris, makeExternalNode(QStringLiteral("externalCatalogDb"),
                                                                                 QStringLiteral("iceberg"),
                                                                                 QStringLiteral("demo_db")));
        QCOMPARE(scopedDb.database, QStringLiteral("iceberg.demo_db"));

        CatalogNode internalDbNode;
        internalDbNode.kind = QStringLiteral("database");
        internalDbNode.database = QStringLiteral("analytics");
        QCOMPARE(scopeDatabase(scopedDb, internalDbNode).database, QStringLiteral("analytics"));
    }

    void sqlBuildersDorisAndStarRocks() {
        QCOMPARE(buildOlapSwitchCatalogSql(DatabaseKind::Doris, QStringLiteral("iceberg")),
                 QStringLiteral("SWITCH `iceberg`;"));
        QCOMPARE(buildOlapSwitchCatalogSql(DatabaseKind::Doris, QString{}),
                 QStringLiteral("SWITCH `internal`;"));
        QCOMPARE(buildOlapSwitchCatalogSql(DatabaseKind::StarRocks, QStringLiteral("iceberg")),
                 QStringLiteral("SET CATALOG `iceberg`;"));
        QCOMPARE(buildOlapSwitchCatalogSql(DatabaseKind::StarRocks, QString{}),
                 QStringLiteral("SET CATALOG `default_catalog`;"));
        QCOMPARE(buildOlapUseDatabaseSql(DatabaseKind::Doris, QStringLiteral("iceberg"), QStringLiteral("demo_db")),
                 QStringLiteral("USE `iceberg`.`demo_db`;"));
        QCOMPARE(formatSessionSchemaSwitchSql(DatabaseKind::Doris, QStringLiteral("iceberg."), QString{}),
                 QStringLiteral("SWITCH `iceberg`;"));
        QCOMPARE(formatSessionSchemaSwitchSql(DatabaseKind::Doris, QStringLiteral("demo_db"), QStringLiteral("iceberg.")),
                 QStringLiteral("USE `iceberg`.`demo_db`;"));

        OlapCreateCatalogSpec spec;
        spec.name = QStringLiteral("iceberg_cat");
        spec.catalogType = QStringLiteral("iceberg");
        spec.comment = QStringLiteral("test lake");
        spec.properties = {
            {QStringLiteral("type"), QStringLiteral("iceberg")},
            {QStringLiteral("iceberg.catalog.type"), QStringLiteral("rest")},
            {QStringLiteral("uri"), QStringLiteral("http://127.0.0.1:8181")},
        };
        QVERIFY(validateOlapCreateCatalogSpec(spec).isEmpty());
        const QString createCat = buildOlapCreateCatalogSql(DatabaseKind::Doris, spec);
        QVERIFY(createCat.contains(QStringLiteral("CREATE CATALOG IF NOT EXISTS `iceberg_cat`")));
        QVERIFY(createCat.contains(QStringLiteral("COMMENT 'test lake'")));
        QVERIFY(createCat.contains(QStringLiteral("\"type\" = \"iceberg\"")));

        QCOMPARE(buildOlapDropCatalogSql(DatabaseKind::Doris, QStringLiteral("iceberg_cat"), true),
                 QStringLiteral("DROP CATALOG IF EXISTS `iceberg_cat`;"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 buildOlapDropCatalogSql(DatabaseKind::Doris, QStringLiteral("internal")));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 buildOlapDropCatalogSql(DatabaseKind::StarRocks, QStringLiteral("default_catalog")));
        QCOMPARE(buildOlapRefreshCatalogSql(DatabaseKind::Doris, QStringLiteral("iceberg_cat")),
                 QStringLiteral("REFRESH CATALOG `iceberg_cat`;"));
        QCOMPARE(buildOlapCreateDatabaseSql(DatabaseKind::Doris, QStringLiteral("iceberg"), QStringLiteral("demo_db"), true),
                 QStringLiteral("CREATE DATABASE IF NOT EXISTS `iceberg`.`demo_db`;"));
        QCOMPARE(buildOlapDropDatabaseSql(DatabaseKind::Doris, QStringLiteral("iceberg"), QStringLiteral("demo_db"), true, false),
                 QStringLiteral("DROP DATABASE IF EXISTS `iceberg`.`demo_db`;"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,
                                 buildOlapDropDatabaseSql(DatabaseKind::Doris, QStringLiteral("iceberg"), QStringLiteral("information_schema")));

        ConnectionProfile p;
        p.driver = DatabaseKind::Doris;
        p.database = QStringLiteral("iceberg.");
        NamespaceDraft draft;
        draft.kind = NamespaceKind::Database;
        draft.name = QStringLiteral("demo_db");
        QCOMPARE(namespaceSql(p, draft), QStringLiteral("CREATE DATABASE `iceberg`.`demo_db`;"));
        QCOMPARE(dropNamespaceSql(p, NamespaceKind::Database, QStringLiteral("demo_db"), false),
                 QStringLiteral("DROP DATABASE `iceberg`.`demo_db`;"));
    }

    void externalCreateAndTableActionsThreePartSql() {
        DorisTableSpec spec;
        spec.catalog = QStringLiteral("iceberg");
        spec.database = QStringLiteral("demo_db");
        spec.tableName = QStringLiteral("t_user");
        spec.modelKind = DorisModelKind::PrimaryKey; // Allowed to be ignored for external catalogs
        OlapColumnSpec idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("VARCHAR(50)");
        idCol.nullable = false;
        OlapColumnSpec nameCol;
        nameCol.name = QStringLiteral("name");
        nameCol.type = QStringLiteral("VARCHAR(100)");
        nameCol.nullable = true;
        spec.columns = {idCol, nameCol};
        QVERIFY(validateDorisTableSpec(spec).isEmpty());

        const QString ddl = buildDorisCreateTableSql(spec);
        QVERIFY(ddl.startsWith(QStringLiteral("CREATE TABLE `iceberg`.`demo_db`.`t_user`")));
        QVERIFY(!ddl.contains(QStringLiteral("ENGINE = OLAP")));
        QVERIFY(!ddl.contains(QStringLiteral("DISTRIBUTED BY")));
        QVERIFY(!ddl.contains(QStringLiteral("replication_num")));

        ConnectionProfile p;
        p.driver = DatabaseKind::Doris;
        const CatalogNode tbl = makeExternalNode(QStringLiteral("externalCatalogTable"),
                                                 QStringLiteral("iceberg"),
                                                 QStringLiteral("demo_db"),
                                                 QStringLiteral("t_user"));
        TableTask dropTask;
        dropTask.node = tbl;
        dropTask.action = TableAction::Drop;
        QCOMPARE(tableTaskSql(p, dropTask), QStringLiteral("DROP TABLE `iceberg`.`demo_db`.`t_user`"));

        TableTask truncTask;
        truncTask.node = tbl;
        truncTask.action = TableAction::Truncate;
        QCOMPARE(tableTaskSql(p, truncTask), QStringLiteral("TRUNCATE TABLE `iceberg`.`demo_db`.`t_user`"));

        TableTask renTask;
        renTask.node = tbl;
        renTask.action = TableAction::Rename;
        renTask.targetName = QStringLiteral("t_user_v2");
        QCOMPARE(tableTaskSql(p, renTask), QStringLiteral("ALTER TABLE `iceberg`.`demo_db`.`t_user` RENAME `t_user_v2`"));
    }

    void navigationMenuActionsAndPolicyClean() {
        for (const auto kind : {DatabaseKind::Doris, DatabaseKind::StarRocks, DatabaseKind::SelectDb}) {
            const QStringList nodeKinds{
                QStringLiteral("externalCatalogs"),
                QStringLiteral("externalCatalog"),
                QStringLiteral("externalCatalogDb"),
                QStringLiteral("externalCatalogTable"),
            };
            for (const QString &nk : nodeKinds) {
                const auto actions = baseNodeActions(nk, true, kind);
                const auto violations = findNodeActionPolicyViolations(actions, nk, kind);
                QVERIFY2(violations.isEmpty(), qPrintable(QStringLiteral("Policy violation on %1").arg(nk)));
            }
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalogs"), true, kind).contains(NodeAction::NewSource));
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalog"), true, kind).contains(NodeAction::OpenDatabase));
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalog"), true, kind).contains(NodeAction::NewDatabase));
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalog"), true, kind).contains(NodeAction::DropNamespace));
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalogDb"), true, kind).contains(NodeAction::NewTable));
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalogDb"), true, kind).contains(NodeAction::DropNamespace));
            QVERIFY(baseNodeActions(QStringLiteral("externalCatalogTable"), true, kind).contains(NodeAction::DropTable));
        }
    }

    void olapDesignerExternalCatalogUiMode() {
        ConnectionProfile p;
        p.id = QStringLiteral("doris-ext");
        p.name = QStringLiteral("Doris 4.1");
        p.driver = DatabaseKind::Doris;
        const CatalogNode dbNode = makeExternalNode(QStringLiteral("externalCatalogDb"),
                                                    QStringLiteral("iceberg"),
                                                    QStringLiteral("demo_db"));
        OlapTableDesignPane pane(p, dbNode, false);
        QVERIFY(pane.tabTitle().contains(QStringLiteral("iceberg.demo_db")));

        auto *modelSelect = pane.findChild<QComboBox *>(QStringLiteral("olapDorisModelSelect"));
        auto *bucketsSpin = pane.findChild<QSpinBox *>(QStringLiteral("olapDorisBucketsSpin"));
        auto *replSpin = pane.findChild<QSpinBox *>(QStringLiteral("olapDorisReplicationSpin"));
        QVERIFY(modelSelect && !modelSelect->isVisibleTo(&pane));
        QVERIFY(bucketsSpin && !bucketsSpin->isVisibleTo(&pane));
        QVERIFY(replSpin && !replSpin->isVisibleTo(&pane));

        auto *tblEdit = pane.findChild<QLineEdit *>(QStringLiteral("olapTableNameEdit"));
        QVERIFY(tblEdit != nullptr);
        tblEdit->setText(QStringLiteral("t_user"));
        const QString sql = pane.generatedSql();
        QVERIFY(sql.startsWith(QStringLiteral("CREATE TABLE `iceberg`.`demo_db`.`t_user`")));
        QVERIFY(!sql.contains(QStringLiteral("ENGINE = OLAP")));
        QVERIFY(!sql.contains(QStringLiteral("DISTRIBUTED BY")));
        QVERIFY(!sql.contains(QStringLiteral("replication_num")));
    }
};

QTEST_MAIN(OlapExternalCatalogTest)
#include "olap_external_catalog_test.moc"
