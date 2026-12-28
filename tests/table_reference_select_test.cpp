// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/table_design.hpp"
#include "select.hpp"
#include "table_object_model.hpp"
#include "table_pane.hpp"
#include "table_reference_delegate.hpp"

#include <QAbstractItemView>
#include <QLabel>
#include <QLineEdit>
#include <QListView>
#include <QTableView>
#include <QtTest/QtTest>

using namespace quesail;

class TableReferenceSelectTest final : public QObject {
    Q_OBJECT

private slots:
    void foreignKeyReferenceCapabilitiesMatrix() {
        for (DatabaseKind kind : {DatabaseKind::MySQL, DatabaseKind::MariaDB,
                                  DatabaseKind::TiDB, DatabaseKind::OceanBase}) {
            const auto caps = foreignKeyReferenceCapabilities(kind);
            QCOMPARE(caps.scope, ForeignKeyReferenceScope::CrossDatabase);
            QVERIFY(caps.allowCrossDatabase);
            QVERIFY(!caps.allowCrossSchema);
            QCOMPARE(caps.schemaColumnLabel, QStringLiteral("引用数据库"));
        }

        for (DatabaseKind kind : {DatabaseKind::PostgreSQL, DatabaseKind::SQLServer,
                                  DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::Db2}) {
            const auto caps = foreignKeyReferenceCapabilities(kind);
            QCOMPARE(caps.scope, ForeignKeyReferenceScope::CrossSchema);
            QVERIFY(!caps.allowCrossDatabase);
            QVERIFY(caps.allowCrossSchema);
            QCOMPARE(caps.schemaColumnLabel, QStringLiteral("引用 Schema"));
        }

        for (DatabaseKind kind : {DatabaseKind::SQLite, DatabaseKind::DuckDb,
                                  DatabaseKind::Firebird, DatabaseKind::Access}) {
            const auto caps = foreignKeyReferenceCapabilities(kind);
            QCOMPARE(caps.scope, ForeignKeyReferenceScope::SameScopeOnly);
            QVERIFY(!caps.allowCrossDatabase);
            QVERIFY(!caps.allowCrossSchema);
        }

        const auto sf = foreignKeyReferenceCapabilities(DatabaseKind::Snowflake);
        QCOMPARE(sf.scope, ForeignKeyReferenceScope::CrossCatalogAndSchema);
        QVERIFY(sf.allowCrossDatabase && sf.allowCrossSchema);
        QCOMPARE(sf.databaseColumnLabel, QStringLiteral("引用数据库"));
        QCOMPARE(sf.schemaColumnLabel, QStringLiteral("引用 Schema"));

        const auto dbx = foreignKeyReferenceCapabilities(DatabaseKind::DatabricksSql);
        QCOMPARE(dbx.scope, ForeignKeyReferenceScope::CrossCatalogAndSchema);
        QVERIFY(dbx.allowCrossDatabase && dbx.allowCrossSchema);
        QCOMPARE(dbx.databaseColumnLabel, QStringLiteral("引用 Catalog"));

        const auto bq = foreignKeyReferenceCapabilities(DatabaseKind::BigQuery);
        QCOMPARE(bq.scope, ForeignKeyReferenceScope::CrossDatabase);
        QVERIFY(bq.allowCrossDatabase && !bq.allowCrossSchema);
        QCOMPARE(bq.schemaColumnLabel, QStringLiteral("引用数据集"));
    }

    void foreignKeyColumnsAndHeadersFollowCapabilities() {
        auto checkModelAndPane = [](DatabaseKind kind, bool expectCol2Hidden,
                                    const QString &expectedCol2Header, int expectedCount) {
            TableObjectModel model(TableObjectKind::ForeignKey, kind);
            QCOMPARE(model.columnCount(), expectedCount);
            TableObject fk;
            fk.kind = TableObjectKind::ForeignKey;
            fk.name = QStringLiteral("fk_1");
            model.append(fk);
            QCOMPARE(bool(model.flags(model.index(0, 2)) & Qt::ItemIsEditable), !expectCol2Hidden);
            if (!expectedCol2Header.isEmpty())
                QCOMPARE(model.headerData(2, Qt::Horizontal, Qt::DisplayRole).toString(), expectedCol2Header);

            ConnectionProfile profile;
            profile.id = QStringLiteral("test-fk");
            profile.driver = kind;
            profile.database = QStringLiteral("app_db");
            CatalogNode node;
            node.kind = QStringLiteral("table");
            node.database = QStringLiteral("app_db");
            node.schema = QStringLiteral("public");
            node.object = QStringLiteral("orders");
            TablePane pane(profile, node, false);
            auto *fkView = pane.findChild<QTableView *>(QStringLiteral("table_foreignKey"));
            QVERIFY(fkView);
            QCOMPARE(fkView->isColumnHidden(2), expectCol2Hidden);
        };

        checkModelAndPane(DatabaseKind::SQLite, true, {}, 10);
        checkModelAndPane(DatabaseKind::DuckDb, true, {}, 10);
        checkModelAndPane(DatabaseKind::Firebird, true, {}, 10);
        checkModelAndPane(DatabaseKind::Access, true, {}, 10);
        checkModelAndPane(DatabaseKind::MySQL, false, QStringLiteral("引用数据库"), 10);
        checkModelAndPane(DatabaseKind::PostgreSQL, false, QStringLiteral("引用 Schema"), 10);
        checkModelAndPane(DatabaseKind::SQLServer, false, QStringLiteral("引用 Schema"), 10);
        checkModelAndPane(DatabaseKind::Snowflake, false, QStringLiteral("引用 Schema"), 11);
        checkModelAndPane(DatabaseKind::DatabricksSql, false, QStringLiteral("引用 Schema"), 11);
    }

