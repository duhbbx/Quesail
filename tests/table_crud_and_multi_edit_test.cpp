// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "editor_multi_edit.hpp"
#include "favorite_queries_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/query_snippets.hpp"
#include "quesail/table_crud_templates.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

TableDefinition makeUsersTable(const QString &schema = QStringLiteral("app"),
                               bool withPk = true,
                               bool compositePk = false) {
    TableDefinition def;
    def.node.schema = schema;
    def.node.name = QStringLiteral("users");

    TableColumn idCol;
    idCol.name = QStringLiteral("id");
    idCol.type = QStringLiteral("BIGINT");
    idCol.primaryKey = withPk ? (compositePk ? 2 : 1) : 0;
    def.columns.append(idCol);

    if (compositePk) {
        TableColumn tenantCol;
        tenantCol.name = QStringLiteral("tenant_id");
        tenantCol.type = QStringLiteral("BIGINT");
        tenantCol.primaryKey = withPk ? 1 : 0;
        def.columns.append(tenantCol);
    }

    TableColumn nameCol;
    nameCol.name = QStringLiteral("user_name");
    nameCol.type = QStringLiteral("VARCHAR(64)");
    def.columns.append(nameCol);

    TableColumn statusCol;
    statusCol.name = QStringLiteral("status");
    statusCol.type = QStringLiteral("VARCHAR(16)");
    def.columns.append(statusCol);

    return def;
}

} // namespace

class TableCrudAndMultiEditTest : public QObject {
    Q_OBJECT

private slots:
    void crudTemplateLabelsAreNonEmpty() {
        const QVector<TableCrudTemplateKind> kinds = {
            TableCrudTemplateKind::SelectExplicit,
            TableCrudTemplateKind::InsertNamed,
            TableCrudTemplateKind::UpdateByPk,
            TableCrudTemplateKind::DeleteByPk,
            TableCrudTemplateKind::UpsertMerge,
            TableCrudTemplateKind::SelectCountGroupBy
        };
        for (int i = 0; i < int(kinds.size()); ++i) {
            const QString label = tableCrudTemplateLabel(kinds.at(i));
            QVERIFY(!label.trimmed().isEmpty());
            QVERIFY(!label.endsWith(QStringLiteral("...")));
            QVERIFY(!label.endsWith(QChar(0x2026)));
        }
    }

    void mysqlCrudAndUpsertTemplates() {
        const TableDefinition def = makeUsersTable(QStringLiteral("shop"), true, false);
        const QString selectSql = buildTableCrudTemplateSql(def, DatabaseKind::MySQL,
                                                            TableCrudTemplateKind::SelectExplicit);
        QVERIFY(selectSql.contains(QStringLiteral("`shop`.`users`")));
        QVERIFY(selectSql.contains(QStringLiteral("`user_name`")));
        QVERIFY(selectSql.contains(QStringLiteral("LIMIT 100")));

        const QString insertSql = buildTableCrudTemplateSql(def, DatabaseKind::MySQL,
                                                            TableCrudTemplateKind::InsertNamed);
        QVERIFY(insertSql.contains(QStringLiteral("INSERT INTO `shop`.`users`")));
        QVERIFY(insertSql.contains(QStringLiteral(":user_name")));

        const QString updateSql = buildTableCrudTemplateSql(def, DatabaseKind::MySQL,
                                                            TableCrudTemplateKind::UpdateByPk);
        QVERIFY(updateSql.contains(QStringLiteral("UPDATE `shop`.`users`")));
        QVERIFY(updateSql.contains(QStringLiteral("WHERE `id` = :id")));

        const QString deleteSql = buildTableCrudTemplateSql(def, DatabaseKind::MySQL,
                                                            TableCrudTemplateKind::DeleteByPk);
        QVERIFY(deleteSql.contains(QStringLiteral("DELETE FROM `shop`.`users`")));
        QVERIFY(deleteSql.contains(QStringLiteral("WHERE `id` = :id")));

        const QString upsertSql = buildTableCrudTemplateSql(def, DatabaseKind::MySQL,
                                                            TableCrudTemplateKind::UpsertMerge);
        QVERIFY(upsertSql.contains(QStringLiteral("ON DUPLICATE KEY UPDATE")));
        QVERIFY(upsertSql.contains(QStringLiteral("`user_name` = VALUES(`user_name`)")));

        const QString groupSql = buildTableCrudTemplateSql(def, DatabaseKind::MySQL,
                                                           TableCrudTemplateKind::SelectCountGroupBy);
        QVERIFY(groupSql.contains(QStringLiteral("COUNT(*) AS row_count")));
        QVERIFY(groupSql.contains(QStringLiteral("GROUP BY `user_name`")));
    }

