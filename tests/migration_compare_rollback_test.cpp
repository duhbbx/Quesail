#include "data_compare_pane.hpp"
#include "schema_compare_pane.hpp"

#include "quesail/data_compare.hpp"
#include "quesail/database.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/query_context.hpp"
#include "quesail/schema_compare.hpp"
#include "quesail/source_design.hpp"
#include "quesail/table_design.hpp"
#include "../src/core/migration_engine_internal.hpp"

#include <QPlainTextEdit>
#include <QToolButton>
#include <QtTest>

namespace {

quesail::TableDefinition makeSampleTable(const QString &schema,
                                         const QString &name,
                                         const QList<QPair<QString, QString>> &cols) {
    quesail::TableDefinition tbl;
    tbl.node.kind = QStringLiteral("table");
    tbl.node.schema = schema;
    tbl.node.name = tbl.node.object = name;
    tbl.exists = true;
    tbl.detailsLoaded = true;
    for (int i = 0; i < cols.size(); ++i) {
        quesail::TableColumn c;
        c.name = c.originalName = cols[i].first;
        c.type = cols[i].second;
        if (i == 0) {
            c.primaryKey = 1;
            c.nullable = false;
        }
        tbl.columns.push_back(c);
    }
    return tbl;
}

quesail::TableDefinition makeSampleView(const QString &schema,
                                        const QString &name,
                                        const QString &sql) {
    quesail::TableDefinition v;
    v.node.kind = QStringLiteral("view");
    v.node.schema = schema;
    v.node.name = v.node.object = name;
    v.exists = true;
    v.detailsLoaded = true;
    v.rawSql = sql;
    return v;
}

} // namespace

