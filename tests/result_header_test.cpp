#include "application_settings.hpp"
#include "data_pane.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "object_tree.hpp"
#include "objects_pane.hpp"
#include "query_messages.hpp"
#include "query_pane.hpp"
#include "quesail/local_store.hpp"
#include "quesail/profile_store.hpp"
#include "result_export_dialog.hpp"
#include "result_grid.hpp"
#include "quesail/xlsx_codec.hpp"
#include "result_model.hpp"
#include "theme_style.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"
#include "sqlite_fixture.hpp"

#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QHeaderView>
#include <QLineEdit>
#include <QMenu>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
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
};

QTEST_MAIN(ResultHeaderTest)
#include "result_header_test.moc"
