#include "debug_pane.hpp"
#include "debug_timeline_bar.hpp"
#include "debug_why_not_panel.hpp"
#include "editor.hpp"
#include "editor_debug_overlay.hpp"
#include "quesail/debugger.hpp"
#include <QSignalSpy>
#include <QTextBlock>
#include <QToolButton>
#include <QTreeView>
#include <QtTest>

using namespace quesail;

namespace {
DebugSnapshot makeStep(int line, const QString &total, bool totalChanged,
                       const QString &flag, bool flagChanged) {
    DebugSnapshot snap;
    snap.state = DebugState::Paused;
    snap.routine = QStringLiteral("fn_demo");
    snap.schema = QStringLiteral("hr_db");
    snap.line = line;
    snap.source = QStringLiteral("BEGIN\n  SET v_total = 0;\n  RETURN v_total;\nEND");
    DebugVariable v1;
    v1.name = QStringLiteral("v_total");
    v1.type = QStringLiteral("INT");
    v1.value = total;
    v1.changed = totalChanged;
    DebugVariable v2;
    v2.name = QStringLiteral("v_flag");
    v2.type = QStringLiteral("TINYINT");
    v2.value = flag;
    v2.changed = flagChanged;
    snap.variables = {v1, v2};
    return snap;
}
} // namespace

class DebugP0UiTest final : public QObject {
    Q_OBJECT
  private slots:
    void inlineOverlayMapsVariablesSkipsStringsAndComments() {
        SqlEditor editor;
        editor.setPlainText(
            QStringLiteral("CREATE FUNCTION fn_tier(p_total INT) RETURNS VARCHAR(20)\n"
                           "BEGIN\n"
                           "  DECLARE v_tier VARCHAR(20);\n"
                           "  -- v_tier comment only\n"
                           "  SET v_tier = 'v_tier';\n"
                           "  RETURN v_tier;\n"
                           "END"));
        DebugVariable p;
        p.name = QStringLiteral("p_total");
        p.type = QStringLiteral("INT");
        p.value = QStringLiteral("120000");
        p.parameter = true;
        DebugVariable v;
        v.name = QStringLiteral("v_tier");
        v.type = QStringLiteral("VARCHAR(20)");
        v.value = QStringLiteral("DIAMOND");
        v.changed = true;

        editor.setDebugVariables({p, v}, 6, false);
        auto *overlay = editor.debugOverlay();
        QVERIFY(overlay != nullptr);
        QVERIFY(overlay->inlineTextForLine(1).contains(QStringLiteral("p_total = 120000")));
        QVERIFY(overlay->inlineTextForLine(4).isEmpty()); // comment only
        QVERIFY(overlay->inlineTextForLine(5).contains(QStringLiteral("v_tier = DIAMOND")));
        QVERIFY(overlay->lineHasChangedValue(5));
        QVERIFY(overlay->inlineTextForLine(6).contains(QStringLiteral("v_tier = DIAMOND")));

        // Verify string literal 'v_tier' on line 5 is skipped by hover lookup.
        const auto line5 = editor.document()->findBlockByNumber(4);
        const int literalIdx = line5.text().indexOf(QStringLiteral("'v_tier'")) + 2;
        QVERIFY(!overlay->variableAtPosition(line5.position() + literalIdx).has_value());
        const int identIdx = line5.text().indexOf(QStringLiteral("v_tier"));
        const auto hit = overlay->variableAtPosition(line5.position() + identIdx);
        QVERIFY(hit.has_value());
        QCOMPARE(hit->value, QStringLiteral("DIAMOND"));

        editor.clearDebugVariables();
        QVERIFY(overlay->inlineTextForLine(5).isEmpty());
    }

