// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_detail_dialog.hpp"
#include "database_copy_dialog.hpp"
#include "quesail/node_actions.hpp"
#include "task_origin_snapshots.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QFormLayout>
#include <QJsonDocument>
#include <QPushButton>
#include <QTableWidget>
#include <QtTest>

using namespace quesail;
using namespace quesail::ui;

class DatabaseCloneUiTest final : public QObject {
    Q_OBJECT

private slots:
    void copyDialogRoutingAndControls();
    void copyDialogUxAlignmentStaticHeightAndTableRename();
    void detailDialogAndSnapshotSecurity();
    void copyDialogCqlKeyspaceUx();
    void copyDialogPostgresDatabaseUx();
};

void DatabaseCloneUiTest::copyDialogRoutingAndControls() {
    ConnectionProfile m1;
    m1.id = QStringLiteral("m1");
    m1.name = QStringLiteral("MySQL Local");
    m1.driver = DatabaseKind::MySQL;
    m1.password = QStringLiteral("super-secret");

    ConnectionProfile m2 = m1;
    m2.id = QStringLiteral("m2");
    m2.name = QStringLiteral("MySQL Prod");
    m2.environment = ConnectionEnvironment::Production;

    ConnectionProfile ro = m1;
    ro.id = QStringLiteral("m3");
    ro.name = QStringLiteral("MySQL ReadOnly");
    ro.readOnly = true;

    ConnectionProfile pg;
    pg.id = QStringLiteral("p1");
    pg.name = QStringLiteral("Postgres");
    pg.driver = DatabaseKind::PostgreSQL;

    QVector<ConnectionProfile> profiles;
    profiles << m1 << pg << ro << m2;

    CatalogNode node;
    node.kind = QStringLiteral("database");
    node.name = QStringLiteral("app_db");
    node.database = QStringLiteral("app_db");

    DatabaseCopyDialog dlg(profiles, QStringLiteral("m1"), node);
    dlg.setTargetExistCheckEnabled(false);

    auto *combo = dlg.findChild<QComboBox *>(QStringLiteral("copyTargetConnection"));
    QVERIFY(combo != nullptr);
    QCOMPARE(combo->count(), 4);
    // Same-engine current connection must be first.
    QCOMPARE(combo->itemData(0).toString(), QStringLiteral("m1"));
    // Cross-engine PG should be sorted after MySQL connections.
    QCOMPARE(combo->itemData(3).toString(), QStringLiteral("p1"));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::SameConnectionNative);

    // Switch to cross-connection MySQL -> CrossConnectionNativeStream
    combo->setCurrentIndex(combo->findData(QStringLiteral("m2")));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);

    // Switch to read-only MySQL -> invalid plan & primary disabled
    combo->setCurrentIndex(combo->findData(QStringLiteral("m3")));
    QVERIFY(!dlg.currentPlan().valid);
    auto *primary = dlg.findChild<QPushButton *>(QStringLiteral("copyPrimaryAction"));
    QVERIFY(primary != nullptr);
    QVERIFY(!primary->isEnabled());

    // Switch to PG -> cross-dialect fallback
    combo->setCurrentIndex(combo->findData(QStringLiteral("p1")));
    QVERIFY(dlg.currentPlan().valid);
    QVERIFY(!dlg.currentPlan().canRunDirectClone);
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::FallbackCrossDialectMigration);
    QVERIFY(primary->isEnabled());

    // Mode segmented buttons work
    auto *schemaOnlyBtn = dlg.findChild<QPushButton *>(QStringLiteral("copyModeSchemaOnly"));
    QVERIFY(schemaOnlyBtn != nullptr);
    schemaOnlyBtn->click();
    QCOMPARE(dlg.selectedMode(), DatabaseCloneMode::SchemaOnly);
}

