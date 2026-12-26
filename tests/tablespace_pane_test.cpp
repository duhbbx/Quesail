// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "tablespace_create_dialog.hpp"
#include "tablespace_pane.hpp"
#include "tablespace_pane_widgets.hpp"

#include <QApplication>
#include <QComboBox>
#include <QLineEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QtTest>

using quesail::CatalogNode;
using quesail::CatalogObjectDetails;
using quesail::ConnectionProfile;
using quesail::DatabaseKind;
using quesail::TablespaceAction;
using quesail::TablespaceFamily;
using quesail::ui::TablespaceCreateDialog;
using quesail::ui::TablespaceKpiCard;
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
            QCOMPARE(m.totalBytes, qint64(500) * 1048576);
            QCOMPARE(m.autoExtendState, 1);
            QCOMPARE(m.fileCount, 1);
            QCOMPARE(m.primaryPath, QStringLiteral("/u01/oradata/users01.dbf"));
        }

        // MySQL
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("ts_app");
            n.detail = QStringLiteral("General");
            n.tableProperties.insert(QStringLiteral("bytes"), qint64(100) * 1048576);
            n.tableProperties.insert(QStringLiteral("allocated"), qint64(90) * 1048576);
            n.tableProperties.insert(QStringLiteral("autoExtendBytes"), qint64(16) * 1048576);

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::MySql);
            QCOMPARE(m.totalBytes, qint64(100) * 1048576);
            QCOMPARE(m.usedBytes, qint64(90) * 1048576);
            QVERIFY(qAbs(m.usagePercent - 90.0) < 0.01);
            QVERIFY(m.isAlert());
            QCOMPARE(m.autoExtendState, 1);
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

        // YashanDB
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

        // PostgreSQL
        {
            CatalogNode n;
            n.kind = QStringLiteral("tablespace");
            n.object = QStringLiteral("pg_fast");
            n.tableProperties.insert(QStringLiteral("location"), QStringLiteral("/mnt/ssd/pg"));
            n.tableProperties.insert(QStringLiteral("readOnly"), true);

            const auto m = quesail::ui::extractTablespaceRowMetrics(n, nullptr, TablespaceFamily::PostgreSql);
            QCOMPARE(m.status, TablespaceStatusKind::ReadOnly);
            QCOMPARE(m.primaryPath, QStringLiteral("/mnt/ssd/pg"));
        }
    }

    void paneKpiFiltersAndAlertCard() {
        ConnectionProfile prof;
        prof.id = QStringLiteral("p-mysql");
        prof.name = QStringLiteral("mysql-test");
        prof.driver = DatabaseKind::MySQL;
        prof.http.enabled = true; // avoid background DB connect in unit test

        CatalogNode folder;
        folder.kind = QStringLiteral("tablespaces");

        TablespacePane pane(prof, folder, std::nullopt, {}, {});
        pane.resize(1024, 700);

        CatalogNode ts1;
        ts1.kind = QStringLiteral("tablespace");
        ts1.object = QStringLiteral("ts_normal");
        ts1.detail = QStringLiteral("General");
        ts1.tableProperties.insert(QStringLiteral("bytes"), qint64(100) * 1048576);
        ts1.tableProperties.insert(QStringLiteral("allocated"), qint64(40) * 1048576);

        CatalogNode ts2;
        ts2.kind = QStringLiteral("tablespace");
        ts2.object = QStringLiteral("ts_hot");
        ts2.detail = QStringLiteral("General");
        ts2.tableProperties.insert(QStringLiteral("bytes"), qint64(100) * 1048576);
        ts2.tableProperties.insert(QStringLiteral("allocated"), qint64(92) * 1048576);

        CatalogNode ts3;
        ts3.kind = QStringLiteral("tablespace");
        ts3.object = QStringLiteral("ts_offline");
        ts3.detail = QStringLiteral("General");
        ts3.tableProperties.insert(QStringLiteral("status"), QStringLiteral("OFFLINE"));

        pane.setTablespacesForTest({ts1, ts2, ts3});
        QCOMPARE(pane.visibleTablespaceCount(), 3);

        auto *kpiTotal = pane.findChild<TablespaceKpiCard *>(QStringLiteral("tablespaceKpiTotal"));
        auto *kpiAlert = pane.findChild<TablespaceKpiCard *>(QStringLiteral("tablespaceKpiAlert"));
        QVERIFY(kpiTotal && kpiAlert);
        QCOMPARE(kpiTotal->value(), QStringLiteral("3"));
        QCOMPARE(kpiAlert->value(), QStringLiteral("2"));

        // Click alert KPI card to filter only alert rows
        emit kpiAlert->clicked();
        QVERIFY(kpiAlert->isActive());
        QCOMPARE(pane.visibleTablespaceCount(), 2);

        // Search narrows further
        auto *search = pane.findChild<QLineEdit *>(QStringLiteral("tablespaceSearchInput"));
        QVERIFY(search);
        search->setText(QStringLiteral("hot"));
        QCOMPARE(pane.visibleTablespaceCount(), 1);

        // Reset restores all rows
        auto *resetBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespaceResetFilterBtn"));
        QVERIFY(resetBtn);
        resetBtn->click();
        QVERIFY(!kpiAlert->isActive());
        QCOMPARE(pane.visibleTablespaceCount(), 3);
    }

    void readOnlySurfaceHidesCreateButton() {
        ConnectionProfile prof;
        prof.id = QStringLiteral("p-ch");
        prof.name = QStringLiteral("ch-test");
        prof.driver = DatabaseKind::ClickHouse;
        prof.http.enabled = true;

        CatalogNode folder;
        folder.kind = QStringLiteral("storagePolicies");

        TablespacePane pane(prof, folder, std::nullopt, {}, {});
        auto *newBtn = pane.findChild<QPushButton *>(QStringLiteral("tablespacePaneNewBtn"));
        QVERIFY(newBtn);
        QVERIFY(!newBtn->isVisible());
    }

    void createWizardStepsValidationAndSql() {
        // Oracle: 2 GB -> 2048 MiB, duplicate check, suggested path
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::Oracle;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");

            TablespaceCreateDialog dlg(prof, folder, QStringList{QStringLiteral("USERS")});
            QCOMPARE(dlg.currentStep(), 0);

            auto *nameEdit = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceWizardName"));
            auto *nextBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceWizardNextBtn"));
            QVERIFY(nameEdit && nextBtn);
            QVERIFY(!nextBtn->isEnabled());

            nameEdit->setText(QStringLiteral("users"));
            QVERIFY(dlg.isNameDuplicate());
            QVERIFY(!nextBtn->isEnabled());

            nameEdit->setText(QStringLiteral("app_data"));
            QVERIFY(!dlg.isNameDuplicate());
            QVERIFY(nextBtn->isEnabled());

            dlg.goToStep(1);
            QCOMPARE(dlg.currentStep(), 1);
            auto *sizeSpin = dlg.findChild<QSpinBox *>(QStringLiteral("tablespaceWizardSize"));
            auto *unitCombo = dlg.findChild<QComboBox *>(QStringLiteral("tablespaceWizardSizeUnit"));
            QVERIFY(sizeSpin && unitCombo);
            sizeSpin->setValue(2);
            unitCombo->setCurrentIndex(1); // GB
            QCOMPARE(dlg.buildRequest().sizeMiB, 2048);

            dlg.goToStep(2);
            auto *suggestBtn = dlg.findChild<QPushButton *>(QStringLiteral("tablespaceWizardSuggestPathBtn"));
            auto *pathEdit = dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceWizardPath"));
            QVERIFY(suggestBtn && pathEdit);
            suggestBtn->click();
            QCOMPARE(pathEdit->text(), dlg.suggestedPath());
            QVERIFY(pathEdit->text().contains(QStringLiteral("app_data")));

            dlg.goToStep(3);
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("CREATE"), Qt::CaseInsensitive));
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("TABLESPACE"), Qt::CaseInsensitive));
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("2048M"), Qt::CaseInsensitive));
        }

        // MySQL SQL preview
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::MySQL;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            TablespaceCreateDialog dlg(prof, folder, {});
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceWizardName"))->setText(QStringLiteral("ts_mysql"));
            dlg.goToStep(2);
            dlg.findChild<QPushButton *>(QStringLiteral("tablespaceWizardSuggestPathBtn"))->click();
            dlg.goToStep(3);
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("ts_mysql"), Qt::CaseInsensitive));
            QVERIFY(dlg.generatedSql().contains(QStringLiteral(".ibd"), Qt::CaseInsensitive));
        }

        // PostgreSQL SQL preview
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::PostgreSQL;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            TablespaceCreateDialog dlg(prof, folder, {});
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceWizardName"))->setText(QStringLiteral("ts_pg"));
            dlg.goToStep(2);
            dlg.findChild<QPushButton *>(QStringLiteral("tablespaceWizardSuggestPathBtn"))->click();
            dlg.goToStep(3);
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("LOCATION"), Qt::CaseInsensitive));
        }

        // Dameng auto-extend toggle
        {
            ConnectionProfile prof;
            prof.driver = DatabaseKind::Dameng;
            CatalogNode folder;
            folder.kind = QStringLiteral("tablespaces");
            TablespaceCreateDialog dlg(prof, folder, {});
            dlg.findChild<QLineEdit *>(QStringLiteral("tablespaceWizardName"))->setText(QStringLiteral("TS_DM"));
            dlg.goToStep(1);
            auto *aeCheck = dlg.findChild<QAbstractButton *>(QStringLiteral("tablespaceWizardAutoExtend"));
            QVERIFY(aeCheck);
            aeCheck->setChecked(false);
            QCOMPARE(dlg.buildRequest().autoExtend, false);
            dlg.goToStep(2);
            dlg.findChild<QPushButton *>(QStringLiteral("tablespaceWizardSuggestPathBtn"))->click();
            dlg.goToStep(3);
            QVERIFY(dlg.generatedSql().contains(QStringLiteral("AUTOEXTEND OFF"), Qt::CaseInsensitive));
        }
    }
};

QTEST_MAIN(TablespacePaneTest)
#include "tablespace_pane_test.moc"