    void postgresSqliteDuckDbOnConflictTemplates() {
        const TableDefinition def = makeUsersTable(QStringLiteral("public"), true, true);
        const QVector<DatabaseKind> pgKinds = {
            DatabaseKind::PostgreSQL,
            DatabaseKind::SQLite,
            DatabaseKind::DuckDb,
            DatabaseKind::CockroachDb,
            DatabaseKind::Kingbase,
            DatabaseKind::OpenGauss
        };
        for (int i = 0; i < int(pgKinds.size()); ++i) {
            const QString upsert = buildTableCrudTemplateSql(def, pgKinds.at(i),
                                                             TableCrudTemplateKind::UpsertMerge);
            QVERIFY(upsert.contains(QStringLiteral("\"public\".\"users\"")));
            // Composite PK order must place tenant_id (1) before id (2).
            QVERIFY(upsert.contains(QStringLiteral("ON CONFLICT (\"tenant_id\", \"id\") DO UPDATE SET")));
            QVERIFY(upsert.contains(QStringLiteral("\"user_name\" = EXCLUDED.\"user_name\"")));
        }
    }

    void oracleSqlServerDamengMergeTemplates() {
        const TableDefinition def = makeUsersTable(QStringLiteral("HR"), true, false);

        const QString oracleMerge = buildTableCrudTemplateSql(def, DatabaseKind::Oracle,
                                                              TableCrudTemplateKind::UpsertMerge);
        QVERIFY(oracleMerge.contains(QStringLiteral("MERGE INTO \"HR\".\"users\" tgt")));
        QVERIFY(oracleMerge.contains(QStringLiteral("FROM DUAL")));
        QVERIFY(oracleMerge.contains(QStringLiteral("WHEN MATCHED THEN")));
        QVERIFY(oracleMerge.contains(QStringLiteral("WHEN NOT MATCHED THEN")));

        const QString damengMerge = buildTableCrudTemplateSql(def, DatabaseKind::Dameng,
                                                              TableCrudTemplateKind::UpsertMerge);
        QVERIFY(damengMerge.contains(QStringLiteral("MERGE INTO \"HR\".\"users\" tgt")));
        QVERIFY(damengMerge.contains(QStringLiteral("FROM DUAL")));

        const QString mssqlSelect = buildTableCrudTemplateSql(def, DatabaseKind::SQLServer,
                                                              TableCrudTemplateKind::SelectExplicit);
        QVERIFY(mssqlSelect.contains(QStringLiteral("SELECT TOP (100)")));
        QVERIFY(mssqlSelect.contains(QStringLiteral("[HR].[users]")));

        const QString mssqlMerge = buildTableCrudTemplateSql(def, DatabaseKind::SQLServer,
                                                             TableCrudTemplateKind::UpsertMerge);
        QVERIFY(mssqlMerge.contains(QStringLiteral("MERGE INTO [HR].[users] tgt")));
        QVERIFY(!mssqlMerge.contains(QStringLiteral("FROM DUAL")));
        QVERIFY(mssqlMerge.endsWith(QLatin1Char(';')));
    }

    void noPkAndObjectPkFallback() {
        const TableDefinition noPkDef = makeUsersTable(QStringLiteral("app"), false, false);
        const QString upd = buildTableCrudTemplateSql(noPkDef, DatabaseKind::MySQL,
                                                      TableCrudTemplateKind::UpdateByPk);
        const QString del = buildTableCrudTemplateSql(noPkDef, DatabaseKind::PostgreSQL,
                                                      TableCrudTemplateKind::DeleteByPk);
        const QString ups = buildTableCrudTemplateSql(noPkDef, DatabaseKind::Oracle,
                                                      TableCrudTemplateKind::UpsertMerge);
        const QString expectedWarn = QStringLiteral("-- 未检测到主键，请核对 WHERE 条件");
        QVERIFY(upd.contains(expectedWarn));
        QVERIFY(del.contains(expectedWarn));
        QVERIFY(ups.contains(expectedWarn));

        // PK defined via def.objects instead of col.primaryKey
        TableDefinition objPkDef = makeUsersTable(QStringLiteral("app"), false, false);
        TableObject pkObj;
        pkObj.kind = TableObjectKind::Index;
        pkObj.name = QStringLiteral("PRIMARY");
        pkObj.unique = true;
        pkObj.constraint = true;
        pkObj.columns = QStringList{QStringLiteral("id")};
        objPkDef.objects.append(pkObj);
        const QString delWithObjPk = buildTableCrudTemplateSql(objPkDef, DatabaseKind::MySQL,
                                                               TableCrudTemplateKind::DeleteByPk);
        QVERIFY(!delWithObjPk.contains(expectedWarn));
        QVERIFY(delWithObjPk.contains(QStringLiteral("WHERE `id` = :id")));

        // Non-upsert fallback dialect
        const QString fallback = buildTableCrudTemplateSql(makeUsersTable(), DatabaseKind::ClickHouse,
                                                           TableCrudTemplateKind::UpsertMerge);
        QVERIFY(fallback.contains(QStringLiteral("INSERT INTO")));
    }

