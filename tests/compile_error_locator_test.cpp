// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/compile_error_locator.hpp"
#include "../apps/desktop/editor.hpp"
#include "../apps/desktop/source_pane.hpp"
#include "../apps/desktop/trigger_header_bar.hpp"

#include <QApplication>
#include <QLabel>
#include <QTextCursor>
#include <QtTest>

using quesail::CatalogNode;
using quesail::ConnectionProfile;
using quesail::DatabaseKind;
using quesail::SourceDefinition;
using quesail::ui::CompileErrorCalibrationContext;
using quesail::ui::applyPendingSourcePaneJump;
using quesail::ui::calibrateCompileErrorLocation;
using quesail::ui::extractCompileErrorTokens;
using quesail::ui::isPostgresPlPgSqlBodyRelativeError;
using quesail::ui::scheduleSourcePaneLocationJump;

class CompileErrorLocatorTest final : public QObject {
    Q_OBJECT

private slots:
    void extractTokensAcrossDialects() {
        const QStringList dm = extractCompileErrorTokens(
            QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]"));
        QVERIFY(dm.contains(QStringLiteral("T_EMP_IDS")));

        const QStringList ora = extractCompileErrorTokens(
            QStringLiteral("PLS-00201: identifier 'V_TOTAL' must be declared\nORA-00904: \"BAD_COL\": invalid identifier"));
        QVERIFY(ora.contains(QStringLiteral("BAD_COL")));
        QVERIFY(ora.contains(QStringLiteral("V_TOTAL")));

        const QStringList pg = extractCompileErrorTokens(
            QStringLiteral("ERROR: column \"missing_col\" does not exist"));
        QVERIFY(pg.contains(QStringLiteral("missing_col")));

        const QStringList mssql = extractCompileErrorTokens(
            QStringLiteral("Invalid object name 'dbo.legacy_tbl'"));
        QVERIFY(mssql.contains(QStringLiteral("dbo.legacy_tbl")));
        QVERIFY(mssql.contains(QStringLiteral("legacy_tbl")));

        const QStringList mysql = extractCompileErrorTokens(
            QStringLiteral("Unknown column `bad_col` in 'field list'"));
        QVERIFY(mysql.contains(QStringLiteral("bad_col")));

        const QStringList noisy = extractCompileErrorTokens(
            QStringLiteral("ERROR: [SQL] \"INVALID\" 'ERROR' `SYNTAX` [LINE]"));
        QVERIFY(noisy.isEmpty());
    }

    void damengBracketTokenCalibrationAndCommentSkipping() {
        QStringList lines;
        for (int i = 1; i <= 21; ++i)
            lines << QStringLiteral("-- padding line %1").arg(i);
        lines << QStringLiteral("    -- T_EMP_IDS comment must be skipped");     // line 22
        lines << QStringLiteral("    v_cnt INT := 0;");                          // line 23 (reported)
        lines << QStringLiteral("    v_msg VARCHAR(32) := 'T_EMP_IDS';");        // line 24 (string literal)
        lines << QStringLiteral("    TYPE t_list IS TABLE OF T_EMP_IDS;");       // line 25 (actual target)
        for (int i = 26; i <= 39; ++i)
            lines << QStringLiteral("    v_x%1 INT := %1;").arg(i);
        lines << QStringLiteral("    v_other T_EMP_IDS;");                       // line 40 (outside window)

        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::Dameng;
        ctx.objectKind = QStringLiteral("procedure");
        ctx.editorText = lines.join(QLatin1Char('\n'));
        ctx.fullDdlText = ctx.editorText;
        ctx.errorText = QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]");

