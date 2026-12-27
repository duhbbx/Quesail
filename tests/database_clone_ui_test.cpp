// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "database_clone_detail_dialog.hpp"
#include "database_copy_dialog.hpp"
#include "task_origin_snapshots.hpp"

#include <QApplication>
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

QTEST_MAIN(DatabaseCloneUiTest)
#include "database_clone_ui_test.moc"