void DatabaseCloneUiTest::copyDialogUxAlignmentStaticHeightAndTableRename() {
    ConnectionProfile m1;
    m1.id = QStringLiteral("m1");
    m1.name = QStringLiteral("MySQL Local");
    m1.driver = DatabaseKind::MySQL;

    CatalogNode node;
    node.kind = QStringLiteral("database");
    node.name = QStringLiteral("app_db");
    node.database = QStringLiteral("app_db");

    DatabaseCopyDialog dlg(QVector<ConnectionProfile>{m1}, QStringLiteral("m1"), node);
    dlg.setTargetExistCheckEnabled(false);

    // 1. Form must be left-aligned (not centered)
    auto *form = dlg.findChild<QFormLayout *>(QStringLiteral("copyMainForm"));
    QVERIFY(form != nullptr);
    QCOMPARE(form->formAlignment(), Qt::AlignLeft | Qt::AlignTop);
    QCOMPARE(form->labelAlignment(), Qt::AlignLeft | Qt::AlignVCenter);

    // 2. Default mode is 结构与数据 and checked state persists when focus moves away
    auto *sdBtn = dlg.findChild<QPushButton *>(QStringLiteral("copyModeSchemaAndData"));
    auto *doBtn = dlg.findChild<QPushButton *>(QStringLiteral("copyModeDataOnly"));
    auto *nameInput = dlg.findChild<QLineEdit *>(QStringLiteral("copyTargetDatabase"));
    QVERIFY(sdBtn != nullptr && doBtn != nullptr && nameInput != nullptr);
    QVERIFY(sdBtn->isChecked());
    nameInput->setFocus();
    QVERIFY(sdBtn->isChecked());

    // 3. Conflict row stays visible & dialog height does NOT jump across modes
    auto *conflictRow = dlg.findChild<QWidget *>(QStringLiteral("copyConflictRow"));
    QVERIFY(conflictRow != nullptr);
    QVERIFY(!conflictRow->isHidden());
    dlg.show();
    QTest::qWait(20);
    const int baseHeight = dlg.height();
    doBtn->click();
    QTest::qWait(20);
    QVERIFY(!conflictRow->isHidden());
    QCOMPARE(dlg.height(), baseHeight);
    sdBtn->click();
    QTest::qWait(20);
    QCOMPARE(dlg.height(), baseHeight);

    // 4. Side-by-side table mapping supports renaming, catches duplicates, and resets cleanly
    dlg.setTableEntries(QStringList{QStringLiteral("users"), QStringLiteral("orders")});
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("copyTableMapping"));
    QVERIFY(table != nullptr);
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->columnCount(), 2);

    table->item(0, 1)->setText(QStringLiteral("users_v2"));
    QTest::qWait(10);
    QVERIFY(dlg.currentPlan().valid);

    // Duplicate target table name must invalidate plan
    table->item(1, 1)->setText(QStringLiteral("USERS_V2"));
    QTest::qWait(10);
    QVERIFY(!dlg.currentPlan().valid);

    // Reset restores original names and clears renames
    auto *resetBtn = dlg.findChild<QAbstractButton *>(QStringLiteral("copyResetTableNames"));
    QVERIFY(resetBtn != nullptr);
    resetBtn->click();
    QCOMPARE(table->item(0, 1)->text(), QStringLiteral("users"));
    QCOMPARE(table->item(1, 1)->text(), QStringLiteral("orders"));
    QVERIFY(dlg.currentPlan().valid);
}

void DatabaseCloneUiTest::detailDialogAndSnapshotSecurity() {
    DatabaseCloneTaskSnapshot snap;
    snap.sourceProfileId = QStringLiteral("m1");
    snap.sourceProfileName = QStringLiteral("MySQL Src");
    snap.targetProfileId = QStringLiteral("m2");
    snap.targetProfileName = QStringLiteral("MySQL Dst");
    snap.sourceDatabase = QStringLiteral("app");
    snap.targetDatabase = QStringLiteral("app_copy");
    snap.strategyLabel = QStringLiteral("跨连接原生流式直拷");
    snap.hasReport = true;
    snap.report.succeeded = true;
    snap.report.totalRowsCopied = 42;
    snap.report.objectsSucceeded = 2;
    snap.report.summary = QStringLiteral("ok");

    DatabaseCloneObjectReport item;
    item.kind = DatabaseCloneObjectKind::Data;
    item.name = QStringLiteral("users");
    item.status = DatabaseCloneItemStatus::Succeeded;
    item.rowsCopied = 42;
    snap.report.items.push_back(item);

    const QJsonObject json = databaseCloneSnapshotToJson(snap);
    const QString serialized = QString::fromUtf8(QJsonDocument(json).toJson(QJsonDocument::Compact));
    QVERIFY(!serialized.contains(QStringLiteral("password"), Qt::CaseInsensitive));
    QVERIFY(!serialized.contains(QStringLiteral("secret"), Qt::CaseInsensitive));

    const auto roundTrip = databaseCloneSnapshotFromJson(json);
    QVERIFY(roundTrip.has_value());
    QCOMPARE(roundTrip->sourceProfileId, QStringLiteral("m1"));
    QCOMPARE(roundTrip->targetDatabase, QStringLiteral("app_copy"));
    QVERIFY(roundTrip->hasReport);
    QCOMPARE(roundTrip->report.totalRowsCopied, qint64(42));
    QCOMPARE(int(roundTrip->report.items.size()), 1);

    DatabaseCloneDetailDialog dlg(*roundTrip);
    QCOMPARE(dlg.objectName(), QStringLiteral("databaseCloneDetailDialog"));
}

