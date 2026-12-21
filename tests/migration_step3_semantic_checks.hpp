// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "../src/core/migration_engine_internal.hpp"
#include "../src/core/migration_procedural_lower.hpp"
#include "quesail/migration_engine.hpp"

#include <QtTest>

inline void verifyStep3SemanticLoweringAndPackages() {
    using K = quesail::DatabaseKind;

    // 1. SQL-PSM explicit parameterized cursor + %NOTFOUND + LEAVE/ITERATE + numeric FOR + NO_DATA_FOUND + ROWNUM + DBMS_OUTPUT
    {
        const QString explicitCurProc = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE proc_explicit_cursor(\n"
            "    p_dept_id IN VARCHAR2,\n"
            "    p_total OUT NUMBER\n"
            ") AS\n"
            "    v_name VARCHAR2(100);\n"
            "    v_sal NUMBER(10,2);\n"
            "    CURSOR c_emp(p_dept VARCHAR2) IS\n"
            "        SELECT employee_name, salary FROM employees WHERE dept_id = p_dept AND ROWNUM <= 5;\n"
            "BEGIN\n"
            "    p_total := 0;\n"
            "    OPEN c_emp(p_dept_id);\n"
            "    LOOP\n"
            "        FETCH c_emp INTO v_name, v_sal;\n"
            "        EXIT WHEN c_emp%NOTFOUND;\n"
            "        p_total := p_total + NVL(v_sal, 0);\n"
            "        DBMS_OUTPUT.PUT_LINE(v_name);\n"
            "    END LOOP;\n"
            "    CLOSE c_emp;\n"
            "END;");

        for (const K tgt : {K::MySQL, K::OceanBase}) {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(explicitCurProc, quesail::MigrationObjectKind::Procedure, K::Dameng, tgt, notes, st);
            QVERIFY2(!out.trimmed().isEmpty(), qPrintable(notes.join(QLatin1Char('\n'))));
            QVERIFY2(out.contains(QStringLiteral("DECLARE c_emp CURSOR FOR")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("_q_cp_c_emp_p_dept")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("LIMIT 5")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("DECLARE _q_dbg TEXT;")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("LEAVE _q_loop_")), qPrintable(out));
            QVERIFY2(!out.contains(QStringLiteral("ROWNUM"), Qt::CaseInsensitive), qPrintable(out));
            QVERIFY2(!out.contains(QStringLiteral("DBMS_OUTPUT"), Qt::CaseInsensitive), qPrintable(out));
            QString err;
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, tgt, &err),
                     qPrintable(QStringLiteral("explicit cursor compileRoutine failed: %1\n%2").arg(err, out)));
        }

        const QString numForProc = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE proc_num_for(p_sum OUT INT) AS\n"
            "BEGIN\n"
            "    p_sum := 0;\n"
            "    FOR i IN 1..10 LOOP\n"
            "        CONTINUE WHEN i = 3;\n"
            "        p_sum := p_sum + i;\n"
            "    END LOOP;\n"
            "    FOR j IN REVERSE 1..5 LOOP\n"
            "        EXIT WHEN j = 2;\n"
            "        p_sum := p_sum + j;\n"
            "    END LOOP;\n"
            "END;");
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(numForProc, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, notes, st);
            QVERIFY2(out.contains(QStringLiteral("WHILE i <= 10 DO")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("WHILE j >= 1 DO")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("SET i = i + 1;")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("SET j = j - 1;")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("DECLARE i BIGINT;")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("DECLARE j BIGINT;")), qPrintable(out));
        }

        const QString ndfProc = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE proc_ndf(p_id IN INT, p_name OUT VARCHAR2) AS\n"
            "BEGIN\n"
            "    SELECT employee_name INTO p_name FROM employees WHERE employee_id = p_id;\n"
            "EXCEPTION\n"
            "    WHEN NO_DATA_FOUND THEN\n"
            "        p_name := 'UNKNOWN';\n"
            "END;");
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(ndfProc, quesail::MigrationObjectKind::Procedure, K::Dameng, K::MySQL, notes, st);
            QVERIFY2(out.contains(QStringLiteral("DECLARE CONTINUE HANDLER FOR NOT FOUND")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("IF _q_done = 1 THEN")), qPrintable(out));
            QVERIFY2(!out.contains(QStringLiteral("NO_DATA_FOUND"), Qt::CaseInsensitive), qPrintable(out));
            QString err;
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(out, K::MySQL, &err),
                     qPrintable(QStringLiteral("NO_DATA_FOUND compileRoutine failed: %1\n%2").arg(err, out)));
        }
    }

    // 2. Package auto-decomposition for !supportsPackages targets (MySQL & PostgreSQL)
    {
        const QString pkgDdl = QStringLiteral(
            "CREATE OR REPLACE PACKAGE hr_pkg AS\n"
            "    FUNCTION get_bonus(p_sal IN NUMBER) RETURN NUMBER;\n"
            "    PROCEDURE give_raise(p_emp_id IN INT, p_sal IN NUMBER, p_total OUT NUMBER);\n"
            "END hr_pkg;\n"
            "/\n"
            "CREATE OR REPLACE PACKAGE BODY hr_pkg AS\n"
            "    FUNCTION get_bonus(p_sal IN NUMBER) RETURN NUMBER AS\n"
            "    BEGIN\n"
            "        RETURN NVL(p_sal, 0) * 0.1;\n"
            "    END get_bonus;\n"
            "    PROCEDURE give_raise(p_emp_id IN INT, p_sal IN NUMBER, p_total OUT NUMBER) AS\n"
            "    BEGIN\n"
            "        p_total := p_sal + get_bonus(p_sal);\n"
            "    END give_raise;\n"
            "END hr_pkg;");

        // MySQL
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(pkgDdl, quesail::MigrationObjectKind::Package, K::Dameng, K::MySQL, notes, st);
            QVERIFY2(out.contains(QStringLiteral("hr_pkg__get_bonus")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("hr_pkg__give_raise")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("hr_pkg__get_bonus(p_sal)")), qPrintable(out));
            const QStringList stmts = quesail::splitExecutableStatements(out, quesail::MigrationObjectKind::Package, K::MySQL);
            QCOMPARE(stmts.size(), 2);
            QString err1, err2;
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(stmts[0], K::MySQL, &err1),
                     qPrintable(QStringLiteral("pkg member 0 failed: %1\n%2").arg(err1, stmts[0])));
            QVERIFY2(quesail::migration_proc::validateTargetRoutineDdl(stmts[1], K::MySQL, &err2),
                     qPrintable(QStringLiteral("pkg member 1 failed: %1\n%2").arg(err2, stmts[1])));
        }

        // PostgreSQL
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(pkgDdl, quesail::MigrationObjectKind::Package, K::Dameng, K::PostgreSQL, notes, st);
            QVERIFY2(out.contains(QStringLiteral("hr_pkg__get_bonus")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("hr_pkg__give_raise")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("LANGUAGE plpgsql")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("COALESCE(")), qPrintable(out));
            const QStringList stmts = quesail::splitExecutableStatements(out, quesail::MigrationObjectKind::Package, K::PostgreSQL);
            QCOMPARE(stmts.size(), 2);
        }

        // Spec-only package (forward declarations only) -> Skippable
        {
            const QString specOnly = QStringLiteral(
                "CREATE OR REPLACE PACKAGE util_pkg AS\n"
                "    PROCEDURE ping;\n"
                "END util_pkg;");
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(specOnly, quesail::MigrationObjectKind::Package, K::Dameng, K::MySQL, notes, st);
            QVERIFY(out.trimmed().isEmpty());
            QCOMPARE(st, quesail::DdlConversionStatus::Skippable);
        }

        // Oracle/Dameng native package target -> untouched
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(pkgDdl, quesail::MigrationObjectKind::Package, K::Dameng, K::Oracle, notes, st);
            QVERIFY2(out.contains(QStringLiteral("PACKAGE")), qPrintable(out));
            QVERIFY2(!out.contains(QStringLiteral("hr_pkg__get_bonus")), qPrintable(out));
        }
    }

    // 3. Bidirectional symmetry: PL/pgSQL targets & T-SQL sources
    {
        // Dameng -> PostgreSQL / Kingbase procedure
        const QString plsqlToPg = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE audit_user(p_id IN VARCHAR2) AS\n"
            "    v_name VARCHAR2(100);\n"
            "BEGIN\n"
            "    SELECT NVL(name, 'anon') INTO v_name FROM users WHERE id = p_id AND ROWNUM <= 1;\n"
            "    DBMS_OUTPUT.PUT_LINE(v_name);\n"
            "    IF v_name = '' THEN\n"
            "        RAISE_APPLICATION_ERROR(-20001, 'empty name');\n"
            "    END IF;\n"
            "END;");
        for (const K tgt : {K::PostgreSQL, K::Kingbase}) {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(plsqlToPg, quesail::MigrationObjectKind::Procedure, K::Dameng, tgt, notes, st);
            QVERIFY2(out.contains(QStringLiteral("LANGUAGE plpgsql")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("COALESCE(")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("RAISE NOTICE")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("RAISE EXCEPTION")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("LIMIT 1")), qPrintable(out));
        }

        // Dameng multi-event trigger -> PostgreSQL
        const QString multiTrg = QStringLiteral(
            "CREATE OR REPLACE TRIGGER trg_emp_audit\n"
            "AFTER INSERT OR UPDATE OR DELETE ON employees\n"
            "FOR EACH ROW\n"
            "BEGIN\n"
            "    IF INSERTING THEN\n"
            "        INSERT INTO audit_log(action, ts) VALUES ('I', SYSDATE);\n"
            "    ELSIF UPDATING THEN\n"
            "        INSERT INTO audit_log(action, ts) VALUES ('U', SYSDATE);\n"
            "    ELSIF DELETING THEN\n"
            "        INSERT INTO audit_log(action, ts) VALUES ('D', SYSDATE);\n"
            "    END IF;\n"
            "END;");
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(multiTrg, quesail::MigrationObjectKind::Trigger, K::Dameng, K::PostgreSQL, notes, st);
            QVERIFY2(out.contains(QStringLiteral("TG_OP = 'INSERT'")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("TG_OP = 'UPDATE'")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("TG_OP = 'DELETE'")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("CURRENT_TIMESTAMP")), qPrintable(out));
        }

        // MySQL SQL-PSM -> PostgreSQL
        const QString mysqlToPg = QStringLiteral(
            "CREATE PROCEDURE p_check(IN p_x INT)\n"
            "BEGIN\n"
            "    DECLARE v_y INT DEFAULT 0;\n"
            "    SET v_y = IFNULL(p_x, 0);\n"
            "    IF v_y < 0 THEN\n"
            "        SIGNAL SQLSTATE '45000' SET MESSAGE_TEXT = 'bad value';\n"
            "    ELSEIF v_y = 0 THEN\n"
            "        SET v_y = 1;\n"
            "    END IF;\n"
            "END;");
        {
            QStringList notes;
            auto st = quesail::DdlConversionStatus::AutoSuccess;
            const QString out = quesail::convertObjectDdl(mysqlToPg, quesail::MigrationObjectKind::Procedure, K::MySQL, K::PostgreSQL, notes, st);
            QVERIFY2(out.contains(QStringLiteral("DECLARE")), qPrintable(out));
            const int declPos = out.indexOf(QStringLiteral("v_y INT"));
            const int beginPos = out.indexOf(QStringLiteral("BEGIN"));
            QVERIFY2(declPos > 0 && beginPos > declPos, qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("COALESCE(")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("ELSIF")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("RAISE EXCEPTION")), qPrintable(out));
            QVERIFY2(out.contains(QStringLiteral("v_y := 1;")), qPrintable(out));
        }

        // SQL Server T-SQL -> MySQL & PostgreSQL
        const QString tsqlProc = QStringLiteral(
            "CREATE PROCEDURE dbo.sp_count_orders\n"
            "AS\n"
            "BEGIN\n"
            "    SET NOCOUNT ON;\n"
            "    DECLARE @cnt INT = 0;\n"
            "    SELECT TOP 5 @cnt = ISNULL(COUNT(*), 0) FROM orders;\n"
            "    IF @cnt > 0\n"
            "    BEGIN\n"
            "        SET @cnt = @cnt + 1;\n"
            "    END\n"
            "END;");
        {
            QStringList myNotes;
            auto mySt = quesail::DdlConversionStatus::AutoSuccess;
            const QString myOut = quesail::convertObjectDdl(tsqlProc, quesail::MigrationObjectKind::Procedure, K::SQLServer, K::MySQL, myNotes, mySt);
            QVERIFY2(!myOut.contains(QStringLiteral("NOCOUNT"), Qt::CaseInsensitive), qPrintable(myOut));
            QVERIFY2(myOut.contains(QStringLiteral("v_cnt")), qPrintable(myOut));
            QVERIFY2(myOut.contains(QStringLiteral("COALESCE(")) || myOut.contains(QStringLiteral("IFNULL(")), qPrintable(myOut));
            QVERIFY2(myOut.contains(QStringLiteral("END IF;")), qPrintable(myOut));

            QStringList pgNotes;
            auto pgSt = quesail::DdlConversionStatus::AutoSuccess;
            const QString pgOut = quesail::convertObjectDdl(tsqlProc, quesail::MigrationObjectKind::Procedure, K::SQLServer, K::PostgreSQL, pgNotes, pgSt);
            QVERIFY2(!pgOut.contains(QStringLiteral("NOCOUNT"), Qt::CaseInsensitive), qPrintable(pgOut));
            QVERIFY2(pgOut.contains(QStringLiteral("v_cnt")), qPrintable(pgOut));
            QVERIFY2(pgOut.contains(QStringLiteral("COALESCE(")), qPrintable(pgOut));
            QVERIFY2(pgOut.contains(QStringLiteral("LIMIT 5")), qPrintable(pgOut));
            QVERIFY2(pgOut.contains(QStringLiteral("END IF;")), qPrintable(pgOut));
        }
    }
}
