// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../src/core/migration_engine_internal.hpp"
#include "../src/core/migration_procedural_lower.hpp"
#include "quesail/migration_engine.hpp"

#include <QtTest>

inline void verifyRealWorldDamengToMySqlFixes() {
    using K = quesail::DatabaseKind;

    // 1. FK case-insensitive collision (#5-#8) & error classification
    {
        QCOMPARE(quesail::classifyMigrationError(
                     QStringLiteral("Duplicate foreign key constraint name 'fk_orders_customers'")),
                 quesail::MigrationErrorCategory::UniqueOrPkConflict);

        quesail::ConnectionProfile src;
        src.driver = K::Dameng;
        src.database = QStringLiteral("testaaa");
        quesail::ConnectionProfile dst;
        dst.driver = K::MySQL;
        dst.database = QStringLiteral("testaaa_migrated77");

        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas = {QStringLiteral("testaaa")};
        plan.targetDatabase = QStringLiteral("testaaa_migrated77");
        plan.targetSchema = QStringLiteral("testaaa_migrated77");
        plan.caseSensitiveMatching = true;

        auto makeTbl = [](const QString &name, const QString &fkName, const QString &col, const QString &refTbl) {
            quesail::MigrationObjectPlan obj;
            obj.objectKey = QStringLiteral("table:testaaa.") + name;
            obj.kind = quesail::MigrationObjectKind::Table;
            obj.schema = QStringLiteral("testaaa");
            obj.name = name;
            obj.targetName = name;
            auto &td = obj.tablePlan.targetDefinition;
            td.node.kind = QStringLiteral("table");
            td.node.schema = QStringLiteral("testaaa");
            td.node.name = name;
            quesail::TableColumn c;
            c.name = col;
            c.type = QStringLiteral("INT");
            td.columns.push_back(c);
            quesail::TableObject fk;
            fk.kind = quesail::TableObjectKind::ForeignKey;
            fk.name = fkName;
            fk.columns = {col};
            fk.referenceTable = refTbl;
            fk.referenceColumns = {col};
            td.objects.push_back(fk);
            return obj;
        };

        plan.objects.push_back(makeTbl(QStringLiteral("ORDERS"), QStringLiteral("FK_ORDERS_CUSTOMERS"),
                                       QStringLiteral("CUSTOMER_ID"), QStringLiteral("CUSTOMERS")));
        plan.objects.push_back(makeTbl(QStringLiteral("orders"), QStringLiteral("fk_orders_customers"),
                                       QStringLiteral("customer_id"), QStringLiteral("customers")));

        quesail::applyIdentifierCaseAndSchemaPolicy(src, dst, plan, quesail::IdentifierCasePolicy::Preserve, true);
        const QString fk1 = plan.objects[0].tablePlan.targetDefinition.objects[0].name;
        const QString fk2 = plan.objects[1].tablePlan.targetDefinition.objects[0].name;
        QCOMPARE(fk1, QStringLiteral("FK_ORDERS_CUSTOMERS"));
        QCOMPARE(fk2, QStringLiteral("fk_orders_customers_2"));
        QVERIFY2(plan.objects[1].splitDdl.foreignKeySqls.join(QLatin1Char('\n')).contains(QStringLiteral("fk_orders_customers_2")),
                 qPrintable(plan.objects[1].splitDdl.foreignKeySqls.join(QLatin1Char('\n'))));
    }

    // 2. Double-quoted identifiers normalized to backticks before validation (#16, #18, #22)
    {
        const QString trigAudit = QStringLiteral(
            "CREATE OR REPLACE TRIGGER \"testaaa\".\"trg_order_items_audit\"\n"
            "AFTER INSERT OR UPDATE OR DELETE ON \"testaaa\".\"order_items\"\n"
            "FOR EACH ROW\n"
            "DECLARE\n"
            "    v_action  VARCHAR(20);\n"
            "    v_payload CLOB;\n"
            "    v_user    VARCHAR(128);\n"
            "BEGIN\n"
            "    v_user := SYS_CONTEXT('USERENV', 'SESSION_USER');\n"
            "    IF INSERTING THEN\n"
            "        v_action := 'INSERT';\n"
            "        v_payload := '{\"action\":\"INSERT\"}';\n"
            "    ELSIF UPDATING THEN\n"
            "        v_action := 'UPDATE';\n"
            "        v_payload := '{\"action\":\"UPDATE\"}';\n"
            "    ELSE\n"
            "        v_action := 'DELETE';\n"
            "        v_payload := '{\"action\":\"DELETE\"}';\n"
            "    END IF;\n"
            "    INSERT INTO \"audit\".\"change_log\" (\"table_name\", \"action\", \"payload\", \"changed_by\") "
            "VALUES ('sales.order_items', v_action, v_payload, v_user);\n"
            "END;");
        QStringList notes;
        auto st = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdl(trigAudit, quesail::MigrationObjectKind::Trigger, K::Dameng, K::MySQL, notes, st);
        QVERIFY2(!out.contains(QStringLiteral("\"audit\"")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("`audit`.`change_log`")), qPrintable(out));
        QVERIFY2(st != quesail::DdlConversionStatus::ManualRequired,
                 qPrintable(notes.join(QStringLiteral(" | ")) + QLatin1Char('\n') + out));
        QString err;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, K::MySQL, &err),
                 qPrintable(QStringLiteral("trg_order_items_audit failed: %1\n%2").arg(err, out)));

        const QString uspTop = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE \"testaaa\".\"usp_top_customers\" (\n"
            "  p_top IN INT DEFAULT 5\n"
            ")\n"
            "AS\n"
            "BEGIN\n"
            "    SELECT TOP p_top \"full_name\", \"order_count\", \"lifetime_total\"\n"
            "    FROM \"testaaa\".\"v_customer_orders\"\n"
            "    ORDER BY \"lifetime_total\" DESC;\n"
            "END;");
        QStringList topNotes;
        auto topSt = quesail::DdlConversionStatus::AutoSuccess;
        const QString topOut = quesail::convertObjectDdl(uspTop, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, topNotes, topSt);
        QVERIFY2(!topOut.contains(QStringLiteral("\"full_name\"")), qPrintable(topOut));
        QVERIFY2(topOut.contains(QStringLiteral("`full_name`")), qPrintable(topOut));
        QVERIFY2(topOut.contains(QStringLiteral("LIMIT p_top")), qPrintable(topOut));
    }

    // 3. COMMIT/ROLLBACK allowed inside MySQL PROCEDURE (#13 P_TEST_RAISE_SALARY)
    {
        const QString pRaise = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE p_test_raise_salary(\n"
            "    p_dept_id IN VARCHAR2,\n"
            "    p_pct     IN NUMBER DEFAULT 5,\n"
            "    p_result  OUT VARCHAR2\n"
            ")\n"
            "AS\n"
            "    v_cnt NUMBER := 0;\n"
            "BEGIN\n"
            "    FOR r IN (SELECT emp_id, salary FROM t_test_emp WHERE dept_id = p_dept_id) LOOP\n"
            "        UPDATE t_test_emp SET salary = ROUND(salary * (1 + p_pct / 100), 2)\n"
            "        WHERE emp_id = r.emp_id;\n"
            "        v_cnt := v_cnt + 1;\n"
            "    END LOOP;\n"
            "    COMMIT;\n"
            "    p_result := 'UPDATED=' || v_cnt;\n"
            "EXCEPTION\n"
            "    WHEN OTHERS THEN\n"
            "        ROLLBACK;\n"
            "        p_result := 'ERR:' || SQLERRM;\n"
            "END;");
        QStringList notes;
        auto st = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdl(pRaise, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, notes, st);
        QVERIFY2(st != quesail::DdlConversionStatus::ManualRequired,
                 qPrintable(notes.join(QStringLiteral(" | ")) + QLatin1Char('\n') + out));
        QString err;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, K::MySQL, &err),
                 qPrintable(QStringLiteral("p_test_raise_salary failed: %1\n%2").arg(err, out)));
    }

    // 4. RAISE; -> RESIGNAL;, DBMS_LOB.GETLENGTH -> CHAR_LENGTH, USER -> CURRENT_USER() (#17, #19)
    {
        const QString uspOrder = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE \"testaaa\".\"usp_create_order\" (\n"
            "    p_customer_id IN INT,\n"
            "    p_items_json IN CLOB,\n"
            "    p_order_id OUT INT\n"
            ")\n"
            "AS\n"
            "    v_cnt INT := 0;\n"
            "BEGIN\n"
            "    SELECT COUNT(1) INTO v_cnt FROM \"testaaa\".\"customers\";\n"
            "    IF p_items_json IS NULL OR DBMS_LOB.GETLENGTH(p_items_json) = 0 THEN\n"
            "        RAISE_APPLICATION_ERROR(-20002, 'empty');\n"
            "    END IF;\n"
            "    p_order_id := NULL;\n"
            "    COMMIT;\n"
            "EXCEPTION\n"
            "    WHEN OTHERS THEN\n"
            "        ROLLBACK;\n"
            "        RAISE;\n"
            "END;");
        QStringList notes;
        auto st = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdl(uspOrder, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, notes, st);
        QVERIFY2(out.contains(QStringLiteral("RESIGNAL;")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("CHAR_LENGTH(p_items_json)")), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("DBMS_LOB"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(st != quesail::DdlConversionStatus::ManualRequired,
                 qPrintable(notes.join(QStringLiteral(" | ")) + QLatin1Char('\n') + out));

        const QString trgDel = QStringLiteral(
            "CREATE OR REPLACE TRIGGER TRG_DEPT_DELETE_CASCADE\n"
            "BEFORE DELETE ON departments\n"
            "FOR EACH ROW\n"
            "DECLARE\n"
            "    v_cnt NUMBER;\n"
            "BEGIN\n"
            "    SELECT COUNT(*) INTO v_cnt FROM departments WHERE parent_id = :OLD.department_id;\n"
            "    IF v_cnt > 0 THEN\n"
            "        RAISE_APPLICATION_ERROR(-20061, 'has children: ' || v_cnt);\n"
            "    END IF;\n"
            "    INSERT INTO dept_delete_log(dept_id, delete_time, db_user)\n"
            "    VALUES (:OLD.department_id, SYSDATE, USER);\n"
            "EXCEPTION\n"
            "    WHEN OTHERS THEN\n"
            "        RAISE;\n"
            "END;");
        QStringList tNotes;
        auto tSt = quesail::DdlConversionStatus::AutoSuccess;
        const QString tOut = quesail::convertObjectDdl(trgDel, quesail::MigrationObjectKind::Trigger, K::Dameng, K::MySQL, tNotes, tSt);
        QVERIFY2(tOut.contains(QStringLiteral("RESIGNAL;")), qPrintable(tOut));
        QVERIFY2(tOut.contains(QStringLiteral("CURRENT_USER()")), qPrintable(tOut));
        QVERIFY2(tOut.contains(QStringLiteral("DECLARE _q_err_msg VARCHAR(128);")), qPrintable(tOut));
        QVERIFY2(tOut.contains(QStringLiteral("SET _q_err_msg = LEFT(")), qPrintable(tOut));
        QVERIFY2(tOut.contains(QStringLiteral("SET MESSAGE_TEXT = _q_err_msg;")), qPrintable(tOut));
        QVERIFY2(tSt != quesail::DdlConversionStatus::ManualRequired,
                 qPrintable(tNotes.join(QStringLiteral(" | ")) + QLatin1Char('\n') + tOut));
        QString err;
        QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(tOut, K::MySQL, &err),
                 qPrintable(QStringLiteral("TRG_DEPT_DELETE_CASCADE failed: %1\n%2").arg(err, tOut)));
    }

    // 5. Named cursor FOR loop + strip FOR UPDATE + ADD_MONTHS + RETURN; + || CASE ... END (#14)
    {
        const QString spBatch = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE SP_BATCH_SALARY_ADJUST(\n"
            "    p_dept_id IN VARCHAR2,\n"
            "    p_dry_run IN BOOLEAN DEFAULT TRUE,\n"
            "    p_result  OUT VARCHAR2\n"
            ")\n"
            "AS\n"
            "    v_adj_cnt NUMBER := 0;\n"
            "    CURSOR c_emp IS\n"
            "        SELECT employee_id, salary FROM employees WHERE dept_id = p_dept_id FOR UPDATE OF salary NOWAIT;\n"
            "BEGIN\n"
            "    IF p_dept_id IS NULL THEN\n"
            "        p_result := 'ERR';\n"
            "        RETURN;\n"
            "    END IF;\n"
            "    FOR r IN c_emp LOOP\n"
            "        IF EXISTS (SELECT 1 FROM salary_history WHERE employee_id = r.employee_id AND effective_date > ADD_MONTHS(SYSDATE, -3)) THEN\n"
            "            CONTINUE;\n"
            "        END IF;\n"
            "        v_adj_cnt := v_adj_cnt + 1;\n"
            "    END LOOP;\n"
            "    p_result := 'ADJ=' || v_adj_cnt || '|DRY=' || CASE WHEN p_dry_run THEN 'Y' ELSE 'N' END;\n"
            "END;");
        QStringList notes;
        auto st = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdl(spBatch, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, notes, st);
        QVERIFY2(!out.contains(QStringLiteral("FOR UPDATE"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("DATE_ADD(")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("_q_proc:")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("LEAVE _q_proc")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("FETCH c_emp INTO")), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("COALESCE(CASE WHEN p_dry_run THEN 'Y' ELSE 'N' END, '')")), qPrintable(out));
    }

    // 6. Scoped NO_DATA_FOUND must not swallow outer MERGE (#15)
    {
        const QString spSync = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE sp_sync_scoped(p_id IN VARCHAR2) AS\n"
            "    v_parent VARCHAR2(100);\n"
            "BEGIN\n"
            "    BEGIN\n"
            "        SELECT parent_id INTO v_parent FROM departments WHERE department_id = p_id;\n"
            "    EXCEPTION\n"
            "        WHEN NO_DATA_FOUND THEN NULL;\n"
            "    END;\n"
            "    MERGE INTO dept_audit_tree t\n"
            "    USING (SELECT p_id AS dept_id FROM DUAL) s\n"
            "    ON (t.dept_id = s.dept_id)\n"
            "    WHEN MATCHED THEN UPDATE SET t.sync_time = SYSDATE;\n"
            "END;");
        QStringList notes;
        auto st = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdl(spSync, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, notes, st);
        QVERIFY2(out.contains(QStringLiteral("WHEN MATCHED THEN")), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("EXCEPTION\n                WHEN MATCHED")), qPrintable(out));
    }

    // 7. Hierarchical view CONNECT BY PRIOR -> WITH RECURSIVE (#9 V_DEPT_SALARY_PANORAMA)
    {
        const QString viewSql = QStringLiteral(
            "CREATE OR REPLACE VIEW V_DEPT_SALARY_PANORAMA AS\n"
            "WITH dept_tree AS (\n"
            "    SELECT department_id, department_name, parent_id, LEVEL AS lvl,\n"
            "           SYS_CONNECT_BY_PATH(department_name, '/') AS path\n"
            "    FROM departments\n"
            "    START WITH parent_id IS NULL\n"
            "    CONNECT BY PRIOR department_id = parent_id\n"
            "), emp_ranked AS (\n"
            "    SELECT dept_id, salary, NTILE(4) OVER (PARTITION BY dept_id ORDER BY salary) AS q\n"
            "    FROM employees\n"
            ")\n"
            "SELECT dt.department_id, dt.lvl, dt.path, COUNT(er.dept_id) AS emp_cnt\n"
            "FROM dept_tree dt LEFT JOIN emp_ranked er ON dt.department_id = er.dept_id\n"
            "GROUP BY dt.department_id, dt.lvl, dt.path");
        QStringList notes;
        auto st = quesail::DdlConversionStatus::AutoSuccess;
        const QString out = quesail::convertObjectDdl(viewSql, quesail::MigrationObjectKind::View, K::Dameng, K::MySQL, notes, st);
        QVERIFY2(!out.trimmed().isEmpty(), qPrintable(notes.join(QStringLiteral(" | "))));
        QVERIFY2(out.contains(QStringLiteral("WITH RECURSIVE"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(out.contains(QStringLiteral("UNION ALL"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("CONNECT BY"), Qt::CaseInsensitive), qPrintable(out));
        QVERIFY2(!out.contains(QStringLiteral("SYS_CONNECT_BY_PATH"), Qt::CaseInsensitive), qPrintable(out));
    }
}
