// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_live_templates.hpp"

#include <QScopeGuard>
#include <QTemporaryDir>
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

        const QString dmSql = QStringLiteral("orders.top");
        const auto dm = quesail::tryExpandSqlPostfix(dmSql, dmSql.size(), quesail::DatabaseKind::Dameng);
        QVERIFY(dm.matched);
        QVERIFY(dm.expandedText.contains(QStringLiteral("SELECT TOP 100 * FROM orders")));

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

    void enforcesSpaceTriggerAndContextGuards() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto restore = qScopeGuard([] { quesail::setLiveTemplatesStoragePath({}); });
        quesail::setLiveTemplatesStoragePath(dir.filePath(QStringLiteral("live_templates.json")));
        quesail::resetAllCustomSqlLiveTemplates();

        const auto active = quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::PostgreSQL);
        quesail::LiveTemplateContext ctx;
        ctx.dialect = quesail::DatabaseKind::PostgreSQL;

        // sf + Space at statement start -> SELECT * FROM  (completionAfter = true)
        const QString sfStart = QStringLiteral("sf");
        const auto r1 = quesail::tryExpandSqlLiveTemplate(sfStart, sfStart.size(), active, true, ctx);
        QVERIFY(r1.matched);
        QCOMPARE(r1.expandedText, QStringLiteral("SELECT * FROM "));
        QVERIFY(r1.triggerCompletionAfter);

        // sf + Space mid-statement -> blocked by statementStartOnly
        const QString sfMid = QStringLiteral("SELECT sf");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(sfMid, sfMid.size(), active, true, ctx).matched);

        // sf after semicolon -> allowed
        const QString sfAfterSemi = QStringLiteral("SELECT 1; sf");
        QVERIFY(quesail::tryExpandSqlLiveTemplate(sfAfterSemi, sfAfterSemi.size(), active, true, ctx).matched);

        // w + Space mid-statement -> allowed
        const QString wMid = QStringLiteral("SELECT * FROM users w");
        const auto rW = quesail::tryExpandSqlLiveTemplate(wMid, wMid.size(), active, true, ctx);
        QVERIFY(rW.matched);
        QCOMPARE(rW.expandedText, QStringLiteral("WHERE "));

        // u.w -> blocked after dot
        const QString dotW = QStringLiteral("SELECT u.w");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(dotW, dotW.size(), active, true, ctx).matched);

        // SELECT 1 AS w -> blocked after AS
        const QString asW = QStringLiteral("SELECT 1 AS w");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(asW, asW.size(), active, true, ctx).matched);

        // Multi-line TabOnly template must NOT trigger on Space
        const QString cte = QStringLiteral("cte");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(cte, cte.size(), active, true, ctx).matched);
        QVERIFY(quesail::tryExpandSqlLiveTemplate(cte, cte.size(), active, false, ctx).matched);

        // Comment / string / backtick guards
        const QString comment = QStringLiteral("-- sf");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(comment, comment.size(), active, true, ctx).matched);
        const QString quoted = QStringLiteral("SELECT 'sf");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(quoted, quoted.size(), active, true, ctx).matched);
        const QString bt = QStringLiteral("SELECT `sf");
        QVERIFY(!quesail::tryExpandSqlLiveTemplate(bt, bt.size(), active, true, ctx).matched);
    }

    void verifiesDialectPrecedenceOverridesAndDisable() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto restore = qScopeGuard([] { quesail::setLiveTemplatesStoragePath({}); });
        quesail::setLiveTemplatesStoragePath(dir.filePath(QStringLiteral("live_templates.json")));
        quesail::resetAllCustomSqlLiveTemplates();

        auto findTrig = [](const QVector<quesail::SqlLiveTemplate> &list, const QString &trig) -> const quesail::SqlLiveTemplate * {
            for (int i = 0; i < int(list.size()); ++i) {
                if (list.at(i).trigger.compare(trig, Qt::CaseInsensitive) == 0)
                    return &list.at(i);
            }
            return nullptr;
        };

        // Dameng gets both Oracle family (dual) and exact DM8 (dm_sess, top)
        const auto dm = quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::Dameng);
        QVERIFY(findTrig(dm, QStringLiteral("dual")) != nullptr);
        QVERIFY(findTrig(dm, QStringLiteral("dm_sess")) != nullptr);
        QVERIFY(findTrig(dm, QStringLiteral("top")) != nullptr);
        QVERIFY(findTrig(dm, QStringLiteral("ctab"))->body.contains(QStringLiteral("VARCHAR2")));

        // MySQL gets InnoDB ctab and SHOW TABLES
        const auto my = quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::MySQL);
        QVERIFY(findTrig(my, QStringLiteral("st")) != nullptr);
        QVERIFY(findTrig(my, QStringLiteral("ctab"))->body.contains(QStringLiteral("ENGINE=InnoDB")));
        QVERIFY(findTrig(my, QStringLiteral("dm_sess")) == nullptr);

        // PG gets ON CONFLICT ups and lock
        const auto pg = quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::PostgreSQL);
        QVERIFY(findTrig(pg, QStringLiteral("ups"))->body.contains(QStringLiteral("ON CONFLICT")));
        QVERIFY(findTrig(pg, QStringLiteral("lock")) != nullptr);

        // SQL Server / SQLite / ClickHouse
        QVERIFY(findTrig(quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::SQLServer), QStringLiteral("nolock")) != nullptr);
        QVERIFY(findTrig(quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::SQLite), QStringLiteral("pg")) != nullptr);
        QVERIFY(findTrig(quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::ClickHouse), QStringLiteral("opt")) != nullptr);

        // User override & disabling a built-in
        quesail::SqlLiveTemplate overrideSf;
        overrideSf.id = QStringLiteral("builtin.global.sf");
        overrideSf.trigger = QStringLiteral("sf");
        overrideSf.body = QStringLiteral("SELECT * FROM ");
        overrideSf.scopeKind = quesail::TemplateScopeKind::Global;
        overrideSf.enabled = false;
        overrideSf.builtIn = true;

        quesail::SqlLiveTemplate customDmDual;
        customDmDual.id = QStringLiteral("user.dm.dual");
        customDmDual.trigger = QStringLiteral("dual");
        customDmDual.body = QStringLiteral("SELECT 999 FROM DUAL;");
        customDmDual.scopeKind = quesail::TemplateScopeKind::DatabaseKind;
        customDmDual.scopeKey = quesail::databaseKindKey(quesail::DatabaseKind::Dameng);
        customDmDual.triggerKey = quesail::TemplateTriggerKey::SpaceOrTab;
        customDmDual.builtIn = false;

        quesail::saveCustomSqlLiveTemplates(QVector<quesail::SqlLiveTemplate>{overrideSf, customDmDual});
        const auto dmAfter = quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::Dameng);
        QVERIFY(findTrig(dmAfter, QStringLiteral("sf")) == nullptr);
        QCOMPARE(findTrig(dmAfter, QStringLiteral("dual"))->body, QStringLiteral("SELECT 999 FROM DUAL;"));

        // Reset restores defaults
        quesail::resetAllCustomSqlLiveTemplates();
        const auto dmReset = quesail::activeSqlLiveTemplatesForDialect(quesail::DatabaseKind::Dameng);
        QVERIFY(findTrig(dmReset, QStringLiteral("sf")) != nullptr);
        QVERIFY(findTrig(dmReset, QStringLiteral("dual"))->body.contains(QStringLiteral("${1:1}")));
    }

    void adaptsKeywordCaseAndDynamicVariables() {
        const QString lower = quesail::applyTemplateKeywordCase(
            QStringLiteral("SELECT ${1:SELECT} FROM t WHERE name = 'SELECT'"),
            quesail::LiveTemplateKeywordCase::Lower);
        QCOMPARE(lower, QStringLiteral("select ${1:SELECT} from t where name = 'SELECT'"));

        const QString upper = quesail::applyTemplateKeywordCase(
            QStringLiteral("select * from t where a = 'from'"),
            quesail::LiveTemplateKeywordCase::Upper);
        QCOMPARE(upper, QStringLiteral("SELECT * FROM t WHERE a = 'from'"));

        quesail::LiveTemplateContext ctx;
        ctx.database = QStringLiteral("app_db");
        ctx.schema = QStringLiteral("biz");
        ctx.user = QStringLiteral("alice");
        ctx.clipboard = QStringLiteral("orders");
        const auto res = quesail::parseLiveTemplateBody(
            QStringLiteral("-- $DATE$ $USER$\nSELECT * FROM $DATABASE$.$SCHEMA$.$CLIPBOARD$;$END$"),
            0, 0, QStringLiteral("test"), ctx);
        QVERIFY(res.expandedText.contains(QStringLiteral("alice")));
        QVERIFY(res.expandedText.contains(QStringLiteral("app_db.biz.orders")));
        QVERIFY(!res.expandedText.contains(QStringLiteral("$DATE$")));
        QVERIFY(!res.expandedText.contains(QStringLiteral("$END$")));
    }

    void importsAndExportsJsonAndAutoReplaceTxt() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto restore = qScopeGuard([] { quesail::setLiveTemplatesStoragePath({}); });
        quesail::setLiveTemplatesStoragePath(dir.filePath(QStringLiteral("live_templates.json")));

        quesail::SqlLiveTemplateSettings st;
        st.liveTemplatesEnabled = true;
        st.autoReplaceOnSpace = false;
        st.followKeywordCase = false;
        st.showInCompletion = true;
        quesail::saveLiveTemplateSettings(st);
        const auto loadedSt = quesail::loadLiveTemplateSettings();
        QCOMPARE(loadedSt.autoReplaceOnSpace, false);
        QCOMPARE(loadedSt.followKeywordCase, false);
        QCOMPARE(loadedSt.showInCompletion, true);

        const QString txt = QStringLiteral(
            "# comment line\n"
            "// another comment\n"
            "sf=SELECT * FROM \n"
            "sel2=SELECT *\\nFROM t\n");
        const auto importedTxt = quesail::importAutoReplaceTxt(
            txt, quesail::TemplateScopeKind::DatabaseKind,
            quesail::databaseKindKey(quesail::DatabaseKind::Dameng));
        QCOMPARE(importedTxt.size(), 2);
        QCOMPARE(importedTxt.at(0).trigger, QStringLiteral("sf"));
        QVERIFY(importedTxt.at(0).triggerCompletionAfter);
        QCOMPARE(importedTxt.at(0).triggerKey, quesail::TemplateTriggerKey::SpaceOrTab);
        QVERIFY(importedTxt.at(1).body.contains(QLatin1Char('\n')));

        const QString exportedTxt = quesail::exportAutoReplaceTxt(importedTxt);
        QVERIFY(exportedTxt.contains(QStringLiteral("sf=SELECT * FROM ")));
        QVERIFY(exportedTxt.contains(QStringLiteral("sel2=SELECT *\\nFROM t")));

        const QByteArray jsonBytes = quesail::exportLiveTemplatesJson(importedTxt);
        QString err;
        const auto importedJson = quesail::importLiveTemplatesJson(jsonBytes, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(importedJson.size(), 2);
        QCOMPARE(importedJson.at(0).scopeKind, quesail::TemplateScopeKind::DatabaseKind);
    }
};

QTEST_MAIN(SqlLiveTemplatesTest)
#include "sql_live_templates_test.moc"
