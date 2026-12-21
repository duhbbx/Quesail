// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../src/core/migration_engine_internal.hpp"
#include "../src/core/migration_procedural_lower.hpp"
#include "../src/core/migration_sequence_emulation.hpp"
#include "data_transfer_pane.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_ir.hpp"

#include "quesail/migration_task.hpp"
#include <QCheckBox>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

inline void verifySequenceTableEmulationPolicy() {
    using K = quesail::DatabaseKind;

    const QString seqDdl = QStringLiteral(
        "CREATE SEQUENCE \"testaaa\".\"SEQ_TEST_SALARY_LOG\"\n"
        "  START WITH 3\n"
        "  INCREMENT BY 1\n"
        "  MINVALUE 1\n"
        "  MAXVALUE 9223372036854775807\n"
        "  NOCACHE\n"
        "  NOCYCLE\n"
        "  NOORDER;");

    const QString trigDdl = QStringLiteral(
        "CREATE OR REPLACE TRIGGER trg_test_salary_log\n"
        "AFTER UPDATE OF salary ON t_test_emp\n"
        "FOR EACH ROW\n"
        "WHEN (NEW.salary <> OLD.salary)\n"
        "BEGIN\n"
        "    INSERT INTO t_test_salary_log(log_id, emp_id, old_salary, new_salary, change_time)\n"
        "    VALUES (seq_test_salary_log.NEXTVAL, :OLD.emp_id, :OLD.salary, :NEW.salary, SYSDATE);\n"
        "END;");

    // 1. Default OFF invariant: empty DDL + ManualRequired for non-sequence targets; NEXTVAL remains hard limit.
    {
        for (const K tgt : {K::MySQL, K::OceanBase, K::SQLite}) {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(seqDdl, quesail::MigrationObjectKind::Sequence, K::Dameng, tgt, notes, st);
            QVERIFY2(out.trimmed().isEmpty(), qPrintable(out));
            QCOMPARE(st, quesail::DdlConversionStatus::ManualRequired);
        }

        quesail::migration_proc::ProceduralConversionContext offCtx;
        offCtx.emulateSequencesWithTable = false;
        offCtx.targetSchema = QStringLiteral("testaaa_migrated");
        QStringList tNotes;
        auto tSt = quesail::DdlConversionStatus::AutoSuccess;
        const QString offTrg = quesail::convertObjectDdlWithContext(
            trigDdl, quesail::MigrationObjectKind::Trigger, K::Dameng, K::MySQL, &offCtx, tNotes, tSt);
        QVERIFY2(offTrg.contains(QStringLiteral("NEXTVAL"), Qt::CaseInsensitive), qPrintable(offTrg));
        QCOMPARE(tSt, quesail::DdlConversionStatus::ManualRequired);
    }

    // 2. Opt-in ON on MySQL & OceanBase: generates idempotent table + seed + _quesail_nextval + _quesail_currval.
    {
        quesail::migration_proc::ProceduralConversionContext onCtx;
        onCtx.emulateSequencesWithTable = true;
        onCtx.targetSchema = QStringLiteral("testaaa_migrated");
        onCtx.exactSequenceTargetNames.insert(QStringLiteral("SEQ_TEST_SALARY_LOG"), QStringLiteral("SEQ_TEST_SALARY_LOG"));
        onCtx.foldedSequenceTargetNames.insert(QStringLiteral("seq_test_salary_log"), QStringLiteral("SEQ_TEST_SALARY_LOG"));

        for (const K tgt : {K::MySQL, K::OceanBase}) {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdlWithContext(
                seqDdl, quesail::MigrationObjectKind::Sequence, K::Dameng, tgt, &onCtx, notes, st);
            QVERIFY2(!out.trimmed().isEmpty(), "Expected emulated sequence DDL");
            QCOMPARE(st, quesail::DdlConversionStatus::Warning);
            QVERIFY2(out.contains(QStringLiteral("_quesail_sequences")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("INSERT IGNORE INTO")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("_quesail_nextval")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("_quesail_currval")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("VALUES ('SEQ_TEST_SALARY_LOG', 3, 1, 1, 9223372036854775807, 0, 0)")), qPrintable(out));

            const QStringList stmts = quesail::splitExecutableStatements(out, quesail::MigrationObjectKind::Sequence, tgt);
            QCOMPARE(stmts.size(), 6);
            QVERIFY(stmts[0].startsWith(QStringLiteral("CREATE TABLE IF NOT EXISTS")));
            QVERIFY(stmts[1].startsWith(QStringLiteral("INSERT IGNORE INTO")));
            QVERIFY(stmts[2].startsWith(QStringLiteral("DROP FUNCTION IF EXISTS")));
            QVERIFY(stmts[3].startsWith(QStringLiteral("CREATE FUNCTION")));
            QVERIFY(stmts[4].startsWith(QStringLiteral("DROP FUNCTION IF EXISTS")));
            QVERIFY(stmts[5].startsWith(QStringLiteral("CREATE FUNCTION")));

            QString err1;
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(stmts[3], tgt, &err1),
                     qPrintable(QStringLiteral("_quesail_nextval compileRoutine failed: %1\n%2").arg(err1, stmts[3])));
            QString err2;
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(stmts[5], tgt, &err2),
                     qPrintable(QStringLiteral("_quesail_currval compileRoutine failed: %1\n%2").arg(err2, stmts[5])));
        }
    }

    // 3. Linked procedural rewriting: Dameng trigger #29 (TRG_TEST_SALARY_LOG), PG nextval(), SQL Server NEXT VALUE FOR.
    {
        for (const auto casePol : {quesail::IdentifierCasePolicy::Preserve, quesail::IdentifierCasePolicy::UpperCase}) {
            quesail::ConnectionProfile src;
            src.driver = K::Dameng;
            src.database = QStringLiteral("testaaa");
            quesail::ConnectionProfile dst;
            dst.driver = K::MySQL;
            dst.database = QStringLiteral("testaaa_migrated");

            quesail::MigrationTaskPlan plan;
            plan.sourceSchemas = {QStringLiteral("testaaa")};
            plan.targetDatabase = QStringLiteral("testaaa_migrated");
            plan.targetSchema = QStringLiteral("testaaa_migrated");
            plan.emulateSequencesWithTable = true;
            plan.identifierCasePolicy = casePol;

            quesail::MigrationObjectPlan seqObj;
            seqObj.objectKey = QStringLiteral("sequence:testaaa.SEQ_TEST_SALARY_LOG");
            seqObj.kind = quesail::MigrationObjectKind::Sequence;
            seqObj.schema = QStringLiteral("testaaa");
            seqObj.name = QStringLiteral("SEQ_TEST_SALARY_LOG");
            seqObj.targetName = QStringLiteral("SEQ_TEST_SALARY_LOG");
            seqObj.sourceDdl = seqDdl;
            plan.objects.push_back(seqObj);

            quesail::MigrationObjectPlan trgObj;
            trgObj.objectKey = QStringLiteral("trigger:testaaa.TRG_TEST_SALARY_LOG");
            trgObj.kind = quesail::MigrationObjectKind::Trigger;
            trgObj.schema = QStringLiteral("testaaa");
            trgObj.name = QStringLiteral("TRG_TEST_SALARY_LOG");
            trgObj.targetName = QStringLiteral("TRG_TEST_SALARY_LOG");
            trgObj.sourceDdl = trigDdl;
            plan.objects.push_back(trgObj);

            quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, plan, casePol, false);

            const auto &resSeq = plan.objects[0];
            QCOMPARE(resSeq.conversionStatus, quesail::DdlConversionStatus::Warning);
            QVERIFY2(resSeq.convertedDdl.contains(QStringLiteral("_quesail_nextval")), qPrintable(resSeq.convertedDdl));
            QVERIFY2(!resSeq.convertedDdl.contains(QStringLiteral("_QUESAIL_NEXTVAL")), qPrintable(resSeq.convertedDdl));

            const auto &resTrg = plan.objects[1];
            QVERIFY2(resTrg.conversionStatus != quesail::DdlConversionStatus::ManualRequired,
                     qPrintable(resTrg.conversionNotes.join(QStringLiteral(" | ")) + QLatin1Char('\n') + resTrg.convertedDdl));
            QVERIFY2(resTrg.convertedDdl.contains(QStringLiteral("`_quesail_nextval`('SEQ_TEST_SALARY_LOG')")),
                     qPrintable(resTrg.convertedDdl));
            QVERIFY2(!resTrg.convertedDdl.contains(QStringLiteral("NEXTVAL"), Qt::CaseSensitive), qPrintable(resTrg.convertedDdl));
            QString compileErr;
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(resTrg.convertedDdl, K::MySQL, &compileErr),
                     qPrintable(QStringLiteral("TRG_TEST_SALARY_LOG compileRoutine failed: %1\n%2").arg(compileErr, resTrg.convertedDdl)));
        }

        // Cross-source syntax forms: SQL Server NEXT VALUE FOR & PostgreSQL nextval()/currval().
        quesail::migration_proc::ProceduralConversionContext ctx;
        ctx.emulateSequencesWithTable = true;
        ctx.targetSchema = QStringLiteral("app_db");
        int n1 = 0;
        const QString ssqlOut = quesail::migration_seq::rewriteSequenceCallsInProceduralBody(
            QStringLiteral("SET @id = NEXT VALUE FOR dbo.order_seq;"), K::SQLServer, K::MySQL, &ctx, n1);
        QCOMPARE(n1, 1);
        QVERIFY2(ssqlOut.contains(QStringLiteral("`app_db`.`_quesail_nextval`('order_seq')")), qPrintable(ssqlOut));

        int n2 = 0;
        const QString pgOut = quesail::migration_seq::rewriteSequenceCallsInProceduralBody(
            QStringLiteral("v1 := nextval('public.order_seq'); v2 := currval('public.order_seq');"), K::PostgreSQL, K::MySQL, &ctx, n2);
        QCOMPARE(n2, 2);
        QVERIFY2(pgOut.contains(QStringLiteral("`app_db`.`_quesail_nextval`('order_seq')")), qPrintable(pgOut));
        QVERIFY2(pgOut.contains(QStringLiteral("`app_db`.`_quesail_currval`('order_seq')")), qPrintable(pgOut));

        // String literals & comments must never be rewritten.
        int n3 = 0;
        const QString safeOut = quesail::migration_seq::rewriteSequenceCallsInProceduralBody(
            QStringLiteral("SELECT 'my_seq.NEXTVAL' /* nextval('x') */; -- NEXT VALUE FOR foo"), K::Oracle, K::MySQL, &ctx, n3);
        QCOMPARE(n3, 0);
        QVERIFY(safeOut.contains(QStringLiteral("'my_seq.NEXTVAL'")));
    }

    // 4. Table column DEFAULT seq.NEXTVAL omits illegal DEFAULT on MySQL and attaches guidance warning.
    {
        quesail::ConnectionProfile src;
        src.driver = K::Dameng;
        src.database = QStringLiteral("testaaa");
        quesail::ConnectionProfile dst;
        dst.driver = K::MySQL;
        dst.database = QStringLiteral("testaaa_migrated");

        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas = {QStringLiteral("testaaa")};
        plan.targetDatabase = QStringLiteral("testaaa_migrated");
        plan.targetSchema = QStringLiteral("testaaa_migrated");
        plan.emulateSequencesWithTable = true;

        quesail::MigrationObjectPlan tblObj;
        tblObj.objectKey = QStringLiteral("table:testaaa.SHIPMENTS");
        tblObj.kind = quesail::MigrationObjectKind::Table;
        tblObj.schema = QStringLiteral("testaaa");
        tblObj.name = QStringLiteral("SHIPMENTS");
        tblObj.targetName = QStringLiteral("SHIPMENTS");
        auto &td = tblObj.tablePlan.targetDefinition;
        td.node.kind = QStringLiteral("table");
        td.node.schema = QStringLiteral("testaaa");
        td.node.name = QStringLiteral("SHIPMENTS");
        quesail::TableColumn c1;
        c1.name = QStringLiteral("SHIPMENT_NO");
        c1.type = QStringLiteral("INT");
        c1.nullable = false;
        c1.defaultExpression = QStringLiteral("\"testaaa\".SHIPMENT_NUMBER_SEQ.NEXTVAL");
        td.columns.push_back(c1);
        plan.objects.push_back(tblObj);

        quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, plan, quesail::IdentifierCasePolicy::Preserve, false);
        const auto &outTbl = plan.objects[0];
        QVERIFY(outTbl.tablePlan.targetDefinition.columns[0].defaultExpression.isEmpty());
        QVERIFY2(!outTbl.convertedDdl.contains(QStringLiteral("_quesail_nextval"), Qt::CaseInsensitive), qPrintable(outTbl.convertedDdl));
        QCOMPARE(outTbl.conversionStatus, quesail::DdlConversionStatus::Warning);
        QVERIFY2(outTbl.conversionNotes.join(QLatin1Char('\n')).contains(QStringLiteral("_quesail_nextval")),
                 qPrintable(outTbl.conversionNotes.join(QLatin1Char('\n'))));
    }

    // 5. Non-PSM targets without stored functions (SQLite & TiDB): table + seed row only.
    {
        quesail::migration_proc::ProceduralConversionContext onCtx;
        onCtx.emulateSequencesWithTable = true;

        QStringList sqNotes;
        auto sqSt = quesail::DdlConversionStatus::AutoSuccess;
        const QString sqOut = quesail::convertObjectDdlWithContext(
            seqDdl, quesail::MigrationObjectKind::Sequence, K::Dameng, K::SQLite, &onCtx, sqNotes, sqSt);
        QCOMPARE(sqSt, quesail::DdlConversionStatus::Warning);
        QVERIFY2(sqOut.contains(QStringLiteral("INSERT OR IGNORE INTO")), qPrintable(sqOut));
        QVERIFY2(!sqOut.contains(QStringLiteral("CREATE FUNCTION")), qPrintable(sqOut));
        QCOMPARE(quesail::splitExecutableStatements(sqOut, quesail::MigrationObjectKind::Sequence, K::SQLite).size(), 2);

        // TiDB supports native CREATE SEQUENCE, so it stays on native sequence DDL even with emulation enabled.
        QStringList tiNotes;
        auto tiSt = quesail::DdlConversionStatus::AutoSuccess;
        const QString tiOut = quesail::convertObjectDdlWithContext(
            seqDdl, quesail::MigrationObjectKind::Sequence, K::Dameng, K::TiDB, &onCtx, tiNotes, tiSt);
        QVERIFY2(tiOut.contains(QStringLiteral("CREATE SEQUENCE"), Qt::CaseInsensitive), qPrintable(tiOut));
        QVERIFY2(!tiOut.contains(QStringLiteral("_quesail_sequences"), Qt::CaseInsensitive), qPrintable(tiOut));
    }

    // 6. Native-sequence targets remain completely unaffected when emulateSequencesWithTable = true.
    {
        quesail::migration_proc::ProceduralConversionContext onCtx;
        onCtx.emulateSequencesWithTable = true;
        onCtx.targetSchema = QStringLiteral("public");
        for (const K tgt : {K::PostgreSQL, K::Oracle, K::SQLServer}) {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdlWithContext(
                seqDdl, quesail::MigrationObjectKind::Sequence, K::Dameng, tgt, &onCtx, notes, st);
            QVERIFY2(out.contains(QStringLiteral("CREATE SEQUENCE"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY2(!out.contains(QStringLiteral("_quesail_sequences"), Qt::CaseInsensitive), qPrintable(out));
        }
    }

    // 7. Task persistence & DataTransferPane checkbox (default OFF, toggle persists).
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::MigrationTaskRecord rec;
        rec.taskId = QStringLiteral("mig_seq_emul_test");
        rec.title = QStringLiteral("Seq Emulation Test");
        rec.options.emulateSequencesWithTable = true;
        QString err;
        QVERIFY2(quesail::saveMigrationTask(dir.path(), rec, &err), qPrintable(err));
        quesail::MigrationTaskRecord loaded;
        QVERIFY(quesail::loadMigrationTask(dir.path(), rec.taskId, loaded));
        QVERIFY(loaded.options.emulateSequencesWithTable);

        // Legacy JSON without the key defaults to false.
        const QString jsonPath = dir.path() + QLatin1Char('/') + rec.taskId + QStringLiteral(".json");
        QFile f(jsonPath);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
        f.close();
        QJsonObject optObj = root.value(QStringLiteral("options")).toObject();
        optObj.remove(QStringLiteral("emulateSequencesWithTable"));
        root.insert(QStringLiteral("options"), optObj);
        QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
        f.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
        f.close();
        quesail::MigrationTaskRecord legacyLoaded;
        QVERIFY(quesail::loadMigrationTask(dir.path(), rec.taskId, legacyLoaded));
        QVERIFY(!legacyLoaded.options.emulateSequencesWithTable);

        QVector<quesail::ConnectionProfile> profiles;
        DataTransferPane pane(&profiles, {}, dir.path(), nullptr);
        auto *cb = pane.findChild<QCheckBox *>(QStringLiteral("transferEmulateSequencesCheck"));
        QVERIFY(cb != nullptr);
        QVERIFY(!cb->isChecked());
        cb->setChecked(true);
        QVERIFY(cb->isChecked());
    }
}
