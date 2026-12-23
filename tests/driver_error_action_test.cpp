// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "chrome_buttons.hpp"
#include "driver_error_action.hpp"
#include "driver_manager_pane.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPushButton>
#include <QTest>
#include <QTableView>

using quesail::DatabaseKind;
using quesail::ui::DatabaseErrorAction;
using quesail::ui::DatabaseErrorDialog;
using quesail::ui::detectMissingDriverError;

class DriverErrorActionTest final : public QObject {
    Q_OBJECT

private slots:
    void detectsMissingDriversAndJavaRuntime() {
        const auto oracle = detectMissingDriverError(
            QStringLiteral("未找到 Oracle JDBC 驱动（ojdbc11）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR / 切换本地 OCI 模式。"));
        QVERIFY(oracle.has_value());
        QVERIFY(!oracle->javaRuntime);
        QCOMPARE(oracle->driver, DatabaseKind::Oracle);
        QVERIFY(oracle->buttonLabel.contains(QStringLiteral("Oracle")));

        const auto sqlServer = detectMissingDriverError(
            QStringLiteral("未找到 SQL Server JDBC 驱动（mssql-jdbc）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR / 切换本地 ODBC 模式。"));
        QVERIFY(sqlServer.has_value());
        QCOMPARE(sqlServer->driver, DatabaseKind::SQLServer);

        const auto oceanBase = detectMissingDriverError(
            QStringLiteral("未找到 OceanBase JDBC 驱动（oceanbase-client）。请在「工具 → 驱动与运行时」下载安装，或在连接高级设置中选择自定义 JAR。"));
        QVERIFY(oceanBase.has_value());
        QCOMPARE(oceanBase->driver, DatabaseKind::OceanBaseOracle);

        const auto firebird = detectMissingDriverError(
            QStringLiteral("未找到 Firebird JDBC 驱动（jaybird）。请在「工具 → 驱动与运行时」下载安装。"));
        QVERIFY(firebird.has_value());
        QCOMPARE(firebird->driver, DatabaseKind::Firebird);

        const auto ignite = detectMissingDriverError(
            QStringLiteral("未找到 Apache Ignite 3 JDBC 驱动。请在「工具 → 驱动与运行时」下载安装。"));
        QVERIFY(ignite.has_value());
        QCOMPARE(ignite->driver, DatabaseKind::Ignite3);

        const auto iotdb = detectMissingDriverError(
            QStringLiteral("未找到 Apache IoTDB JDBC 驱动。请在「工具 → 驱动与运行时」下载安装。"));
        QVERIFY(iotdb.has_value());
        QCOMPARE(iotdb->driver, DatabaseKind::IoTDb);

        const auto h2 = detectMissingDriverError(
            QStringLiteral("请先在驱动管理中下载或导入 H2 JDBC 驱动。"));
        QVERIFY(h2.has_value());
        QCOMPARE(h2->driver, DatabaseKind::H2);

        const auto hsqldb = detectMissingDriverError(
            QStringLiteral("请先在驱动管理中下载或导入 HSQLDB JDBC 驱动。"));
        QVERIFY(hsqldb.has_value());
        QCOMPARE(hsqldb->driver, DatabaseKind::HsqlDb);

        const auto derby = detectMissingDriverError(
            QStringLiteral("请先在驱动管理中下载或导入 Apache Derby JDBC 驱动。"));
        QVERIFY(derby.has_value());
        QCOMPARE(derby->driver, DatabaseKind::Derby);

        const auto pg = detectMissingDriverError(
            QStringLiteral("请先在驱动管理中下载或导入 PostgreSQL JDBC 驱动。"));
        QVERIFY(pg.has_value());
        QCOMPARE(pg->driver, DatabaseKind::PostgreSQL);

        const auto redis = detectMissingDriverError(
            QStringLiteral("请在「工具 → 驱动与运行时」安装 Redis 原生驱动"));
        QVERIFY(redis.has_value());
        QCOMPARE(redis->driver, DatabaseKind::Redis);

        const auto java = detectMissingDriverError(
            QStringLiteral("请在「工具 → 驱动与运行时」选择并保存可用的 Java 运行时"));
        QVERIFY(java.has_value());
        QVERIFY(java->javaRuntime);

        const auto generic = detectMissingDriverError(
            QStringLiteral("此数据库未配置 JDBC 驱动"), DatabaseKind::ClickHouse);
        QVERIFY(generic.has_value());
        QCOMPARE(generic->driver, DatabaseKind::ClickHouse);

        // Negative cases: normal SQL errors must NOT trigger the missing-driver button.
        QVERIFY(!detectMissingDriverError(QStringLiteral("ORA-00942: table or view does not exist"), DatabaseKind::Oracle).has_value());
        QVERIFY(!detectMissingDriverError(QStringLiteral("ERROR: relation \"oracle_orders\" does not exist"), DatabaseKind::PostgreSQL).has_value());
        QVERIFY(!detectMissingDriverError(QStringLiteral("")).has_value());
    }

