// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "oceanbase_tools_dialog.hpp"
#include "quesail/oceanbase_dba.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class OceanBaseDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void modeQualificationAndTenantSqlBuilders() {
        QCOMPARE(oceanBaseModeFor(DatabaseKind::OceanBase), OceanBaseMode::MySql);
        QCOMPARE(oceanBaseModeFor(DatabaseKind::OceanBaseOracle), OceanBaseMode::Oracle);
        QCOMPARE(oceanBaseViewPrefix(OceanBaseMode::MySql), QStringLiteral("oceanbase"));
        QCOMPARE(oceanBaseViewPrefix(OceanBaseMode::Oracle), QStringLiteral("SYS"));

        QCOMPARE(qualifyOceanBaseView(QStringLiteral("DBA_OB_TENANTS"), OceanBaseMode::MySql),
                 QStringLiteral("oceanbase.DBA_OB_TENANTS"));
        QCOMPARE(qualifyOceanBaseView(QStringLiteral("DBA_OB_TENANTS"), OceanBaseMode::Oracle),
                 QStringLiteral("SYS.DBA_OB_TENANTS"));
        QVERIFY_EXCEPTION_THROWN(qualifyOceanBaseView(QStringLiteral("BAD;DROP"), OceanBaseMode::MySql),
                                 std::runtime_error);

        QVERIFY(buildOceanBaseTenantsSql(OceanBaseMode::MySql)
                    .contains(QStringLiteral("FROM oceanbase.DBA_OB_TENANTS")));
        QVERIFY(buildOceanBaseTenantsSql(OceanBaseMode::Oracle)
                    .contains(QStringLiteral("FROM SYS.DBA_OB_TENANTS")));
        QVERIFY(buildOceanBaseResourcePoolsSql(OceanBaseMode::MySql)
                    .contains(QStringLiteral("FROM oceanbase.DBA_OB_RESOURCE_POOLS")));
        QVERIFY(buildOceanBaseResourcePoolsSql(OceanBaseMode::Oracle)
                    .contains(QStringLiteral("FROM SYS.DBA_OB_RESOURCE_POOLS")));
        QVERIFY(buildOceanBaseUnitConfigsSql(OceanBaseMode::MySql)
                    .contains(QStringLiteral("FROM oceanbase.DBA_OB_UNIT_CONFIGS")));
        QVERIFY(buildOceanBaseUnitConfigsSql(OceanBaseMode::Oracle)
                    .contains(QStringLiteral("FROM SYS.DBA_OB_UNIT_CONFIGS")));
        QVERIFY(buildOceanBaseUnitsSql(OceanBaseMode::MySql)
                    .contains(QStringLiteral("FROM oceanbase.DBA_OB_UNITS")));
        QVERIFY(buildOceanBaseUnitsSql(OceanBaseMode::Oracle)
                    .contains(QStringLiteral("FROM SYS.DBA_OB_UNITS")));
    }

    void compactionAndFreezeSqlBuildersAndValidation() {
        QVERIFY(buildOceanBaseMajorCompactionSql(OceanBaseMode::MySql)
                    .contains(QStringLiteral("FROM oceanbase.DBA_OB_MAJOR_COMPACTION")));
        QVERIFY(buildOceanBaseMajorCompactionSql(OceanBaseMode::Oracle)
                    .contains(QStringLiteral("FROM SYS.DBA_OB_MAJOR_COMPACTION")));

        const QString progMySql = buildOceanBaseCompactionProgressSql(
            OceanBaseMode::MySql, QStringLiteral("1002"), 50);
        QVERIFY(progMySql.contains(QStringLiteral("FROM oceanbase.GV$OB_TABLET_COMPACTION_PROGRESS")));
        QVERIFY(progMySql.contains(QStringLiteral("WHERE TENANT_ID = 1002")));
        QVERIFY(progMySql.contains(QStringLiteral("LIMIT 50")));

        const QString progOracle = buildOceanBaseCompactionProgressSql(
            OceanBaseMode::Oracle, QStringLiteral("1004"), 25);
        QVERIFY(progOracle.contains(QStringLiteral("FROM SYS.GV$OB_TABLET_COMPACTION_PROGRESS")));
        QVERIFY(progOracle.contains(QStringLiteral("WHERE TENANT_ID = 1004")));
        QVERIFY(progOracle.contains(QStringLiteral("WHERE ROWNUM <= 25")));

        QVERIFY_EXCEPTION_THROWN(
            buildOceanBaseCompactionProgressSql(OceanBaseMode::MySql, QStringLiteral("1002 OR 1=1")),
            std::runtime_error);

        QCOMPARE(buildOceanBaseFreezeSql(OceanBaseFreezeAction::MajorFreeze),
                 QStringLiteral("ALTER SYSTEM MAJOR FREEZE"));
        QCOMPARE(buildOceanBaseFreezeSql(OceanBaseFreezeAction::MinorFreeze),
                 QStringLiteral("ALTER SYSTEM MINOR FREEZE"));
        QCOMPARE(buildOceanBaseFreezeSql(OceanBaseFreezeAction::ClearRootTables),
                 QStringLiteral("ALTER SYSTEM CLEAR ROOTTABLES"));
        QCOMPARE(buildOceanBaseFreezeSql(OceanBaseFreezeAction::MajorFreezeTenant, QStringLiteral("ob_app")),
                 QStringLiteral("ALTER SYSTEM MAJOR FREEZE TENANT = ob_app"));
        QCOMPARE(buildOceanBaseFreezeSql(OceanBaseFreezeAction::MinorFreezeTenant, QStringLiteral("ob_app")),
                 QStringLiteral("ALTER SYSTEM MINOR FREEZE TENANT = ob_app"));

        QVERIFY_EXCEPTION_THROWN(
            buildOceanBaseFreezeSql(OceanBaseFreezeAction::MajorFreezeTenant, QString()),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildOceanBaseFreezeSql(OceanBaseFreezeAction::MajorFreezeTenant, QStringLiteral("t1; DROP TENANT x")),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildOceanBaseFreezeSql(OceanBaseFreezeAction::MinorFreezeTenant, QStringLiteral("t1--bad")),
            std::runtime_error);
    }

    void locationsAndSqlAuditBuilders() {
        const QString locMySql = buildOceanBaseTableLocationsSql(
            OceanBaseMode::MySql, QStringLiteral("app_db"), QStringLiteral("orders"), 120);
        QVERIFY(locMySql.contains(QStringLiteral("FROM oceanbase.DBA_OB_TABLE_LOCATIONS")));
        QVERIFY(locMySql.contains(QStringLiteral("DATABASE_NAME = 'app_db'")));
        QVERIFY(locMySql.contains(QStringLiteral("TABLE_NAME = 'orders'")));
        QVERIFY(locMySql.contains(QStringLiteral("LIMIT 120")));

        const QString locOracle = buildOceanBaseTableLocationsSql(
            OceanBaseMode::Oracle, QStringLiteral("HR"), QStringLiteral("EMPLOYEES"), 80);
        QVERIFY(locOracle.contains(QStringLiteral("FROM SYS.DBA_OB_TABLE_LOCATIONS")));
        QVERIFY(locOracle.contains(QStringLiteral("DATABASE_NAME = 'HR'")));
        QVERIFY(locOracle.contains(QStringLiteral("TABLE_NAME = 'EMPLOYEES'")));
        QVERIFY(locOracle.contains(QStringLiteral("WHERE ROWNUM <= 80")));

        QVERIFY_EXCEPTION_THROWN(
            buildOceanBaseTableLocationsSql(OceanBaseMode::MySql, QStringLiteral("db'bad"), {}),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            buildOceanBaseTableLocationsSql(OceanBaseMode::Oracle, {}, QStringLiteral("tbl;DROP")),
            std::runtime_error);

        OceanBaseSqlAuditFilter filter;
        filter.limit = 30;
        filter.sortBy = QStringLiteral("queue");
        filter.minElapsedMs = 12.5;
        filter.excludeInnerSql = true;
        filter.onlyErrors = true;
        filter.userFilter = QStringLiteral("app_user");
        filter.dbFilter = QStringLiteral("sales");

        const QString auditMySql = buildOceanBaseSqlAuditSql(OceanBaseMode::MySql, filter);
        QVERIFY(auditMySql.contains(QStringLiteral("FROM oceanbase.GV$OB_SQL_AUDIT")));
        QVERIFY(auditMySql.contains(QStringLiteral("IS_INNER_SQL = 0")));
        QVERIFY(auditMySql.contains(QStringLiteral("RET_CODE != 0")));
        QVERIFY(auditMySql.contains(QStringLiteral("ELAPSED_TIME >= 12500")));
        QVERIFY(auditMySql.contains(QStringLiteral("USER_NAME = 'app_user'")));
        QVERIFY(auditMySql.contains(QStringLiteral("DB_NAME = 'sales'")));
        QVERIFY(auditMySql.contains(QStringLiteral("ORDER BY QUEUE_TIME DESC")));
        QVERIFY(auditMySql.contains(QStringLiteral("LIMIT 30")));

        const QString auditOracle = buildOceanBaseSqlAuditSql(OceanBaseMode::Oracle, filter);
        QVERIFY(auditOracle.contains(QStringLiteral("FROM SYS.GV$OB_SQL_AUDIT")));
        QVERIFY(auditOracle.contains(QStringLiteral("WHERE ROWNUM <= 30")));

        filter.userFilter = QStringLiteral("admin--bad");
        QVERIFY_EXCEPTION_THROWN(buildOceanBaseSqlAuditSql(OceanBaseMode::MySql, filter),
                                 std::runtime_error);

        const QString pcMySql = buildOceanBasePlanCacheStatSql(OceanBaseMode::MySql, 40, QStringLiteral("1002"));
        QVERIFY(pcMySql.contains(QStringLiteral("SELECT * FROM oceanbase.GV$OB_PLAN_CACHE_PLAN_STAT")));
        QVERIFY(pcMySql.contains(QStringLiteral("WHERE TENANT_ID = 1002")));
        QVERIFY(pcMySql.contains(QStringLiteral("LIMIT 40")));

        const QString pcOracle = buildOceanBasePlanCacheStatSql(OceanBaseMode::Oracle, 20);
        QVERIFY(pcOracle.contains(QStringLiteral("SELECT * FROM SYS.GV$OB_PLAN_CACHE_PLAN_STAT")));
        QVERIFY(pcOracle.contains(QStringLiteral("WHERE ROWNUM <= 20")));
    }

    void parsersAndLocationSummary() {
        QueryResult tenantRes;
        tenantRes.rows.append(QVector<QVariant>{
            1002, QStringLiteral("ob_mysql"), QStringLiteral("USER"), QStringLiteral("MYSQL"),
            QStringLiteral("NORMAL"), QStringLiteral("zone1,zone2"), QStringLiteral("FULL{1}@zone1, FULL{1}@zone2")
        });
        const auto tenants = parseOceanBaseTenants(tenantRes);
        QCOMPARE(int(tenants.size()), 1);
        QCOMPARE(tenants.at(0).tenantId, qint64(1002));
        QCOMPARE(tenants.at(0).tenantName, QStringLiteral("ob_mysql"));
        QCOMPARE(tenants.at(0).compatibilityMode, QStringLiteral("MYSQL"));

        QueryResult poolRes;
        poolRes.rows.append(QVector<QVariant>{
            1001, QStringLiteral("pool_app"), 1000, 1, QStringLiteral("zone1,zone2"), 1002, QStringLiteral("FULL")
        });
        const auto pools = parseOceanBaseResourcePools(poolRes);
        QCOMPARE(int(pools.size()), 1);
        QCOMPARE(pools.at(0).name, QStringLiteral("pool_app"));

        QueryResult cfgRes;
        cfgRes.rows.append(QVector<QVariant>{
            1000, QStringLiteral("unit_4c8g"), 4.0, 2.0, qint64(8) * 1024 * 1024 * 1024,
            qint64(24) * 1024 * 1024 * 1024, 10000, 5000
        });
        const auto cfgs = parseOceanBaseUnitConfigs(cfgRes);
        QCOMPARE(int(cfgs.size()), 1);
        QCOMPARE(cfgs.at(0).maxCpu, 4.0);
        QCOMPARE(cfgs.at(0).memorySizeBytes, qint64(8) * 1024 * 1024 * 1024);

        QueryResult unitRes;
        unitRes.rows.append(QVector<QVariant>{
            1003, 1001, QStringLiteral("zone1"), QStringLiteral("10.0.0.1"), 2882,
            QStringLiteral("ACTIVE"), QString(), QStringLiteral("NO")
        });
        const auto units = parseOceanBaseUnits(unitRes);
        QCOMPARE(int(units.size()), 1);
        QCOMPARE(units.at(0).svrIp, QStringLiteral("10.0.0.1"));
        QCOMPARE(units.at(0).svrPort, 2882);

        QueryResult compRes;
        compRes.rows.append(QVector<QVariant>{
            QStringLiteral("1700000000000"), QStringLiteral("1700000000000"),
            QStringLiteral("IDLE"), QStringLiteral("2026-12-01 02:00:00"),
            QStringLiteral("2026-12-01 02:05:12"), QStringLiteral("NO")
        });
        const auto comps = parseOceanBaseCompaction(compRes);
        QCOMPARE(int(comps.size()), 1);
        QCOMPARE(comps.at(0).status, QStringLiteral("IDLE"));

        QueryResult progRes;
        progRes.rows.append(QVector<QVariant>{
            QStringLiteral("10.0.0.1"), 2882, 1002, 1001, QStringLiteral("MAJOR_MERGE"),
            QStringLiteral("1700000000000"), QStringLiteral("COMPACTING"), 120, 15,
            QStringLiteral("87.5%"), QStringLiteral("2026-12-01 02:01:00")
        });
        const auto progs = parseOceanBaseCompactionProgress(progRes);
        QCOMPARE(int(progs.size()), 1);
        QCOMPARE(progs.at(0).totalTabletCount, qint64(120));
        QCOMPARE(progs.at(0).unfinishedTabletCount, qint64(15));

        QueryResult locRes;
        locRes.rows.append(QVector<QVariant>{
            QStringLiteral("app_db"), QStringLiteral("orders"), QStringLiteral("USER TABLE"),
            QStringLiteral("p0"), QStringLiteral("LEADER"), QStringLiteral("10.0.0.1"), 2882,
            QStringLiteral("zone1"), 1001, 1048576, 2097152
        });
        locRes.rows.append(QVector<QVariant>{
            QStringLiteral("app_db"), QStringLiteral("orders"), QStringLiteral("USER TABLE"),
            QStringLiteral("p0"), QStringLiteral("FOLLOWER"), QStringLiteral("10.0.0.2"), 2882,
            QStringLiteral("zone2"), 1001, 1048576, 2097152
        });
        const auto locs = parseOceanBaseTableLocations(locRes);
        QCOMPARE(int(locs.size()), 2);
        const auto sum = summarizeOceanBaseTableLocations(locs);
        QCOMPARE(sum.totalReplicas, 2);
        QCOMPARE(sum.leaderCount, 1);
        QCOMPARE(sum.followerCount, 1);
        QCOMPARE(sum.totalDataBytes, qint64(2097152));
        QCOMPARE(sum.leadersByZone.value(QStringLiteral("zone1")), 1);
        QCOMPARE(sum.leadersByServer.value(QStringLiteral("10.0.0.1:2882")), 1);

        QueryResult auditRes;
        auditRes.rows.append(QVector<QVariant>{
            1002, QStringLiteral("app"), QStringLiteral("sales"),
            QStringLiteral("SELECT * FROM orders"),
            15500.0, 12000.0, 2000.0, 1500.0,
            0, 42, 0, 0, QStringLiteral("YB420A00"), QStringLiteral("10.0.0.1"), 2882
        });
        const auto audits = parseOceanBaseSqlAudit(auditRes);
        QCOMPARE(int(audits.size()), 1);
        QCOMPARE(audits.at(0).elapsedMs, 15.5);
        QCOMPARE(audits.at(0).executeMs, 12.0);
        QCOMPARE(audits.at(0).queueMs, 2.0);
        QCOMPARE(audits.at(0).getPlanMs, 1.5);
        QCOMPARE(audits.at(0).returnRows, qint64(42));
        QVERIFY(!audits.at(0).isInnerSql);
    }

    void dialogBothModesPageSwitchPreviewsAndThemes() {
        const QVector<DatabaseKind> kinds = QVector<DatabaseKind>{
            DatabaseKind::OceanBase,
            DatabaseKind::OceanBaseOracle
        };
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        for (int k = 0; k < int(kinds.size()); ++k) {
            const DatabaseKind kind = kinds.at(k);
            ConnectionProfile profile;
            profile.name = kind == DatabaseKind::OceanBaseOracle
                               ? QStringLiteral("Test OB Oracle")
                               : QStringLiteral("Test OB MySQL");
            profile.driver = kind;
            profile.host = QStringLiteral("127.0.0.1");
            profile.port = 2881;
            profile.database = QStringLiteral("test");
            profile.user = QStringLiteral("root@sys");

            auto *dlg = new ui::OceanBaseToolsDialog(profile);
            dlg->show();
            QCoreApplication::processEvents();

            auto *modeBadge = dlg->findChild<QLabel *>(QStringLiteral("oceanbaseModeBadge"));
            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("oceanbaseSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("oceanbasePages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("oceanbaseConsole"));
            QVERIFY(modeBadge != nullptr);
            QVERIFY(sidebar != nullptr);
            QVERIFY(pages != nullptr);
            QVERIFY(console != nullptr);
            QCOMPARE(sidebar->count(), 4);
            QCOMPARE(pages->count(), 4);

            if (kind == DatabaseKind::OceanBaseOracle) {
                QVERIFY(modeBadge->text().contains(QStringLiteral("Oracle")));
            } else {
                QVERIFY(modeBadge->text().contains(QStringLiteral("MySQL")));
            }

            for (int i = 0; i < 4; ++i) {
                sidebar->setCurrentRow(i);
                QCoreApplication::processEvents();
                QCOMPARE(pages->currentIndex(), i);
            }

            // Freeze SQL preview button
            sidebar->setCurrentRow(1);
            auto *tenantInput = dlg->findChild<QLineEdit *>(QStringLiteral("oceanbaseFreezeTenantInput"));
            auto *previewFreezeBtn = dlg->findChild<QPushButton *>(QStringLiteral("oceanbasePreviewFreezeBtn"));
            QVERIFY(tenantInput != nullptr);
            QVERIFY(previewFreezeBtn != nullptr);
            tenantInput->setText(QStringLiteral("ob_biz"));
            previewFreezeBtn->click();
            QCoreApplication::processEvents();
            QVERIFY(console->toPlainText().contains(QStringLiteral("ALTER SYSTEM MAJOR FREEZE TENANT = ob_biz")));

            // Table locations preview verifies oceanbase.* vs SYS.* qualification
            sidebar->setCurrentRow(2);
            auto *locPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("oceanbaseLocPreviewBtn"));
            QVERIFY(locPreviewBtn != nullptr);
            locPreviewBtn->click();
            QCoreApplication::processEvents();
            const QString expectedView = kind == DatabaseKind::OceanBaseOracle
                                             ? QStringLiteral("SYS.DBA_OB_TABLE_LOCATIONS")
                                             : QStringLiteral("oceanbase.DBA_OB_TABLE_LOCATIONS");
            QVERIFY(console->toPlainText().contains(expectedView));

            // Plan cache preview button
            sidebar->setCurrentRow(3);
            auto *pcBtn = dlg->findChild<QPushButton *>(QStringLiteral("oceanbaseAuditPlanCacheBtn"));
            QVERIFY(pcBtn != nullptr);
            pcBtn->click();
            QCoreApplication::processEvents();
            const QString expectedPc = kind == DatabaseKind::OceanBaseOracle
                                           ? QStringLiteral("SYS.GV$OB_PLAN_CACHE_PLAN_STAT")
                                           : QStringLiteral("oceanbase.GV$OB_PLAN_CACHE_PLAN_STAT");
            QVERIFY(console->toPlainText().contains(expectedPc));

            for (int t = 0; t < int(themes.size()); ++t) {
                ui::setCurrentThemeId(themes.at(t));
                ui::applyTheme(dlg);
                ui::notifyThemeRefreshes();
                QCoreApplication::processEvents();
            }

            dlg->close();
            QCoreApplication::processEvents();
        }
        ui::setCurrentThemeId(QStringLiteral("light"));
    }
};

QTEST_MAIN(OceanBaseDbaTest)
#include "oceanbase_dba_test.moc"
