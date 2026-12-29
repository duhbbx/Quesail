// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "application_settings_editor_prefs.hpp"
#include "editor.hpp"
#include "saved_sql_target_store.hpp"
#include "quesail/sql_param_template.hpp"
#include "quesail/statement_templates.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

TableDefinition makeSampleTable(const QString &db, const QString &schema, const QString &name) {
    TableDefinition def;
    def.node.kind = QStringLiteral("table");
    def.node.database = db;
    def.node.schema = schema;
    def.node.object = name;
    TableColumn id;
    id.name = QStringLiteral("id");
    id.type = QStringLiteral("INT");
    id.primaryKey = 1;
    id.autoIncrement = true;
    TableColumn userName;
    userName.name = QStringLiteral("user_name");
    userName.type = QStringLiteral("VARCHAR(64)");
    TableColumn reserved;
    reserved.name = QStringLiteral("order");
    reserved.type = QStringLiteral("INT");
    TableColumn mixed;
    mixed.name = QStringLiteral("DisplayName");
    mixed.type = QStringLiteral("VARCHAR(64)");
    def.columns = {id, userName, reserved, mixed};
    return def;
}

} // namespace

class EditorBehaviorSettingsTest final : public QObject {
    Q_OBJECT

private slots:
    void statementTemplateQuotingAndDatabaseQualifier() {
        // SQL Server: default keeps [dbo].[users], includeDatabaseName adds [appdb], unquoted keeps reserved/mixed quoted.
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::SQLServer;
            const auto def = makeSampleTable(QStringLiteral("appdb"), QStringLiteral("dbo"), QStringLiteral("users"));

            const QString defSelect = statementTemplate(p, def, StatementTemplate::Select);
            QVERIFY(defSelect.contains(QStringLiteral("FROM [dbo].[users];")));
            QVERIFY(defSelect.contains(QStringLiteral("[user_name]")));

            const QString withDb = statementTemplate(p, def, StatementTemplate::Select, {true, true});
            QVERIFY(withDb.contains(QStringLiteral("FROM [appdb].[dbo].[users];")));

            const QString unquoted = statementTemplate(p, def, StatementTemplate::Select, {false, false});
            QVERIFY(unquoted.contains(QStringLiteral("FROM dbo.users;")));
            QVERIFY(unquoted.contains(QStringLiteral("user_name")));
            QVERIFY(!unquoted.contains(QStringLiteral("[user_name]")));
            QVERIFY(unquoted.contains(QStringLiteral("[order]")));

            const QString unquotedWithDb = statementTemplate(p, def, StatementTemplate::Select, {false, true});
            QVERIFY(unquotedWithDb.contains(QStringLiteral("FROM appdb.dbo.users;")));
        }

        // PostgreSQL: includeDatabaseName adds "appdb"."public"."users"; mixed-case stays quoted.
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::PostgreSQL;
            const auto def = makeSampleTable(QStringLiteral("appdb"), QStringLiteral("public"), QStringLiteral("users"));

            const QString withDb = statementTemplate(p, def, StatementTemplate::Select, {true, true});
            QVERIFY(withDb.contains(QStringLiteral("FROM \"appdb\".\"public\".\"users\";")));

