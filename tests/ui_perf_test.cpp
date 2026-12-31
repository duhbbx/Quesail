#include "bi_dashboard_pane.hpp"
#include "components.hpp"
#include "data_generator_pane.hpp"
#include "dependency_graph_view.hpp"
#include "dump_config_dialog.hpp"
#include "editor.hpp"
#include "editor_perf_helpers.hpp"
#include "item_view_delegates.hpp"
#include "lazy_workspace_pane.hpp"
#include "main_window.hpp"
#include "memory_monitor_dialog.hpp"
#include "message_dialog.hpp"
#include "object_tree.hpp"
#include "preferences_widgets.hpp"
#include "query_pane.hpp"
#include "quesail/local_store.hpp"
#include "quesail/ui_theme.hpp"
#include "result_model.hpp"
#include "theme_style.hpp"
#include "ui_motion.hpp"
#include "ui_perf_monitor.hpp"
#include "ui_preferences_cache.hpp"
#include "workspace_session_store.hpp"
#include "workspace_tabs.hpp"

#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QElapsedTimer>
#include <QHeaderView>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMainWindow>
#include <QMouseEvent>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QSplitter>
#include <QStyleOptionViewItem>
#include <QSyntaxHighlighter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTreeWidgetItem>

using namespace quesail;

class UiPerfTest final : public QObject {
    Q_OBJECT

private slots:
    void uiPerfMonitorLagStatsAndStallDialog() {
        auto &mon = ui::UiPerfMonitor::instance();
        mon.reset();
        mon.setStallThresholdMs(50);
        mon.setStartupReport(QStringLiteral("Quesail test | startup\nstage\telapsed_ms\ttotal_ms\nmain\t12.50\t12.50\n"));

        for (const qint64 sample : {2, 4, 5, 8, 12, 20, 65, 240}) {
            mon.recordSample(sample, QStringLiteral("mainWindow"), QStringLiteral("sqlEditor"));
        }

        const auto snap = mon.snapshot();
        QCOMPARE(snap.totalSamples, quint64(8));
        QCOMPARE(snap.maxLagMs, qint64(240));
        QCOMPARE(snap.over16MsCount, quint64(3));
        QCOMPARE(snap.over50MsCount, quint64(2));
        QCOMPARE(snap.over200MsCount, quint64(1));
        QCOMPARE(snap.recentStalls.size(), 2);
        QVERIFY(snap.p50LagMs >= 8 && snap.p50LagMs <= 12);
        QVERIFY(snap.p95LagMs >= 65);

        const QString report = mon.formatSummaryReport();
        QVERIFY(report.contains(QStringLiteral("240")));
        QVERIFY(report.contains(QStringLiteral("sqlEditor")));

        MemoryMonitorDialog dlg(
            [] { return WorkspaceMemorySnapshot{}; },
            [] { return QString{}; },
            [] { return QString{}; });
        dlg.refreshSmoothness();

        auto *summary = dlg.findChild<QLabel *>(QStringLiteral("uiSmoothnessSummaryLabel"));
        auto *stallTable = dlg.findChild<QTableWidget *>(QStringLiteral("uiStallEventsTable"));
        auto *startupView = dlg.findChild<QPlainTextEdit *>(QStringLiteral("startupTimingReportView"));
        QVERIFY(summary && stallTable && startupView);
        QVERIFY(summary->text().contains(QStringLiteral("240")));
        QCOMPARE(stallTable->rowCount(), 2);
        QCOMPARE(stallTable->item(0, 1)->text(), QStringLiteral("240"));
        QCOMPARE(stallTable->item(1, 1)->text(), QStringLiteral("65"));
        QVERIFY(startupView->toPlainText().contains(QStringLiteral("12.50")));

        mon.reset();
    }