    void sqlWordOccurrenceScanSkipsStringsAndComments() {
        const QString sql = QStringLiteral(
            "SELECT u.id, u.user_id, 'id ''id'' \\'id\\'' AS lbl -- id in line comment\n"
            "/* id in block comment */ FROM users u WHERE U.id = :id AND u.Id > 0;");

        int start = -1;
        QCOMPARE(extractWordAtSqlCursor(sql, 9, &start), QStringLiteral("id"));
        QCOMPARE(start, 9);
        // Cursor directly after word end still resolves word
        QCOMPARE(extractWordAtSqlCursor(sql, 11, nullptr), QStringLiteral("id"));

        const QVector<SqlWordOccurrence> ci = findAllWordOccurrencesInSql(sql, QStringLiteral("id"), false);
        // Matches: u.id, :id, u.Id (3 matches; skips user_id, string, line comment, block comment)
        // Wait: U.id is also a match -> total 4 matches!
        QCOMPARE(int(ci.size()), 4);

        const QVector<SqlWordOccurrence> cs = findAllWordOccurrencesInSql(sql, QStringLiteral("id"), true);
        // Matches: u.id, U.id, :id (3 lowercase matches; skips u.Id)
        QCOMPARE(int(cs.size()), 3);
    }

    void favoriteQueryParamExtractionAndSubstitution() {
        const QString sql = QStringLiteral(
            "SELECT id::bigint, name, ':ignored_str', '{{ignored_str}}' -- :ignored_line\n"
            "/* :ignored_block {{ignored_block}} */ {{snippet: base_filter}}\n"
            "FROM users WHERE id = :id AND tenant = {{tenant_id}} "
            "AND status = {{ status }} AND backup_id = :id AND tag = 'foo:bar';");

        const QStringList params = extractFavoriteQueryParams(sql);
        const QStringList expected = QStringList{
            QStringLiteral("id"),
            QStringLiteral("tenant_id"),
            QStringLiteral("status")
        };
        QCOMPARE(params, expected);

        QHash<QString, QString> values;
        values.insert(QStringLiteral("id"), QStringLiteral("42"));
        values.insert(QStringLiteral("tenant_id"), QStringLiteral("'acme'"));
        values.insert(QStringLiteral("status"), QStringLiteral("'active'"));

        const QString applied = applyFavoriteQueryParams(sql, values);
        QVERIFY(applied.contains(QStringLiteral("id::bigint")));
        QVERIFY(applied.contains(QStringLiteral("':ignored_str'")));
        QVERIFY(applied.contains(QStringLiteral("'{{ignored_str}}'")));
        QVERIFY(applied.contains(QStringLiteral("-- :ignored_line")));
        QVERIFY(applied.contains(QStringLiteral("/* :ignored_block {{ignored_block}} */")));
        QVERIFY(applied.contains(QStringLiteral("{{snippet: base_filter}}")));
        QVERIFY(applied.contains(QStringLiteral("WHERE id = 42 AND tenant = 'acme' AND status = 'active' AND backup_id = 42")));
        QVERIFY(applied.contains(QStringLiteral("tag = 'foo:bar'")));
    }

    void editorMultiEditSingleUndoAndThemes() {
        QPlainTextEdit editor;
        const QString original = QStringLiteral(
            "SELECT orders.id, orders.total -- orders comment\n"
            "FROM orders WHERE orders.status = 'orders';");
        editor.setPlainText(original);

        ui::EditorMultiEditController controller(&editor);
        QTextCursor cur = editor.textCursor();
        cur.setPosition(8); // inside first "orders"
        editor.setTextCursor(cur);

        QVERIFY(controller.selectNextOccurrence());
        QCOMPARE(controller.currentTargetWord(), QStringLiteral("orders"));
        QCOMPARE(controller.highlightCount(), 4);
        QCOMPARE(editor.extraSelections().size(), 4);
        QCOMPARE(editor.textCursor().selectedText(), QStringLiteral("orders"));

        const int firstStart = editor.textCursor().selectionStart();
        QVERIFY(controller.selectNextOccurrence());
        QVERIFY(editor.textCursor().selectionStart() > firstStart);

        // Cycle through built-in themes and verify highlight refresh works cleanly.
        const QStringList themes = builtinThemeIds();
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            controller.refreshHighlights();
            QCOMPARE(editor.extraSelections().size(), 4);
        }

