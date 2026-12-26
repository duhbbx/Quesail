#include "application_settings.hpp"
#include "preferences_widgets.hpp"
#include "quesail/app_logger.hpp"
#include "batch_rename_dialog.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include "main_window.hpp"
#include "mysql_event_dialog.hpp"
#include "server_dashboard_pane.hpp"
#include "table_pane.hpp"
#include "navigation_pane.hpp"
#include "object_tree.hpp"
#include "objects_pane.hpp"
#include "query_messages.hpp"
#include "query_pane.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "result_export_dialog.hpp"
#include "task_hover_popup.hpp"
#include "result_grid.hpp"
#include "quesail/xlsx_codec.hpp"
#include "result_model.hpp"
#include "sql_outline.hpp"
#include "theme_style.hpp"
#include "rename_connection_dialog.hpp"
#include "workspace_tabs.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/query_service.hpp"
#include "table_ddl_pane.hpp"
#include "quesail/ui_theme.hpp"
#include "sqlite_fixture.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QStackedWidget>
#include <QTabWidget>
#include <QMenu>
#include <QMouseEvent>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStatusBar>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <QWidget>
#include <optional>

namespace {

void assertHeaderNotElided(QTableView* grid, int col, const QString& line0, const QString& line1) {
    QVERIFY(grid);
    auto* hdr = grid->horizontalHeader();
    QVERIFY(hdr);
    QFont pf = hdr->font();
    pf.setWeight(QFont::Medium);
    QFont sf = hdr->font();
    sf.setWeight(QFont::Normal);
    if (sf.pixelSize() > 0)
        sf.setPixelSize(qMax(9, sf.pixelSize() - 2));
    else if (sf.pointSizeF() > 0.0)
        sf.setPointSizeF(qMax<qreal>(8.0, sf.pointSizeF() - 2.0));
    else
        sf.setPixelSize(10);
    const bool showSort = hdr->isSortIndicatorShown() && hdr->sortIndicatorSection() == col;
    const int avail = grid->columnWidth(col) - (showSort ? 27 : 14);
    const QString actual0 = QFontMetrics(pf, hdr).elidedText(line0, Qt::ElideRight, avail);
    const QString actual1 = QFontMetrics(sf, hdr).elidedText(line1, Qt::ElideRight, avail);
    QCOMPARE(actual0, line0);
    QCOMPARE(actual1, line1);
}

} // namespace

class ResultHeaderTest final : public QObject {
    Q_OBJECT

private slots:
    void modelSwapWidensHeadersAfterRestoreState() {
        QWidget host;
        host.resize(800, 420);
        quesail::ui::applyTheme(&host);
        auto* grid = new quesail::ui::ObjectGrid(&host);
        quesail::ui::installResultHeader(grid);

        auto* initialModel = new ResultModel(grid);
        quesail::QueryResult initial;
        initial.columns = {QStringLiteral("ID"), QStringLiteral("NAME"), QStringLiteral("AGE")};
        initialModel->setResult(initial);
        grid->setModel(initialModel);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        quesail::ui::autoFitGridColumns(grid, quesail::ui::kDefaultMaxGridColumnWidth);
        const int narrow0 = grid->columnWidth(0);
        const int narrow1 = grid->columnWidth(1);
        const int narrow2 = grid->columnWidth(2);
        QVERIFY(narrow0 < 90 && narrow1 < 90 && narrow2 < 90);

        const QByteArray savedState = grid->horizontalHeader()->saveState();
        auto* typedModel = new ResultModel(grid);
        quesail::QueryResult typed;
        typed.columns = {QStringLiteral("ID"), QStringLiteral("NAME"), QStringLiteral("AGE")};
        typed.columnTypes = {
            QStringLiteral("NUMBER(10)"),
            QStringLiteral("VARCHAR2(100)"),
            QStringLiteral("NUMBER(3)")};
        typedModel->setResult(typed);

        grid->setModel(typedModel);
        grid->horizontalHeader()->restoreState(savedState);
        quesail::ui::ensureGridHeaderColumnWidths(grid, quesail::ui::kDefaultMaxGridColumnWidth);

        assertHeaderNotElided(grid, 0, QStringLiteral("ID"), QStringLiteral("NUMBER(10)"));
        assertHeaderNotElided(grid, 1, QStringLiteral("NAME"), QStringLiteral("VARCHAR2(100)"));
        assertHeaderNotElided(grid, 2, QStringLiteral("AGE"), QStringLiteral("NUMBER(3)"));
    }

    void headerDataChangedAndSortIndicatorWidenColumns() {
        QWidget host;
        host.resize(800, 420);
        quesail::ui::applyTheme(&host);
        auto* grid = new quesail::ui::ObjectGrid(&host);
        quesail::ui::installResultHeader(grid);

        auto* model = new ResultModel(grid);
        quesail::QueryResult initial;
        initial.columns = {QStringLiteral("ID"), QStringLiteral("NAME")};
        initial.columnTypes = {QStringLiteral("INT"), QStringLiteral("TEXT")};
        model->setResult(initial);
        grid->setModel(model);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        quesail::ui::autoFitGridColumns(grid, quesail::ui::kDefaultMaxGridColumnWidth);
        const int widthBeforeType = grid->columnWidth(1);

        quesail::QueryResult updated;
        updated.columns = {QStringLiteral("ID"), QStringLiteral("NAME")};
        updated.columnTypes = {QStringLiteral("INT"), QStringLiteral("VARCHAR2(120 BYTE)")};
        model->setResult(updated);
        emit model->headerDataChanged(Qt::Horizontal, 0, 1);

        QVERIFY(grid->columnWidth(1) > widthBeforeType);
        assertHeaderNotElided(grid, 1, QStringLiteral("NAME"), QStringLiteral("VARCHAR2(120 BYTE)"));

        const int widthBeforeSort = grid->columnWidth(1);
        grid->horizontalHeader()->setSortIndicatorShown(true);
        grid->horizontalHeader()->setSortIndicator(1, Qt::AscendingOrder);

        QVERIFY(grid->columnWidth(1) >= widthBeforeSort);
        assertHeaderNotElided(grid, 1, QStringLiteral("NAME"), QStringLiteral("VARCHAR2(120 BYTE)"));
    }

    void hiddenGridEnsureWidthsOnFirstShow() {
        QWidget host;
        host.resize(800, 420);
        quesail::ui::applyTheme(&host);
        auto* grid = new quesail::ui::ObjectGrid(&host);
        quesail::ui::installResultHeader(grid);

        auto* model = new ResultModel(grid);
        quesail::QueryResult res;
        res.columns = {QStringLiteral("A"), QStringLiteral("B")};
        res.columnTypes = {QStringLiteral("NUMBER(38,10)"), QStringLiteral("VARCHAR2(200 BYTE)")};
        model->setResult(res);
        grid->setModel(model);

        quesail::ui::autoFitGridColumns(grid, quesail::ui::kDefaultMaxGridColumnWidth);
        host.show();
        QVERIFY(QTest::qWaitForWindowExposed(&host));

        assertHeaderNotElided(grid, 0, QStringLiteral("A"), QStringLiteral("NUMBER(38,10)"));
        assertHeaderNotElided(grid, 1, QStringLiteral("B"), QStringLiteral("VARCHAR2(200 BYTE)"));
    }

    void emptyDataPaneTableHeadersDoNotElide() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-empty-hdr");
        profile.name = QStringLiteral("EmptyHeaderTest");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = tempDir.filePath(QStringLiteral("empty_headers.sqlite"));
        {
            QFile seedFile(profile.database);
            QVERIFY(seedFile.open(QIODevice::WriteOnly));
        }

        {
            const auto cancel = quesail::cancellation();
            auto db = quesail::connectDatabase(profile);
            QVERIFY(db);
            QVERIFY(db->execute(
                "CREATE TABLE empty_hdr_tbl (ID NUMBER(10), NAME VARCHAR2(100), AGE NUMBER(3))",
                {}, cancel).error.isEmpty());
        }

        quesail::QueryService service;
        quesail::CatalogNode node;
        node.kind = QStringLiteral("table");
        node.object = node.name = QStringLiteral("empty_hdr_tbl");

        DataPane pane(profile, node, service, [profile] { return std::optional{profile}; });
        pane.setMaxGridColumnWidth(quesail::ui::kDefaultMaxGridColumnWidth);
        pane.resize(900, 520);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        pane.requestRefresh();
        QTRY_VERIFY_WITH_TIMEOUT(pane.isLoaded(), 5000);

