#include "memory_monitor_dialog.hpp"
#include "query_pane.hpp"
#include "theme_style.hpp"
#include "quesail/memory_diagnostics.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QLabel>
#include <QPointer>
#include <QTableWidget>
#include <QTest>
#include <QVBoxLayout>

class MemoryDiagnosticsTest final : public QObject {
    Q_OBJECT

private slots:
    void processMemoryMetricsArePopulated() {
        const auto info = quesail::readProcessMemory();
        QVERIFY(info.valid);
        QVERIFY(info.pid > 0);
        QCOMPARE(info.pid, QCoreApplication::applicationPid());
        QVERIFY(info.physicalBytes > 0);
        QVERIFY(info.iosurfaceBytes >= 0);
        QVERIFY(info.iosurfaceRegionCount >= 0);
        QVERIFY(info.heapFragmentationBytes >= 0);
    }

    void releaseUnusedProcessMemoryRunsCleanly() {
        quesail::ui::trimMacHiddenWindowResources();
        quesail::releaseUnusedProcessMemory();
        const auto info = quesail::readProcessMemory();
        QVERIFY(info.valid);
    }

    void memoryMonitorDialogRendersAndDeletesOnClose() {
        QPointer<MemoryMonitorDialog> dialog = new MemoryMonitorDialog(
            [] {
                WorkspaceMemorySnapshot snap;
                snap.openTabs = 2;
                snap.openConnections = 1;
                snap.totalTrackedBytes = 1024;
                snap.rows.push_back({QStringLiteral("测试缓存"), QStringLiteral("单元验证"), 1024, 1});
                return snap;
            },
            [] { return QStringLiteral("cleared"); },
            [] { return QStringLiteral("cleared-meta"); });
        quesail::ui::applyTheme(dialog);
        dialog->setAttribute(Qt::WA_DeleteOnClose);
        dialog->show();
        QVERIFY(QTest::qWaitForWindowExposed(dialog));
        dialog->refreshOverview();

        auto *summary = dialog->findChild<QLabel *>(QStringLiteral("quesailProcessMemoryLabel"));
        QVERIFY(summary != nullptr);
        QVERIFY(summary->text().contains(QString::number(QCoreApplication::applicationPid())));

        auto *table = dialog->findChild<QTableWidget *>(QStringLiteral("memoryBreakdownTable"));
        QVERIFY(table != nullptr);
        QVERIFY(table->rowCount() >= 1);

        dialog->close();
        QTRY_VERIFY_WITH_TIMEOUT(dialog.isNull(), 3000);
    }

    void queryPaneCreatesNoNativeChildWindows() {
        QWidget host;
        host.resize(1100, 760);
        auto *layout = new QVBoxLayout(&host);
        layout->setContentsMargins(0, 0, 0, 0);
        QVector<quesail::ConnectionProfile> profiles;
        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query, &host);
        layout->addWidget(pane);
        quesail::ui::applyTheme(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        const auto children = host.findChildren<QWidget *>();
        QStringList nativeChildren;
        for (QWidget *w : children) {
            if (!w || w->isWindow())
                continue;
            if (w->testAttribute(Qt::WA_NativeWindow) || w->internalWinId() != 0) {
                nativeChildren.append(
                    QStringLiteral("%1 (%2)").arg(QString::fromLatin1(w->metaObject()->className()),
                                                  w->objectName()));
            }
        }
        QVERIFY2(nativeChildren.isEmpty(),
                 qPrintable(QStringLiteral("Unexpected native child widgets: ") + nativeChildren.join(QStringLiteral(", "))));
    }
};

QTEST_MAIN(MemoryDiagnosticsTest)
#include "memory_diagnostics_test.moc"