            const QString unquoted = statementTemplate(p, def, StatementTemplate::Select, {false, false});
            QVERIFY(unquoted.contains(QStringLiteral("FROM public.users;")));
            QVERIFY(unquoted.contains(QStringLiteral("user_name")));
            QVERIFY(unquoted.contains(QStringLiteral("\"DisplayName\"")));
            QVERIFY(unquoted.contains(QStringLiteral("\"order\"")));
        }

        // MySQL: unquoted drops backticks on plain identifiers but keeps reserved word quoted.
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::MySQL;
            const auto def = makeSampleTable(QStringLiteral("shop"), QString(), QStringLiteral("users"));

            const QString defSelect = statementTemplate(p, def, StatementTemplate::Select);
            QVERIFY(defSelect.contains(QStringLiteral("FROM `shop`.`users`;")));

            const QString unquoted = statementTemplate(p, def, StatementTemplate::Select, {false, false});
            QVERIFY(unquoted.contains(QStringLiteral("FROM shop.users;")));
            QVERIFY(!unquoted.contains(QStringLiteral("`user_name`")));
            QVERIFY(unquoted.contains(QStringLiteral("`order`")));
        }

        // SQLite: does not emit bogus 3-part db.schema.table even when includeDatabaseName is true.
        {
            ConnectionProfile p;
            p.driver = DatabaseKind::SQLite;
            const auto def = makeSampleTable(QStringLiteral("main"), QString(), QStringLiteral("users"));
            const QString withDb = statementTemplate(p, def, StatementTemplate::Select, {false, true});
            QVERIFY(withDb.contains(QStringLiteral("FROM users;")));
        }
    }

    void sqlTemplateParamSyntaxFiltering() {
        const QString sql = QStringLiteral("SELECT :user_id, {{region}}, ${tenant} FROM t WHERE a = 1");

        SqlTemplateScanOptions all;
        QCOMPARE(scanTemplateSqlParameters(sql, all).size(), 3);

        SqlTemplateScanOptions onlyColon{true, false, false};
        const auto colonOnly = scanTemplateSqlParameters(sql, onlyColon);
        QCOMPARE(colonOnly.size(), 1);
        QCOMPARE(colonOnly.first().name, QStringLiteral("user_id"));

        SqlTemplateScanOptions onlyMustache{false, true, false};
        const auto mustacheOnly = scanTemplateSqlParameters(sql, onlyMustache);
        QCOMPARE(mustacheOnly.size(), 1);
        QCOMPARE(mustacheOnly.first().name, QStringLiteral("region"));

        SqlTemplateScanOptions onlyDollar{false, false, true};
        const auto dollarOnly = scanTemplateSqlParameters(sql, onlyDollar);
        QCOMPARE(dollarOnly.size(), 1);
        QCOMPARE(dollarOnly.first().name, QStringLiteral("tenant"));

        SqlTemplateScanOptions none{false, false, false};
        QVERIFY(!hasTemplateSqlParameters(sql, none));
        QVERIFY(scanTemplateSqlParameters(sql, none).isEmpty());

        QHash<QString, QVariant> vals;
        vals.insert(QStringLiteral("user_id"), 42);
        vals.insert(QStringLiteral("region"), QStringLiteral("cn"));
        vals.insert(QStringLiteral("tenant"), QStringLiteral("t1"));
        QHash<QString, QueryParameterType> types;
        types.insert(QStringLiteral("user_id"), QueryParameterType::Integer);
        types.insert(QStringLiteral("region"), QueryParameterType::Text);
        types.insert(QStringLiteral("tenant"), QueryParameterType::Text);
        const QString rendered = renderTemplateSqlParameters(DatabaseKind::PostgreSQL, sql, vals, types, {}, onlyMustache);
        QVERIFY(rendered.contains(QStringLiteral(":user_id")));
        QVERIFY(rendered.contains(QStringLiteral("'cn'")));
        QVERIFY(rendered.contains(QStringLiteral("${tenant}")));
    }

    void settingsRoundTripAndExportImport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = dir.filePath(QStringLiteral("settings.json"));

        ApplicationSettings s;
        s.multiCursorMaxSelections = 2500;
        s.savedSqlOpenTarget = QStringLiteral("current");
        s.aiGeneratedSqlTarget = QStringLiteral("newTab");
        s.confirmCloseUnsavedQueryTab = false;
        s.unsavedSqlOnExit = QStringLiteral("ask");
        s.includeDatabaseInGeneratedSql = true;
        s.minimalSqlIdentifierQuoting = true;
        s.formatSqlOnSave = true;
        s.sqlParamSubstitution.enabled = true;
        s.sqlParamSubstitution.defaultPolicy = SqlParamSyntaxPolicy{true, true, false, true};
        s.sqlParamSubstitution.perDialect.insert(
            databaseKindKey(DatabaseKind::PostgreSQL), SqlParamSyntaxPolicy{false, false, true, true});

        saveApplicationSettings(settingsPath, s);
        const ApplicationSettings loaded = loadApplicationSettings(settingsPath);
        QCOMPARE(loaded.multiCursorMaxSelections, 2500);
        QCOMPARE(loaded.savedSqlOpenTarget, QStringLiteral("current"));
        QCOMPARE(loaded.aiGeneratedSqlTarget, QStringLiteral("newTab"));
        QCOMPARE(loaded.confirmCloseUnsavedQueryTab, false);
        QCOMPARE(loaded.unsavedSqlOnExit, QStringLiteral("ask"));
        QCOMPARE(loaded.includeDatabaseInGeneratedSql, true);
        QCOMPARE(loaded.minimalSqlIdentifierQuoting, true);
        QCOMPARE(loaded.formatSqlOnSave, true);
        QCOMPARE(loaded.sqlParamSubstitution, s.sqlParamSubstitution);

        const auto pgPolicy = effectiveSqlParamPolicy(loaded.sqlParamSubstitution, DatabaseKind::PostgreSQL);
        QVERIFY(!pgPolicy.positional);
        QVERIFY(!pgPolicy.colon);
        QVERIFY(pgPolicy.mustache);
        QVERIFY(pgPolicy.dollarBrace);

        const auto mysqlPolicy = effectiveSqlParamPolicy(loaded.sqlParamSubstitution, DatabaseKind::MySQL);
        QVERIFY(mysqlPolicy.positional);
        QVERIFY(mysqlPolicy.colon);
        QVERIFY(!mysqlPolicy.mustache);
        QVERIFY(mysqlPolicy.dollarBrace);

        const QByteArray bundle = exportSanitizedSettingsBundle(loaded);
        ApplicationSettings imported;
        QString err;
        QVERIFY2(importSanitizedSettingsBundle(bundle, imported, &err), qPrintable(err));
        QCOMPARE(imported.multiCursorMaxSelections, 2500);
        QCOMPARE(imported.savedSqlOpenTarget, QStringLiteral("current"));
        QCOMPARE(imported.aiGeneratedSqlTarget, QStringLiteral("newTab"));
        QCOMPARE(imported.unsavedSqlOnExit, QStringLiteral("ask"));
        QCOMPARE(imported.includeDatabaseInGeneratedSql, true);
        QCOMPARE(imported.sqlParamSubstitution, s.sqlParamSubstitution);

        // Disabled master switch turns all syntaxes off regardless of per-dialect rules.
        imported.sqlParamSubstitution.enabled = false;
        const auto offPolicy = effectiveSqlParamPolicy(imported.sqlParamSubstitution, DatabaseKind::MySQL);
        QVERIFY(!offPolicy.positional && !offPolicy.colon && !offPolicy.mustache && !offPolicy.dollarBrace);
    }

    void savedSqlTargetStorePersistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sqlPath = dir.filePath(QStringLiteral("report.sql"));
        QFile f(sqlPath);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write("SELECT 1;");
        f.close();

        QVERIFY(!lookupSavedSqlTarget(dir.path(), sqlPath).has_value());
        recordSavedSqlTarget(dir.path(), sqlPath, {QStringLiteral("conn-1"), QStringLiteral("sales"), QStringLiteral("dbo")});
        const auto hit = lookupSavedSqlTarget(dir.path(), sqlPath);
        QVERIFY(hit.has_value());
        QCOMPARE(hit->profileId, QStringLiteral("conn-1"));
        QCOMPARE(hit->database, QStringLiteral("sales"));
        QCOMPARE(hit->schema, QStringLiteral("dbo"));

        recordSavedSqlTarget(dir.path(), sqlPath, {QStringLiteral("conn-2"), QStringLiteral("hr"), QStringLiteral("public")});
        const auto updated = lookupSavedSqlTarget(dir.path(), sqlPath);
        QVERIFY(updated.has_value());
        QCOMPARE(updated->profileId, QStringLiteral("conn-2"));
        QCOMPARE(updated->database, QStringLiteral("hr"));
    }

    void multiCursorLimitAppliesToSelectAll() {
        SqlEditor editor;
        editor.setMaxMultiCursors(120);
        QCOMPARE(editor.maxMultiCursors(), 120);
        editor.setMaxMultiCursors(50);
        QCOMPARE(editor.maxMultiCursors(), 100);
        editor.setMaxMultiCursors(99999);
        QCOMPARE(editor.maxMultiCursors(), 10000);

        QStringList tokens;
        for (int i = 0; i < 160; ++i)
            tokens << QStringLiteral("tok");
        editor.setMaxMultiCursors(100);
        editor.setPlainText(tokens.join(QLatin1Char(' ')));
        QTextCursor c = editor.textCursor();
        c.setPosition(0);
        c.setPosition(3, QTextCursor::KeepAnchor);
        editor.setTextCursor(c);
        QVERIFY(editor.selectAllOccurrences());
        QCOMPARE(editor.multiCursorCount(), 100); // 1 primary + 99 secondary
    }

    void settingsEditorControlsSync() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ApplicationSettings initial;
        initial.minimalSqlIdentifierQuoting = false;
        initial.formatSqlOnSave = false;
        ApplicationSettingsEditor editor(nullptr, dir.filePath(QStringLiteral("settings.json")), initial);
        // Controls live under the internal dialog owned by ApplicationSettingsEditor.
        QDialog *dlg = nullptr;
        for (QWidget *w : QApplication::topLevelWidgets()) {
            if (auto *candidate = qobject_cast<QDialog *>(w);
                candidate && candidate->findChild<QCheckBox *>(QStringLiteral("settingsQuoteGeneratedSqlIdentifiers"))) {
                dlg = candidate;
                break;
            }
        }
        QVERIFY(dlg != nullptr);
        auto *quoteSwitch = dlg->findChild<QCheckBox *>(QStringLiteral("settingsQuoteGeneratedSqlIdentifiers"));
        auto *minimalSwitch = dlg->findChild<QCheckBox *>(QStringLiteral("settingsMinimalSqlQuoting"));
        auto *editorFormatSwitch = dlg->findChild<QCheckBox *>(QStringLiteral("settingsEditorFormatSqlOnSave"));
        auto *panelFormatSwitch = dlg->findChild<QCheckBox *>(QStringLiteral("formatSqlOnSave"));
        auto *maxMulti = dlg->findChild<QSpinBox *>(QStringLiteral("settingsMultiCursorMaxSelections"));
        auto *savedTarget = dlg->findChild<QComboBox *>(QStringLiteral("settingsSavedSqlOpenTarget"));
        auto *aiTarget = dlg->findChild<QComboBox *>(QStringLiteral("settingsAiGeneratedSqlTarget"));
        auto *confirmClose = dlg->findChild<QCheckBox *>(QStringLiteral("settingsConfirmCloseUnsavedQueryTab"));
        auto *unsavedExit = dlg->findChild<QComboBox *>(QStringLiteral("settingsUnsavedSqlOnExit"));
        auto *includeDb = dlg->findChild<QCheckBox *>(QStringLiteral("settingsIncludeDatabaseInGeneratedSql"));
        auto *paramEnabled = dlg->findChild<QCheckBox *>(QStringLiteral("settingsSqlParamSubEnabled"));
        auto *paramDialect = dlg->findChild<QComboBox *>(QStringLiteral("settingsSqlParamSubDialect"));
        auto *paramPos = dlg->findChild<QCheckBox *>(QStringLiteral("settingsSqlParamPositional"));
        auto *paramColon = dlg->findChild<QCheckBox *>(QStringLiteral("settingsSqlParamColon"));
        auto *paramMustache = dlg->findChild<QCheckBox *>(QStringLiteral("settingsSqlParamMustache"));
        auto *paramDollar = dlg->findChild<QCheckBox *>(QStringLiteral("settingsSqlParamDollarBrace"));

        QVERIFY(quoteSwitch && minimalSwitch && editorFormatSwitch && panelFormatSwitch);
        QVERIFY(maxMulti && savedTarget && aiTarget && confirmClose && unsavedExit && includeDb);
        QVERIFY(paramEnabled && paramDialect && paramPos && paramColon && paramMustache && paramDollar);

        QVERIFY(quoteSwitch->isChecked());
        QVERIFY(!minimalSwitch->isChecked());
        quoteSwitch->setChecked(false);
        QVERIFY(minimalSwitch->isChecked());
        minimalSwitch->setChecked(false);
        QVERIFY(quoteSwitch->isChecked());

        QVERIFY(!editorFormatSwitch->isChecked());
        QVERIFY(!panelFormatSwitch->isChecked());
        editorFormatSwitch->setChecked(true);
        QVERIFY(panelFormatSwitch->isChecked());
        panelFormatSwitch->setChecked(false);
        QVERIFY(!editorFormatSwitch->isChecked());

        paramEnabled->setChecked(false);
        QVERIFY(!paramDialect->isEnabled());
        QVERIFY(!paramPos->isEnabled());
        QVERIFY(!paramColon->isEnabled());
        QVERIFY(!paramMustache->isEnabled());
        QVERIFY(!paramDollar->isEnabled());
    }
};

QTEST_MAIN(EditorBehaviorSettingsTest)
#include "editor_behavior_settings_test.moc"
