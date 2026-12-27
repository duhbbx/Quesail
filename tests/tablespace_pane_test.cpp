// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/ui_theme.hpp"
#include "tablespace_action_dialog.hpp"
#include "tablespace_pane.hpp"
#include "tablespace_pane_widgets.hpp"
#include "theme_style.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QCoreApplication>
#include <QFormLayout>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QTreeWidget>
#include <QtTest>

using quesail::CatalogNode;
using quesail::CatalogObjectDetails;
using quesail::ConnectionProfile;
using quesail::DatabaseKind;
using quesail::TablespaceAction;
using quesail::TablespaceFamily;
using quesail::TablespaceStorageArchetype;
using quesail::ui::TablespaceActionDialog;
using quesail::ui::TablespaceStatusKind;

class TablespacePaneTest final : public QObject {
    Q_OBJECT

private slots:
    void formatStorageBytesFormatsUnits() {
        QCOMPARE(quesail::ui::formatStorageBytes(-1), QStringLiteral("-"));
        QCOMPARE(quesail::ui::formatStorageBytes(0), QStringLiteral("0 B"));
        QCOMPARE(quesail::ui::formatStorageBytes(512), QStringLiteral("512 B"));
        QCOMPARE(quesail::ui::formatStorageBytes(2048), QStringLiteral("2.00 KiB"));
        QCOMPARE(quesail::ui::formatStorageBytes(qint64(128) * 1024 * 1024), QStringLiteral("128 MiB"));
        QCOMPARE(quesail::ui::formatStorageBytes(qint64(2) * 1024 * 1024 * 1024), QStringLiteral("2.00 GiB"));
        QCOMPARE(quesail::ui::formatTablespaceStatusLabel(TablespaceStatusKind::Offline), QStringLiteral("脱机"));
        QCOMPARE(quesail::ui::formatPropertySizeHint(QStringLiteral("文件大小（字节） 1"), QStringLiteral("134217728")),
                 QStringLiteral("128 MiB"));
        QCOMPARE(quesail::ui::formatPropertySizeHint(QStringLiteral("扩展步长（KiB） 1"), QStringLiteral("16384")),
                 QStringLiteral("16.0 MiB"));
        QCOMPARE(quesail::ui::formatPropertySizeHint(QStringLiteral("扩展上限（字节） 1"), QStringLiteral("2147483648")),
                 QStringLiteral("2.00 GiB"));
        QCOMPARE(quesail::ui::formatPropertySizeHint(QStringLiteral("自动扩展步长"), QStringLiteral("服务器默认")),
                 QStringLiteral("动态：1 页 → 1 MiB → 4 MiB"));
        QCOMPARE(quesail::ui::formatPropertySizeHint(QStringLiteral("自动扩展步长"), QStringLiteral("16777216 字节")),
                 QStringLiteral("16.0 MiB"));
        QCOMPARE(quesail::ui::formatTablespacePropertyDisplay(QStringLiteral("加密"), QStringLiteral("N")),
                 QStringLiteral("未加密"));
        QCOMPARE(quesail::ui::formatTablespacePropertyDisplay(QStringLiteral("加密"), QStringLiteral("Y")),
                 QStringLiteral("已加密"));
        QCOMPARE(quesail::ui::formatTablespacePropertyDisplay(QStringLiteral("用途"), QStringLiteral("General")),
                 QStringLiteral("通用"));
        QCOMPARE(quesail::ui::formatTablespacePropertyDisplay(QStringLiteral("状态"), QStringLiteral("ONLINE")),
                 QStringLiteral("在线"));
        QCOMPARE(quesail::ui::formatTablespacePropertyDisplay(QStringLiteral("自动扩展 1"), QStringLiteral("YES")),
                 QStringLiteral("是"));
        QVERIFY(quesail::ui::formatPropertySizeHint(QStringLiteral("文件大小（字节） 1"), QStringLiteral("512")).isEmpty());
        QVERIFY(quesail::ui::formatPropertySizeHint(QStringLiteral("总页数"), QStringLiteral("8192")).isEmpty());
    }