void DatabaseCloneUiTest::copyDialogCqlKeyspaceUx() {
    ConnectionProfile c1;
    c1.id = QStringLiteral("c1");
    c1.name = QStringLiteral("Cassandra Local");
    c1.driver = DatabaseKind::Cassandra;

    ConnectionProfile c2 = c1;
    c2.id = QStringLiteral("c2");
    c2.name = QStringLiteral("Scylla Cluster");
    c2.driver = DatabaseKind::ScyllaDb;

    ConnectionProfile m1;
    m1.id = QStringLiteral("m1");
    m1.name = QStringLiteral("MySQL");
    m1.driver = DatabaseKind::MySQL;

    CatalogNode node;
    node.kind = QStringLiteral("schema");
    node.name = QStringLiteral("demo_ks");
    node.schema = QStringLiteral("demo_ks");

    DatabaseCopyDialog dlg(QVector<ConnectionProfile>{c1, c2, m1}, QStringLiteral("c1"), node);
    dlg.setTargetExistCheckEnabled(false);

    QCOMPARE(dlg.windowTitle(), QStringLiteral("拷贝键空间"));
    QCOMPARE(dlg.selectedTargetName(), QStringLiteral("demo_ks_copy"));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::SameConnectionNative);

    auto *combo = dlg.findChild<QComboBox *>(QStringLiteral("copyTargetConnection"));
    QVERIFY(combo != nullptr);
    combo->setCurrentIndex(combo->findData(QStringLiteral("c2")));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);
    QVERIFY(dlg.currentPlan().canRunDirectClone);

    combo->setCurrentIndex(combo->findData(QStringLiteral("m1")));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::FallbackCrossDialectMigration);
    QVERIFY(!dlg.currentPlan().canRunDirectClone);

    auto *form = dlg.findChild<QFormLayout *>(QStringLiteral("copyMainForm"));
    QVERIFY(form != nullptr);
    bool hasSrcLabel = false;
    bool hasDstLabel = false;
    for (int i = 0; i < form->rowCount(); ++i) {
        if (auto *lbl = qobject_cast<QLabel *>(form->itemAt(i, QFormLayout::LabelRole)->widget())) {
            if (lbl->text() == QStringLiteral("源键空间")) hasSrcLabel = true;
            if (lbl->text() == QStringLiteral("目标键空间")) hasDstLabel = true;
        }
    }
    QVERIFY(hasSrcLabel);
    QVERIFY(hasDstLabel);

    // Context-menu action exposure: user keyspaces include CopyDatabase; system keyspaces exclude it.
    QVERIFY(nodeActions(QStringLiteral("schema"), true, DatabaseKind::Cassandra).contains(NodeAction::CopyDatabase));
    QVERIFY(nodeActions(QStringLiteral("schema"), true, DatabaseKind::ScyllaDb).contains(NodeAction::CopyDatabase));
    QVERIFY(scopedNodeActions(node, true, DatabaseKind::Cassandra).contains(NodeAction::CopyDatabase));
    CatalogNode sysKs;
    sysKs.kind = QStringLiteral("schema");
    sysKs.schema = QStringLiteral("system");
    sysKs.name = QStringLiteral("system");
    QVERIFY(!scopedNodeActions(sysKs, true, DatabaseKind::Cassandra).contains(NodeAction::CopyDatabase));
    sysKs.schema = QStringLiteral("system_schema");
    sysKs.name = QStringLiteral("system_schema");
    QVERIFY(!scopedNodeActions(sysKs, true, DatabaseKind::ScyllaDb).contains(NodeAction::CopyDatabase));
}

