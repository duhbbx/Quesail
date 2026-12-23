// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "application_settings.hpp"
#include "drop_impact_panel.hpp"
#include "namespace_dialog.hpp"
#include "object_dialogs.hpp"
#include "quesail/database.hpp"
#include "quesail/drop_impact.hpp"
#include "quesail/local_store.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QLineEdit>
#include <QPushButton>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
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
};

QTEST_MAIN(DropImpactTest)
#include "drop_impact_test.moc"