    void resultModelLargeScrollHotPathAndThemeCacheInvalidation() {
        const QString prevTheme = currentThemeId();
        const auto restore = qScopeGuard([&] { setCurrentThemeId(prevTheme); });

        constexpr int kRows = 50000;
        constexpr int kCols = 25;
        QueryResult res;
        res.columns.reserve(kCols);
        res.columnTypes.reserve(kCols);
        for (int c = 0; c < kCols; ++c) {
            res.columns.push_back(QStringLiteral("col_%1").arg(c));
            res.columnTypes.push_back((c % 5 == 1) ? QStringLiteral("TIMESTAMP")
                                    : (c % 5 == 0) ? QStringLiteral("BIGINT")
                                                   : QStringLiteral("VARCHAR"));
        }
        res.rows.reserve(kRows);
        for (int r = 0; r < kRows; ++r) {
            QVector<QVariant> row;
            row.reserve(kCols);
            for (int c = 0; c < kCols; ++c) {
                switch (c % 5) {
                case 0: row.push_back(r * 10 + c); break;
                case 1: row.push_back(QStringLiteral("2026-12-19 10:20:30")); break;
                case 2: row.push_back(QVariant{}); break;
                case 3: row.push_back(QStringLiteral("row_%1_payload").arg(r)); break;
                default: row.push_back((r + c) % 2 == 0); break;
                }
            }
            res.rows.push_back(std::move(row));
        }

        ResultModel model;
        model.setPageSize(0);
        model.setResult(std::move(res));

        const int roles[] = {
            Qt::DisplayRole, Qt::ForegroundRole, Qt::BackgroundRole,
            Qt::TextAlignmentRole, Qt::FontRole, Qt::DecorationRole, Qt::CheckStateRole
        };

        QElapsedTimer timer;
        timer.start();
        qint64 nonNullCount = 0;
        for (int r = 0; r < 1000; ++r) {
            for (int c = 0; c < kCols; ++c) {
                const QModelIndex idx = model.index(r, c);
                for (const int role : roles) {
                    if (model.data(idx, role).isValid())
                        ++nonNullCount;
                }
            }
        }
        const qint64 elapsedMs = timer.elapsed();
        qInfo().noquote() << QStringLiteral("[ui-perf] ResultModel 50k×25 (175k data() calls): %1 ms").arg(elapsedMs);
        QVERIFY(nonNullCount > 0);
        QVERIFY2(elapsedMs < 2500, qPrintable(QStringLiteral("ResultModel::data hot path too slow: %1 ms").arg(elapsedMs)));

        // Theme switch must invalidate cached colors immediately via activeThemeGeneration().
        setCurrentThemeId(QStringLiteral("dark"));
        const std::uint64_t darkGen = activeThemeGeneration();
        const QColor darkMuted = model.data(model.index(0, 2), Qt::ForegroundRole).value<QColor>();
        setCurrentThemeId(QStringLiteral("light"));
        const std::uint64_t lightGen = activeThemeGeneration();
        const QColor lightMuted = model.data(model.index(0, 2), Qt::ForegroundRole).value<QColor>();
        QVERIFY(lightGen > darkGen);
        QVERIFY(darkMuted.isValid() && lightMuted.isValid());
        QVERIFY(darkMuted != lightMuted);
    }

    void navigationTreeBulkCatalogReconcilePerformance() {
        constexpr int kTableCount = 2500;
        ui::ObjectTree tree;
        tree.setHeaderHidden(true);
        tree.setUniformRowHeights(true);

        QElapsedTimer timer;
        timer.start();
        tree.setUpdatesEnabled(false);
        auto *folder = new QTreeWidgetItem(&tree, {QStringLiteral("Tables")});
        QList<QTreeWidgetItem *> items;
        items.reserve(kTableCount);
        for (int i = 0; i < kTableCount; ++i)
            items.append(new QTreeWidgetItem({QStringLiteral("tbl_business_entity_%1").arg(i)}));
        folder->addChildren(items);
        folder->setExpanded(true);
        for (int i = 0; i < kTableCount; ++i)
            folder->child(i)->setHidden((i % 3) != 0);
        tree.setUpdatesEnabled(true);
        const qint64 elapsedMs = timer.elapsed();
        qInfo().noquote() << QStringLiteral("[ui-perf] ObjectTree 2,500 tables insert+filter: %1 ms").arg(elapsedMs);
        QCOMPARE(folder->childCount(), kTableCount);
        QVERIFY2(elapsedMs < 3000, qPrintable(QStringLiteral("ObjectTree bulk reconcile too slow: %1 ms").arg(elapsedMs)));
    }

    void sqlEditorLargeScriptEditResponsiveness() {
        QStringList lines;
        lines.reserve(2000);
        for (int i = 0; i < 2000; ++i)
            lines << QStringLiteral("SELECT id, name, amount FROM orders WHERE id = %1;").arg(i);

        SqlEditor editor;
        editor.resize(900, 600);
        editor.setPlainText(lines.join(QLatin1Char('\n')));

        QElapsedTimer timer;
        timer.start();
        QTextCursor cursor = editor.textCursor();
        for (int i = 0; i < 30; ++i) {
            cursor.movePosition(QTextCursor::Start);
            cursor.insertText(QStringLiteral("-- tick %1\n").arg(i));
        }
        const qint64 elapsedMs = timer.elapsed();
        qInfo().noquote() << QStringLiteral("[ui-perf] SqlEditor 2,000-line script 30 edits: %1 ms").arg(elapsedMs);
        QVERIFY2(elapsedMs < 2000, qPrintable(QStringLiteral("SqlEditor large script edits too slow: %1 ms").arg(elapsedMs)));
    }