        const auto loc = calibrateCompileErrorLocation(23, 0, ctx);
        QCOMPARE(loc.line, 25);
        QCOMPARE(loc.column, 29); // 1-based column of T_EMP_IDS on line 25
        QCOMPARE(loc.highlightLength, int(QStringLiteral("T_EMP_IDS").size()));
        QCOMPARE(loc.matchedToken, QStringLiteral("T_EMP_IDS"));
        QVERIFY(!loc.requiresFullDdlMode);
    }

    void damengLeadingBlankLinesAndDebugSqlOffset() {
        const QString serverDebug = QStringLiteral(
            "PROCEDURE P_TEST AS\n"
            "BEGIN\n"
            "    NULL;\n"
            "    SELECT 1;\n"
            "END;");
        const QString editorText = QStringLiteral(
            "\n"
            "\n"
            "CREATE OR REPLACE\n"
            "PROCEDURE P_TEST AS\n"
            "BEGIN\n"
            "    NULL;\n"
            "    SELECT 1;\n"
            "END;");

        // With serverDebugSql, line 4 in ALL_SOURCE maps to line 7 in editorText (+3 delta)
        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::Dameng;
        ctx.objectKind = QStringLiteral("procedure");
        ctx.editorText = editorText;
        ctx.fullDdlText = editorText;
        ctx.serverDebugSql = serverDebug;
        ctx.errorText = QStringLiteral("第4 行附近出现错误: 语法错误");

        const auto loc = calibrateCompileErrorLocation(4, 0, ctx);
        QCOMPARE(loc.line, 7);
        QCOMPARE(loc.highlightLength, 0);

        // Without serverDebugSql, leading blank lines offset applies (+2)
        ctx.serverDebugSql.clear();
        const auto locBlank = calibrateCompileErrorLocation(4, 0, ctx);
        QCOMPARE(locBlank.line, 6);
    }

    void multiErrorScopesTokensToClickedLine() {
        QStringList lines;
        for (int i = 1; i <= 9; ++i)
            lines << QStringLiteral("    -- pad %1").arg(i);
        lines << QStringLiteral("    v_a := FOO;");   // line 10
        for (int i = 11; i <= 23; ++i)
            lines << QStringLiteral("    -- pad %1").arg(i);
        lines << QStringLiteral("    v_b := FOO;");   // line 24 (should NOT match when clicking line 25 BAR)
        lines << QStringLiteral("    v_c := 0;");     // line 25 (reported for BAR)
        lines << QStringLiteral("    v_d := BAR;");   // line 26 (actual BAR)

        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::Dameng;
        ctx.objectKind = QStringLiteral("procedure");
        ctx.editorText = lines.join(QLatin1Char('\n'));
        ctx.fullDdlText = ctx.editorText;
        ctx.errorText = QStringLiteral(
            "第10 行附近出现错误:\n"
            "无效的变量名[FOO]\n"
            "第25 行附近出现错误:\n"
            "无效的变量名[BAR]");

        const auto loc = calibrateCompileErrorLocation(25, 0, ctx);
        QCOMPARE(loc.line, 26);
        QCOMPARE(loc.matchedToken, QStringLiteral("BAR"));
    }

    void oraclePlsAndOraTokenCalibration() {
        const QString sql = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE p_ora AS\n"
            "BEGIN\n"
            "    /* V_TOTAL ignored in block comment */\n"
            "    SELECT BAD_COL INTO V_TOTAL FROM dual;\n"
            "END;");

        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::Oracle;
        ctx.objectKind = QStringLiteral("procedure");
        ctx.editorText = sql;
        ctx.fullDdlText = sql;

        ctx.errorText = QStringLiteral("PLS-00201: identifier 'V_TOTAL' must be declared");
        const auto plsLoc = calibrateCompileErrorLocation(2, 0, ctx);
        QCOMPARE(plsLoc.line, 4);
        QCOMPARE(plsLoc.matchedToken, QStringLiteral("V_TOTAL"));
        QCOMPARE(plsLoc.highlightLength, int(QStringLiteral("V_TOTAL").size()));

        ctx.errorText = QStringLiteral("ORA-00904: \"BAD_COL\": invalid identifier");
        const auto oraLoc = calibrateCompileErrorLocation(3, 0, ctx);
        QCOMPARE(oraLoc.line, 4);
        QCOMPARE(oraLoc.matchedToken, QStringLiteral("BAD_COL"));
    }

    void postgresPlPgSqlBodyOffsetVsAbsoluteDdlLine() {
        const QString sql = QStringLiteral(
            "CREATE OR REPLACE FUNCTION public.calc()\n"
            "RETURNS int\n"
            "LANGUAGE plpgsql\n"
            "AS $function$\n"
            "DECLARE\n"
            "    v_x int := 0;\n"
            "BEGIN\n"
            "    v_x := missing_var + 1;\n"
            "    RETURN v_x;\n"
            "END;\n"
            "$function$;");

        const QString plpgsqlErr = QStringLiteral(
            "ERROR: column \"missing_var\" does not exist\n"
            "CONTEXT: PL/pgSQL function public.calc() line 4 at assignment");
        QVERIFY(isPostgresPlPgSqlBodyRelativeError(plpgsqlErr));

        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::PostgreSQL;
        ctx.objectKind = QStringLiteral("function");
        ctx.editorText = sql;
        ctx.fullDdlText = sql;
        ctx.errorText = plpgsqlErr;

        const auto bodyLoc = calibrateCompileErrorLocation(4, 0, ctx);
        QCOMPARE(bodyLoc.line, 8);
        QCOMPARE(bodyLoc.matchedToken, QStringLiteral("missing_var"));

        const QString ddlErr = QStringLiteral(
            "ERROR: syntax error at or near \"BADTOK\"\n"
            "LINE 2: BADTOK int");
        QVERIFY(!isPostgresPlPgSqlBodyRelativeError(ddlErr));

        ctx.errorText = ddlErr;
        const auto ddlLoc = calibrateCompileErrorLocation(2, 0, ctx);
        QCOMPARE(ddlLoc.line, 2);
        QCOMPARE(ddlLoc.highlightLength, 0);
    }

    void sqlServerTokenFallbackWithoutLineNumber() {
        const QString sql = QStringLiteral(
            "CREATE PROCEDURE dbo.sp_demo AS\n"
            "BEGIN\n"
            "    -- legacy_flag comment\n"
            "    SELECT legacy_flag FROM dbo.orders;\n"
            "END;");

        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::SQLServer;
        ctx.objectKind = QStringLiteral("procedure");
        ctx.editorText = sql;
        ctx.fullDdlText = sql;
        ctx.errorText = QStringLiteral("Invalid column name 'legacy_flag'");

        const auto loc = calibrateCompileErrorLocation(0, 0, ctx);
        QCOMPARE(loc.line, 4);
        QCOMPARE(loc.column, 12);
        QCOMPARE(loc.matchedToken, QStringLiteral("legacy_flag"));
        QCOMPARE(loc.highlightLength, int(QStringLiteral("legacy_flag").size()));
    }

    void viewHeaderBodyRelativeCalibration() {
        const QString sql = QStringLiteral(
            "CREATE OR REPLACE VIEW demo.v_orders AS\n"
            "SELECT\n"
            "    o.id,\n"
            "    o.bad_col\n"
            "FROM demo.orders o;");

        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::Dameng;
        ctx.objectKind = QStringLiteral("view");
        ctx.editorText = sql;
        ctx.fullDdlText = sql;
        ctx.errorText = QStringLiteral("第3 行附近出现错误: 无效的列名[bad_col]");

        const auto loc = calibrateCompileErrorLocation(3, 0, ctx);
        QCOMPARE(loc.line, 4);
        QCOMPARE(loc.matchedToken, QStringLiteral("bad_col"));
    }

    void triggerBodyModeAndHeaderAutoSwitch() {
        const QString fullDdl = QStringLiteral(
            "CREATE OR REPLACE TRIGGER \"demo\".\"TRG_AUDIT\"\n"
            "BEFORE INSERT ON \"demo\".\"MISSING_TBL\"\n"
            "FOR EACH ROW\n"
            "BEGIN\n"
            "    v_x := BAD_BODY_VAR;\n"
            "END;");
        const QString bodyText = QStringLiteral(
            "BEGIN\n"
            "    v_x := BAD_BODY_VAR;\n"
            "END;");

        // Error in trigger body -> stays in body mode, subtracts 3 header lines
        CompileErrorCalibrationContext ctx;
        ctx.driver = DatabaseKind::Oracle;
        ctx.objectKind = QStringLiteral("trigger");
        ctx.fullDdlText = fullDdl;
        ctx.editorText = bodyText;
        ctx.triggerBodyMode = true;
        ctx.errorText = QStringLiteral("PLS-00201: identifier 'BAD_BODY_VAR' must be declared");

        const auto bodyLoc = calibrateCompileErrorLocation(5, 0, ctx);
        QCOMPARE(bodyLoc.line, 2);
        QCOMPARE(bodyLoc.matchedToken, QStringLiteral("BAD_BODY_VAR"));
        QVERIFY(!bodyLoc.requiresFullDdlMode);

        // Error in trigger header -> requests switching back to full DDL mode
        ctx.errorText = QStringLiteral("ORA-00942: table or view \"MISSING_TBL\" does not exist");
        const auto headerLoc = calibrateCompileErrorLocation(2, 0, ctx);
        QCOMPARE(headerLoc.line, 2);
        QCOMPARE(headerLoc.matchedToken, QStringLiteral("MISSING_TBL"));
        QVERIFY(headerLoc.requiresFullDdlMode);

        // Verify SourcePane::jumpToSourceLocation switches TriggerHeaderBar out of body mode
        ConnectionProfile profile;
        profile.id = QStringLiteral("ora-trg");
        profile.name = QStringLiteral("ORA");
        profile.driver = DatabaseKind::Oracle;
        CatalogNode node;
        node.kind = QStringLiteral("trigger");
        node.schema = QStringLiteral("demo");
        node.object = node.name = QStringLiteral("TRG_AUDIT");

        SourcePane pane(profile, node, true);
        SourceDefinition def;
        def.node = node;
        def.exists = true;
        def.sql = fullDdl;
        pane.acceptDefinition(def);

        auto *headerBar = pane.findChild<TriggerHeaderBar *>();
        QVERIFY(headerBar != nullptr);
        if (headerBar->isBodyEditable()) {
            headerBar->setBodyMode(true);
            QVERIFY(headerBar->isBodyMode());
            QVERIFY(pane.jumpToSourceLocation(2, 0, ctx.errorText));
            QVERIFY(!headerBar->isBodyMode());
            QCOMPARE(pane.editor->textCursor().selectedText(), QStringLiteral("MISSING_TBL"));
        } else {
            QVERIFY(pane.jumpToSourceLocation(2, 0, ctx.errorText));
            QCOMPARE(pane.editor->textCursor().selectedText(), QStringLiteral("MISSING_TBL"));
        }
    }

    void sourcePaneJumpSelectsTokenAndWarnsWhenDirty() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-test");
        profile.name = QStringLiteral("DM");
        profile.driver = DatabaseKind::Dameng;
        CatalogNode node;
        node.kind = QStringLiteral("procedure");
        node.schema = QStringLiteral("demo001");
        node.object = node.name = QStringLiteral("P_SYNC");

        QStringList lines;
        for (int i = 1; i <= 21; ++i)
            lines << QStringLiteral("-- pad %1").arg(i);
        lines << QStringLiteral("    -- T_EMP_IDS comment");
        lines << QStringLiteral("    v_cnt INT := 0;");
        lines << QStringLiteral("    TYPE t_list IS TABLE OF T_EMP_IDS;");
        lines << QStringLiteral("END;");

        SourcePane pane(profile, node, true);
        SourceDefinition def;
        def.node = node;
        def.exists = true;
        def.sql = lines.join(QLatin1Char('\n'));
        pane.acceptDefinition(def);

        // Clean state: selects exact token without dirty warning
        const QString err = QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]");
        QVERIFY(pane.jumpToSourceLocation(23, 0, err));
        QCOMPARE(pane.editor->textCursor().selectedText(), QStringLiteral("T_EMP_IDS"));
        QCOMPARE(pane.editor->textCursor().blockNumber() + 1, 24);
        const QString dirtyWarn = QStringLiteral("本地源码有未保存修改，服务器报错行号可能与当前内容存在偏移");
        QVERIFY(!pane.message->text().contains(dirtyWarn));

        // Dirty state: warns once and does not duplicate on repeated jumps
        pane.editor->setPlainText(pane.editor->toPlainText() + QStringLiteral("\n-- user edit"));
        QVERIFY(pane.dirty());
        QVERIFY(pane.jumpToSourceLocation(23, 0, err));
        QCOMPARE(pane.editor->textCursor().selectedText(), QStringLiteral("T_EMP_IDS"));
        QVERIFY(pane.message->text().contains(dirtyWarn));
        const int countBefore = pane.message->text().count(dirtyWarn);
        QVERIFY(pane.jumpToSourceLocation(23, 0, err));
        QCOMPARE(pane.message->text().count(dirtyWarn), countBefore);
    }

    void scheduledJumpPreservesErrorContextUntilLoaded() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("mssql-test");
        profile.name = QStringLiteral("MSSQL");
        profile.driver = DatabaseKind::SQLServer;
        CatalogNode node;
        node.kind = QStringLiteral("procedure");
        node.schema = QStringLiteral("dbo");
        node.object = node.name = QStringLiteral("sp_demo");

        SourcePane pane(profile, node, true);
        pane.loaded = false;
        scheduleSourcePaneLocationJump(&pane, 0, 0, QStringLiteral("Invalid column name 'legacy_flag'"));

        SourceDefinition def;
        def.node = node;
        def.exists = true;
        def.sql = QStringLiteral(
            "CREATE PROCEDURE dbo.sp_demo AS\n"
            "BEGIN\n"
            "    SELECT legacy_flag FROM dbo.orders;\n"
            "END;");
        pane.acceptDefinition(def);
        applyPendingSourcePaneJump(&pane);
        QCoreApplication::processEvents();
        QCOMPARE(pane.editor->textCursor().selectedText(), QStringLiteral("legacy_flag"));
        QCOMPARE(pane.editor->textCursor().blockNumber() + 1, 3);
    }
};

QTEST_MAIN(CompileErrorLocatorTest)
#include "compile_error_locator_test.moc"