    void errorDialogActionButtonTriggersAndResets() {
        QWidget host;
        quesail::ui::applyTheme(&host);
        DatabaseErrorDialog dialog(&host);

        bool triggered = false;
        DatabaseErrorAction action;
        action.label = QStringLiteral("前往下载 Oracle 驱动");
        action.subtitle = QStringLiteral("检测到缺少 Oracle 驱动，可点击下方按钮前往下载安装或导入本地 JAR。");
        action.primary = true;
        action.trigger = [&triggered] { triggered = true; };

        dialog.setError(QStringLiteral("SQL 执行失败"),
                        QStringLiteral("未找到 Oracle JDBC 驱动（ojdbc11）。"),
                        {},
                        std::move(action));
        dialog.show();
        QApplication::processEvents();

        auto *actionBtn = dialog.findChild<QPushButton *>(QStringLiteral("databaseErrorActionButton"));
        QVERIFY(actionBtn && actionBtn->isVisible());
        QCOMPARE(actionBtn->text(), QStringLiteral("前往下载 Oracle 驱动"));
        QVERIFY(actionBtn->property("primary").toBool());

        actionBtn->click();
        QApplication::processEvents();
        QVERIFY(triggered);
        QVERIFY(!dialog.isVisible());

        // Re-opening without an action hides the button and restores OK primary state.
        dialog.setError(QStringLiteral("SQL 执行失败"), QStringLiteral("普通 SQL 语法错误"));
        dialog.show();
        QApplication::processEvents();
        QVERIFY(!actionBtn->isVisible());
    }

    void driverManagerOpenForConnectionFiltersWithoutResumeCallback() {
        QWidget host;
        host.resize(1100, 720);
        quesail::ui::applyTheme(&host);
        DriverManagerPane pane(&host);
        pane.show();
        QApplication::processEvents();

        pane.openForConnection(DatabaseKind::Oracle, {}, false);
        QApplication::processEvents();

        auto *nav = pane.findChild<QListWidget *>();
        QVERIFY(nav);
        QCOMPARE(nav->currentRow(), 1); // Page::Jdbc

        bool returnVisible = false;
        for (auto *btn : pane.findChildren<QPushButton *>()) {
            if (btn->text().contains(QStringLiteral("返回连接")))
                returnVisible = returnVisible || btn->isVisible();
        }
        QVERIFY(!returnVisible);

        auto *grid = pane.findChild<QTableView *>();
        QVERIFY(grid && grid->model() && grid->model()->rowCount() >= 1);
        const QModelIndex cur = grid->currentIndex();
        QVERIFY(cur.isValid());
        QCOMPARE(cur.siblingAtColumn(0).data(Qt::UserRole).toInt(), int(DatabaseKind::Oracle));
    }
};

QTEST_MAIN(DriverErrorActionTest)
#include "driver_error_action_test.moc"
