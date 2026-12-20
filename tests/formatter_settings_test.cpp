#include "application_settings.hpp"
#include "editor_diagnostics.hpp"
#include "sql_problems_pane.hpp"
#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QPushButton>
#include <QSet>
#include <QShortcut>
#include <QTemporaryDir>
#include <QTextBlock>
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

  void brokenMultiStatementScriptDiagnosticsIsolated() {
    const QString script = QStringLiteral(
        "-- 31. 全角括号混入\n"
        "select employee_id from employees where (dept_id＝'D01'）and salary>3000;\n\n"
        "-- 33. 反斜杠转义未处理\n"
        "select 'C:\\path\\' || employee_name from employees;\n\n"
        "-- 34. 多行字符串字面量跨行\n"
        "select '第一行\n"
        "第二行\n"
        "第三行' as multi_line from dual;\n\n"
        "-- 35. 十六进制字面量\n"
        "select 0x1F, X'1F', 0b1010 from dual;\n\n"
        "-- 45. 括号不匹配（缺少右括号）\n"
        "select employee_id from employees where (dept_id='D01' and salary>3000;\n\n"
        "-- 46. 括号不匹配（多出右括号）\n"
        "select employee_id from employees where dept_id='D01' and salary>3000);\n\n"
        "-- 47. 引号不匹配（缺少右引号）\n"
        "select 'unclosed string from dual;\n\n"
        "-- 50. 关键字作为标识符未加引号\n"
        "select select, from, where from employees;\n\n"
        "-- 64. WHERE 中聚合函数非法使用\n"
        "select dept_id from employees where count(*)>5 group by dept_id;\n\n"
        "-- 65. SELECT 中非聚合列未入 GROUP BY\n"
        "select dept_id, employee_name, count(*) from employees group by dept_id;\n\n"
        "-- 69. CROSS JOIN 后带 ON（非法）\n"
        "select * from employees cross join departments on employees.dept_id=departments.department_id;\n\n"
        "-- 71. 子查询返回多列但比较单值\n"
        "select * from employees where dept_id=(select department_id,department_name from departments where parent_id is null);\n\n"
        "-- 74. NOT IN 遇到 NULL 的语义陷阱\n"
        "select * from employees where dept_id not in (select parent_id from departments);\n\n"
        "-- 77. UNION 列数不匹配\n"
        "select employee_id,employee_name from employees union select department_id from departments;\n");

    auto cancel = std::make_shared<std::atomic_bool>(false);
    const auto result = checkEditorSql(script, quesail::DatabaseKind::Dameng, {}, {}, cancel);
    QVERIFY2(result.diagnostics.size() >= 10,
             qPrintable(QStringLiteral("Expected >=10 diagnostics, got %1 (status: %2)")
                            .arg(result.diagnostics.size())
                            .arg(result.status)));

    QTextDocument doc(script);
    QSet<int> reportedLines;
    for (const auto &d : result.diagnostics) {
      const QTextBlock block = doc.findBlock(qBound(0, d.begin, qMax(0, doc.characterCount() - 1)));
      if (block.isValid()) reportedLines.insert(block.blockNumber() + 1);
    }

    auto lineOf = [&](const QString &needle) {
      const int pos = script.indexOf(needle);
      Q_ASSERT(pos >= 0);
      return doc.findBlock(pos).blockNumber() + 1;
    };
    const QList<std::pair<QString, QString>> expectedMarkers = {
        {QStringLiteral("31"), QStringLiteral("dept_id＝'D01'）")},
        {QStringLiteral("35"), QStringLiteral("0x1F")},
        {QStringLiteral("45"), QStringLiteral("where (dept_id='D01'")},
        {QStringLiteral("46"), QStringLiteral("salary>3000);")},
        {QStringLiteral("47"), QStringLiteral("select 'unclosed string")},
        {QStringLiteral("50"), QStringLiteral("select select, from, where")},
        {QStringLiteral("64"), QStringLiteral("where count(*)>5")},
        {QStringLiteral("65"), QStringLiteral("select dept_id, employee_name, count(*)")},
        {QStringLiteral("69"), QStringLiteral("cross join departments on")},
        {QStringLiteral("71"), QStringLiteral("dept_id=(select department_id,department_name")},
        {QStringLiteral("74"), QStringLiteral("dept_id not in (select parent_id")},
        {QStringLiteral("77"), QStringLiteral("union select department_id from departments")},
    };
    for (const auto &[tag, needle] : expectedMarkers) {
      const int line = lineOf(needle);
      QVERIFY2(reportedLines.contains(line),
               qPrintable(QStringLiteral("Missing diagnostic for case -- %1 on line %2").arg(tag).arg(line)));
    }

    SqlProblemsPane pane;
    pane.setDiagnostics(result.diagnostics, &doc, false);
    QCOMPARE(pane.totalCount(), result.diagnostics.size());
  }
};

QTEST_MAIN(FormatterSettingsTest)
#include "formatter_settings_test.moc"
