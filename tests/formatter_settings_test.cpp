#include "application_settings.hpp"
#include "sql_problems_pane.hpp"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QPushButton>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTextDocument>
#include <QTreeWidget>
#include <QtTest>

class FormatterSettingsTest : public QObject {
  Q_OBJECT
private slots:
  void persistsCustomProfilesAndDialectOverrides() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("settings.json"));
    ApplicationSettings s;
    s.activeFormatPreset = QStringLiteral("River");
    s.discoverProjectFormatConfig = false;
    s.customFormatProfiles.push_back(
        {QStringLiteral("TeamSQL"), QStringLiteral("IndentWidth: 4\nKeywordCase: Lower\n")});
    s.dialectFormatOverrides.insert(QStringLiteral("postgresql"),
                                    QStringLiteral("IndentWidth: 6\n"));
    saveApplicationSettings(path, s);

    const auto loaded = loadApplicationSettings(path);
    QCOMPARE(loaded.activeFormatPreset, QStringLiteral("River"));
    QCOMPARE(loaded.discoverProjectFormatConfig, false);
    QCOMPARE(loaded.customFormatProfiles.size(), 1);
    QCOMPARE(loaded.customFormatProfiles.front().name, QStringLiteral("TeamSQL"));
    QCOMPARE(loaded.dialectFormatOverrides.value(QStringLiteral("postgresql")),
             QStringLiteral("IndentWidth: 6\n"));

    const QByteArray bundle = exportSanitizedSettingsBundle(loaded);
    ApplicationSettings imported;
    QVERIFY(importSanitizedSettingsBundle(bundle, imported));
    QCOMPARE(imported.activeFormatPreset, QStringLiteral("River"));
    QCOMPARE(imported.discoverProjectFormatConfig, false);
    QCOMPARE(imported.customFormatProfiles.size(), 1);
    QCOMPARE(imported.dialectFormatOverrides.value(QStringLiteral("postgresql")),
             QStringLiteral("IndentWidth: 6\n"));
  }

  void problemsPaneCopyAllAndMultiSelect() {
    SqlProblemsPane pane;
    QTextDocument doc(QStringLiteral("line1\nline2\nline3\n"));
    QVector<SqlEditorDiagnostic> diags;
    SqlEditorDiagnostic d1;
    d1.begin = 0;
    d1.end = 5;
    d1.message = QStringLiteral("err one");
    d1.error = true;
    d1.ruleId = QStringLiteral("r.err");
    diags.push_back(d1);

    SqlEditorDiagnostic d2;
    d2.begin = 6;
    d2.end = 11;
    d2.message = QStringLiteral("warn two");
    d2.error = false;
    d2.warning = true;
    d2.severity = quesail::sql::compiler::DiagnosticSeverity::Warning;
    d2.ruleId = QStringLiteral("r.warn");
    diags.push_back(d2);

    SqlEditorDiagnostic d3;
    d3.begin = 12;
    d3.end = 17;
    d3.message = QStringLiteral("info three");
    d3.error = false;
    d3.severity = quesail::sql::compiler::DiagnosticSeverity::Info;
    d3.ruleId = QStringLiteral("r.info");
    diags.push_back(d3);

    auto *copyAllBtn = pane.findChild<QPushButton *>(QStringLiteral("problemsCopyAllBtn"));
    auto *filter = pane.findChild<QComboBox *>(QStringLiteral("problemsSeverityFilter"));
    auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("problemsTree"));
    QVERIFY(copyAllBtn && filter && tree);
    QVERIFY(!copyAllBtn->isEnabled());
    QCOMPARE(tree->selectionMode(), QAbstractItemView::ExtendedSelection);

    pane.setDiagnostics(diags, &doc, false);
    QVERIFY(copyAllBtn->isEnabled());
    QCOMPARE(tree->topLevelItemCount(), 3);

    // 1. Copy All copies every visible problem in order
    copyAllBtn->click();
    const QString allText = QApplication::clipboard()->text();
    const QStringList allLines = allText.split(QLatin1Char('\n'));
    QCOMPARE(allLines.size(), 3);
    QVERIFY(allLines[0].contains(QStringLiteral("[r.err] err one")));
    QVERIFY(allLines[1].contains(QStringLiteral("[r.warn] warn two")));
    QVERIFY(allLines[2].contains(QStringLiteral("[r.info] info three")));

    // 2. Multi-selection + Copy shortcut copies selected rows in order
    tree->clearSelection();
    tree->topLevelItem(0)->setSelected(true);
    tree->topLevelItem(2)->setSelected(true);
    auto *shortcut = tree->findChild<QShortcut *>();
    QVERIFY(shortcut);
    emit shortcut->activated();
    const QStringList selLines = QApplication::clipboard()->text().split(QLatin1Char('\n'));
    QCOMPARE(selLines.size(), 2);
    QVERIFY(selLines[0].contains(QStringLiteral("err one")));
    QVERIFY(selLines[1].contains(QStringLiteral("info three")));

    // 3. Filtering restricts Copy All to visible rows only
    filter->setCurrentIndex(filter->findData(QStringLiteral("warning")));
    QCOMPARE(tree->topLevelItemCount(), 1);
    copyAllBtn->click();
    const QString filteredText = QApplication::clipboard()->text();
    QVERIFY(filteredText.contains(QStringLiteral("warn two")));
    QVERIFY(!filteredText.contains(QStringLiteral("err one")));
    QVERIFY(!filteredText.contains(QStringLiteral("info three")));
  }
};

QTEST_MAIN(FormatterSettingsTest)
#include "formatter_settings_test.moc"
