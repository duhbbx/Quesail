// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "drop_impact_panel.hpp"
#include "namespace_dialog.hpp"
#include "object_dialogs.hpp"
#include "quesail/database.hpp"
#include "quesail/drop_impact.hpp"
#include "quesail/local_store.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/object_management.hpp"
#include "quesail/query_service.hpp"
#include "quesail/sequence_design.hpp"
#include "table_task_dialog.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <sqlite3.h>

using namespace quesail;
using namespace quesail::ui;

namespace {
bool execSqlite(const QString &path, const char *sql) {
    sqlite3 *db = nullptr;
    if (sqlite3_open(path.toUtf8().constData(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return false;
    }
    char *err = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err);
    if (err) sqlite3_free(err);
    sqlite3_close(db);
    return rc == SQLITE_OK;
}

const DropImpactItem *findItem(const DropImpactResult &res, const QString &kind,
                               const QString &object, const QString &schema = {}) {
    for (const auto &it : res.items) {
        if (it.object.kind == kind && it.object.object == object &&
            (schema.isEmpty() || it.object.schema == schema))
            return &it;
    }
    return nullptr;
}
} // namespace

class DropImpactTest final : public QObject {
    Q_OBJECT

private slots:
    void graphTraversalDirectIndirectAndRoles() {
        CatalogNode target;
        target.kind = QStringLiteral("table");
        target.database = QStringLiteral("app");
        target.schema = QStringLiteral("public");
        target.object = QStringLiteral("orders");
        target.name = QStringLiteral("orders");

        const CatalogDependencyObject orders{QStringLiteral("table"), {}, QStringLiteral("public"), QStringLiteral("orders"), {}, {}};
        const CatalogDependencyObject vOrders{QStringLiteral("view"), {}, QStringLiteral("public"), QStringLiteral("v_orders"), {}, {}};
        const CatalogDependencyObject mvSales{QStringLiteral("materializedView"), {}, QStringLiteral("public"), QStringLiteral("mv_sales"), {}, {}};
        const CatalogDependencyObject vExt{QStringLiteral("view"), {}, QStringLiteral("analytics"), QStringLiteral("v_ext"), {}, {}};
        const CatalogDependencyObject orderItems{QStringLiteral("table"), {}, QStringLiteral("public"), QStringLiteral("order_items"), {}, {}};
        const CatalogDependencyObject shipment{QStringLiteral("table"), {}, QStringLiteral("public"), QStringLiteral("shipment"), {}, {}};
        const CatalogDependencyObject fnCalc{QStringLiteral("function"), {}, QStringLiteral("public"), QStringLiteral("fn_calc"), {}, {}};
        const CatalogDependencyObject trAudit{QStringLiteral("trigger"), {}, QStringLiteral("public"), QStringLiteral("tr_audit"), QStringLiteral("orders"), {}};

        const QVector<CatalogDependencyEdge> edges{
            {vOrders, orders},
            {mvSales, vOrders},
            {vExt, vOrders},
            {orderItems, orders},
            {shipment, orderItems},
            {fnCalc, orders},
            {trAudit, orders},
        };

        const DropImpactResult res = computeDropImpactFromGraph(DatabaseKind::PostgreSQL, {target}, true, edges);
        QVERIFY(res.supported);

        const auto *itV = findItem(res, QStringLiteral("view"), QStringLiteral("v_orders"));
        QVERIFY(itV != nullptr);
        QCOMPARE(itV->role, DropImpactRole::CascadeDropped);
        QCOMPARE(itV->depth, 1);
        QVERIFY(!itV->crossSchema);

        const auto *itMv = findItem(res, QStringLiteral("materializedView"), QStringLiteral("mv_sales"));
        QVERIFY(itMv != nullptr);
        QCOMPARE(itMv->role, DropImpactRole::CascadeDropped);
        QCOMPARE(itMv->depth, 2);
        QVERIFY(itMv->viaLabel.contains(QStringLiteral("v_orders")));

        const auto *itExt = findItem(res, QStringLiteral("view"), QStringLiteral("v_ext"), QStringLiteral("analytics"));
        QVERIFY(itExt != nullptr);
        QCOMPARE(itExt->role, DropImpactRole::CascadeDropped);
        QCOMPARE(itExt->depth, 2);
        QVERIFY(itExt->crossSchema);

        const auto *itTr = findItem(res, QStringLiteral("trigger"), QStringLiteral("tr_audit"));
        QVERIFY(itTr != nullptr);
        QCOMPARE(itTr->role, DropImpactRole::CascadeDropped);
        QCOMPARE(itTr->depth, 1);

        const auto *itItems = findItem(res, QStringLiteral("table"), QStringLiteral("order_items"));
        QVERIFY(itItems != nullptr);
        QCOMPARE(itItems->role, DropImpactRole::ConstraintRemoved);
        QCOMPARE(itItems->depth, 1);
        // Must NOT propagate past FK table!
        QVERIFY(findItem(res, QStringLiteral("table"), QStringLiteral("shipment")) == nullptr);

        const auto *itFn = findItem(res, QStringLiteral("function"), QStringLiteral("fn_calc"));
        QVERIFY(itFn != nullptr);
        QCOMPARE(itFn->role, DropImpactRole::ReferenceBroken);
        QCOMPARE(itFn->depth, 1);
    }

