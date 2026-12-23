// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dump_executor.hpp"

#include <QtTest>

class DumpSchemaRewriteTest final : public QObject {
    Q_OBJECT

private slots:
    void postgresDropsBindingsStripsQualifierAndRewritesRegclass() {
        bool drop = false;
        QCOMPARE(quesail::rewriteDumpStatementOmitQualifier(
                     QByteArrayLiteral("CREATE SCHEMA \"prod\""), quesail::sql::Dialect::PostgreSQL,
                     QStringLiteral("prod"), &drop),
                 QByteArray{});
        QVERIFY(drop);

        drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("SET search_path = prod"), quesail::sql::Dialect::PostgreSQL,
            QStringLiteral("prod"), &drop);
        QVERIFY(drop);

        drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("SELECT pg_catalog.set_config('search_path', '', false)"),
            quesail::sql::Dialect::PostgreSQL, QStringLiteral("prod"), &drop);
        QVERIFY(drop);

        drop = false;
        const QByteArray ddl = QByteArrayLiteral(
            "CREATE TABLE \"prod\".\"orders\" ("
            "\"id\" bigint DEFAULT nextval('\"prod\".\"orders_id_seq\"'::regclass) NOT NULL, "
            "\"seq2\" bigint DEFAULT nextval('prod.seq_a'::regclass), "
            "\"cust_id\" bigint REFERENCES \"prod\".\"customers\"(\"id\"))");
        const QByteArray out = quesail::rewriteDumpStatementOmitQualifier(
            ddl, quesail::sql::Dialect::PostgreSQL, QStringLiteral("prod"), &drop);
        QVERIFY(!drop);
        QVERIFY(out.contains("CREATE TABLE \"orders\""));
        QVERIFY(out.contains("nextval('\"orders_id_seq\"'::regclass)"));
        QVERIFY(out.contains("nextval('seq_a'::regclass)"));
        QVERIFY(out.contains("REFERENCES \"customers\"(\"id\")"));
        QVERIFY(!out.contains("\"prod\"."));

        const QByteArray view = QByteArrayLiteral(
            "CREATE VIEW \"prod\".\"v_orders\" AS SELECT * FROM \"prod\".\"orders\" o "
            "JOIN \"common\".\"dict\" d ON d.id = o.id");
        const QByteArray viewOut = quesail::rewriteDumpStatementOmitQualifier(
            view, quesail::sql::Dialect::PostgreSQL, QStringLiteral("prod"), &drop);
        QVERIFY(viewOut.contains("CREATE VIEW \"v_orders\""));
        QVERIFY(viewOut.contains("FROM \"orders\" o"));
        QVERIFY(viewOut.contains("JOIN \"common\".\"dict\" d"));

        const QByteArray ins = QByteArrayLiteral(
            "INSERT INTO \"prod\".\"orders\" VALUES (1, 'prod.orders')");
        const QByteArray insOut = quesail::rewriteDumpStatementOmitQualifier(
            ins, quesail::sql::Dialect::PostgreSQL, QStringLiteral("prod"), &drop);
        QCOMPARE(insOut, QByteArrayLiteral("INSERT INTO \"orders\" VALUES (1, 'prod.orders')"));
    }

    void oracleAndDamengHandleDefaultCallsAndAliasCollision() {
        bool drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("ALTER SESSION SET CURRENT_SCHEMA = HR"),
            quesail::sql::Dialect::Oracle, QStringLiteral("HR"), &drop);
        QVERIFY(drop);

        drop = false;
        const QByteArray tbl = QByteArrayLiteral(
            "CREATE TABLE \"HR\".\"EMP\" (ID INT DEFAULT \"HR\".\"SEQ_EMP\".NEXTVAL, "
            "DEPT_ID INT REFERENCES \"HR\".\"DEPTS\"(\"ID\"))");
        const QByteArray tblOut = quesail::rewriteDumpStatementOmitQualifier(
            tbl, quesail::sql::Dialect::Oracle, QStringLiteral("HR"), &drop);
        QVERIFY(tblOut.contains("CREATE TABLE \"EMP\""));
        QVERIFY(tblOut.contains("DEFAULT \"SEQ_EMP\".NEXTVAL"));
        QVERIFY(tblOut.contains("REFERENCES \"DEPTS\"(\"ID\")"));

        const QByteArray view = QByteArrayLiteral(
            "CREATE OR REPLACE VIEW \"HR\".\"V1\" AS SELECT \"HR\".calc_bonus(sal) FROM \"HR\".\"EMP\"");
        const QByteArray viewOut = quesail::rewriteDumpStatementOmitQualifier(
            view, quesail::sql::Dialect::Oracle, QStringLiteral("HR"), &drop);
        QVERIFY(viewOut.contains("VIEW \"V1\""));
        QVERIFY(viewOut.contains("SELECT calc_bonus(sal) FROM \"EMP\""));

        const QByteArray aliasSql = QByteArrayLiteral("SELECT hr.id FROM hr.hr");
        const QByteArray aliasOut = quesail::rewriteDumpStatementOmitQualifier(
            aliasSql, quesail::sql::Dialect::Oracle, QStringLiteral("HR"), &drop);
        QCOMPARE(aliasOut, QByteArrayLiteral("SELECT hr.id FROM hr"));
    }

    void mysqlDropsUseCreateDbAndStripsDefiner() {
        bool drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("USE `shop_prod`"), quesail::sql::Dialect::MySQL,
            QStringLiteral("shop_prod"), &drop);
        QVERIFY(drop);

        drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("CREATE DATABASE IF NOT EXISTS `shop_prod`"), quesail::sql::Dialect::MySQL,
            QStringLiteral("shop_prod"), &drop);
        QVERIFY(drop);

        drop = false;
        const QByteArray view1 = QByteArrayLiteral(
            "CREATE DEFINER=`root`@`%` VIEW `shop_prod`.`v_orders` AS SELECT * FROM `shop_prod`.`orders`");
        const QByteArray out1 = quesail::rewriteDumpStatementOmitQualifier(
            view1, quesail::sql::Dialect::MySQL, QStringLiteral("shop_prod"), &drop);
        QVERIFY(!out1.contains("DEFINER="));
        QVERIFY(out1.contains("VIEW `v_orders`"));
        QVERIFY(out1.contains("FROM `orders`"));

        const QByteArray view2 = QByteArrayLiteral(
            "CREATE /*!50013 DEFINER=`root`@`%` SQL SECURITY DEFINER */ VIEW `shop_prod`.`v2` AS SELECT 1");
        const QByteArray out2 = quesail::rewriteDumpStatementOmitQualifier(
            view2, quesail::sql::Dialect::MySQL, QStringLiteral("shop_prod"), &drop);
        QVERIFY(out2.contains("/*!50013 SQL SECURITY DEFINER */"));
        QVERIFY(!out2.contains("DEFINER="));
        QVERIFY(out2.contains("VIEW `v2`"));

        const QByteArray trig = QByteArrayLiteral(
            "CREATE /*!50017 DEFINER=`root`@`localhost`*/ /*!50003 TRIGGER `shop_prod`.`t1` BEFORE INSERT ON `shop_prod`.`orders` FOR EACH ROW SET NEW.a=1 */");
        const QByteArray out3 = quesail::rewriteDumpStatementOmitQualifier(
            trig, quesail::sql::Dialect::MySQL, QStringLiteral("shop_prod"), &drop);
        QVERIFY(!out3.contains("50017"));
        QVERIFY(!out3.contains("DEFINER="));
    }

    void sqlServerDropsUseAndSchemaAndStripsBrackets() {
        bool drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("USE [SalesProd]"), quesail::sql::Dialect::SQLServer,
            QStringLiteral("SalesProd"), &drop);
        QVERIFY(drop);

        drop = false;
        quesail::rewriteDumpStatementOmitQualifier(
            QByteArrayLiteral("CREATE SCHEMA [sales] AUTHORIZATION [dbo]"), quesail::sql::Dialect::SQLServer,
            QStringLiteral("sales"), &drop);
        QVERIFY(drop);

        drop = false;
        const QByteArray ddl = QByteArrayLiteral(
            "CREATE TABLE [sales].[Orders] ([Id] INT PRIMARY KEY, "
            "[CustId] INT REFERENCES [sales].[Customers]([Id]))");
        const QByteArray out = quesail::rewriteDumpStatementOmitQualifier(
            ddl, quesail::sql::Dialect::SQLServer, QStringLiteral("sales"), &drop);
        QVERIFY(out.contains("CREATE TABLE [Orders]"));
        QVERIFY(out.contains("REFERENCES [Customers]([Id])"));

        const QByteArray view = QByteArrayLiteral(
            "CREATE VIEW [sales].[V_Orders] AS SELECT * FROM [sales].[Orders]");
        const QByteArray vOut = quesail::rewriteDumpStatementOmitQualifier(
            view, quesail::sql::Dialect::SQLServer, QStringLiteral("sales"), &drop);
        QVERIFY(vOut.contains("CREATE VIEW [V_Orders]"));
        QVERIFY(vOut.contains("FROM [Orders]"));
    }

    void filterAndOrderDumpSqlHonorsOmitSchemaQualifier() {
        const QByteArray raw = QByteArrayLiteral(
            "CREATE SCHEMA \"prod\";\n"
            "SET search_path = prod;\n"
            "CREATE TABLE \"prod\".\"items\" (\"id\" INT);\n"
            "INSERT INTO \"prod\".\"items\" VALUES (1);\n");
        quesail::DumpContentOptions opts;
        opts.omitSchemaQualifier = true;
        const auto stripped = quesail::filterAndOrderDumpSql(
            raw, quesail::sql::Dialect::PostgreSQL, opts, {}, {}, QStringLiteral("prod"));
        const QByteArray sqlOff = stripped.combinedSql(true);
        QVERIFY(!sqlOff.contains("CREATE SCHEMA"));
        QVERIFY(!sqlOff.contains("search_path"));
        QVERIFY(sqlOff.contains("CREATE TABLE \"items\""));
        QVERIFY(sqlOff.contains("INSERT INTO \"items\""));

        opts.omitSchemaQualifier = false;
        const auto kept = quesail::filterAndOrderDumpSql(
            raw, quesail::sql::Dialect::PostgreSQL, opts, {}, {}, QStringLiteral("prod"));
        const QByteArray sqlOn = kept.combinedSql(true);
        QVERIFY(sqlOn.contains("CREATE SCHEMA \"prod\""));
        QVERIFY(sqlOn.contains("CREATE TABLE \"prod\".\"items\""));
    }
};

QTEST_GUILESS_MAIN(DumpSchemaRewriteTest)
#include "dump_schema_rewrite_test.moc"
