// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../src/core/migration_dialect_caps.hpp"
#include "../src/core/migration_engine_internal.hpp"
#include "../src/core/migration_procedural_lower.hpp"

#include <QtTest/QtTest>

inline void verifySemanticProceduralLoweringMatrix() {
    using K = quesail::DatabaseKind;
    using O = quesail::MigrationObjectKind;

    // Build shared source table metadata context (Dameng/Oracle source style).
    quesail::MigrationTaskPlan plan;
    plan.sourceSchemas = {QStringLiteral("testaaa")};
    plan.targetSchema = QStringLiteral("testaaa_migrated");

    auto addTable = [&](const QString &name, const QVector<QPair<QString, QString>> &cols) {
        quesail::MigrationObjectPlan tbl;
        tbl.kind = O::Table;
        tbl.schema = QStringLiteral("testaaa");
        tbl.name = name;
        tbl.objectKey = QStringLiteral("table:testaaa:") + name;
        for (const auto &p : cols) {
            quesail::ColumnTypeMapping cm;
            cm.columnName = p.first;
            cm.sourceType = p.second;
            tbl.tablePlan.columnMappings.append(cm);
            quesail::TableColumn c;
            c.name = c.originalName = p.first;
            c.type = p.second;
            tbl.tablePlan.targetDefinition.columns.append(c);
        }
        plan.objects.append(std::move(tbl));
    };

    addTable(QStringLiteral("employees"), {
        {QStringLiteral("employee_id"), QStringLiteral("VARCHAR2(20)")},
        {QStringLiteral("employee_name"), QStringLiteral("VARCHAR2(100)")},
        {QStringLiteral("salary"), QStringLiteral("DECIMAL(10,2)")},
        {QStringLiteral("dept_id"), QStringLiteral("VARCHAR2(20)")}
    });
    addTable(QStringLiteral("t_test_emp"), {
        {QStringLiteral("emp_id"), QStringLiteral("VARCHAR2(20)")},
        {QStringLiteral("salary"), QStringLiteral("DECIMAL(10,2)")},
        {QStringLiteral("dept_id"), QStringLiteral("VARCHAR2(20)")}
    });

    const auto dmCtx = quesail::migration_proc::buildProceduralConversionContext(plan, K::Dameng);
    QVERIFY(!dmCtx.sourceCatalog.tables.empty());
    QVERIFY(dmCtx.sourceColumnTypes.contains(QStringLiteral("employees")));

    // 1. %TYPE expansion using source table metadata (Dameng -> MySQL / OceanBase / TiDB).
    {
        const QString src = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE testaaa.sp_check_sal(p_emp_id IN VARCHAR2) AS\n"
            "  v_sal employees.salary%TYPE;\n"
            "BEGIN\n"
            "  SELECT salary INTO v_sal FROM employees WHERE employee_id = p_emp_id;\n"
            "END;");
        for (K tgt : {K::MySQL, K::OceanBase, K::MariaDB}) {
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdlWithContext(src, O::Procedure, K::Dameng, tgt, &dmCtx, notes, status);
            QVERIFY2(out.contains(QStringLiteral("DECIMAL(10,2)"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY2(!out.contains(QStringLiteral("%TYPE"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY2(status != quesail::DdlConversionStatus::ManualRequired, qPrintable(notes.join(QLatin1Char('\n')) + QLatin1Char('\n') + out));
        }
        {
            // TiDB genuinely forbids stored procedures -> target validation must escalate honestly to ManualRequired.
            QStringList notes;
            auto status = quesail::DdlConversionStatus::AutoSuccess;
            (void)quesail::convertObjectDdlWithContext(src, O::Procedure, K::Dameng, K::TiDB, &dmCtx, notes, status);
            QCOMPARE(status, quesail::DdlConversionStatus::ManualRequired);
            QVERIFY2(notes.join(QLatin1Char('\n')).contains(QStringLiteral("TiDB")), qPrintable(notes.join(QLatin1Char('\n'))));
        }
    }

    // 2. SELECT TOP -> LIMIT (Dameng -> MySQL).
    //    Literal TOP 5 passes target compileRoutine cleanly; parameter TOP p_top rewrites cleanly to LIMIT p_top.
    {
        const QString srcLit = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE testaaa.usp_top5_customers() AS\n"
            "BEGIN\n"
            "  SELECT TOP 5 full_name, order_count, lifetime_total\n"
            "  FROM v_customer_orders\n"
            "  ORDER BY lifetime_total DESC;\n"
            "END;");
        QStringList litNotes;
        auto litStatus = quesail::DdlConversionStatus::AutoSuccess;
        const QString outLit = quesail::convertObjectDdlWithContext(srcLit, O::Procedure, K::Dameng, K::MySQL, &dmCtx, litNotes, litStatus);
        QVERIFY2(!outLit.contains(QStringLiteral("SELECT TOP"), Qt::CaseInsensitive), qPrintable(outLit));
        QVERIFY2(outLit.contains(QStringLiteral("LIMIT 5"), Qt::CaseInsensitive), qPrintable(outLit));
        QString litErr;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(outLit, K::MySQL, &litErr),
                 qPrintable(litErr + QStringLiteral("\n") + outLit));
        QCOMPARE(litStatus, quesail::DdlConversionStatus::Warning);

        const QString srcParam = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE testaaa.usp_top_customers(p_top IN INT DEFAULT 5) AS\n"
            "BEGIN\n"
            "  SELECT TOP p_top full_name, order_count, lifetime_total\n"
            "  FROM v_customer_orders\n"
            "  ORDER BY lifetime_total DESC;\n"
            "END;");
        QStringList notes;
        auto status = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdlWithContext(srcParam, O::Procedure, K::Dameng, K::MySQL, &dmCtx, notes, status);
        QVERIFY2(!out.contains(QStringLiteral("SELECT TOP"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("LIMIT p_top"), Qt::CaseInsensitive), qPrintable(out));
    }

    // 3. Recursive WITH CTE + LISTAGG -> WITH RECURSIVE + GROUP_CONCAT.
    {
        const QString src = QStringLiteral(
            "CREATE OR REPLACE FUNCTION testaaa.dept_names(p_root IN VARCHAR2) RETURN VARCHAR2 AS\n"
            "  v_res VARCHAR2(4000);\n"
            "BEGIN\n"
            "  WITH dept_tree(id, parent_id, name) AS (\n"
            "    SELECT department_id, parent_id, department_name FROM departments WHERE department_id = p_root\n"
            "    UNION ALL\n"
            "    SELECT d.department_id, d.parent_id, d.department_name FROM departments d JOIN dept_tree t ON d.parent_id = t.id\n"
            "  )\n"
            "  SELECT LISTAGG(name, ',') WITHIN GROUP (ORDER BY id) INTO v_res FROM dept_tree;\n"
            "  RETURN v_res;\n"
            "END;");
        QStringList notes;
        auto status = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdlWithContext(src, O::Function, K::Oracle, K::MySQL, &dmCtx, notes, status);
        QVERIFY2(out.contains(QStringLiteral("WITH RECURSIVE"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("GROUP_CONCAT("), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("SEPARATOR ','"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("LISTAGG"), Qt::CaseInsensitive), qPrintable(out));
    }

    // 4. :=, ELSIF, FROM DUAL, || NULL-safe CONCAT, RAISE_APPLICATION_ERROR -> SIGNAL, EXCEPTION WHEN OTHERS -> HANDLER.
    {
        const QString src = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE testaaa.sp_validate(p_name IN VARCHAR2) AS\n"
            "  v_msg VARCHAR2(200);\n"
            "BEGIN\n"
            "  IF p_name IS NULL THEN\n"
            "    RAISE_APPLICATION_ERROR(-20001, 'empty');\n"
            "  ELSIF p_name = 'x' THEN\n"
            "    v_msg := 'bad:' || p_name;\n"
            "    SELECT v_msg INTO v_msg FROM DUAL;\n"
            "  END IF;\n"
            "EXCEPTION\n"
            "  WHEN OTHERS THEN\n"
            "    INSERT INTO err_log(code, msg) VALUES (SQLCODE, SQLERRM);\n"
            "END;");
        QStringList notes;
        auto status = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdlWithContext(src, O::Procedure, K::Dameng, K::MySQL, &dmCtx, notes, status);
        QVERIFY2(out.contains(QStringLiteral("ELSEIF"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'empty'"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("SET v_msg = CONCAT('bad:', COALESCE(p_name, ''))"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("FROM DUAL"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("DECLARE EXIT HANDLER FOR SQLEXCEPTION"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("GET DIAGNOSTICS CONDITION 1"), Qt::CaseInsensitive), qPrintable(out));
        QString valErr;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, K::MySQL, &valErr),
                 qPrintable(valErr + QStringLiteral("\n") + out));
    }

    // 5. Implicit cursor loop FOR r IN (SELECT ...) LOOP ... END LOOP; -> SQL-PSM CURSOR / OPEN / FETCH / CLOSE.
    {
        const QString src = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE testaaa.p_raise(p_dept_id IN VARCHAR2, p_pct IN DECIMAL(5,2)) AS\n"
            "BEGIN\n"
            "  FOR r IN (SELECT emp_id, salary FROM t_test_emp WHERE dept_id = p_dept_id) LOOP\n"
            "    UPDATE t_test_emp SET salary = r.salary * (1 + p_pct / 100) WHERE emp_id = r.emp_id;\n"
            "  END LOOP;\n"
            "END;");
        QStringList notes;
        auto status = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdlWithContext(src, O::Procedure, K::Dameng, K::MySQL, &dmCtx, notes, status);
        QVERIFY2(out.contains(QStringLiteral("__q_cur_1 CURSOR FOR"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("DECLARE CONTINUE HANDLER FOR NOT FOUND"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("OPEN __q_cur_1"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("FETCH __q_cur_1 INTO"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("CLOSE __q_cur_1"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("__q_r_r_salary"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("FOR r IN"), Qt::CaseInsensitive), qPrintable(out));
        const int varPos = out.indexOf(QStringLiteral("DECLARE __q_done_1"), 0, Qt::CaseInsensitive);
        const int curPos = out.indexOf(QStringLiteral("DECLARE __q_cur_1 CURSOR"), 0, Qt::CaseInsensitive);
        const int hdlPos = out.indexOf(QStringLiteral("DECLARE CONTINUE HANDLER"), 0, Qt::CaseInsensitive);
        QVERIFY2(varPos > 0 && curPos > varPos && hdlPos > curPos, qPrintable(out));
        QString valErr;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, K::MySQL, &valErr),
                 qPrintable(valErr + QStringLiteral("\n") + out));
    }

    // 6. Multi-event trigger constant folding (INSERTING/UPDATING/DELETING) + SYS_CONTEXT mapping.
    {
        const QString src = QStringLiteral(
            "CREATE OR REPLACE TRIGGER testaaa.trg_order_items_audit\n"
            "AFTER INSERT OR UPDATE OR DELETE ON testaaa.order_items\n"
            "FOR EACH ROW\n"
            "DECLARE\n"
            "  v_action VARCHAR2(20);\n"
            "  v_user VARCHAR2(128);\n"
            "BEGIN\n"
            "  v_user := SYS_CONTEXT('USERENV', 'SESSION_USER');\n"
            "  IF INSERTING THEN\n"
            "    v_action := 'INSERT';\n"
            "  ELSIF UPDATING THEN\n"
            "    v_action := 'UPDATE';\n"
            "  ELSE\n"
            "    v_action := 'DELETE';\n"
            "  END IF;\n"
            "  INSERT INTO change_log(action, changed_by) VALUES (v_action, v_user);\n"
            "END;");
        QStringList notes;
        auto status = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdlWithContext(src, O::Trigger, K::Dameng, K::MySQL, &dmCtx, notes, status);
        QVERIFY2(out.contains(QStringLiteral("trg_order_items_audit_insert"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("trg_order_items_audit_update"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("trg_order_items_audit_delete"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("INSERTING"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("UPDATING"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("DELETING"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("SYS_CONTEXT"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("SUBSTRING_INDEX(SESSION_USER(), '@', 1)"), Qt::CaseInsensitive), qPrintable(out));
        QString valErr;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, K::MySQL, &valErr),
                 qPrintable(valErr + QStringLiteral("\n") + out));
        QCOMPARE(status, quesail::DdlConversionStatus::Warning);
    }

    // 7. Engine hard-limit honesty: autonomous tx / trigger COMMIT / function EXECUTE IMMEDIATE / BULK COLLECT / %ROWTYPE / INDEX BY.
    {
        const QString autoTx = QStringLiteral(
            "CREATE OR REPLACE TRIGGER testaaa.trg_sal_audit\n"
            "AFTER UPDATE ON testaaa.employees\nFOR EACH ROW\n"
            "DECLARE\n  PRAGMA AUTONOMOUS_TRANSACTION;\n"
            "BEGIN\n  INSERT INTO audit_log(id) VALUES (1);\n  COMMIT;\nEND;");
        QStringList n1;
        auto s1 = quesail::DdlConversionStatus::AutoSuccess;
        (void)quesail::convertObjectDdlWithContext(autoTx, O::Trigger, K::Dameng, K::MySQL, &dmCtx, n1, s1);
        QCOMPARE(s1, quesail::DdlConversionStatus::ManualRequired);

        const QString dynFn = QStringLiteral(
            "CREATE OR REPLACE FUNCTION testaaa.fn_dyn(p_sql IN VARCHAR2) RETURN VARCHAR2 AS\n"
            "  v_row employees%ROWTYPE;\n"
            "BEGIN\n"
            "  EXECUTE IMMEDIATE p_sql;\n"
            "  RETURN 'ok';\n"
            "END;");
        QStringList n2;
        auto s2 = quesail::DdlConversionStatus::AutoSuccess;
        (void)quesail::convertObjectDdlWithContext(dynFn, O::Function, K::Oracle, K::MySQL, &dmCtx, n2, s2);
        QCOMPARE(s2, quesail::DdlConversionStatus::ManualRequired);
        const QString joined2 = n2.join(QLatin1Char('\n'));
        QVERIFY2(joined2.contains(QStringLiteral("EXECUTE IMMEDIATE")), qPrintable(joined2));
        QVERIFY2(joined2.contains(QStringLiteral("%ROWTYPE")), qPrintable(joined2));
    }
}