    void schemaDropIncludesContainedAndCrossSchemaDependents() {
        CatalogNode schema;
        schema.kind = QStringLiteral("schema");
        schema.database = QStringLiteral("app");
        schema.schema = QStringLiteral("sales");
        schema.object = QStringLiteral("sales");
        schema.name = QStringLiteral("sales");

        const CatalogDependencyObject tbl{QStringLiteral("table"), {}, QStringLiteral("sales"), QStringLiteral("orders"), {}, {}};
        const CatalogDependencyObject extView{QStringLiteral("view"), {}, QStringLiteral("reporting"), QStringLiteral("v_report"), {}, {}};
        const CatalogDependencyObject extFk{QStringLiteral("table"), {}, QStringLiteral("billing"), QStringLiteral("invoices"), {}, {}};

        const DropImpactResult res = computeDropImpactFromGraph(
            DatabaseKind::PostgreSQL,
            {schema},
            true,
            {{extView, tbl}, {extFk, tbl}},
            {tbl});

        QCOMPARE(res.items.size(), 3);
        // Cross-schema dependents must be sorted ahead of contained schema objects.
        QVERIFY(res.items[0].crossSchema);
        QVERIFY(res.items[1].crossSchema);
        QCOMPARE(res.items[2].role, DropImpactRole::ContainedInSchema);
        QCOMPARE(res.items[2].object.object, QStringLiteral("orders"));
    }

    void sqliteLiveAnalyzeDropImpact() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("impact.sqlite"));
        QVERIFY(execSqlite(dbPath,
            "PRAGMA foreign_keys = ON;"
            "CREATE TABLE parent (id INTEGER PRIMARY KEY, name TEXT);"
            "CREATE TABLE child (id INTEGER PRIMARY KEY, parent_id INTEGER REFERENCES parent(id));"
            "CREATE VIEW v_parent AS SELECT id, name FROM parent;"
            "CREATE VIEW v_parent_2 AS SELECT id FROM v_parent;"
            "CREATE TRIGGER tr_parent AFTER INSERT ON parent BEGIN UPDATE parent SET name = NEW.name WHERE id = NEW.id; END;"));

        ConnectionProfile profile;
        profile.id = QStringLiteral("p-sqlite");
        profile.name = QStringLiteral("Impact SQLite");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dbPath;

        CatalogNode target;
        target.kind = QStringLiteral("table");
        target.database = QStringLiteral("main");
        target.object = QStringLiteral("parent");
        target.name = QStringLiteral("parent");

