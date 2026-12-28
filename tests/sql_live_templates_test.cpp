// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_live_templates.hpp"

#include <QtTest>

class SqlLiveTemplatesTest final : public QObject {
    Q_OBJECT

private slots:
    void parsesTabStopsAndMirroredGroups() {
        const auto res = quesail::parseLiveTemplateBody(
            QStringLiteral("WITH ${1:cte_name} AS (SELECT ${2:*} FROM t) SELECT * FROM ${1:cte_name};$END$"));
        QVERIFY(res.matched);
        QVERIFY(!res.expandedText.contains(QStringLiteral("$END$")));
        QCOMPARE(res.groups.size(), 2);
        QCOMPARE(res.groups.at(0).index, 1);
        QCOMPARE(res.groups.at(0).spans.size(), 2); // Mirrored $1
        QCOMPARE(res.groups.at(1).index, 2);
    }

    void expandsDialectAwarePostfixRules() {
        const QString pgSql = QStringLiteral("public.orders.top");
        const auto pg = quesail::tryExpandSqlPostfix(pgSql, pgSql.size(), quesail::DatabaseKind::PostgreSQL);
        QVERIFY(pg.matched);
        QVERIFY(pg.expandedText.contains(QStringLiteral("LIMIT 100")));

        const QString msSql = QStringLiteral("dbo.orders.top");
        const auto ms = quesail::tryExpandSqlPostfix(msSql, msSql.size(), quesail::DatabaseKind::SQLServer);
        QVERIFY(ms.matched);
        QVERIFY(ms.expandedText.contains(QStringLiteral("SELECT TOP 100 * FROM dbo.orders")));

        const QString oraSql = QStringLiteral("orders.top");
        const auto ora = quesail::tryExpandSqlPostfix(oraSql, oraSql.size(), quesail::DatabaseKind::Oracle);
        QVERIFY(ora.matched);
        QVERIFY(ora.expandedText.contains(QStringLiteral("FETCH FIRST 100 ROWS ONLY")));

        // Comment/string guard
        const QString inComment = QStringLiteral("-- orders.sel");
        QVERIFY(!quesail::tryExpandSqlPostfix(inComment, inComment.size(), quesail::DatabaseKind::PostgreSQL).matched);
        const QString inString = QStringLiteral("SELECT 'orders.sel");
        QVERIFY(!quesail::tryExpandSqlPostfix(inString, inString.size(), quesail::DatabaseKind::PostgreSQL).matched);
    }

    void expandsBuiltInLiveTemplates() {
        const auto tpls = quesail::builtInSqlLiveTemplates();
        const QString text = QStringLiteral("selg");
        const auto res = quesail::tryExpandSqlLiveTemplate(text, text.size(), tpls);
        QVERIFY(res.matched);
        QVERIFY(res.expandedText.contains(QStringLiteral("GROUP BY")));
        QCOMPARE(res.groups.at(0).spans.size(), 2);

        // Dot-prefixed word should NOT match plain live template.
        const QString dotted = QStringLiteral("orders.sel");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(dotted, dotted.size(), tpls).matched);
    }
};

QTEST_MAIN(SqlLiveTemplatesTest)
#include "sql_live_templates_test.moc"
