// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "legacy_cn_tools_dialog.hpp"
#include "quesail/legacy_cn_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>

#include <stdexcept>

using namespace quesail;

class LegacyCnDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineFamiliesAndQuoting() {
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::Oscar));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::SunDb));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::XuguDb));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::Informix));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::Inceptor));
        QVERIFY(isLegacyCnDbaKind(DatabaseKind::ArgoDb));
        QVERIFY(!isLegacyCnDbaKind(DatabaseKind::MySQL));

        QVERIFY(!isLegacyCnDbaTranswarp(DatabaseKind::Oscar));
        QVERIFY(isLegacyCnDbaTranswarp(DatabaseKind::Inceptor));
        QVERIFY(isLegacyCnDbaTranswarp(DatabaseKind::ArgoDb));

        QCOMPARE(legacyCnDbaEngineFamily(DatabaseKind::Informix), LegacyCnDbaEngineFamily::Informix);
        QCOMPARE(legacyCnDbaEngineLabel(DatabaseKind::Oscar), QStringLiteral("Oscar (ShenTong)"));
        QCOMPARE(legacyCnDbaEngineLabel(DatabaseKind::ArgoDb), QStringLiteral("Transwarp ArgoDB"));

        QCOMPARE(quoteLegacyCnDbaIdentifier(QStringLiteral("MY\"TBL"), DatabaseKind::Oscar),
                 QStringLiteral("\"MY\"\"TBL\""));
        QCOMPARE(quoteLegacyCnDbaIdentifier(QStringLiteral("my`tbl"), DatabaseKind::Inceptor),
                 QStringLiteral("`my``tbl`"));
        QCOMPARE(quoteLegacyCnDbaQualifiedTable(QStringLiteral("app.orders"), DatabaseKind::XuguDb),
                 QStringLiteral("\"app\".\"orders\""));
        QCOMPARE(quoteLegacyCnDbaQualifiedTable(QStringLiteral("dw.fact_sales"), DatabaseKind::ArgoDb),
                 QStringLiteral("`dw`.`fact_sales`"));
        QCOMPARE(quoteLegacyCnDbaStringLiteral(QStringLiteral("o'brien")), QStringLiteral("'o''brien'"));

        bool threw = false;
        try {
            (void)quoteLegacyCnDbaIdentifier(QStringLiteral("bad\nname"), DatabaseKind::Oscar);
        } catch (const std::runtime_error &) {
            threw = true;
        }
        QVERIFY(threw);
    }

    void topologyAndInstanceSqlBuilders() {
        QVERIFY(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::Oscar).contains(QStringLiteral("V$INSTANCE")));
        QVERIFY(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::SunDb).contains(QStringLiteral("V$INSTANCE")));
        QVERIFY(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::XuguDb).contains(QStringLiteral("SYS_NODES")));
        QVERIFY(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::Informix).contains(QStringLiteral("sysmaster:sysdbspaces")));
        QCOMPARE(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::Inceptor), QStringLiteral("SHOW DATABASES;"));
        QCOMPARE(buildLegacyCnDbaInstanceInfoSql(DatabaseKind::ArgoDb), QStringLiteral("SHOW DATABASES;"));

        QVERIFY(buildLegacyCnDbaDatabaseListSql(DatabaseKind::Oscar).contains(QStringLiteral("V$DATABASE")));
        QVERIFY(buildLegacyCnDbaDatabaseListSql(DatabaseKind::SunDb).contains(QStringLiteral("ALL_TABLES")));
        QVERIFY(buildLegacyCnDbaDatabaseListSql(DatabaseKind::XuguDb).contains(QStringLiteral("SYS_DATABASES")));
        QVERIFY(buildLegacyCnDbaDatabaseListSql(DatabaseKind::Informix).contains(QStringLiteral("sysmaster:syslogs")));

        QCOMPARE(buildLegacyCnDbaClusterTopologySql(DatabaseKind::XuguDb), QStringLiteral("SHOW NODE;"));
        QVERIFY(buildLegacyCnDbaClusterTopologySql(DatabaseKind::Oscar).contains(QStringLiteral("DBA_TABLESPACES")));
        QCOMPARE(buildLegacyCnDbaClusterTopologySql(DatabaseKind::Inceptor, QStringLiteral("ods")),
                 QStringLiteral("SHOW TABLES IN `ods`;"));

        QCOMPARE(buildLegacyCnDbaStorageEngineCheckSql(DatabaseKind::ArgoDb, QStringLiteral("dw.orders")),
                 QStringLiteral("DESCRIBE FORMATTED `dw`.`orders`;"));
        QCOMPARE(buildLegacyCnDbaRuntimeParamSql(DatabaseKind::Inceptor, QStringLiteral("ngmr.exec.mode")),
                 QStringLiteral("SET ngmr.exec.mode;"));
        QVERIFY(buildLegacyCnDbaRuntimeParamSql(DatabaseKind::Informix, QStringLiteral("lock"))
                    .contains(QStringLiteral("sysmaster:sysconfig")));

        const QString ifxCli = buildLegacyCnDbaTopologyCliPreview(
            DatabaseKind::Informix, QStringLiteral("10.0.0.1"), 9088, QStringLiteral("informix"), QStringLiteral("sysmaster"));
        QVERIFY(ifxCli.contains(QStringLiteral("onstat -g")));
        QVERIFY(ifxCli.contains(QStringLiteral("onstat -d")));

        const QString incCli = buildLegacyCnDbaTopologyCliPreview(
            DatabaseKind::Inceptor, QStringLiteral("10.0.0.2"), 10000, QStringLiteral("hive"), QStringLiteral("default"));
        QVERIFY(incCli.contains(QStringLiteral("beeline")));
        QVERIFY(incCli.contains(QStringLiteral("<PASSWORD>")));
    }

    void storageCompactionAndPartitions() {
        QVERIFY(buildLegacyCnDbaStorageUsageSql(DatabaseKind::Oscar, QStringLiteral("DATA"))
                    .contains(QStringLiteral("DBA_TABLESPACES")));
        QVERIFY(buildLegacyCnDbaStorageUsageSql(DatabaseKind::SunDb)
                    .contains(QStringLiteral("DBA_DATA_FILES")));
        QVERIFY(buildLegacyCnDbaStorageUsageSql(DatabaseKind::XuguDb)
                    .contains(QStringLiteral("SYS_TABLESPACES")));
        QVERIFY(buildLegacyCnDbaStorageUsageSql(DatabaseKind::Informix, QStringLiteral("root"))
                    .contains(QStringLiteral("sysmaster:syschunks")));
        QCOMPARE(buildLegacyCnDbaStorageUsageSql(DatabaseKind::ArgoDb), QStringLiteral("SHOW COMPACTIONS;"));

        LegacyCnDbaDatafileOptions opts;
        opts.tablespace = QStringLiteral("USERS");
        opts.datafilePath = QStringLiteral("/data/users_02.dbf");
        opts.sizeMb = 256;
        opts.autoExtend = true;
        opts.nextMb = 64;
        QCOMPARE(buildLegacyCnDbaTablespaceDdlPreview(DatabaseKind::Oscar, opts),
                 QStringLiteral("ALTER TABLESPACE \"USERS\" ADD DATAFILE '/data/users_02.dbf' SIZE 256M AUTOEXTEND ON NEXT 64M;"));

        opts.resizeExisting = true;
        QCOMPARE(buildLegacyCnDbaTablespaceDdlPreview(DatabaseKind::SunDb, opts),
                 QStringLiteral("ALTER DATABASE DATAFILE '/data/users_02.dbf' RESIZE 256M;"));

        opts.tablespace = QStringLiteral("datadbs1");
        opts.datafilePath = QStringLiteral("/chunks/datadbs1_c2");
        opts.sizeMb = 100;
        const QString onspaces = buildLegacyCnDbaTablespaceDdlPreview(DatabaseKind::Informix, opts);
        QVERIFY(onspaces.contains(QStringLiteral("onspaces -a datadbs1 -p /chunks/datadbs1_c2 -o 0 -s 102400")));

        QCOMPARE(buildLegacyCnDbaUpdateStatsPreview(DatabaseKind::Informix, QStringLiteral("orders"), true),
                 QStringLiteral("UPDATE STATISTICS HIGH FOR TABLE \"orders\";"));
        QCOMPARE(buildLegacyCnDbaUpdateStatsPreview(DatabaseKind::Inceptor, QStringLiteral("dw.orders"), false),
                 QStringLiteral("ANALYZE TABLE `dw`.`orders` COMPUTE STATISTICS;"));
        QCOMPARE(buildLegacyCnDbaCompactionPreview(DatabaseKind::ArgoDb, QStringLiteral("dw.orders"), QStringLiteral("dt='2026-01-01'"), true),
                 QStringLiteral("ALTER TABLE `dw`.`orders` PARTITION (dt='2026-01-01') COMPACT 'major';"));
        QCOMPARE(buildLegacyCnDbaPartitionCleanupPreview(DatabaseKind::Inceptor, QStringLiteral("dw.orders"), QStringLiteral("dt='2025-01-01'")),
                 QStringLiteral("ALTER TABLE `dw`.`orders` DROP IF EXISTS PARTITION (dt='2025-01-01');"));

        bool rejectedInjection = false;
        try {
            (void)buildLegacyCnDbaCompactionPreview(DatabaseKind::Inceptor, QStringLiteral("dw.orders"), QStringLiteral("dt='1'; DROP TABLE x"));
        } catch (const std::runtime_error &) {
            rejectedInjection = true;
        }
        QVERIFY(rejectedInjection);
    }

    void sessionsLocksAndKillPreviews() {
        QVERIFY(buildLegacyCnDbaSessionsSql(DatabaseKind::Oscar, QStringLiteral("SYS"))
                    .contains(QStringLiteral("V$SESSION")));
        QVERIFY(buildLegacyCnDbaSessionsSql(DatabaseKind::XuguDb).contains(QStringLiteral("SYS_SESSIONS")));
        QVERIFY(buildLegacyCnDbaSessionsSql(DatabaseKind::Informix, QStringLiteral("app"))
                    .contains(QStringLiteral("sysmaster:syssessions")));
        QCOMPARE(buildLegacyCnDbaSessionsSql(DatabaseKind::ArgoDb), QStringLiteral("SHOW PROCESSLIST;"));

        QVERIFY(buildLegacyCnDbaLockWaitsSql(DatabaseKind::Oscar).contains(QStringLiteral("V$LOCK")));
        QVERIFY(buildLegacyCnDbaLockWaitsSql(DatabaseKind::Informix).contains(QStringLiteral("sysmaster:syslocks")));
        QCOMPARE(buildLegacyCnDbaLockWaitsSql(DatabaseKind::Inceptor), QStringLiteral("SHOW LOCKS;"));

        QCOMPARE(buildLegacyCnDbaKillSessionPreview(DatabaseKind::Oscar, QStringLiteral("42"), QStringLiteral("108")),
                 QStringLiteral("ALTER SYSTEM KILL SESSION '42,108';"));
        QCOMPARE(buildLegacyCnDbaKillSessionPreview(DatabaseKind::XuguDb, QStringLiteral("99")),
                 QStringLiteral("KILL SESSION 99;"));
        QVERIFY(buildLegacyCnDbaKillSessionPreview(DatabaseKind::Informix, QStringLiteral("77"))
                    .contains(QStringLiteral("onmode -z 77")));
        QVERIFY(buildLegacyCnDbaKillSessionPreview(DatabaseKind::Inceptor, QStringLiteral("query_2026_001"))
                    .contains(QStringLiteral("KILL QUERY 'query_2026_001';")));

        bool rejectedNonDigit = false;
        try {
            (void)buildLegacyCnDbaKillSessionPreview(DatabaseKind::Oscar, QStringLiteral("42;DROP"));
        } catch (const std::runtime_error &) {
            rejectedNonDigit = true;
        }
        QVERIFY(rejectedNonDigit);
    }

    void secretRedactionAndBackupWizards() {
        const QString dirty = QStringLiteral(
            "beeline -u jdbc:hive2://h:10000/d;password=SuperSec1 -p MyPass2 -P UpperPass3 "
            "--token Tok4 --secret Sec5 IDENTIFIED BY 'DbPass6' Authorization: Bearer Br7 app-prod");
        const QString clean = redactLegacyCnDbaSecrets(dirty);
        for (const QString &leak : QStringList{
                 QStringLiteral("SuperSec1"), QStringLiteral("MyPass2"), QStringLiteral("UpperPass3"),
                 QStringLiteral("Tok4"), QStringLiteral("Sec5"), QStringLiteral("DbPass6"), QStringLiteral("Br7")}) {
            QVERIFY2(!clean.contains(leak), qPrintable(QStringLiteral("Leak remained: ") + leak));
        }
        QVERIFY(clean.contains(QStringLiteral("app-prod")));

        const QString placeholders = QStringLiteral(
            "beeline -p <PASSWORD> --token <TOKEN> api_key=<API_KEY> secret=<REDACTED>");
        QCOMPARE(redactLegacyCnDbaSecrets(placeholders), placeholders);

        LegacyCnDbaBackupOptions bak;
        bak.host = QStringLiteral("10.1.2.3");
        bak.port = 2003;
        bak.user = QStringLiteral("sysdba");
        bak.database = QStringLiteral("OSRDB");
        bak.targetPath = QStringLiteral("/bak/osrdb.dmp");
        bak.extraArgs = QStringLiteral("password=NeverLeakMe");

        const QString oscarBak = buildLegacyCnDbaBackupCliPreview(DatabaseKind::Oscar, bak);
        QVERIFY(oscarBak.contains(QStringLiteral("osql")));
        QVERIFY(oscarBak.contains(QStringLiteral("exp ")));
        QVERIFY(oscarBak.contains(QStringLiteral("CHECKPOINT;")));
        QVERIFY(!oscarBak.contains(QStringLiteral("NeverLeakMe")));

        const QString xuguBak = buildLegacyCnDbaBackupCliPreview(DatabaseKind::XuguDb, bak);
        QVERIFY(xuguBak.contains(QStringLiteral("BACKUP DATABASE")));
        QVERIFY(!xuguBak.contains(QStringLiteral("NeverLeakMe")));

        const QString ifxBak = buildLegacyCnDbaBackupCliPreview(DatabaseKind::Informix, bak);
        QVERIFY(ifxBak.contains(QStringLiteral("ontape -s -L 0")));
        QVERIFY(ifxBak.contains(QStringLiteral("onbar -b -L 0")));
        QVERIFY(ifxBak.contains(QStringLiteral("dbexport")));

        const QString inceptorBak = buildLegacyCnDbaBackupCliPreview(DatabaseKind::Inceptor, bak);
        QVERIFY(inceptorBak.contains(QStringLiteral("beeline")));
        QVERIFY(inceptorBak.contains(QStringLiteral("<PASSWORD>")));
        QVERIFY(!inceptorBak.contains(QStringLiteral("NeverLeakMe")));

        QCOMPARE(buildLegacyCnDbaMaintenanceSql(DatabaseKind::Oscar, QStringLiteral("checkpoint")),
                 QStringLiteral("CHECKPOINT;"));
        QVERIFY(buildLegacyCnDbaMaintenanceSql(DatabaseKind::Informix, QStringLiteral("show_logs"))
                    .contains(QStringLiteral("sysmaster:syslogs")));
    }

    void parsersBoundAndRedactResults() {
        QueryResult storageRes;
        storageRes.columns = QStringList{QStringLiteral("name"), QStringLiteral("is_temp"), QStringLiteral("total_pages"), QStringLiteral("free_pages"), QStringLiteral("is_mirrored")};
        storageRes.rows.append(QVector<QVariant>{QStringLiteral("datadbs1"), 0, 1000, 250, 1});
        const auto storage = parseLegacyCnDbaStorageUsage(storageRes);
        QCOMPARE(int(storage.size()), 1);
        QCOMPARE(storage.at(0).name, QStringLiteral("datadbs1"));
        QVERIFY(qAbs(storage.at(0).usagePct - 75.0) < 0.01);

        QueryResult sessRes;
        sessRes.columns = QStringList{QStringLiteral("SID"), QStringLiteral("SERIAL#"), QStringLiteral("USERNAME"), QStringLiteral("STATUS"), QStringLiteral("SQL_TEXT")};
        sessRes.rows.append(QVector<QVariant>{12, 345, QStringLiteral("SYSDBA"), QStringLiteral("ACTIVE"), QStringLiteral("ALTER USER bob IDENTIFIED BY 'RawSecret'")});
        const auto sessions = parseLegacyCnDbaSessions(sessRes);
        QCOMPARE(int(sessions.size()), 1);
        QVERIFY(!sessions.at(0).sqlText.contains(QStringLiteral("RawSecret")));

        QueryResult compRes;
        compRes.columns = QStringList{QStringLiteral("compactionid"), QStringLiteral("dbname"), QStringLiteral("tabname"), QStringLiteral("type"), QStringLiteral("state")};
        compRes.rows.append(QVector<QVariant>{QStringLiteral("7"), QStringLiteral("dw"), QStringLiteral("orders"), QStringLiteral("MAJOR"), QStringLiteral("working")});
        const auto comps = parseLegacyCnDbaCompactions(compRes);
        QCOMPARE(int(comps.size()), 1);
        QCOMPARE(comps.at(0).compactionId, QStringLiteral("7"));
    }

    void dialogUiSmokeAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Inceptor-Prod");
        profile.driver = DatabaseKind::Inceptor;
        profile.host = QStringLiteral("10.10.1.5");
        profile.port = 10000;
        profile.database = QStringLiteral("dw");
        profile.user = QStringLiteral("dba");

        QPointer<ui::LegacyCnToolsDialog> dlg = new ui::LegacyCnToolsDialog(profile);
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("legacyCnSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("legacyCnPages"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(sidebar->width() >= 212);
        QCOMPARE(pages->count(), 4);

        const auto buttons = dlg->findChildren<QPushButton *>();
        for (QPushButton *btn : buttons) {
            const QString txt = btn->text();
            QVERIFY2(!txt.endsWith(QStringLiteral("…")) && !txt.endsWith(QStringLiteral("...")),
                     qPrintable(QStringLiteral("Button has trailing ellipsis: ") + txt));
        }

        dlg->switchToPage(1);
        QCOMPARE(dlg->currentPageIndex(), 1);
        dlg->setStorageFormValues(QStringLiteral("USERS"), QStringLiteral("/data/u2.dbf"), 128,
                                  QStringLiteral("dw.orders"), QStringLiteral("dt='2026-01-01'"));
        if (auto *compactBtn = dlg->findChild<QPushButton *>(QStringLiteral("legacyCnPreviewCompactBtn")))
            compactBtn->click();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("COMPACT 'major'")));

        dlg->switchToPage(3);
        dlg->setBackupFormValues(QStringLiteral("/hdfs/export"), QStringLiteral("dw.orders"),
                                 QStringLiteral("--password TopSecretVal"), true);
        if (auto *bakBtn = dlg->findChild<QPushButton *>(QStringLiteral("legacyCnPreviewBackupBtn")))
            bakBtn->click();
        QVERIFY(dlg->consoleText().contains(QStringLiteral("beeline")));
        QVERIFY(!dlg->consoleText().contains(QStringLiteral("TopSecretVal")));

        for (const QString &themeId : QStringList{
                 QStringLiteral("light"), QStringLiteral("dark"),
                 QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            quesail::setCurrentThemeId(themeId);
            ui::applyTheme(dlg.data());
            dlg->refreshThemeStyles();
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QApplication::processEvents();
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(LegacyCnDbaTest)
#include "legacy_cn_dba_test.moc"
