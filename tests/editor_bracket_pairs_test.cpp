// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "editor.hpp"
#include "editor_bracket_pairs.hpp"
#include "editor_completion.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPixmap>
#include <QSignalSpy>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextLayout>
#include <cmath>

using namespace quesail;

namespace {

int countExtraSelectionColors(const SqlEditor &editor, const QColor &fg) {
    int count = 0;
    for (QTextBlock b = editor.document()->begin(); b.isValid(); b = b.next()) {
        if (const QTextLayout *layout = b.layout()) {
            for (const QTextLayout::FormatRange &fr : layout->formats()) {
                if (fr.length == 1 && fr.format.foreground().color() == fg)
                    ++count;
            }
        }
    }
    return count;
}

int countExtraSelectionBg(const SqlEditor &editor, const QColor &bg) {
    int count = 0;
    const auto sels = editor.extraSelections();
    for (const auto &sel : sels) {
        if (sel.format.background().color() == bg &&
            sel.cursor.selectionEnd() - sel.cursor.selectionStart() == 1) {
            ++count;
        }
    }
    return count;
}

} // namespace

class EditorBracketPairsTest final : public QObject {
    Q_OBJECT

private slots:
    void sqlSkipsStringsCommentsIdentifiersDollarQuotesAndHandlesUtf16() {
        const QString sql = QStringLiteral(
            "SELECT '中文(字符串' AS \"标识)符\", -- 注释(\n"
            "       /* 块注释 ) */ $$美元(引用)$$,\n"
            "       COALESCE(LOWER(TRIM(COALESCE(col, 'x'))), 'y') AS v\n"
            "FROM t;\n");
        const BracketAnalysis analysis =
            analyzeEditorBrackets(sql, false, quesail::sql::Dialect::PostgreSQL, 4);
        QVERIFY(!analysis.skipped);
        // Only the 4 nested paren pairs inside COALESCE(...) should be tokenized: 8 tokens, 4 pairs.
        QCOMPARE(int(analysis.tokens.size()), 8);
        QCOMPARE(int(analysis.pairs.size()), 4);

        const int firstOpen = sql.indexOf(QStringLiteral("COALESCE(LOWER")) + 8;
        QCOMPARE(analysis.tokens[0].pos, firstOpen);
        QVERIFY(analysis.tokens[0].isOpen);
        QVERIFY(analysis.tokens[0].matched);
        QCOMPARE(analysis.tokens[0].depth, 0);

        // Innermost pair depth == 3
        QCOMPARE(analysis.tokens[3].depth, 3);
        QCOMPARE(analysis.tokens[4].depth, 3);
        QCOMPARE(analysis.tokens[3].partnerIndex, 4);
        QCOMPARE(analysis.tokens[4].partnerIndex, 3);

        // Verify UTF-16 positions match actual QString '(' and ')'
        for (const BracketToken &tok : analysis.tokens) {
            QCOMPARE(sql.at(tok.pos), tok.ch);
            QVERIFY(tok.matched);
        }
    }

    void unmatchedBracketsFlaggedWithoutBreakingValidPairs() {
        const QString sql1 = QStringLiteral("SELECT ((a + b)");
        const BracketAnalysis a1 =
            analyzeEditorBrackets(sql1, false, quesail::sql::Dialect::PostgreSQL, 4);
        QCOMPARE(int(a1.tokens.size()), 3);
        QVERIFY(!a1.tokens[0].matched);
        QVERIFY(a1.tokens[1].matched);
        QVERIFY(a1.tokens[2].matched);
        QCOMPARE(a1.tokens[1].depth, 1);
        QCOMPARE(a1.tokens[2].depth, 1);

        const QString sql2 = QStringLiteral("SELECT (a + b])");
        const BracketAnalysis a2 =
            analyzeEditorBrackets(sql2, false, quesail::sql::Dialect::PostgreSQL, 4);
        QCOMPARE(int(a2.tokens.size()), 3);
        QVERIFY(a2.tokens[0].matched);
        QVERIFY(!a2.tokens[1].matched);
        QVERIFY(a2.tokens[2].matched);
        QCOMPARE(a2.tokens[0].partnerIndex, 2);
        QCOMPARE(a2.tokens[2].partnerIndex, 0);
    }

