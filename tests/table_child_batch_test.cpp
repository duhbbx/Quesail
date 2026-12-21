// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/object_management.hpp"
#include "quesail/table_design.hpp"
#include "sqlite_fixture.hpp"

#include <QBuffer>
#include <QTemporaryDir>
#include <QTest>

using namespace quesail;

class TableChildBatchTest final : public QObject {
    Q_OBJECT

private:
    static TableDefinition sampleTable(DatabaseKind kind) {
        TableDefinition td;
        td.exists = true;
        td.node.kind = QStringLiteral("table");
        td.node.database = kind == DatabaseKind::SQLite ? QStringLiteral("main") : QStringLiteral("app");
        td.node.schema = isMySqlFamily(kind) || kind == DatabaseKind::SQLite ? QString{} : QStringLiteral("public");
        td.node.object = QStringLiteral("orders");
        td.node.name = QStringLiteral("orders");
        TableColumn id;
        id.name = QStringLiteral("id");
        id.type = QStringLiteral("INT");
        id.primaryKey = 1;
        TableColumn email;
        email.name = QStringLiteral("email");
        email.type = QStringLiteral("VARCHAR(100)");
        TableColumn userId;
        userId.name = QStringLiteral("user_id");
        userId.type = QStringLiteral("INT");
        td.columns = {id, email, userId};
        return td;
    }

    static CatalogNode childNode(DatabaseKind kind, const QString& childKind, const QString& name,
                                 bool constraint = false, const QString& method = {}) {
        CatalogNode n;
        n.kind = childKind;
        n.database = kind == DatabaseKind::SQLite ? QStringLiteral("main") : QStringLiteral("app");
        n.schema = isMySqlFamily(kind) || kind == DatabaseKind::SQLite ? QString{} : QStringLiteral("public");
        n.object = QStringLiteral("orders");
        n.name = name;
        n.expandable = false;
        if (constraint) n.tableProperties[QStringLiteral("tableObjectConstraint")] = true;
        if (!method.isEmpty()) n.tableProperties[QStringLiteral("tableObjectMethod")] = method;
        return n;
    }

private slots:
    void alterSqlByDialect() {
        // MySQL: regular, unique, FULLTEXT+comment, TiDB INVISIBLE, unique constraint, FK
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MySQL;
            const auto td = sampleTable(p.driver);

            TableObject idx;
            idx.kind = TableObjectKind::Index;
            idx.name = QStringLiteral("idx_email");
            idx.expression = QStringLiteral("`email`");
            idx.method = QStringLiteral("BTREE");
            QCOMPARE(tableObjectAlterSql(p, td, idx),
                     QStringLiteral("ALTER TABLE `app`.`orders` ADD INDEX `idx_email` (`email`) USING BTREE"));

            TableObject uq;
            uq.kind = TableObjectKind::Index;
            uq.name = QStringLiteral("uq_email");
            uq.expression = QStringLiteral("`email`");
            uq.unique = true;
            QCOMPARE(tableObjectAlterSql(p, td, uq),
                     QStringLiteral("ALTER TABLE `app`.`orders` ADD UNIQUE INDEX `uq_email` (`email`)"));

            TableObject ft;
            ft.kind = TableObjectKind::Index;
            ft.name = QStringLiteral("ft_email");
            ft.expression = QStringLiteral("`email`");
            ft.method = QStringLiteral("FULLTEXT");
            ft.comment = QStringLiteral("search email");
            QCOMPARE(tableObjectAlterSql(p, td, ft),
                     QStringLiteral("ALTER TABLE `app`.`orders` ADD FULLTEXT INDEX `ft_email` (`email`) COMMENT 'search email'"));

            ConnectionProfile tidb;
            tidb.driver = DatabaseKind::TiDB;
            TableObject inv = idx;
            inv.enabled = false;
            QVERIFY(tableObjectAlterSql(tidb, sampleTable(tidb.driver), inv).contains(QStringLiteral(" INVISIBLE")));

            TableObject uqCon;
            uqCon.kind = TableObjectKind::Index;
            uqCon.name = QStringLiteral("uk_email");
            uqCon.expression = QStringLiteral("`email`");
            uqCon.unique = true;
            uqCon.constraint = true;
            QCOMPARE(tableObjectAlterSql(p, td, uqCon),
                     QStringLiteral("ALTER TABLE `app`.`orders` ADD CONSTRAINT `uk_email` UNIQUE (`email`)"));

            TableObject fk;
            fk.kind = TableObjectKind::ForeignKey;
            fk.name = QStringLiteral("fk_orders_user");
            fk.columns = {QStringLiteral("user_id")};
            fk.referenceTable = QStringLiteral("users");
            fk.referenceColumns = {QStringLiteral("id")};
            fk.onDelete = QStringLiteral("CASCADE");
            fk.onUpdate = QStringLiteral("NO ACTION");
            const QString fkSql = tableObjectAlterSql(p, td, fk);
            QVERIFY(fkSql.startsWith(QStringLiteral("ALTER TABLE `app`.`orders` ADD CONSTRAINT `fk_orders_user` FOREIGN KEY")));
            QVERIFY(fkSql.contains(QStringLiteral("ON DELETE CASCADE")));
        }