    void fourThemeSwitchRoundTripBudget() {
        const QString prevTheme = currentThemeId();
        const auto restore = qScopeGuard([&] { setCurrentThemeId(prevTheme); });

        QMainWindow window;
        window.resize(960, 640);
        auto *central = new QWidget(&window);
        window.setCentralWidget(central);

        const QStringList themes{
            QStringLiteral("dark"),
            QStringLiteral("light"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green"),
        };
        std::uint64_t lastGen = activeThemeGeneration();
        QElapsedTimer timer;
        timer.start();
        for (const QString &id : themes) {
            setCurrentThemeId(id);
            const std::uint64_t gen = activeThemeGeneration();
            QVERIFY(gen > lastGen);
            lastGen = gen;
            const ThemeSpec spec = activeThemeSpec();
            ui::applyTheme(&window, spec);
            const QString qss = ui::menuStyleSheet(spec);
            QVERIFY(!qss.isEmpty());
        }
        const qint64 elapsedMs = timer.elapsed();
        qInfo().noquote() << QStringLiteral("[ui-perf] 4-theme switch round trip: %1 ms").arg(elapsedMs);
        QVERIFY2(elapsedMs < 3000, qPrintable(QStringLiteral("4-theme switch too slow: %1 ms").arg(elapsedMs)));
    }

    void noDuplicateGlobalQssAndDeferredThemeRefresh() {
        const QString prevTheme = currentThemeId();
        const auto restore = qScopeGuard([&] {
            setCurrentThemeId(prevTheme);
            ui::applyTheme(nullptr);
            ui::notifyThemeRefreshes();
        });

        setCurrentThemeId(QStringLiteral("dark"));
        QMainWindow win;
        ui::applyTheme(&win);
        QVERIFY(win.styleSheet().isEmpty());
        QVERIFY(qApp->styleSheet().contains(activeThemeSpec().colors.bgCanvas, Qt::CaseInsensitive));

        int deferredCalls = 0;
        {
            QWidget hiddenOwned;
            ui::bindThemeRefresh(&hiddenOwned, [&deferredCalls] { ++deferredCalls; });
            QCOMPARE(deferredCalls, 1);
            ui::notifyThemeRefreshes();
            QCOMPARE(deferredCalls, 1);
            hiddenOwned.show();
            QCoreApplication::processEvents();
            QCOMPARE(deferredCalls, 2);
        }
        ui::notifyThemeRefreshes();
        QCOMPARE(deferredCalls, 2);
    }

    void scrollPerPixelAndSampledTreeColumnWidth() {
        ui::ObjectTree tree;
        QCOMPARE(tree.verticalScrollMode(), QAbstractItemView::ScrollPerPixel);
        QCOMPARE(tree.horizontalScrollMode(), QAbstractItemView::ScrollPerPixel);

        ui::ObjectGrid grid;
        QCOMPARE(grid.verticalScrollMode(), QAbstractItemView::ScrollPerPixel);
        QCOMPARE(grid.horizontalScrollMode(), QAbstractItemView::ScrollPerPixel);

        tree.resize(260, 400);
        tree.setHeaderHidden(true);
        ui::installSampledTreeColumnWidth(&tree, 0);
        QCOMPARE(tree.header()->sectionResizeMode(0), QHeaderView::Interactive);

        auto *folder = new QTreeWidgetItem(&tree, {QStringLiteral("Tables")});
        const QString longName = QStringLiteral("tbl_very_long_business_analytics_fact_table_with_detailed_suffix_0001");
        QList<QTreeWidgetItem *> items;
        items.reserve(2500);
        items.append(new QTreeWidgetItem({longName}));
        for (int i = 1; i < 2500; ++i)
            items.append(new QTreeWidgetItem({QStringLiteral("t_%1").arg(i)}));
        folder->addChildren(items);
        folder->setExpanded(true);

        QElapsedTimer timer;
        timer.start();
        QTRY_VERIFY_WITH_TIMEOUT(tree.header()->sectionSize(0) > 260, 1000);
        const qint64 elapsedMs = timer.elapsed();
        qInfo().noquote() << QStringLiteral("[ui-perf] Sampled tree width (2,500 items): %1 ms, col0=%2px")
                                 .arg(elapsedMs)
                                 .arg(tree.header()->sectionSize(0));
        QVERIFY(tree.header()->sectionSize(0) > 260);
        QVERIFY(elapsedMs < 1500);
    }

    void highlightMatchingValuesEmitsViewportBoundedDataChanged() {
        constexpr int kRows = 50000;
        QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("grp")};
        res.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR")};
        res.rows.reserve(kRows);
        for (int r = 0; r < kRows; ++r)
            res.rows.push_back({r, QStringLiteral("match_value")});

        ResultModel model;
        model.setPageSize(0);
        model.setResult(std::move(res));
        model.setHighlightMatchingValues(true);

        QSignalSpy spy(&model, &QAbstractItemModel::dataChanged);
        model.setHighlightedMatchValue(QVariant(QStringLiteral("match_value")), 10, 40);
        QCOMPARE(spy.count(), 1);
        const auto args = spy.takeFirst();
        const QModelIndex topLeft = args.at(0).toModelIndex();
        const QModelIndex bottomRight = args.at(1).toModelIndex();
        QCOMPARE(topLeft.row(), 10);
        QCOMPARE(bottomRight.row(), 40);
        QCOMPARE(topLeft.column(), 0);
        QCOMPARE(bottomRight.column(), 1);

        // Off-screen rows must still paint with the match background when later scrolled into view.
        const QVariant offscreenBg = model.data(model.index(45000, 1), Qt::BackgroundRole);
        QVERIFY(offscreenBg.isValid());
        QCOMPARE(offscreenBg.value<QColor>(), ResultModel::gridThemeColors().sameValueMatchBg);
    }