    void jsonSkipsEscapedStringsAndMatchesContainers() {
        const QString json = QStringLiteral(
            "{\n"
            "  \"text\": \"\\\"{\\\" [not bracket] ]\",\n"
            "  \"items\": [1, {\"k\": 2}]\n"
            "}");
        const BracketAnalysis analysis =
            analyzeEditorBrackets(json, true, quesail::sql::Dialect::PostgreSQL, 2);
        QCOMPARE(int(analysis.tokens.size()), 6);
        QCOMPARE(int(analysis.pairs.size()), 3);
        for (const BracketToken &tok : analysis.tokens) {
            QVERIFY(tok.matched);
            QCOMPARE(json.at(tok.pos), tok.ch);
        }
        // Outer { } spans lines 0..3
        QCOMPARE(analysis.pairs[2].openLine, 0);
        QCOMPARE(analysis.pairs[2].closeLine, 3);
        QVERIFY(int(analysis.multilinePairIndices.size()) >= 1);
    }

    void caretLookupAndActiveEnclosingPair() {
        const QString sql = QStringLiteral(
            "SELECT (\n"
            "    COALESCE(\n"
            "        a,\n"
            "        b\n"
            "    )\n"
            ")\n");
        const BracketAnalysis analysis =
            analyzeEditorBrackets(sql, false, quesail::sql::Dialect::PostgreSQL, 4);
        const int outerOpen = sql.indexOf(QLatin1Char('('));
        const int innerOpen = sql.indexOf(QLatin1Char('('), outerOpen + 1);
        const int innerClose = sql.indexOf(QLatin1Char(')'));
        const int posA = sql.indexOf(QLatin1Char('a'));

        // Right before opener selects opener.
        QCOMPARE(analysis.tokens[findBracketTokenAtCaret(analysis, outerOpen)].pos, outerOpen);
        // Right after closer selects closer.
        QCOMPARE(analysis.tokens[findBracketTokenAtCaret(analysis, innerClose + 1)].pos, innerClose);
        // Inside inner pair selects inner multiline pair.
        const int activeInner = findActiveEnclosingBracketPair(analysis, posA);
        QVERIFY(activeInner >= 0);
        QCOMPARE(analysis.pairs[activeInner].openPos, innerOpen);
        QCOMPARE(analysis.pairs[activeInner].closePos, innerClose);
        // Right after inner closer selects inner pair via caret token.
        const int activeAfterClose = findActiveEnclosingBracketPair(analysis, innerClose + 1);
        QCOMPARE(activeAfterClose, activeInner);
        // Right after outer open selects outer pair.
        const int activeOuter = findActiveEnclosingBracketPair(analysis, outerOpen + 1);
        QVERIFY(activeOuter >= 0);
        QCOMPARE(analysis.pairs[activeOuter].openPos, outerOpen);
    }

    void rainbowColorsAndFourThemeRendering() {
        const QString themes[4] = {
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };
        const QString sql = QStringLiteral(
            "SELECT (\n"
            "    CASE\n"
            "        WHEN COALESCE(LOWER(TRIM(col)), '') <> '' THEN 1\n"
            "        ELSE 0\n"
            "    END\n"
            ") AS flag\n"
            "FROM demo;\n");

        for (int t = 0; t < 4; ++t) {
            quesail::setCurrentThemeId(themes[t]);
            const auto spec = quesail::activeThemeSpec();
            for (int depth = 0; depth < 8; ++depth) {
                const QColor c = rainbowBracketColor(depth, spec);
                QVERIFY(c.isValid());
            }
            QCOMPARE(rainbowBracketColor(0, spec), rainbowBracketColor(6, spec));

            for (const bool ro : {false, true}) {
                SqlEditor editor;
                editor.resize(640, 260);
                editor.setReadOnly(ro);
                editor.setPlainText(sql);
                QTextCursor cur = editor.textCursor();
                cur.setPosition(sql.indexOf(QLatin1Char('(')));
                editor.setTextCursor(cur);
                editor.show();
                QApplication::processEvents();
                QTest::qWait(40);

                // Matching bracket pair background appears in both editable & read-only modes.
                QVERIFY(countExtraSelectionBg(editor, QColor(spec.editor.pairBg)) >= 2);
                // Rainbow bracket foreground colors appear.
                QVERIFY(countExtraSelectionColors(editor, rainbowBracketColor(0, spec)) >= 2);

                const QPixmap pm = editor.grab();
                QVERIFY(!pm.isNull());
            }
        }
    }