    void timelineBarScrubbingAndReverseWatchpoint() {
        DebugTimelineBar bar;
        bar.setLiveSessionActive(true);
        QSignalSpy spy(&bar, &DebugTimelineBar::stepSelected);

        bar.recordStep(makeStep(2, QStringLiteral("0"), false, QStringLiteral("0"), false));
        bar.recordStep(makeStep(3, QStringLiteral("0"), false, QStringLiteral("0"), false));
        bar.recordStep(makeStep(4, QStringLiteral("10"), true, QStringLiteral("0"), false));
        bar.recordStep(makeStep(5, QStringLiteral("10"), false, QStringLiteral("1"), true));

        QCOMPARE(bar.stepCount(), 4);
        QCOMPARE(bar.currentIndex(), 3);
        QVERIFY(!bar.isReplaying());

        QCOMPARE(bar.findPreviousChange(QStringLiteral("v_total"), 3), 2);
        QCOMPARE(bar.findNextChange(QStringLiteral("v_total"), 0), 2);
        QCOMPARE(bar.findPreviousChange(QStringLiteral("v_flag"), 3), -1);

        bar.stepBack();
        QCOMPARE(bar.currentIndex(), 2);
        QVERIFY(bar.isReplaying());
        QCOMPARE(spy.count(), 1);
        QVERIFY(spy.last().at(2).toBool());

        bar.stepForward();
        QCOMPARE(bar.currentIndex(), 3);
        bar.jumpFirst();
        QCOMPARE(bar.currentIndex(), 0);
        bar.jumpLatest();
        QCOMPARE(bar.currentIndex(), 3);

        // Bulk load trace (MySQL Record-then-Replay).
        bar.setLiveSessionActive(false);
        bar.loadTrace({makeStep(2, QStringLiteral("1"), false, QStringLiteral("0"), false),
                       makeStep(3, QStringLiteral("2"), true, QStringLiteral("0"), false)},
                      0);
        QCOMPARE(bar.stepCount(), 2);
        QCOMPARE(bar.currentIndex(), 0);
        QVERIFY(bar.isReplaying());

        // FIFO bound check.
        bar.clear();
        for (int i = 0; i < DebugTimelineBar::kMaxSteps + 25; ++i)
            bar.recordStep(makeStep(2, QString::number(i), i > 0, QStringLiteral("0"), false));
        QCOMPARE(bar.stepCount(), DebugTimelineBar::kMaxSteps);
    }

    void debugPaneDisplaysRecordButtonAndTimelineBar() {
        SqlEditor source;
        source.setPlainText(QStringLiteral("CREATE FUNCTION fn_ok() RETURNS INT BEGIN RETURN 1; END"));
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = QStringLiteral("hr_db");
        SourceDefinition def;
        def.exists = true;
        def.sql = source.toPlainText();
        def.node.kind = QStringLiteral("function");
        def.node.object = QStringLiteral("fn_ok");
        def.node.database = QStringLiteral("hr_db");
        def.node.schema = QStringLiteral("hr_db");

        DebugPane pane(&source);
        pane.setContext(profile, def);
        auto *recordBtn = pane.findChild<QToolButton *>(QStringLiteral("debugRecordTrace"));
        QVERIFY(recordBtn != nullptr);
        QVERIFY(!recordBtn->isHidden());
        auto *timeline = pane.findChild<DebugTimelineBar *>(QStringLiteral("debugTimelineBar"));
        QVERIFY(timeline != nullptr);
        QVERIFY(timeline->isHidden());
    }

    void lineProfileOverlayComputesCoverageAndTimingBadges() {
        SqlEditor editor;
        editor.setPlainText(
            QStringLiteral("BEGIN\n  SET a = 1;\n  SET b = 2;\n  SET c = 3;\nEND"));
        QSet<int> execLines{2, 3, 4};
        QMap<int, DebugLineProfile> stats;
        stats.insert(2, {3, 1200});
        stats.insert(3, {1, 800});
        editor.setDebugLineProfile(execLines, stats);

        auto *overlay = editor.debugOverlay();
        QVERIFY(overlay != nullptr);
        QCOMPARE(overlay->coveredLineCount(), 2);
        QCOMPARE(overlay->uncoveredLineCount(), 1);
        const QString line2 = overlay->profileTextForLine(2);
        QVERIFY(line2.contains(QStringLiteral("\u00d73")));
        QVERIFY(line2.contains(QStringLiteral("1.2ms")));
        QVERIFY(line2.contains(QStringLiteral("60%")));
        QVERIFY(overlay->profileTextForLine(4).isEmpty());

        editor.clearDebugLineProfile();
        QCOMPARE(overlay->coveredLineCount(), 0);
        QCOMPARE(overlay->uncoveredLineCount(), 0);
    }