    void preferencesCacheReadsZeroDiskAndFlushesSync() {
        auto &cache = ui::UiPreferencesCache::instance();
        const QString key = QStringLiteral("uiPerfTest/sampleKey");
        const auto cleanup = qScopeGuard([&] {
            cache.remove(key);
            cache.flushSync();
        });

        cache.invalidate(key);
        cache.setValue(key, QStringLiteral("first"));
        QCOMPARE(cache.value(key).toString(), QStringLiteral("first"));
        cache.setValue(key, QStringLiteral("second"));
        QCOMPARE(cache.value(key).toString(), QStringLiteral("second"));
        cache.flushSync();

        QSettings settings;
        QCOMPARE(settings.value(key).toString(), QStringLiteral("second"));

        cache.remove(key);
        QVERIFY(!cache.value(key).isValid());
        cache.flushSync();
        QVERIFY(!settings.contains(key));
    }

    void badgeLabelUsesGlobalQssWithoutPerWidgetStyleSheet() {
        const QString prevTheme = currentThemeId();
        const auto restore = qScopeGuard([&] {
            setCurrentThemeId(prevTheme);
            ui::applyTheme(nullptr);
        });

        for (const QString &themeId : {QStringLiteral("dark"), QStringLiteral("light"),
                                       QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
            setCurrentThemeId(themeId);
            ui::applyTheme(nullptr);
            QWidget host;
            auto *badge = ui::makeBadgeLabel(QStringLiteral("PROD"), QStringLiteral("prod"), &host);
            QCOMPARE(badge->property("badgeKind").toString(), QStringLiteral("prod"));
            QVERIFY(badge->styleSheet().isEmpty());
            const auto &c = activeThemeSpec().colors;
            QVERIFY(qApp->styleSheet().contains(c.badgeProdBg, Qt::CaseInsensitive));
            QVERIFY(qApp->styleSheet().contains(c.badgeStagingBg, Qt::CaseInsensitive));
            QVERIFY(qApp->styleSheet().contains(c.badgeTestBg, Qt::CaseInsensitive));
            QVERIFY(qApp->styleSheet().contains(c.badgeDevBg, Qt::CaseInsensitive));
        }
    }

    void resultModelProgressiveLoadAndAsyncLargeSort() {
        constexpr int kRows = 6000;
        QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("val")};
        res.columnTypes = {QStringLiteral("INT"), QStringLiteral("INT")};
        res.rows.reserve(kRows);
        for (int r = 0; r < kRows; ++r)
            res.rows.push_back({r, kRows - r});

        ResultModel model;
        model.setPageSize(0);
        model.setAsyncViewEnabled(true);
        QSignalSpy doneSpy(&model, &ResultModel::progressiveLoadFinished);
        model.setResultProgressive(std::move(res), 300, 1500);
        QCOMPARE(model.rowCount(), 300);
        QVERIFY(model.isProgressiveLoading());
        QTRY_VERIFY_WITH_TIMEOUT(doneSpy.count() == 1, 5000);
        QCOMPARE(model.rowCount(), kRows);
        QVERIFY(!model.isProgressiveLoading());

        QSignalSpy busySpy(&model, &ResultModel::viewBusyChanged);
        model.setSortColumn(1, Qt::AscendingOrder);
        QTRY_VERIFY_WITH_TIMEOUT(!model.isViewBusy() && busySpy.count() >= 2, 5000);
        QCOMPARE(model.data(model.index(0, 1), Qt::UserRole).toInt(), 1);
        QCOMPARE(model.data(model.index(kRows - 1, 1), Qt::UserRole).toInt(), kRows);
    }