        const int replaced = controller.renameAllOccurrences(QStringLiteral("sales_orders"), false);
        QCOMPARE(replaced, 4);
        const QString expectedAfter = QStringLiteral(
            "SELECT sales_orders.id, sales_orders.total -- orders comment\n"
            "FROM sales_orders WHERE sales_orders.status = 'orders';");
        QCOMPARE(editor.toPlainText(), expectedAfter);

        // Single undo restores all 4 replacements at once.
        editor.undo();
        QCOMPARE(editor.toPlainText(), original);

        editor.redo();
        QCOMPARE(editor.toPlainText(), expectedAfter);

        controller.clearHighlights();
        QCOMPARE(editor.extraSelections().size(), 0);
    }

    void favoriteQueriesDialogOffscreenSmokeAndThemes() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString storePath = localStorePath(tempDir.path());

        updateQuerySnippets(storePath, [](QuerySnippetLibrary &lib) {
            QuerySnippet s1;
            s1.id = QStringLiteral("fav-1");
            s1.profileId = QStringLiteral("conn-a");
            s1.database = QStringLiteral("app_db");
            s1.name = QStringLiteral("按 ID 查询用户");
            s1.description = QStringLiteral("快速检索单个用户记录");
            s1.sql = QStringLiteral("SELECT * FROM users WHERE id = :id AND role = {{role}};");
            lib.snippets.append(s1);

            QuerySnippet s2;
            s2.id = QStringLiteral("fav-2");
            s2.profileId = QStringLiteral("conn-b");
            s2.database = QStringLiteral("other_db");
            s2.name = QStringLiteral("其他库健康检查");
            s2.description = QStringLiteral("连接测试");
            s2.sql = QStringLiteral("SELECT 1;");
            lib.snippets.append(s2);
        });

        ui::FavoriteQueriesContext ctx;
        ctx.storePath = storePath;
        ctx.profileId = QStringLiteral("conn-a");
        ctx.profileName = QStringLiteral("Local Dev");
        ctx.database = QStringLiteral("app_db");
        ctx.kind = DatabaseKind::PostgreSQL;

        ui::FavoriteQueriesDialog dlg(ctx);
        QCOMPARE(dlg.visibleFavoriteCount(), 2);

        // Toggle scope filter
        auto checks = dlg.findChildren<QCheckBox *>();
        QCheckBox *scopeCheck = nullptr;
        for (int i = 0; i < int(checks.size()); ++i) {
            if (checks.at(i)->text().contains(QStringLiteral("当前连接"))) {
                scopeCheck = checks.at(i);
                break;
            }
        }
        QVERIFY(scopeCheck != nullptr);
        scopeCheck->setChecked(true);
        QCOMPARE(dlg.visibleFavoriteCount(), 1);
        QVERIFY(dlg.selectFavoriteById(QStringLiteral("fav-1")));

        // Verify parameter table auto-detected :id and {{role}}
        auto *paramTable = dlg.findChild<QTableWidget *>();
        QVERIFY(paramTable != nullptr);
        QCOMPARE(paramTable->rowCount(), 2);
        QCOMPARE(paramTable->item(0, 0)->text(), QStringLiteral("id"));
        QCOMPARE(paramTable->item(1, 0)->text(), QStringLiteral("role"));

        paramTable->item(0, 1)->setText(QStringLiteral("7"));
        paramTable->item(1, 1)->setText(QStringLiteral("'admin'"));
        QCOMPARE(dlg.resolvedPreviewSql(),
                 QStringLiteral("SELECT * FROM users WHERE id = 7 AND role = 'admin';"));

        QSignalSpy insertSpy(&dlg, &ui::FavoriteQueriesDialog::insertSqlRequested);
        QSignalSpy runSpy(&dlg, &ui::FavoriteQueriesDialog::runSqlRequested);

        const auto buttons = dlg.findChildren<QPushButton *>();
        for (int i = 0; i < int(buttons.size()); ++i) {
            const QString text = buttons.at(i)->text();
            if (text == QStringLiteral("插入编辑器"))
                buttons.at(i)->click();
            else if (text == QStringLiteral("立即运行"))
                buttons.at(i)->click();
        }
        QCOMPARE(insertSpy.count(), 1);
        QCOMPARE(runSpy.count(), 1);
        QCOMPARE(insertSpy.at(0).at(0).toString(),
                 QStringLiteral("SELECT * FROM users WHERE id = 7 AND role = 'admin';"));

        // Verify 4-theme refresh runs cleanly without crashing.
        const QStringList themeIds = builtinThemeIds();
        for (int i = 0; i < int(themeIds.size()); ++i) {
            setCurrentThemeId(themeIds.at(i));
            ui::applyTheme(&dlg);
            ui::notifyThemeRefreshes();
        }
        setCurrentThemeId(QStringLiteral("light"));
    }
};

QTEST_MAIN(TableCrudAndMultiEditTest)
#include "table_crud_and_multi_edit_test.moc"
