#include "data_compare_pane.hpp"
#include "data_transfer_internal.hpp"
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
#include "migration_procedural_lower_checks.hpp"
#include "migration_sequence_emulation_checks.hpp"
#include "migration_step3_semantic_checks.hpp"
#include "migration_realworld_dm_mysql_checks.hpp"

#include <QComboBox>
#include <QPlainTextEdit>
#include <QSizePolicy>
#include <QTemporaryDir>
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

    void desktopDataTransferLayoutIconsAndAutoDiscoverSchemas() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto makeSqlite = [&](const QString &id, const QString &name, const QString &fileName) {
            const QString dbPath = dir.filePath(fileName);
            QFile file(dbPath);
            if (!file.exists()) {
                (void)file.open(QIODevice::WriteOnly);
                file.close();
            }
            quesail::ConnectionProfile p;
            p.id = id;
            p.name = name;
            p.driver = quesail::DatabaseKind::SQLite;
            p.database = dbPath;
            p.credentialSource = quesail::CredentialSource::Passwordless;
            return p;
        };

        const QString longSrcName = QStringLiteral("source-sqlite-connection-with-very-long-display-name-for-elision-verification-0123456789");
        const auto src1 = makeSqlite(QStringLiteral("dt-ui-src1"), longSrcName, QStringLiteral("src1.sqlite"));
        const auto src2 = makeSqlite(QStringLiteral("dt-ui-src2"), QStringLiteral("Secondary SQLite Source"), QStringLiteral("src2.sqlite"));
        const auto dst = makeSqlite(QStringLiteral("dt-ui-dst"), QStringLiteral("Target SQLite"), QStringLiteral("dst.sqlite"));

        auto initDb = [](const quesail::ConnectionProfile &p, const QString &tableName) {
            auto db = quesail::connectDatabase(p);
            QVERIFY(db != nullptr);
            const auto res = db->executeDefinition(
                QStringLiteral("CREATE TABLE %1(id INTEGER PRIMARY KEY, val TEXT)").arg(tableName),
                {1000, 16 * 1024 * 1024, 1048576},
                quesail::cancellation());
            QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        };
        initDb(src1, QStringLiteral("alpha_tbl"));
        initDb(src2, QStringLiteral("beta_tbl"));
        initDb(dst, QStringLiteral("gamma_tbl"));

        quesail::ConnectionProfile sshProf;
        sshProf.id = QStringLiteral("dt-ui-ssh");
        sshProf.name = QStringLiteral("SSH Bastion");
        sshProf.driver = quesail::DatabaseKind::Ssh;

        QVector<quesail::ConnectionProfile> profiles = {src1, src2, dst, sshProf};
        auto auth = [&profiles](const QString &id) -> std::optional<quesail::ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id) return p;
            }
            return std::nullopt;
        };

        // Dialog connection combo helper adds database-type icons and skips non-database profiles.
        quesail::ui::Select dlgSrc;
        quesail::ui::Select dlgDst;
        quesail::desktop::data_transfer_detail::populateDialogConnectionSelect(&dlgSrc, &dlgDst, &profiles);
        QCOMPARE(dlgSrc.count(), 4); // "稍后选择" + 3 SQLite (SSH excluded)
        QCOMPARE(dlgDst.count(), 4);
        for (int i = 1; i < dlgSrc.count(); ++i)
            QVERIFY2(!dlgSrc.itemIcon(i).isNull(), qPrintable(dlgSrc.itemText(i)));
        for (int i = 1; i < dlgDst.count(); ++i)
            QVERIFY2(!dlgDst.itemIcon(i).isNull(), qPrintable(dlgDst.itemText(i)));

        DataTransferPane pane(&profiles, auth, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        // 1. Stepper buttons must NOT stretch horizontally.
        for (int i = 0; i < 5; ++i) {
            auto *btn = pane.findChild<QToolButton *>(QStringLiteral("transferStep%1").arg(i));
            QVERIFY2(btn != nullptr, qPrintable(QStringLiteral("transferStep%1").arg(i)));
            QCOMPARE(btn->sizePolicy().horizontalPolicy(), QSizePolicy::Fixed);
        }

        // 2. Connection, schema, task, and checkpoint selects must be fixed-width, elided, with tooltip sync.
        const QStringList fixedSelectNames = {
            QStringLiteral("transferSourceConnection"),
            QStringLiteral("transferTargetConnection"),
            QStringLiteral("transferSourceSchemaSelect"),
            QStringLiteral("transferTargetSchemaSelect"),
            QStringLiteral("transferTaskSelect"),
            QStringLiteral("transferCheckpointSelect"),
        };
        for (const QString &name : fixedSelectNames) {
            auto *sel = pane.findChild<QComboBox *>(name);
            QVERIFY2(sel != nullptr, qPrintable(name));
            QVERIFY2(sel->property("elideCurrentText").toBool(), qPrintable(name));
            QCOMPARE(sel->sizePolicy().horizontalPolicy(), QSizePolicy::Fixed);
            QCOMPARE(sel->minimumWidth(), sel->maximumWidth());
            QVERIFY2(sel->minimumWidth() > 0, qPrintable(name));
        }

        // Connection dropdown items carry database-type icons.
        auto *srcConn = pane.findChild<QComboBox *>(QStringLiteral("transferSourceConnection"));
        auto *dstConn = pane.findChild<QComboBox *>(QStringLiteral("transferTargetConnection"));
        QVERIFY(srcConn && dstConn);
        QVERIFY(srcConn->count() == 3);
        for (int i = 0; i < srcConn->count(); ++i)
            QVERIFY(!srcConn->itemIcon(i).isNull());
        QCOMPARE(srcConn->toolTip(), longSrcName);

        // 3. Opening/creating a task with source & target auto-discovers schemas without clicking "加载 Schema".
        QString createErr;
        const QString taskId = pane.createTaskWithTitle(
            QStringLiteral("Auto Discover UI Test"), src1.id, dst.id, &createErr);
        QVERIFY2(!taskId.isEmpty(), qPrintable(createErr));

        auto *srcSchema = pane.findChild<QComboBox *>(QStringLiteral("transferSourceSchemaSelect"));
        auto *dstSchema = pane.findChild<QComboBox *>(QStringLiteral("transferTargetSchemaSelect"));
        QVERIFY(srcSchema && dstSchema);
        QTRY_VERIFY_WITH_TIMEOUT(srcSchema->findData(QStringLiteral("main")) >= 0 && srcSchema->isEnabled(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(dstSchema->findData(QStringLiteral("main")) >= 0 && dstSchema->isEnabled(), 5000);
        QVERIFY(!srcSchema->toolTip().isEmpty());
        QVERIFY(!dstSchema->toolTip().isEmpty());

        // Switching source connection triggers silent auto-discovery without blocking UI.
        const int src2Idx = srcConn->findData(src2.id);
        QVERIFY(src2Idx >= 0);
        srcConn->setCurrentIndex(src2Idx);
        QCOMPARE(srcConn->toolTip(), QStringLiteral("Secondary SQLite Source"));
        QTRY_VERIFY_WITH_TIMEOUT(srcSchema->findData(QStringLiteral("main")) >= 0 && srcSchema->isEnabled(), 5000);
    }

    void desktopDataTransferMandatoryAssessmentGate() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        auto makeSqlite = [&](const QString &id, const QString &name, const QString &fileName, bool readOnly = false) {
            const QString dbPath = dir.filePath(fileName);
            QFile file(dbPath);
            if (!file.exists()) {
                (void)file.open(QIODevice::WriteOnly);
                file.close();
            }
            quesail::ConnectionProfile p;
            p.id = id;
            p.name = name;
            p.driver = quesail::DatabaseKind::SQLite;
            p.database = dbPath;
            p.credentialSource = quesail::CredentialSource::Passwordless;
            p.readOnly = readOnly;
            return p;
        };

        const auto src1 = makeSqlite(QStringLiteral("gate-src1"), QStringLiteral("Gate Src 1"), QStringLiteral("g_src1.sqlite"));
        const auto src2 = makeSqlite(QStringLiteral("gate-src2"), QStringLiteral("Gate Src 2"), QStringLiteral("g_src2.sqlite"));
        const auto dstOk = makeSqlite(QStringLiteral("gate-dst-ok"), QStringLiteral("Gate Dst RW"), QStringLiteral("g_dst_ok.sqlite"));
        const auto dstRo = makeSqlite(QStringLiteral("gate-dst-ro"), QStringLiteral("Gate Dst RO"), QStringLiteral("g_dst_ro.sqlite"), true);

        for (const auto &p : {src1, src2}) {
            auto db = quesail::connectDatabase(p);
            QVERIFY(db != nullptr);
            const auto r = db->executeDefinition(
                QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT)"),
                {1000, 16 * 1024 * 1024, 1048576}, quesail::cancellation());
            QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        }

        QVector<quesail::ConnectionProfile> profiles = {src1, src2, dstOk, dstRo};
        auto auth = [&profiles](const QString &id) -> std::optional<quesail::ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id) return p;
            }
            return std::nullopt;
        };

        DataTransferPane pane(&profiles, auth, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        QString createErr;
        QVERIFY2(!pane.createTaskWithTitle(QStringLiteral("Mandatory Gate Task"), src1.id, dstOk.id, &createErr).isEmpty(),
                 qPrintable(createErr));

        // 1. Skip button removed; Steps 2-5 locked before portrait + pre-checks.
        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("transferSkipAssess")) == nullptr);
        auto *preBadge = pane.findChild<QLabel *>(QStringLiteral("transferPreCheckStatusBadge"));
        QVERIFY(preBadge != nullptr);
        QCOMPARE(preBadge->text(), QStringLiteral("预检：未执行"));
        for (int i = 1; i < 5; ++i) {
            auto *btn = pane.findChild<QToolButton *>(QStringLiteral("transferStep%1").arg(i));
            QVERIFY(btn && !btn->isEnabled() && !btn->toolTip().isEmpty());
        }

        pane.setSourceSelection(src1.id, QStringLiteral("main"));
        pane.setTargetSelection(dstOk.id, QStringLiteral("main"));
        auto *portraitBtn = pane.findChild<QToolButton *>(QStringLiteral("transferCollectPortrait"));
        auto *preCheckBtn = pane.findChild<QToolButton *>(QStringLiteral("transferRunPreChecks"));
        auto *step1Btn = pane.findChild<QToolButton *>(QStringLiteral("transferStep1"));
        QVERIFY(portraitBtn && preCheckBtn && step1Btn);

        // 2. Portrait alone MUST NOT unlock Steps 2-5.
        portraitBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(preCheckBtn->isEnabled() &&
                                     step1Btn->toolTip().contains(QStringLiteral("执行迁移前检查")) &&
                                     !step1Btn->toolTip().contains(QStringLiteral("采集源库画像")),
                                 10000);
        QVERIFY(!step1Btn->isEnabled());

        // 3. Pre-checks on writable SQLite->SQLite unlock Steps 2-5.
        preCheckBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(step1Btn->isEnabled(), 10000);
        QVERIFY(preBadge->text().contains(QStringLiteral("已通过")) || preBadge->text().contains(QStringLiteral("警告")));

        // 4. Changing source connection invalidates portrait + pre-checks and re-locks Steps 2-5.
        auto *srcConn = pane.findChild<QComboBox *>(QStringLiteral("transferSourceConnection"));
        QVERIFY(srcConn != nullptr);
        srcConn->setCurrentIndex(srcConn->findData(src2.id));
        QCoreApplication::processEvents();
        QVERIFY(!step1Btn->isEnabled());
        QCOMPARE(preBadge->text(), QStringLiteral("预检：未执行"));

        // 5. Read-only target produces a Blocker and keeps Steps 2-5 locked.
        pane.setSourceSelection(src2.id, QStringLiteral("main"));
        pane.setTargetSelection(dstRo.id, QStringLiteral("main"));
        QTRY_VERIFY_WITH_TIMEOUT(portraitBtn->isEnabled(), 5000);
        portraitBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(preCheckBtn->isEnabled() &&
                                     step1Btn->toolTip().contains(QStringLiteral("执行迁移前检查")) &&
                                     !step1Btn->toolTip().contains(QStringLiteral("采集源库画像")),
                                 10000);
        preCheckBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(preBadge->text().contains(QStringLiteral("阻断")), 10000);
        QVERIFY(!step1Btn->isEnabled());
    }

    void desktopDataTransferPreviewToolbarGroupingAndOverflow() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DataTransferPane pane(nullptr, nullptr, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        auto *strip = dynamic_cast<quesail::ui::OverflowStrip *>(
            pane.findChild<QWidget *>(QStringLiteral("transferPreviewToolbarStrip")));
        QVERIFY(strip != nullptr);

        auto *aiMenuBtn = pane.findChild<QToolButton *>(QStringLiteral("transferPreviewAiToolsBtn"));
        auto *moreMenuBtn = pane.findChild<QToolButton *>(QStringLiteral("transferPreviewMoreToolsBtn"));
        QVERIFY(aiMenuBtn && aiMenuBtn->menu());
        QVERIFY(moreMenuBtn && moreMenuBtn->menu());

        // Primary controls remain directly on the strip.
        for (const QString &name : {QStringLiteral("transferSaveDdlEdit"),
                                    QStringLiteral("transferTestCompile"),
                                    QStringLiteral("transferToggleAiPanel")}) {
            auto *btn = pane.findChild<QToolButton *>(name);
            QVERIFY2(btn != nullptr && btn->parentWidget() == strip, qPrintable(name));
        }

        // Delegate buttons remain addressable by objectName and stay hidden.
        const QStringList aiDelegates = {
            QStringLiteral("transferAiSuggest"),
            QStringLiteral("transferAdversarialRefineBtn"),
            QStringLiteral("transferAiPreConvertBtn"),
        };
        const QStringList moreDelegates = {
            QStringLiteral("transferRevertDdl"),
            QStringLiteral("transferCopyDdl"),
            QStringLiteral("transferCopyPreviewDiagnostic"),
        };
        for (const QString &name : aiDelegates + moreDelegates) {
            auto *btn = pane.findChild<QToolButton *>(name);
            QVERIFY2(btn != nullptr && btn->isHidden(), qPrintable(name));
        }

        // Menus dynamically mirror delegate labels and enabled state.
        emit aiMenuBtn->menu()->aboutToShow();
        const auto aiActions = aiMenuBtn->menu()->actions();
        QCOMPARE(aiActions.size(), 3);
        for (int i = 0; i < aiDelegates.size(); ++i) {
            auto *btn = pane.findChild<QToolButton *>(aiDelegates[i]);
            QCOMPARE(aiActions[i]->text(), btn->text());
            QCOMPARE(aiActions[i]->isEnabled(), btn->isEnabled());
        }

        emit moreMenuBtn->menu()->aboutToShow();
        const auto moreActions = moreMenuBtn->menu()->actions();
        QCOMPARE(moreActions.size(), 3);
        for (int i = 0; i < moreDelegates.size(); ++i) {
            auto *btn = pane.findChild<QToolButton *>(moreDelegates[i]);
            QCOMPARE(moreActions[i]->text(), btn->text());
            QCOMPARE(moreActions[i]->isEnabled(), btn->isEnabled());
        }
    }

    void desktopDataTransferExecutionMonitorResetOnTaskSwitch() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DataTransferPane pane(nullptr, nullptr, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        const QStringList barNames = {
            QStringLiteral("transferTotalProgress"),
            QStringLiteral("transferS4Progress"),
            QStringLiteral("transferS5Progress"),
            QStringLiteral("transferS6Progress"),
            QStringLiteral("transferTableProgress"),
            QStringLiteral("transferViewProgress"),
            QStringLiteral("transferRoutineProgress"),
            QStringLiteral("transferOtherProgress"),
        };

        // 1. Seed dirty state as if a previous task finished at 100%.
        QString err;
        const QString taskAId = pane.createTaskWithTitle(QStringLiteral("Exec Monitor Task A"), {}, {}, &err);
        QVERIFY2(!taskAId.isEmpty(), qPrintable(err));
        for (const QString &name : barNames) {
            auto *bar = pane.findChild<QProgressBar *>(name);
            QVERIFY(bar != nullptr);
            bar->setRange(0, 5);
            bar->setValue(5);
        }
        auto *stepLbl = pane.findChild<QLabel *>(QStringLiteral("transferCurrentStepLabel"));
        auto *threadsLbl = pane.findChild<QLabel *>(QStringLiteral("transferKpiActiveThreads"));
        auto *etaLbl = pane.findChild<QLabel *>(QStringLiteral("transferKpiElapsedEta"));
        auto *errJumpBtn = pane.findChild<QToolButton *>(QStringLiteral("transferLiveErrorJump"));
        auto *liveSearch = pane.findChild<QLineEdit *>(QStringLiteral("transferLiveSearch"));
        auto *liveTable = pane.findChild<QTableView *>(QStringLiteral("transferLiveObjectTable"));
        QVERIFY(stepLbl && threadsLbl && etaLbl && errJumpBtn && liveSearch && liveTable);
        stepLbl->setText(QStringLiteral("当前步骤：S7 结果校验"));
        threadsLbl->setText(QStringLiteral("活跃线程：4"));
        etaLbl->setText(QStringLiteral("已耗时：1 分 30 秒 / 预计剩余：0 ms"));
        errJumpBtn->show();
        liveSearch->setText(QStringLiteral("AAA"));

        // 2. Creating a fresh Task B must clear ALL execution-monitor widgets.
        const QString taskBId = pane.createTaskWithTitle(QStringLiteral("Fresh Task B"), {}, {}, &err);
        QVERIFY2(!taskBId.isEmpty(), qPrintable(err));
        for (const QString &name : barNames) {
            auto *bar = pane.findChild<QProgressBar *>(name);
            QVERIFY2(bar && bar->value() == 0 && bar->maximum() == 100, qPrintable(name));
        }
        QCOMPARE(stepLbl->text(), QStringLiteral("当前步骤：就绪"));
        QCOMPARE(threadsLbl->text(), QStringLiteral("活跃线程：0"));
        QCOMPARE(etaLbl->text(), QStringLiteral("已耗时：0 ms / 预计剩余：未知"));
        QVERIFY(errJumpBtn->isHidden());
        QVERIFY(liveSearch->text().isEmpty());
        QCOMPARE(liveTable->model()->rowCount(), 0);

        // 3. Opening a saved completed Task C restores C's own metrics, and switching back to B clears them again.
        quesail::MigrationTaskRecord taskC;
        taskC.taskId = QStringLiteral("mig_completed_c");
        taskC.title = QStringLiteral("Completed Task C");
        taskC.status = quesail::MigrationTaskStatus::CompletedWithErrors;
        taskC.report.taskId = taskC.taskId;
        taskC.report.elapsedMs = 4500;
        taskC.report.totalMigratedRows = 120;
        quesail::MigrationObjectResult o1;
        o1.objectKey = QStringLiteral("table:main.t1");
        o1.objectName = QStringLiteral("t1");
        o1.kind = quesail::MigrationObjectKind::Table;
        o1.stageOrder = 2;
        o1.status = QStringLiteral("success");
        quesail::MigrationObjectResult o2;
        o2.objectKey = QStringLiteral("data:main.t1");
        o2.objectName = QStringLiteral("t1");
        o2.kind = quesail::MigrationObjectKind::TableData;
        o2.stageOrder = 3;
        o2.status = QStringLiteral("failed");
        taskC.report.objects = {o1, o2};
        quesail::MigrationErrorRecord e1;
        e1.objectKey = o2.objectKey;
        e1.objectName = o2.objectName;
        e1.rawMessage = QStringLiteral("boom");
        taskC.report.errors = {e1};
        const QString taskDir = QDir(dir.path()).filePath(QStringLiteral("migration-tasks"));
        QVERIFY2(quesail::saveMigrationTask(taskDir, taskC, &err), qPrintable(err));

        pane.openTaskDetailById(taskC.taskId);
        QCOMPARE(pane.findChild<QProgressBar *>(QStringLiteral("transferTotalProgress"))->value(), 100);
        QVERIFY(!errJumpBtn->isHidden());
        QVERIFY2(etaLbl->text().contains(QStringLiteral("4.5 s")), qPrintable(etaLbl->text()));
        QCOMPARE(liveTable->model()->rowCount(), 2);

        pane.openTaskDetailById(taskBId);
        for (const QString &name : barNames) {
            auto *bar = pane.findChild<QProgressBar *>(name);
            QVERIFY2(bar && bar->value() == 0 && bar->maximum() == 100, qPrintable(name));
        }
        QCOMPARE(stepLbl->text(), QStringLiteral("当前步骤：就绪"));
        QVERIFY(errJumpBtn->isHidden());
        QCOMPARE(liveTable->model()->rowCount(), 0);
    }

    void desktopDataTransferAdaptiveTableColumnWidths() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DataTransferPane pane(nullptr, nullptr, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        const QStringList tableNames = {
            QStringLiteral("transferTaskListTable"),
            QStringLiteral("transferPortraitTable"),
            QStringLiteral("transferPreCheckTable"),
            QStringLiteral("transferObjectTable"),
            QStringLiteral("transferPreviewObjectList"),
            QStringLiteral("transferMappingTable"),
            QStringLiteral("transferAiChangesTable"),
            QStringLiteral("transferLiveObjectTable"),
            QStringLiteral("transferReportTable"),
            QStringLiteral("transferPendingErrorTable"),
            QStringLiteral("transferVerifyObjectCountTable"),
            QStringLiteral("transferVerifyRowCountTable"),
            QStringLiteral("transferVerifyRoutineTable"),
            QStringLiteral("transferVerifyFkTable"),
            QStringLiteral("transferVerifySampleTable"),
        };
        for (const QString &name : tableNames) {
            auto *tv = pane.findChild<QTableView *>(name);
            QVERIFY2(tv != nullptr && tv->horizontalHeader() != nullptr, qPrintable(name));
            QCOMPARE(tv->horizontalHeader()->sectionResizeMode(0), QHeaderView::Interactive);
            QVERIFY2(tv->property("_adaptiveMaxColWidth").toInt() > 0, qPrintable(name));
        }

        // Save a task with a long title and long object name; verify columns adapt cleanly and remain bounded.
        quesail::MigrationTaskRecord task;
        task.taskId = QStringLiteral("mig_adaptive_cols");
        task.title = QStringLiteral("Long_Production_Dameng_To_MySQL_Core_Ledger_Migration_Task_2026");
        task.status = quesail::MigrationTaskStatus::Completed;
        quesail::MigrationObjectResult obj;
        obj.objectKey = QStringLiteral("table:main.DEPT_AUDIT_SUMMARY_HISTORY_2026");
        obj.schema = QStringLiteral("main");
        obj.objectName = QStringLiteral("DEPT_AUDIT_SUMMARY_HISTORY_2026");
        obj.targetName = QStringLiteral("DEPT_AUDIT_SUMMARY_HISTORY_2026");
        obj.kind = quesail::MigrationObjectKind::Table;
        obj.stageOrder = 2;
        obj.status = QStringLiteral("success");
        task.report.taskId = task.taskId;
        task.report.objects = {obj};
        const QString taskDir = QDir(dir.path()).filePath(QStringLiteral("migration-tasks"));
        QString err;
        QVERIFY2(quesail::saveMigrationTask(taskDir, task, &err), qPrintable(err));

        pane.showTaskList();
        pane.openTaskDetailById(task.taskId);
        QCoreApplication::processEvents();
        QCoreApplication::processEvents();

        auto *taskTable = pane.findChild<QTableView *>(QStringLiteral("transferTaskListTable"));
        auto *liveTable = pane.findChild<QTableView *>(QStringLiteral("transferLiveObjectTable"));
        QVERIFY(taskTable && liveTable);
        QVERIFY2(taskTable->columnWidth(0) > 100 && taskTable->columnWidth(0) <= quesail::ui::kDefaultMaxGridColumnWidth,
                 qPrintable(QString::number(taskTable->columnWidth(0))));
        QVERIFY2(liveTable->columnWidth(2) > 100 && liveTable->columnWidth(2) <= quesail::ui::kDefaultMaxGridColumnWidth,
                 qPrintable(QString::number(liveTable->columnWidth(2))));
    }

    void desktopDataTransferAiAssistOptInDefaultOff() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = QDir(dir.path()).filePath(QStringLiteral("migration-tasks"));

        // 1. Default option is false and round-trips cleanly through task JSON persistence.
        quesail::MigrationExecutionOptions defaultOpts;
        QVERIFY(!defaultOpts.enableAiAssist);
        quesail::MigrationTaskRecord saved;
        saved.taskId = QStringLiteral("mig_ai_opt_in");
        saved.title = QStringLiteral("AI Opt-In Task");
        saved.options.enableAiAssist = true;
        QString err;
        QVERIFY2(quesail::saveMigrationTask(taskDir, saved, &err), qPrintable(err));
        quesail::MigrationTaskRecord reloaded;
        QVERIFY(quesail::loadMigrationTask(taskDir, saved.taskId, reloaded));
        QVERIFY(reloaded.options.enableAiAssist);

        // 2. Pane defaults to AI OFF: checkbox unchecked, panels hidden, AI actions disabled.
        DataTransferPane pane(nullptr, nullptr, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        auto *aiCheck = pane.findChild<QCheckBox *>(QStringLiteral("transferEnableAiCheck"));
        auto *copilotPanel = pane.findChild<QWidget *>(QStringLiteral("migrationCopilotPanel"));
        auto *aiPanel = pane.findChild<QWidget *>(QStringLiteral("transferAiPanel"));
        auto *copilotBtn = pane.findChild<QToolButton *>(QStringLiteral("transferToggleCopilotBtn"));
        auto *aiAssessBtn = pane.findChild<QToolButton *>(QStringLiteral("transferAiAssess"));
        auto *aiToolsBtn = pane.findChild<QToolButton *>(QStringLiteral("transferPreviewAiToolsBtn"));
        auto *aiSuggestBtn = pane.findChild<QToolButton *>(QStringLiteral("transferAiSuggest"));
        auto *aiFixBtn = pane.findChild<QToolButton *>(QStringLiteral("transferAiFixPending"));
        auto *aiReportBtn = pane.findChild<QToolButton *>(QStringLiteral("transferGenerateAiReportSummary"));
        QVERIFY(aiCheck && copilotPanel && aiPanel && copilotBtn && aiAssessBtn && aiToolsBtn &&
                aiSuggestBtn && aiFixBtn && aiReportBtn);

        const QString defaultTaskId = pane.createTaskWithTitle(QStringLiteral("Default No-AI Task"), {}, {}, &err);
        QVERIFY2(!defaultTaskId.isEmpty(), qPrintable(err));
        QVERIFY(!aiCheck->isChecked());
        QVERIFY(copilotPanel->isHidden());
        QVERIFY(aiPanel->isHidden());
        QVERIFY(!copilotBtn->isEnabled());
        QVERIFY(!aiAssessBtn->isEnabled());
        QVERIFY(!aiToolsBtn->isEnabled());
        QVERIFY(!aiSuggestBtn->isEnabled());
        QVERIFY(!aiFixBtn->isEnabled());
        QVERIFY(!aiReportBtn->isEnabled());

        // 3. Opting in shows panels & enables toggle; unchecking hides & disables again.
        aiCheck->setChecked(true);
        QCoreApplication::processEvents();
        QVERIFY(!copilotPanel->isHidden());
        QVERIFY(!aiPanel->isHidden());
        QVERIFY(copilotBtn->isEnabled());

        aiCheck->setChecked(false);
        QCoreApplication::processEvents();
        QVERIFY(copilotPanel->isHidden());
        QVERIFY(aiPanel->isHidden());
        QVERIFY(!copilotBtn->isEnabled());

        // 4. Switching to saved AI-enabled task restores checked state; switching back resets to unchecked.
        pane.openTaskDetailById(saved.taskId);
        QCoreApplication::processEvents();
        QVERIFY(aiCheck->isChecked());
        QVERIFY(!copilotPanel->isHidden());

        pane.openTaskDetailById(defaultTaskId);
        QCoreApplication::processEvents();
        QVERIFY(!aiCheck->isChecked());
        QVERIFY(copilotPanel->isHidden());
        QVERIFY(aiPanel->isHidden());
    }

    void abstractDialectCapabilitiesAndIrFixes() {
        using K = quesail::DatabaseKind;

        // 1. Sequence capability gate: non-sequence targets return empty DDL + ManualRequired;
        //    native-sequence targets emit CREATE SEQUENCE.
        {
            const auto seqIr = quesail::parseSequenceDdlToIr(
                QStringLiteral("CREATE SEQUENCE \"HR\".\"EMP_SEQ\" START WITH 10 INCREMENT BY 1 CACHE 20 NOCYCLE;"),
                K::Dameng);
            QVERIFY(seqIr.parsed);

            for (K unsupported : {K::MySQL, K::SQLite, K::OceanBase}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString rendered = quesail::renderSequenceIr(seqIr, unsupported, notes, status);
                QVERIFY2(rendered.isEmpty(), qPrintable(rendered));
                QCOMPARE(status, quesail::DdlConversionStatus::ManualRequired);
                QVERIFY(!notes.isEmpty());
            }

            for (K supported : {K::MariaDB, K::TiDB, K::PostgreSQL, K::Dameng}) {
                QStringList notes;
                auto status = quesail::DdlConversionStatus::AutoSuccess;
                const QString rendered = quesail::renderSequenceIr(seqIr, supported, notes, status);
                QVERIFY2(rendered.contains(QStringLiteral("CREATE SEQUENCE"), Qt::CaseInsensitive), qPrintable(rendered));
            }
        }

        // 2. Index IR dialect-safe re-parsing: backtick/bracket quoted plain column keys must NOT
        //    be falsely classified as expression indexes across source->target dialect pairs.
        {
            quesail::TableColumn cAge, cId;
            cAge.name = QStringLiteral("AGE");
            cAge.type = QStringLiteral("INT");
            cId.name = QStringLiteral("ID");
            cId.type = QStringLiteral("INT");

            quesail::TableObject mysqlQuotedIdx;
            mysqlQuotedIdx.kind = quesail::TableObjectKind::Index;
            mysqlQuotedIdx.name = QStringLiteral("IDX_AGE_ID");
            mysqlQuotedIdx.columns = {QStringLiteral("AGE"), QStringLiteral("ID")};
            mysqlQuotedIdx.expression = QStringLiteral("(`AGE` ASC, `ID` ASC)");
            const auto dmToMysql = quesail::evaluateIndexMigration(mysqlQuotedIdx, K::Dameng, K::MySQL, {cAge, cId});
            QVERIFY(!dmToMysql.ir.hasExpressionKeys);
            QCOMPARE(dmToMysql.disposition, quesail::ConversionDisposition::Equivalent);

            quesail::TableObject tsqlQuotedIdx = mysqlQuotedIdx;
            tsqlQuotedIdx.expression = QStringLiteral("[AGE] ASC, [ID] DESC");
            const auto pgToMssql = quesail::evaluateIndexMigration(tsqlQuotedIdx, K::PostgreSQL, K::SQLServer, {cAge, cId});
            QVERIFY(!pgToMssql.ir.hasExpressionKeys);
            QCOMPARE(pgToMssql.disposition, quesail::ConversionDisposition::Equivalent);
        }

        // 3. Auto-increment inline PK preservation in buildSplitTableDdl.
        {
            auto makeTableDef = [](const QString &tableName, bool autoInc, bool compositeSecondAuto) {
                quesail::TableDefinition def;
                def.node.kind = QStringLiteral("table");
                def.node.name = def.node.object = tableName;
                def.node.database = QStringLiteral("sales");
                def.node.schema = QStringLiteral("sales");
                quesail::TableColumn c1, c2;
                c1.name = QStringLiteral("id");
                c1.type = QStringLiteral("INT");
                c1.nullable = false;
                c2.name = QStringLiteral("tenant_id");
                c2.type = QStringLiteral("INT");
                c2.nullable = false;
                if (compositeSecondAuto) {
                    c2.primaryKey = 1;
                    c1.primaryKey = 2;
                    c1.autoIncrement = true;
                } else {
                    c1.primaryKey = 1;
                    c1.autoIncrement = autoInc;
                }
                def.columns = {c1, c2};
                return def;
            };

            for (K inlineKeyKind : {K::MySQL, K::TiDB, K::OceanBase}) {
                quesail::ConnectionProfile target;
                target.driver = inlineKeyKind;
                target.database = QStringLiteral("sales");

                const auto splitAuto = quesail::buildSplitTableDdl(target, makeTableDef(QStringLiteral("orders"), true, false));
                QVERIFY2(splitAuto.baseTableSql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive), qPrintable(splitAuto.baseTableSql));
                QVERIFY2(splitAuto.primaryKeySql.isEmpty(), qPrintable(splitAuto.primaryKeySql));

                const auto splitNoAuto = quesail::buildSplitTableDdl(target, makeTableDef(QStringLiteral("plain"), false, false));
                QVERIFY2(!splitNoAuto.baseTableSql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive), qPrintable(splitNoAuto.baseTableSql));
                QVERIFY2(splitNoAuto.primaryKeySql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive), qPrintable(splitNoAuto.primaryKeySql));

                const auto splitComp = quesail::buildSplitTableDdl(target, makeTableDef(QStringLiteral("comp"), true, true));
                QVERIFY2(splitComp.baseTableSql.contains(QStringLiteral("KEY `id` (`id`)"), Qt::CaseInsensitive), qPrintable(splitComp.baseTableSql));
            }

            quesail::ConnectionProfile pgTarget;
            pgTarget.driver = K::PostgreSQL;
            pgTarget.database = QStringLiteral("sales");
            const auto pgSplit = quesail::buildSplitTableDdl(pgTarget, makeTableDef(QStringLiteral("orders"), true, false));
            QVERIFY2(!pgSplit.baseTableSql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive), qPrintable(pgSplit.baseTableSql));
            QVERIFY2(pgSplit.primaryKeySql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive), qPrintable(pgSplit.primaryKeySql));
        }

        // 4. Default expression IR + DATE/timestamp reconciliation across dialects.
        {
            const auto oraUtc = quesail::parseDefaultExprToIr(QStringLiteral("SYS_EXTRACT_UTC(SYSTIMESTAMP)"), K::Dameng);
            QCOMPARE(oraUtc.kind, quesail::DefaultExprKind::CurrentUtcTimestamp);
            const auto pgUtc = quesail::parseDefaultExprToIr(QStringLiteral("TIMEZONE('UTC', CURRENT_TIMESTAMP)"), K::PostgreSQL);
            QCOMPARE(pgUtc.kind, quesail::DefaultExprKind::CurrentUtcTimestamp);

            quesail::ConnectionProfile src, dst;
            src.driver = K::Dameng;
            dst.driver = K::MySQL;
            quesail::MigrationTaskPlan plan;
            plan.sourceSchemas = {QStringLiteral("testaaa")};
            plan.targetSchema = QStringLiteral("testaaa_migrated");

            quesail::MigrationObjectPlan tbl;
            tbl.kind = quesail::MigrationObjectKind::Table;
            tbl.schema = QStringLiteral("testaaa");
            tbl.name = QStringLiteral("events");
            tbl.objectKey = QStringLiteral("table:testaaa:events");
            quesail::TableColumn cUtc, cDateSys, cCurDate;
            cUtc.name = QStringLiteral("archived_at");
            cUtc.type = QStringLiteral("DATETIME");
            cUtc.defaultExpression = QStringLiteral("SYS_EXTRACT_UTC(SYSTIMESTAMP)");
            cDateSys.name = QStringLiteral("change_time");
            cDateSys.type = QStringLiteral("DATE");
            cDateSys.defaultExpression = QStringLiteral("SYSDATE");
            cCurDate.name = QStringLiteral("biz_date");
            cCurDate.type = QStringLiteral("DATE");
            cCurDate.defaultExpression = QStringLiteral("CURRENT_DATE");
            tbl.tablePlan.targetDefinition.columns = {cUtc, cDateSys, cCurDate};
            plan.objects = {tbl};

            quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, plan, quesail::IdentifierCasePolicy::Preserve, false);
            const auto &cols = plan.objects[0].tablePlan.targetDefinition.columns;
            QCOMPARE(cols[0].defaultExpression, QStringLiteral("(UTC_TIMESTAMP())"));
            QCOMPARE(cols[1].type, QStringLiteral("DATETIME"));
            QCOMPARE(cols[1].defaultExpression, QStringLiteral("CURRENT_TIMESTAMP"));
            QCOMPARE(cols[2].type, QStringLiteral("DATE"));
            QCOMPARE(cols[2].defaultExpression, QStringLiteral("(CURRENT_DATE)"));
            QCOMPARE(plan.objects[0].tablePlan.columnMappings[1].targetType, QStringLiteral("DATETIME"));
        }

        // 5. Routine IR capability rendering for MySQL FUNCTION / PROCEDURE & PG PROCEDURE.
        {
            const QString fnSql = QStringLiteral(
                "CREATE OR REPLACE FUNCTION calc_grade(\n"
                "  p_dept_id IN VARCHAR2,\n"
                "  p_levels IN NUMBER DEFAULT 4\n"
                ") RETURN VARCHAR2 AS\n"
                "  v_cnt NUMBER := 0;\n"
                "BEGIN\n"
                "  RETURN p_dept_id;\n"
                "END;");
            const auto fnIr = quesail::parseRoutineHeaderToIr(fnSql, K::Dameng, true);
            QVERIFY(fnIr.parsed);
            QStringList fnNotes;
            auto fnStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString mysqlFn = quesail::renderRoutineFromIr(fnIr, K::MySQL, fnNotes, fnStatus);
            QVERIFY2(mysqlFn.contains(QStringLiteral("`p_dept_id` VARCHAR(255)"), Qt::CaseInsensitive), qPrintable(mysqlFn));
            QVERIFY2(!mysqlFn.contains(QStringLiteral("`p_dept_id` IN "), Qt::CaseInsensitive), qPrintable(mysqlFn));
            QVERIFY2(!mysqlFn.contains(QStringLiteral("DEFAULT 4"), Qt::CaseInsensitive), qPrintable(mysqlFn));
            QVERIFY2(mysqlFn.contains(QStringLiteral("RETURNS VARCHAR(255)"), Qt::CaseInsensitive), qPrintable(mysqlFn));
            QVERIFY2(mysqlFn.contains(QStringLiteral("READS SQL DATA"), Qt::CaseInsensitive), qPrintable(mysqlFn));
            QVERIFY2(mysqlFn.contains(QStringLiteral("BEGIN\n  DECLARE v_cnt"), Qt::CaseInsensitive), qPrintable(mysqlFn));
            QCOMPARE(fnStatus, quesail::DdlConversionStatus::Warning);

            const QString complexFnSql = QStringLiteral(
                "CREATE OR REPLACE FUNCTION deep_audit(p_dept_id IN VARCHAR2) RETURN VARCHAR2 AS\n"
                "  v_row employees%ROWTYPE;\n"
                "BEGIN\n"
                "  RAISE_APPLICATION_ERROR(-20001, 'err');\n"
                "END;");
            const auto complexFnIr = quesail::parseRoutineHeaderToIr(complexFnSql, K::Dameng, true);
            QVERIFY(complexFnIr.parsed);
            QStringList complexFnNotes;
            auto complexFnStatus = quesail::DdlConversionStatus::AutoSuccess;
            (void)quesail::renderRoutineFromIr(complexFnIr, K::MySQL, complexFnNotes, complexFnStatus);
            QCOMPARE(complexFnStatus, quesail::DdlConversionStatus::ManualRequired);
            QVERIFY(!complexFnNotes.isEmpty());

            const QString procSql = QStringLiteral(
                "CREATE OR REPLACE PROCEDURE sp_adj(\n"
                "  p_dept_id IN VARCHAR2,\n"
                "  p_pct IN NUMBER DEFAULT 5,\n"
                "  p_result OUT VARCHAR2\n"
                ") AS\nBEGIN\n  NULL;\nEND;");
            const auto procIr = quesail::parseRoutineHeaderToIr(procSql, K::Oracle, false);
            QVERIFY(procIr.parsed);
            QStringList pNotes;
            auto pStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString mysqlProc = quesail::renderRoutineFromIr(procIr, K::MySQL, pNotes, pStatus);
            QVERIFY2(mysqlProc.contains(QStringLiteral("IN `p_dept_id` VARCHAR(255)"), Qt::CaseInsensitive), qPrintable(mysqlProc));
            QVERIFY2(mysqlProc.contains(QStringLiteral("OUT `p_result` VARCHAR(255)"), Qt::CaseInsensitive), qPrintable(mysqlProc));
            QVERIFY2(!mysqlProc.contains(QStringLiteral("DEFAULT 5"), Qt::CaseInsensitive), qPrintable(mysqlProc));

            QStringList pgNotes;
            auto pgStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString pgProc = quesail::renderRoutineFromIr(procIr, K::PostgreSQL, pgNotes, pgStatus);
            QVERIFY2(pgProc.contains(QStringLiteral("IN \"p_dept_id\""), Qt::CaseInsensitive), qPrintable(pgProc));
        }

        // 6. Trigger capability lowering: UPDATE OF, WHEN, DECLARE hoisting, multi-event split.
        {
            const QString updTrg = QStringLiteral(
                "CREATE OR REPLACE TRIGGER trg_sal_log\n"
                "AFTER UPDATE OF salary ON employees\n"
                "FOR EACH ROW\n"
                "WHEN (NEW.salary <> OLD.salary)\n"
                "DECLARE\n"
                "  v_note VARCHAR2(50) := 'chg';\n"
                "BEGIN\n"
                "  INSERT INTO salary_log(emp_id) VALUES (:OLD.emp_id);\n"
                "END;");
            const auto updIr = quesail::parseTriggerHeaderToIr(updTrg, K::Dameng);
            QVERIFY(updIr.parsed);
            QCOMPARE(updIr.updateOfColumns, QStringList{QStringLiteral("salary")});
            QVERIFY(updIr.whenCondition.contains(QStringLiteral("NEW.salary")));

            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString mysqlTrg = quesail::renderTriggerFromIr(updIr, K::MySQL, notes, status);
            QVERIFY2(!mysqlTrg.contains(QStringLiteral("UPDATE OF"), Qt::CaseInsensitive), qPrintable(mysqlTrg));
            QVERIFY2(mysqlTrg.contains(QStringLiteral("AFTER UPDATE ON"), Qt::CaseInsensitive), qPrintable(mysqlTrg));
            QVERIFY2(mysqlTrg.contains(QStringLiteral("DECLARE v_note"), Qt::CaseInsensitive), qPrintable(mysqlTrg));
            const int declPos = mysqlTrg.indexOf(QStringLiteral("DECLARE v_note"), 0, Qt::CaseInsensitive);
            const int ifPos = mysqlTrg.indexOf(QStringLiteral("IF ("), 0, Qt::CaseInsensitive);
            QVERIFY2(declPos > 0 && ifPos > declPos, qPrintable(mysqlTrg));
            QVERIFY2(mysqlTrg.contains(QStringLiteral("OLD.`salary` <=> NEW.`salary`"), Qt::CaseInsensitive), qPrintable(mysqlTrg));

            const QString multiTrg = QStringLiteral(
                "CREATE OR REPLACE TRIGGER trg_audit\n"
                "AFTER INSERT OR UPDATE OR DELETE ON order_items\n"
                "FOR EACH ROW\n"
                "BEGIN\n"
                "  INSERT INTO audit_log(tbl) VALUES ('order_items');\n"
                "END;");
            const auto multiIr = quesail::parseTriggerHeaderToIr(multiTrg, K::Dameng);
            QVERIFY(multiIr.parsed);
            QStringList mNotes;
            auto mStatus = quesail::DdlConversionStatus::AutoSuccess;
            const QString mysqlMulti = quesail::renderTriggerFromIr(multiIr, K::MySQL, mNotes, mStatus);
            QVERIFY2(!mysqlMulti.contains(QStringLiteral("INSERT OR UPDATE OR DELETE"), Qt::CaseInsensitive), qPrintable(mysqlMulti));
            QVERIFY2(mysqlMulti.contains(QStringLiteral("trg_audit_insert"), Qt::CaseInsensitive), qPrintable(mysqlMulti));
            QVERIFY2(mysqlMulti.contains(QStringLiteral("trg_audit_update"), Qt::CaseInsensitive), qPrintable(mysqlMulti));
            QVERIFY2(mysqlMulti.contains(QStringLiteral("trg_audit_delete"), Qt::CaseInsensitive), qPrintable(mysqlMulti));
        }

        // 7. Error classification for MySQL auto-column and invalid-default errors.
        QCOMPARE(quesail::classifyMigrationError(
                     QStringLiteral("Incorrect table definition; there can be only one auto column and it must be defined as a key")),
                 quesail::MigrationErrorCategory::Syntax);
        QCOMPARE(quesail::classifyMigrationError(
                     QStringLiteral("Invalid default value for 'CHANGE_TIME'")),
                 quesail::MigrationErrorCategory::DataTypeIncompatible);
    }

    void semanticProceduralLoweringMatrix() {
        verifySemanticProceduralLoweringMatrix();
    }

    void sequenceTableEmulationPolicy() {
        verifySequenceTableEmulationPolicy();
    }

    void step3SemanticLoweringAndPackages() {
        verifyStep3SemanticLoweringAndPackages();
    }

    void realWorldDamengToMySqlFixes() {
        verifyRealWorldDamengToMySqlFixes();
    }

    void mysqlPrefixAndNullableUniqueIndexMigration() {
        using K = quesail::DatabaseKind;
        quesail::TableColumn cName, cEmail;
        cName.name = QStringLiteral("name"); cName.type = QStringLiteral("VARCHAR(200)"); cName.nullable = true;
        cEmail.name = QStringLiteral("email"); cEmail.type = QStringLiteral("VARCHAR(200)"); cEmail.nullable = true;

        // 1. Parse and render MySQL prefix index keys (including DESC and multi-column)
        quesail::TableObject prefixIdx;
        prefixIdx.name = QStringLiteral("idx_emp_name_prefix");
        prefixIdx.method = QStringLiteral("BTREE");
        prefixIdx.expression = QStringLiteral("`name`(20)");
        const auto parsed = quesail::parseIndexKeysToIr(prefixIdx, K::MySQL);
        QVERIFY(parsed.has_value());
        QCOMPARE(parsed->size(), 1);
        QCOMPARE(parsed->at(0).column, QStringLiteral("name"));
        QCOMPARE(parsed->at(0).prefixLength, 20);
        QCOMPARE(quesail::renderIndexKeysFromIr(*parsed, K::MySQL), QStringLiteral("`name`(20)"));

        quesail::TableObject multiPrefix;
        multiPrefix.expression = QStringLiteral("`name`(20) DESC, `email`(32)");
        const auto parsedMulti = quesail::parseIndexKeysToIr(multiPrefix, K::MySQL);
        QVERIFY(parsedMulti.has_value());
        QCOMPARE(parsedMulti->size(), 2);
        QCOMPARE(parsedMulti->at(0).prefixLength, 20);
        QCOMPARE(parsedMulti->at(0).order, quesail::IndexKeyOrder::Descending);
        QCOMPARE(parsedMulti->at(1).prefixLength, 32);
        QCOMPARE(quesail::renderIndexKeysFromIr(*parsedMulti, K::MySQL), QStringLiteral("`name`(20) DESC, `email`(32)"));

        // 2. Same-dialect MySQL -> MySQL: prefix & nullable unique indexes are Equivalent/AutoSuccess
        const auto prefixSame = quesail::evaluateIndexMigration(prefixIdx, K::MySQL, K::MySQL, {cName, cEmail});
        QCOMPARE(prefixSame.disposition, quesail::ConversionDisposition::Equivalent);
        QCOMPARE(prefixSame.conversionStatus, quesail::DdlConversionStatus::AutoSuccess);

        quesail::TableObject ukEmail;
        ukEmail.name = QStringLiteral("uk_emp_email");
        ukEmail.method = QStringLiteral("BTREE");
        ukEmail.unique = true;
        ukEmail.expression = QStringLiteral("`email`");
        const auto ukSame = quesail::evaluateIndexMigration(ukEmail, K::MySQL, K::MySQL, {cName, cEmail});
        QCOMPARE(ukSame.disposition, quesail::ConversionDisposition::Equivalent);
        QCOMPARE(ukSame.conversionStatus, quesail::DdlConversionStatus::AutoSuccess);

        quesail::TableObject ukPrefix = prefixIdx;
        ukPrefix.unique = true;
        const auto ukPrefixSame = quesail::evaluateIndexMigration(ukPrefix, K::MySQL, K::MySQL, {cName, cEmail});
        QCOMPARE(ukPrefixSame.disposition, quesail::ConversionDisposition::Equivalent);
        QCOMPARE(ukPrefixSame.conversionStatus, quesail::DdlConversionStatus::AutoSuccess);

        // 3. Cross-dialect safety checks remain ManualRequired
        const auto ukCross = quesail::evaluateIndexMigration(ukEmail, K::MySQL, K::SQLServer, {cName, cEmail});
        QCOMPARE(ukCross.disposition, quesail::ConversionDisposition::ManualRequired);
        const auto prefixCross = quesail::evaluateIndexMigration(prefixIdx, K::MySQL, K::PostgreSQL, {cName, cEmail});
        QCOMPARE(prefixCross.disposition, quesail::ConversionDisposition::ManualRequired);

        // 4. compareIndexSemantics compares prefixLength
        quesail::SemanticAudit audit;
        auto expected = prefixSame.ir;
        auto actual = expected;
        quesail::compareIndexSemantics(audit, expected, actual, Qt::CaseInsensitive);
        QCOMPARE(audit.check, quesail::SemanticCheck::Matched);
        actual.keyColumns[0].prefixLength = 30;
        quesail::compareIndexSemantics(audit, expected, actual, Qt::CaseInsensitive);
        QCOMPARE(audit.check, quesail::SemanticCheck::Mismatch);
    }
};

QTEST_MAIN(MigrationCompareRollbackTest)
#include "migration_compare_rollback_test.moc"
