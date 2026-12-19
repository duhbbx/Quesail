#include "env_watermark_overlay.hpp"
#include "main_window.hpp"
#include "memory_monitor_dialog.hpp"
#include "query_pane.hpp"
#include "source_pane.hpp"
#include "table_pane.hpp"
#include "theme_style.hpp"
#include "quesail/memory_diagnostics.hpp"

#include <QApplication>
#include <QCoreApplication>
#include <QEvent>
#include <QLabel>
#include <QPointer>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QVBoxLayout>

namespace {

class NativeChildWinIdWatch final : public QObject {
public:
    explicit NativeChildWinIdWatch(QWidget *root, QObject *parent = nullptr)
        : QObject(parent), root_(root) {
        qApp->installEventFilter(this);
    }
    ~NativeChildWinIdWatch() override {
        if (qApp)
            qApp->removeEventFilter(this);
    }

    QStringList violations;

protected:
    bool eventFilter(QObject *watched, QEvent *event) override {
        if (event && event->type() == QEvent::WinIdChange) {
            if (auto *w = qobject_cast<QWidget *>(watched);
                w && root_ && root_->isAncestorOf(w) && !w->isWindow()) {
                violations.append(
                    QStringLiteral("WinIdChange on %1 (%2)")
                        .arg(QString::fromLatin1(w->metaObject()->className()), w->objectName()));
            }
        }
        return false;
    }

private:
    QPointer<QWidget> root_;
};

void assertNoNativeChildWidgets(QWidget *root, const char *label) {
    QVERIFY(root != nullptr);
    const auto children = root->findChildren<QWidget *>();
    QStringList bad;
    for (QWidget *w : children) {
        if (!w || w->isWindow())
            continue;
        const bool allowTranslucent = w->objectName() == QLatin1String("sqlSignaturePopup");
        if (w->testAttribute(Qt::WA_NativeWindow) || w->internalWinId() != 0 ||
            (!allowTranslucent && w->testAttribute(Qt::WA_TranslucentBackground))) {
            bad.append(
                QStringLiteral("%1 (%2) [native=%3 winId=%4 translucent=%5]")
                    .arg(QString::fromLatin1(w->metaObject()->className()), w->objectName())
                    .arg(w->testAttribute(Qt::WA_NativeWindow))
                    .arg(w->internalWinId() != 0)
                    .arg(w->testAttribute(Qt::WA_TranslucentBackground)));
        }
    }
    QVERIFY2(bad.isEmpty(),
             qPrintable(QStringLiteral("%1 has unexpected native/translucent child widgets: %2")
                            .arg(QString::fromLatin1(label), bad.join(QStringLiteral(", ")))));
}

} // namespace

class MemoryDiagnosticsTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() {
        QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    }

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

    void envWatermarkOverlayStaysNonNative() {
        QWidget host;
        host.resize(640, 400);
        NativeChildWinIdWatch watch(&host);
        auto *overlay = new quesail::ui::EnvWatermarkOverlay(&host);
        overlay->configure(quesail::ConnectionEnvironment::Production,
                           QStringLiteral("prod-demo"),
                           QStringLiteral("reader"));
        quesail::ui::applyTheme(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        overlay->repaint();
        QVERIFY(overlay->testAttribute(Qt::WA_NoSystemBackground));
        QVERIFY(!overlay->testAttribute(Qt::WA_TranslucentBackground));
        assertNoNativeChildWidgets(&host, "EnvWatermarkOverlay");
        QVERIFY2(watch.violations.isEmpty(), qPrintable(watch.violations.join(QStringLiteral(", "))));
    }

    void queryPaneCreatesNoNativeChildWindows() {
        QWidget host;
        host.resize(1100, 760);
        NativeChildWinIdWatch watch(&host);
        auto *layout = new QVBoxLayout(&host);
        layout->setContentsMargins(0, 0, 0, 0);
        QVector<quesail::ConnectionProfile> profiles;
        auto *pane = new QueryPane(profiles, quesail::WorkspaceTabKind::Query, &host);
        layout->addWidget(pane);
        quesail::ui::applyTheme(&host);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));
        assertNoNativeChildWidgets(&host, "QueryPane");
        QVERIFY2(watch.violations.isEmpty(), qPrintable(watch.violations.join(QStringLiteral(", "))));
    }

    void corePanesCreateNoNativeChildWindows() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("mem-test-sqlite");
        profile.name = QStringLiteral("SQLite Test");
        profile.driver = quesail::DatabaseKind::SQLite;

        {
            quesail::CatalogNode tableNode;
            tableNode.kind = QStringLiteral("table");
            tableNode.object = QStringLiteral("users");
            QWidget host;
            host.resize(1000, 680);
            NativeChildWinIdWatch watch(&host);
            auto *layout = new QVBoxLayout(&host);
            layout->setContentsMargins(0, 0, 0, 0);
            auto *pane = new TablePane(profile, tableNode, true, &host);
            layout->addWidget(pane);
            quesail::ui::applyTheme(&host);
            host.show();
            QVERIFY(QTest::qWaitForWindowExposed(&host));
            assertNoNativeChildWidgets(&host, "TablePane");
            QVERIFY2(watch.violations.isEmpty(), qPrintable(watch.violations.join(QStringLiteral(", "))));
        }

        {
            quesail::CatalogNode viewNode;
            viewNode.kind = QStringLiteral("view");
            viewNode.object = QStringLiteral("active_users");
            QWidget host;
            host.resize(1000, 680);
            NativeChildWinIdWatch watch(&host);
            auto *layout = new QVBoxLayout(&host);
            layout->setContentsMargins(0, 0, 0, 0);
            auto *pane = new SourcePane(profile, viewNode, true, &host);
            layout->addWidget(pane);
            quesail::ui::applyTheme(&host);
            host.show();
            QVERIFY(QTest::qWaitForWindowExposed(&host));
            assertNoNativeChildWidgets(&host, "SourcePane");
            QVERIFY2(watch.violations.isEmpty(), qPrintable(watch.violations.join(QStringLiteral(", "))));
        }

        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            MainWindow window(dir.path(), nullptr, nullptr, false, false);
            NativeChildWinIdWatch watch(&window);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));
            QTest::qWait(150);
            assertNoNativeChildWidgets(&window, "MainWindow");
            QVERIFY2(watch.violations.isEmpty(), qPrintable(watch.violations.join(QStringLiteral(", "))));
            window.close();
        }
    }
};

QTEST_MAIN(MemoryDiagnosticsTest)
#include "memory_diagnostics_test.moc"