void DatabaseCloneUiTest::copyDialogPostgresDatabaseUx() {
    // 1. Context menu exposure for PostgreSQL database nodes
    CatalogNode appDb;
    appDb.kind = QStringLiteral("database");
    appDb.name = QStringLiteral("app_db");
    appDb.database = QStringLiteral("app_db");
    QVERIFY(nodeActions(appDb, false, DatabaseKind::PostgreSQL).contains(NodeAction::CopyDatabase));
    QVERIFY(nodeActions(appDb, true, DatabaseKind::PostgreSQL).contains(NodeAction::CopyDatabase));

    CatalogNode pgSysDb = appDb;
    pgSysDb.name = QStringLiteral("postgres");
    pgSysDb.database = QStringLiteral("postgres");
    QVERIFY(nodeActions(pgSysDb, false, DatabaseKind::PostgreSQL).contains(NodeAction::CopyDatabase));

    CatalogNode tpl0 = appDb;
    tpl0.name = QStringLiteral("template0");
    tpl0.database = QStringLiteral("template0");
    QVERIFY(!nodeActions(tpl0, false, DatabaseKind::PostgreSQL).contains(NodeAction::CopyDatabase));

    CatalogNode tpl1 = appDb;
    tpl1.name = QStringLiteral("template1");
    tpl1.database = QStringLiteral("template1");
    QVERIFY(!nodeActions(tpl1, false, DatabaseKind::PostgreSQL).contains(NodeAction::CopyDatabase));

    // 2. Dialog routing & labels for PostgreSQL database copy
    ConnectionProfile pg1;
    pg1.id = QStringLiteral("pg1");
    pg1.name = QStringLiteral("PG Local");
    pg1.driver = DatabaseKind::PostgreSQL;
    pg1.database = QStringLiteral("postgres");

    ConnectionProfile pg2 = pg1;
    pg2.id = QStringLiteral("pg2");
    pg2.name = QStringLiteral("PG Remote");

    DatabaseCopyDialog dlg(QVector<ConnectionProfile>{pg1, pg2}, QStringLiteral("pg1"), appDb);
    dlg.setTargetExistCheckEnabled(false);

    QCOMPARE(dlg.windowTitle(), QStringLiteral("拷贝数据库"));
    QCOMPARE(dlg.selectedTargetName(), QStringLiteral("app_db_copy"));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::SameConnectionPgTemplate);

    auto *form = dlg.findChild<QFormLayout *>(QStringLiteral("copyMainForm"));
    QVERIFY(form != nullptr);
    bool hasSrcLabel = false;
    bool hasDstLabel = false;
    for (int i = 0; i < form->rowCount(); ++i) {
        if (auto *lbl = qobject_cast<QLabel *>(form->itemAt(i, QFormLayout::LabelRole)->widget())) {
            if (lbl->text() == QStringLiteral("源数据库")) hasSrcLabel = true;
            if (lbl->text() == QStringLiteral("目标数据库")) hasDstLabel = true;
        }
    }
    QVERIFY(hasSrcLabel);
    QVERIFY(hasDstLabel);

    auto *tplChk = dlg.findChild<QCheckBox *>(QStringLiteral("copyTryPgTemplate"));
    QVERIFY(tplChk != nullptr);
    QVERIFY(!tplChk->isHidden());
    tplChk->setChecked(false);
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::SameConnectionNative);
    tplChk->setChecked(true);
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::SameConnectionPgTemplate);

    auto *combo = dlg.findChild<QComboBox *>(QStringLiteral("copyTargetConnection"));
    QVERIFY(combo != nullptr);
    combo->setCurrentIndex(combo->findData(QStringLiteral("pg2")));
    QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);
    QVERIFY(tplChk->isHidden());

    // 3. Multi-schema table entries populate cleanly and detect duplicate target names
    dlg.setTableEntries(QStringList{QStringLiteral("public.users"), QStringLiteral("billing.invoices")});
    auto *table = dlg.findChild<QTableWidget *>(QStringLiteral("copyTableMapping"));
    QVERIFY(table != nullptr);
    QCOMPARE(table->rowCount(), 2);
    QCOMPARE(table->item(0, 0)->text(), QStringLiteral("public.users"));
    QCOMPARE(table->item(1, 0)->text(), QStringLiteral("billing.invoices"));
    table->item(1, 1)->setText(QStringLiteral("public.users"));
    QTest::qWait(10);
    QVERIFY(!dlg.currentPlan().valid);

    // 4. CockroachDB database copy hides WITH TEMPLATE checkbox & uses SameConnectionNative
    ConnectionProfile crdb;
    crdb.id = QStringLiteral("crdb1");
    crdb.name = QStringLiteral("Cockroach");
    crdb.driver = DatabaseKind::CockroachDb;
    DatabaseCopyDialog crdbDlg(QVector<ConnectionProfile>{crdb}, QStringLiteral("crdb1"), appDb);
    crdbDlg.setTargetExistCheckEnabled(false);
    QCOMPARE(crdbDlg.currentPlan().strategy, DatabaseCloneStrategy::SameConnectionNative);
    auto *crdbTplChk = crdbDlg.findChild<QCheckBox *>(QStringLiteral("copyTryPgTemplate"));
    QVERIFY(crdbTplChk != nullptr);
    QVERIFY(crdbTplChk->isHidden());
}

QTEST_MAIN(DatabaseCloneUiTest)
#include "database_clone_ui_test.moc"
