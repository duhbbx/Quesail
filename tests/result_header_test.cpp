#include "application_settings.hpp"
#include "data_pane.hpp"
#include "object_tree.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "theme_style.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/database.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QFile>
#include <QHeaderView>
#include <QTableView>
#include <QTemporaryDir>
#include <QTest>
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
};

QTEST_MAIN(ResultHeaderTest)
#include "result_header_test.moc"
