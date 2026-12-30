// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "application_settings_statement_frame.hpp"
#include "editor.hpp"
#include "editor_statement_frame.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPainter>
#include <QPixmap>
#include <QScrollBar>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>

using namespace quesail;

class EditorStatementFrameTest : public QObject {
    Q_OBJECT

private slots:
    void multiStatementBoundariesAndTrimming() {
        const QString sql = QStringLiteral(
            "\n"
            "SELECT id,\n"
            "       name\n"
            "FROM users;\n"
            "\n"
            "SELECT count(*)\n"
            "FROM orders;\n");

        const int firstPos = sql.indexOf(QStringLiteral("name"));
        const ActiveStatementFrame first =
            resolveStatementFrame(sql, DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                  firstPos, false);
        QVERIFY(first.valid);
        QCOMPARE(first.startBlock, 1);
        QCOMPARE(first.endBlock, 3);
        QCOMPARE(first.risk, StatementFrameRisk::Normal);

        const int secondPos = sql.indexOf(QStringLiteral("orders"));
        const ActiveStatementFrame second =
            resolveStatementFrame(sql, DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                  secondPos, false);
        QVERIFY(second.valid);
        QCOMPARE(second.startBlock, 5);
        QCOMPARE(second.endBlock, 6);
    }

    void dialectSpecialBoundaries() {
        // String and comment containing semicolons must stay one statement.
        {
            const QString sql = QStringLiteral(
                "SELECT 'a;b' -- comment; here\n"
                "FROM t;\n"
                "SELECT 2;");
            const ActiveStatementFrame frame =
                resolveStatementFrame(sql, DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                      sql.indexOf(QStringLiteral("FROM")), false);
            QVERIFY(frame.valid);
            QCOMPARE(frame.startBlock, 0);
            QCOMPARE(frame.endBlock, 1);
        }

        // PostgreSQL dollar-quoted function body.
        {
            const QString sql = QStringLiteral(
                "CREATE FUNCTION f() RETURNS void AS $$\n"
                "BEGIN\n"
                "  PERFORM 1;\n"
                "END;\n"
                "$$ LANGUAGE plpgsql;\n"
                "SELECT 42;");
            const ActiveStatementFrame frame =
                resolveStatementFrame(sql, DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                      sql.indexOf(QStringLiteral("PERFORM")), false);
            QVERIFY(frame.valid);
            QCOMPARE(frame.startBlock, 0);
            QCOMPARE(frame.endBlock, 4);
        }

        // Oracle PL/SQL BEGIN ... END; block.
        {
            const QString sql = QStringLiteral(
                "BEGIN\n"
                "  NULL;\n"
                "  NULL;\n"
                "END;\n"
                "/\n"
                "SELECT 1 FROM dual;");
            const ActiveStatementFrame frame =
                resolveStatementFrame(sql, DatabaseKind::Oracle, sql::Dialect::Oracle,
                                      sql.indexOf(QStringLiteral("NULL")), false);
            QVERIFY(frame.valid);
            QCOMPARE(frame.startBlock, 0);
            QCOMPARE(frame.endBlock, 3);
        }

        // Oracle PL/SQL trigger with spaced ': new.col' followed by SELECT must split cleanly.
        {
            const QString sql = QStringLiteral(
                "CREATE OR REPLACE TRIGGER \"MONDATA\".\"TRI_AA_AEST\" before INSERT OR UPDATE ON AA_AEST FOR EACH ROW\n"
                "BEGIN\n"
                "    IF inserting THEN\n"
                "        : new.update_time := sysdate;\n"
                "    ELSIF updating THEN\n"
                "        : new.update_time := sysdate;\n"
                "    END IF;\n"
                "END;\n"
                "\n"
                "SELECT * FROM AA_AEST;\n");
            const ActiveStatementFrame trigFrame =
                resolveStatementFrame(sql, DatabaseKind::Oracle, sql::Dialect::Oracle,
                                      sql.indexOf(QStringLiteral("update_time")), false);
            QVERIFY(trigFrame.valid);
            QCOMPARE(trigFrame.startBlock, 0);
            QCOMPARE(trigFrame.endBlock, 7);

            const ActiveStatementFrame selectFrame =
                resolveStatementFrame(sql, DatabaseKind::Oracle, sql::Dialect::Oracle,
                                      sql.indexOf(QStringLiteral("SELECT * FROM")), false);
            QVERIFY(selectFrame.valid);
            QCOMPARE(selectFrame.startBlock, 9);
            QCOMPARE(selectFrame.endBlock, 9);
        }

        // SQL Server GO batch separator.
        {
            const QString sql = QStringLiteral(
                "SELECT 1\n"
                "GO\n"
                "SELECT 2\n");
            const ActiveStatementFrame frame =
                resolveStatementFrame(sql, DatabaseKind::SQLServer, sql::Dialect::SQLServer,
                                      sql.indexOf(QStringLiteral("SELECT 2")), false);
            QVERIFY(frame.valid);
            QCOMPARE(frame.startBlock, 2);
            QCOMPARE(frame.endBlock, 2);
        }

        // MySQL DELIMITER.
        {
            const QString sql = QStringLiteral(
                "DELIMITER $$\n"
                "CREATE PROCEDURE p()\n"
                "BEGIN\n"
                "  SELECT 1;\n"
                "END$$\n"
                "DELIMITER ;\n"
                "SELECT 9;");
            const ActiveStatementFrame frame =
                resolveStatementFrame(sql, DatabaseKind::MySQL, sql::Dialect::MySQL,
                                      sql.indexOf(QStringLiteral("SELECT 1")), false);
            QVERIFY(frame.valid);
            QCOMPARE(frame.startBlock, 1);
            QCOMPARE(frame.endBlock, 4);
        }
    }