    void toggleRainbowBracketsKeepsMatchingPairHighlight() {
        quesail::setCurrentThemeId(QStringLiteral("dark"));
        const auto spec = quesail::activeThemeSpec();
        SqlEditor editor;
        editor.resize(600, 220);
        const QString sql = QStringLiteral("SELECT ((a + b))");
        editor.setPlainText(sql);
        QTextCursor cur = editor.textCursor();
        cur.setPosition(sql.indexOf(QLatin1Char('(')));
        editor.setTextCursor(cur);
        editor.show();
        QTest::qWait(40);

        QVERIFY(countExtraSelectionColors(editor, rainbowBracketColor(1, spec)) >= 2);
        QVERIFY(countExtraSelectionBg(editor, QColor(spec.editor.pairBg)) >= 2);

        editor.setRainbowBracketsEnabled(false);
        QTest::qWait(40);
        // Depth-1 rainbow color should no longer be applied.
        QCOMPARE(countExtraSelectionColors(editor, rainbowBracketColor(1, spec)), 0);
        // Matching bracket highlight must remain active.
        QVERIFY(countExtraSelectionBg(editor, QColor(spec.editor.pairBg)) >= 2);
    }

    void applicationSettingsJsonRoundTrip() {
        ApplicationSettings src;
        src.rainbowBrackets = false;
        src.showBracketPairGuides = false;

        const QByteArray bundle = exportSanitizedSettingsBundle(src);
        const QJsonObject exported = QJsonDocument::fromJson(bundle).object();
        QVERIFY(exported.contains(QStringLiteral("rainbowBrackets")));
        QVERIFY(exported.contains(QStringLiteral("showBracketPairGuides")));
        QCOMPARE(exported.value(QStringLiteral("rainbowBrackets")).toBool(true), false);
        QCOMPARE(exported.value(QStringLiteral("showBracketPairGuides")).toBool(true), false);

        ApplicationSettings dst;
        QVERIFY(dst.rainbowBrackets);
        QVERIFY(dst.showBracketPairGuides);
        QString error;
        QVERIFY(importSanitizedSettingsBundle(bundle, dst, &error));
        QVERIFY(!dst.rainbowBrackets);
        QVERIFY(!dst.showBracketPairGuides);
    }

