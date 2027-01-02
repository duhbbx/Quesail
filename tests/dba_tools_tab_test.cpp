#include "database_storage_pane.hpp"
#include "dba_health_report_pane.hpp"
#include "dba_live_monitor_pane.hpp"
#include "dba_tools_dialogs.hpp"
#include "dba_tools_host_pane.hpp"
#include "dba_tools_launcher.hpp"
#include "main_window.hpp"
#include "workspace_tabs.hpp"

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QDialog>
#include <QKeyEvent>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>

namespace {

quesail::ConnectionProfile makeMySqlProfile() {
    quesail::ConnectionProfile p;
    p.id = QStringLiteral("test_mysql_tab");
    p.name = QStringLiteral("Test MySQL");
    p.driver = quesail::DatabaseKind::MySQL;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 3306;
    p.user = QStringLiteral("root");
    p.database = QStringLiteral("app");
    return p;
}

bool hasActivePageObjectName(QDialog *dlg, const QString &expected) {
    if (!dlg)
        return false;
    for (QStackedWidget *sw : dlg->findChildren<QStackedWidget *>()) {
        if (sw->currentWidget() && sw->currentWidget()->objectName() == expected)
            return true;
    }
    for (QTabWidget *tw : dlg->findChildren<QTabWidget *>()) {
        if (tw->currentWidget() && tw->currentWidget()->objectName() == expected)
            return true;
    }
    return false;
}

int countTopLevelMysqlDialogs() {
    int count = 0;
    for (QWidget *w : QApplication::topLevelWidgets()) {
        if (w && w->isVisible() && dynamic_cast<quesail::ui::MysqlToolsDialog *>(w))
            ++count;
    }
    return count;
}

} // namespace

class DbaToolsTabTest final : public QObject {
    Q_OBJECT

private slots:
    void dbaToolsHostPaneEmbedsDialogAsNonTopLevelWidgetAndSwallowsEscape() {
        const quesail::ConnectionProfile profile = makeMySqlProfile();
        quesail::ui::DbaToolsHostPane pane(
            profile,
            QStringLiteral("mysql"),
            [profile](QWidget *p) { return new quesail::ui::MysqlToolsDialog(profile, p); });
        pane.resize(1024, 720);
        pane.show();
        QCoreApplication::processEvents();

        QDialog *embedded = pane.embeddedDialog();
        QVERIFY(embedded != nullptr);
        QVERIFY(!embedded->isWindow());
        QVERIFY(!embedded->testAttribute(Qt::WA_DeleteOnClose));
        QVERIFY(embedded->isVisible());

        // Redundant dialog-footer "关闭" buttons are hidden when embedded in a tab.
        for (QPushButton *btn : embedded->findChildren<QPushButton *>()) {
            const QString t = btn->text().trimmed();
            if (t == QStringLiteral("关闭"))
                QVERIFY2(btn->isHidden(), qPrintable(t));
        }

        // Pressing Escape must not hide or close the embedded dialog.
        QKeyEvent escPress(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
        QCoreApplication::sendEvent(embedded, &escPress);
        QCoreApplication::processEvents();
        QVERIFY(embedded->isVisible());

        QVERIFY(pane.selectPageByObjectName(QStringLiteral("clusterMonitorPage")));
        QVERIFY(hasActivePageObjectName(embedded, QStringLiteral("clusterMonitorPage")));

        QVERIFY(pane.selectPageByObjectName(QStringLiteral("clusterSqlBroadcastPage")));
        QVERIFY(hasActivePageObjectName(embedded, QStringLiteral("clusterSqlBroadcastPage")));
    }

    void mainWindowDbaToolsMenuOpensWorkspaceTabsInsteadOfPopups() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        MainWindow window(dir.path(), nullptr, nullptr, false, false);
        window.resize(1280, 820);
        auto *tabs = window.findChild<quesail::ui::WorkspaceTabs *>();
        QVERIFY(tabs != nullptr);

        const quesail::ConnectionProfile profile = makeMySqlProfile();
        QMenu menu(&window);
        quesail::ui::attachDbaToolsMenuActions(&menu, profile, &window);

        auto findAct = [&menu](const char *name) {
            return menu.findChild<QAction *>(QLatin1String(name));
        };

        const int baseCount = tabs->count();
        auto *mysqlAct = findAct("mysqlToolsAction");
        QVERIFY(mysqlAct != nullptr);
        mysqlAct->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(tabs->count(), baseCount + 1);
        auto *hostPane = qobject_cast<quesail::ui::DbaToolsHostPane *>(tabs->currentWidget());
        QVERIFY(hostPane != nullptr);
        QCOMPARE(countTopLevelMysqlDialogs(), 0);

        auto *clusterMonAct = findAct("clusterMonitorAction");
        QVERIFY(clusterMonAct != nullptr);
        clusterMonAct->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(tabs->count(), baseCount + 1);
        QCOMPARE(tabs->currentWidget(), static_cast<QWidget *>(hostPane));
        QVERIFY(hasActivePageObjectName(hostPane->embeddedDialog(), QStringLiteral("clusterMonitorPage")));
        QCOMPARE(countTopLevelMysqlDialogs(), 0);

        auto *broadcastAct = findAct("clusterBroadcastAction");
        QVERIFY(broadcastAct != nullptr);
        broadcastAct->trigger();
        QCoreApplication::processEvents();
        QCOMPARE(tabs->count(), baseCount + 1);
        QCOMPARE(tabs->currentWidget(), static_cast<QWidget *>(hostPane));
        QVERIFY(hasActivePageObjectName(hostPane->embeddedDialog(), QStringLiteral("clusterSqlBroadcastPage")));

        quesail::ui::openClusterMonitorForProfile(profile, &window);
        QCoreApplication::processEvents();
        QCOMPARE(tabs->count(), baseCount + 1);
        QVERIFY(hasActivePageObjectName(hostPane->embeddedDialog(), QStringLiteral("clusterMonitorPage")));
        QCOMPARE(countTopLevelMysqlDialogs(), 0);

        if (auto *liveAct = findAct("dbaLiveMonitorAction")) {
            liveAct->trigger();
            QCoreApplication::processEvents();
            QVERIFY(qobject_cast<quesail::ui::DbaLiveMonitorPane *>(tabs->currentWidget()) != nullptr);
        }
        if (auto *healthAct = findAct("dbaHealthReportAction")) {
            healthAct->trigger();
            QCoreApplication::processEvents();
            QVERIFY(qobject_cast<quesail::ui::DbaHealthReportPane *>(tabs->currentWidget()) != nullptr);
        }
        if (auto *storageAct = findAct("databaseStorageUsageAction")) {
            storageAct->trigger();
            QCoreApplication::processEvents();
            QVERIFY(qobject_cast<quesail::ui::DatabaseStoragePane *>(tabs->currentWidget()) != nullptr);
        }
    }
};

QTEST_MAIN(DbaToolsTabTest)
#include "dba_tools_tab_test.moc"