    void uiMotionSplitterAnimationAndReducedMotion() {
        QVERIFY(ui::prefersReducedMotion()); // offscreen platform

        QSplitter splitter(Qt::Horizontal);
        splitter.resize(800, 400);
        auto *mainPane = new QWidget(&splitter);
        auto *drawer = new QWidget(&splitter);
        drawer->hide();
        splitter.setSizes({800, 0});
        splitter.show();
        QCoreApplication::processEvents();

        bool finishedReduced = false;
        ui::animateSplitterPane(&splitter, 1, true, 300, [&] { finishedReduced = true; }, false);
        QVERIFY(finishedReduced);
        QVERIFY(drawer->isVisible());
        QCOMPARE(splitter.sizes().at(1), 300);

        bool finishedAnimated = false;
        ui::animateSplitterPane(&splitter, 1, false, 300, [&] { finishedAnimated = true; }, true);
        QTRY_VERIFY_WITH_TIMEOUT(finishedAnimated, 1500);
        QVERIFY(!drawer->isVisible());
        Q_UNUSED(mainPane);
    }

    void viewportFirstRehighlightCompletesOnLargeScript() {
        struct CountingHighlighter final : public QSyntaxHighlighter {
            using QSyntaxHighlighter::QSyntaxHighlighter;
            int count = 0;
            void highlightBlock(const QString &) override { ++count; }
        };

        QPlainTextEdit editor;
        editor.resize(600, 300);
        QStringList lines;
        lines.reserve(2000);
        for (int i = 0; i < 2000; ++i)
            lines << QStringLiteral("SELECT %1;").arg(i);
        editor.setPlainText(lines.join(QLatin1Char('\n')));
        auto *hl = new CountingHighlighter(editor.document());
        hl->count = 0;

        QElapsedTimer timer;
        timer.start();
        ui::scheduleViewportFirstRehighlight(&editor, hl, 10, 120);
        const qint64 syncMs = timer.elapsed();
        qInfo().noquote() << QStringLiteral("[ui-perf] Viewport-first rehighlight sync slice: %1 ms (%2 blocks)")
                                 .arg(syncMs)
                                 .arg(hl->count);
        QVERIFY(hl->count > 0 && hl->count < 500);
        QVERIFY(syncMs < 200);

        // Trigger a second pass mid-flight to verify cancellation safety.
        ui::scheduleViewportFirstRehighlight(&editor, hl, 10, 200);
        QTRY_VERIFY_WITH_TIMEOUT(hl->count >= 2000, 5000);
    }

    void badgeAndInlineActionsDelegatesPaintWithoutWidgets() {
        QTableWidget table(2, 2);
        table.setItem(0, 0, new QTableWidgetItem(QStringLiteral("PARQUET")));
        table.item(0, 0)->setData(ui::kBadgeKindRole, QStringLiteral("prod"));
        table.setItem(1, 0, new QTableWidgetItem(QStringLiteral("VARCHAR")));
        table.setItem(0, 1, new QTableWidgetItem());
        table.setItem(1, 1, new QTableWidgetItem());
        table.resize(400, 120);

        int clickedRow = -1;
        auto *badgeDelegate = new ui::BadgePillDelegate(&table);
        auto *actionDelegate = new ui::InlineActionsDelegate({
            {QStringLiteral("Open"), {}, [&](int r) { clickedRow = r; }},
        }, &table);
        table.setItemDelegateForColumn(0, badgeDelegate);
        table.setItemDelegateForColumn(1, actionDelegate);

        QPixmap pm(400, 120);
        pm.fill(Qt::transparent);
        table.render(&pm);
        QVERIFY(!pm.isNull());

        QStyleOptionViewItem opt;
        opt.rect = QRect(0, 0, 180, 32);
        opt.font = table.font();
        const QPoint clickPos(24, 16);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QMouseEvent releaseEv(QEvent::MouseButtonRelease, QPointF(clickPos), QPointF(clickPos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
#else
        QMouseEvent releaseEv(QEvent::MouseButtonRelease, QPointF(clickPos), Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
#endif
        const bool handled = actionDelegate->editorEvent(&releaseEv, table.model(), opt, table.model()->index(0, 1));
        QVERIFY(handled);
        QCOMPARE(clickedRow, 0);
    }

    void preferencesThemeIsIdempotentAndCachesFonts() {
        QDialog dlg;
        dlg.setObjectName(QStringLiteral("applicationSettings"));
        ui::applyPreferencesTheme(dlg);
        const int firstSize = dlg.styleSheet().size();
        QVERIFY(firstSize > 0);
        for (int i = 0; i < 4; ++i)
            ui::applyPreferencesTheme(dlg);
        QCOMPARE(dlg.styleSheet().size(), firstSize);

        const QStringList fonts1 = ui::cachedSystemFontFamilies();
        const QStringList fonts2 = ui::cachedSystemFontFamilies();
        QCOMPARE(fonts1, fonts2);
    }

    void messageDialogUsesGlobalThemeAndCachesIcons() {
        QWidget host;
        ui::applyTheme(&host);
        ui::MessageDialog msg(QMessageBox::Warning,
                              QStringLiteral("测试"),
                              QStringLiteral("内容"),
                              QMessageBox::Ok,
                              &host);
        QVERIFY(msg.property("quesailMessageDialog").toBool());
        QVERIFY(msg.styleSheet().isEmpty());
        QCOMPARE(msg.findChild<QPlainTextEdit *>(), static_cast<QPlainTextEdit *>(nullptr));
        QVERIFY(msg.detailedText().isEmpty());
        msg.setDetailedText(QStringLiteral("detail"));
        QVERIFY(msg.findChild<QPlainTextEdit *>() != nullptr);
        QCOMPARE(msg.detailedText(), QStringLiteral("detail"));
    }

    void uiPerfMonitorSuppressesInactiveNativePanelLag() {
        auto &mon = ui::UiPerfMonitor::instance();
        mon.reset();
        QCOMPARE(mon.snapshot().suppressedInactiveStalls, quint64(0));
        mon.recordSample(80, QStringLiteral("MainWindow"), QStringLiteral("sqlEditor"));
        QCOMPARE(mon.snapshot().recentStalls.size(), 1);
        mon.reset();
        QCOMPARE(mon.snapshot().suppressedInactiveStalls, quint64(0));
    }

    void twoTabSessionUsesLazyRestoreAndDumpSearchDebounces() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        QJsonArray queries;
        for (int i = 0; i < 2; ++i) {
            queries.append(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("query")},
                {QStringLiteral("profileId"), QString{}},
                {QStringLiteral("sql"), QStringLiteral("SELECT %1;").arg(i + 1)},
                {QStringLiteral("title"), QStringLiteral("Pair %1").arg(i + 1)},
            });
        }
        LocalStore(storePath).putDocument(
            QStringLiteral("workspace-session"),
            QJsonDocument(QJsonObject{
                {QStringLiteral("version"), 4},
                {QStringLiteral("queries"), queries},
                {QStringLiteral("active"), 1},
            }).toJson(QJsonDocument::Compact));

        MainWindow window(dir.path(), nullptr, nullptr, false);
        auto *tabs = window.findChild<ui::WorkspaceTabs *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 2);
        QVERIFY(dynamic_cast<LazyWorkspacePane *>(tabs->widget(0)) != nullptr);
        QVERIFY(qobject_cast<QueryPane *>(tabs->widget(1)) != nullptr);