    void adjacentClosingBracketsRenderDistinctRainbowColorsAndClearMatchBox() {
        quesail::setCurrentThemeId(QStringLiteral("light"));
        const auto spec = quesail::activeThemeSpec();

        SqlEditor editor;
        editor.resize(760, 120);
        const QString sql = QStringLiteral("COALESCE(CAST(\"AUTH_RECORD_NO\" AS VARCHAR(2000)), '')");
        editor.setPlainText(sql);
        editor.setRainbowBracketsEnabled(true);
        editor.show();
        QApplication::processEvents();
        QTest::qWait(40);

        // Locate CAST( (depth 1) and its matching ) right after VARCHAR(2000) (adjacent to depth-2 ')').
        const int castOpen = sql.indexOf(QStringLiteral("CAST(")) + 4;
        const int varcharClose = sql.indexOf(QStringLiteral("2000)")) + 4;
        const int castClose = varcharClose + 1;
        QCOMPARE(sql.at(castOpen), QLatin1Char('('));
        QCOMPARE(sql.at(varcharClose), QLatin1Char(')'));
        QCOMPARE(sql.at(castClose), QLatin1Char(')'));

        const QColor depth1Color = rainbowBracketColor(1, spec);
        const QColor depth2Color = rainbowBracketColor(2, spec);
        QVERIFY(depth1Color != depth2Color);

        // Both adjacent closing parens must carry distinct rainbow colors in layout formats and rendered pixels (not black!).
        const QColor bgColor(spec.editor.background);
        auto formatColorAt = [&](int docPos) -> QColor {
            const QTextBlock block = editor.document()->findBlock(docPos);
            if (!block.isValid() || !block.layout()) return {};
            const int col = docPos - block.position();
            QColor out;
            for (const auto &fr : block.layout()->formats()) {
                if (col >= fr.start && col < fr.start + fr.length && fr.format.hasProperty(QTextFormat::ForegroundBrush))
                    out = fr.format.foreground().color();
            }
            return out;
        };
        QCOMPARE(formatColorAt(castOpen), depth1Color);
        QCOMPARE(formatColorAt(varcharClose), depth2Color);
        QCOMPARE(formatColorAt(castClose), depth1Color);

        const QImage img = editor.viewport()->grab().toImage();
        auto hasColorNear = [&](int docPos, const QColor &target, const QColor &other) -> bool {
            QTextCursor c0(editor.document());
            c0.setPosition(docPos);
            QTextCursor c1(editor.document());
            c1.setPosition(docPos + 1);
            const int x0 = qMax(0, editor.cursorRect(c0).left() - 1);
            const int x1 = qMin(img.width(), editor.cursorRect(c1).left() + 1);
            const int y0 = qMax(0, editor.cursorRect(c0).top());
            const int y1 = qMin(img.height(), editor.cursorRect(c0).bottom() + 1);
            auto segDist = [](const QColor &px, const QColor &a, const QColor &b) {
                const double dr = b.red() - a.red(), dg = b.green() - a.green(), db = b.blue() - a.blue();
                const double len2 = dr * dr + dg * dg + db * db;
                if (len2 < 1.0) return 999.0;
                const double t = qBound(0.2, ((px.red() - a.red()) * dr + (px.green() - a.green()) * dg + (px.blue() - a.blue()) * db) / len2, 1.0);
                const double er = px.red() - (a.red() + t * dr);
                const double eg = px.green() - (a.green() + t * dg);
                const double eb = px.blue() - (a.blue() + t * db);
                return std::sqrt(er * er + eg * eg + eb * eb);
            };
            const QColor neutral(spec.editor.foreground);
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const QColor px = img.pixelColor(x, y);
                    const double dt = segDist(px, bgColor, target);
                    const double do_ = segDist(px, bgColor, other);
                    const double dn = segDist(px, bgColor, neutral);
                    if (dt <= 28.0 && dt + 4.0 < do_ && dt + 4.0 < dn)
                        return true;
                }
            }
            return false;
        };
        QVERIFY2(hasColorNear(castOpen, depth1Color, depth2Color), "CAST( opener missing depth-1 rainbow color");
        QVERIFY2(hasColorNear(varcharClose, depth2Color, depth1Color), "VARCHAR(2000) closer missing depth-2 rainbow color");
        QVERIFY2(hasColorNear(castClose, depth1Color, depth2Color), "adjacent CAST) closer fell back to black instead of depth-1 rainbow color");

        // Placing caret after outermost ')' highlights both matching brackets and clears when moved away.
        const int outerClose = sql.lastIndexOf(QLatin1Char(')'));
        QTextCursor cur = editor.textCursor();
        cur.setPosition(outerClose + 1);
        editor.setTextCursor(cur);
        QTest::qWait(30);
        QCOMPARE(countExtraSelectionBg(editor, QColor(spec.editor.pairBg)), 2);

        cur.setPosition(0);
        editor.setTextCursor(cur);
        QTest::qWait(30);
        QCOMPARE(countExtraSelectionBg(editor, QColor(spec.editor.pairBg)), 0);
    }

    void setPlainTextWithBracketsPreservesRevisionAndAllowsCompletionAndFormat() {
        quesail::setCurrentThemeId(QStringLiteral("light"));
        SqlEditor editor;
        editor.resize(760, 180);
        editor.setRainbowBracketsEnabled(true);

        const QString sql = QStringLiteral(
            "SELECT COALESCE(LOWER(TRIM(col)), 'fallback')\n"
            "FROM demo_tbl\n"
            "WHERE (status = 1 AND (flag = 2 OR flag = 3));\n");
        editor.setPlainText(sql);
        editor.show();
        QApplication::processEvents();

        const int revAfterSet = editor.document()->revision();
        QSignalSpy contentsSpy(editor.document(), &QTextDocument::contentsChanged);
        QTest::qWait(80);

        QCOMPARE(contentsSpy.count(), 0);
        QCOMPARE(editor.document()->revision(), revAfterSet);

        // Moving caret onto a bracket must also keep document revision and contents intact.
        QTextCursor cur = editor.textCursor();
        cur.setPosition(sql.indexOf(QLatin1Char('(')));
        editor.setTextCursor(cur);
        QTest::qWait(60);

        QCOMPARE(contentsSpy.count(), 0);
        QCOMPARE(editor.document()->revision(), revAfterSet);

        // Completion controller must complete cleanly without being aborted by rainbow rehighlights.
        SqlCompletionController completion(
            [&editor]() -> std::pair<QString, int> {
                return {editor.toPlainText(), int(QStringLiteral("SELECT ").size())};
            });
        completion.setContext(DatabaseKind::PostgreSQL, QStringLiteral("demo"),
                              QStringLiteral("public"), false);
        QSignalSpy readySpy(&completion, &SqlCompletionController::ready);
        completion.request(SqlCompletionController::Activation::Manual);
        QVERIFY(readySpy.wait(3000));
        QVERIFY(readySpy.count() >= 1);
        QCOMPARE(contentsSpy.count(), 0);
        QCOMPARE(editor.document()->revision(), revAfterSet);
    }
};

QTEST_MAIN(EditorBracketPairsTest)
#include "editor_bracket_pairs_test.moc"