    void mysqlBreakpointColumnsVisibleInDebugPane() {
        SqlEditor source;
        source.setPlainText(QStringLiteral("CREATE FUNCTION fn_ok() RETURNS INT BEGIN RETURN 1; END"));
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = QStringLiteral("hr_db");
        SourceDefinition def;
        def.exists = true;
        def.sql = source.toPlainText();
        def.node.kind = QStringLiteral("function");
        def.node.object = QStringLiteral("fn_ok");
        def.node.database = QStringLiteral("hr_db");
        def.node.schema = QStringLiteral("hr_db");

        DebugPane pane(&source);
        pane.setContext(profile, def);
        const auto views = pane.findChildren<QTreeView *>();
        bool foundBpView = false;
        for (auto *v : views) {
            if (v->model() && v->model()->columnCount() == 6) {
                foundBpView = true;
                QVERIFY(!v->isColumnHidden(3));
                QVERIFY(!v->isColumnHidden(4));
                QVERIFY(!v->isColumnHidden(5));
            }
        }
        QVERIFY(foundBpView);
    }

    void variableSliceOverlayAndDiagnosticsPanelRenderCleanly() {
        SqlEditor editor;
        editor.setPlainText(
            QStringLiteral("BEGIN\n  SET v_tier = 'A';\n  RETURN v_tier;\nEND"));
        editor.setDebugVariableSlice(QStringLiteral("v_tier"), {2}, {3});
        auto *overlay = editor.debugOverlay();
        QVERIFY(overlay != nullptr);
        QCOMPARE(overlay->slicedVariable(), QStringLiteral("v_tier"));
        QVERIFY(overlay->sliceWriteLines().contains(2));
        QVERIFY(overlay->sliceReadLines().contains(3));
        editor.clearDebugVariableSlice();
        QVERIFY(overlay->slicedVariable().isEmpty());

        DebugDiagnosticsPanel panel;
        WhyNotReport report;
        report.summary = QStringLiteral("定位到过滤归零条件：dept_id = 999");
        report.steps.push_back({QStringLiteral("基础表 employees"), {}, {}, 100, 0, false});
        report.steps.push_back({QStringLiteral("dept_id = 999"), {}, {}, 0, 100, true});
        panel.showWhyNotReport(report);
        QCOMPARE(panel.whyNotRowCount(), 2);
        QVERIFY(panel.hasCulpritRow());
        QVERIFY(panel.whyNotSummaryText().contains(QStringLiteral("dept_id = 999")));

        QueryResult peek;
        peek.columns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
        peek.rows = {{42, QStringLiteral("Alice")}};
        panel.showPeekResult(peek);
        QCOMPARE(panel.peekRowCount(), 1);
    }

    void logpointColumnVisibleAcrossAllBackendsAndOceanBaseSingleSessionReplay() {
        for (const auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::Oracle,
                                DatabaseKind::Dameng, DatabaseKind::YashanDb,
                                DatabaseKind::OceanBase}) {
            SqlEditor source;
            source.setPlainText(QStringLiteral("BEGIN\n  NULL;\nEND;"));
            ConnectionProfile profile;
            profile.driver = kind;
            profile.database = QStringLiteral("hr_db");
            SourceDefinition def;
            def.exists = true;
            def.sql = source.toPlainText();
            def.node.kind = QStringLiteral("procedure");
            def.node.object = QStringLiteral("p_demo");
            def.node.database = QStringLiteral("hr_db");
            def.node.schema = QStringLiteral("hr_db");

            DebugPane pane(&source);
            pane.setContext(profile, def);
            bool foundBpView = false;
            for (auto *v : pane.findChildren<QTreeView *>()) {
                if (v->model() && v->model()->columnCount() == 6) {
                    foundBpView = true;
                    QVERIFY(!v->isColumnHidden(5));
                }
            }
            QVERIFY(foundBpView);

            if (kind == DatabaseKind::OceanBase) {
                auto *over = pane.findChild<QToolButton *>(QStringLiteral("debugStepOver"));
                auto *into = pane.findChild<QToolButton *>(QStringLiteral("debugStepInto"));
                auto *out = pane.findChild<QToolButton *>(QStringLiteral("debugStepOut"));
                QVERIFY(over && into && out);
                QVERIFY(over->property("overflowExcluded").toBool());
                QVERIFY(into->property("overflowExcluded").toBool());
                QVERIFY(out->property("overflowExcluded").toBool());
            }
        }
    }
};

QTEST_MAIN(DebugP0UiTest)
#include "debug_p0_ui_test.moc"
