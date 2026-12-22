// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_file_task.hpp"
#include "sqlite_fixture.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class SqlFileErrorContextTest final : public QObject {
    Q_OBJECT

private slots:
    void damengMultilineErrorShowsNearbyContextAndCaret() {
        QStringList sqlLines;
        sqlLines << QStringLiteral("CREATE OR REPLACE PROCEDURE demo_proc AS");
        for (int i = 2; i <= 18; ++i)
            sqlLines << QStringLiteral("  -- body line %1").arg(i);
        sqlLines << QStringLiteral("CREATE TABLE bad_nested (id INT);");
        for (int i = 20; i <= 24; ++i)
            sqlLines << QStringLiteral("  -- tail line %1").arg(i);
        const QString err = QStringLiteral("第 19 行, 第 1 列[CREATE]附近出现错误:\n语法分析出错");
        const QString out = quesail::formatSqlFileErrorEntry(
            QStringLiteral("skylerx-dm8-DM_DEMO.sql"), err, 112, sqlLines.join(QLatin1Char('\n')), 112);

        QVERIFY(out.contains(QStringLiteral("skylerx-dm8-DM_DEMO.sql 第 112 行")));
        QVERIFY(out.contains(QStringLiteral("（报错位于第 130 行）")));
        QVERIFY(out.contains(QStringLiteral("报错附近 SQL：")));
        QVERIFY(out.contains(QStringLiteral("  127 |   -- body line 16")));
        QVERIFY(out.contains(QStringLiteral("> 130 | CREATE TABLE bad_nested (id INT);")));
        QVERIFY(out.contains(QStringLiteral("      | ^")));
        QVERIFY(out.contains(QStringLiteral("  133 |   -- tail line 22")));
        QVERIFY(out.contains(QStringLiteral("导出失败 SQL")));
    }

    void leadingBlankLinesUseSpanStartLine() {
        const QString sql = QStringLiteral("\n\nSELECT 1\nFROM t1\nWHERE bad_col = 1");
        const QString out = quesail::formatSqlFileErrorEntry(
            QStringLiteral("script.sql"),
            QStringLiteral("第 5 行附近出现错误:\n无效的列名[bad_col]"),
            112, sql, 110);

        QVERIFY(out.contains(QStringLiteral("script.sql 第 112 行")));
        QVERIFY(out.contains(QStringLiteral("（报错位于第 114 行）")));
        QVERIFY(out.contains(QStringLiteral("> 114 | WHERE bad_col = 1")));
    }

    void postgresAndMysqlLinePatternsAreParsed() {
        const QString sql = QStringLiteral("SELECT\n  a,\n  bad_expr\nFROM t");
        const QString pgOut = quesail::formatSqlFileErrorEntry(
            QStringLiteral("pg.sql"), QStringLiteral("ERROR: syntax error\nLINE 3:   bad_expr"), 10, sql, 10);
        QVERIFY(pgOut.contains(QStringLiteral("（报错位于第 12 行）")));
        QVERIFY(pgOut.contains(QStringLiteral(">  12 |   bad_expr")));

        const QString myOut = quesail::formatSqlFileErrorEntry(
            QStringLiteral("my.sql"), QStringLiteral("You have an error in your SQL syntax ... at line 2"), 20, sql, 20);
        QVERIFY(myOut.contains(QStringLiteral("（报错位于第 21 行）")));
        QVERIFY(myOut.contains(QStringLiteral(">  21 |   a,")));
    }

    void sqliteEndToEndShowsFailingStatement() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = quesail::test::sqliteFixture(dir.path());
        const QString path = dir.filePath(QStringLiteral("failing.sql"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("CREATE TABLE ok_tbl (id INT);\nSELECT * FROM missing_table;\n");
        file.close();

        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        quesail::SqlFileTask req;
        req.files = {path};
        const auto res = quesail::executeSqlFileTask(profile, req, {quesail::cancellation(), {}});
        QVERIFY(res.error.contains(QStringLiteral("failing.sql 第 2 行")));
        QVERIFY(res.error.contains(QStringLiteral("missing_table")));
        QVERIFY(res.error.contains(QStringLiteral("失败语句：")));
        QVERIFY2(res.error.contains(QStringLiteral("    2 | SELECT * FROM missing_table")), qPrintable(res.error));
    }

    void longLineClippingAndEmptySqlFallback() {
        const QString longSql = QStringLiteral("SELECT '") + QString(260, QLatin1Char('x')) + QStringLiteral("' FROM t");
        const QString out = quesail::formatSqlFileErrorEntry(
            QStringLiteral("long.sql"), QStringLiteral("第 1 行, 第 150 列附近错误"), 1, longSql, 1);
        QVERIFY(out.contains(QStringLiteral("...")));
        QVERIFY(out.contains(QStringLiteral("^")));

        const QString emptyOut = quesail::formatSqlFileErrorEntry(
            QStringLiteral("empty.sql"), QStringLiteral("读取失败"), 0, {}, 0);
        QCOMPARE(emptyOut, QStringLiteral("empty.sql\n读取失败"));
    }
};

QTEST_GUILESS_MAIN(SqlFileErrorContextTest)
#include "sql_file_error_context_test.moc"