        auto* grid = pane.findChild<QTableView*>(QStringLiteral("dataGrid"));
        QVERIFY(grid);
        auto* m = grid->model();
        QVERIFY(m && m->columnCount() == 3);
        const QString t0 = m->headerData(0, Qt::Horizontal, Qt::DisplayRole).toString().section(QLatin1Char('\n'), 1, 1);
        const QString t1 = m->headerData(1, Qt::Horizontal, Qt::DisplayRole).toString().section(QLatin1Char('\n'), 1, 1);
        const QString t2 = m->headerData(2, Qt::Horizontal, Qt::DisplayRole).toString().section(QLatin1Char('\n'), 1, 1);
        assertHeaderNotElided(grid, 0, QStringLiteral("ID"), t0);
        assertHeaderNotElided(grid, 1, QStringLiteral("NAME"), t1);
        assertHeaderNotElided(grid, 2, QStringLiteral("AGE"), t2);
    }

    void unifiedTypeColorCodingAndPreference() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString settingsPath = tempDir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings loaded = loadApplicationSettings(settingsPath);
        QVERIFY(!loaded.gridTypeColorCoding);
        loaded.gridTypeColorCoding = true;
        saveApplicationSettings(settingsPath, loaded);
        QVERIFY(loadApplicationSettings(settingsPath).gridTypeColorCoding);

        const QString prevTheme = quesail::currentThemeId();
        struct RestoreTheme {
            QString prev;
            ~RestoreTheme() { quesail::setCurrentThemeId(prev); }
        } restore{prevTheme};

        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("ok"), QStringLiteral("raw"),
                       QStringLiteral("created_at"), QStringLiteral("note")};
        res.columnTypes = {QStringLiteral("BIGINT"), QStringLiteral("BOOLEAN"), QStringLiteral("BLOB"),
                           QStringLiteral("TIMESTAMP"), QStringLiteral("VARCHAR")};
        res.rows = {{QVariant(qint64(42)), QVariant(true), QVariant(QByteArray("\x01\x02", 2)),
                     QVariant(QStringLiteral("2026-12-11 14:35:58")), QVariant()}};

        ResultModel resultModel;
        resultModel.setResult(res);

        quesail::DataPageResult page;
        page.editable = true;
        page.schema.columns.reserve(res.columns.size());
        for (int c = 0; c < res.columns.size(); ++c) {
            quesail::TableColumn col;
            col.name = res.columns.at(c);
            col.type = res.columnTypes.at(c);
            page.schema.columns.append(col);
        }
        page.result = res;

        DataGridModel dataModel;
        dataModel.setPage(page);

        QVERIFY(!resultModel.typeColorCodingEnabled());
        QVERIFY(!dataModel.typeColorCodingEnabled());
        for (int c = 0; c < 4; ++c) {
            QVERIFY(!resultModel.data(resultModel.index(0, c), Qt::ForegroundRole).value<QColor>().isValid());
            QVERIFY(!dataModel.data(dataModel.index(0, c), Qt::ForegroundRole).value<QColor>().isValid());
        }
        QVERIFY(resultModel.data(resultModel.index(0, 4), Qt::ForegroundRole).value<QColor>().isValid());
        QVERIFY(dataModel.data(dataModel.index(0, 4), Qt::ForegroundRole).value<QColor>().isValid());

        resultModel.setTypeColorCodingEnabled(true);
        dataModel.setTypeColorCodingEnabled(true);

        for (const QString& themeId : {QStringLiteral("light"), QStringLiteral("dark")}) {
            quesail::setCurrentThemeId(themeId);
            const auto spec = quesail::activeThemeSpec();
            for (int c = 0; c < 5; ++c) {
                QCOMPARE(resultModel.data(resultModel.index(0, c), Qt::ForegroundRole).value<QColor>(),
                         dataModel.data(dataModel.index(0, c), Qt::ForegroundRole).value<QColor>());
            }
            QCOMPARE(dataModel.data(dataModel.index(0, 0), Qt::ForegroundRole).value<QColor>(), QColor(spec.editor.functionName));
            QCOMPARE(dataModel.data(dataModel.index(0, 1), Qt::ForegroundRole).value<QColor>(), QColor(spec.editor.identifierSchema));
            QCOMPARE(dataModel.data(dataModel.index(0, 2), Qt::ForegroundRole).value<QColor>(), QColor(spec.editor.number));
            QCOMPARE(dataModel.data(dataModel.index(0, 3), Qt::ForegroundRole).value<QColor>(), QColor(spec.editor.stringLiteral));
            QCOMPARE(dataModel.data(dataModel.index(0, 4), Qt::ForegroundRole).value<QColor>(), QColor(spec.colors.textMuted));
        }

        // CachedQueryRowsEditor inherits ResultModel::typeColorCodingEnabled() for both false and true
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-color-inherit");
        profile.driver = quesail::DatabaseKind::SQLite;
        quesail::QueryService service;
        quesail::EditableQuerySnapshot snapshot;
        snapshot.table = page.schema;
        for (const bool enabled : {false, true}) {
            ResultModel sourceModel;
            sourceModel.setResult(res);
            sourceModel.setTypeColorCodingEnabled(enabled);
            quesail::ui::ObjectGrid grid;
            CachedQueryRowsEditor editor(grid, sourceModel, service, profile, snapshot,
                                         [profile] { return std::optional{profile}; });
            QVERIFY(editor.model());
            QCOMPARE(editor.model()->typeColorCodingEnabled(), enabled);
        }
    }

    void queryMessagesSingleStatementHasOneCardAndBatchSummaryNotCounted() {
        const QRegularExpression timeRx(QStringLiteral("\\b\\d{2}:\\d{2}:\\d{2}\\b"));
        QVector<quesail::ConnectionProfile> profiles;
        quesail::ConnectionProfile p;
        p.id = QStringLiteral("msg-dedup-sqlite");
        p.name = QStringLiteral("Msg Dedup");
        p.driver = quesail::DatabaseKind::SQLite;
        profiles.append(p);

        QueryPane pane(profiles, quesail::WorkspaceTabKind::Query);
        auto* msgs = pane.messages;
        QVERIFY(msgs);
        auto* allBtn = msgs->findChild<QToolButton*>(QStringLiteral("queryMessagesFilterAll"));
        auto* okBtn = msgs->findChild<QToolButton*>(QStringLiteral("queryMessagesFilterSuccess"));
        auto* failBtn = msgs->findChild<QToolButton*>(QStringLiteral("queryMessagesFilterFailed"));
        QVERIFY(allBtn && okBtn && failBtn);

        auto makeSource = [&pane](const QString& sql) {
            pane.editor->setPlainText(sql);
            QueryMessageSource src;
            src.document = pane.editor->document();
            src.revision = pane.editor->document()->revision();
            src.length = int(sql.size());
            return src;
        };

        // 1. Single-statement success -> exactly 1 card with timestamp
        {
            msgs->clear();
            const QString sql = QStringLiteral("SELECT * FROM demo");
            const auto src = makeSource(sql);
            quesail::QueryOutcome out;
            out.statementTrace = {{0, 0, int(sql.size()), sql}};
            quesail::QueryResult r;
            r.columns = {QStringLiteral("id")};
            r.elapsedMs = 5;
            r.affectedRows = 0;
            out.result = r;
            out.results = {r};
            out.executedStatements = 1;
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QCOMPARE(msgs->totalMessageCount(), 1);
            QVERIFY(allBtn->text().contains(QStringLiteral("(1)")));
            QVERIFY(okBtn->text().contains(QStringLiteral("(1)")));
            QVERIFY(!failBtn->text().contains(QLatin1Char('(')));
            const QString txt = msgs->toPlainText();
            QVERIFY(txt.contains(QStringLiteral("执行 SQL · 第 1 条")));
            QVERIFY(txt.contains(QStringLiteral("5 ms")));
            QVERIFY(txt.contains(QStringLiteral("SELECT * FROM demo")));
            QVERIFY(timeRx.match(txt).hasMatch());
        }

        // 2. Single-statement failure -> exactly 1 card with timestamp
        {
            msgs->clear();
            const QString sql = QStringLiteral("SELECT * FROM missing");
            const auto src = makeSource(sql);
            quesail::QueryOutcome out;
            out.statementTrace = {{0, 0, int(sql.size()), sql}};
            out.failedStatement = 0;
            quesail::QueryResult r;
            r.elapsedMs = 3;
            r.error = QStringLiteral("第 1 条语句失败：no such table: missing");
            out.result = r;
            out.results = {r};
            out.executedStatements = 1;
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QCOMPARE(msgs->totalMessageCount(), 1);
            QVERIFY(failBtn->text().contains(QStringLiteral("(1)")));
            QVERIFY(!okBtn->text().contains(QLatin1Char('(')));
            const QString txt = msgs->toPlainText();
            QVERIFY(txt.contains(QStringLiteral("执行失败")));
            QVERIFY(txt.contains(QStringLiteral("第 1 条语句失败")));
            QVERIFY(txt.contains(QStringLiteral("missing")));
            QVERIFY(timeRx.match(txt).hasMatch());
        }

        // 3. No-trace connection error -> still emits outcome card
        {
            msgs->clear();
            const auto src = makeSource(QStringLiteral("SELECT 1"));
            quesail::QueryOutcome out;
            out.result.error = QStringLiteral("connection lost");
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QCOMPARE(msgs->totalMessageCount(), 1);
            QVERIFY(failBtn->text().contains(QStringLiteral("(1)")));
        }

        // 4. Multi-statement batch -> summary card not counted in success/failed
        {
            msgs->clear();
            const QString s1 = QStringLiteral("SELECT 1;");
            const QString s2 = QStringLiteral("SELECT * FROM bad;");
            const QString full = s1 + QLatin1Char('\n') + s2;
            const auto src = makeSource(full);
            quesail::QueryOutcome out;
            out.statementTrace = {
                {0, 0, int(s1.size()), s1},
                {1, int(s1.size()) + 1, int(full.size()), s2},
            };
            quesail::QueryResult r1;
            r1.columns = {QStringLiteral("x")};
            r1.rows = {{1}};
            r1.elapsedMs = 2;
            quesail::QueryResult r2;
            r2.elapsedMs = 4;
            r2.error = QStringLiteral("no such table: bad");
            out.results = {r1, r2};
            out.result = r2;
            out.failedStatement = 1;
            out.executedStatements = 2;
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QVERIFY(msgs->totalMessageCount() >= 3);
            QVERIFY(okBtn->text().contains(QStringLiteral("(1)")));
            QVERIFY(failBtn->text().contains(QStringLiteral("(1)")));
            okBtn->click();
            QCOMPARE(msgs->visibleMessageCount(), 1);
            failBtn->click();
            QCOMPARE(msgs->visibleMessageCount(), 1);
            allBtn->click();
        }

        // 5. Multi-statement continueOnError (1 failure via streaming progress) -> no duplicate unlinked outcome card
        {
            msgs->clear();
            const QString s1 = QStringLiteral("CREATE SCHEMA s;");
            const QString s2 = QStringLiteral("SELECT 1;");
            const QString s3 = QStringLiteral("SELECT 2;");
            const QString full = s1 + QLatin1Char('\n') + s2 + QLatin1Char('\n') + s3;
            const auto src = makeSource(full);
            const int o2 = int(s1.size()) + 1;
            const int o3 = o2 + int(s2.size()) + 1;
            msgs->beginStatementBatch(src);
            quesail::StatementExecutionProgress pr;
            pr.statementIndex = 1;
            pr.totalStatements = 3;
            pr.sqlPreview = s1;
            pr.completed = true;
            pr.succeeded = false;
            pr.elapsedMs = 22;
            pr.error = QStringLiteral("object exists");
            pr.begin = 0;
            pr.end = int(s1.size());
            msgs->recordStatementProgress(pr);
            pr.statementIndex = 2;
            pr.sqlPreview = s2;
            pr.succeeded = true;
            pr.elapsedMs = 5;
            pr.rowOrAffectedCount = 1;
            pr.error.clear();
            pr.begin = o2;
            pr.end = o2 + int(s2.size());
            msgs->recordStatementProgress(pr);
            pr.statementIndex = 3;
            pr.sqlPreview = s3;
            pr.elapsedMs = 6;
            pr.begin = o3;
            pr.end = int(full.size());
            msgs->recordStatementProgress(pr);

            quesail::QueryOutcome out;
            out.statementTrace = {
                {0, 0, int(s1.size()), s1},
                {1, o2, o2 + int(s2.size()), s2},
                {2, o3, int(full.size()), s3},
            };
            quesail::QueryResult r1, r2, r3;
            r1.elapsedMs = 22;
            r1.error = QStringLiteral("object exists");
            r2.columns = {QStringLiteral("x")};
            r2.rows = {{1}};
            r2.elapsedMs = 5;
            r3.columns = {QStringLiteral("y")};
            r3.rows = {{2}};
            r3.elapsedMs = 6;
            out.results = {r1, r2, r3};
            out.result = r3;
            out.result.error = QStringLiteral("第 1 条语句失败：object exists");
            out.failedStatement = 0;
            out.failedStatements = 1;
            out.executedStatements = 3;
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QCOMPARE(msgs->totalMessageCount(), 4);
            QVERIFY(okBtn->text().contains(QStringLiteral("(2)")));
            QVERIFY(failBtn->text().contains(QStringLiteral("(1)")));
            const QString txt = msgs->toPlainText();
            QVERIFY(txt.contains(QStringLiteral("object exists")));
            QVERIFY(txt.contains(QStringLiteral("第 1 条语句失败")));
            QVERIFY(!txt.contains(QStringLiteral("执行失败：")));
        }

        // 6. Multi-statement continueOnError (2 distinct failures) -> each card keeps its own error, no duplicate summary
        {
            msgs->clear();
            const QString s1 = QStringLiteral("BAD1;");
            const QString s2 = QStringLiteral("SELECT 1;");
            const QString s3 = QStringLiteral("BAD3;");
            const QString full = s1 + QLatin1Char('\n') + s2 + QLatin1Char('\n') + s3;
            const auto src = makeSource(full);
            const int o2 = int(s1.size()) + 1;
            const int o3 = o2 + int(s2.size()) + 1;
            quesail::QueryOutcome out;
            out.statementTrace = {
                {0, 0, int(s1.size()), s1},
                {1, o2, o2 + int(s2.size()), s2},
                {2, o3, int(full.size()), s3},
            };
            quesail::QueryResult r1, r2, r3;
            r1.elapsedMs = 2;
            r1.error = QStringLiteral("err_one");
            r2.columns = {QStringLiteral("x")};
            r2.rows = {{1}};
            r2.elapsedMs = 3;
            r3.elapsedMs = 4;
            r3.error = QStringLiteral("err_three");
            out.results = {r1, r2, r3};
            out.result = r3;
            out.result.error = QStringLiteral("第 1 条语句失败：err_one\n\n第 3 条语句失败：err_three");
            out.failedStatement = 0;
            out.failedStatements = 2;
            out.executedStatements = 3;
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QCOMPARE(msgs->totalMessageCount(), 4);
            QVERIFY(okBtn->text().contains(QStringLiteral("(1)")));
            QVERIFY(failBtn->text().contains(QStringLiteral("(2)")));
            const QString txt = msgs->toPlainText();
            QCOMPARE(txt.count(QStringLiteral("err_one")), 1);
            QCOMPARE(txt.count(QStringLiteral("err_three")), 1);
            QVERIFY(!txt.contains(QStringLiteral("执行失败")));
        }

        // 7. Multi-statement post-statement error (all statements succeeded, failedStatement = -1) -> still emits outcome card
        {
            msgs->clear();
            const QString s1 = QStringLiteral("SELECT 1;");
            const QString s2 = QStringLiteral("SELECT 2;");
            const QString full = s1 + QLatin1Char('\n') + s2;
            const auto src = makeSource(full);
            quesail::QueryOutcome out;
            out.statementTrace = {
                {0, 0, int(s1.size()), s1},
                {1, int(s1.size()) + 1, int(full.size()), s2},
            };
            quesail::QueryResult r1, r2;
            r1.columns = {QStringLiteral("a")};
            r1.rows = {{1}};
            r1.elapsedMs = 1;
            r2.columns = {QStringLiteral("b")};
            r2.rows = {{2}};
            r2.elapsedMs = 1;
            out.results = {r1, r2};
            out.result = r2;
            out.result.error = QStringLiteral("commit failed");
            out.failedStatement = -1;
            out.executedStatements = 2;
            pane.applyOutcome(out, QueryPane::resultSummary(out.result), &p, src);
            QCOMPARE(msgs->totalMessageCount(), 4);
            QVERIFY(!failBtn->text().contains(QLatin1Char('(')));
            QVERIFY(msgs->toPlainText().contains(QStringLiteral("commit failed")));
        }
    }

    void resultExportDialogUpdatesOptionsAndPreservesColumnComments() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        quesail::QueryResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("name")};
        res.rows = {{1, QStringLiteral("Alice")}, {2, QStringLiteral("Bob")}};

        quesail::ui::ExportContext ctx;
        ctx.connection = QStringLiteral("conn");
        ctx.database = QStringLiteral("shop");
        ctx.columnComments = {QStringLiteral("编号"), QStringLiteral("姓名")};

        quesail::ExportOptions opts;
        opts.xlsxHeaderMode = quesail::XlsxHeaderMode::TwoRowNameAndComment;
        opts.columnComments = ctx.columnComments;
        const QString filters = QStringLiteral(
            "CSV (*.csv);;JSON (*.json);;SQL INSERT (*.sql);;Excel (*.xlsx)");

        QWidget host;
        quesail::ui::setExportDirectory(host, dir.path());
        quesail::ui::ResultExportDialog dlg(
            res, ctx, QStringLiteral("查询结果"), quesail::DatabaseKind::MySQL,
            QStringLiteral("orders"), QStringLiteral("shop"), filters,
            QStringLiteral("CSV (*.csv)"), opts, &host);

        auto* fmtBox = dlg.findChild<QComboBox*>(QStringLiteral("resultExportFormat"));
        auto* pathInput = dlg.findChild<QLineEdit*>(QStringLiteral("resultExportPath"));
        auto* xlsxGroup = dlg.findChild<QWidget*>(QStringLiteral("resultExportXlsxGroup"));
        auto* csvGroup = dlg.findChild<QWidget*>(QStringLiteral("resultExportCsvGroup"));
        auto* sqlGroup = dlg.findChild<QWidget*>(QStringLiteral("resultExportSqlGroup"));
        auto* xlsxHeader = dlg.findChild<QComboBox*>(QStringLiteral("resultExportXlsxHeader"));
        auto* sheetInput = dlg.findChild<QLineEdit*>(QStringLiteral("resultExportSheetName"));
        auto* csvNull = dlg.findChild<QLineEdit*>(QStringLiteral("resultExportCsvNull"));
        auto* sqlTable = dlg.findChild<QLineEdit*>(QStringLiteral("resultExportSqlTable"));
        auto* minQuote = dlg.findChild<QWidget*>(QStringLiteral("resultExportMinimalQuoting"));
        QVERIFY(fmtBox && pathInput && xlsxGroup && csvGroup && sqlGroup &&
                xlsxHeader && sheetInput && csvNull && sqlTable && minQuote);

        QVERIFY(pathInput->text().startsWith(dir.path()));
        QVERIFY(pathInput->text().endsWith(QStringLiteral(".csv")));
        QVERIFY(!csvGroup->isHidden() && xlsxGroup->isHidden() && sqlGroup->isHidden());

        // Switch to SQL
        fmtBox->setCurrentIndex(fmtBox->findData(QStringLiteral("SQL INSERT (*.sql)")));
        QVERIFY(pathInput->text().endsWith(QStringLiteral(".sql")));
        QVERIFY(!sqlGroup->isHidden() && xlsxGroup->isHidden() && csvGroup->isHidden());

        // Switch to Excel and verify TwoRowNameAndComment export preserves comments
        fmtBox->setCurrentIndex(fmtBox->findData(QStringLiteral("Excel (*.xlsx)")));
        QVERIFY(pathInput->text().endsWith(QStringLiteral(".xlsx")));
        QVERIFY(!xlsxGroup->isHidden() && csvGroup->isHidden() && sqlGroup->isHidden());
        QCOMPARE(xlsxHeader->currentData().toInt(), int(quesail::XlsxHeaderMode::TwoRowNameAndComment));
        QCOMPARE(sheetInput->text(), QStringLiteral("orders"));

        QMetaObject::invokeMethod(&dlg, "accept", Qt::DirectConnection);
        const auto req = dlg.request();
        QCOMPARE(req.format, quesail::ResultExportFormat::Xlsx);
        QCOMPARE(req.options.columnComments, ctx.columnComments);

        const auto taskRes = quesail::exportResultFile(
            req.path, res, req.format, quesail::DatabaseKind::MySQL,
            req.tableName, {quesail::cancellation(), {}}, QStringLiteral("shop"), false, {}, req.options);
        QVERIFY2(taskRes.error.isEmpty(), qPrintable(taskRes.error));

        const auto preview = quesail::readXlsxPreview(req.path, 0);
        QCOMPARE(preview.columns, res.columns);
        QCOMPARE(preview.rows.size(), 3);
        QCOMPARE(preview.rows[0][0].toString(), QStringLiteral("编号"));
        QCOMPARE(preview.rows[0][1].toString(), QStringLiteral("姓名"));
        QCOMPARE(preview.rows[1][1].toString(), QStringLiteral("Alice"));
        QCOMPARE(preview.rows[2][1].toString(), QStringLiteral("Bob"));

        QFile f(req.path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QVERIFY(f.readAll().contains("xl/sharedStrings.xml"));
    }

    void indexMultiSelectMenusAndObjectsPaneExtendedSelection() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = quesail::test::sqliteFixture(dir.path());
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-idx-ui");
        profile.name = QStringLiteral("SQLite Idx UI");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        {
            auto db = quesail::connectDatabase(profile);
            const auto cancel = quesail::cancellation();
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, a TEXT, b TEXT)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("CREATE INDEX idx_a ON items (a)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("CREATE INDEX idx_b ON items (b)"), {}, cancel).error.isEmpty());
        }
        quesail::ProfileStore(quesail::localStorePath(dir.path())).save({profile});

        MainWindow window(dir.path());
        window.resize(1100, 760);
        window.show();
        auto* tree = window.findChild<QTreeWidget*>(QStringLiteral("connectionTree"));
        auto* navigation = window.findChild<NavigationPane*>();
        auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("queryTabs"));
        QVERIFY(tree && navigation && tabs);
        auto* connItem = navigation->connectionItem(profile.id);
        QVERIFY(connItem);
        connItem->setExpanded(true);
        QTRY_COMPARE(connItem->childCount(), 1);
        connItem->child(0)->setExpanded(true);
        auto* tablesFolder = navigation->findCatalogItem(profile.id, [](const quesail::CatalogNode& n) { return n.kind == QStringLiteral("tables"); });
        QTRY_VERIFY((tablesFolder = navigation->findCatalogItem(profile.id, [](const quesail::CatalogNode& n) { return n.kind == QStringLiteral("tables"); })) != nullptr);
        tablesFolder->setExpanded(true);
        QTreeWidgetItem* tableItem = nullptr;
        QTRY_VERIFY((tableItem = navigation->findCatalogItem(profile.id, [](const quesail::CatalogNode& n) { return n.kind == QStringLiteral("table") && n.object == QStringLiteral("items"); })) != nullptr);
        tableItem->setExpanded(true);
        QTreeWidgetItem* indexesFolder = nullptr;
        QTRY_VERIFY((indexesFolder = navigation->findCatalogItem(profile.id, [](const quesail::CatalogNode& n) { return n.kind == QStringLiteral("indexes") && n.object == QStringLiteral("items"); })) != nullptr);
        indexesFolder->setExpanded(true);
        QTreeWidgetItem* idxA = nullptr;
        QTreeWidgetItem* idxB = nullptr;
        QTRY_VERIFY((idxA = navigation->findCatalogItem(profile.id, [](const quesail::CatalogNode& n) { return n.kind == QStringLiteral("index") && n.name == QStringLiteral("idx_a"); })) != nullptr &&
                    (idxB = navigation->findCatalogItem(profile.id, [](const quesail::CatalogNode& n) { return n.kind == QStringLiteral("index") && n.name == QStringLiteral("idx_b"); })) != nullptr);

        // 1. Single index contextGenerateSql has CREATE, ALTER, DROP
        tree->setCurrentItem(idxA);
        QStringList singleActions;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            if (auto* gen = menu->findChild<QMenu*>(QStringLiteral("contextGenerateSql"))) {
                for (auto* a : gen->actions())
                    if (!a->isSeparator()) singleActions << a->text();
            }
            menu->close();
        });
        tree->scrollToItem(idxA);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(idxA).center()));
        QCOMPARE(singleActions, QStringList({QStringLiteral("CREATE"), QStringLiteral("ALTER"), QStringLiteral("DROP")}));

        // 2. Folder contextFolderGenerateBatchSql has CREATE, ALTER, DROP
        tree->setCurrentItem(indexesFolder);
        QStringList folderActions;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            if (auto* gen = menu->findChild<QMenu*>(QStringLiteral("contextFolderGenerateBatchSql"))) {
                for (auto* a : gen->actions())
                    if (!a->isSeparator()) folderActions << a->text();
            }
            menu->close();
        });
        tree->scrollToItem(indexesFolder);
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(indexesFolder).center()));
        QCOMPARE(folderActions, QStringList({QStringLiteral("CREATE"), QStringLiteral("ALTER"), QStringLiteral("DROP")}));

        // 3. Multi-select idx_a + idx_b shows batch generate, export, drop; triggering DROP generates SQL draft
        tree->scrollToItem(idxA);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::NoModifier, tree->visualItemRect(idxA).center());
        tree->scrollToItem(idxB);
        QTest::mouseClick(tree->viewport(), Qt::LeftButton, Qt::ControlModifier, tree->visualItemRect(idxB).center());
        QCOMPARE(tree->selectedItems().size(), 2);

        QStringList batchActions;
        bool hasExport = false;
        bool hasDrop = false;
        QTimer::singleShot(30, &window, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu) return;
            hasExport = menu->findChild<QMenu*>(QStringLiteral("contextExportBatchSql")) != nullptr;
            hasDrop = menu->findChild<QAction*>(QStringLiteral("contextBatchDrop")) != nullptr;
            if (auto* gen = menu->findChild<QMenu*>(QStringLiteral("contextGenerateBatchSql"))) {
                for (auto* a : gen->actions()) {
                    if (!a->isSeparator()) batchActions << a->text();
                    if (a->text() == QStringLiteral("DROP")) a->trigger();
                }
            }
            menu->close();
        });
        QMetaObject::invokeMethod(tree, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, tree->visualItemRect(idxB).center()));
        QCOMPARE(batchActions, QStringList({QStringLiteral("CREATE"), QStringLiteral("ALTER"), QStringLiteral("DROP")}));
        QVERIFY(hasExport);
        QVERIFY(hasDrop);
        QTRY_VERIFY(qobject_cast<QueryPane*>(tabs->currentWidget()) &&
                    qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains(QStringLiteral("DROP INDEX")) &&
                    qobject_cast<QueryPane*>(tabs->currentWidget())->editor->toPlainText().contains(QStringLiteral("idx_b")));

        // 4. ObjectsPane ExtendedSelection emits batchContextRequested for 2 selected rows
        ObjectsPane pane;
        pane.resize(900, 500);
        quesail::CatalogNode folder;
        folder.kind = QStringLiteral("tables");
        folder.database = QStringLiteral("main");
        pane.setContext(profile, folder);
        quesail::CatalogNode t1, t2;
        t1.kind = t2.kind = QStringLiteral("table");
        t1.database = t2.database = QStringLiteral("main");
        t1.object = t1.name = QStringLiteral("t1");
        t2.object = t2.name = QStringLiteral("t2");
        pane.setNodes({t1, t2}, true, false);
        auto* list = pane.findChild<QTableView*>(QStringLiteral("objectList"));
        QVERIFY(list);
        QCOMPARE(list->selectionMode(), QAbstractItemView::ExtendedSelection);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        list->selectAll();
        QCOMPARE(pane.selectedNodes().size(), 2);
        QSignalSpy batchSpy(&pane, &ObjectsPane::batchContextRequested);
        QMetaObject::invokeMethod(list, "customContextMenuRequested", Qt::DirectConnection,
                                  Q_ARG(QPoint, list->visualRect(list->model()->index(0, 0)).center()));
        QCOMPARE(batchSpy.count(), 1);
        QCOMPARE(batchSpy.first().first().value<QVector<quesail::CatalogNode>>().size(), 2);
    }

    void taskCenterBottomLeftHoverAndPersistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString exportedFile = dir.filePath(QStringLiteral("sample.csv"));
        {
            QFile f(exportedFile);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("id,name\n1,a\n");
        }
        {
            MainWindow window(dir.path());
            window.resize(1100, 760);
            window.show();
            QVERIFY(QTest::qWaitForWindowExposed(&window));

            auto* taskBtn = window.findChild<QPushButton*>(QStringLiteral("taskCenterButton"));
            auto* connWidget = window.findChild<QWidget*>(QStringLiteral("statusConnections"));
            auto* tasks = window.findChild<quesail::BackgroundTasks*>(QStringLiteral("backgroundTasks"));
            auto* hoverPopup = window.findChild<quesail::ui::TaskHoverPopup*>(QStringLiteral("taskCenterHoverPopup"));
            QVERIFY(taskBtn && connWidget && tasks && hoverPopup);
            // Bottom-right permanent placement: task button is strictly right of statusConnections
            QVERIFY2(taskBtn->geometry().x() > connWidget->geometry().x(),
                     qPrintable(QStringLiteral("taskBtn.x=%1 conn.x=%2").arg(taskBtn->geometry().x()).arg(connWidget->geometry().x())));
            QCOMPARE(taskBtn->text(), QStringLiteral("后台任务"));
            QVERIFY(!taskBtn->icon().isNull());

            const QString job1 = tasks->submit(
                {QStringLiteral("导出示例"), QStringLiteral("shop.orders"), {}, exportedFile},
                [exportedFile](const quesail::TaskContext&) {
                    quesail::TaskResult r;
                    r.detail = QStringLiteral("导出完成");
                    r.artifacts << exportedFile;
                    return r;
                });
            const QString job2 = tasks->trackExternal(
                {QStringLiteral("数据比对"), QStringLiteral("a ↔ b"), {}, {}});
            tasks->finishExternal(job2, {QStringLiteral("比对完成"), {}, {}, {}, false, {}});
            QVERIFY(!job1.isEmpty() && !job2.isEmpty());
            QTRY_COMPARE(tasks->activeCount(), 0);
            QVERIFY(QFileInfo::exists(quesail::backgroundTaskStorePath(dir.path())));

            // Hover popup shows above anchor with file/folder/delete inline buttons
            hoverPopup->showAbove(taskBtn);
            QApplication::processEvents();
            QVERIFY(hoverPopup->isVisible());
            auto* openFileIcon = hoverPopup->findChild<QPushButton*>(QStringLiteral("taskHoverOpenFileBtn"));
            QVERIFY(openFileIcon != nullptr);
            QVERIFY(hoverPopup->findChild<QPushButton*>(QStringLiteral("taskHoverOpenFolderBtn")) != nullptr);
            const auto delBtns = hoverPopup->findChildren<QPushButton*>(QStringLiteral("taskHoverDeleteBtn"));
            QCOMPARE(delBtns.size(), 2);
            for (auto* btn : delBtns) {
                if (btn->parentWidget() != openFileIcon->parentWidget())
                    QCOMPARE(btn->mapTo(hoverPopup, QPoint(0, 0)).x(), openFileIcon->mapTo(hoverPopup, QPoint(0, 0)).x());
            }

            // Clicking task button hides hover popup and opens TaskCenter workspace pane tab
            taskBtn->click();
            QApplication::processEvents();
            QVERIFY(!hoverPopup->isVisible());
            auto* pane = dynamic_cast<WorkspacePane*>(window.findChild<QWidget*>(QStringLiteral("taskCenter")));
            auto* tabs = window.findChild<QTabWidget*>(QStringLiteral("queryTabs"));
            auto* list = window.findChild<QTableView*>(QStringLiteral("backgroundTaskList"));
            auto* deleteBtn = window.findChild<QPushButton*>(QStringLiteral("deleteBackgroundTask"));
            auto* clearBtn = window.findChild<QPushButton*>(QStringLiteral("clearFinishedTasks"));
            auto* openFileBtn = window.findChild<QPushButton*>(QStringLiteral("openTaskFile"));
            auto* openFolderBtn = window.findChild<QPushButton*>(QStringLiteral("openTaskFolder"));
            QVERIFY(pane && pane->isVisible() && tabs && tabs->currentWidget() == pane && list && deleteBtn && clearBtn && openFileBtn && openFolderBtn);
            QVERIFY(window.findChild<QDialog*>(QStringLiteral("taskCenter")) == nullptr);
            // Full-table redesign: right-side detail panel is removed
            QVERIFY(pane->findChild<QWidget*>(QStringLiteral("taskCenterDetails")) == nullptr);
            QVERIFY(pane->findChild<QWidget*>(QStringLiteral("backgroundTaskDetail")) == nullptr);
            QCOMPARE(list->model()->columnCount(), 7);
            QCOMPARE(list->model()->headerData(5, Qt::Horizontal, Qt::DisplayRole).toString(), QStringLiteral("耗时"));
            QCOMPARE(list->model()->rowCount(), 2);
            QVERIFY(list->columnWidth(6) >= 140);
            for (int col = 0; col < 7; ++col)
                QVERIFY2(list->columnWidth(col) >= 76, qPrintable(QStringLiteral("col %1 width=%2").arg(col).arg(list->columnWidth(col))));

            // Verify inline action column & bottom buttons enable/disable based on artifact presence
            int artifactRow = -1;
            int noArtifactRow = -1;
            for (int r = 0; r < list->model()->rowCount(); ++r) {
                if (!list->model()->index(r, 5).data(Qt::UserRole + 10).toStringList().isEmpty())
                    artifactRow = r;
                else
                    noArtifactRow = r;
            }
            QVERIFY(artifactRow >= 0 && noArtifactRow >= 0);
            list->selectionModel()->setCurrentIndex(list->model()->index(artifactRow, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            QVERIFY(openFileBtn->isEnabled() && openFolderBtn->isEnabled());
            list->selectionModel()->setCurrentIndex(list->model()->index(noArtifactRow, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            QVERIFY(!openFileBtn->isEnabled() && !openFolderBtn->isEnabled());

            list->selectionModel()->setCurrentIndex(list->model()->index(0, 0), QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            QVERIFY(deleteBtn->isEnabled());
            QCOMPARE(list->selectionModel()->selectedRows(0).size(), 1);
            deleteBtn->click();
            QApplication::processEvents();
            QCOMPARE(tasks->history().size(), 1);
            QCOMPARE(list->model()->rowCount(), 1);
            clearBtn->click();
            QApplication::processEvents();
            QCOMPARE(list->model()->rowCount(), 0);
            const QPointer<QWidget> oldPane(pane);
            emit tabs->tabCloseRequested(tabs->indexOf(pane));
            QTRY_VERIFY(!oldPane);
            taskBtn->click(); QApplication::processEvents();
            QVERIFY(dynamic_cast<WorkspacePane*>(window.findChild<QWidget*>(QStringLiteral("taskCenter"))) != nullptr);
        }
        // Re-verify SQLite persisted empty state after clear
        quesail::BackgroundTasks check(nullptr, quesail::backgroundTaskStorePath(dir.path()));
        QCOMPARE(check.history().size(), 0);
    }

    void settingsApplyFeedbackTooltipsAndFormatToolbarNoElide() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString storePath = quesail::localStorePath(dir.path());
        ApplicationSettings initial;
        saveApplicationSettings(storePath, initial);

        QWidget host;
        ApplicationSettingsEditor editor(&host, storePath, initial);
        QTimer::singleShot(0, &host, [&] {
            auto* dialog = host.findChild<QDialog*>(QStringLiteral("applicationSettings"));
            QVERIFY(dialog && dialog->isVisible());
            const auto closeGuard = qScopeGuard([&] { dialog->reject(); });

            QApplication::processEvents();
            // Verify SQL 格式化 toolbar buttons and selects are not squeezed/elided
            const QStringList toolbarNames = {
                QStringLiteral("formatPreset"),
                QStringLiteral("applyFormatPreset"),
                QStringLiteral("saveFormatProfile"),
                QStringLiteral("deleteFormatProfile"),
                QStringLiteral("importFormatConfig"),
                QStringLiteral("exportFormatConfig"),
                QStringLiteral("formatScopeSelect"),
                QStringLiteral("resetFormatScope"),
            };
            for (const QString& name : toolbarNames) {
                auto* w = dialog->findChild<QWidget*>(name);
                QVERIFY2(w != nullptr, qPrintable(QStringLiteral("Missing widget: %1").arg(name)));
                QVERIFY2(w->isVisible(), qPrintable(QStringLiteral("Hidden widget: %1").arg(name)));
                QVERIFY2(!w->toolTip().isEmpty(), qPrintable(QStringLiteral("Missing tooltip: %1").arg(name)));
                QVERIFY2(w->width() >= w->sizeHint().width(),
                         qPrintable(QStringLiteral("Elided widget %1: width=%2 < sizeHint=%3")
                                        .arg(name)
                                        .arg(w->width())
                                        .arg(w->sizeHint().width())));
            }

            // Helper to assert control + its preference row & label carry tooltips
            auto checkRowTooltip = [&](const QString& objName) {
                auto* ctrl = dialog->findChild<QWidget*>(objName);
                QVERIFY2(ctrl != nullptr, qPrintable(QStringLiteral("Missing setting control: %1").arg(objName)));
                QVERIFY2(!ctrl->toolTip().isEmpty(), qPrintable(QStringLiteral("Missing control tooltip: %1").arg(objName)));
                QWidget* row = ctrl->parentWidget();
                while (row && row->objectName() != QLatin1String("preferenceFirstRow") &&
                       row->objectName() != QLatin1String("preferenceNextRow")) {
                    row = row->parentWidget();
                }
                QVERIFY2(row != nullptr, qPrintable(QStringLiteral("Missing preference row for: %1").arg(objName)));
                QVERIFY2(!row->toolTip().isEmpty(), qPrintable(QStringLiteral("Missing row tooltip: %1").arg(objName)));
                auto* label = row->findChild<QLabel*>(QStringLiteral("preferenceLabel"));
                QVERIFY2(label != nullptr && !label->toolTip().isEmpty(),
                         qPrintable(QStringLiteral("Missing label tooltip: %1").arg(objName)));
            };

            checkRowTooltip(QStringLiteral("formatIndentWidth"));
            checkRowTooltip(QStringLiteral("formatKeywordCase"));
            checkRowTooltip(QStringLiteral("formatColumnLimit"));

            auto* categories = dialog->findChild<QListWidget*>(QStringLiteral("settingsCategories"));
            QVERIFY(categories);
            categories->setCurrentRow(0);
            QApplication::processEvents();
            checkRowTooltip(QStringLiteral("settingsRestoreWorkspace"));
            checkRowTooltip(QStringLiteral("settingsThemeMode"));

            categories->setCurrentRow(1);
            QApplication::processEvents();
            checkRowTooltip(QStringLiteral("settingsEditorFontFamily"));

            categories->setCurrentRow(2);
            QApplication::processEvents();
            checkRowTooltip(QStringLiteral("settingsQueryRowLimit"));

            auto* applyBtn = dialog->findChild<QPushButton*>(QStringLiteral("settingsApplyButton"));
            auto* feedback = dialog->findChild<QLabel*>(QStringLiteral("settingsApplyFeedback"));
            QVERIFY(applyBtn && feedback);
            QVERIFY(!applyBtn->toolTip().isEmpty());
            QVERIFY(!feedback->isVisible());
            applyBtn->click();
            QApplication::processEvents();
            QVERIFY(dialog->isVisible());
            QVERIFY(feedback->isVisible());
            QVERIFY(!feedback->text().isEmpty());
        });
        QVERIFY(!editor.open(quesail::sql::compiler::Dialect::PostgreSQL, {}, 3, {}));
    }

    void mysqlEventCommentNoClientLimitFormatCopyAndInitialFocus() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("ev-mysql");
        profile.name = QStringLiteral("local-mysql");
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.database = QStringLiteral("test_db");

        quesail::MysqlEventDefinition original;
        original.database = QStringLiteral("test_db");
        original.schema = QStringLiteral("test_db");

        quesail::QueryService service;
        MysqlEventPane pane(profile, original, service);
        pane.resize(980, 680);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        QTRY_VERIFY(pane.findChild<QLineEdit*>(QStringLiteral("mysqlEventName"))->hasFocus());

        auto* nameEdit = pane.findChild<QLineEdit*>(QStringLiteral("mysqlEventName"));
        auto* body = pane.findChild<SqlEditor*>(QStringLiteral("mysqlEventBody"));
        auto* comment = pane.findChild<QPlainTextEdit*>(QStringLiteral("mysqlEventComment"));
        auto* preview = pane.findChild<SqlReadOnlyView*>(QStringLiteral("mysqlEventSqlPreview"));
        auto* tabs = pane.findChild<QTabWidget*>(QStringLiteral("mysqlEventTabs"));
        auto* copyBtn = pane.findChild<QToolButton*>(QStringLiteral("copyMysqlEventSql"));
        auto* formatBtn = pane.findChild<QToolButton*>(QStringLiteral("formatMysqlEventSql"));
        QVERIFY(nameEdit && body && comment && preview && tabs && copyBtn && formatBtn);

        // Comment UI matches Table Design: QPlainTextEdit with placeholder and no 64-char client cap
        QVERIFY(!comment->placeholderText().isEmpty());
        const QString longComment = QStringLiteral("event_note_") + QString(85, QLatin1Char('x')) + QStringLiteral("'s");
        QVERIFY(longComment.size() > 64);
        comment->setPlainText(longComment);
        QCOMPARE(comment->toPlainText(), longComment);

        // Body SQL can be copied even before event name is filled
        QApplication::clipboard()->clear();
        body->setPlainText(QStringLiteral("select a,b from t where a=1"));
        QApplication::processEvents();
        QVERIFY(copyBtn->isEnabled());
        copyBtn->click();
        QCOMPARE(QApplication::clipboard()->text(), QStringLiteral("select a,b from t where a=1"));

        // Enter event name -> preview includes full comment without client-side length error
        nameEdit->setText(QStringLiteral("ev_long_note"));
        QApplication::processEvents();
        const QString escapedComment = QString(longComment).replace(QLatin1Char('\''), QStringLiteral("''"));
        QVERIFY(preview->toPlainText().contains(QStringLiteral("COMMENT '%1'").arg(escapedComment)));

        // Top toolbar format button formats event body asynchronously
        QVERIFY(formatBtn->isEnabled());
        formatBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(body->toPlainText().contains(QStringLiteral("SELECT")), 5000);

        // SQL 预览 tab includes Table-Design-aligned preview actions (format & copy)
        tabs->setCurrentIndex(3);
        QApplication::processEvents();
        auto* previewFormat = pane.findChild<QToolButton*>(QStringLiteral("formatSqlPreview"));
        auto* previewCopy = pane.findChild<QToolButton*>(QStringLiteral("copySqlPreview"));
        QVERIFY(previewFormat && previewFormat->isEnabled());
        QVERIFY(previewCopy && previewCopy->isEnabled());
        QApplication::clipboard()->clear();
        previewCopy->click();
        QCOMPARE(QApplication::clipboard()->text(), preview->toPlainText());
    }

    void batchRenameDialogQuickFillSwapAndTablePaneFreeRename() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("my-rename");
        profile.name = QStringLiteral("shop-mysql");
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.database = QStringLiteral("shop");

        quesail::CatalogNode t1, t2;
        t1.kind = t2.kind = QStringLiteral("table");
        t1.database = t2.database = QStringLiteral("shop");
        t1.object = t1.name = QStringLiteral("orders");
        t2.object = t2.name = QStringLiteral("orders_bak");

        quesail::ui::BatchRenameDialog dialog(
            profile, {t1, t2}, {QStringLiteral("orders"), QStringLiteral("orders_bak"), QStringLiteral("taken")});
        dialog.show();
        QVERIFY(QTest::qWaitForWindowExposed(&dialog));

        auto* table = dialog.findChild<QTableWidget*>(QStringLiteral("batchRenameTable"));
        auto* executeBtn = dialog.findChild<QPushButton*>(QStringLiteral("batchRenameExecuteButton"));
        auto* previewToggle = dialog.findChild<QToolButton*>(QStringLiteral("batchRenamePreviewToggle"));
        auto* previewView = dialog.findChild<SqlReadOnlyView*>(QStringLiteral("batchRenameSqlPreview"));
        QVERIFY(table && executeBtn && previewToggle && previewView);
        QVERIFY(!executeBtn->isEnabled());
        QVERIFY(!previewView->isVisible());

        // Quick-fill prefix / suffix / find-replace / reset
        dialog.findChild<QLineEdit*>(QStringLiteral("batchRenamePrefixInput"))->setText(QStringLiteral("pre_"));
        dialog.findChild<QToolButton*>(QStringLiteral("batchRenameApplyPrefix"))->click();
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("pre_orders"));
        dialog.findChild<QLineEdit*>(QStringLiteral("batchRenameSuffixInput"))->setText(QStringLiteral("_v2"));
        dialog.findChild<QToolButton*>(QStringLiteral("batchRenameApplySuffix"))->click();
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("pre_orders_v2"));
        dialog.findChild<QLineEdit*>(QStringLiteral("batchRenameFindInput"))->setText(QStringLiteral("pre_"));
        dialog.findChild<QLineEdit*>(QStringLiteral("batchRenameReplaceInput"))->setText(QStringLiteral("new_"));
        dialog.findChild<QToolButton*>(QStringLiteral("batchRenameApplyReplace"))->click();
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("new_orders_v2"));
        dialog.findChild<QToolButton*>(QStringLiteral("batchRenameReset"))->click();
        QCOMPARE(table->item(0, 1)->text(), QStringLiteral("orders"));

        // External conflict blocks Execute
        table->item(0, 1)->setText(QStringLiteral("taken"));
        QApplication::processEvents();
        QVERIFY(dialog.plan().hasBlockingErrors);
        QVERIFY(!executeBtn->isEnabled());

        // Swap orders <-> orders_bak enables Execute and shows atomic RENAME TABLE preview
        table->item(0, 1)->setText(QStringLiteral("orders_bak"));
        table->item(1, 1)->setText(QStringLiteral("orders"));
        QApplication::processEvents();
        QVERIFY(!dialog.plan().hasBlockingErrors);
        QVERIFY(dialog.plan().usesAtomicMysqlSwap);
        QVERIFY(executeBtn->isEnabled());
        previewToggle->click();
        QApplication::processEvents();
        QVERIFY(previewView->isVisible());
        QVERIFY(previewView->toPlainText().contains(QStringLiteral("RENAME TABLE")));

        // TablePane allows editing existing table name when dialect supports rename
        quesail::TableDefinition def;
        def.exists = true;
        def.detailsLoaded = true;
        def.node = t1;
        quesail::TableColumn col;
        col.name = col.originalName = QStringLiteral("id");
        col.type = QStringLiteral("INT");
        def.columns.push_back(col);
        TablePane pane(profile, t1, true);
        pane.acceptDefinition(def);
        auto* nameInput = pane.findChild<QLineEdit*>(QStringLiteral("tableName"));
        auto* sqlPreview = pane.findChild<SqlReadOnlyView*>(QStringLiteral("tableSqlPreview"));
        QVERIFY(nameInput && sqlPreview);
        QVERIFY(!nameInput->isReadOnly());
        nameInput->setText(QStringLiteral("orders_renamed"));
        QApplication::processEvents();
        QVERIFY(pane.dirty());
        QVERIFY(sqlPreview->toPlainText().contains(QStringLiteral("RENAME TABLE")));
    }

    void serverDashboardPaneRendersFiltersAndPausesWhenHidden() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("dash-mysql");
        profile.name = QStringLiteral("prod-mysql");
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.database = QStringLiteral("app");

        QHash<QString, QString> status = {
            {QStringLiteral("Questions"), QStringLiteral("100")},
            {QStringLiteral("Connections"), QStringLiteral("20")},
            {QStringLiteral("Threads_connected"), QStringLiteral("9")},
            {QStringLiteral("Threads_running"), QStringLiteral("2")},
            {QStringLiteral("Bytes_received"), QStringLiteral("1024")},
            {QStringLiteral("Bytes_sent"), QStringLiteral("4096")},
            {QStringLiteral("Slow_queries"), QStringLiteral("0")},
            {QStringLiteral("Uptime"), QStringLiteral("846720")},
            {QStringLiteral("Innodb_buffer_pool_reads"), QStringLiteral("2")},
            {QStringLiteral("Innodb_buffer_pool_read_requests"), QStringLiteral("10000")},
            {QStringLiteral("Com_select"), QStringLiteral("50")},
            {QStringLiteral("Com_delete"), QStringLiteral("4")},
        };
        QHash<QString, QString> vars = {{QStringLiteral("max_connections"), QStringLiteral("151")}};
        const auto s1 = quesail::buildMySqlDashboardSnapshot(status, vars, {}, 10000, QStringLiteral("8.4.11"));
        status[QStringLiteral("Questions")] = QStringLiteral("125");
        status[QStringLiteral("Bytes_sent")] = QStringLiteral("20480");
        const auto s2 = quesail::buildMySqlDashboardSnapshot(status, vars, s1.nextCounters, 15000, QStringLiteral("8.4.11"));

        ServerDashboardPane pane(profile);
        pane.resize(1100, 760);
        pane.applySnapshot(s1);
        pane.applySnapshot(s2);
        pane.show();
        QVERIFY(QTest::qWaitForWindowExposed(&pane));
        QCOMPARE(pane.kpiCardCount(), 8);
        QCOMPARE(pane.chartCount(), 4);
        QCOMPARE(pane.refreshIntervalMs(), 5000);
        QTRY_VERIFY(pane.isRefreshTimerActive());

        // Filter status variables table
        auto* filter = pane.findChild<QLineEdit*>(QStringLiteral("serverDashboardStatusFilter"));
        auto* table = pane.findChild<QTableView*>(QStringLiteral("serverDashboardStatusTable"));
        QVERIFY(filter && table && table->model());
        const int totalRows = table->model()->rowCount();
        QVERIFY(totalRows >= 10);
        filter->setText(QStringLiteral("Com_delete"));
        QApplication::processEvents();
        QCOMPARE(table->model()->rowCount(), 1);

        // Collapse / expand status variables section
        auto* toggle = pane.findChild<QToolButton*>(QStringLiteral("serverDashboardStatusToggle"));
        auto* panel = pane.findChild<QWidget*>(QStringLiteral("serverDashboardStatusPanel"));
        QVERIFY(toggle && panel);
        QVERIFY(panel->isVisible());
        toggle->click();
        QApplication::processEvents();
        QVERIFY(!panel->isVisible());
        toggle->click();
        QApplication::processEvents();
        QVERIFY(panel->isVisible());

        // Verify Dashboard gauge vector icon renders non-null and large byte-rate chart paints cleanly
        QVERIFY(!quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Dashboard, false).isNull());
        status[QStringLiteral("Bytes_sent")] = QStringLiteral("2520000"); // ~488 KB/s
        const auto s3 = quesail::buildMySqlDashboardSnapshot(status, vars, s2.nextCounters, 20000, QStringLiteral("8.4.11"));
        pane.applySnapshot(s3);
        QApplication::processEvents();
        QVERIFY(!pane.grab().isNull());

        // Visibility power-saving: hiding pauses timer, showing resumes timer
        pane.hide();
        QApplication::processEvents();
        QVERIFY(!pane.isRefreshTimerActive());
        pane.show();
        QApplication::processEvents();
        QTRY_VERIFY(pane.isRefreshTimerActive());
    }

    void workspaceTabsCompactWidthAndSpacing() {
        quesail::ui::WorkspaceTabs tabs;
        quesail::ui::applyTheme(&tabs);
        WorkspaceTabSettings compactSettings;
        compactSettings.compact = true;
        compactSettings.foldInactive = false;
        tabs.applyPreferences(compactSettings);
        tabs.resize(1200, 300);
        const int shortIdx = tabs.insertWorkspace(new QWidget, QIcon(), QStringLiteral("查询 1"));
        const int longIdx = tabs.insertWorkspace(
            new QWidget, QIcon(), QStringLiteral("very-long-production-database-connection-query-tab-title"));
        tabs.show();
        QVERIFY(QTest::qWaitForWindowExposed(&tabs));
        QApplication::processEvents();
        const int compactShortW = tabs.tabBar()->tabRect(shortIdx).width();
        const int compactLongW = tabs.tabBar()->tabRect(longIdx).width();
        QVERIFY2(compactLongW <= 164, qPrintable(QStringLiteral("compactLongW=%1").arg(compactLongW)));
        QVERIFY2(compactShortW >= 48 && compactShortW <= 110,
                 qPrintable(QStringLiteral("compactShortW=%1").arg(compactShortW)));

        WorkspaceTabSettings stdSettings = compactSettings;
        stdSettings.compact = false;
        tabs.applyPreferences(stdSettings);
        QApplication::processEvents();
        const int stdLongW = tabs.tabBar()->tabRect(longIdx).width();
        QVERIFY2(stdLongW <= 210, qPrintable(QStringLiteral("stdLongW=%1").arg(stdLongW)));
    }

    void renameConnectionDialogValidatesAndSubmits() {
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("conn-1");
        profile.name = QStringLiteral("prod-mysql");
        profile.driver = quesail::DatabaseKind::MySQL;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 3306;

        RenameConnectionDialog dialog(profile, {QStringLiteral("staging-pg")});
        auto* input = dialog.findChild<QLineEdit*>(QStringLiteral("renameConnectionInput"));
        auto* err = dialog.findChild<QLabel*>(QStringLiteral("renameConnectionError"));
        auto* confirm = dialog.findChild<QPushButton*>(QStringLiteral("confirmRenameConnection"));
        QVERIFY(input && err && confirm);

        // Initially unchanged -> disabled
        QCOMPARE(input->text(), QStringLiteral("prod-mysql"));
        QVERIFY(!confirm->isEnabled());

        // Case-insensitive duplicate -> disabled with error
        input->setText(QStringLiteral("STAGING-PG"));
        QVERIFY(!confirm->isEnabled());
        QVERIFY(!err->text().isEmpty());

        // Empty / whitespace -> disabled with error
        input->setText(QStringLiteral("   "));
        QVERIFY(!confirm->isEnabled());
        QVERIFY(!err->text().isEmpty());

        // Valid new name -> enabled and accepted with trimmed text
        input->setText(QStringLiteral("  prod-mysql-primary  "));
        QVERIFY(confirm->isEnabled());
        QVERIFY(err->text().isEmpty());
        confirm->click();
        QCOMPARE(dialog.result(), QDialog::Accepted);
        QCOMPARE(dialog.connectionName(), QStringLiteral("prod-mysql-primary"));
    }

    void aboutSettingsPageSearchLogsBundleAndThemes() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logsDir = dir.filePath(QStringLiteral("logs"));
        QVERIFY(quesail::configureAppLogger(logsDir, 1024 * 1024, 3));
        const auto loggerCleanup = qScopeGuard([] { quesail::shutdownAppLogger(); });
        quesail::setLogLevel(quesail::LogLevel::Debug);
        quesail::registerRedactedSecret(QStringLiteral("super-secret-token-xyz"));
        quesail::logMessage(quesail::LogLevel::Info, QStringLiteral("test"),
                            QStringLiteral("hello password=topsecret super-secret-token-xyz"));
        quesail::logMessage(quesail::LogLevel::Debug, QStringLiteral("test"),
                            QStringLiteral("debug trace line 42"));
        QVERIFY(quesail::appLogTotalBytes() > 0);
        const QString readBack = quesail::readRecentAppLogText(64 * 1024);
        QVERIFY(readBack.contains(QStringLiteral("debug trace line 42")));
        QVERIFY(!readBack.contains(QStringLiteral("topsecret")));
        QVERIFY(!readBack.contains(QStringLiteral("super-secret-token-xyz")));
        QVERIFY(readBack.contains(QStringLiteral("[redacted]")));

        // Settings persistence & sanitized bundle round-trip
        const QString storePath = dir.filePath(QStringLiteral("settings.json"));
        ApplicationSettings initial;
        initial.debugLogEnabled = true;
        initial.uiLanguage = QStringLiteral("en_US");
        initial.restoreWorkspace = false;
        saveApplicationSettings(storePath, initial);
        const ApplicationSettings loaded = loadApplicationSettings(storePath);
        QVERIFY(loaded.debugLogEnabled);
        QCOMPARE(loaded.uiLanguage, QStringLiteral("en_US"));
        QVERIFY(!loaded.restoreWorkspace);
        const QByteArray bundle = exportSanitizedSettingsBundle(loaded);
        ApplicationSettings imported;
        QString err;
        QVERIFY2(importSanitizedSettingsBundle(bundle, imported, &err), qPrintable(err));
        QVERIFY(imported.debugLogEnabled);
        QCOMPARE(imported.uiLanguage, QStringLiteral("en_US"));
        QVERIFY(!imported.restoreWorkspace);

        // About page UI, clipboard copy, debug log actions, search & 4-theme refresh
        const QString prevTheme = quesail::currentThemeId();
        const auto themeCleanup = qScopeGuard([&prevTheme] { quesail::setCurrentThemeId(prevTheme); });
        ApplicationSettingsEditor editor(nullptr, storePath, loaded);
        bool accepted = false;
        QTimer::singleShot(0, [&] {
            auto *dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
            QVERIFY(dialog);
            const auto closer = qScopeGuard([&] { if (dialog->isVisible()) dialog->reject(); });
            auto *categories = dialog->findChild<QListWidget *>(QStringLiteral("settingsCategories"));
            auto *pages = dialog->findChild<QStackedWidget *>(QStringLiteral("settingsPages"));
            auto *search = dialog->findChild<QLineEdit *>(QStringLiteral("settingsSearch"));
            auto *searchResults = dialog->findChild<QListWidget *>(QStringLiteral("settingsSearchResults"));
            QVERIFY(categories && pages && search && searchResults);
            QCOMPARE(categories->count(), 13);
            QCOMPARE(pages->count(), 13);
            QCOMPARE(categories->item(aboutSettingsCategory)->text(), QStringLiteral("关于我们"));

            for (const QString &kw : {QStringLiteral("支持信息"), QStringLiteral("配置导入与导出"),
                                      QStringLiteral("调试日志"), QStringLiteral("开源仓库")}) {
                search->setText(kw);
                QApplication::processEvents();
                QVERIFY2(searchResults->count() >= 1, qPrintable(QStringLiteral("No result for: %1").arg(kw)));
                searchResults->setCurrentRow(0);
                QTest::keyClick(search, Qt::Key_Return);
                QApplication::processEvents();
                QCOMPARE(categories->currentRow(), aboutSettingsCategory);
            }

            QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("aboutVersionValue")));
            QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("aboutRuntimeValue")));
            QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("aboutOsValue")));
            QVERIFY(dialog->findChild<QLabel *>(QStringLiteral("aboutArchValue")));
            auto *copySupport = dialog->findChild<QPushButton *>(QStringLiteral("aboutCopySupportInfo"));
            auto *debugToggle = dialog->findChild<QCheckBox *>(QStringLiteral("settingsDebugLogEnabled"));
            auto *copyLogs = dialog->findChild<QPushButton *>(QStringLiteral("aboutCopyLogs"));
            auto *clearLogs = dialog->findChild<QPushButton *>(QStringLiteral("aboutClearLogs"));
            auto *repoCard = dialog->findChild<QWidget *>(QStringLiteral("aboutLinkRepo"));
            QVERIFY(copySupport && debugToggle && copyLogs && clearLogs && repoCard);
            QVERIFY(debugToggle->isChecked());
            dialog->resize(1080, 700);
            QApplication::processEvents();
            QVERIFY2(repoCard->height() >= 68, qPrintable(QStringLiteral("repoCard height=%1").arg(repoCard->height())));
            if (const QString shotPath = qEnvironmentVariable("QUESAIL_ABOUT_SETTINGS_SCREENSHOT"); !shotPath.isEmpty()) {
                quesail::setCurrentThemeId(QStringLiteral("light"));
                quesail::ui::applyPreferencesTheme(*dialog);
                QApplication::processEvents();
                QVERIFY(dialog->grab().save(shotPath));
            }
            if (const QString darkPath = qEnvironmentVariable("QUESAIL_ABOUT_SETTINGS_DARK_SCREENSHOT"); !darkPath.isEmpty()) {
                quesail::setCurrentThemeId(QStringLiteral("dark"));
                quesail::ui::applyPreferencesTheme(*dialog);
                QApplication::processEvents();
                QVERIFY(dialog->grab().save(darkPath));
            }

            copySupport->click();
            QApplication::processEvents();
            QVERIFY(QApplication::clipboard()->text().contains(QStringLiteral("Quesail Version:")));

            copyLogs->click();
            QApplication::processEvents();
            QVERIFY(QApplication::clipboard()->text().contains(QStringLiteral("debug trace line 42")));

            debugToggle->setChecked(false);
            QCOMPARE(quesail::logLevel(), quesail::LogLevel::Info);
            clearLogs->click();
            QApplication::processEvents();
            QCOMPARE(quesail::appLogTotalBytes(), qint64(0));

            for (const QString &themeId : {QStringLiteral("light"), QStringLiteral("dark"),
                                           QStringLiteral("light-yellow"), QStringLiteral("light-green")}) {
                quesail::setCurrentThemeId(themeId);
                quesail::ui::applyPreferencesTheme(*dialog);
                QApplication::processEvents();
            }
            accepted = true;
            dialog->reject();
        });
        QVERIFY(!editor.open(quesail::sql::compiler::Dialect::SQLite, {}, aboutSettingsCategory, {}));
        QVERIFY(accepted);
        quesail::clearRedactedSecrets();
    }

    void queryResultPanelMaximizeRestoreAndCmdJToggle() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString prevTheme = quesail::currentThemeId();
        const auto restoreTheme = qScopeGuard([&prevTheme] { quesail::setCurrentThemeId(prevTheme); });

        MainWindow window(dir.path());
        window.resize(1160, 720);
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        auto *pane = window.findChild<QueryPane *>();
        QVERIFY(pane);
        auto *maxBtn = pane->findChild<QToolButton *>(QStringLiteral("toggleMaximizeResultPanel"));
        auto *hideBtn = pane->findChild<QToolButton *>(QStringLiteral("hideResultPanel"));
        auto *corner = pane->findChild<QWidget *>(QStringLiteral("resultPanelCornerControls"));
        QVERIFY(maxBtn && hideBtn && corner);
        QVERIFY(pane->resultTabs->cornerWidget(Qt::TopRightCorner) == corner);
        QVERIFY(maxBtn->height() <= 20 && hideBtn->height() <= 20);
        QVERIFY(corner->rect().contains(maxBtn->geometry()));
        QVERIFY(corner->rect().contains(hideBtn->geometry()));
        QVERIFY(maxBtn->height() < pane->resultTabs->tabBar()->height());
        auto *editorHost = pane->resultSplitter->widget(0);
        QVERIFY(editorHost);
        QVERIFY(!pane->resultPanelMaximized && !pane->editorFocus);
        QVERIFY(editorHost->isVisible() && pane->resultArea->isVisible());

        // Preview/Definition QueryPane tabs should not show corner controls
        QueryPane previewPane({}, quesail::WorkspaceTabKind::Preview);
        QVERIFY(!previewPane.findChild<QToolButton *>(QStringLiteral("toggleMaximizeResultPanel")));
        QVERIFY(!previewPane.findChild<QToolButton *>(QStringLiteral("hideResultPanel")));

        // Capture Light & Dark screenshots of the normal corner bar
        if (const QString lightPath = qEnvironmentVariable("QUESAIL_PANEL_CORNER_LIGHT"); !lightPath.isEmpty()) {
            quesail::setCurrentThemeId(QStringLiteral("light"));
            quesail::ui::applyTheme(&window);
            QApplication::processEvents();
            QVERIFY(pane->resultArea->grab(QRect(0, 0, pane->resultArea->width(), 64)).save(lightPath));
        }
        if (const QString darkPath = qEnvironmentVariable("QUESAIL_PANEL_CORNER_DARK"); !darkPath.isEmpty()) {
            quesail::setCurrentThemeId(QStringLiteral("dark"));
            quesail::ui::applyTheme(&window);
            QApplication::processEvents();
            QVERIFY(pane->resultArea->grab(QRect(0, 0, pane->resultArea->width(), 64)).save(darkPath));
        }

        // Maximize -> hides editor, checks button, updates tooltip
        maxBtn->click();
        QApplication::processEvents();
        QVERIFY(pane->resultPanelMaximized && !pane->editorFocus);
        QVERIFY(!editorHost->isVisible() && pane->resultArea->isVisible());
        QVERIFY(maxBtn->isChecked());
        QCOMPARE(maxBtn->toolTip(), QStringLiteral("还原结果面板"));
        if (const QString maxDarkPath = qEnvironmentVariable("QUESAIL_PANEL_CORNER_MAX_DARK"); !maxDarkPath.isEmpty()) {
            quesail::setCurrentThemeId(QStringLiteral("dark"));
            quesail::ui::applyTheme(&window);
            QApplication::processEvents();
            QVERIFY(pane->resultArea->grab(QRect(0, 0, pane->resultArea->width(), 64)).save(maxDarkPath));
        }

        // Restore -> shows editor again
        maxBtn->click();
        QApplication::processEvents();
        QVERIFY(!pane->resultPanelMaximized && !pane->editorFocus);
        QVERIFY(editorHost->isVisible() && pane->resultArea->isVisible());
        QVERIFY(!maxBtn->isChecked());
        QCOMPARE(maxBtn->toolTip(), QStringLiteral("最大化结果面板"));

        // Maximize then Hide -> restores editor and hides result panel
        maxBtn->click();
        QApplication::processEvents();
        hideBtn->click();
        QApplication::processEvents();
        QVERIFY(!pane->resultPanelMaximized && pane->editorFocus);
        QVERIFY(editorHost->isVisible() && !pane->resultArea->isVisible());

        // Trigger Cmd/Ctrl+J menu action -> toggles result panel visible -> hidden
        auto *toggleAct = window.findChild<QAction *>(QStringLiteral("menuToggleResultPanel"));
        QVERIFY(toggleAct);
        QCOMPARE(toggleAct->shortcut(), QKeySequence(QStringLiteral("Ctrl+J")));
        toggleAct->trigger();
        QApplication::processEvents();
        QVERIFY(!pane->editorFocus && pane->resultArea->isVisible());
        toggleAct->trigger();
        QApplication::processEvents();
        QVERIFY(pane->editorFocus && !pane->resultArea->isVisible());
    }

    void sqlOutlineHoverHighlightsEditorRange() {
        auto *editor = new SqlEditor;
        auto *outlineToggle = new QToolButton;
        SqlEditorArea area(editor, outlineToggle, true);
        outlineToggle->setParent(&area);
        area.resize(900, 640);
        area.show();

        auto *tree = area.findChild<QTreeWidget *>(QStringLiteral("sqlOutlineTree"));
        QVERIFY(tree);
        QVERIFY(tree->hasMouseTracking());
        QVERIFY(tree->viewport()->hasMouseTracking());

        editor->setDiagnosticContext(quesail::DatabaseKind::Dameng);
        editor->setPlainText(QStringLiteral(
            "CREATE OR REPLACE PROCEDURE p_demo AS\n"
            "BEGIN\n"
            "  IF 1 = 1 THEN\n"
            "    SELECT 1 FROM dual;\n"
            "  END IF;\n"
            "END;\n"));
        QTRY_VERIFY_WITH_TIMEOUT(tree->isEnabled() && tree->topLevelItemCount() > 0, 5000);
        tree->expandAll();
        QApplication::processEvents();

        QTreeWidgetItem *target = nullptr;
        for (QTreeWidgetItemIterator it(tree); *it; ++it) {
            if ((*it)->parent() && (*it)->data(0, Qt::UserRole + 1).toInt() > (*it)->data(0, Qt::UserRole).toInt()) {
                target = *it;
                break;
            }
        }
        if (!target)
            target = tree->topLevelItem(0);
        QVERIFY(target);

        const int expectedBegin = target->data(0, Qt::UserRole).toInt();
        const int expectedEnd = target->data(0, Qt::UserRole + 1).toInt();
        QVERIFY(expectedEnd > expectedBegin);

        const QRect itemRect = tree->visualItemRect(target);
        QVERIFY(!itemRect.isEmpty());
        const QPoint hoverPos = itemRect.center();

        auto sendMove = [&](const QPoint &pt) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            QMouseEvent ev(QEvent::MouseMove, QPointF(pt), QPointF(tree->viewport()->mapToGlobal(pt)),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
#else
            QMouseEvent ev(QEvent::MouseMove, QPointF(pt), Qt::NoButton, Qt::NoButton, Qt::NoModifier);
#endif
            QApplication::sendEvent(tree->viewport(), &ev);
        };

        // 1. Hover expanded child node -> soft highlight without selecting text or moving cursor
        sendMove(hoverPos);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(expectedBegin, expectedEnd));
        QVERIFY(!editor->textCursor().hasSelection());
        const QColor expectedHover = SqlEditor::hoverHighlightColor();
        const QColor selectionColor(quesail::activeThemeSpec().editor.selectionBg);
        bool foundHoverSelection = false;
        for (const auto &sel : editor->extraSelections()) {
            if (sel.cursor.selectionStart() == expectedBegin &&
                sel.cursor.selectionEnd() == expectedEnd &&
                sel.format.background().color() == expectedHover &&
                sel.format.background().color() != selectionColor) {
                foundHoverSelection = true;
                break;
            }
        }
        QVERIFY(foundHoverSelection);

        // 2. Collapse to single top-level row, hover it, then move to guaranteed blank space -> clear highlight
        tree->collapseAll();
        QApplication::processEvents();
        QTreeWidgetItem *rootItem = tree->topLevelItem(0);
        QVERIFY(rootItem);
        const int rootBegin = rootItem->data(0, Qt::UserRole).toInt();
        const int rootEnd = rootItem->data(0, Qt::UserRole + 1).toInt();
        QVERIFY(rootEnd > rootBegin);
        const QRect rootRect = tree->visualItemRect(rootItem);
        QVERIFY(!rootRect.isEmpty());
        const QPoint rootHoverPos = rootRect.center();
        const QPoint blankPos(4, tree->viewport()->height() - 4);
        QVERIFY(tree->itemAt(blankPos) == nullptr);

        sendMove(rootHoverPos);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(rootBegin, rootEnd));
        sendMove(blankPos);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(-1, -1));

        // 3. Hover again then Leave viewport -> clear highlight
        sendMove(rootHoverPos);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(rootBegin, rootEnd));
        QEvent leaveEv(QEvent::Leave);
        QApplication::sendEvent(tree->viewport(), &leaveEv);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(-1, -1));

        // 4. Hover again then click item -> clear hover highlight and select range
        sendMove(rootHoverPos);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(rootBegin, rootEnd));
        emit tree->itemClicked(rootItem, 0);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(-1, -1));
        QCOMPARE(editor->textCursor().selectionStart(), rootBegin);
        QCOMPARE(editor->textCursor().selectionEnd(), rootEnd);

        // 5. Hover again then close outline -> clear highlight
        sendMove(rootHoverPos);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(rootBegin, rootEnd));
        area.setOutlineOpen(false);
        QCOMPARE(editor->hoverHighlightRange(), qMakePair(-1, -1));
    }

    void postgresExtendedObjectsDdlEditAndTableDdlPane() {
        using namespace quesail;
        ConnectionProfile pg;
        pg.id = QStringLiteral("pg-test");
        pg.name = QStringLiteral("pg-local");
        pg.driver = DatabaseKind::PostgreSQL;
        pg.database = QStringLiteral("app");

        // 1. supportsExtendedObjectEdit & baseNodeActions
        for (const QString &kind : {QStringLiteral("domain"), QStringLiteral("foreignTable"),
                                    QStringLiteral("collation"), QStringLiteral("type"),
                                    QStringLiteral("extension"), QStringLiteral("publication"),
                                    QStringLiteral("subscription"), QStringLiteral("eventTrigger"),
                                    QStringLiteral("rule")}) {
            QVERIFY2(supportsExtendedObjectEdit(DatabaseKind::PostgreSQL, kind), qPrintable(kind));
            const auto acts = baseNodeActions(kind, true, DatabaseKind::PostgreSQL);
            QVERIFY2(acts.contains(NodeAction::EditSource), qPrintable(kind));
            QVERIFY2(acts.contains(NodeAction::Definition), qPrintable(kind));
        }
        QVERIFY(!supportsExtendedObjectEdit(DatabaseKind::SQLServer, QStringLiteral("filegroup")));

        // 2. extendedObjectEditScript
        {
            CatalogNode dom{QStringLiteral("domain"), QStringLiteral("pos_amt"), QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("pos_amt")};
            const QString domScript = extendedObjectEditScript(pg, dom, QStringLiteral("CREATE DOMAIN \"public\".\"pos_amt\" AS numeric(12,2);"));
            QVERIFY(domScript.contains(QStringLiteral("-- CREATE DOMAIN \"public\".\"pos_amt\"")));
            QVERIFY(domScript.contains(QStringLiteral("ALTER DOMAIN \"public\".\"pos_amt\"")));

            CatalogNode ft{QStringLiteral("foreignTable"), QStringLiteral("ext_u"), QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("ext_u")};
            const QString ftScript = extendedObjectEditScript(pg, ft, QStringLiteral("CREATE FOREIGN TABLE \"public\".\"ext_u\" ();"));
            QVERIFY(ftScript.contains(QStringLiteral("ALTER FOREIGN TABLE \"public\".\"ext_u\"")));

            CatalogNode co{QStringLiteral("collation"), QStringLiteral("zh_c"), QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("zh_c")};
            const QString coScript = extendedObjectEditScript(pg, co, QStringLiteral("CREATE COLLATION \"public\".\"zh_c\" (LOCALE = 'zh_CN');"));
            QVERIFY(coScript.contains(QStringLiteral("ALTER COLLATION \"public\".\"zh_c\" REFRESH VERSION;")));

            CatalogNode rl{QStringLiteral("rule"), QStringLiteral("r_no_del"), QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("r_no_del")};
            const QString rlScript = extendedObjectEditScript(pg, rl, QStringLiteral("CREATE RULE r_no_del AS ON DELETE TO public.t DO INSTEAD NOTHING;"));
            QVERIFY(rlScript.startsWith(QStringLiteral("CREATE OR REPLACE RULE r_no_del AS")));
        }

        // 3. readExtendedObjectDetails DDL synthesis via fake Database
        struct FakePgDb final : Database {
            std::function<QueryResult(const QString &)> handler;
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                return handler ? handler(sql) : QueryResult{};
            }
            bool healthy() const override { return true; }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("16.2"); }
        };
        FakePgDb db;
        db.handler = [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("t.typtype='d'"))) {
                r.rows = {{QStringLiteral("101"), QStringLiteral("numeric(12,2)"), true, QStringLiteral("0"),
                           QStringLiteral("pg_catalog.default"), QStringLiteral("postgres"), QStringLiteral("amount domain")}};
            } else if (sql.contains(QStringLiteral("contypid=101"))) {
                r.rows = {{QStringLiteral("pos_chk"), QStringLiteral("CHECK ((VALUE >= (0)::numeric))")}};
            } else if (sql.contains(QStringLiteral("t.typname=E'mood'"))) {
                r.rows = {{QStringLiteral("201"), QStringLiteral("e"), QStringLiteral("0"), QStringLiteral("postgres"), QStringLiteral("mood enum")}};
            } else if (sql.contains(QStringLiteral("enumtypid=201"))) {
                r.rows = {{QStringLiteral("ok")}, {QStringLiteral("bad")}};
            } else if (sql.contains(QStringLiteral("t.typname=E'addr'"))) {
                r.rows = {{QStringLiteral("202"), QStringLiteral("c"), QStringLiteral("302"), QStringLiteral("postgres"), QString{}}};
            } else if (sql.contains(QStringLiteral("attrelid=302"))) {
                r.rows = {{QStringLiteral("city"), QStringLiteral("text")}, {QStringLiteral("zip"), QStringLiteral("character varying(10)")}};
            } else if (sql.contains(QStringLiteral("t.typname=E'floatrange'"))) {
                r.rows = {{QStringLiteral("203"), QStringLiteral("r"), QStringLiteral("0"), QStringLiteral("postgres"), QString{}}};
            } else if (sql.contains(QStringLiteral("rngtypid=203"))) {
                r.rows = {{QStringLiteral("double precision"), QStringLiteral("-"), QStringLiteral("float8mi")}};
            } else if (sql.contains(QStringLiteral("c.relkind='f'"))) {
                r.rows = {{QStringLiteral("401"), QStringLiteral("remote_srv"), QStringLiteral("postgres"), QStringLiteral("ext users")}};
            } else if (sql.contains(QStringLiteral("a.attrelid=401")) && sql.contains(QStringLiteral("pg_attrdef"))) {
                r.rows = {{1, QStringLiteral("id"), QStringLiteral("bigint"), true, QString{}},
                          {2, QStringLiteral("name"), QStringLiteral("text"), false, QStringLiteral("'anon'::text")}};
            } else if (sql.contains(QStringLiteral("attfdwoptions"))) {
                r.rows = {{2, QStringLiteral("column_name"), QStringLiteral("full_name")}};
            } else if (sql.contains(QStringLiteral("ftoptions"))) {
                r.rows = {{QStringLiteral("schema_name"), QStringLiteral("remote")}, {QStringLiteral("table_name"), QStringLiteral("users")}};
            } else if (sql.contains(QStringLiteral("pg_collation co")) && sql.contains(QStringLiteral("to_jsonb"))) {
                r.rows = {{QStringLiteral("postgres"), QStringLiteral("icu zh"), QStringLiteral("UTF8"),
                           QStringLiteral(R"({"collprovider":"i","colllocale":"zh-CN","collisdeterministic":false,"collicurules":"& a < b"})")}};
            } else if (sql.contains(QStringLiteral("pg_extension e"))) {
                r.rows = {{QStringLiteral("public"), QStringLiteral("1.10"), true, QStringLiteral("postgres"), QStringLiteral("stats")}};
            } else if (sql.contains(QStringLiteral("pg_publication p"))) {
                r.rows = {{false, true, true, false, QStringLiteral("postgres"), QStringLiteral("pub"), QStringLiteral("true")}};
            } else if (sql.contains(QStringLiteral("pg_publication_tables"))) {
                r.rows = {{QStringLiteral("public"), QStringLiteral("orders")}};
            } else if (sql.contains(QStringLiteral("pg_subscription s"))) {
                r.rows = {{true, QStringLiteral("slot_a"), QStringLiteral("pub_a"), QStringLiteral("postgres"),
                           QStringLiteral("host=10.0.0.1 port=5432 user=repl password=TOP_SECRET_PWD dbname=src")}};
            } else if (sql.contains(QStringLiteral("pg_event_trigger e"))) {
                r.rows = {{QStringLiteral("ddl_command_end"), QStringLiteral("D"),
                           QStringLiteral("CREATE TABLE") + QChar(0x1f) + QStringLiteral("DROP TABLE"),
                           QStringLiteral("public"), QStringLiteral("log_ddl"), QStringLiteral("postgres"), QStringLiteral("audit")}};
            } else if (sql.contains(QStringLiteral("pg_get_ruledef"))) {
                r.rows = {{QStringLiteral("CREATE RULE r_no_del AS\n  ON DELETE TO public.t DO INSTEAD NOTHING;")}};
            }
            return r;
        };

        const auto cancel = cancellation();
        auto fetch = [&](const QString &kind, const QString &name, const QString &schema = QStringLiteral("public")) {
            CatalogNode n{kind, name, QStringLiteral("app"), schema, name};
            const auto d = readExtendedObjectDetails(db, pg, n, cancel);
            return d ? d->sql : QString{};
        };

        const QString domDdl = fetch(QStringLiteral("domain"), QStringLiteral("pos_amt"));
        QVERIFY(domDdl.contains(QStringLiteral("CREATE DOMAIN \"public\".\"pos_amt\" AS numeric(12,2)")));
        QVERIFY(domDdl.contains(QStringLiteral("DEFAULT 0")));
        QVERIFY(domDdl.contains(QStringLiteral("NOT NULL")));
        QVERIFY(domDdl.contains(QStringLiteral("CONSTRAINT \"pos_chk\" CHECK")));
        QVERIFY(domDdl.contains(QStringLiteral("COMMENT ON DOMAIN \"public\".\"pos_amt\" IS 'amount domain';")));

        QVERIFY(fetch(QStringLiteral("type"), QStringLiteral("mood")).contains(QStringLiteral("AS ENUM (\n  'ok',\n  'bad'\n);")));
        QVERIFY(fetch(QStringLiteral("type"), QStringLiteral("addr")).contains(QStringLiteral("  \"city\" text,\n  \"zip\" character varying(10)")));
        QVERIFY(fetch(QStringLiteral("type"), QStringLiteral("floatrange")).contains(QStringLiteral("SUBTYPE_DIFF = float8mi")));

        const QString ftDdl = fetch(QStringLiteral("foreignTable"), QStringLiteral("ext_users"));
        QVERIFY(ftDdl.contains(QStringLiteral("CREATE FOREIGN TABLE \"public\".\"ext_users\"")));
        QVERIFY(ftDdl.contains(QStringLiteral("OPTIONS (column_name 'full_name')")));
        QVERIFY(ftDdl.contains(QStringLiteral("SERVER \"remote_srv\"")));
        QVERIFY(ftDdl.contains(QStringLiteral("table_name 'users'")));

        const QString coDdl = fetch(QStringLiteral("collation"), QStringLiteral("zh_custom"));
        QVERIFY(coDdl.contains(QStringLiteral("PROVIDER = icu")));
        QVERIFY(coDdl.contains(QStringLiteral("LOCALE = 'zh-CN'")));
        QVERIFY(coDdl.contains(QStringLiteral("DETERMINISTIC = false")));
        QVERIFY(coDdl.contains(QStringLiteral("RULES = '& a < b'")));

        QVERIFY(fetch(QStringLiteral("extension"), QStringLiteral("pg_stat_statements"), QString{}).contains(QStringLiteral("CREATE EXTENSION IF NOT EXISTS \"pg_stat_statements\"")));
        const QString pubDdl = fetch(QStringLiteral("publication"), QStringLiteral("pub_a"), QString{});
        QVERIFY(pubDdl.contains(QStringLiteral("FOR TABLE \"public\".\"orders\"")));
        QVERIFY(pubDdl.contains(QStringLiteral("publish = 'insert, update, truncate'")));

        const QString subDdl = fetch(QStringLiteral("subscription"), QStringLiteral("sub_a"), QString{});
        QVERIFY(subDdl.contains(QStringLiteral("CREATE SUBSCRIPTION \"sub_a\"")));
        QVERIFY(subDdl.contains(QStringLiteral("password=***")));
        QVERIFY(!subDdl.contains(QStringLiteral("TOP_SECRET_PWD")));

        const QString etDdl = fetch(QStringLiteral("eventTrigger"), QStringLiteral("audit_ddl"), QString{});
        QVERIFY(etDdl.contains(QStringLiteral("WHEN TAG IN ('CREATE TABLE', 'DROP TABLE')")));
        QVERIFY(etDdl.contains(QStringLiteral("ALTER EVENT TRIGGER \"audit_ddl\" DISABLE;")));

        QVERIFY(fetch(QStringLiteral("rule"), QStringLiteral("r_no_del")).startsWith(QStringLiteral("CREATE RULE r_no_del AS")));

        // 4. TableDdlPane shows Edit button when writable, hides when readOnly, and persists nodeKind
        for (const QString &kind : {QStringLiteral("domain"), QStringLiteral("foreignTable"), QStringLiteral("collation")}) {
            CatalogNode node{kind, QStringLiteral("obj"), QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("obj")};
            TableDdlPane writablePane(pg, node);
            auto *editBtn = writablePane.findChild<QToolButton *>(QStringLiteral("editObjectDefinitionFromDdl"));
            QVERIFY2(editBtn, qPrintable(kind));
            QCOMPARE(writablePane.sessionState().value(QStringLiteral("nodeKind")).toString(), kind);

            ConnectionProfile ro = pg;
            ro.readOnly = true;
            TableDdlPane roPane(ro, node);
            QVERIFY2(!roPane.findChild<QToolButton *>(QStringLiteral("editObjectDefinitionFromDdl")), qPrintable(kind));
        }
        CatalogNode ruleNode{QStringLiteral("rule"), QStringLiteral("r_no_del"), QStringLiteral("app"), QStringLiteral("public"), QStringLiteral("r_no_del")};
        ruleNode.tableProperties.insert(QStringLiteral("table"), QStringLiteral("orders"));
        TableDdlPane rulePane(pg, ruleNode);
        QCOMPARE(rulePane.sessionState().value(QStringLiteral("nodeKind")).toString(), QStringLiteral("rule"));
        QCOMPARE(rulePane.sessionState().value(QStringLiteral("table")).toString(), QStringLiteral("orders"));
    }

    void sqlEditorMultiLineHighlightsHaveNoInterLineGaps() {
        const QString prevTheme = quesail::currentThemeId();
        const auto restoreTheme = qScopeGuard([&prevTheme] { quesail::setCurrentThemeId(prevTheme); });
        quesail::setCurrentThemeId(QStringLiteral("light"));
        const QColor editorBg(quesail::activeThemeSpec().editor.background);

        SqlEditor editor;
        editor.resize(640, 360);
        const QString sql = QStringLiteral(
            "-- 中文注释：视图汇总\n"
            "SELECT\n"
            "    CUSTOMER_ID,\n"
            "    COUNT(*) AS ORDER_COUNT,\n"
            "    SUM(TOTAL_AMOUNT) AS TOTAL_AMOUNT,\n"
            "    MAX(CREATED_AT) AS LAST_ORDER_TIME\n"
            "FROM\n"
            "    DM_BIZ.T_ORDER\n"
            "WHERE\n"
            "    DELETED_AT IS NULL\n"
            "GROUP BY\n"
            "    CUSTOMER_ID\n");
        editor.setPlainText(sql);
        // Move cursor to line 0 so currentLineBg does not overlap our highlighted lines 1..5.
        QTextCursor c = editor.textCursor();
        c.setPosition(0);
        editor.setTextCursor(c);
        editor.show();
        QVERIFY(QTest::qWaitForWindowExposed(&editor));
        QApplication::processEvents();

        const int hoverStart = sql.indexOf(QStringLiteral("SELECT"));
        const int hoverEnd = sql.indexOf(QStringLiteral("FROM"));
        QVERIFY(hoverStart >= 0 && hoverEnd > hoverStart);

        auto verifyNoGaps = [&](double spacing, const QString &captureSuffix) {
            editor.setLineSpacingFactor(spacing);
            editor.setHoverHighlightRange(hoverStart, hoverEnd);
            QApplication::processEvents();
            QTest::qWait(20);

            const QImage img = editor.viewport()->grab().toImage().convertToFormat(QImage::Format_ARGB32);
            const qreal dpr = img.devicePixelRatio();
            if (const QString basePath = qEnvironmentVariable("QUESAIL_HOVER_GAP_CAPTURE");
                !basePath.isEmpty() && !captureSuffix.isEmpty()) {
                QString outPath = basePath;
                if (outPath.endsWith(QStringLiteral(".png")))
                    outPath.replace(outPath.size() - 4, 4, QStringLiteral("-") + captureSuffix + QStringLiteral(".png"));
                else
                    outPath += QStringLiteral("-") + captureSuffix + QStringLiteral(".png");
                QVERIFY(img.save(outPath));
            }

            // Pick a logical X well inside the highlighted indentation area on lines 2..4 (no glyphs there!)
            QTextCursor tc(editor.document());
            tc.setPosition(sql.indexOf(QStringLiteral("    COUNT(*)")));
            const QRect rLine1 = editor.cursorRect(tc);
            tc.setPosition(sql.indexOf(QStringLiteral("    SUM(")));
            const QRect rLine2 = editor.cursorRect(tc);
            tc.setPosition(sql.indexOf(QStringLiteral("    MAX(")));
            const QRect rLine3 = editor.cursorRect(tc);
            const int sampleX = qRound((rLine1.left() + 6) * dpr);
            const int yStart = qRound(rLine1.center().y() * dpr);
            const int yEnd = qRound(rLine3.center().y() * dpr);
            QVERIFY(sampleX >= 0 && sampleX < img.width());
            QVERIFY(yStart >= 0 && yEnd > yStart && yEnd < img.height());

            const QColor baseColor = img.pixelColor(sampleX, yStart);
            QVERIFY2(baseColor != editorBg, "Expected hover highlight background at line 1");
            int whiteGapRows = 0;
            int doubleAlphaRows = 0;
            for (int y = yStart; y <= yEnd; ++y) {
                const QColor px = img.pixelColor(sampleX, y);
                const int diffBg = qAbs(px.red() - editorBg.red()) + qAbs(px.green() - editorBg.green()) +
                                   qAbs(px.blue() - editorBg.blue());
                if (diffBg <= 2)
                    ++whiteGapRows;
                const int diffBase = qAbs(px.red() - baseColor.red()) + qAbs(px.green() - baseColor.green()) +
                                     qAbs(px.blue() - baseColor.blue());
                if (diffBase > 18)
                    ++doubleAlphaRows;
            }
            QVERIFY2(whiteGapRows == 0,
                     qPrintable(QStringLiteral("Found %1 white gap rows at spacing %2 (y %3..%4, r1=%5 r2=%6 r3=%7)")
                                    .arg(whiteGapRows).arg(spacing).arg(yStart).arg(yEnd)
                                    .arg(rLine1.top()).arg(rLine2.top()).arg(rLine3.top())));
            QVERIFY2(doubleAlphaRows == 0,
                     qPrintable(QStringLiteral("Found %1 darker double-alpha rows at spacing %2 (base=%3)")
                                    .arg(doubleAlphaRows).arg(spacing).arg(baseColor.name())));
        };

        verifyNoGaps(1.0, QStringLiteral("1x"));
        verifyNoGaps(1.4, QStringLiteral("1.4x"));

        // Verify non-hover multi-line ExtraSelection (e.g. diagnostic/multi-cursor/find) also has no inter-line gap
        editor.clearHoverHighlightRange();
        editor.setLineSpacingFactor(1.0);
        QTextEdit::ExtraSelection custom;
        custom.cursor = QTextCursor(editor.document());
        custom.cursor.setPosition(hoverStart);
        custom.cursor.setPosition(hoverEnd, QTextCursor::KeepAnchor);
        custom.format.setBackground(QColor(quesail::activeThemeSpec().editor.warningBg));
        editor.setExtraSelections({custom});
        QApplication::processEvents();
        QTest::qWait(20);
        const QImage img2 = editor.viewport()->grab().toImage().convertToFormat(QImage::Format_ARGB32);
        const qreal dpr2 = img2.devicePixelRatio();
        QTextCursor tc(editor.document());
        tc.setPosition(sql.indexOf(QStringLiteral("    COUNT(*)")));
        const QRect rA = editor.cursorRect(tc);
        tc.setPosition(sql.indexOf(QStringLiteral("    MAX(")));
        const QRect rB = editor.cursorRect(tc);
        const int sx = qRound((rA.left() + 6) * dpr2);
        for (int y = qRound(rA.center().y() * dpr2); y <= qRound(rB.center().y() * dpr2); ++y) {
            QVERIFY2(img2.pixelColor(sx, y) != editorBg,
                     qPrintable(QStringLiteral("White gap in custom multi-line ExtraSelection at y=%1").arg(y)));
        }
    }

    void resultTabRenameDialogStyleAndActions() {
        const QString prevTheme = quesail::currentThemeId();
        const auto restoreTheme = qScopeGuard([prevTheme] { quesail::setCurrentThemeId(prevTheme); });
        quesail::setCurrentThemeId(QStringLiteral("light"));
        QueryPane pane({}, quesail::WorkspaceTabKind::Query);
        pane.resize(1100, 720);
        pane.show();
        QApplication::processEvents();
        const QString longTitle = QStringLiteral("补齐时间序列（递归 CTE + 窗口函数）");
        quesail::QueryOutcome outcome;
        quesail::QueryResult r1;
        r1.title = longTitle; r1.columns = {QStringLiteral("id")}; r1.rows = {{1}};
        outcome.results = {r1}; outcome.result = r1; outcome.executedStatements = 1;
        pane.applyOutcome(outcome, QStringLiteral("1 行"), nullptr, {});
        QCOMPARE(pane.resultTabs->tabText(0), longTitle);
        bool checkedLight = false;
        QTimer::singleShot(0, &pane, [&] {
            auto *dlg = pane.findChild<QDialog *>(QStringLiteral("resultTabRenameDialog"));
            QVERIFY(dlg); QVERIFY(dlg->width() >= 440);
            auto *input = dlg->findChild<QLineEdit *>(QStringLiteral("resultTabRenameInput"));
            auto *okBtn = dlg->findChild<QPushButton *>(QStringLiteral("resultTabRenameConfirm"));
            QVERIFY(input && okBtn); QCOMPARE(input->text(), longTitle);
            QCOMPARE(input->maxLength(), 48); QVERIFY(input->isClearButtonEnabled());
            QVERIFY(okBtn->property("primary").toBool());
            QApplication::processEvents(); QTest::qWait(20);
            dlg->grab().save(QStringLiteral("/Users/a9/.gemini/antigravity/brain/a12b610e-9185-4f8d-a812-9dcfe0eb8745/scratch/rename-result-tab-light.png"));
            input->setText(QStringLiteral("月度汇总")); okBtn->click(); checkedLight = true;
        });
        emit pane.resultTabs->tabBar()->tabBarDoubleClicked(0);
        QVERIFY(checkedLight);
        QCOMPARE(pane.resultTabs->tabText(0), QStringLiteral("月度汇总"));
        quesail::setCurrentThemeId(QStringLiteral("dark"));
        bool checkedDark = false;
        QTimer::singleShot(0, &pane, [&] {
            auto *dlg = pane.findChild<QDialog *>(QStringLiteral("resultTabRenameDialog"));
            QVERIFY(dlg);
            auto *resetBtn = dlg->findChild<QPushButton *>(QStringLiteral("resultTabRenameReset"));
            auto *okBtn = dlg->findChild<QPushButton *>(QStringLiteral("resultTabRenameConfirm"));
            QVERIFY(resetBtn && resetBtn->isEnabled() && okBtn);
            QApplication::processEvents(); QTest::qWait(20);
            dlg->grab().save(QStringLiteral("/Users/a9/.gemini/antigravity/brain/a12b610e-9185-4f8d-a812-9dcfe0eb8745/scratch/rename-result-tab-dark.png"));
            resetBtn->click(); okBtn->click(); checkedDark = true;
        });
        emit pane.resultTabs->tabBar()->tabBarDoubleClicked(0);
        QVERIFY(checkedDark);
        QCOMPARE(pane.resultTabs->tabText(0), longTitle);
    }

    void clickingResultTabSelectsAndCentersCorrespondingSql() {
        QueryPane pane({}, quesail::WorkspaceTabKind::Query);
        pane.resize(1000, 620); pane.show(); QApplication::processEvents();
        QStringList lines;
        for (int i = 0; i < 65; ++i) lines << QStringLiteral("-- filler %1").arg(i + 1);
        const QString ddl = QStringLiteral("CREATE TABLE demo_items (id INT);");
        const QString sel1 = QStringLiteral("SELECT id, name\nFROM demo_items\nWHERE id > 10\nORDER BY id;");
        const QString sel2 = QStringLiteral("SELECT COUNT(*)\nFROM demo_items\nWHERE id > 20\nGROUP BY name;");
        lines[2] = ddl; lines[25] = sel1; lines[55] = sel2;
        const QString fullSql = lines.join(QLatin1Char('\n'));
        pane.editor->setPlainText(fullSql);
        pane.editor->moveCursor(QTextCursor::Start);
        auto span = [&](const QString &s, int idx) {
            const int b = int(fullSql.indexOf(s));
            return quesail::QueryStatementTrace{idx, b, b + int(s.size()), s};
        };
        quesail::QueryOutcome outcome;
        outcome.statementTrace = {span(ddl, 0), span(sel1, 1), span(sel2, 2)};
        quesail::QueryResult r0; r0.statementIndex = 0;
        quesail::QueryResult r1; r1.statementIndex = 1; r1.columns = {QStringLiteral("id")}; r1.rows = {{1}};
        quesail::QueryResult r2; r2.statementIndex = 2; r2.columns = {QStringLiteral("cnt")}; r2.rows = {{2}};
        outcome.results = {r0, r1, r2}; outcome.result = r2; outcome.executedStatements = 3;
        QueryMessageSource src{pane.editor->document(), pane.editor->document()->revision(), 0, int(fullSql.size())};
        pane.applyOutcome(outcome, QStringLiteral("ok"), nullptr, src);
        const auto verifyCentered = [&](const QString &expected) {
            QApplication::processEvents();
            QCOMPARE(pane.editor->textCursor().selectedText().replace(QChar::ParagraphSeparator, QLatin1Char('\n')), expected);
            const auto cur = pane.editor->textCursor();
            QTextCursor sCur(pane.editor->document()), eCur(pane.editor->document());
            sCur.setPosition(cur.selectionStart()); eCur.setPosition(cur.selectionEnd());
            const int midY = (pane.editor->cursorRect(sCur).center().y() + pane.editor->cursorRect(eCur).center().y()) / 2;
            const int vpMidY = pane.editor->viewport()->height() / 2;
            QVERIFY2(qAbs(midY - vpMidY) <= qMax(48, pane.editor->viewport()->height() / 4),
                     qPrintable(QStringLiteral("Expected midY=%1 near vpMidY=%2").arg(midY).arg(vpMidY)));
        };
        pane.resultTabs->setCurrentIndex(1); verifyCentered(sel2);
        pane.resultTabs->setCurrentIndex(0); verifyCentered(sel1);
        pane.editor->moveCursor(QTextCursor::End);
        emit pane.resultTabs->tabBar()->tabBarClicked(0); verifyCentered(sel1);
        const QString beforeMsg = pane.editor->textCursor().selectedText();
        pane.resultTabs->setCurrentWidget(pane.messages); QApplication::processEvents();
        QCOMPARE(pane.editor->textCursor().selectedText(), beforeMsg);
        pane.editor->moveCursor(QTextCursor::Start);
        pane.editor->textCursor().insertText(QStringLiteral("-- changed\n"));
        pane.resultTabs->setCurrentIndex(1); QApplication::processEvents();
        QVERIFY(pane.editor->textCursor().selectedText().isEmpty());
    }
};

QTEST_MAIN(ResultHeaderTest)
#include "result_header_test.moc"