    void surfaceMetaClassifiesFourArchetypes() {
        const auto oracle = quesail::tablespaceSurfaceMeta(DatabaseKind::Oracle);
        QCOMPARE(oracle.archetype, TablespaceStorageArchetype::FileBacked);
        QVERIFY(oracle.hasDataFiles && oracle.hasCapacityMetrics && oracle.hasStatusColumn && oracle.hasAutoExtendColumn);

        const auto pg = quesail::tablespaceSurfaceMeta(DatabaseKind::PostgreSQL);
        QCOMPARE(pg.archetype, TablespaceStorageArchetype::DirectoryBacked);
        QVERIFY(!pg.hasDataFiles && !pg.hasCapacityMetrics && pg.hasOwnerColumn);

        const auto mysql = quesail::tablespaceSurfaceMeta(DatabaseKind::MySQL);
        QCOMPARE(mysql.archetype, TablespaceStorageArchetype::Managed);
        QVERIFY(!mysql.hasDataFiles && mysql.hasCapacityMetrics && !mysql.hasUsagePercent && mysql.hasAutoExtendColumn);

        const auto ch = quesail::tablespaceSurfaceMeta(DatabaseKind::ClickHouse);
        QCOMPARE(ch.archetype, TablespaceStorageArchetype::PolicyBacked);
        QVERIFY(ch.readOnlySurface && ch.hasDataFiles && ch.hasCapacityMetrics);
    }

