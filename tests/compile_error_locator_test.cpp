// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/batch_compile_controls.hpp"
#include "../apps/desktop/batch_compile_pane.hpp"
#include "../apps/desktop/catalog_surface_spec.hpp"
#include "../apps/desktop/compile_error_locator.hpp"
#include "../apps/desktop/connection_controller.hpp"
#include "../apps/desktop/data_compare_pane.hpp"
#include "../apps/desktop/data_generator_pane.hpp"
#include "../apps/desktop/data_transfer_pane.hpp"
#include "../apps/desktop/dictionary_wizard.hpp"
#include "../apps/desktop/editor.hpp"
#include "../apps/desktop/fulltext_data_search_pane.hpp"
#include "../apps/desktop/pii_compliance_pane.hpp"
#include "../apps/desktop/referential_subset_pane.hpp"
#include "../apps/desktop/save_result_as_table_dialog.hpp"
#include "../apps/desktop/schema_compare_pane.hpp"
#include "../apps/desktop/scope_cascade_controller.hpp"
#include "../apps/desktop/scope_catalog_service.hpp"
#include "../apps/desktop/source_pane.hpp"
#include "../apps/desktop/storage_waste_pane.hpp"
#include "../apps/desktop/visual_query_builder_pane.hpp"
#include "quesail/credentials.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/secret_store.hpp"
#include "../apps/desktop/trigger_header_bar.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sql/compiler/conversion.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QLabel>
#include <QTemporaryDir>
#include <QTextCursor>
#include <QToolButton>
#include <QtTest>