        auto db = connectDatabase(profile);
        const DropImpactResult res = analyzeDropImpact(*db, profile, {target}, true, cancellation());
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QVERIFY(res.supported);
        QVERIFY(findItem(res, QStringLiteral("view"), QStringLiteral("v_parent")) != nullptr);
        QVERIFY(findItem(res, QStringLiteral("view"), QStringLiteral("v_parent_2")) != nullptr);
        QVERIFY(findItem(res, QStringLiteral("trigger"), QStringLiteral("tr_parent")) != nullptr);
        const auto *child = findItem(res, QStringLiteral("table"), QStringLiteral("child"));
        QVERIFY(child != nullptr);
        QCOMPARE(child->role, DropImpactRole::ConstraintRemoved);
    }

    void preferenceSettingAndUiToggle() {
        QCOMPARE(ApplicationSettings{}.requireNameConfirmOnDrop, true);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = localStorePath(dir.path());

        ApplicationSettings s;
        s.requireNameConfirmOnDrop = false;
        saveApplicationSettings(storePath, s);
        QCOMPARE(loadApplicationSettings(storePath).requireNameConfirmOnDrop, false);

        ApplicationSettings imported;
        QString err;
        QVERIFY2(importSanitizedSettingsBundle(exportSanitizedSettingsBundle(s), imported, &err), qPrintable(err));
        QCOMPARE(imported.requireNameConfirmOnDrop, false);

        QWidget host;
        bool sawCheck = false;
        bool initialState = true;
        QTimer::singleShot(0, &host, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dialog) return;
            auto *check = dialog->findChild<QCheckBox *>(QStringLiteral("settingsRequireNameConfirmOnDrop"));
            if (!check) {
                dialog->reject();
                return;
            }
            sawCheck = true;
            initialState = check->isChecked();
            check->setChecked(true);
            if (auto *box = dialog->findChild<QDialogButtonBox *>())
                box->button(QDialogButtonBox::Save)->click();
        });

        QVERIFY(editApplicationSettings(&host, storePath, sql::compiler::Dialect::PostgreSQL, QStringLiteral("SELECT 1;")));
        QVERIFY(sawCheck);
        QCOMPARE(initialState, false);
        QCOMPARE(loadApplicationSettings(storePath).requireNameConfirmOnDrop, true);
    }

    void dropDialogsRespectRequireNameConfirmToggle() {
        QWidget host;
        ConnectionProfile pg;
        pg.name = QStringLiteral("PG");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("app");

        CatalogNode node;
        node.kind = QStringLiteral("view");
        node.database = QStringLiteral("app");
        node.schema = QStringLiteral("public");
        node.object = QStringLiteral("v_orders");
        node.name = QStringLiteral("v_orders");

        // DropImpactPanel renders rows & filters cleanly.
        {
            DropImpactPanel panel(pg, {node}, true, false, &host);
            DropImpactResult res;
            res.items = {
                {{QStringLiteral("view"), {}, QStringLiteral("public"), QStringLiteral("v_a"), {}, {}}, DropImpactRole::CascadeDropped, 1, {}, false},
                {{QStringLiteral("view"), {}, QStringLiteral("analytics"), QStringLiteral("v_b"), {}, {}}, DropImpactRole::CascadeDropped, 2, QStringLiteral("视图 public.v_a"), true},
                {{QStringLiteral("table"), {}, QStringLiteral("public"), QStringLiteral("t_c"), {}, {}}, DropImpactRole::ConstraintRemoved, 1, {}, false},
                {{QStringLiteral("table"), {}, QStringLiteral("public"), QStringLiteral("t_d"), {}, {}}, DropImpactRole::ConstraintRemoved, 1, {}, false},
                {{QStringLiteral("function"), {}, QStringLiteral("public"), QStringLiteral("fn_e"), {}, {}}, DropImpactRole::ReferenceBroken, 1, {}, false},
                {{QStringLiteral("trigger"), {}, QStringLiteral("public"), QStringLiteral("tr_f"), QStringLiteral("orders"), {}}, DropImpactRole::CascadeDropped, 1, {}, false},
            };
            panel.applyResult(res);
            QCOMPARE(panel.itemCount(), 6);
            auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("dropImpactTree"));
            QVERIFY(tree && !tree->isHidden());
            QCOMPARE(tree->topLevelItemCount(), 6);
            auto *filter = panel.findChild<QLineEdit *>(QStringLiteral("dropImpactFilter"));
            QVERIFY(filter && !filter->isHidden());
            filter->setText(QStringLiteral("v_b"));
            int visible = 0;
            for (int i = 0; i < tree->topLevelItemCount(); ++i)
                if (!tree->topLevelItem(i)->isHidden()) ++visible;
            QCOMPARE(visible, 1);
        }

        // NamespaceDropDialog: requireNameConfirm = false enables drop button immediately.
        {
            NamespaceDropDialog dlg(DatabaseKind::PostgreSQL, NamespaceKind::Schema,
                                    QStringLiteral("sales"), QStringLiteral("DROP SCHEMA sales CASCADE;"),
                                    &host, true, false);
            auto *dropBtn = dlg.findChild<QPushButton *>(QStringLiteral("executeNamespaceDrop"));
            QVERIFY(dropBtn && dropBtn->isEnabled());
            auto *confirmInput = dlg.findChild<QLineEdit *>(QStringLiteral("confirmNamespaceDrop"));
            QVERIFY(confirmInput && confirmInput->isHidden());
        }
        {
            NamespaceDropDialog dlg(DatabaseKind::PostgreSQL, NamespaceKind::Schema,
                                    QStringLiteral("sales"), QStringLiteral("DROP SCHEMA sales CASCADE;"),
                                    &host, true, true);
            auto *dropBtn = dlg.findChild<QPushButton *>(QStringLiteral("executeNamespaceDrop"));
            QVERIFY(dropBtn && !dropBtn->isEnabled());
        }

        // confirmObjectDrop: requireNameConfirm = false enables execute immediately.
        {
            bool enabledOnOpen = false;
            QTimer::singleShot(0, &host, [&] {
                auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dlg) return;
                if (auto *btn = dlg->findChild<QPushButton *>(QStringLiteral("executeObjectDrop")))
                    enabledOnOpen = btn->isEnabled();
                dlg->reject();
            });
            QVERIFY(!confirmObjectDrop(&host, pg, node, CatalogObjectChange::DropCascade,
                                       QStringLiteral("DROP VIEW public.v_orders CASCADE"), {}, false, false));
            QVERIFY(enabledOnOpen);
        }

        // confirmObjectBatchDrop: requireNameConfirm = false enables execute immediately.
        {
            bool enabledOnOpen = false;
            QTimer::singleShot(0, &host, [&] {
                auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
                if (!dlg) return;
                if (auto *btn = dlg->findChild<QPushButton *>(QStringLiteral("executeBatchObjectDrop")))
                    enabledOnOpen = btn->isEnabled();
                dlg->reject();
            });
            QVERIFY(!confirmObjectBatchDrop(&host, DatabaseKind::PostgreSQL, 2, true,
                                            {QStringLiteral("DROP VIEW a CASCADE"), QStringLiteral("DROP VIEW b CASCADE")},
                                            false));
            QVERIFY(enabledOnOpen);
        }
    }

    void dependencyBlockingDropErrorDetection() {
        // Exact openGauss screenshot error (message + diagnostics).
        QVERIFY(isDependencyBlockingDropError(
            DatabaseKind::OpenGauss,
            QStringLiteral("ERROR: cannot drop function audit_customers_trigger() because other objects depend on it"),
            QStringLiteral("详细: trigger trg_audit_customers on table customers depends on function audit_customers_trigger()\n"
                           "建议: Use DROP ... CASCADE to drop the dependent objects too.")));
        // Language-independent SQLSTATE & vendor codes.
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QStringLiteral("SQLSTATE 2BP01: error")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Oracle, QStringLiteral("ORA-02449: unique/primary keys in table referenced by foreign keys")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Db2, QStringLiteral("SQL0478N The object cannot be dropped because other objects depend on it")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::SQLServer, QStringLiteral("Msg 3726, Level 16: Could not drop object")));
        // Chinese message fallback.
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::OpenGauss, QStringLiteral("无法删除函数，因为有其它对象依赖于它")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Kingbase, QStringLiteral("存在依赖对象，请使用 DROP ... CASCADE")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Dameng, QStringLiteral("存在引用对象，无法删除")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QStringLiteral("模式 \"sales\" 不为空")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QStringLiteral("该 Schema 仍包含对象")));
        // Dameng, DuckDB, H2/HSQLDB, SAP HANA, non-empty schema.
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Dameng, QStringLiteral("dm.jdbc.driver.DMException: [-2665]: 表被引用")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Dameng, QStringLiteral("[-2103]: 对象存在依赖")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::DuckDb, QStringLiteral("Dependency Error: Cannot drop entry \"t1\" because there are entries that depend on it")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::H2, QStringLiteral("Cannot drop \"T1\" because \"V1\" depends on it [90107-224]")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::HsqlDb, QStringLiteral("object is referenced by FK_ORDERS in statement")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::SapHana, QStringLiteral("SAP DBTech JDBC: [397]: invalid object name or dependent objects")));
        QVERIFY(isDependencyBlockingDropError(DatabaseKind::Vertica, QStringLiteral("Cannot drop schema \"sales\" because it is not empty")));
        // Negative cases.
        QVERIFY(!isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QStringLiteral("ERROR: syntax error at or near \"DROP\"")));
        QVERIFY(!isDependencyBlockingDropError(DatabaseKind::OpenGauss, QStringLiteral("ERROR: permission denied for function foo")));
        QVERIFY(!isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QStringLiteral("ERROR: function foo() does not exist")));
        QVERIFY(!isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QStringLiteral("connection timed out")));
        QVERIFY(!isDependencyBlockingDropError(DatabaseKind::PostgreSQL, QString()));
    }

    void dropImpactPanelSwitchesCascadeLive() {
        ConnectionProfile og;
        og.driver = DatabaseKind::OpenGauss;
        og.name = QStringLiteral("og-test");
        CatalogNode target;
        target.kind = QStringLiteral("function");
        target.schema = QStringLiteral("public");
        target.object = QStringLiteral("audit_customers_trigger");

        DropImpactPanel panel(og, {target}, false, false);
        DropImpactResult res;
        DropImpactItem item;
        item.object.kind = QStringLiteral("trigger");
        item.object.schema = QStringLiteral("public");
        item.object.container = QStringLiteral("customers");
        item.object.object = QStringLiteral("trg_audit_customers");
        item.role = DropImpactRole::CascadeDropped;
        item.depth = 1;
        res.items.append(item);

        int finishedTotal = -1;
        int finishedBlocking = -1;
        QObject::connect(&panel, &DropImpactPanel::analysisFinished, &panel,
                         [&](int total, int blocking) {
            finishedTotal = total;
            finishedBlocking = blocking;
        });

        panel.applyResult(res);
        QCOMPARE(finishedTotal, 1);
        QCOMPARE(finishedBlocking, 1);
        QVERIFY(!panel.isCascade());

        auto *tree = panel.findChild<QTreeWidget *>(QStringLiteral("dropImpactTree"));
        auto *title = panel.findChild<QLabel *>(QStringLiteral("databaseActionSection"));
        QVERIFY(tree && title && tree->topLevelItemCount() == 1);
        QCOMPARE(title->text(), quesail::trText(QStringLiteral("依赖对象检查")));
        QCOMPARE(tree->topLevelItem(0)->text(2), quesail::trText(QStringLiteral("依赖此对象（可能阻止删除）")));

        panel.setCascade(true);
        QVERIFY(panel.isCascade());
        QCOMPARE(title->text(), quesail::trText(QStringLiteral("级联删除影响预览")));
        QCOMPARE(tree->topLevelItem(0)->text(2), quesail::trText(QStringLiteral("将被级联删除")));

        panel.setCascade(false);
        QCOMPARE(title->text(), quesail::trText(QStringLiteral("依赖对象检查")));
        QCOMPARE(tree->topLevelItem(0)->text(2), quesail::trText(QStringLiteral("依赖此对象（可能阻止删除）")));
    }

    void confirmObjectDropOptionACascadeFlow() {
        QWidget host;
        ConnectionProfile og;
        og.driver = DatabaseKind::OpenGauss;
        og.name = QStringLiteral("openGauss 5.0");
        CatalogNode fn;
        fn.kind = QStringLiteral("function");
        fn.schema = QStringLiteral("public");
        fn.object = QStringLiteral("audit_customers_trigger");

        int submitCount = 0;
        QVector<bool> submitCascades;
        bool sawUncheckedInitially = false;
        bool sawPromptAfterError = false;
        bool sawCascadeSqlAfterSwitch = false;
        bool sawCascadeButtonAfterSwitch = false;
        bool noAutoSubmitOnSwitch = false;

        const auto sqlBuilder = [](bool cascade) {
            return cascade
                ? QStringLiteral("DROP FUNCTION \"public\".\"audit_customers_trigger\"() CASCADE")
                : QStringLiteral("DROP FUNCTION \"public\".\"audit_customers_trigger\"()");
        };

        const auto submit = [&](bool cascade, ObjectDropFinished done) -> bool {
            ++submitCount;
            submitCascades.append(cascade);
            QTimer::singleShot(0, &host, [cascade, done = std::move(done)] {
                CatalogObjectChangeResult r;
                if (!cascade) {
                    r.applied = false;
                    r.error = QStringLiteral("ERROR: cannot drop function audit_customers_trigger() because other objects depend on it");
                    r.diagnostics = QStringLiteral("建议: Use DROP ... CASCADE to drop the dependent objects too.");
                } else {
                    r.applied = true;
                }
                done(r);
            });
            return true;
        };

        QTimer::singleShot(0, &host, [&] {
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dlg) return;
            auto *check = dlg->findChild<QCheckBox *>(QStringLiteral("objectDropCascadeCheck"));
            auto *preview = dlg->findChild<QPlainTextEdit *>(QStringLiteral("dropObjectSqlPreview"));
            auto *removeBtn = dlg->findChild<QPushButton *>(QStringLiteral("executeObjectDrop"));
            auto *prompt = dlg->findChild<QWidget *>(QStringLiteral("objectDropCascadePrompt"));
            auto *switchBtn = dlg->findChild<QToolButton *>(QStringLiteral("switchToCascadeDrop"));
            if (!check || !preview || !removeBtn || !prompt || !switchBtn) {
                dlg->reject();
                return;
            }
            sawUncheckedInitially = !check->isChecked() &&
                                    !preview->toPlainText().contains(QStringLiteral("CASCADE")) &&
                                    prompt->isHidden() &&
                                    removeBtn->text() == quesail::trText(QStringLiteral("删除"));
            removeBtn->click();

            QTimer::singleShot(40, dlg, [dlg, check, preview, removeBtn, prompt, switchBtn,
                                         &submitCount, &sawPromptAfterError,
                                         &sawCascadeSqlAfterSwitch, &sawCascadeButtonAfterSwitch,
                                         &noAutoSubmitOnSwitch] {
                sawPromptAfterError = !prompt->isHidden() && !switchBtn->isHidden();
                const int beforeSwitch = submitCount;
                switchBtn->click();
                noAutoSubmitOnSwitch = (submitCount == beforeSwitch);
                sawCascadeSqlAfterSwitch = check->isChecked() &&
                                           preview->toPlainText().contains(QStringLiteral("CASCADE"));
                sawCascadeButtonAfterSwitch = (removeBtn->text() == quesail::trText(QStringLiteral("级联删除")));
                removeBtn->click();
            });
        });

        const bool accepted = confirmObjectDrop(
            &host, og, fn, CatalogObjectChange::Drop, sqlBuilder(false), submit, sqlBuilder, false, false);
        QVERIFY(accepted);
        QVERIFY(sawUncheckedInitially);
        QVERIFY(sawPromptAfterError);
        QVERIFY(noAutoSubmitOnSwitch);
        QVERIFY(sawCascadeSqlAfterSwitch);
        QVERIFY(sawCascadeButtonAfterSwitch);
        QCOMPARE(submitCount, 2);
        QCOMPARE(submitCascades, (QVector<bool>{false, true}));

        // Unsupported engine/object (SQLite table): cascade checkbox must not appear.
        ConnectionProfile sq;
        sq.driver = DatabaseKind::SQLite;
        sq.name = QStringLiteral("sqlite-local");
        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.object = QStringLiteral("items");
        bool sqliteNoCheckbox = false;
        QTimer::singleShot(0, &host, [&] {
            auto *dlg = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            if (!dlg) return;
            sqliteNoCheckbox = (dlg->findChild<QCheckBox *>(QStringLiteral("objectDropCascadeCheck")) == nullptr) &&
                               (dlg->findChild<QWidget *>(QStringLiteral("objectDropCascadePrompt")) == nullptr);
            dlg->reject();
        });
        QVERIFY(!confirmObjectDrop(&host, sq, tbl, CatalogObjectChange::Drop,
                                   QStringLiteral("DROP TABLE \"items\""), {}, {}, false, false));
        QVERIFY(sqliteNoCheckbox);
    }

    void cascadeCapabilitiesAcrossDatabases() {
        // Positive multi-database checks.
        for (const auto d : {DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss, DatabaseKind::Kingbase,
                             DatabaseKind::CockroachDb, DatabaseKind::TimescaleDb}) {
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("schema")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("table")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("view")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("function")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("sequence")), qPrintable(databaseKindKey(d)));
        }
        for (const auto d : {DatabaseKind::Oscar, DatabaseKind::XuguDb}) {
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("table")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("view")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsObjectCascade(d, QStringLiteral("schema")), qPrintable(databaseKindKey(d)));
            QVERIFY2(supportsSequenceCascade(d), qPrintable(databaseKindKey(d)));
        }
        QVERIFY(supportsObjectCascade(DatabaseKind::Oracle, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Oracle, QStringLiteral("view")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Oracle, QStringLiteral("schema")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Dameng, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Dameng, QStringLiteral("view")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Dameng, QStringLiteral("schema")));
        QVERIFY(supportsObjectCascade(DatabaseKind::OceanBaseOracle, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::YashanDb, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::SQLServer, QStringLiteral("database")));
        QVERIFY(supportsObjectCascade(DatabaseKind::SQLServer, QStringLiteral("schema")));
        QVERIFY(supportsObjectCascade(DatabaseKind::SQLServer, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::SQLServer, QStringLiteral("sequence")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Db2, QStringLiteral("schema")));
        QVERIFY(supportsObjectCascade(DatabaseKind::DuckDb, QStringLiteral("schema")));
        QVERIFY(supportsObjectCascade(DatabaseKind::DuckDb, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::DuckDb, QStringLiteral("view")));
        QVERIFY(supportsObjectCascade(DatabaseKind::DuckDb, QStringLiteral("sequence")));
        QVERIFY(supportsObjectCascade(DatabaseKind::H2, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::HsqlDb, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::SapHana, QStringLiteral("schema")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Vertica, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Exasol, QStringLiteral("table")));
        QVERIFY(supportsObjectCascade(DatabaseKind::Snowflake, QStringLiteral("schema")));

        // Negative checks (must not advertise unsupported CASCADE).
        QVERIFY(!supportsObjectCascade(DatabaseKind::MySQL, QStringLiteral("table")));
        QVERIFY(!supportsObjectCascade(DatabaseKind::MariaDB, QStringLiteral("table")));
        QVERIFY(!supportsObjectCascade(DatabaseKind::SQLite, QStringLiteral("table")));
        QVERIFY(!supportsObjectCascade(DatabaseKind::Firebird, QStringLiteral("table")));
        QVERIFY(!supportsObjectCascade(DatabaseKind::Doltgres, QStringLiteral("table")));
        QVERIFY(!supportsObjectCascade(DatabaseKind::OceanBaseOracle, QStringLiteral("view")));
        QVERIFY(!supportsSequenceCascade(DatabaseKind::Dameng));
    }

    void tableTaskDialogOptionACascadeFlow() {
        QWidget host;
        QueryService service;

        // OpenGauss DROP TABLE: checkbox present, error reveals prompt, click switches without auto-submit.
        ConnectionProfile og;
        og.id = QStringLiteral("og-1");
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("postgres");
        og.name = QStringLiteral("openGauss 5.0");
        TableTask task;
        task.action = TableAction::Drop;
        task.node.kind = QStringLiteral("table");
        task.node.database = QStringLiteral("postgres");
        task.node.schema = QStringLiteral("public");
        task.node.object = QStringLiteral("customers");
        task.node.name = QStringLiteral("customers");
        task.cascade = false;

        TableTaskDialog dlg(og, task, service, &host, {}, false);
        auto *check = dlg.findChild<QCheckBox *>(QStringLiteral("taskDropCascadeCheck"));
        auto *preview = dlg.findChild<QPlainTextEdit *>(QStringLiteral("taskSqlPreview"));
        auto *prompt = dlg.findChild<QWidget *>(QStringLiteral("taskDropCascadePrompt"));
        auto *switchBtn = dlg.findChild<QToolButton *>(QStringLiteral("switchTaskToCascadeDrop"));
        auto *buttons = dlg.findChild<QDialogButtonBox *>();
        QVERIFY(check && preview && prompt && switchBtn && buttons);
        QVERIFY(!check->isChecked());
        QVERIFY(!dlg.task().cascade);
        QVERIFY(!preview->toPlainText().contains(QStringLiteral("CASCADE")));
        QVERIFY(prompt->isHidden());

        TableTaskResult failRes;
        failRes.error = QStringLiteral("ERROR: cannot drop table customers because other objects depend on it");
        QVERIFY(QMetaObject::invokeMethod(&dlg, "finishRequest", Qt::DirectConnection,
                                          Q_ARG(quesail::TableTaskResult, failRes)));
        QVERIFY(!prompt->isHidden());
        QVERIFY(!switchBtn->isHidden());

        switchBtn->click();
        QVERIFY(check->isChecked());
        QVERIFY(dlg.task().cascade);
        QVERIFY(preview->toPlainText().contains(QStringLiteral("CASCADE")));
        QVERIFY(prompt->isHidden());
        QCOMPARE(buttons->button(QDialogButtonBox::Ok)->text(), quesail::trText(QStringLiteral("级联删除")));

        // SQLite DROP TABLE: cascade checkbox must not exist.
        ConnectionProfile sq;
        sq.id = QStringLiteral("sq-1");
        sq.driver = DatabaseKind::SQLite;
        sq.database = QStringLiteral(":memory:");
        TableTask sqTask;
        sqTask.action = TableAction::Drop;
        sqTask.node.kind = QStringLiteral("table");
        sqTask.node.schema = QStringLiteral("main");
        sqTask.node.object = QStringLiteral("items");
        sqTask.node.name = QStringLiteral("items");
        TableTaskDialog sqDlg(sq, sqTask, service, &host, {}, false);
        QCOMPARE(sqDlg.findChild<QCheckBox *>(QStringLiteral("taskDropCascadeCheck")), nullptr);
        QCOMPARE(sqDlg.findChild<QWidget *>(QStringLiteral("taskDropCascadePrompt")), nullptr);
    }

    void namespaceDropDialogOptionACascadeFlow() {
        QWidget host;
        ConnectionProfile og;
        og.driver = DatabaseKind::OpenGauss;
        og.database = QStringLiteral("postgres");
        og.name = QStringLiteral("openGauss 5.0");
        const auto sqlBuilder = [&](bool useCascade) {
            return dropNamespaceSql(og, NamespaceKind::Schema, QStringLiteral("sales"), useCascade);
        };

        NamespaceDropDialog dlg(og.driver, NamespaceKind::Schema, QStringLiteral("sales"),
                                sqlBuilder(false), &host, false, false, og, false);
        dlg.setSqlBuilder(sqlBuilder);

        int submitCount = 0;
        QVector<bool> submitCascades;
        dlg.setSubmitWithCascade([&](bool useCascade) {
            ++submitCount;
            submitCascades.append(useCascade);
            QTimer::singleShot(0, &dlg, [&dlg, useCascade] {
                NamespaceResult r;
                if (!useCascade) {
                    r.error = QStringLiteral("ERROR: cannot drop schema sales because other objects depend on it (2BP01)");
                } else {
                    r.applied = true;
                }
                dlg.finish(r);
            });
            return true;
        });

        auto *check = dlg.findChild<QCheckBox *>(QStringLiteral("namespaceDropCascadeCheck"));
        auto *preview = dlg.findChild<QPlainTextEdit *>(QStringLiteral("dropNamespaceSqlPreview"));
        auto *dropBtn = dlg.findChild<QPushButton *>(QStringLiteral("executeNamespaceDrop"));
        auto *prompt = dlg.findChild<QWidget *>(QStringLiteral("namespaceDropCascadePrompt"));
        auto *switchBtn = dlg.findChild<QToolButton *>(QStringLiteral("switchNamespaceToCascadeDrop"));
        QVERIFY(check && preview && dropBtn && prompt && switchBtn);
        QVERIFY(!check->isHidden());
        QVERIFY(!check->isChecked());
        QVERIFY(!preview->toPlainText().contains(QStringLiteral("CASCADE")));
        QVERIFY(prompt->isHidden());

        bool sawPrompt = false;
        bool noAutoSubmit = false;
        bool sawCascadeSql = false;
        bool sawCascadeTitle = false;
        QTimer::singleShot(0, &dlg, [&] {
            dropBtn->click();
            QTimer::singleShot(40, &dlg, [&] {
                sawPrompt = !prompt->isHidden() && !switchBtn->isHidden();
                const int beforeSwitch = submitCount;
                switchBtn->click();
                noAutoSubmit = (submitCount == beforeSwitch);
                sawCascadeSql = check->isChecked() && dlg.isCascade() &&
                                preview->toPlainText().contains(QStringLiteral("CASCADE"));
                sawCascadeTitle = (dropBtn->text() == quesail::trText(QStringLiteral("级联删除Schema")));
                dropBtn->click();
            });
        });

        QCOMPARE(dlg.exec(), int(QDialog::Accepted));
        QVERIFY(sawPrompt);
        QVERIFY(noAutoSubmit);
        QVERIFY(sawCascadeSql);
        QVERIFY(sawCascadeTitle);
        QCOMPARE(submitCount, 2);
        QCOMPARE(submitCascades, (QVector<bool>{false, true}));

        // MySQL database drop: cascade checkbox must stay hidden.
        NamespaceDropDialog myDlg(DatabaseKind::MySQL, NamespaceKind::Database, QStringLiteral("app"),
                                  QStringLiteral("DROP DATABASE `app`;"), &host, false, false);
        auto *myCheck = myDlg.findChild<QCheckBox *>(QStringLiteral("namespaceDropCascadeCheck"));
        QVERIFY(myCheck && !myCheck->isVisibleTo(&myDlg));
    }
};

QTEST_MAIN(DropImpactTest)
#include "drop_impact_test.moc"