    void extractMetricsAcrossEngines() {
        // Oracle
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("USERS");
            n.detail = QStringLiteral("PERMANENT");
            n.tableProperties.insert(QStringLiteral("status"), QStringLiteral("ONLINE"));
            n.tableProperties.insert(QStringLiteral("bigfile"), QStringLiteral("YES"));
            n.tableProperties.insert(QStringLiteral("default"), true);
            CatalogObjectDetails d;
            QVariantMap f;
            f.insert(QStringLiteral("path"), QStringLiteral("/u01/oradata/users01.dbf"));
            f.insert(QStringLiteral("sizeBytes"), qint64(500) * 1048576);
            f.insert(QStringLiteral("autoExtend"), true);
            f.insert(QStringLiteral("limitBytes"), qint64(2048) * 1048576);
            d.settings.insert(QStringLiteral("files"), QVariantList{f});

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, &d, TablespaceFamily::Oracle);
            QCOMPARE(m.status, TablespaceStatusKind::Online);
            QVERIFY(m.typeLabel.contains(QStringLiteral("大文件")));
            QVERIFY(m.isDefault);
            QCOMPARE(m.totalBytes, qint64(500) * 1048576);
            QCOMPARE(m.autoExtendState, 1);
            QCOMPARE(m.fileCount, 1);
            QCOMPARE(m.primaryPath, QStringLiteral("/u01/oradata/users01.dbf"));
        }

        // MySQL: ALLOCATED_SIZE must NOT be treated as logical usage percent
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("ts_app");
            n.detail = QStringLiteral("General");
            n.tableProperties.insert(QStringLiteral("bytes"), qint64(100) * 1048576);
            n.tableProperties.insert(QStringLiteral("allocated"), qint64(100) * 1048576);
            n.tableProperties.insert(QStringLiteral("autoExtendBytes"), qint64(16) * 1048576);
            n.tableProperties.insert(QStringLiteral("dataFile"), QStringLiteral("./ts_app.ibd"));

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::MySql);
            QCOMPARE(m.totalBytes, qint64(100) * 1048576);
            QCOMPARE(m.usedBytes, qint64(-1));
            QVERIFY(m.usagePercent < 0.0);
            QVERIFY(!m.isAlert());
            QCOMPARE(m.autoExtendState, 1);
            QCOMPARE(m.autoExtendText, QStringLiteral("是 (16.0 MiB)"));
            QCOMPARE(m.primaryPath, QStringLiteral("./ts_app.ibd"));

            n.tableProperties.insert(QStringLiteral("autoExtendBytes"), qint64(0));
            const auto mDefault = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::MySql);
            QCOMPARE(mDefault.autoExtendState, 1);
            QCOMPARE(mDefault.autoExtendText, QStringLiteral("服务器默认"));
        }

        // YashanDB: bytes + freeBytes gives real logical usage percent
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("YAS_TS");
            n.tableProperties.insert(QStringLiteral("status"), QStringLiteral("ONLINE"));
            n.tableProperties.insert(QStringLiteral("bytes"), qint64(1000));
            n.tableProperties.insert(QStringLiteral("freeBytes"), qint64(250));

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::YashanDb);
            QCOMPARE(m.usedBytes, qint64(750));
            QVERIFY(qAbs(m.usagePercent - 75.0) < 0.01);
            QVERIFY(!m.isAlert());
        }

        // Dameng corrupt
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("BROKEN_TS");
            n.detail = QStringLiteral("PERMANENT");
            n.tableProperties.insert(QStringLiteral("status"), QStringLiteral("CORRUPT"));
            n.tableProperties.insert(QStringLiteral("files"), 2);

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::Dameng);
            QCOMPARE(m.status, TablespaceStatusKind::Alert);
            QVERIFY(m.isAlert());
            QCOMPARE(m.fileCount, 2);
        }

        // PostgreSQL owner/comment/system
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("pg_default");
            n.comment = QStringLiteral("default space");
            n.tableProperties.insert(QStringLiteral("owner"), QStringLiteral("postgres"));
            n.tableProperties.insert(QStringLiteral("location"), QStringLiteral("/mnt/ssd/pg"));
            n.tableProperties.insert(QStringLiteral("readOnly"), true);

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::PostgreSql);
            QCOMPARE(m.status, TablespaceStatusKind::ReadOnly);
            QCOMPARE(m.owner, QStringLiteral("postgres"));
            QCOMPARE(m.comment, QStringLiteral("default space"));
            QVERIFY(m.isSystem);
            QCOMPARE(m.primaryPath, QStringLiteral("/mnt/ssd/pg"));
        }
    }

    void adaptiveColumnsAcrossArchetypes() {
        auto makePane = [](DatabaseKind kind) {
            ConnectionProfile prof;
            prof.id = QStringLiteral("p-test");
            prof.name = QStringLiteral("test");
            prof.driver = kind;
            prof.http.enabled = true;
            CatalogNode folder;
            folder.kind = quesail::tablespaceSurfaceMeta(kind).folderKind;
            return std::make_unique<TablespacePane>(prof, folder, std::nullopt,
                                                    TablespacePane::ProfileResolver{},
                                                    TablespacePane::MutatedCallback{});
        };

        auto oraclePane = makePane(DatabaseKind::Oracle);
        QVERIFY(oraclePane->columnHeadersForTest().contains(QStringLiteral("使用率")));
        QVERIFY(oraclePane->columnHeadersForTest().contains(QStringLiteral("状态")));
        QVERIFY(oraclePane->findChild<QTabWidget *>(QStringLiteral("tablespaceDetailTabs")) != nullptr);

        auto pgPane = makePane(DatabaseKind::PostgreSQL);
        QVERIFY(pgPane->columnHeadersForTest().contains(QStringLiteral("所有者")));
        QVERIFY(pgPane->columnHeadersForTest().contains(QStringLiteral("状态")));
        QVERIFY(!pgPane->columnHeadersForTest().contains(QStringLiteral("使用率")));
        QVERIFY(pgPane->findChild<QTabWidget *>(QStringLiteral("tablespaceDetailTabs")) == nullptr);

        auto mysqlPane = makePane(DatabaseKind::MySQL);
        QVERIFY(mysqlPane->columnHeadersForTest().contains(QStringLiteral("加密")));
        QVERIFY(mysqlPane->columnHeadersForTest().contains(QStringLiteral("文件大小")));
        QVERIFY(mysqlPane->columnHeadersForTest().contains(QStringLiteral("状态")));
        QVERIFY(!mysqlPane->columnHeadersForTest().contains(QStringLiteral("使用率")));

        auto chPane = makePane(DatabaseKind::ClickHouse);
        QVERIFY(chPane->columnHeadersForTest().contains(QStringLiteral("状态")));
        QVERIFY(chPane->columnHeadersForTest().contains(QStringLiteral("策略 / 磁盘")));
        auto *newBtn = chPane->findChild<QPushButton *>(QStringLiteral("tablespacePaneNewBtn"));
        auto *dropBtn = chPane->findChild<QPushButton *>(QStringLiteral("tablespacePaneDropBtn"));
        QVERIFY(newBtn && dropBtn);
        QVERIFY(newBtn->isHidden());
        QVERIFY(dropBtn->isHidden());
    }

    void listSearchAlertToggleAndCollapsibleDetail() {
        ConnectionProfile prof;
        prof.id = QStringLiteral("p-yas");
        prof.name = QStringLiteral("yas-test");
        prof.driver = DatabaseKind::YashanDb;
        prof.http.enabled = true;

        CatalogNode folder;
        folder.kind = QStringLiteral("tablespaces");

        TablespacePane pane(prof, folder, std::nullopt, {}, {});
        pane.resize(1024, 700);
        pane.show();

        CatalogNode ts1;
        ts1.kind = QStringLiteral("tablespace");
        ts1.object = QStringLiteral("ts_normal");
        ts1.detail = QStringLiteral("PERMANENT");
        ts1.tableProperties.insert(QStringLiteral("status"), QStringLiteral("ONLINE"));
        ts1.tableProperties.insert(QStringLiteral("bytes"), qint64(100) * 1048576);
        ts1.tableProperties.insert(QStringLiteral("freeBytes"), qint64(60) * 1048576);

        CatalogNode ts2;
        ts2.kind = QStringLiteral("tablespace");
        ts2.object = QStringLiteral("ts_hot");
        ts2.detail = QStringLiteral("PERMANENT");
        ts2.tableProperties.insert(QStringLiteral("status"), QStringLiteral("ONLINE"));
        ts2.tableProperties.insert(QStringLiteral("bytes"), qint64(100) * 1048576);
        ts2.tableProperties.insert(QStringLiteral("freeBytes"), qint64(8) * 1048576);

        CatalogNode ts3;
        ts3.kind = QStringLiteral("tablespace");
        ts3.object = QStringLiteral("ts_offline");
        ts3.detail = QStringLiteral("PERMANENT");
        ts3.tableProperties.insert(QStringLiteral("status"), QStringLiteral("OFFLINE"));

        pane.setTablespacesForTest({ts1, ts2, ts3});
        QCOMPARE(pane.visibleTablespaceCount(), 3);

        auto *alertBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespaceAlertFilterBtn"));
        QVERIFY(alertBtn);
        QVERIFY(!alertBtn->isHidden());
        alertBtn->click();
        QCOMPARE(pane.visibleTablespaceCount(), 2);

        auto *search = pane.findChild<QLineEdit *>(QStringLiteral("tablespaceSearchInput"));
        QVERIFY(search);
        search->setText(QStringLiteral("hot"));
        QCOMPARE(pane.visibleTablespaceCount(), 1);

        search->clear();
        alertBtn->click();
        QCOMPARE(pane.visibleTablespaceCount(), 3);

        // Collapsible bottom detail drawer
        QVERIFY(pane.isDetailVisible());
        auto *collapseBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespaceCollapseDetailBtn"));
        auto *toggleBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespaceToggleDetailBtn"));
        QVERIFY(collapseBtn && toggleBtn);
        collapseBtn->click();
        QVERIFY(!pane.isDetailVisible());
        QVERIFY(!toggleBtn->isChecked());
        toggleBtn->click();
        QVERIFY(pane.isDetailVisible());
        QVERIFY(!collapseBtn->icon().isNull());
        QVERIFY(!toggleBtn->icon().isNull());

        CatalogObjectDetails det;
        det.properties.append(qMakePair(QStringLiteral("文件大小（字节） 1"), QStringLiteral("134217728")));
        det.properties.append(qMakePair(QStringLiteral("总页数"), QStringLiteral("8192")));
        pane.setDetailsForTest(QStringLiteral("ts_hot"), det);
        auto *propsTree = pane.findChild<QTreeWidget *>(QStringLiteral("tablespacePropsTree"));
        QVERIFY(propsTree);
        QCOMPARE(propsTree->topLevelItemCount(), 2);
        QCOMPARE(propsTree->topLevelItem(0)->data(1, quesail::ui::kTablespaceValueHintRole).toString(),
                 QStringLiteral("128 MiB"));
        QVERIFY(propsTree->topLevelItem(1)->data(1, quesail::ui::kTablespaceValueHintRole).toString().isEmpty());
    }

    void unifiedActionDialogCreateAndSingleOps() {
        // Oracle single-page Create with duplicate check, GiB->MiB, collapsible Advanced panel
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::Oracle;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");

            TablespaceActionDialog dlg(prof, folder, TablespaceAction::Create, QStringList{QStringLiteral("USERS")});
            auto *form = dlg.findChild<QFormLayout *>();
            QVERIFY(form);
            QCOMPARE(form->formAlignment(), Qt::AlignLeft | Qt::AlignTop);
            QCOMPARE(form->fieldGrowthPolicy(), QFormLayout::AllNonFixedFieldsGrow);
            auto *nameEdit = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionName"));
            auto *sizeSpin = dlg.findChild<QSpinBox *>(QStringLiteral("tablespaceActionSize"));
            auto *unitCombo = dlg.findChild<QComboBox *>(QStringLiteral("tablespaceActionSizeUnit"));
            auto *suggestBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionSuggestPathBtn"));
            auto *advBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionAdvancedBtn"));
            auto *execBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionExecuteBtn"));
            QVERIFY(nameEdit && sizeSpin && unitCombo && suggestBtn && advBtn && execBtn);
            QVERIFY(!dlg.isAdvancedExpanded());
            advBtn->click();
            QVERIFY(dlg.isAdvancedExpanded());

            nameEdit->setText(QStringLiteral("users"));
            QVERIFY(dlg.isNameDuplicate());
            QVERIFY(!execBtn->isEnabled());

            nameEdit->setText(QStringLiteral("app_data"));
            sizeSpin->setValue(2);
            unitCombo->setCurrentIndex(1); // GiB
            QCOMPARE(dlg.buildRequest().sizeMiB, 2048);
            suggestBtn->click();
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("2048M"), Qt::CaseInsensitive));
            QVERIFY(execBtn->isEnabled());
        }

        // PostgreSQL Create with owner
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::PostgreSQL;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            TablespaceActionDialog dlg(prof, folder, TablespaceAction::Create);
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionName"))->setText(QStringLiteral("ts_pg"));
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionOwner"))->setText(QStringLiteral("app_owner"));
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionPath"))->setText(QStringLiteral("/pg/ts_pg"));
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("LOCATION"), Qt::CaseInsensitive));
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("app_owner")));
        }

        // Dameng Create with auto-extend off
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::Dameng;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            TablespaceActionDialog dlg(prof, folder, TablespaceAction::Create);
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionName"))->setText(QStringLiteral("TS_DM"));
            dlg.findChild<QAbstractButton *>(QStringLiteral("tablespaceActionAutoExtend"))->setChecked(false);
            dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionSuggestPathBtn"))->click();
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("AUTOEXTEND OFF"), Qt::CaseInsensitive));
        }

        // Oracle Drop requires exact confirmation name
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::Oracle;
            CatalogNode ts;
            ts.kind = QStringLiteral("tablespace");
            ts.object = QStringLiteral("OLD_DATA");
            ts.detail = QStringLiteral("PERMANENT");
            ts.tableProperties.insert(QStringLiteral("status"), QStringLiteral("ONLINE"));
            TablespaceActionDialog dlg(prof, ts, TablespaceAction::Drop);
            auto *confirm = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceActionConfirm"));
            auto *execBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceActionExecuteBtn"));
            QVERIFY(confirm && execBtn);
            QVERIFY(!execBtn->isEnabled());
            confirm->setText(QStringLiteral("OLD_DATA"));
            QVERIFY(execBtn->isEnabled());
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("DROP TABLESPACE"), Qt::CaseInsensitive));
        }

        // Oracle ResizeFile preselects target file
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::Oracle;
            CatalogNode ts;
            ts.kind = QStringLiteral("tablespace");
            ts.object = QStringLiteral("APP_DATA");
            ts.detail = QStringLiteral("PERMANENT");
            ts.tableProperties.insert(QStringLiteral("status"), QStringLiteral("ONLINE"));
            ts.tableProperties.insert(QStringLiteral("bigfile"), QStringLiteral("NO"));

            QVariantMap f1;
            f1.insert(QStringLiteral("identity"), QStringLiteral("1"));
            f1.insert(QStringLiteral("path"), QStringLiteral("/u01/app01.dbf"));
            f1.insert(QStringLiteral("sizeBytes"), qint64(100) * 1048576);
            QVariantMap f2;
            f2.insert(QStringLiteral("identity"), QStringLiteral("2"));
            f2.insert(QStringLiteral("path"), QStringLiteral("/u01/app02.dbf"));
            f2.insert(QStringLiteral("sizeBytes"), qint64(200) * 1048576);

            TablespaceActionDialog dlg(prof, ts, TablespaceAction::ResizeFile, {}, QVariantList{f1, f2}, QStringLiteral("2"));
            auto *sizeSpin = dlg.findChild<QSpinBox *>(QStringLiteral("tablespaceActionSize"));
            QVERIFY(sizeSpin);
            QCOMPARE(sizeSpin->value(), 200);
            sizeSpin->setValue(512);
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("app02.dbf")));
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("512M"), Qt::CaseInsensitive));
        }
    }

    void refreshesCleanlyAcrossFourThemes() {
        const QString original = quesail::currentThemeId();
        ConnectionProfile prof;
        prof.id = QStringLiteral("p-theme");
        prof.name = QStringLiteral("theme-test");
        prof.driver = DatabaseKind::Oracle;
        prof.http.enabled = true;
        CatalogNode folder;
        folder.kind = QStringLiteral("tablespaces");
        TablespacePane pane(prof, folder, std::nullopt, {}, {});
        for (const QString &theme : QStringList{QStringLiteral("light"), QStringLiteral("dark"),
                                                QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(theme);
            quesail::ui::notifyThemeRefreshes();
            QCoreApplication::processEvents();
        }
        quesail::setCurrentThemeId(original);
        quesail::ui::notifyThemeRefreshes();
        QVERIFY(pane.columnCountForTest() >= 5);
    }

    void mutationCallbackUsesMatchingNavFolderScope() {
        // Server-level MySQL tablespaces folder must emit empty database/schema even when profile.database is set.
        {
            ConnectionProfile prof;
            prof.id = QStringLiteral("p-mysql");
            prof.name = QStringLiteral("mysql-scope");
            prof.driver = DatabaseKind::MySQL;
            prof.database = QStringLiteral("appdb");
            prof.http.enabled = true;

            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");

            bool called = false;
            CatalogNode emitted;
            TablespaceAction emittedAct = TablespaceAction::Drop;
            TablespacePane pane(prof, folder, std::nullopt, {},
                                [&](const CatalogNode &node, TablespaceAction act) {
                                    called = true;
                                    emitted = node;
                                    emittedAct = act;
                                });
            pane.openActionDialog(TablespaceAction::Create);
            auto *dlg = pane.findChild<TablespaceActionDialog *>(QStringLiteral("tablespaceActionDialog"));
            QVERIFY(dlg);
            emit dlg->applied(QStringLiteral("ts_new"), TablespaceAction::Create);
            QVERIFY(called);
            QCOMPARE(emittedAct, TablespaceAction::Create);
            QVERIFY(emitted.database.isEmpty());
            QVERIFY(emitted.schema.isEmpty());
            dlg->close();
        }

        // Database-scoped SQL Server filegroups must preserve database scope.
        {
            ConnectionProfile prof;
            prof.id = QStringLiteral("p-mssql");
            prof.name = QStringLiteral("mssql-scope");
            prof.driver = DatabaseKind::SQLServer;
            prof.database = QStringLiteral("appdb");
            prof.http.enabled = true;

            CatalogNode folder;
            folder.kind = QStringLiteral("filegroups");
            folder.database = QStringLiteral("appdb");

            bool called = false;
            CatalogNode emitted;
            TablespacePane pane(prof, folder, std::nullopt, {},
                                [&](const CatalogNode &node, TablespaceAction) {
                                    called = true;
                                    emitted = node;
                                });
            pane.openActionDialog(TablespaceAction::Create);
            auto *dlg = pane.findChild<TablespaceActionDialog *>(QStringLiteral("tablespaceActionDialog"));
            QVERIFY(dlg);
            emit dlg->applied(QStringLiteral("FG_NEW"), TablespaceAction::Create);
            QVERIFY(called);
            QCOMPARE(emitted.database, QStringLiteral("appdb"));
            dlg->close();
        }
    }

    void inlineErrorExpandsDialogWithoutCompressingForm() {
        ConnectionProfile prof;
        prof.id = QStringLiteral("p-pg-err");
        prof.name = QStringLiteral("pg-err");
        prof.driver = DatabaseKind::PostgreSQL;
        prof.database = QStringLiteral("postgres");

        CatalogNode folder;
        folder.kind = QStringLiteral("tablespaces");

        TablespaceActionDialog dlg(prof, folder, TablespaceAction::Create);
        dlg.show();
        QCoreApplication::processEvents();

        auto *scroll = dlg.findChild<QScrollArea *>(QStringLiteral("tablespaceActionFormScroll"));
        auto *body = dlg.findChild<QWidget *>(QStringLiteral("tablespaceActionFormBody"));
        auto *banner = dlg.findChild<QFrame *>(QStringLiteral("tablespaceActionErrorBanner"));
        QVERIFY(scroll && body && banner);
        QVERIFY(!banner->isVisible());

        const int dialogH0 = dlg.height();
        const int formH0 = scroll->height();
        QVERIFY2(formH0 >= body->sizeHint().height(), "Form should not be clipped before showing an error");

        dlg.showInlineError(QStringLiteral("ERROR: directory \"/var/lib/postgresql/tablespaces/test\" does not exist"));
        QCoreApplication::processEvents();

        QVERIFY(banner->isVisible());
        QVERIFY2(dlg.height() > dialogH0, "Dialog must expand downward when showing an inline error");
        QVERIFY2(scroll->height() >= formH0, "Upper form height must not be compressed by the inline error banner");

        dlg.clearInlineError();
        QCoreApplication::processEvents();

        QVERIFY(!banner->isVisible());
        QCOMPARE(dlg.height(), dialogH0);
    }
};

QTEST_MAIN(TablespacePaneTest)
#include "tablespace_pane_test.moc"