    void inlineFilterSelectAndReferenceSelect() {
        QWidget host;
        host.resize(500, 300);
        host.show();

        // 1) Basic Select inline filter
        quesail::ui::Select combo(&host);
        combo.addItems(QStringList{QStringLiteral("alpha"), QStringLiteral("beta"), QStringLiteral("email")});
        combo.enableInlineFilter(true);
        combo.move(20, 20);
        combo.resize(200, 30);
        combo.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        host.activateWindow();
        (void)QTest::qWaitForWindowActive(&host);

        QTest::mouseClick(combo.lineEdit(), Qt::LeftButton);
        if (!combo.isInlineFilterPopupVisible()) {
            combo.lineEdit()->setFocus(Qt::MouseFocusReason);
            QFocusEvent ev(QEvent::FocusIn, Qt::MouseFocusReason);
            QCoreApplication::sendEvent(combo.lineEdit(), &ev);
        }
        QTRY_VERIFY_WITH_TIMEOUT(combo.isInlineFilterPopupVisible(), 1000);

        combo.lineEdit()->clear();
        QTest::keyClicks(combo.lineEdit(), QStringLiteral("em"));
        QVERIFY(combo.isInlineFilterPopupVisible());
        auto *popup = combo.findChild<QWidget *>(QStringLiteral("selectInlineFilterPopup"));
        QVERIFY(popup);
        auto *list = popup->findChild<QListView *>(QStringLiteral("selectPopupList"));
        QVERIFY(list && list->model());
        QCOMPARE(list->model()->rowCount(), 1);
        QCOMPARE(list->model()->index(0, 0).data(Qt::DisplayRole).toString(), QStringLiteral("email"));

        // 0-match keeps popup visible with empty label
        QTest::keyClicks(combo.lineEdit(), QStringLiteral("zzz"));
        QVERIFY(combo.isInlineFilterPopupVisible());
        QCOMPARE(list->model()->rowCount(), 0);
        auto *emptyLbl = popup->findChild<QLabel *>(QStringLiteral("selectPopupEmpty"));
        QVERIFY(emptyLbl && !emptyLbl->isHidden());

        // showPopup() still uses combo.view()
        combo.showPopup();
        QVERIFY(!combo.isInlineFilterPopupVisible());
        QTRY_VERIFY_WITH_TIMEOUT(combo.view()->isVisible(), 1000);
        combo.hidePopup();

        // 2) ReferenceSelect Fields mode: filter trailing segment, select replaces partial, toggle removes
        quesail::ui::ReferenceSelect ref(quesail::ui::ReferenceSelect::Fields, DatabaseKind::MySQL, &host);
        ref.addChoices(QStringList{QStringLiteral("id"), QStringLiteral("email"), QStringLiteral("created_at")});
        ref.move(20, 70);
        ref.resize(240, 30);
        ref.show();
        QTest::mouseClick(ref.lineEdit(), Qt::LeftButton);
        if (!ref.isInlineFilterPopupVisible()) {
            ref.lineEdit()->setFocus(Qt::MouseFocusReason);
            QFocusEvent ev(QEvent::FocusIn, Qt::MouseFocusReason);
            QCoreApplication::sendEvent(ref.lineEdit(), &ev);
        }
        QTRY_VERIFY_WITH_TIMEOUT(ref.isInlineFilterPopupVisible(), 1000);

        ref.setValue(QStringLiteral("id, em"));
        ref.lineEdit()->setText(QStringLiteral("id, em"));
        emit ref.lineEdit()->textEdited(QStringLiteral("id, em"));
        auto *refPopup = ref.findChild<QWidget *>(QStringLiteral("selectInlineFilterPopup"));
        QVERIFY(refPopup && refPopup->isVisible());
        auto *refList = refPopup->findChild<QListView *>(QStringLiteral("selectPopupList"));
        QVERIFY(refList && refList->model());
        QCOMPARE(refList->model()->rowCount(), 1);
        QCOMPARE(refList->model()->index(0, 0).data(Qt::DisplayRole).toString(), QStringLiteral("email"));

        const QPoint clickPos = refList->visualRect(refList->model()->index(0, 0)).center();
        QTest::mouseClick(refList->viewport(), Qt::LeftButton, Qt::NoModifier, clickPos);
        QCOMPARE(ref.value(), QStringLiteral("id, email"));

        // Toggling already-selected "id" removes it cleanly
        QCOMPARE(refList->model()->rowCount(), 3);
        const QPoint idPos = refList->visualRect(refList->model()->index(0, 0)).center();
        QTest::mouseClick(refList->viewport(), Qt::LeftButton, Qt::NoModifier, idPos);
        QCOMPARE(ref.value(), QStringLiteral("email"));
    }
};

QTEST_MAIN(TableReferenceSelectTest)
#include "table_reference_select_test.moc"