class MigrationCompareRollbackTest final : public QObject {
    Q_OBJECT

private slots:
    void triggerTransitionAndMultiStatementMappings() {
        using K = quesail::DatabaseKind;
        using O = quesail::MigrationObjectKind;

        // 1. SQL Server single-event AFTER INSERT with INSERTED -> PostgreSQL & KingbaseES
        {
            const QString srcTrig = QStringLiteral(
                "CREATE TRIGGER [sales].[trg_orders_ins]\n"
                "ON [sales].[orders]\n"
                "AFTER INSERT\n"
                "AS\nBEGIN\n"
                "  INSERT INTO [sales].[audit_log]([order_id]) SELECT [id] FROM inserted;\n"
                "END;");
            for (const K target : {K::PostgreSQL, K::Kingbase}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString out = quesail::convertObjectDdl(srcTrig, O::Trigger, K::SQLServer, target, notes, status);
                QVERIFY2(out.contains(QStringLiteral("CREATE OR REPLACE FUNCTION"), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY2(out.contains(QStringLiteral("RETURNS TRIGGER"), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY2(out.contains(QStringLiteral("REFERENCING NEW TABLE AS inserted"), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY2(out.contains(QStringLiteral("EXECUTE FUNCTION"), Qt::CaseInsensitive), qPrintable(out));
                QCOMPARE(status, quesail::DdlConversionStatus::Warning);
                QVERIFY(notes.join(QStringLiteral("\n")).contains(QStringLiteral("INSERTED / DELETED")));
                QCOMPARE(quesail::splitExecutableStatements(out, O::Trigger, target).size(), 2);
            }
        }

        // 2. SQL Server multi-event + multi-statement trigger with INSERTED/DELETED -> PostgreSQL / Dameng
        {
            const QString multiTrig = QStringLiteral(
                "CREATE TRIGGER [sales].[trg_orders_multi]\n"
                "ON [sales].[orders]\n"
                "AFTER INSERT, UPDATE\n"
                "AS\nBEGIN\n"
                "  SET NOCOUNT ON;\n"
                "  UPDATE [sales].[stats] SET cnt = cnt + 1;\n"
                "  INSERT INTO [sales].[audit_log]([order_id]) SELECT [id] FROM inserted;\n"
                "END;");
            QStringList pgNotes;
            auto pgStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString pgOut = quesail::convertObjectDdl(multiTrig, O::Trigger, K::SQLServer, K::PostgreSQL, pgNotes, pgStatus);
            QCOMPARE(pgStatus, quesail::DdlConversionStatus::ManualRequired);
            QVERIFY2(pgOut.contains(QStringLiteral("EXECUTE FUNCTION"), Qt::CaseInsensitive), qPrintable(pgOut));
            const QString joinedPg = pgNotes.join(QStringLiteral("\n"));
            QVERIFY2(joinedPg.contains(QStringLiteral("2 条")), qPrintable(joinedPg));
            QVERIFY2(joinedPg.contains(QStringLiteral("REFERENCING")), qPrintable(joinedPg));

            QStringList dmNotes;
            auto dmStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString dmOut = quesail::convertObjectDdl(multiTrig, O::Trigger, K::SQLServer, K::Dameng, dmNotes, dmStatus);
            QCOMPARE(dmStatus, quesail::DdlConversionStatus::ManualRequired);
            QVERIFY2(dmOut.contains(QStringLiteral("FOR EACH STATEMENT"), Qt::CaseInsensitive), qPrintable(dmOut));
            QVERIFY2(dmNotes.join(QStringLiteral("\n")).contains(QStringLiteral("多语句")), qPrintable(dmNotes.join(QStringLiteral("\n"))));
        }

        // 3. MySQL row trigger with SET NEW.col = NOW() -> Dameng, OceanBaseOracle, PostgreSQL, Kingbase
        {
            const QString mysqlTrig = QStringLiteral(
                "CREATE TRIGGER `trg_orders_bu` BEFORE UPDATE ON `orders` FOR EACH ROW "
                "BEGIN SET NEW.updated_at = NOW(); END;");
            for (const K target : {K::Oracle, K::Dameng, K::OceanBaseOracle}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString out = quesail::convertObjectDdl(mysqlTrig, O::Trigger, K::MySQL, target, notes, status);
                QVERIFY2(out.contains(QStringLiteral(":NEW.updated_at :="), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY2(out.contains(QStringLiteral("CURRENT_TIMESTAMP"), Qt::CaseInsensitive), qPrintable(out));
                QCOMPARE(status, quesail::DdlConversionStatus::Warning);
            }
            for (const K target : {K::PostgreSQL, K::Kingbase}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString out = quesail::convertObjectDdl(mysqlTrig, O::Trigger, K::MySQL, target, notes, status);
                QVERIFY2(out.contains(QStringLiteral("NEW.updated_at :="), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY2(out.contains(QStringLiteral("RETURN NEW;"), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY2(out.contains(QStringLiteral("FOR EACH ROW"), Qt::CaseInsensitive), qPrintable(out));
                QCOMPARE(status, quesail::DdlConversionStatus::Warning);
            }
        }

        // 4. Oracle multi-event trigger -> OceanBase (MySQL mode) detects event split requirement
        {
            const QString oraTrig = QStringLiteral(
                "CREATE OR REPLACE TRIGGER SALES.TRG_AUDIT\n"
                "AFTER INSERT OR UPDATE ON SALES.ORDERS\n"
                "FOR EACH ROW\n"
                "BEGIN\n  INSERT INTO SALES.AUDIT_LOG(ID) VALUES (:NEW.ID);\nEND;");
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(oraTrig, O::Trigger, K::Oracle, K::OceanBase, notes, status);
            QCOMPARE(status, quesail::DdlConversionStatus::ManualRequired);
            QVERIFY(!out.contains(QStringLiteral(":NEW")));
            QVERIFY2(notes.join(QStringLiteral("\n")).contains(QStringLiteral("单一 DML 事件")),
                     qPrintable(notes.join(QStringLiteral("\n"))));
        }
    }

    void materializedViewRefreshDegradation() {
        using K = quesail::DatabaseKind;
        using O = quesail::MigrationObjectKind;

        const QString oracleFastMv = QStringLiteral(
            "CREATE MATERIALIZED VIEW SALES.MV_DAILY_TOTAL\n"
            "BUILD IMMEDIATE\n"
            "REFRESH FAST ON COMMIT\n"
            "ENABLE QUERY REWRITE\n"
            "AS\n"
            "SELECT CUSTOMER_ID, SUM(TOTAL_AMOUNT) AS TOTAL_SUM FROM SALES.ORDERS GROUP BY CUSTOMER_ID;");

        // 1. Oracle FAST ON COMMIT -> PostgreSQL & KingbaseES complete refresh fallback
        for (const K target : {K::PostgreSQL, K::Kingbase}) {
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(oracleFastMv, O::MaterializedView, K::Oracle, target, notes, status);
            QVERIFY2(out.contains(QStringLiteral("CREATE MATERIALIZED VIEW"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("WITH DATA"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY(!out.contains(QStringLiteral("REFRESH FAST"), Qt::CaseInsensitive));
            QCOMPARE(status, quesail::DdlConversionStatus::Warning);
            QVERIFY2(notes.join(QStringLiteral("\n")).contains(QStringLiteral("全量刷新")),
                     qPrintable(notes.join(QStringLiteral("\n"))));
        }

        // 2. Oracle FAST ON COMMIT -> Dameng & OceanBaseOracle: REFRESH COMPLETE ON DEMAND fallback
        for (const K target : {K::Dameng, K::OceanBaseOracle}) {
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(oracleFastMv, O::MaterializedView, K::Oracle, target, notes, status);
            QVERIFY2(out.contains(QStringLiteral("REFRESH COMPLETE ON DEMAND"), Qt::CaseInsensitive), qPrintable(out));
            QCOMPARE(status, quesail::DdlConversionStatus::Warning);
            QVERIFY(notes.join(QStringLiteral("\n")).contains(QStringLiteral("REFRESH FAST")));
        }

        // 3. Oracle FAST ON COMMIT -> OceanBase (MySQL mode)
        {
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(oracleFastMv, O::MaterializedView, K::Oracle, K::OceanBase, notes, status);
            QVERIFY2(out.contains(QStringLiteral("REFRESH COMPLETE ON DEMAND"), Qt::CaseInsensitive), qPrintable(out));
            QCOMPARE(status, quesail::DdlConversionStatus::Warning);
        }

        // 4. Oracle MV -> MySQL (no native MV) degrades gracefully to CREATE OR REPLACE VIEW
        {
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(oracleFastMv, O::MaterializedView, K::Oracle, K::MySQL, notes, status);
            QVERIFY2(out.contains(QStringLiteral("CREATE OR REPLACE VIEW"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY(!out.contains(QStringLiteral("MATERIALIZED"), Qt::CaseInsensitive));
            QCOMPARE(status, quesail::DdlConversionStatus::Warning);
            QVERIFY(notes.join(QStringLiteral("\n")).contains(QStringLiteral("普通视图")));
        }

        // 5. PostgreSQL WITH NO DATA -> Dameng BUILD DEFERRED
        {
            const QString pgMv = QStringLiteral(
                "CREATE MATERIALIZED VIEW analytics.mv_items AS SELECT id, name FROM analytics.items WITH NO DATA;");
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(pgMv, O::MaterializedView, K::PostgreSQL, K::Dameng, notes, status);
            QVERIFY2(out.contains(QStringLiteral("BUILD DEFERRED REFRESH COMPLETE ON DEMAND"), Qt::CaseInsensitive),
                     qPrintable(out));
            QCOMPARE(status, quesail::DdlConversionStatus::Warning);
        }
    }

    void partitionClauseAndColumnstoreSkipClassification() {
        using K = quesail::DatabaseKind;
        using O = quesail::MigrationObjectKind;

        // 1. Standalone partition function / partition scheme -> Skippable with empty DDL
        {
            const QString pfSql = QStringLiteral(
                "CREATE PARTITION FUNCTION pf_orders_date (DATETIME2) AS RANGE RIGHT FOR VALUES ('2025-01-01');");
            const QString psSql = QStringLiteral(
                "CREATE PARTITION SCHEME ps_orders_date AS PARTITION pf_orders_date ALL TO ([PRIMARY]);");
            for (const K target : {K::PostgreSQL, K::Dameng, K::OceanBase, K::Kingbase}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString outPf = quesail::convertObjectDdl(pfSql, O::Table, K::SQLServer, target, notes, status);
                QVERIFY(outPf.isEmpty());
                QCOMPARE(status, quesail::DdlConversionStatus::Skippable);

                const QString outPs = quesail::convertObjectDdl(psSql, O::Table, K::SQLServer, target, notes, status);
                QVERIFY(outPs.isEmpty());
                QCOMPARE(status, quesail::DdlConversionStatus::Skippable);
            }
        }

        // 2. Columnstore index DDL -> Skippable and NEVER comment-only DDL
        {
            const QString cciSql = QStringLiteral(
                "CREATE CLUSTERED COLUMNSTORE INDEX [cci_orders] ON [sales].[orders];");
            for (const K target : {K::PostgreSQL, K::Dameng, K::OceanBase, K::Kingbase}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString out = quesail::convertObjectDdl(cciSql, O::Index, K::SQLServer, target, notes, status);
                QVERIFY2(out.isEmpty(), qPrintable(out));
                QCOMPARE(status, quesail::DdlConversionStatus::Skippable);
                QVERIFY(!notes.isEmpty());
            }

            quesail::TableColumn col;
            col.name = QStringLiteral("id");
            col.type = QStringLiteral("INT");
            quesail::TableObject colIdx;
            colIdx.name = QStringLiteral("ix_columnar");
            colIdx.method = QStringLiteral("COLUMNAR");
            colIdx.columns = {QStringLiteral("id")};
            const auto dec = quesail::evaluateIndexMigration(colIdx, K::OceanBase, K::PostgreSQL, {col});
            QCOMPARE(dec.disposition, quesail::ConversionDisposition::Skippable);
            QCOMPARE(dec.conversionStatus, quesail::DdlConversionStatus::Skippable);
        }

        // 3. Partitioned CREATE TABLE degrades cleanly to executable base CREATE TABLE
        {
            const QString mysqlPartTbl = QStringLiteral(
                "CREATE TABLE `orders` (\n"
                "  `id` BIGINT NOT NULL PRIMARY KEY,\n"
                "  `created_at` DATETIME NOT NULL\n"
                ") PARTITION BY RANGE (YEAR(`created_at`)) (\n"
                "  PARTITION p2024 VALUES LESS THAN (2025),\n"
                "  PARTITION pmax VALUES LESS THAN MAXVALUE\n"
                ");");
            for (const K target : {K::PostgreSQL, K::Kingbase, K::Dameng}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString out = quesail::convertObjectDdl(mysqlPartTbl, O::Table, K::MySQL, target, notes, status);
                QVERIFY2(!out.isEmpty(), qPrintable(notes.join(QStringLiteral("\n"))));
                QVERIFY2(out.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY(!out.contains(QStringLiteral("VALUES LESS THAN"), Qt::CaseInsensitive));
                QCOMPARE(status, quesail::DdlConversionStatus::Warning);
                QVERIFY(notes.join(QStringLiteral("\n")).contains(QStringLiteral("分区")));
                QVERIFY(!quesail::splitExecutableStatements(out, O::Table, target).isEmpty());
            }

            const QString ssPartTbl = QStringLiteral(
                "CREATE TABLE [sales].[orders] (\n"
                "  [id] INT NOT NULL PRIMARY KEY,\n"
                "  [order_date] DATE NOT NULL\n"
                ") ON [ps_orders]([order_date]);");
            for (const K target : {K::PostgreSQL, K::Dameng, K::OceanBase, K::Kingbase}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString out = quesail::convertObjectDdl(ssPartTbl, O::Table, K::SQLServer, target, notes, status);
                QVERIFY2(out.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive), qPrintable(out));
                QVERIFY(!out.contains(QStringLiteral("ON [ps_orders]"), Qt::CaseInsensitive));
                QCOMPARE(status, quesail::DdlConversionStatus::Warning);
            }
        }

        // 4. Comment-only DDL is never treated as executable SQL
        {
            const QString commentOnly = QStringLiteral("-- skipped object\n/* comment only */");
            QVERIFY(quesail::splitExecutableStatements(commentOnly, O::Index, K::PostgreSQL).isEmpty());
            QVERIFY(quesail::splitExecutableStatements(commentOnly, O::Type, K::MySQL).isEmpty());

            // CustomType unsupported target -> convertObjectDdl returns empty (not comment-only DDL)
            QStringList typeNotes;
            auto typeStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString unsupportedType = quesail::convertObjectDdl(
                QStringLiteral("CREATE TYPE sales.order_status AS ENUM ('open', 'closed');"),
                O::Type, K::PostgreSQL, K::MySQL, typeNotes, typeStatus);
            QVERIFY2(unsupportedType.isEmpty(), qPrintable(unsupportedType));
            QCOMPARE(typeStatus, quesail::DdlConversionStatus::ManualRequired);
        }
    }

    void caseSensitivityQuotingAndIdentitySequenceDefaults() {
        using K = quesail::DatabaseKind;

        // 1. UUID / Temporal / Bit / System Sequence Defaults
        {
            QStringList warnings;
            const auto uuidIr = quesail::parseDefaultExprToIr(QStringLiteral("(newid())"), K::SQLServer);
            QCOMPARE(uuidIr.kind, quesail::DefaultExprKind::Uuid);
            QCOMPARE(quesail::renderDefaultExprFromIr(uuidIr, K::PostgreSQL, QStringLiteral("t.uid"), &warnings),
                     QStringLiteral("gen_random_uuid()"));
            QCOMPARE(quesail::renderDefaultExprFromIr(uuidIr, K::Kingbase, QStringLiteral("t.uid"), &warnings),
                     QStringLiteral("gen_random_uuid()"));
            QVERIFY(!warnings.isEmpty());

            const auto tsIr = quesail::parseDefaultExprToIr(QStringLiteral("CURRENT_TIMESTAMP(6)"), K::MySQL);
            QCOMPARE(tsIr.kind, quesail::DefaultExprKind::CurrentTimestamp);
            QCOMPARE(quesail::renderDefaultExprFromIr(tsIr, K::Dameng), QStringLiteral("CURRENT_TIMESTAMP"));

            const auto bitIr = quesail::parseDefaultExprToIr(QStringLiteral("b'1'"), K::MySQL);
            QCOMPARE(bitIr.kind, quesail::DefaultExprKind::Literal);
            QCOMPARE(bitIr.value, QStringLiteral("1"));

            QStringList seqWarn;
            const auto iseqIr = quesail::parseDefaultExprToIr(QStringLiteral("\"HR\".\"ISEQ$$_1001\".NEXTVAL"), K::Oracle);
            QCOMPARE(iseqIr.kind, quesail::DefaultExprKind::SequenceNextVal);
            const QString pgNext = quesail::renderDefaultExprFromIr(iseqIr, K::PostgreSQL, QStringLiteral("t.id"), &seqWarn);
            QVERIFY(pgNext.contains(QStringLiteral("nextval(")));
            QVERIFY(seqWarn.join(QStringLiteral("\n")).contains(QStringLiteral("ISEQ$$_1001")));
        }

        // 2. Sequence IR for Kingbase, OceanBaseOracle, and OceanBase (MySQL mode)
        {
            const auto srcSeq = quesail::parseSequenceDdlToIr(
                QStringLiteral("CREATE SEQUENCE HR.EMP_SEQ START WITH 10 INCREMENT BY 2 CACHE 20 NOCYCLE;"),
                K::Oracle);
            QVERIFY(srcSeq.parsed);

            QStringList kbNotes;
            auto kbStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString kbSeq = quesail::renderSequenceIr(srcSeq, K::Kingbase, kbNotes, kbStatus);
            QVERIFY(kbSeq.contains(QStringLiteral("CREATE SEQUENCE \"HR\".\"EMP_SEQ\""), Qt::CaseInsensitive));
            QVERIFY(kbSeq.contains(QStringLiteral("NO CYCLE"), Qt::CaseInsensitive));

            QStringList obNotes;
            auto obStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString obOraSeq = quesail::renderSequenceIr(srcSeq, K::OceanBaseOracle, obNotes, obStatus);
            QVERIFY(obOraSeq.contains(QStringLiteral("NOCYCLE"), Qt::CaseInsensitive));

            QStringList obMysqlNotes;
            auto obMysqlStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString obMysqlSeq = quesail::renderSequenceIr(srcSeq, K::OceanBase, obMysqlNotes, obMysqlStatus);
            QVERIFY(obMysqlSeq.isEmpty());
            QCOMPARE(obMysqlStatus, quesail::DdlConversionStatus::ManualRequired);
        }

        // 3. Oracle -> KingbaseES case folding + autoIncrement clears stale ISEQ$$_ default
        {
            quesail::ConnectionProfile src, dst;
            src.driver = K::Oracle;
            dst.driver = K::Kingbase;

            quesail::MigrationTaskPlan plan;
            plan.sourceSchemas = {QStringLiteral("HR")};
            plan.targetSchema = QStringLiteral("app_core");

            quesail::MigrationObjectPlan tbl;
            tbl.kind = quesail::MigrationObjectKind::Table;
            tbl.schema = QStringLiteral("HR");
            tbl.name = QStringLiteral("EMPLOYEES");
            tbl.objectKey = QStringLiteral("table:HR:EMPLOYEES");

            quesail::TableColumn cId;
            cId.name = QStringLiteral("EMP_ID");
            cId.originalName = QStringLiteral("EMP_ID");
            cId.type = QStringLiteral("BIGINT");
            cId.nullable = false;
            cId.primaryKey = 1;
            cId.autoIncrement = true;
            cId.defaultExpression = QStringLiteral("\"HR\".\"ISEQ$$_9001\".NEXTVAL");
            tbl.tablePlan.targetDefinition.columns = {cId};
            plan.objects = {tbl};

            quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, plan, quesail::IdentifierCasePolicy::TargetDefault, false);
            QCOMPARE(plan.objects[0].targetName, QStringLiteral("employees"));
            QCOMPARE(plan.objects[0].tablePlan.targetDefinition.columns[0].name, QStringLiteral("emp_id"));
            QVERIFY(plan.objects[0].tablePlan.targetDefinition.columns[0].defaultExpression.isEmpty());
            QVERIFY2(plan.objects[0].activeTargetDdl().contains(QStringLiteral("\"app_core\".\"employees\"")),
                     qPrintable(plan.objects[0].activeTargetDdl()));
        }
    }

    void schemaCompareRollbackAndReviewReport() {
        quesail::ConnectionProfile targetProfile;
        targetProfile.id = QStringLiteral("pg-prod");
        targetProfile.name = QStringLiteral("ProdPG");
        targetProfile.driver = quesail::DatabaseKind::PostgreSQL;
        targetProfile.environment = quesail::ConnectionEnvironment::Production;
        targetProfile.database = QStringLiteral("appdb");

        quesail::SchemaCompareResult cmp;
        cmp.sourceSchema = QStringLiteral("staging");
        cmp.targetSchema = QStringLiteral("prod");

        // 1. OnlyInSource: new_orders -> forward CREATE TABLE, rollback DROP TABLE
        quesail::SchemaObjectDiff newDiff;
        newDiff.objectKind = QStringLiteral("table");
        newDiff.objectName = QStringLiteral("new_orders");
        newDiff.sourceSchema = QStringLiteral("staging");
        newDiff.targetSchema = QStringLiteral("prod");
        newDiff.kind = quesail::SchemaDiffKind::OnlyInSource;
        newDiff.sourceTable = makeSampleTable(QStringLiteral("staging"), QStringLiteral("new_orders"),
                                              {{QStringLiteral("id"), QStringLiteral("BIGINT")},
                                               {QStringLiteral("total"), QStringLiteral("NUMERIC(10,2)")}});
        cmp.diffs.push_back(newDiff);
        cmp.onlyInSourceCount = 1;

        // 2. OnlyInTarget: legacy_log -> forward DROP TABLE, rollback backup + CREATE TABLE + restore
        quesail::SchemaObjectDiff dropDiff;
        dropDiff.objectKind = QStringLiteral("table");
        dropDiff.objectName = QStringLiteral("legacy_log");
        dropDiff.sourceSchema = QStringLiteral("staging");
        dropDiff.targetSchema = QStringLiteral("prod");
        dropDiff.kind = quesail::SchemaDiffKind::OnlyInTarget;
        dropDiff.targetTable = makeSampleTable(QStringLiteral("prod"), QStringLiteral("legacy_log"),
                                               {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                                {QStringLiteral("message"), QStringLiteral("TEXT")}});
        cmp.diffs.push_back(dropDiff);
        cmp.onlyInTargetCount = 1;

        // 3. Modified table: customers (forward adds email, drops legacy_note)
        quesail::SchemaObjectDiff modDiff;
        modDiff.objectKind = QStringLiteral("table");
        modDiff.objectName = QStringLiteral("customers");
        modDiff.sourceSchema = QStringLiteral("staging");
        modDiff.targetSchema = QStringLiteral("prod");
        modDiff.kind = quesail::SchemaDiffKind::Modified;
        modDiff.sourceTable = makeSampleTable(QStringLiteral("staging"), QStringLiteral("customers"),
                                              {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                               {QStringLiteral("email"), QStringLiteral("VARCHAR(120)")}});
        modDiff.targetTable = makeSampleTable(QStringLiteral("prod"), QStringLiteral("customers"),
                                              {{QStringLiteral("id"), QStringLiteral("INTEGER")},
                                               {QStringLiteral("legacy_note"), QStringLiteral("TEXT")}});
        cmp.diffs.push_back(modDiff);
        cmp.modifiedCount = 1;

        // 4. Modified view: v_active
        quesail::SchemaObjectDiff viewDiff;
        viewDiff.objectKind = QStringLiteral("view");
        viewDiff.objectName = QStringLiteral("v_active");
        viewDiff.sourceSchema = QStringLiteral("staging");
        viewDiff.targetSchema = QStringLiteral("prod");
        viewDiff.kind = quesail::SchemaDiffKind::Modified;
        viewDiff.sourceTable = makeSampleView(QStringLiteral("staging"), QStringLiteral("v_active"),
                                            QStringLiteral("SELECT id, email FROM customers"));
        viewDiff.targetTable = makeSampleView(QStringLiteral("prod"), QStringLiteral("v_active"),
                                            QStringLiteral("SELECT id, legacy_note FROM customers"));
        cmp.diffs.push_back(viewDiff);
        cmp.modifiedCount += 1;

        const QStringList selected = {QStringLiteral("new_orders"), QStringLiteral("legacy_log"),
                                      QStringLiteral("customers"), QStringLiteral("v_active")};
        const QStringList forward = quesail::generateSchemaSyncSql(targetProfile, cmp, selected, false);
        QVERIFY(!forward.isEmpty());

        const auto rollback = SchemaComparePane::buildRollbackPlan(
            targetProfile, cmp, selected, forward, false, QStringLiteral("prod"));

        const QString rbJoined = rollback.rollbackStatements.join(QStringLiteral("\n"));
        QVERIFY2(rbJoined.contains(QStringLiteral("DROP TABLE \"prod\".\"new_orders\""), Qt::CaseInsensitive),
                 qPrintable(rbJoined));
        QVERIFY2(rbJoined.contains(QStringLiteral("CREATE TABLE \"prod\".\"legacy_log\""), Qt::CaseInsensitive),
                 qPrintable(rbJoined));
        QVERIFY2(rbJoined.contains(QStringLiteral("DROP COLUMN \"email\""), Qt::CaseInsensitive),
                 qPrintable(rbJoined));
        QVERIFY2(rbJoined.contains(QRegularExpression(QStringLiteral("ADD(?:\\s+COLUMN)?\\s+\"legacy_note\""),
                                                      QRegularExpression::CaseInsensitiveOption)),
                 qPrintable(rbJoined));
        QVERIFY2(rbJoined.contains(QStringLiteral("SELECT id, legacy_note FROM customers"), Qt::CaseInsensitive),
                 qPrintable(rbJoined));

        QVERIFY(rollback.hasIrreversibleDrops);
        QVERIFY(!rollback.preChangeBackupStatements.isEmpty());
        QVERIFY(rollback.preChangeBackupStatements.first().contains(QStringLiteral("legacy_log_bak_prechange")));
        QVERIFY(!rollback.dataRestoreStatements.isEmpty());
        QVERIFY(rollback.dataRestoreStatements.first().contains(QStringLiteral("INSERT INTO \"prod\".\"legacy_log\"")));
        QVERIFY(!rollback.riskWarnings.isEmpty());
        QVERIFY(rollback.rollbackScript.contains(QStringLiteral("阶段 1")));
        QVERIFY(rollback.rollbackScript.contains(QStringLiteral("阶段 2")));
        QVERIFY(rollback.rollbackScript.contains(QStringLiteral("阶段 3")));

        SchemaComparePane::ChangeReviewReportInput reportIn;
        reportIn.sourceLabel = QStringLiteral("StagingPG");
        reportIn.targetLabel = QStringLiteral("ProdPG <Primary>");
        reportIn.sourceSchema = QStringLiteral("staging");
        reportIn.targetSchema = QStringLiteral("prod");
        reportIn.sourceDriver = quesail::DatabaseKind::PostgreSQL;
        reportIn.targetDriver = quesail::DatabaseKind::PostgreSQL;
        reportIn.targetEnvironment = quesail::ConnectionEnvironment::Production;
        reportIn.totalObjects = cmp.diffs.size();
        reportIn.onlyInSourceCount = cmp.onlyInSourceCount;
        reportIn.onlyInTargetCount = cmp.onlyInTargetCount;
        reportIn.modifiedCount = cmp.modifiedCount;
        reportIn.selectedCount = selected.size();
        reportIn.forwardStatements = forward;
        reportIn.rollbackPlan = rollback;
        reportIn.generatedAtIso = QStringLiteral("2026-12-16T12:00:00Z");

        const QString md = SchemaComparePane::formatChangeReviewMarkdown(reportIn);
        QVERIFY(md.contains(QStringLiteral("# 结构变更审查报告")));
        QVERIFY(md.contains(QStringLiteral("StagingPG")));
        QVERIFY(md.contains(QStringLiteral("legacy_log_bak_prechange")));
        QVERIFY(md.contains(QStringLiteral("DROP TABLE \"prod\".\"new_orders\"")));

        const QString html = SchemaComparePane::formatChangeReviewHtml(reportIn);
        QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
        QVERIFY(html.contains(QStringLiteral("ProdPG &lt;Primary&gt;")));
        QVERIFY(html.contains(QStringLiteral("结构变更审查报告")));
        QVERIFY(html.contains(QStringLiteral("legacy_log_bak_prechange")));
    }

    void dataCompareRollbackAndReviewReport() {
        quesail::ConnectionProfile targetProfile;
        targetProfile.id = QStringLiteral("pg-prod");
        targetProfile.name = QStringLiteral("ProdPG");
        targetProfile.driver = quesail::DatabaseKind::PostgreSQL;
        targetProfile.environment = quesail::ConnectionEnvironment::Production;
        targetProfile.database = QStringLiteral("appdb");

        quesail::CatalogNode targetTable;
        targetTable.kind = QStringLiteral("table");
        targetTable.schema = QStringLiteral("public");
        targetTable.name = targetTable.object = QStringLiteral("items");

        quesail::DataCompareResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("title"), QStringLiteral("qty")};
        res.keyColumns = {QStringLiteral("id")};

        quesail::DataRowDiff insDiff;
        insDiff.kind = quesail::DataRowDiffKind::OnlyInSource;
        insDiff.keyValues = {10};
        insDiff.sourceValues = {10, QStringLiteral("AddedItem"), 5};

        quesail::DataRowDiff delDiff;
        delDiff.kind = quesail::DataRowDiffKind::OnlyInTarget;
        delDiff.keyValues = {20};
        delDiff.targetValues = {20, QStringLiteral("OldTarget"), 9};

        quesail::DataRowDiff updDiff;
        updDiff.kind = quesail::DataRowDiffKind::Different;
        updDiff.keyValues = {30};
        updDiff.sourceValues = {30, QStringLiteral("NewTitle"), 12};
        updDiff.targetValues = {30, QStringLiteral("OldTitle"), 12};
        updDiff.changedColumns = {1};

        res.diffs = {insDiff, delDiff, updDiff};
        res.onlyInSourceCount = 1;
        res.onlyInTargetCount = 1;
        res.differentCount = 1;

        const QVector<int> selected = {0, 1, 2};
        const QStringList forward = quesail::generateDataSyncSql(targetProfile, targetTable, res, selected, false);
        QCOMPARE(forward.size(), 3);
        QVERIFY(forward[0].startsWith(QStringLiteral("INSERT INTO")));
        QVERIFY(forward[1].startsWith(QStringLiteral("DELETE FROM")));
        QVERIFY(forward[2].startsWith(QStringLiteral("UPDATE")));

        const auto rollback = DataComparePane::buildRollbackPlan(
            targetProfile, targetTable, res, selected, forward);
        QCOMPARE(rollback.rollbackStatements.size(), 3);
        QVERIFY2(rollback.rollbackStatements[0].startsWith(QStringLiteral("DELETE FROM \"public\".\"items\" WHERE \"id\" = 10")),
                 qPrintable(rollback.rollbackStatements[0]));
        QVERIFY2(rollback.rollbackStatements[1].startsWith(QStringLiteral("INSERT INTO \"public\".\"items\"")),
                 qPrintable(rollback.rollbackStatements[1]));
        QVERIFY2(rollback.rollbackStatements[1].contains(QStringLiteral("'OldTarget'")),
                 qPrintable(rollback.rollbackStatements[1]));
        QVERIFY2(rollback.rollbackStatements[2].contains(QStringLiteral("SET \"title\" = 'OldTitle' WHERE \"id\" = 30")),
                 qPrintable(rollback.rollbackStatements[2]));

        QVERIFY(!rollback.preChangeBackupStatements.isEmpty());
        QVERIFY(rollback.preChangeBackupStatements.first().contains(QStringLiteral("items_bak_prechange")));
        QVERIFY(!rollback.riskWarnings.isEmpty());
        QVERIFY(rollback.rollbackScript.contains(QStringLiteral("阶段 1")));
        QVERIFY(rollback.rollbackScript.contains(QStringLiteral("阶段 2")));

        DataComparePane::ChangeReviewReportInput reportIn;
        reportIn.sourceLabel = QStringLiteral("StagingPG");
        reportIn.targetLabel = QStringLiteral("ProdPG");
        reportIn.sourceTableLabel = QStringLiteral("staging.items");
        reportIn.targetTableLabel = QStringLiteral("public.items");
        reportIn.sourceDriver = quesail::DatabaseKind::PostgreSQL;
        reportIn.targetDriver = quesail::DatabaseKind::PostgreSQL;
        reportIn.targetEnvironment = quesail::ConnectionEnvironment::Production;
        reportIn.keyColumns = res.keyColumns;
        reportIn.totalRows = res.diffs.size();
        reportIn.onlyInSourceCount = res.onlyInSourceCount;
        reportIn.onlyInTargetCount = res.onlyInTargetCount;
        reportIn.differentCount = res.differentCount;
        reportIn.selectedRowsCount = selected.size();
        reportIn.forwardStatements = forward;
        reportIn.rollbackPlan = rollback;
        reportIn.generatedAtIso = QStringLiteral("2026-12-16T12:00:00Z");

        const QString md = DataComparePane::formatChangeReviewMarkdown(reportIn);
        QVERIFY(md.contains(QStringLiteral("# 数据变更审查报告")));
        QVERIFY(md.contains(QStringLiteral("items_bak_prechange")));
        QVERIFY(md.contains(QStringLiteral("'OldTitle'")));

        const QString html = DataComparePane::formatChangeReviewHtml(reportIn);
        QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
        QVERIFY(html.contains(QStringLiteral("数据变更审查报告")));
        QVERIFY(html.contains(QStringLiteral("items_bak_prechange")));
    }

    void comparePaneRollbackUiSmoke() {
        QVector<quesail::ConnectionProfile> profiles;
        SchemaComparePane schemaPane(&profiles, {});
        auto *scCopyRb = schemaPane.findChild<QToolButton *>(QStringLiteral("copySchemaRollbackSql"));
        auto *scExportRb = schemaPane.findChild<QToolButton *>(QStringLiteral("exportSchemaRollbackSql"));
        auto *scReport = schemaPane.findChild<QToolButton *>(QStringLiteral("exportSchemaChangeReport"));
        auto *scPreviewRb = schemaPane.findChild<QPlainTextEdit *>(QStringLiteral("schemaRollbackSqlPreview"));
        QVERIFY(scCopyRb != nullptr);
        QVERIFY(scExportRb != nullptr);
        QVERIFY(scReport != nullptr);
        QVERIFY(scPreviewRb != nullptr);
        QVERIFY(!scCopyRb->isEnabled());
        QVERIFY(!scExportRb->isEnabled());
        QVERIFY(!scReport->isEnabled());

        DataComparePane dataPane(&profiles, {});
        auto *dcCopyRb = dataPane.findChild<QToolButton *>(QStringLiteral("copyDataRollbackSql"));
        auto *dcExportRb = dataPane.findChild<QToolButton *>(QStringLiteral("exportDataRollbackSql"));
        auto *dcReport = dataPane.findChild<QToolButton *>(QStringLiteral("exportDataChangeReport"));
        auto *dcPreviewRb = dataPane.findChild<QPlainTextEdit *>(QStringLiteral("dataRollbackSqlPreview"));
        QVERIFY(dcCopyRb != nullptr);
        QVERIFY(dcExportRb != nullptr);
        QVERIFY(dcReport != nullptr);
        QVERIFY(dcPreviewRb != nullptr);
        QVERIFY(!dcCopyRb->isEnabled());
        QVERIFY(!dcExportRb->isEnabled());
        QVERIFY(!dcReport->isEnabled());
    }

    void damengSameEngineMigrationFixes() {
        quesail::ConnectionProfile dmSrc;
        dmSrc.driver = quesail::DatabaseKind::Dameng;
        dmSrc.database = QStringLiteral("SYSDBA");
        quesail::ConnectionProfile dmDst = dmSrc;

        // 1. Root Cause 1: Dameng system-generated CONS134218xxx constraint names must be omitted
        //    on PK, CHECK, FK, and UNIQUE, while user-named constraints keep their explicit name.
        auto makeTablePlan = [&](const QString &name, const QStringList &colNames,
                                 const QString &pkName = {},
                                 const QVector<quesail::TableObject> &objs = {}) {
            quesail::MigrationObjectPlan p;
            p.kind = quesail::MigrationObjectKind::Table;
            p.schema = QStringLiteral("testaaa");
            p.name = name;
            p.targetName = name;
            p.objectKey = QStringLiteral("table:testaaa:") + name;
            p.selected = true;
            p.tablePlan.sourceTable.kind = QStringLiteral("table");
            p.tablePlan.sourceTable.schema = QStringLiteral("testaaa");
            p.tablePlan.sourceTable.name = p.tablePlan.sourceTable.object = name;
            p.tablePlan.targetTable = p.tablePlan.sourceTable;
            p.tablePlan.targetTable.schema = QStringLiteral("testaaa_migrated");
            p.tablePlan.targetDefinition.node = p.tablePlan.targetTable;
            p.tablePlan.targetDefinition.primaryKeyName = pkName;
            for (int i = 0; i < colNames.size(); ++i) {
                quesail::TableColumn c;
                c.name = c.originalName = colNames[i];
                c.type = (i == 0) ? QStringLiteral("NUMBER(10,0)") : QStringLiteral("VARCHAR2(30)");
                c.nullable = (i != 0);
                c.primaryKey = (i == 0) ? 1 : 0;
                p.tablePlan.targetDefinition.columns.push_back(c);

                quesail::ColumnTypeMapping cm;
                cm.columnName = cm.targetColumnName = colNames[i];
                cm.sourceType = cm.targetType = c.type;
                cm.nullable = c.nullable;
                cm.primaryKey = c.primaryKey;
                p.tablePlan.columnMappings.push_back(cm);
            }
            p.tablePlan.targetDefinition.objects = objs;
            return p;
        };

        quesail::TableObject sysCheck;
        sysCheck.kind = quesail::TableObjectKind::Check;
        sysCheck.name = sysCheck.originalName = QStringLiteral("CONS134218985");
        sysCheck.expression = QStringLiteral("SALARY > 0");

        quesail::TableObject sysFk;
        sysFk.kind = quesail::TableObjectKind::ForeignKey;
        sysFk.name = sysFk.originalName = QStringLiteral("CONS134218984");
        sysFk.columns = {QStringLiteral("DEPT_ID")};
        sysFk.referenceSchema = QStringLiteral("testaaa");
        sysFk.referenceTable = QStringLiteral("DEPT");
        sysFk.referenceColumns = {QStringLiteral("DEPT_ID")};

        quesail::TableObject sysUnique;
        sysUnique.kind = quesail::TableObjectKind::Index;
        sysUnique.unique = true;
        sysUnique.constraint = true;
        sysUnique.name = sysUnique.originalName = QStringLiteral("CONS134218990");
        sysUnique.columns = {QStringLiteral("NAME")};

        quesail::TableObject namedFk;
        namedFk.kind = quesail::TableObjectKind::ForeignKey;
        namedFk.name = namedFk.originalName = QStringLiteral("FK_ORDERS_CUSTOMERS");
        namedFk.columns = {QStringLiteral("CUSTOMER_ID")};
        namedFk.referenceSchema = QStringLiteral("testaaa");
        namedFk.referenceTable = QStringLiteral("CUSTOMERS");
        namedFk.referenceColumns = {QStringLiteral("CUSTOMER_ID")};

        quesail::TableDefinition aaaDef = makeTablePlan(
            QStringLiteral("AAA"), {QStringLiteral("ID"), QStringLiteral("NAME"), QStringLiteral("DEPT_ID"), QStringLiteral("SALARY")},
            QStringLiteral("CONS134218976"), {sysCheck, sysFk, sysUnique, namedFk}).tablePlan.targetDefinition;
        aaaDef.columns[3].name = aaaDef.columns[3].originalName = QStringLiteral("SALARY");
        const quesail::TableSplitDdl split = quesail::buildSplitTableDdl(dmDst, aaaDef);
        QCOMPARE(split.primaryKeySql,
                 QStringLiteral("ALTER TABLE \"testaaa_migrated\".\"AAA\" ADD PRIMARY KEY (\"ID\")"));
        QVERIFY(!split.primaryKeySql.contains(QStringLiteral("CONS134218976")));
        QVERIFY(!split.constraintSqls.isEmpty());
        bool sawCheck = false;
        bool sawUnique = false;
        for (const QString &sql : split.constraintSqls) {
            QVERIFY(!sql.contains(QStringLiteral("CONS134218985")));
            QVERIFY(!sql.contains(QStringLiteral("CONS134218990")));
            if (sql.contains(QStringLiteral("ADD CHECK")))
                sawCheck = true;
            if (sql.contains(QStringLiteral("ADD UNIQUE")))
                sawUnique = true;
        }
        QVERIFY(sawCheck);
        QVERIFY(sawUnique);
        QVERIFY(split.foreignKeySqls.size() >= 2);
        bool sawSysFk = false;
        bool sawNamedFk = false;
        for (const QString &sql : split.foreignKeySqls) {
            if (sql.contains(QStringLiteral("CONS134218984")))
                QFAIL("Dameng system-generated FK constraint name CONS134218984 must be omitted");
            if (sql.contains(QStringLiteral("ADD FOREIGN KEY")))
                sawSysFk = true;
            if (sql.contains(QStringLiteral("ADD CONSTRAINT \"FK_ORDERS_CUSTOMERS\" FOREIGN KEY")))
                sawNamedFk = true;
        }
        QVERIFY(sawSysFk);
        QVERIFY(sawNamedFk);

        // 2. Root Cause 2: Case-sensitive sibling tables (ORDERS/orders & CUSTOMERS/customers)
        //    must keep exact FK column/table casing even when caseSensitiveMatching = false.
        quesail::TableObject upperFk;
        upperFk.kind = quesail::TableObjectKind::ForeignKey;
        upperFk.name = upperFk.originalName = QStringLiteral("FK_ORDERS_CUSTOMERS");
        upperFk.columns = {QStringLiteral("CUSTOMER_ID")};
        upperFk.referenceSchema = QStringLiteral("testaaa");
        upperFk.referenceTable = QStringLiteral("CUSTOMERS");
        upperFk.referenceColumns = {QStringLiteral("CUSTOMER_ID")};

        quesail::TableObject lowerFk;
        lowerFk.kind = quesail::TableObjectKind::ForeignKey;
        lowerFk.name = lowerFk.originalName = QStringLiteral("fk_orders_customers");
        lowerFk.columns = {QStringLiteral("customer_id")};
        lowerFk.referenceSchema = QStringLiteral("testaaa");
        lowerFk.referenceTable = QStringLiteral("customers");
        lowerFk.referenceColumns = {QStringLiteral("customer_id")};

        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas = {QStringLiteral("testaaa")};
        plan.targetSchema = QStringLiteral("testaaa_migrated");
        plan.objects.push_back(makeTablePlan(QStringLiteral("CUSTOMERS"), {QStringLiteral("CUSTOMER_ID")}, QStringLiteral("CONS134218970")));
        plan.objects.push_back(makeTablePlan(QStringLiteral("customers"), {QStringLiteral("customer_id")}, QStringLiteral("CONS134218971")));
        plan.objects.push_back(makeTablePlan(QStringLiteral("ORDERS"), {QStringLiteral("ORDER_ID"), QStringLiteral("CUSTOMER_ID")}, QStringLiteral("CONS134218972"), {upperFk}));
        plan.objects.push_back(makeTablePlan(QStringLiteral("orders"), {QStringLiteral("order_id"), QStringLiteral("customer_id")}, QStringLiteral("CONS134218973"), {lowerFk}));

        // 3. Root Cause 3 & 4: Unqualified view/trigger headers must get target schema qualifier,
        //    leading comments must not cause duplicate CREATE OR REPLACE, and already-qualified headers
        //    must rewrite cleanly without double-qualification.
        auto makeNonTable = [](quesail::MigrationObjectKind kind, const QString &name, const QString &ddl) {
            quesail::MigrationObjectPlan p;
            p.kind = kind;
            p.schema = QStringLiteral("testaaa");
            p.name = name;
            p.targetName = name;
            p.objectKey = QStringLiteral("obj:testaaa:") + name;
            p.sourceDdl = ddl;
            p.convertedDdl = ddl;
            p.selected = true;
            return p;
        };

        const QString unqualView = QStringLiteral("CREATE OR REPLACE  VIEW object_name AS\nSELECT  ID, NAME, AGE\nFROM AAA");
        const QString commentView = QStringLiteral(
            "-- ------------------------------------------------------------\n"
            "-- 12. 视图\n"
            "-- ------------------------------------------------------------\n"
            "CREATE OR REPLACE VIEW v_test_emp_dept AS\n"
            "SELECT * FROM t_test_emp");
        const QString commentTrigger = QStringLiteral(
            "-- ------------------------------------------------------------\n"
            "-- 6. 触发器\n"
            "-- ------------------------------------------------------------\n"
            "CREATE OR REPLACE TRIGGER TRG_SALARY_AUDIT\n"
            "AFTER UPDATE OF salary ON employees\n"
            "FOR EACH ROW\n"
            "BEGIN NULL; END;");
        const QString qualView = QStringLiteral("CREATE OR REPLACE VIEW \"testaaa\".\"ALREADY_QUAL\" AS SELECT 1");

        plan.objects.push_back(makeNonTable(quesail::MigrationObjectKind::View, QStringLiteral("OBJECT_NAME"), unqualView));
        plan.objects.push_back(makeNonTable(quesail::MigrationObjectKind::View, QStringLiteral("V_TEST_EMP_DEPT"), commentView));
        plan.objects.push_back(makeNonTable(quesail::MigrationObjectKind::Trigger, QStringLiteral("TRG_SALARY_AUDIT"), commentTrigger));
        plan.objects.push_back(makeNonTable(quesail::MigrationObjectKind::View, QStringLiteral("ALREADY_QUAL"), qualView));

        quesail::applyIdentifierCaseAndSchemaPolicy(
            dmSrc, dmDst, plan, quesail::IdentifierCasePolicy::Preserve, false);

        const auto findObj = [&](const QString &name) -> const quesail::MigrationObjectPlan * {
            for (const auto &o : plan.objects) {
                if (o.name == name)
                    return &o;
            }
            return nullptr;
        };

        const auto *upperOrders = findObj(QStringLiteral("ORDERS"));
        const auto *lowerOrders = findObj(QStringLiteral("orders"));
        QVERIFY(upperOrders != nullptr && lowerOrders != nullptr);
        QVERIFY(!upperOrders->subObjects.isEmpty());
        QVERIFY(!lowerOrders->subObjects.isEmpty());
        QVERIFY2(upperOrders->subObjects.first().convertedDdl.contains(
                     QStringLiteral("FOREIGN KEY (\"CUSTOMER_ID\") REFERENCES \"testaaa_migrated\".\"CUSTOMERS\" (\"CUSTOMER_ID\")")),
                 qPrintable(upperOrders->subObjects.first().convertedDdl));
        QVERIFY2(lowerOrders->subObjects.first().convertedDdl.contains(
                     QStringLiteral("FOREIGN KEY (\"customer_id\") REFERENCES \"testaaa_migrated\".\"customers\" (\"customer_id\")")),
                 qPrintable(lowerOrders->subObjects.first().convertedDdl));

        const auto *objNameView = findObj(QStringLiteral("OBJECT_NAME"));
        const auto *cmtView = findObj(QStringLiteral("V_TEST_EMP_DEPT"));
        const auto *cmtTrig = findObj(QStringLiteral("TRG_SALARY_AUDIT"));
        const auto *alreadyQual = findObj(QStringLiteral("ALREADY_QUAL"));
        QVERIFY(objNameView && cmtView && cmtTrig && alreadyQual);
        QVERIFY2(objNameView->convertedDdl.contains(QStringLiteral("VIEW \"testaaa_migrated\".object_name AS")),
                 qPrintable(objNameView->convertedDdl));
        QVERIFY2(cmtView->convertedDdl.startsWith(QStringLiteral("-- ")),
                 qPrintable(cmtView->convertedDdl));
        QVERIFY2(cmtView->convertedDdl.contains(QStringLiteral("VIEW \"testaaa_migrated\".v_test_emp_dept AS")),
                 qPrintable(cmtView->convertedDdl));
        QCOMPARE(cmtView->convertedDdl.count(QStringLiteral("CREATE OR REPLACE"), Qt::CaseInsensitive), 1);
        QVERIFY2(cmtTrig->convertedDdl.startsWith(QStringLiteral("-- ")),
                 qPrintable(cmtTrig->convertedDdl));
        QVERIFY2(cmtTrig->convertedDdl.contains(QStringLiteral("TRIGGER \"testaaa_migrated\".TRG_SALARY_AUDIT")),
                 qPrintable(cmtTrig->convertedDdl));
        QCOMPARE(cmtTrig->convertedDdl.count(QStringLiteral("CREATE OR REPLACE"), Qt::CaseInsensitive), 1);
        QVERIFY2(alreadyQual->convertedDdl.contains(QStringLiteral("\"testaaa_migrated\".\"ALREADY_QUAL\"")),
                 qPrintable(alreadyQual->convertedDdl));
        QVERIFY(!alreadyQual->convertedDdl.contains(QStringLiteral("\"testaaa_migrated\".\"testaaa_migrated\"")));

        const QString prefixedView = quesail::ensureCreateDdlPrefix(
            commentView, QStringLiteral("CREATE OR REPLACE VIEW \"testaaa_migrated\".\"V_TEST_EMP_DEPT\" AS\n"));
        const QString prefixedTrig = quesail::ensureCreateDdlPrefix(commentTrigger);
        QCOMPARE(prefixedView.count(QStringLiteral("CREATE OR REPLACE"), Qt::CaseInsensitive), 1);
        QCOMPARE(prefixedTrig.count(QStringLiteral("CREATE OR REPLACE"), Qt::CaseInsensitive), 1);

        // 4. Dameng error classification (text fallback)
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("第3 行附近出现错误:\n无效的表或视图名[AAA]")),
                 quesail::MigrationErrorCategory::MissingDependency);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("第1 行附近出现错误:\n无效的约束名[CONS134218976]")),
                 quesail::MigrationErrorCategory::Syntax);
    }

    void migrationArchitecturalPillars() {
        using K = quesail::DatabaseKind;

        // Pillar 1: cross-engine systemGenerated constraint detection + JSON round-trip + DDL omission
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::Dameng, QStringLiteral("CONS134218976")));
        QVERIFY(!quesail::isSystemGeneratedConstraintName(K::Dameng, QStringLiteral("CONS123")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::Oracle, QStringLiteral("SYS_C0012345")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::SQLServer, QStringLiteral("PK__Orders__3214EC07A1B2C3D4")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::SQLServer, QStringLiteral("FK__Orders__Cust__4D94879B")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::Db2, QStringLiteral("SQL260101123456780")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::Firebird, QStringLiteral("INTEG_42")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::H2, QStringLiteral("CONSTRAINT_4A")));
        QVERIFY(quesail::isSystemGeneratedConstraintName(K::HsqlDb, QStringLiteral("SYS_PK_10092")));
        QVERIFY(!quesail::isSystemGeneratedConstraintName(K::Dameng, QStringLiteral("FK_ORDERS_CUSTOMERS")));
        QVERIFY(!quesail::isSystemGeneratedConstraintName(K::Oracle, QStringLiteral("PK_USERS")));
        QVERIFY(!quesail::isSystemGeneratedConstraintName(K::SQLServer, QStringLiteral("PK_Orders")));

        quesail::TableDefinition customSysDef;
        customSysDef.node.kind = QStringLiteral("table");
        customSysDef.node.schema = QStringLiteral("dbo");
        customSysDef.node.name = customSysDef.node.object = QStringLiteral("orders");
        customSysDef.primaryKeyName = QStringLiteral("arbitrary_pk_name");
        customSysDef.primaryKeySystemGenerated = true;
        quesail::TableColumn idCol;
        idCol.name = idCol.originalName = QStringLiteral("id");
        idCol.type = QStringLiteral("INT");
        idCol.primaryKey = 1;
        idCol.nullable = false;
        customSysDef.columns.push_back(idCol);
        quesail::TableObject sysChk;
        sysChk.kind = quesail::TableObjectKind::Check;
        sysChk.name = sysChk.originalName = QStringLiteral("arbitrary_chk_name");
        sysChk.expression = QStringLiteral("id > 0");
        sysChk.systemGenerated = true;
        customSysDef.objects.push_back(sysChk);

        const quesail::TableDefinition roundTripped =
            quesail::tableDefinitionFromJson(quesail::tableDefinitionJson(customSysDef));
        QVERIFY(roundTripped.primaryKeySystemGenerated);
        QCOMPARE(roundTripped.objects.size(), 1);
        QVERIFY(roundTripped.objects.first().systemGenerated);

        quesail::ConnectionProfile pgProf;
        pgProf.driver = K::PostgreSQL;
        pgProf.database = QStringLiteral("app");
        quesail::TableDefinition pgTarget = roundTripped;
        pgTarget.node.schema = QStringLiteral("public");
        pgTarget.node.name = pgTarget.node.object = QStringLiteral("orders");
        const quesail::TableSplitDdl pgSplit = quesail::buildSplitTableDdl(pgProf, pgTarget);
        QCOMPARE(pgSplit.primaryKeySql,
                 QStringLiteral("ALTER TABLE \"public\".\"orders\" ADD PRIMARY KEY (\"id\")"));
        QVERIFY(!pgSplit.primaryKeySql.contains(QStringLiteral("arbitrary_pk_name")));
        QVERIFY(!pgSplit.constraintSqls.isEmpty());
        QVERIFY(!pgSplit.constraintSqls.first().contains(QStringLiteral("arbitrary_chk_name")));
        QVERIFY(pgSplit.constraintSqls.first().contains(QStringLiteral("ADD CHECK")));

        // Pillar 2: formatSessionSchemaSwitchSql + exportFailedObjectsSql session context header
        QCOMPARE(quesail::formatSessionSchemaSwitchSql(K::Dameng, QStringLiteral("testaaa_migrated")),
                 QStringLiteral("SET SCHEMA \"testaaa_migrated\""));
        QCOMPARE(quesail::formatSessionSchemaSwitchSql(K::Oracle, QStringLiteral("TARGET")),
                 QStringLiteral("ALTER SESSION SET CURRENT_SCHEMA = \"TARGET\""));
        QCOMPARE(quesail::formatSessionSchemaSwitchSql(K::PostgreSQL, QStringLiteral("target")),
                 QStringLiteral("SET search_path TO \"target\""));
        QCOMPARE(quesail::formatSessionSchemaSwitchSql(K::MySQL, QStringLiteral("target")),
                 QStringLiteral("USE `target`"));
        QCOMPARE(quesail::formatSessionSchemaSwitchSql(K::Db2, QStringLiteral("TARGET")),
                 QStringLiteral("SET SCHEMA \"TARGET\""));
        QVERIFY(quesail::formatSessionSchemaSwitchSql(K::SQLite, QStringLiteral("main")).isEmpty());

        quesail::MigrationTaskPlan expPlan;
        expPlan.targetSchema = QStringLiteral("testaaa_migrated");
        quesail::FailedObjectExportContext expCtx;
        expCtx.sourceDriver = K::Dameng;
        expCtx.targetDriver = K::Dameng;
        quesail::MigrationErrorRecord errRec;
        errRec.objectKey = QStringLiteral("view:testaaa:OBJECT_NAME");
        errRec.schema = QStringLiteral("testaaa");
        errRec.objectName = QStringLiteral("OBJECT_NAME");
        errRec.kind = quesail::MigrationObjectKind::View;
        errRec.rawMessage = QStringLiteral("[-2106] Invalid table or view name");
        const QString exportedDm = quesail::exportFailedObjectsSql(expPlan, {errRec}, {}, expCtx);
        QVERIFY2(exportedDm.contains(QStringLiteral("SET SCHEMA \"testaaa_migrated\";")),
                 qPrintable(exportedDm));

        expCtx.sourceDriver = K::Oracle;
        expCtx.targetDriver = K::Oracle;
        expPlan.targetSchema = QStringLiteral("TARGET_ORA");
        const QString exportedOra = quesail::exportFailedObjectsSql(expPlan, {errRec}, {}, expCtx);
        QVERIFY2(exportedOra.contains(QStringLiteral("ALTER SESSION SET CURRENT_SCHEMA = \"TARGET_ORA\";")),
                 qPrintable(exportedOra));

        // Pillar 3: lexical body-reference rewriting (cross-schema, sequences, CTE exclusion, case folding, rename)
        quesail::ConnectionProfile dmProf;
        dmProf.driver = K::Dameng;
        dmProf.database = QStringLiteral("SYSDBA");
        auto makeRel = [](quesail::MigrationObjectKind kind, const QString &name, const QString &ddl = {}) {
            quesail::MigrationObjectPlan p;
            p.kind = kind;
            p.schema = QStringLiteral("testaaa");
            p.name = p.targetName = name;
            p.objectKey = QStringLiteral("obj:") + name;
            p.sourceDdl = p.convertedDdl = ddl;
            p.selected = true;
            return p;
        };

        quesail::MigrationTaskPlan bodyPlan;
        bodyPlan.sourceSchemas = {QStringLiteral("testaaa")};
        bodyPlan.targetSchema = QStringLiteral("testaaa_migrated");
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("AAA")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("T_TEST_EMP")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("T_TEST_DEPT")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("EMPLOYEES")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("SALARY_AUDIT_LOG")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("ORDERS")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("orders")));
        bodyPlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Sequence, QStringLiteral("SEQ_SALARY_AUDIT")));
        bodyPlan.objects.push_back(makeRel(
            quesail::MigrationObjectKind::View, QStringLiteral("OBJECT_NAME"),
            QStringLiteral("CREATE OR REPLACE VIEW object_name AS\nSELECT ID FROM AAA")));
        bodyPlan.objects.push_back(makeRel(
            quesail::MigrationObjectKind::View, QStringLiteral("V_EMP_DEPT"),
            QStringLiteral("-- leading comment\nCREATE OR REPLACE VIEW v_emp_dept AS\n"
                           "WITH tmp AS (SELECT * FROM AAA)\n"
                           "SELECT * FROM tmp JOIN t_test_emp e ON e.id = tmp.id JOIN t_test_dept d ON d.id = e.dept_id")));
        bodyPlan.objects.push_back(makeRel(
            quesail::MigrationObjectKind::Trigger, QStringLiteral("TRG_SALARY_AUDIT"),
            QStringLiteral("-- trigger comment\nCREATE OR REPLACE TRIGGER TRG_SALARY_AUDIT\n"
                           "AFTER UPDATE OF salary ON employees\nFOR EACH ROW\nBEGIN\n"
                           "INSERT INTO salary_audit_log VALUES (seq_salary_audit.NEXTVAL);\nEND;")));
        bodyPlan.objects.push_back(makeRel(
            quesail::MigrationObjectKind::View, QStringLiteral("V_CASE_UNQUOTED"),
            QStringLiteral("CREATE OR REPLACE VIEW v_case_unquoted AS SELECT * FROM orders")));
        bodyPlan.objects.push_back(makeRel(
            quesail::MigrationObjectKind::View, QStringLiteral("V_CASE_QUOTED"),
            QStringLiteral("CREATE OR REPLACE VIEW v_case_quoted AS SELECT * FROM \"orders\"")));

        QVERIFY(quesail::migration_detail::planHasCaseCollidingObjects(bodyPlan));
        quesail::applyIdentifierCaseAndSchemaPolicy(
            dmProf, dmProf, bodyPlan, quesail::IdentifierCasePolicy::Preserve, false);

        auto getDdl = [&](const QString &name) -> QString {
            for (const auto &o : bodyPlan.objects) {
                if (o.name == name) return o.convertedDdl;
            }
            return {};
        };
        QVERIFY2(getDdl(QStringLiteral("OBJECT_NAME")).contains(QStringLiteral("FROM \"testaaa_migrated\".\"AAA\"")),
                 qPrintable(getDdl(QStringLiteral("OBJECT_NAME"))));
        const QString vEmpDept = getDdl(QStringLiteral("V_EMP_DEPT"));
        QVERIFY2(vEmpDept.contains(QStringLiteral("FROM \"testaaa_migrated\".\"AAA\"")), qPrintable(vEmpDept));
        QVERIFY2(vEmpDept.contains(QStringLiteral("FROM tmp ")), qPrintable(vEmpDept));
        QVERIFY2(!vEmpDept.contains(QStringLiteral("\"testaaa_migrated\".\"tmp\"")), qPrintable(vEmpDept));
        QVERIFY2(vEmpDept.contains(QStringLiteral("JOIN \"testaaa_migrated\".\"T_TEST_EMP\"")), qPrintable(vEmpDept));
        QVERIFY2(vEmpDept.contains(QStringLiteral("JOIN \"testaaa_migrated\".\"T_TEST_DEPT\"")), qPrintable(vEmpDept));
        const QString trg = getDdl(QStringLiteral("TRG_SALARY_AUDIT"));
        QVERIFY2(trg.contains(QStringLiteral("ON \"testaaa_migrated\".\"EMPLOYEES\"")), qPrintable(trg));
        QVERIFY2(trg.contains(QStringLiteral("INTO \"testaaa_migrated\".\"SALARY_AUDIT_LOG\"")), qPrintable(trg));
        QVERIFY2(trg.contains(QStringLiteral("\"testaaa_migrated\".\"SEQ_SALARY_AUDIT\".NEXTVAL")), qPrintable(trg));
        // Unquoted `orders` in Dameng folds to UPPER -> ORDERS; quoted `"orders"` stays lowercase -> orders
        QVERIFY2(getDdl(QStringLiteral("V_CASE_UNQUOTED")).contains(QStringLiteral("FROM \"testaaa_migrated\".\"ORDERS\"")),
                 qPrintable(getDdl(QStringLiteral("V_CASE_UNQUOTED"))));
        QVERIFY2(getDdl(QStringLiteral("V_CASE_QUOTED")).contains(QStringLiteral("FROM \"testaaa_migrated\".\"orders\"")),
                 qPrintable(getDdl(QStringLiteral("V_CASE_QUOTED"))));

        // Rename policy rewrites referenced table names in view body
        quesail::MigrationTaskPlan renamePlan;
        renamePlan.sourceSchemas = {QStringLiteral("testaaa")};
        renamePlan.targetSchema = QStringLiteral("testaaa_migrated");
        renamePlan.objectConflict = quesail::ObjectConflictPolicy::Rename;
        renamePlan.objects.push_back(makeRel(quesail::MigrationObjectKind::Table, QStringLiteral("AAA")));
        renamePlan.objects.push_back(makeRel(
            quesail::MigrationObjectKind::View, QStringLiteral("V_RENAMED"),
            QStringLiteral("CREATE OR REPLACE VIEW V_RENAMED AS SELECT * FROM AAA")));
        QVERIFY(!quesail::migration_detail::planHasCaseCollidingObjects(renamePlan));
        quesail::applyIdentifierCaseAndSchemaPolicy(
            dmProf, dmProf, renamePlan, quesail::IdentifierCasePolicy::Preserve, false);
        QVERIFY2(renamePlan.objects[1].convertedDdl.contains(QStringLiteral("FROM \"testaaa_migrated\".\"AAA_migrated\"")),
                 qPrintable(renamePlan.objects[1].convertedDdl));

        // Pillar 4: comment-safe sqlStartsWithKeyword + error-code-first Dameng classification
        QVERIFY(quesail::sqlStartsWithKeyword(QStringLiteral("/* c */ -- l\nCREATE VIEW v AS SELECT 1"), QLatin1String("CREATE")));
        QVERIFY(quesail::sqlStartsWithKeyword(QStringLiteral("-- header\nALTER VIEW v AS SELECT 1"), QLatin1String("ALTER")));
        QVERIFY(!quesail::sqlStartsWithKeyword(QStringLiteral("SELECT 1"), QLatin1String("CREATE")));

        QCOMPARE(quesail::extractMigrationErrorCode(QStringLiteral("Error [-2106]: object missing")), QStringLiteral("-2106"));
        QCOMPARE(quesail::extractMigrationErrorCode(QStringLiteral("DM -2206 bad constraint")), QStringLiteral("-2206"));
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-2106] Invalid object")), quesail::MigrationErrorCategory::MissingDependency);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-2111] Invalid col")), quesail::MigrationErrorCategory::MissingDependency);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-2206] Bad name")), quesail::MigrationErrorCategory::Syntax);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-2007] Parse fail")), quesail::MigrationErrorCategory::Syntax);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-5504] Denied")), quesail::MigrationErrorCategory::Permission);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-6602] Dup")), quesail::MigrationErrorCategory::UniqueOrPkConflict);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-6407] Timeout")), quesail::MigrationErrorCategory::Timeout);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-6108] Bad type")), quesail::MigrationErrorCategory::DataTypeIncompatible);
        QCOMPARE(quesail::classifyMigrationError(QStringLiteral("[-6169] Encoding")), quesail::MigrationErrorCategory::Charset);
    }
};

QTEST_MAIN(MigrationCompareRollbackTest)
#include "migration_compare_rollback_test.moc"