using quesail::CatalogNode;
using quesail::ConnectionProfile;
using quesail::DatabaseKind;
using quesail::SourceDefinition;
using quesail::ui::CompileErrorCalibrationContext;
using quesail::ui::PackageCompileErrorTarget;
using quesail::ui::applyPendingSourcePaneJump;
using quesail::ui::calibrateCompileErrorLocation;
using quesail::ui::choosePackageSplitErrorTarget;
using quesail::ui::extractCompileErrorTokens;
using quesail::ui::formatCompactCompileErrorLine;
using quesail::ui::inferPackageCompileErrorTarget;
using quesail::ui::isPostgresPlPgSqlBodyRelativeError;
using quesail::ui::schedulePackageSplitLocationJump;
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

    void compactErrorLineAndBatchRowSummary() {
        const QString err = QStringLiteral("第22 行附近出现错误:\n无效的变量名[SYNC_FLAG]\n");
        QCOMPARE(formatCompactCompileErrorLine(err, 2),
                 QStringLiteral("第22 行附近出现错误: 无效的变量名[SYNC_FLAG]"));

        quesail::ui::BatchCompileRow row;
        row.attempted = true;
        row.succeeded = false;
        row.error = err;
        QCOMPARE(quesail::ui::batchCompileFirstLineSummary(row),
                 QStringLiteral("第22 行附近出现错误: 无效的变量名[SYNC_FLAG]"));

        CatalogNode n1;
        n1.kind = QStringLiteral("procedure");
        n1.schema = QStringLiteral("demo002");
        n1.object = n1.name = QStringLiteral("DEPT_DEEP_AUDIT");
        const auto doc = quesail::ui::buildBatchCompileSummaryDocument(
            1, 0, 1, false,
            {{n1, QStringLiteral("demo002.DEPT_DEEP_AUDIT"), QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]")}});
        const QStringList outLines = doc.text.split(QLatin1Char('\n'));
        QCOMPARE(outLines.size(), 2);
        QCOMPARE(outLines.at(1),
                 QStringLiteral("\u00D7 demo002.DEPT_DEEP_AUDIT: 第23 行附近出现错误: 非法的基类名[T_EMP_IDS]"));
        QCOMPARE(doc.blockTargets.value(1).line, 23);
    }

    void packageCompileErrorTargetInferenceAndDualPaneChoice() {
        QCOMPARE(inferPackageCompileErrorTarget(QStringLiteral("package"), QStringLiteral("[包头]\n第3 行错误")),
                 PackageCompileErrorTarget::Spec);
        QCOMPARE(inferPackageCompileErrorTarget(QStringLiteral("package"), QStringLiteral("[包体]\n第23 行错误")),
                 PackageCompileErrorTarget::Body);
        QCOMPARE(inferPackageCompileErrorTarget(QStringLiteral("package"), QStringLiteral("PACKAGE BODY error line 10")),
                 PackageCompileErrorTarget::Body);
        QCOMPARE(inferPackageCompileErrorTarget(QStringLiteral("packageBody"), QStringLiteral("第12 行错误")),
                 PackageCompileErrorTarget::Body);
        QCOMPARE(inferPackageCompileErrorTarget(QStringLiteral("packageSpec"), QStringLiteral("第2 行错误")),
                 PackageCompileErrorTarget::Spec);
        QCOMPARE(inferPackageCompileErrorTarget(QStringLiteral("package"), QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]")),
                 PackageCompileErrorTarget::Auto);

        const QString specSql = QStringLiteral(
            "CREATE OR REPLACE PACKAGE demo001.PKG_AUDIT AS\n"
            "  PROCEDURE p_run;\n"
            "END PKG_AUDIT;");
        QStringList bodyLines;
        bodyLines << QStringLiteral("CREATE OR REPLACE PACKAGE BODY demo001.PKG_AUDIT AS");
        for (int i = 2; i <= 22; ++i)
            bodyLines << QStringLiteral("  -- pad %1").arg(i);
        bodyLines << QStringLiteral("  v_ids T_EMP_IDS;"); // line 23
        for (int i = 24; i <= 30; ++i)
            bodyLines << QStringLiteral("  -- pad %1").arg(i);
        bodyLines << QStringLiteral("END PKG_AUDIT;");
        const QString bodySql = bodyLines.join(QLatin1Char('\n'));

        CompileErrorCalibrationContext specCtx;
        specCtx.driver = DatabaseKind::Dameng;
        specCtx.objectKind = QStringLiteral("packageSpec");
        specCtx.editorText = specSql;
        specCtx.fullDdlText = specSql;

        CompileErrorCalibrationContext bodyCtx;
        bodyCtx.driver = DatabaseKind::Dameng;
        bodyCtx.objectKind = QStringLiteral("packageBody");
        bodyCtx.editorText = bodySql;
        bodyCtx.fullDdlText = bodySql;

        // Token match chooses Body.
        QCOMPARE(choosePackageSplitErrorTarget(
                     QStringLiteral("package"), 23, 0,
                     QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]"),
                     specCtx, bodyCtx, true),
                 PackageCompileErrorTarget::Body);
        // Line count > spec lines chooses Body even without token.
        QCOMPARE(choosePackageSplitErrorTarget(
                     QStringLiteral("package"), 25, 0,
                     QStringLiteral("第25 行附近出现错误: 语法错误"),
                     specCtx, bodyCtx, true),
                 PackageCompileErrorTarget::Body);

        // End-to-end PackageSplitPane deferred jump selects Body and highlights T_EMP_IDS.
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-pkg");
        profile.name = QStringLiteral("DM");
        profile.driver = DatabaseKind::Dameng;
        CatalogNode specNode;
        specNode.kind = QStringLiteral("packageSpec");
        specNode.schema = QStringLiteral("demo001");
        specNode.object = specNode.name = QStringLiteral("PKG_AUDIT");
        CatalogNode bodyNode = specNode;
        bodyNode.kind = QStringLiteral("packageBody");

        auto *specPane = new SourcePane(profile, specNode, true);
        auto *bodyPane = new SourcePane(profile, bodyNode, true);
        specPane->loaded = false;
        bodyPane->loaded = false;
        PackageSplitPane split(specPane, bodyPane);
        schedulePackageSplitLocationJump(
            &split, QStringLiteral("package"), 23, 0,
            QStringLiteral("第23 行附近出现错误:\n非法的基类名[T_EMP_IDS]"));

        SourceDefinition specDef; specDef.node = specNode; specDef.exists = true; specDef.sql = specSql;
        SourceDefinition bodyDef; bodyDef.node = bodyNode; bodyDef.exists = true; bodyDef.sql = bodySql;
        specPane->acceptDefinition(specDef);
        bodyPane->acceptDefinition(bodyDef);
        QCoreApplication::processEvents();
        QVERIFY(split.activeEditor() == bodyPane);
        QCOMPARE(bodyPane->editor->textCursor().blockNumber() + 1, 23);
        QCOMPARE(bodyPane->editor->textCursor().selectedText(), QStringLiteral("T_EMP_IDS"));
    }

    void damengEmptySchemaMetadataValidatesProcedureSelect() {
        auto snap = std::make_shared<quesail::MetadataSnapshot>();
        snap->profileId = QStringLiteral("dm-empty");
        snap->driver = DatabaseKind::Dameng;
        snap->database = QStringLiteral("DM");
        snap->schema = QStringLiteral("dm000");
        snap->searchPath = QStringList{QStringLiteral("DM000")};
        snap->caseSensitive = true;
        snap->verified = true;
        snap->tablesComplete = true;
        snap->columnsComplete = true;
        snap->refreshedMs = QDateTime::currentMSecsSinceEpoch();

        quesail::MetadataCatalog catalog(snap);
        quesail::sql::compiler::NameResolutionContext ctx;
        ctx.database = "DM";
        ctx.schema = "dm000";
        ctx.dialect = quesail::sql::compiler::Dialect::Oracle;
        QVERIFY(catalog.tableLookupComplete(ctx, {"abc"}));

        quesail::sql::compiler::LanguageOptions opts;
        opts.extension = quesail::sql::compiler::SqlExtension::Dameng;
        const std::string procSql =
            "CREATE OR REPLACE PROCEDURE \"dm000\".\"NEW_PROCEDURE\"(p_value IN NUMBER) AS\n"
            "BEGIN\n"
            "  select * from abc;\n"
            "END;";
        const auto res = quesail::sql::compiler::checkSqlScript(
            quesail::sql::compiler::Dialect::Oracle, procSql, opts, &catalog, ctx);
        bool sawUnknownTable = false;
        for (const auto &d : res.diagnostics) {
            if (d.code == quesail::sql::compiler::DiagnosticCode::UnknownTable)
                sawUnknownTable = true;
        }
        QVERIFY(sawUnknownTable);
    }

    void sourcePaneDebouncedTextEditUpdatesDirtyState() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-debounce");
        profile.name = QStringLiteral("DM");
        profile.driver = DatabaseKind::Dameng;
        CatalogNode node;
        node.kind = QStringLiteral("procedure");
        node.schema = QStringLiteral("dm000");
        node.object = node.name = QStringLiteral("NEW_PROCEDURE");

        SourcePane pane(profile, node, true);
        SourceDefinition def;
        def.node = node;
        def.exists = true;
        def.sql = QStringLiteral("CREATE OR REPLACE PROCEDURE \"dm000\".\"NEW_PROCEDURE\" AS\nBEGIN\n  NULL;\nEND;");
        pane.acceptDefinition(def);
        QVERIFY(!pane.dirty());
        QVERIFY(!pane.save->isEnabled());

        pane.editor->setPlainText(def.sql + QStringLiteral("\n-- edited"));
        QVERIFY(pane.dirty());
        QTest::qWait(180);
        QVERIFY(pane.save->isEnabled());
        QVERIFY(pane.tabTitle().endsWith(QLatin1Char('*')));
    }

    void sourcePaneBottomLeftStatusBarAndCompileTones() {
        ConnectionProfile profile;
        profile.id = QStringLiteral("dm-status");
        profile.name = QStringLiteral("DM");
        profile.driver = DatabaseKind::Dameng;
        CatalogNode node;
        node.kind = QStringLiteral("procedure");
        node.schema = QStringLiteral("dm000");
        node.object = node.name = QStringLiteral("NEW_PROCEDURE");

        SourcePane pane(profile, node, true);
        auto *statusBar = pane.findChild<QWidget *>(QStringLiteral("sourceStatusBar"));
        auto *msg = dynamic_cast<quesail::ui::SingleLineStatusLabel *>(
            pane.findChild<QLabel *>(QStringLiteral("sourceMessage")));
        auto *checkStatus = pane.findChild<QLabel *>(QStringLiteral("sourceSqlCheckStatus"));
        QVERIFY(statusBar && msg && checkStatus);
        QCOMPARE(msg->parentWidget(), statusBar);
        QCOMPARE(checkStatus->parentWidget(), statusBar);

        quesail::ui::setStatusLabelText(
            pane.message, QStringLiteral("编译成功（耗时 12 ms）"), quesail::ui::StatusTone::Success);
        QCOMPARE(msg->statusTone(), quesail::ui::StatusTone::Success);

        quesail::SourceCompileError err;
        err.line = 1;
        err.text = QStringLiteral("第1 行附近出现错误: 语法错误");
        pane.showCompileErrors({err});
        QCOMPARE(msg->statusTone(), quesail::ui::StatusTone::Error);

        SourceDefinition def;
        def.node = node;
        def.exists = true;
        def.sql = QStringLiteral("CREATE OR REPLACE PROCEDURE \"dm000\".\"NEW_PROCEDURE\" AS BEGIN NULL; END;");
        pane.acceptDefinition(def);
        QCOMPARE(msg->statusTone(), quesail::ui::StatusTone::Normal);
    }

    void removedManualScopeRefreshButtonsAndAutoScope() {
        QVector<ConnectionProfile> profiles;
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-auto-scope");
        pg.name = QStringLiteral("PG Auto Scope");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.host = QStringLiteral("127.0.0.1");
        pg.database = QStringLiteral("postgres");
        pg.credentialSource = quesail::CredentialSource::Prompt;
        profiles.push_back(pg);

        BatchCompilePane batchPane(&profiles, {}, {}, {}, {}, {}, {});
        QVERIFY(!batchPane.findChild<QWidget *>(QStringLiteral("batchCompileRefreshScope")));

        SchemaComparePane schemaPane(&profiles, {}, {});
        QVERIFY(!schemaPane.findChild<QWidget *>(QStringLiteral("refreshSchemaSourceNamespaces")));
        QVERIFY(!schemaPane.findChild<QWidget *>(QStringLiteral("refreshSchemaTargetNamespaces")));

        DataComparePane dataPane(&profiles, {}, {});
        QVERIFY(!dataPane.findChild<QWidget *>(QStringLiteral("refreshDataSourceNamespaces")));
        QVERIFY(!dataPane.findChild<QWidget *>(QStringLiteral("refreshDataTargetNamespaces")));

        DataTransferPane transferPane(&profiles, {});
        QVERIFY(!transferPane.findChild<QWidget *>(QStringLiteral("transferLoadSchemas")));

        quesail::ui::FullTextDataSearchPane ftdsPane(profiles);
        QVERIFY(!ftdsPane.findChild<QWidget *>(QStringLiteral("ftdsLoadTables")));

        quesail::QueryService queryService;
        DataGeneratorPane dgPane(&profiles, {}, queryService, {}, {}, {}, {});
        QVERIFY(!dgPane.findChild<QWidget *>(QStringLiteral("dgLoadSchemaBtn")));
    }

    void silentCredentialsAndScopeNamespaceSpecSingleSource() {
        ConnectionProfile sqlite;
        sqlite.driver = DatabaseKind::SQLite;
        QVERIFY(quesail::tryPrepareSilentCredentials(sqlite));
        const auto sqliteSpec = quesail::scopeNamespaceSpec(sqlite);
        QVERIFY(!sqliteSpec.hasDatabase && !sqliteSpec.hasSchema);

        ConnectionProfile duck;
        duck.driver = DatabaseKind::DuckDb;
        QVERIFY(quesail::tryPrepareSilentCredentials(duck));
        const auto duckSpec = quesail::scopeNamespaceSpec(duck);
        QVERIFY(!duckSpec.hasDatabase && duckSpec.hasSchema && duckSpec.schemaAtRoot);

        ConnectionProfile pg;
        pg.driver = DatabaseKind::PostgreSQL;
        pg.credentialSource = quesail::CredentialSource::Prompt;
        QVERIFY(!quesail::tryPrepareSilentCredentials(pg));
        pg.password = QStringLiteral("session-secret");
        QVERIFY(quesail::tryPrepareSilentCredentials(pg));
        const auto pgSpec = quesail::scopeNamespaceSpec(pg);
        QVERIFY(pgSpec.hasDatabase && pgSpec.hasSchema && pgSpec.defaultSchema == QLatin1String("public"));

        ConnectionProfile dm;
        dm.driver = DatabaseKind::Dameng;
        dm.password = QStringLiteral("session-secret");
        dm.tls = true;
        QVERIFY(!quesail::tryPrepareSilentCredentials(dm));
        dm.ssl.damengKeystorePassword = QStringLiteral("keystore-secret");
        QVERIFY(quesail::tryPrepareSilentCredentials(dm));
        const auto dmSpec = quesail::scopeNamespaceSpec(dm);
        QVERIFY(!dmSpec.hasDatabase && dmSpec.hasSchema && dmSpec.schemaAtRoot);

        ConnectionProfile mysql;
        mysql.driver = DatabaseKind::MySQL;
        mysql.credentialSource = quesail::CredentialSource::Passwordless;
        QVERIFY(quesail::tryPrepareSilentCredentials(mysql));
        const auto mysqlSpec = quesail::scopeNamespaceSpec(mysql);
        QVERIFY(mysqlSpec.hasDatabase && !mysqlSpec.hasSchema);

        ConnectionProfile docker;
        docker.driver = DatabaseKind::PostgreSQL;
        docker.credentialSource = quesail::CredentialSource::LocalDocker;
        QVERIFY(!quesail::tryPrepareSilentCredentials(docker));

        ConnectionProfile ssh = pg;
        ssh.ssh.enabled = true;
        ssh.ssh.authentication = quesail::SshAuthentication::Password;
        QVERIFY(!quesail::tryPrepareSilentCredentials(ssh));

        ConnectionProfile databricks;
        databricks.driver = DatabaseKind::DatabricksSql;
        QCOMPARE(quesail::scopeNamespaceSpec(databricks).databaseLabel, QStringLiteral("Catalog"));

        ConnectionProfile nacos;
        nacos.driver = DatabaseKind::Nacos;
        QCOMPARE(quesail::scopeNamespaceSpec(nacos).databaseLabel, QStringLiteral("命名空间"));
    }

    void scopeCatalogServiceCacheAndAuthBus() {
        auto &svc = quesail::ui::ScopeCatalogService::instance();
        QSignalSpy spy(&svc, &quesail::ui::ScopeCatalogService::profileAuthenticated);
        svc.notifyProfileAuthenticated(QStringLiteral("p-auth-test"));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.takeFirst().at(0).toString(), QStringLiteral("p-auth-test"));

        int reentrantCalls = 0;
        const QString reentryId = QStringLiteral("p-auth-reentry");
        const auto conn = QObject::connect(
            &svc, &quesail::ui::ScopeCatalogService::profileAuthenticated, this,
            [&svc, &reentrantCalls, reentryId](const QString &pid) {
                if (pid != reentryId)
                    return;
                ++reentrantCalls;
                svc.notifyProfileAuthenticated(pid);
            });
        svc.notifyProfileAuthenticated(reentryId);
        QCOMPARE(reentrantCalls, 1);
        svc.notifyProfileAuthenticated(reentryId);
        QCOMPARE(reentrantCalls, 2);
        QObject::disconnect(conn);

        ConnectionProfile syncProf;
        syncProf.id = QStringLiteral("p-sync-reentry");
        QVector<ConnectionProfile> syncProfiles{syncProf};
        int syncCalls = 0;
        const auto syncConn = QObject::connect(
            &svc, &quesail::ui::ScopeCatalogService::profileAuthenticated, this,
            [&svc, &syncCalls, &syncProfiles](const QString &pid) {
                if (pid != syncProfiles.at(0).id)
                    return;
                ++syncCalls;
                svc.syncConnectedProfiles(syncProfiles, [](const QString &) { return true; });
            });
        svc.syncConnectedProfiles(syncProfiles, [](const QString &) { return true; });
        QCOMPARE(syncCalls, 1);
        svc.syncConnectedProfiles(syncProfiles, [](const QString &) { return true; });
        QCOMPARE(syncCalls, 1);
        QObject::disconnect(syncConn);
        svc.syncConnectedProfiles(syncProfiles, [](const QString &) { return false; });

        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-needs-auth");
        pg.name = QStringLiteral("PG Needs Auth");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.credentialSource = quesail::CredentialSource::Prompt;
        bool gotNeedsCreds = false;
        svc.fetchDatabases(pg, true, this, [&](const quesail::ui::ScopeListResult &r) {
            gotNeedsCreds = r.needsCredentials;
        });
        QVERIFY(gotNeedsCreds);
        svc.invalidateProfile(pg.id);
    }

    void dictionaryWizardProfileAuthenticatedNoRecursion() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        ConnectionProfile og;
        og.id = QStringLiteral("og-dict-reentry");
        og.name = QStringLiteral("OpenGauss Dict Reentry");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("postgres");
        QVector<ConnectionProfile> profiles{og};

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.name = QStringLiteral("postgres");
        dbNode.database = QStringLiteral("postgres");

        CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.name = QStringLiteral("public");
        schemaNode.database = QStringLiteral("postgres");
        schemaNode.schema = QStringLiteral("public");

        QWidget owner;
        int resolveCalls = 0;
        quesail::ui::showDictionaryWizard(
            &owner, profiles, og.id, schemaNode, dir.filePath(QStringLiteral("presets.sqlite")),
            [&resolveCalls](const QString &pid, const CatalogNode &) -> std::optional<ConnectionProfile> {
                ++resolveCalls;
                quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(pid);
                return std::nullopt;
            },
            [dbNode, schemaNode](const QString &) {
                return QVector<CatalogNode>{dbNode, schemaNode};
            });

        auto *wizard = owner.findChild<QDialog *>(QStringLiteral("databaseDictionary"));
        QVERIFY(wizard != nullptr);
        auto *nextButton = wizard->findChild<QAbstractButton *>(QStringLiteral("dictionaryNext"));
        QVERIFY(nextButton != nullptr);
        QVERIFY(nextButton->isEnabled());

        nextButton->click();
        QCoreApplication::processEvents();
        QVERIFY(resolveCalls >= 1 && resolveCalls <= 2);

        wizard->reject();
        QCoreApplication::processEvents();
    }

    void connectionControllerAuthenticatedProfileIdempotentAndOrdered() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        quesail::ProfileStore store(dir.filePath(QStringLiteral("profiles.json")));
        quesail::QueryService service;
        QWidget owner;

        ConnectionController::WorkspaceAccess access;
        access.groups = [] { return QVector<quesail::ConnectionGroup>{}; };
        access.closingTabs = [] { return true; };
        access.prepareEdit = [](const QString &) { return true; };
        access.openDrivers = [](quesail::DatabaseKind, std::function<void(QString)>, bool) {};

        ConnectionProfile authed;
        authed.id = QStringLiteral("og-already-authed");
        authed.name = QStringLiteral("OpenGauss Authed");
        authed.driver = DatabaseKind::OpenGauss;
        authed.host = QStringLiteral("127.0.0.1");
        authed.port = 5432;
        authed.database = QStringLiteral("postgres");
        authed.user = QStringLiteral("gauss");
        authed.password = QStringLiteral("ephemeral-session-pass");
        authed.secretsLoaded = true;

        ConnectionProfile passwordless;
        passwordless.id = QStringLiteral("og-passwordless");
        passwordless.name = QStringLiteral("OpenGauss Passwordless");
        passwordless.driver = DatabaseKind::OpenGauss;
        passwordless.host = QStringLiteral("127.0.0.1");
        passwordless.port = 5432;
        passwordless.database = QStringLiteral("postgres");
        passwordless.credentialSource = quesail::CredentialSource::Passwordless;

        QVector<ConnectionProfile> profiles{authed, passwordless};
        ConnectionController controller(service, store, profiles, storePath, access, &owner);

        auto &svc = quesail::ui::ScopeCatalogService::instance();
        QSignalSpy spy(&svc, &quesail::ui::ScopeCatalogService::profileAuthenticated);

        const auto a1 = controller.authenticatedProfile(authed.id);
        const auto a2 = controller.authenticatedProfile(authed.id);
        QVERIFY(a1.has_value() && a2.has_value());
        QCOMPARE(a1->password, QStringLiteral("ephemeral-session-pass"));
        QCOMPARE(a2->password, QStringLiteral("ephemeral-session-pass"));
        QCOMPARE(spy.count(), 0);

        const auto p1 = controller.authenticatedProfile(passwordless.id);
        const auto p2 = controller.authenticatedProfile(passwordless.id);
        QVERIFY(p1.has_value() && p2.has_value());
        QCOMPARE(spy.count(), 0);

        if (quesail::localSecretStoreAvailable()) {
            ConnectionProfile stored;
            stored.id = QStringLiteral("og-local-secret-unlock");
            stored.name = QStringLiteral("OpenGauss Stored");
            stored.driver = DatabaseKind::OpenGauss;
            stored.host = QStringLiteral("127.0.0.1");
            stored.port = 5432;
            stored.database = QStringLiteral("postgres");
            stored.user = QStringLiteral("gauss");
            stored.credentialSource = quesail::CredentialSource::LocalEncrypted;
            stored.savePassword = true;
            stored.credentialStorePath = storePath;
            stored.password = QStringLiteral("local-encrypted-token");
            quesail::saveConnectionSecrets(stored);

            ConnectionProfile unloaded = stored;
            unloaded.password.clear();
            unloaded.secretsLoaded = false;
            profiles.push_back(unloaded);

            int unlockEmits = 0;
            QString passwordDuringEmit;
            bool secretsLoadedDuringEmit = false;
            const auto conn = QObject::connect(
                &svc, &quesail::ui::ScopeCatalogService::profileAuthenticated, this,
                [&](const QString &pid) {
                    if (pid != stored.id)
                        return;
                    ++unlockEmits;
                    passwordDuringEmit = profiles.at(2).password;
                    secretsLoadedDuringEmit = profiles.at(2).secretsLoaded;
                    // Re-entrant lookup during signal delivery must not recurse.
                    const auto inner = controller.authenticatedProfile(pid);
                    QVERIFY(inner.has_value());
                });

            const auto first = controller.authenticatedProfile(stored.id);
            QVERIFY(first.has_value());
            QCOMPARE(first->password, QStringLiteral("local-encrypted-token"));
            QCOMPARE(unlockEmits, 1);
            QCOMPARE(passwordDuringEmit, QStringLiteral("local-encrypted-token"));
            QVERIFY(secretsLoadedDuringEmit);

            const auto second = controller.authenticatedProfile(stored.id);
            QVERIFY(second.has_value());
            QCOMPARE(second->password, QStringLiteral("local-encrypted-token"));
            QCOMPARE(unlockEmits, 1);

            QObject::disconnect(conn);
        }
    }

    void allProfileAuthenticatedListenersSurviveReentrancyStorm() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        ConnectionProfile og;
        og.id = QStringLiteral("og-storm-profile");
        og.name = QStringLiteral("OpenGauss Storm");
        og.driver = DatabaseKind::OpenGauss;
        og.host = QStringLiteral("127.0.0.1");
        og.port = 5432;
        og.database = QStringLiteral("postgres");
        og.credentialSource = quesail::CredentialSource::Prompt;

        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.name = QStringLiteral("postgres");
        dbNode.database = QStringLiteral("postgres");

        CatalogNode schemaNode;
        schemaNode.kind = QStringLiteral("schema");
        schemaNode.name = QStringLiteral("public");
        schemaNode.database = QStringLiteral("postgres");
        schemaNode.schema = QStringLiteral("public");

        QVector<ConnectionProfile> profiles{og};
        quesail::QueryService service;
        QWidget owner;

        int authCalls = 0;
        auto reentrantAuth = [&authCalls](const QString &pid) -> std::optional<ConnectionProfile> {
            ++authCalls;
            quesail::ui::ScopeCatalogService::instance().notifyProfileAuthenticated(pid);
            return std::nullopt;
        };
        auto cachedNs = [dbNode, schemaNode](const QString &) {
            return QVector<CatalogNode>{dbNode, schemaNode};
        };

        BatchCompilePane batchCompile(&profiles, reentrantAuth, {}, {}, {}, {}, cachedNs, &owner);
        batchCompile.configureScope(og.id, schemaNode, false);

        DataComparePane dataCompare(&profiles, reentrantAuth, cachedNs, &owner);
        dataCompare.setSourceSelection(og.id, dbNode.database, schemaNode.schema);
        dataCompare.setTargetSelection(og.id, dbNode.database, schemaNode.schema);

        SchemaComparePane schemaCompare(&profiles, reentrantAuth, cachedNs, &owner);
        schemaCompare.setSourceSelection(og.id, schemaNode.schema, dbNode.database);
        schemaCompare.setTargetSelection(og.id, schemaNode.schema, dbNode.database);

        DataGeneratorPane dataGen(&profiles, reentrantAuth, service, dir.path(), {}, {}, {}, &owner);
        dataGen.configureTarget(og.id, schemaNode, false);

        DataTransferPane dataTransfer(&profiles, reentrantAuth, dir.path(), &owner);
        dataTransfer.setSourceSelection(og.id, schemaNode.schema);
        dataTransfer.setTargetSelection(og.id, schemaNode.schema);

        quesail::ui::FullTextDataSearchPane fullText(profiles, reentrantAuth, cachedNs, og.id, dbNode.database, schemaNode.schema, &owner);

        quesail::QueryResult dummyResult;
        quesail::ui::SaveResultAsTableDialog saveDlg(DatabaseKind::OpenGauss, og.name, dummyResult,
                                        QStringLiteral("SELECT 1"), schemaNode.schema,
                                        QStringLiteral("t_out"), &owner);
        saveDlg.bindProfileForAutoSchemas(og, dbNode.database);

        QComboBox connBox(&owner), dbBox(&owner), schemaBox(&owner);
        connBox.addItem(og.name, og.id);
        quesail::ui::ScopeCascadeBindings bindings;
        bindings.connection = &connBox;
        bindings.database = &dbBox;
        bindings.schema = &schemaBox;
        bindings.autoLoadOnInit = false;
        bindings.profileLookup = reentrantAuth;
        bindings.cachedNamespaces = cachedNs;
        quesail::ui::ScopeCascadeController cascade(bindings, &owner);
        cascade.onConnectionChanged(dbNode.database, schemaNode.schema, {}, false);

        VisualQueryBuilderPane vqPane(&owner);
        vqPane.connectionsProvider = [&profiles] { return profiles; };
        vqPane.setConnection(og, schemaNode.schema);

        quesail::ui::showDictionaryWizard(
            &owner, profiles, og.id, schemaNode, dir.filePath(QStringLiteral("dict_storm.sqlite")),
            [&reentrantAuth](const QString &pid, const CatalogNode &) { return reentrantAuth(pid); },
            cachedNs);

        QCoreApplication::processEvents();
        auto &svc = quesail::ui::ScopeCatalogService::instance();
        for (int i = 0; i < 5; ++i)
            svc.notifyProfileAuthenticated(og.id);
        QCoreApplication::processEvents();
        for (int i = 0; i < 5; ++i)
            svc.notifyProfileAuthenticated(og.id);
        QCoreApplication::processEvents();

        QVERIFY2(authCalls < 50, qPrintable(QStringLiteral("authCalls grew unbounded: %1").arg(authCalls)));

        if (auto *wizard = owner.findChild<QDialog *>(QStringLiteral("databaseDictionary"))) {
            wizard->reject();
            QCoreApplication::processEvents();
        }
        svc.invalidateProfile(og.id);
    }

    void scopeCascadeControllerAndUpgradedPanes() {
        QVector<ConnectionProfile> profiles;
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-upgraded");
        pg.name = QStringLiteral("PG Upgraded");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.host = QStringLiteral("127.0.0.1");
        pg.database = QStringLiteral("postgres");
        pg.credentialSource = quesail::CredentialSource::Prompt;
        profiles.push_back(pg);

        VisualQueryBuilderPane vqPane;
        QVERIFY(!vqPane.findChild<QWidget *>(QStringLiteral("vqLoadTables")));

        ReferentialSubsetPane subsetPane(profiles, pg.id);
        QVERIFY(subsetPane.findChild<QComboBox *>(QStringLiteral("referentialSubsetDbInput")) != nullptr);
        QVERIFY(subsetPane.findChild<QComboBox *>(QStringLiteral("referentialSubsetSchemaInput")) != nullptr);

        PiiCompliancePane piiPane(profiles, pg.id);
        QVERIFY(piiPane.findChild<QComboBox *>(QStringLiteral("piiComplianceDbInput")) != nullptr);
        QVERIFY(piiPane.findChild<QComboBox *>(QStringLiteral("piiComplianceSchemaInput")) != nullptr);

        StorageWastePane wastePane(profiles, pg.id);
        QVERIFY(wastePane.findChild<QComboBox *>(QStringLiteral("storageWasteDbInput")) != nullptr);
        QVERIFY(wastePane.findChild<QComboBox *>(QStringLiteral("storageWasteSchemaInput")) != nullptr);

        quesail::QueryResult qr;
        qr.columns = QStringList{QStringLiteral("id")};
        quesail::ui::SaveResultAsTableDialog saveDlg(
            DatabaseKind::PostgreSQL, QStringLiteral("PG"), qr, {}, QStringLiteral("public"), QStringLiteral("tmp_out"));
        saveDlg.setSchemaChoices(QStringList{QStringLiteral("public"), QStringLiteral("analytics")});
        QCOMPARE(saveDlg.currentOptions().schema, QStringLiteral("public"));
    }
};

QTEST_MAIN(CompileErrorLocatorTest)
#include "compile_error_locator_test.moc"