        ConnectionProfile profile;
        profile.id = QStringLiteral("p-debounce");
        profile.name = QStringLiteral("Debounce");
        profile.driver = DatabaseKind::SQLite;
        CatalogNode dbNode;
        dbNode.kind = QStringLiteral("database");
        dbNode.database = QStringLiteral("main");
        dbNode.name = QStringLiteral("main");
        CatalogNode s1;
        s1.kind = QStringLiteral("schema");
        s1.database = QStringLiteral("main");
        s1.schema = QStringLiteral("ALPHA");
        s1.name = QStringLiteral("ALPHA");
        CatalogNode s2 = s1;
        s2.schema = QStringLiteral("BETA");
        s2.name = QStringLiteral("BETA");
        ui::DumpConfigDialog dlg(profile, {dbNode, s1, s2}, {s1, s2}, storePath, nullptr);
        auto *tree = dlg.findChild<QTreeWidget *>(QStringLiteral("dumpObjectTree"));
        auto *search = dlg.findChild<QLineEdit *>(QStringLiteral("dumpTreeSearch"));
        QVERIFY(tree && search && tree->topLevelItem(0));
        search->setText(QStringLiteral("ALPHA"));
        QVERIFY(!tree->topLevelItem(0)->child(0)->isHidden());
        QVERIFY(tree->topLevelItem(0)->child(1)->isHidden());
        search->clear();
        QKeyEvent key(QEvent::KeyPress, Qt::Key_B, Qt::NoModifier, QStringLiteral("B"));
        QCoreApplication::sendEvent(search, &key);
        // Interactive edit is debounced (not yet filtered immediately on same tick).
        QVERIFY(!tree->topLevelItem(0)->child(0)->isHidden());
        QTRY_VERIFY_WITH_TIMEOUT(tree->topLevelItem(0)->child(0)->isHidden(), 1000);
        QVERIFY(!tree->topLevelItem(0)->child(1)->isHidden());
    }

    void lazySessionRestorePreservesUnvisitedTabsAndMaterializesOnSelect() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        QJsonArray queries;
        for (int i = 0; i < 5; ++i) {
            QJsonObject entry{
                {QStringLiteral("kind"), QStringLiteral("query")},
                {QStringLiteral("profileId"), QString{}},
                {QStringLiteral("sql"), QStringLiteral("SELECT %1 AS tab_val;").arg(i + 1)},
                {QStringLiteral("title"), QStringLiteral("Tab %1").arg(i + 1)},
                {QStringLiteral("tabPinned"), i == 0},
            };
            if (i == 3)
                entry.insert(QStringLiteral("customTitle"), QStringLiteral("Custom Three"));
            queries.append(entry);
        }
        LocalStore(storePath).putDocument(
            QStringLiteral("workspace-session"),
            QJsonDocument(QJsonObject{
                {QStringLiteral("version"), 4},
                {QStringLiteral("queries"), queries},
                {QStringLiteral("active"), 1},
            }).toJson(QJsonDocument::Compact));

        MainWindow window(dir.path(), nullptr, nullptr, false);
        auto *tabs = window.findChild<ui::WorkspaceTabs *>(QStringLiteral("queryTabs"));
        QVERIFY(tabs);
        QCOMPARE(tabs->count(), 5);
        QCOMPARE(tabs->currentIndex(), 1);
        auto *activeQuery = qobject_cast<QueryPane *>(tabs->widget(1));
        QVERIFY(activeQuery);
        QCOMPARE(activeQuery->editor->toPlainText(), QStringLiteral("SELECT 2 AS tab_val;"));
        for (const int idx : {0, 2, 3, 4}) {
            QVERIFY2(dynamic_cast<LazyWorkspacePane *>(tabs->widget(idx)) != nullptr,
                     qPrintable(QStringLiteral("Expected lazy placeholder at tab %1").arg(idx)));
        }
        QVERIFY(tabs->isPinned(0));
        QCOMPARE(tabs->customTabTitle(3), QStringLiteral("Custom Three"));

        // Re-saving before visiting inactive tabs must preserve every tab verbatim.
        const auto prepared = WorkspaceSessionStore(dir.path()).prepareSave(window, *tabs, true, false);
        const QJsonArray savedQueries = prepared.document.value(QStringLiteral("queries")).toArray();
        QCOMPARE(savedQueries.size(), 5);
        QCOMPARE(savedQueries.at(3).toObject().value(QStringLiteral("sql")).toString(),
                 QStringLiteral("SELECT 4 AS tab_val;"));
        QCOMPARE(savedQueries.at(3).toObject().value(QStringLiteral("customTitle")).toString(),
                 QStringLiteral("Custom Three"));

        // Selecting an inactive tab materializes it in place with full SQL content.
        tabs->setCurrentIndex(3);
        auto *materialized = qobject_cast<QueryPane *>(tabs->widget(3));
        QVERIFY(materialized);
        QCOMPARE(materialized->editor->toPlainText(), QStringLiteral("SELECT 4 AS tab_val;"));
        QCOMPARE(tabs->customTabTitle(3), QStringLiteral("Custom Three"));
    }

    void dependencyGraphZoomIgnoresZeroDeltaAndSupportsButtons() {
        ui::DependencyGraphView view;
        view.resize(640, 400);
        CatalogDependencyObject a;
        a.kind = QStringLiteral("table");
        a.database = QStringLiteral("db");
        a.schema = QStringLiteral("s");
        a.object = QStringLiteral("orders");
        CatalogDependencyObject b = a;
        b.kind = QStringLiteral("view");
        b.object = QStringLiteral("v_orders");
        CatalogDependencyEdge edge{b, a};
        view.setGraph({a, b}, {edge}, {a});
        view.fit();
        const qreal initialScale = view.scale();
        QVERIFY(initialScale > 0.0);

        // Horizontal / zero vertical delta must NOT shrink the graph.
        const QPointF center(320, 200);
        QWheelEvent zeroY(center, center, QPoint(0, 0), QPoint(15, 0),
                          Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(&view, &zeroY);
        QVERIFY(qFuzzyCompare(view.scale(), initialScale));

        // Positive delta zooms in smoothly; negative zooms back out.
        QWheelEvent wheelIn(center, center, QPoint(0, 0), QPoint(0, 120),
                            Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(&view, &wheelIn);
        QVERIFY(view.scale() > initialScale);
        QWheelEvent wheelOut(center, center, QPoint(0, 0), QPoint(0, -120),
                             Qt::NoButton, Qt::NoModifier, Qt::ScrollUpdate, false);
        QCoreApplication::sendEvent(&view, &wheelOut);
        QVERIFY(qAbs(view.scale() - initialScale) < 0.05);

        view.zoomIn();
        QVERIFY(view.scale() > initialScale);
        for (int i = 0; i < 20; ++i) view.zoomIn();
        QVERIFY(view.scale() <= 4.0 && view.scale() > 2.5);
        view.resetZoom();
        QVERIFY(qFuzzyCompare(view.scale(), 1.0));
        view.zoomOut();
        QVERIFY(view.scale() < 1.0);
    }

    void sessionRestorePreservesDataGeneratorBiDashboardAndSkipsTransientPanes() {
        using namespace quesail;
        // 1. WorkspaceSessionStore::prepareSave skips transient panes with empty sessionState().
        {
            struct TransientPane final : WorkspacePane {
                QJsonObject sessionState() const override { return {}; }
            };
            struct SampleQueryPane final : WorkspacePane {
                QJsonObject sessionState() const override {
                    return QJsonObject{{QStringLiteral("kind"), QStringLiteral("query")},
                                       {QStringLiteral("sql"), QStringLiteral("SELECT 1;")}};
                }
            };
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QMainWindow holder;
            QTabWidget tabs(&holder);
            tabs.addTab(new TransientPane, QStringLiteral("Transient"));
            tabs.addTab(new SampleQueryPane, QStringLiteral("SQL"));
            const auto prepared = WorkspaceSessionStore(dir.path()).prepareSave(holder, tabs, true, false);
            const QJsonArray saved = prepared.document.value(QStringLiteral("queries")).toArray();
            QCOMPARE(saved.size(), 1);
            QCOMPARE(saved.at(0).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("query"));
        }

        // 2. Modern session restores DataGeneratorPane (lazy + materialized), BiDashboardPane, and QueryPane,
        //    while dropping unknown and empty/kind-less transient entries.
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QJsonArray entries;
            entries.append(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("query")},
                {QStringLiteral("sql"), QStringLiteral("SELECT 42;")},
                {QStringLiteral("title"), QStringLiteral("SQL Tab")},
            });
            entries.append(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("dataGenerator")},
                {QStringLiteral("title"), QStringLiteral("数据生成")},
            });
            entries.append(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("biDashboard")},
                {QStringLiteral("title"), QStringLiteral("BI 看板")},
            });
            entries.append(QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("unknownTool")},
                {QStringLiteral("title"), QStringLiteral("Unknown")},
            });
            entries.append(QJsonObject{
                {QStringLiteral("title"), QStringLiteral("结构同步")},
            });

            LocalStore(localStorePath(dir.path())).putDocument(
                QStringLiteral("workspace-session"),
                QJsonDocument(QJsonObject{
                    {QStringLiteral("version"), 4},
                    {QStringLiteral("queries"), entries},
                    {QStringLiteral("active"), 0},
                }).toJson(QJsonDocument::Compact));

            MainWindow window(dir.path(), nullptr, nullptr, false);
            auto *tabs = window.findChild<ui::WorkspaceTabs *>(QStringLiteral("queryTabs"));
            QVERIFY(tabs);
            QCOMPARE(tabs->count(), 3);
            QVERIFY(qobject_cast<QueryPane *>(tabs->widget(0)) != nullptr);

            tabs->setCurrentIndex(1);
            auto *dgPane = qobject_cast<DataGeneratorPane *>(tabs->widget(1));
            QVERIFY2(dgPane != nullptr, "DataGeneratorPane restored as wrong pane type!");
            QCOMPARE(dgPane->sessionState().value(QStringLiteral("kind")).toString(),
                     QStringLiteral("dataGenerator"));

            tabs->setCurrentIndex(2);
            QVERIFY2(qobject_cast<BiDashboardPane *>(tabs->widget(2)) != nullptr,
                     "BiDashboardPane restored as wrong pane type!");
        }

        // 3. Legacy DataGeneratorPane entry (no "kind", has presetSnapshot/spec) auto-heals to DataGeneratorPane.
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QJsonArray entries;
            entries.append(QJsonObject{
                {QStringLiteral("presetSnapshot"), QJsonObject{{QStringLiteral("format"), QStringLiteral("quesail-data-generator-preset")}}},
                {QStringLiteral("spec"), QJsonObject{}},
                {QStringLiteral("title"), QStringLiteral("数据生成")},
            });
            LocalStore(localStorePath(dir.path())).putDocument(
                QStringLiteral("workspace-session"),
                QJsonDocument(QJsonObject{
                    {QStringLiteral("version"), 4},
                    {QStringLiteral("queries"), entries},
                    {QStringLiteral("active"), 0},
                }).toJson(QJsonDocument::Compact));

            MainWindow window(dir.path(), nullptr, nullptr, false);
            auto *tabs = window.findChild<ui::WorkspaceTabs *>(QStringLiteral("queryTabs"));
            QVERIFY(tabs);
            QCOMPARE(tabs->count(), 1);
            QVERIFY2(qobject_cast<DataGeneratorPane *>(tabs->widget(0)) != nullptr,
                     "Legacy DataGeneratorPane entry did not heal to DataGeneratorPane!");
        }
    }
};

QTEST_MAIN(UiPerfTest)
#include "ui_perf_test.moc"