    void riskClassification() {
        QString reason;
        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                            QStringLiteral("SELECT * FROM users"), &reason),
                 StatementFrameRisk::Normal);
        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                            QStringLiteral("DELETE FROM users WHERE id = 1"), &reason),
                 StatementFrameRisk::Normal);

        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                            QStringLiteral("DELETE FROM users"), &reason),
                 StatementFrameRisk::Danger);
        QVERIFY(!reason.isEmpty());

        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::MySQL, sql::Dialect::MySQL,
                                            QStringLiteral("UPDATE users SET active = 0 WHERE 1 = 1"), &reason),
                 StatementFrameRisk::Danger);
        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                            QStringLiteral("DROP TABLE users"), &reason),
                 StatementFrameRisk::Danger);
        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                            QStringLiteral("TRUNCATE TABLE users"), &reason),
                 StatementFrameRisk::Danger);
        QCOMPARE(classifyStatementFrameRisk(DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL,
                                            QStringLiteral("ALTER TABLE users ADD COLUMN note text"), &reason),
                 StatementFrameRisk::Warning);

        // When risk evaluation is turned off, destructive SQL resolves as Normal.
        const ActiveStatementFrame disabledRisk =
            resolveStatementFrame(QStringLiteral("DELETE FROM users;"),
                                  DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL, 3, false);
        QVERIFY(disabledRisk.valid);
        QCOMPARE(disabledRisk.risk, StatementFrameRisk::Normal);
    }

    void largeDocAndSelectionBypass() {
        const QString huge = QStringLiteral("SELECT 1;\n").repeated(60000);
        const ActiveStatementFrame skipped =
            resolveStatementFrame(huge, DatabaseKind::PostgreSQL, sql::Dialect::PostgreSQL, 2, true);
        QVERIFY(!skipped.valid);

        ConnectionProfile pgProfile;
        pgProfile.driver = DatabaseKind::PostgreSQL;
        SqlEditor editor;
        editor.setDatabaseContext(pgProfile, {}, {});
        editor.setPlainText(QStringLiteral("SELECT 1;\nDELETE FROM users;"));
        editor.setStatementFrameEnabled(true);
        editor.setStatementFrameRiskHighlightEnabled(true);
        editor.resize(640, 240);

        QTextCursor c = editor.textCursor();
        c.setPosition(12);
        editor.setTextCursor(c);
        const ActiveStatementFrame active = ensureEditorStatementFrame(editor);
        QVERIFY(active.valid);
        QCOMPARE(active.risk, StatementFrameRisk::Danger);

        // Non-empty selection hides the statement frame.
        c.setPosition(10);
        c.setPosition(16, QTextCursor::KeepAnchor);
        editor.setTextCursor(c);
        const ActiveStatementFrame withSel = ensureEditorStatementFrame(editor);
        QVERIFY(!withSel.valid);
    }

    void settingsPersistenceRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath(QStringLiteral("settings.json"));

        ApplicationSettings s;
        QCOMPARE(s.statementFrameStyle, StatementFrameStyle::Compact);
        s.highlightCurrentStatement = false;
        s.statementFrameStyle = StatementFrameStyle::FullWidth;
        s.statementFrameRiskHighlight = false;
        saveApplicationSettings(path, s);

        const ApplicationSettings loaded = loadApplicationSettings(path);
        QCOMPARE(loaded.highlightCurrentStatement, false);
        QCOMPARE(loaded.statementFrameStyle, StatementFrameStyle::FullWidth);
        QCOMPARE(loaded.statementFrameRiskHighlight, false);

        const QByteArray bundle = exportSanitizedSettingsBundle(s);
        ApplicationSettings imported;
        QVERIFY(importSanitizedSettingsBundle(bundle, imported));
        QCOMPARE(imported.highlightCurrentStatement, false);
        QCOMPARE(imported.statementFrameStyle, StatementFrameStyle::FullWidth);
        QCOMPARE(imported.statementFrameRiskHighlight, false);

        QCOMPARE(statementFrameStyleKey(StatementFrameStyle::FullWidth), QStringLiteral("full"));
        QCOMPARE(statementFrameStyleKey(StatementFrameStyle::Compact), QStringLiteral("compact"));
        QCOMPARE(parseStatementFrameStyle(QStringLiteral("full")), StatementFrameStyle::FullWidth);
        QCOMPARE(parseStatementFrameStyle(QStringLiteral("compact")), StatementFrameStyle::Compact);
        QCOMPARE(parseStatementFrameStyle(QStringLiteral("unknown")), StatementFrameStyle::Compact);
    }

    void editorAndComparisonPickerPaintAcrossThemes() {
        const QStringList themes = {
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green"),
        };

        ConnectionProfile pgProfile;
        pgProfile.driver = DatabaseKind::PostgreSQL;
        SqlEditor editor;
        editor.setDatabaseContext(pgProfile, {}, {});
        editor.setPlainText(QStringLiteral("SELECT id, name\nFROM orders;\n\nDELETE FROM orders;"));
        editor.setStatementFrameEnabled(true);
        editor.setStatementFrameRiskHighlightEnabled(true);
        editor.resize(620, 220);

        StatementFrameStyleComparisonWidget picker;
        picker.resize(580, 174);
        picker.setFrameEnabled(true);
        picker.setRiskHighlightEnabled(true);

        QCOMPARE(picker.selectedStyle(), StatementFrameStyle::Compact);

        // Click left card -> FullWidth
        const QPoint fullCenter =
            picker.cardRectForStyle(StatementFrameStyle::FullWidth).center().toPoint();
        QTest::mouseClick(&picker, Qt::LeftButton, Qt::NoModifier, fullCenter);
        QCOMPARE(picker.selectedStyle(), StatementFrameStyle::FullWidth);

        // Right arrow -> Compact
        QTest::keyClick(&picker, Qt::Key_Right);
        QCOMPARE(picker.selectedStyle(), StatementFrameStyle::Compact);

        for (const QString &themeId : themes) {
            setCurrentThemeId(themeId);
            const ThemeSpec &spec = activeThemeSpec();
            QVERIFY(!spec.editor.statementFrameBorder.isEmpty());
            QVERIFY(!spec.editor.statementFrameBg.isEmpty());

            QPixmap pickerPix(picker.size());
            picker.render(&pickerPix);
            QVERIFY(!pickerPix.isNull());

            editor.setStatementFrameStyle(StatementFrameStyle::FullWidth);
            QPixmap fullPix(editor.size());
            editor.render(&fullPix);
            QVERIFY(!fullPix.isNull());

            editor.setStatementFrameStyle(StatementFrameStyle::Compact);
            QPixmap compactPix(editor.size());
            editor.render(&compactPix);
            QVERIFY(!compactPix.isNull());
        }

        const QString captureDir = qEnvironmentVariable("QUESAIL_STATEMENT_FRAME_CAPTURE");
        if (!captureDir.isEmpty()) {
            QDir().mkpath(captureDir);
            editor.setPlainText(QStringLiteral("\nselect ID, NAME, AGE from AAA where id > 3;\n\nSELECT id,\n       name\nFROM orders;\n\nDELETE FROM orders;"));
            editor.setStatementFrameStyle(StatementFrameStyle::Compact);
            QTextCursor c = editor.textCursor();
            c.setPosition(10);
            editor.setTextCursor(c);
            for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark")}) {
                setCurrentThemeId(themeId);
                SqlEditor snapEditor;
                snapEditor.setDatabaseContext(pgProfile, {}, {});
                snapEditor.setStatementFrameEnabled(true);
                snapEditor.setStatementFrameRiskHighlightEnabled(true);
                snapEditor.setStatementFrameStyle(StatementFrameStyle::Compact);
                snapEditor.resize(620, 220);
                snapEditor.setPlainText(QStringLiteral("\nselect ID, NAME, AGE from AAA where id > 3;\n\nSELECT id,\n       name\nFROM orders;\n\nDELETE FROM orders;"));
                QTextCursor sc = snapEditor.textCursor();
                sc.setPosition(10);
                snapEditor.setTextCursor(sc);
                quesail::ui::applyTheme(&snapEditor, activeThemeSpec());
                snapEditor.show();
                QTest::qWait(80);
                snapEditor.grab().save(QDir(captureDir).filePath(QStringLiteral("single_line_%1.png").arg(themeId)));
            }
        }
        setCurrentThemeId(QStringLiteral("light"));
    }

    void compactFrameWidthUsesFullStatementAcrossScrolling() {
        SqlEditor editor;
        ConnectionProfile pgProfile;
        pgProfile.driver = DatabaseKind::PostgreSQL;
        editor.setDatabaseContext(pgProfile, {}, {});
        editor.setLineWrapMode(QPlainTextEdit::NoWrap);
        editor.setStatementFrameEnabled(true);
        editor.setStatementFrameRiskHighlightEnabled(false);
        editor.setStatementFrameStyle(StatementFrameStyle::Compact);
        editor.resize(900, 180);

        QStringList lines;
        lines << QStringLiteral("SELECT");
        for (int i = 0; i < 23; ++i)
            lines << QStringLiteral("    col_%1,").arg(i);
        lines << QStringLiteral("    COALESCE(very_long_column_name_outside_viewport_initially, 'fallback') AS long_col");
        lines << QStringLiteral("FROM demo_table;");
        editor.setPlainText(lines.join(QLatin1Char('\n')));
        editor.show();
        QTest::qWait(40);

        QTextCursor cursor = editor.textCursor();
        cursor.setPosition(3);
        editor.setTextCursor(cursor);
        editor.verticalScrollBar()->setValue(editor.verticalScrollBar()->minimum());
        QTest::qWait(20);

        const QRectF topRect = computeEditorStatementFrameRect(editor);
        QVERIFY(topRect.isValid());

        editor.verticalScrollBar()->setValue(editor.verticalScrollBar()->maximum());
        QTest::qWait(20);

        const QRectF bottomRect = computeEditorStatementFrameRect(editor);
        QVERIFY(bottomRect.isValid());
        QVERIFY2(qAbs(topRect.left() - bottomRect.left()) <= 2.0,
                 qPrintable(QStringLiteral("left changed on scroll: %1 vs %2").arg(topRect.left()).arg(bottomRect.left())));
        QVERIFY2(qAbs(topRect.right() - bottomRect.right()) <= 2.0,
                 qPrintable(QStringLiteral("right changed on scroll: %1 vs %2").arg(topRect.right()).arg(bottomRect.right())));

        // When the furthest line exceeds viewport width, the right edge extends past the viewport until scrolled right.
        editor.resize(320, 180);
        editor.horizontalScrollBar()->setValue(0);
        QTest::qWait(20);
        QVERIFY(editor.horizontalScrollBar()->maximum() > 0);
        const QRectF narrowRect = computeEditorStatementFrameRect(editor);
        QVERIFY(narrowRect.isValid());
        QVERIFY2(narrowRect.right() > qreal(editor.viewport()->width()),
                 qPrintable(QStringLiteral("expected right edge > vpWidth (%1), got %2")
                                .arg(editor.viewport()->width()).arg(narrowRect.right())));

        editor.horizontalScrollBar()->setValue(editor.horizontalScrollBar()->maximum());
        QTest::qWait(20);
        const QRectF scrolledRightRect = computeEditorStatementFrameRect(editor);
        QVERIFY(scrolledRightRect.isValid());
        QVERIFY2(scrolledRightRect.right() <= qreal(editor.viewport()->width()),
                 qPrintable(QStringLiteral("expected right edge <= vpWidth (%1) at max HScroll, got %2")
                                .arg(editor.viewport()->width()).arg(scrolledRightRect.right())));
    }

    void compactFrameRiskBadgeNotDroppedBySubpixelSnap() {
        setCurrentThemeId(QStringLiteral("light"));
        const ThemeSpec spec = activeThemeSpec();
        const StatementFramePalette warnPal =
            resolveStatementFramePalette(StatementFrameRisk::Warning, spec);

        SqlEditor editor;
        ConnectionProfile sqliteProfile;
        sqliteProfile.driver = DatabaseKind::SQLite;
        editor.setDatabaseContext(sqliteProfile, {}, {});
        editor.setLineWrapMode(QPlainTextEdit::NoWrap);
        editor.setStatementFrameEnabled(true);
        editor.setStatementFrameRiskHighlightEnabled(true);
        editor.setStatementFrameStyle(StatementFrameStyle::Compact);
        editor.resize(1100, 260);
        quesail::ui::applyTheme(&editor, spec);
        editor.show();

        auto colorDist = [](const QColor &a, const QColor &b) {
            return qAbs(a.red() - b.red()) + qAbs(a.green() - b.green()) + qAbs(a.blue() - b.blue());
        };

        // Sweep first-line suffix lengths to hit fractional text widths across [0, 1).
        for (int extra = 0; extra <= 10; ++extra) {
            const QString triggerName = QStringLiteral("trg_test") + QString(extra, QLatin1Char('x'));
            const QString firstLine = QStringLiteral("CREATE TRIGGER IF NOT EXISTS %1 AFTER INSERT ON test FOR EACH ROW").arg(triggerName);
            const QString sql = firstLine + QStringLiteral("\nBEGIN\n    UPDATE test SET somecol = 42;\nEND;");
            editor.setPlainText(sql);
            QTextCursor cursor = editor.textCursor();
            cursor.setPosition(10);
            editor.setTextCursor(cursor);
            QTest::qWait(20);

            const QRectF frameRect = computeEditorStatementFrameRect(editor);
            QVERIFY(frameRect.isValid());

            const QImage img = editor.viewport()->grab().toImage();
            const qreal dpr = img.devicePixelRatio();
            QTextCursor endOfLine1(editor.document());
            endOfLine1.setPosition(int(firstLine.size()));
            const QRect endRect = editor.cursorRect(endOfLine1);
            const int firstLineRight = endRect.right();
            const int x0 = qBound(0, int((firstLineRight + 6) * dpr), img.width() - 1);
            const int x1 = qBound(0, int((frameRect.right() - 2) * dpr), img.width() - 1);
            const int y0 = qBound(0, int((frameRect.top() + 1) * dpr), img.height() - 1);
            const int y1 = qBound(0, int((endRect.bottom() + 2) * dpr), img.height() - 1);
            QVERIFY2(x1 > x0, qPrintable(QStringLiteral("No badge room for extra=%1 (frame right=%2, line1 right=%3)")
                                             .arg(extra).arg(frameRect.right()).arg(firstLineRight)));

            int badgeTextPixels = 0;
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    if (colorDist(img.pixelColor(x, y), warnPal.badgeFg) < 120)
                        ++badgeTextPixels;
                }
            }
            QVERIFY2(badgeTextPixels > 0,
                     qPrintable(QStringLiteral("Expected DDL badge pixels for extra=%1 (frameRight=%2, line1Right=%3)")
                                    .arg(extra).arg(frameRect.right()).arg(firstLineRight)));
        }
    }
};

QTEST_MAIN(EditorStatementFrameTest)
#include "editor_statement_frame_test.moc"