        // PostgreSQL: index falls back to CREATE INDEX (+ COMMENT), unique constraint & FK use ALTER TABLE
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            const auto td = sampleTable(p.driver);

            TableObject idx;
            idx.kind = TableObjectKind::Index;
            idx.name = QStringLiteral("idx_orders_email");
            idx.expression = QStringLiteral("\"email\"");
            idx.comment = QStringLiteral("email lookup");
            const QString idxSql = tableObjectAlterSql(p, td, idx);
            QVERIFY(idxSql.startsWith(QStringLiteral("CREATE INDEX \"idx_orders_email\" ON \"public\".\"orders\"")));
            QVERIFY(idxSql.contains(QStringLiteral("COMMENT ON INDEX")));

            TableObject uqCon;
            uqCon.kind = TableObjectKind::Index;
            uqCon.name = QStringLiteral("uk_orders_email");
            uqCon.expression = QStringLiteral("\"email\"");
            uqCon.unique = true;
            uqCon.constraint = true;
            QVERIFY(tableObjectAlterSql(p, td, uqCon).startsWith(
                QStringLiteral("ALTER TABLE \"public\".\"orders\" ADD CONSTRAINT \"uk_orders_email\" UNIQUE")));

            TableObject fk;
            fk.kind = TableObjectKind::ForeignKey;
            fk.name = QStringLiteral("fk_orders_user");
            fk.columns = {QStringLiteral("user_id")};
            fk.referenceSchema = QStringLiteral("public");
            fk.referenceTable = QStringLiteral("users");
            fk.referenceColumns = {QStringLiteral("id")};
            QVERIFY(tableObjectAlterSql(p, td, fk).startsWith(
                QStringLiteral("ALTER TABLE \"public\".\"orders\" ADD CONSTRAINT \"fk_orders_user\" FOREIGN KEY")));
        }

        // Oracle / Dameng / SQL Server
        for (const auto driver : {DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::SQLServer}) {
            ConnectionProfile p;
            p.driver = driver;
            const auto td = sampleTable(driver);

            TableObject idx;
            idx.kind = TableObjectKind::Index;
            idx.name = QStringLiteral("idx_orders_email");
            idx.expression = driver == DatabaseKind::SQLServer ? QStringLiteral("[email]") : QStringLiteral("\"email\"");
            QVERIFY(tableObjectAlterSql(p, td, idx).startsWith(QStringLiteral("CREATE INDEX ")));

            TableObject fk;
            fk.kind = TableObjectKind::ForeignKey;
            fk.name = QStringLiteral("fk_orders_user");
            fk.columns = {QStringLiteral("user_id")};
            fk.referenceSchema = QStringLiteral("public");
            fk.referenceTable = QStringLiteral("users");
            fk.referenceColumns = {QStringLiteral("id")};
            QVERIFY(tableObjectAlterSql(p, td, fk).contains(QStringLiteral("ADD CONSTRAINT ")));
            QVERIFY(tableObjectAlterSql(p, td, fk).contains(QStringLiteral("FOREIGN KEY")));
        }

        // SQLite & DuckDB reject foreignKey ALTER/batch DDL; index ALTER falls back to CREATE INDEX
        for (const auto driver : {DatabaseKind::SQLite, DatabaseKind::DuckDb}) {
            QVERIFY(!supportsCatalogDdl(driver, childNode(driver, QStringLiteral("foreignKey"), QStringLiteral("fk1")), CatalogDdl::Alter));
            QVERIFY(!supportsObjectBatchDdl(driver, QStringLiteral("foreignKey"), CatalogDdl::Alter));
            QVERIFY(!supportsObjectBatchDrop(driver, QStringLiteral("foreignKey")));
            QVERIFY(supportsObjectBatchDdl(driver, QStringLiteral("index"), CatalogDdl::Create));
            QVERIFY(supportsObjectBatchDdl(driver, QStringLiteral("index"), CatalogDdl::Alter));
            QVERIFY(supportsObjectBatchDdl(driver, QStringLiteral("index"), CatalogDdl::Drop));
            QVERIFY(supportsObjectBatchDrop(driver, QStringLiteral("index")));
        }
    }

    void dropPreviewSqlByDialect() {
        // MySQL
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MySQL;
            QCOMPARE(tableObjectDropPreviewSql(p, childNode(p.driver, QStringLiteral("index"), QStringLiteral("idx_a"))),
                     QStringLiteral("DROP INDEX `idx_a` ON `app`.`orders`"));
            QCOMPARE(tableObjectDropPreviewSql(p, childNode(p.driver, QStringLiteral("index"), QStringLiteral("uk_a"), true)),
                     QStringLiteral("ALTER TABLE `app`.`orders` DROP INDEX `uk_a`"));
            QCOMPARE(tableObjectDropPreviewSql(p, childNode(p.driver, QStringLiteral("foreignKey"), QStringLiteral("fk_a"))),
                     QStringLiteral("ALTER TABLE `app`.`orders` DROP FOREIGN KEY `fk_a`"));

            const auto batch = catalogBatchDropSql(p, {
                childNode(p.driver, QStringLiteral("index"), QStringLiteral("idx_a")),
                childNode(p.driver, QStringLiteral("index"), QStringLiteral("idx_b"))
            }, false);
            QCOMPARE(batch.size(), 2);
            QCOMPARE(batch[0], QStringLiteral("DROP INDEX `idx_a` ON `app`.`orders`"));
            QCOMPARE(batch[1], QStringLiteral("DROP INDEX `idx_b` ON `app`.`orders`"));
        }

        // PostgreSQL / Oracle / Dameng
        for (const auto driver : {DatabaseKind::PostgreSQL, DatabaseKind::Oracle, DatabaseKind::Dameng}) {
            ConnectionProfile p;
            p.driver = driver;
            QVERIFY(tableObjectDropPreviewSql(p, childNode(driver, QStringLiteral("index"), QStringLiteral("idx_a")))
                        .startsWith(QStringLiteral("DROP INDEX ")));
            QVERIFY(tableObjectDropPreviewSql(p, childNode(driver, QStringLiteral("index"), QStringLiteral("uk_a"), true))
                        .contains(QStringLiteral("DROP CONSTRAINT ")));
            QVERIFY(tableObjectDropPreviewSql(p, childNode(driver, QStringLiteral("foreignKey"), QStringLiteral("fk_a")))
                        .contains(QStringLiteral("DROP CONSTRAINT ")));
        }
        {
            ConnectionProfile dm;
            dm.driver = DatabaseKind::Dameng;
            QVERIFY(tableObjectDropPreviewSql(dm, childNode(dm.driver, QStringLiteral("index"), QStringLiteral("ft_a"), false, QStringLiteral("FULLTEXT")))
                        .startsWith(QStringLiteral("DROP CONTEXT INDEX ")));
        }

        // SQL Server
        {
            ConnectionProfile mssql;
            mssql.driver = DatabaseKind::SQLServer;
            QCOMPARE(tableObjectDropPreviewSql(mssql, childNode(mssql.driver, QStringLiteral("index"), QStringLiteral("idx_a"))),
                     QStringLiteral("DROP INDEX [idx_a] ON [public].[orders]"));
            QCOMPARE(tableObjectDropPreviewSql(mssql, childNode(mssql.driver, QStringLiteral("foreignKey"), QStringLiteral("fk_a"))),
                     QStringLiteral("ALTER TABLE [public].[orders] DROP CONSTRAINT [fk_a]"));
        }

        // SQLite
        {
            ConnectionProfile sq;
            sq.driver = DatabaseKind::SQLite;
            QCOMPARE(tableObjectDropPreviewSql(sq, childNode(sq.driver, QStringLiteral("index"), QStringLiteral("idx_a"))),
                     QStringLiteral("DROP INDEX \"idx_a\""));
        }
    }

    void sqliteEndToEndBatchDdlAndDrop() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        profile.database = quesail::test::sqliteFixture(dir.path());
        const auto cancel = cancellation();
        {
            auto db = connectDatabase(profile);
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE batch_orders (id INTEGER PRIMARY KEY, a TEXT, b TEXT, c TEXT)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("CREATE INDEX idx_a ON batch_orders (a)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("CREATE INDEX idx_b ON batch_orders (b)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("CREATE UNIQUE INDEX uq_c ON batch_orders (c)"), {}, cancel).error.isEmpty());

            auto nA = childNode(DatabaseKind::SQLite, QStringLiteral("index"), QStringLiteral("idx_a"));
            nA.object = QStringLiteral("batch_orders");
            QVERIFY(readCatalogDdl(*db, profile, nA, CatalogDdl::Create, cancel).contains(QStringLiteral("CREATE INDEX")));
            QVERIFY(readCatalogDdl(*db, profile, nA, CatalogDdl::Alter, cancel).contains(QStringLiteral("CREATE INDEX")));
            QVERIFY(readCatalogDdl(*db, profile, nA, CatalogDdl::Drop, cancel).contains(QStringLiteral("DROP INDEX")));
        }

        auto mkBatch = [](const QString& name) {
            auto n = childNode(DatabaseKind::SQLite, QStringLiteral("index"), name);
            n.object = QStringLiteral("batch_orders");
            return n;
        };
        const QVector<CatalogNode> all{
            mkBatch(QStringLiteral("idx_a")),
            mkBatch(QStringLiteral("idx_b")),
            mkBatch(QStringLiteral("uq_c"))
        };

        // Batch DDL for 1 and 3 indexes
        for (const auto action : {CatalogDdl::Create, CatalogDdl::Alter, CatalogDdl::Drop}) {
            QBuffer single;
            single.open(QIODevice::WriteOnly);
            writeCatalogBatchDdl(profile, {all.front()}, action, single, {cancel, {}});
            QVERIFY(QString::fromUtf8(single.data()).contains(QStringLiteral("idx_a")));

            QBuffer multi;
            multi.open(QIODevice::WriteOnly);
            writeCatalogBatchDdl(profile, all, action, multi, {cancel, {}});
            const QString sql = QString::fromUtf8(multi.data());
            QVERIFY(sql.contains(QStringLiteral("idx_a")));
            QVERIFY(sql.contains(QStringLiteral("idx_b")));
            QVERIFY(sql.contains(QStringLiteral("uq_c")));
            if (action == CatalogDdl::Drop)
                QVERIFY(sql.contains(QStringLiteral("DROP INDEX")));
            else
                QVERIFY(sql.contains(QStringLiteral("CREATE ")) && sql.contains(QStringLiteral("INDEX")));
        }

        // Batch drop 2 selected indexes, keeping uq_c
        const auto dropRes = dropCatalogBatch(profile, {all[0], all[1]}, false, {cancel, {}});
        QVERIFY2(dropRes.error.isEmpty(), qPrintable(dropRes.error));
        QCOMPARE(dropRes.removed.size(), 2);

        auto db = connectDatabase(profile);
        const auto left = db->execute(QStringLiteral("SELECT name FROM main.sqlite_schema WHERE type='index' AND tbl_name='batch_orders' ORDER BY name"), {}, cancel);
        QVERIFY(left.error.isEmpty());
        QCOMPARE(left.rows.size(), 1);
        QCOMPARE(left.rows[0][0].toString(), QStringLiteral("uq_c"));
    }
};

QTEST_MAIN(TableChildBatchTest)
#include "table_child_batch_test.moc"
