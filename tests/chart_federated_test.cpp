#include "quesail/bi_dashboard.hpp"
#include "quesail/chart_model.hpp"
#include "quesail/database.hpp"
#include "quesail/federated_query.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"

#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <QXmlStreamReader>
#include <cmath>
#include <memory>
#include <variant>

using namespace quesail;
namespace sc = quesail::sql::compiler;
namespace opt = quesail::sql::optimizer;

namespace {

QueryResult makeSampleResult() {
    QueryResult result;
    result.columns = {QStringLiteral("category"), QStringLiteral("amount")};
    result.rows = {
        {QStringLiteral("A"), 10},
        {QStringLiteral("B"), 20},
        {QStringLiteral("A"), 30},
        {QStringLiteral("C"), 5},
        {QStringLiteral("B"), QVariant()}
    };
    return result;
}

void verifyValidSvg(const QByteArray &svgBytes, const QString &expectedText = {}) {
    QVERIFY(!svgBytes.isEmpty());
    QXmlStreamReader xml(svgBytes);
    bool sawSvgRoot = false;
    QString allText;
    while (!xml.atEnd()) {
        const auto token = xml.readNext();
        if (token == QXmlStreamReader::StartElement) {
            if (!sawSvgRoot) {
                QCOMPARE(xml.name().toString(), QStringLiteral("svg"));
                sawSvgRoot = true;
            }
        } else if (token == QXmlStreamReader::Characters) {
            allText += xml.text().toString();
        }
    }
    QVERIFY2(!xml.hasError(), qPrintable(xml.errorString()));
    QVERIFY(sawSvgRoot);
    if (!expectedText.isEmpty())
        QVERIFY(allText.contains(expectedText));
}

} // namespace

class ChartFederatedTest final : public QObject {
    Q_OBJECT

private slots:
    void buildChartSeriesAggregations() {
        const auto result = makeSampleResult();

        {
            ChartSpec spec;
            spec.kind = ChartKind::Bar;
            spec.aggregation = ChartAggregation::Raw;
            spec.xColumn = 0;
            spec.yColumn = 1;
            const auto data = buildChartSeries(result, spec);
            QCOMPARE(data.points.size(), 4);
            QCOMPARE(data.points[0].label, QStringLiteral("A"));
            QCOMPARE(data.points[0].yValue, 10.0);
            QCOMPARE(data.points[1].label, QStringLiteral("B"));
            QCOMPARE(data.points[1].yValue, 20.0);
            QCOMPARE(data.points[2].label, QStringLiteral("A"));
            QCOMPARE(data.points[2].yValue, 30.0);
            QCOMPARE(data.points[3].label, QStringLiteral("C"));
            QCOMPARE(data.points[3].yValue, 5.0);
            QCOMPARE(data.minY, 5.0);
            QCOMPARE(data.maxY, 30.0);
            QCOMPARE(data.truncated, false);
        }

        {
            ChartSpec spec;
            spec.aggregation = ChartAggregation::Sum;
            spec.xColumn = 0;
            spec.yColumn = 1;
            const auto data = buildChartSeries(result, spec);
            QCOMPARE(data.points.size(), 3);
            QCOMPARE(data.points[0].label, QStringLiteral("A"));
            QCOMPARE(data.points[0].yValue, 40.0);
            QCOMPARE(data.points[1].label, QStringLiteral("B"));
            QCOMPARE(data.points[1].yValue, 20.0);
            QCOMPARE(data.points[2].label, QStringLiteral("C"));
            QCOMPARE(data.points[2].yValue, 5.0);
            QCOMPARE(data.minY, 5.0);
            QCOMPARE(data.maxY, 40.0);
        }

        {
            ChartSpec spec;
            spec.aggregation = ChartAggregation::Count;
            spec.xColumn = 0;
            spec.yColumn = 1;
            const auto data = buildChartSeries(result, spec);
            QCOMPARE(data.points.size(), 3);
            QCOMPARE(data.points[0].yValue, 2.0); // A: 2 non-null
            QCOMPARE(data.points[1].yValue, 1.0); // B: 1 non-null + 1 NULL
            QCOMPARE(data.points[2].yValue, 1.0); // C: 1 non-null
        }

        {
            ChartSpec spec;
            spec.aggregation = ChartAggregation::Avg;
            spec.xColumn = 0;
            spec.yColumn = 1;
            const auto data = buildChartSeries(result, spec);
            QCOMPARE(data.points.size(), 3);
            QCOMPARE(data.points[0].yValue, 20.0);
            QCOMPARE(data.points[1].yValue, 20.0);
            QCOMPARE(data.points[2].yValue, 5.0);
        }

        {
            ChartSpec spec;
            spec.aggregation = ChartAggregation::Min;
            spec.xColumn = 0;
            spec.yColumn = 1;
            const auto data = buildChartSeries(result, spec);
            QCOMPARE(data.points.size(), 3);
            QCOMPARE(data.points[0].yValue, 10.0);
            QCOMPARE(data.points[1].yValue, 20.0);
            QCOMPARE(data.points[2].yValue, 5.0);
        }

        {
            ChartSpec spec;
            spec.aggregation = ChartAggregation::Max;
            spec.xColumn = 0;
            spec.yColumn = 1;
            const auto data = buildChartSeries(result, spec);
            QCOMPARE(data.points.size(), 3);
            QCOMPARE(data.points[0].yValue, 30.0);
            QCOMPARE(data.points[1].yValue, 20.0);
            QCOMPARE(data.points[2].yValue, 5.0);
        }
    }

    void buildChartSeriesTopNTruncation() {
        QueryResult result;
        result.columns = {QStringLiteral("k"), QStringLiteral("v")};
        for (int i = 0; i < 40; ++i)
            result.rows.push_back({QStringLiteral("cat_%1").arg(i), i * 2.5});

        ChartSpec spec;
        spec.aggregation = ChartAggregation::Sum;
        spec.xColumn = 0;
        spec.yColumn = 1;
        spec.maxCategories = 12;

        const auto data = buildChartSeries(result, spec);
        QCOMPARE(data.points.size(), 12);
        QCOMPARE(data.truncated, true);
        QCOMPARE(data.minY, 0.0);
        QCOMPARE(data.maxY, 11 * 2.5);
    }

    void buildChartSeriesScatterNumericX() {
        QueryResult result;
        result.columns = {QStringLiteral("x"), QStringLiteral("y")};
        result.rows = {
            {1.5, QStringLiteral("10.5")},
            {3.0, 22},
            {4.5, -5.0}
        };

        ChartSpec spec;
        spec.kind = ChartKind::Scatter;
        spec.aggregation = ChartAggregation::Raw;
        spec.xColumn = 0;
        spec.yColumn = 1;

        const auto data = buildChartSeries(result, spec);
        QCOMPARE(data.points.size(), 3);
        QVERIFY(data.points[0].numericX);
        QCOMPARE(data.points[0].xValue, 1.5);
        QCOMPARE(data.points[0].yValue, 10.5);
        QCOMPARE(data.minY, -5.0);
        QCOMPARE(data.maxY, 22.0);
    }

    void renderChartSvgProducesValidSvg() {
        QueryResult result;
        result.columns = {QStringLiteral("name"), QStringLiteral("val")};
        result.rows = {
            {QStringLiteral("Alpha & <1>"), 120},
            {QStringLiteral("Beta \"2\""), 240},
            {QStringLiteral("Gamma"), 80}
        };

        for (ChartKind kind : {ChartKind::Bar, ChartKind::Line, ChartKind::Area, ChartKind::Pie, ChartKind::Scatter}) {
            ChartSpec spec;
            spec.kind = kind;
            spec.aggregation = ChartAggregation::Sum;
            spec.xColumn = 0;
            spec.yColumn = 1;
            spec.title = QStringLiteral("Sales <Q1 & Q2>");
            const auto data = buildChartSeries(result, spec);
            const auto svg = renderChartSvg(data, spec, 900, 500);
            verifyValidSvg(svg, QStringLiteral("Sales <Q1 & Q2>"));
        }

        // Single-slice pie chart edge case
        QueryResult single;
        single.columns = {QStringLiteral("k"), QStringLiteral("v")};
        single.rows = {{QStringLiteral("OnlyOne"), 42}};
        ChartSpec pieSpec;
        pieSpec.kind = ChartKind::Pie;
        pieSpec.xColumn = 0;
        pieSpec.yColumn = 1;
        verifyValidSvg(renderChartSvg(buildChartSeries(single, pieSpec), pieSpec));

        // Empty data edge case
        QueryResult empty;
        empty.columns = {QStringLiteral("k"), QStringLiteral("v")};
        ChartSpec emptySpec;
        verifyValidSvg(renderChartSvg(buildChartSeries(empty, emptySpec), emptySpec));
    }

    void executeFederatedQueryCrossDbJoin() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString leftPath = dir.filePath(QStringLiteral("left.sqlite"));
        const QString rightPath = dir.filePath(QStringLiteral("right.sqlite"));
        for (const QString &dbPath : {leftPath, rightPath}) {
            QFile f(dbPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        const auto cancel = cancellation();

        {
            ConnectionProfile p;
            p.driver = DatabaseKind::SQLite;
            p.database = leftPath;
            auto db = connectDatabase(p);
            QVERIFY(db);
            const auto r1 = db->execute(QStringLiteral("CREATE TABLE users(id INTEGER PRIMARY KEY, name TEXT)"), {}, cancel);
            QVERIFY2(r1.error.isEmpty(), qPrintable(r1.error));
            const auto r2 = db->execute(QStringLiteral("INSERT INTO users VALUES (1, 'Alice'), (2, 'Bob'), (3, 'Carol')"), {}, cancel);
            QVERIFY2(r2.error.isEmpty(), qPrintable(r2.error));
        }

        {
            ConnectionProfile p;
            p.driver = DatabaseKind::SQLite;
            p.database = rightPath;
            auto db = connectDatabase(p);
            QVERIFY(db);
            const auto r1 = db->execute(QStringLiteral("CREATE TABLE orders(id INTEGER PRIMARY KEY, user_id INTEGER, amount INTEGER)"), {}, cancel);
            QVERIFY2(r1.error.isEmpty(), qPrintable(r1.error));
            const auto r2 = db->execute(QStringLiteral("INSERT INTO orders VALUES (10, 1, 100), (11, 1, 250), (12, 2, 75)"), {}, cancel);
            QVERIFY2(r2.error.isEmpty(), qPrintable(r2.error));
        }

        ConnectionProfile leftProfile;
        leftProfile.driver = DatabaseKind::SQLite;
        leftProfile.database = leftPath;
        leftProfile.readOnly = true;

        ConnectionProfile rightProfile;
        rightProfile.driver = DatabaseKind::SQLite;
        rightProfile.database = rightPath;
        rightProfile.readOnly = true;

        auto leftDb = connectDatabase(leftProfile);
        auto rightDb = connectDatabase(rightProfile);
        QVERIFY(leftDb && rightDb);

        const auto intType = std::make_shared<const sc::SqlType>(
            *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "BIGINT"));
        const auto textType = std::make_shared<const sc::SqlType>(
            *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "TEXT"));

        sc::MemoryCatalog catalog;
        {
            sc::TableDefinition usersDef;
            usersDef.database = "src_a";
            usersDef.schema = "main";
            usersDef.name = "users";
            usersDef.columns = {
                {"id", sc::ValueType::Integer, intType},
                {"name", sc::ValueType::String, textType}
            };
            catalog.tables.push_back(std::move(usersDef));

            sc::TableDefinition ordersDef;
            ordersDef.database = "src_b";
            ordersDef.schema = "main";
            ordersDef.name = "orders";
            ordersDef.columns = {
                {"id", sc::ValueType::Integer, intType},
                {"user_id", sc::ValueType::Integer, intType},
                {"amount", sc::ValueType::Integer, intType}
            };
            catalog.tables.push_back(std::move(ordersDef));
        }

        const std::string sql =
            "SELECT u.name, o.amount AS total "
            "FROM src_a.main.users u "
            "JOIN src_b.main.orders o ON u.id = o.user_id "
            "ORDER BY total DESC";

        const auto compiled = sc::compile(sc::Dialect::PostgreSQL, sql, {}, &catalog,
                                          {"", "", sc::Dialect::PostgreSQL});
        QVERIFY2(compiled->ok(), "federated SQL compilation failed");

        std::vector<FederatedTableBinding> bindings = {
            {"src_a", "main", "users", DatabaseKind::SQLite, leftDb.get(), QStringLiteral("main"), QStringLiteral("users")},
            {"src_b", "main", "orders", DatabaseKind::SQLite, rightDb.get(), QStringLiteral("main"), QStringLiteral("orders")}
        };

        const auto interp = executeFederatedQuery(compiled->model, bindings, cancel);
        QVERIFY2(interp.ok(), opt::dumpInterpretation(interp).c_str());
        QCOMPARE(interp.columns.size(), std::size_t{2});
        QCOMPARE(interp.columns[0], std::string("name"));
        QCOMPARE(interp.columns[1], std::string("total"));
        QCOMPARE(interp.rows.size(), std::size_t{3});

        const auto *row0Name = std::get_if<opt::LocalText>(&interp.rows[0][0]);
        const auto *row0Total = std::get_if<std::int64_t>(&interp.rows[0][1]);
        QVERIFY(row0Name && row0Total);
        QCOMPARE(std::string(row0Name->utf8()), std::string("Alice"));
        QCOMPARE(*row0Total, std::int64_t{250});

        const auto *row1Name = std::get_if<opt::LocalText>(&interp.rows[1][0]);
        const auto *row1Total = std::get_if<std::int64_t>(&interp.rows[1][1]);
        QVERIFY(row1Name && row1Total);
        QCOMPARE(std::string(row1Name->utf8()), std::string("Alice"));
        QCOMPARE(*row1Total, std::int64_t{100});

        const auto *row2Name = std::get_if<opt::LocalText>(&interp.rows[2][0]);
        const auto *row2Total = std::get_if<std::int64_t>(&interp.rows[2][1]);
        QVERIFY(row2Name && row2Total);
        QCOMPARE(std::string(row2Name->utf8()), std::string("Bob"));
        QCOMPARE(*row2Total, std::int64_t{75});

        // Also verify chart series aggregation from the federated join result
        QueryResult qr;
        qr.columns = {QStringLiteral("name"), QStringLiteral("total")};
        for (const auto &r : interp.rows) {
            const auto *n = std::get_if<opt::LocalText>(&r[0]);
            const auto *t = std::get_if<std::int64_t>(&r[1]);
            QVERIFY(n && t);
            qr.rows.push_back({QString::fromUtf8(n->utf8().data(), static_cast<int>(n->utf8().size())),
                               QVariant::fromValue<qlonglong>(*t)});
        }
        ChartSpec chartSpec;
        chartSpec.kind = ChartKind::Bar;
        chartSpec.aggregation = ChartAggregation::Sum;
        chartSpec.xColumn = 0;
        chartSpec.yColumn = 1;
        const auto chartData = buildChartSeries(qr, chartSpec);
        QCOMPARE(chartData.points.size(), 2);
        QCOMPARE(chartData.points[0].label, QStringLiteral("Alice"));
        QCOMPARE(chartData.points[0].yValue, 350.0);
        QCOMPARE(chartData.points[1].label, QStringLiteral("Bob"));
        QCOMPARE(chartData.points[1].yValue, 75.0);
    }

    void chartEngineV2KindsSortOtherSeriesAndCombo() {
        // Test formatting without scientific notation
        QCOMPARE(formatChartNumber(2688293695.0, ChartNumberFormat::CompactZh, true), QStringLiteral("26.88亿"));
        QCOMPARE(formatChartNumber(2688293695.0, ChartNumberFormat::CompactEn, false), QStringLiteral("2.7B"));
        QCOMPARE(formatChartNumber(784578408.0, ChartNumberFormat::Exact, false), QStringLiteral("784,578,408"));
        QCOMPARE(formatChartNumber(42.5, ChartNumberFormat::Percent, false), QStringLiteral("42.5%"));

        // True Top-N sorting + folding remainder into "其他"
        QueryResult ranking;
        ranking.columns = QStringList{QStringLiteral("cat"), QStringLiteral("val")};
        ranking.rows = {
            {QStringLiteral("C"), 10}, {QStringLiteral("A"), 500},
            {QStringLiteral("D"), 5}, {QStringLiteral("B"), 300},
            {QStringLiteral("E"), 15}
        };
        ChartSpec topSpec;
        topSpec.kind = ChartKind::HorizontalBar;
        topSpec.aggregation = ChartAggregation::Sum;
        topSpec.xColumn = 0;
        topSpec.yColumn = 1;
        topSpec.sortOrder = ChartSortOrder::Descending;
        topSpec.maxCategories = 2;
        topSpec.groupOther = true;
        const auto topData = buildChartSeries(ranking, topSpec);
        QCOMPARE(topData.points.size(), 3);
        QCOMPARE(topData.points[0].label, QStringLiteral("A"));
        QCOMPARE(topData.points[1].label, QStringLiteral("B"));
        QCOMPARE(topData.points[2].label, QStringLiteral("其他"));
        QCOMPARE(topData.points[2].yValue, 30.0);
        QCOMPARE(topData.otherCount, 3);
        QVERIFY(topData.truncated);

        // Multi-series pivot (StackedBar)
        QueryResult multi;
        multi.columns = QStringList{QStringLiteral("month"), QStringLiteral("region"), QStringLiteral("amount")};
        multi.rows = {
            {QStringLiteral("2026-01"), QStringLiteral("East"), 100},
            {QStringLiteral("2026-01"), QStringLiteral("West"), 60},
            {QStringLiteral("2026-02"), QStringLiteral("East"), 150},
            {QStringLiteral("2026-02"), QStringLiteral("West"), 90}
        };
        ChartSpec stackSpec;
        stackSpec.kind = ChartKind::StackedBar;
        stackSpec.aggregation = ChartAggregation::Sum;
        stackSpec.xColumn = 0;
        stackSpec.yColumn = 2;
        stackSpec.seriesColumn = 1;
        const auto stackData = buildChartSeries(multi, stackSpec);
        QCOMPARE(stackData.series.size(), 2);
        QCOMPARE(stackData.categories.size(), 2);

        // Combo dual-axis
        QueryResult comboRes;
        comboRes.columns = QStringList{QStringLiteral("month"), QStringLiteral("volume"), QStringLiteral("price")};
        comboRes.rows = {
            {QStringLiteral("2026-01"), 120, 15.5},
            {QStringLiteral("2026-02"), 240, 18.0}
        };
        ChartSpec comboSpec;
        comboSpec.kind = ChartKind::Combo;
        comboSpec.xColumn = 0;
        comboSpec.yColumn = 1;
        comboSpec.y2Column = 2;
        comboSpec.aggregation = ChartAggregation::Raw;
        const auto comboData = buildChartSeries(comboRes, comboSpec);
        QVERIFY(comboData.hasSecondaryAxis);
        QCOMPARE(comboData.series.size(), 2);

        // Render valid SVG for all 10 ChartKinds
        ChartRenderTheme customTheme;
        customTheme.bgSurface = QStringLiteral("#111827");
        customTheme.textPrimary = QStringLiteral("#f9fafb");
        const ChartKind allKinds[] = {
            ChartKind::Bar, ChartKind::Line, ChartKind::Area, ChartKind::Pie, ChartKind::Scatter,
            ChartKind::HorizontalBar, ChartKind::StackedBar, ChartKind::Donut, ChartKind::Combo, ChartKind::Kpi
        };
        for (const ChartKind kind : allKinds) {
            ChartSpec sp = kind == ChartKind::StackedBar ? stackSpec
                         : kind == ChartKind::Combo ? comboSpec
                         : topSpec;
            sp.kind = kind;
            const ChartSeriesData &d = kind == ChartKind::StackedBar ? stackData
                                     : kind == ChartKind::Combo ? comboData
                                     : topData;
            verifyValidSvg(renderChartSvg(d, sp, 800, 420, &customTheme));
        }

        // Smart recommendation
        QueryResult oneRow;
        oneRow.columns = QStringList{QStringLiteral("metric"), QStringLiteral("gmv")};
        oneRow.rows = {{QStringLiteral("Today"), 99999}};
        QCOMPARE(recommendChartSpec(oneRow).spec.kind, ChartKind::Kpi);

        QCOMPARE(recommendChartSpec(comboRes).spec.kind, ChartKind::Combo);
    }

    void chartPresetsAndBiDashboardV2RoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // Presets save/load
        const QString presetPath = dir.filePath(QStringLiteral("chart-presets.json"));
        ChartPreset p;
        p.id = QStringLiteral("p1");
        p.name = QStringLiteral("Monthly Combo");
        p.signature = QStringLiteral("month|volume|price");
        p.spec.kind = ChartKind::Combo;
        p.spec.sortOrder = ChartSortOrder::Descending;
        p.spec.groupOther = true;
        p.spec.numberFormat = ChartNumberFormat::CompactZh;
        p.spec.smoothLine = true;
        QString err;
        QVERIFY2(saveChartPresets(presetPath, {p}, &err), qPrintable(err));
        QVector<ChartPreset> loadedPresets;
        QVERIFY2(loadChartPresets(presetPath, loadedPresets, &err), qPrintable(err));
        QCOMPARE(loadedPresets.size(), 1);
        QCOMPARE(loadedPresets[0].spec.kind, ChartKind::Combo);
        QCOMPARE(loadedPresets[0].spec.sortOrder, ChartSortOrder::Descending);
        QVERIFY(loadedPresets[0].spec.groupOther);
        QVERIFY(loadedPresets[0].spec.smoothLine);

        // BiDashboard v2 round-trip + param substitution + HTML export
        BiDashboard dash;
        dash.id = QStringLiteral("d1");
        dash.name = QStringLiteral("Exec BI");
        dash.autoRefreshSeconds = 60;
        dash.params.push_back({QStringLiteral("days"), QStringLiteral("Days"), QStringLiteral("30"), QStringLiteral("7"),
                               QStringList{QStringLiteral("7"), QStringLiteral("30")}});
        BiDashboardCard kpi;
        kpi.id = QStringLiteral("c1");
        kpi.title = QStringLiteral("GMV");
        kpi.cardType = BiCardType::Kpi;
        kpi.database = QStringLiteral("analytics_db");
        kpi.schema = QStringLiteral("sales");
        kpi.colSpan = 4;
        kpi.heightPx = 210;
        kpi.sql = QStringLiteral("SELECT SUM(amount) FROM orders WHERE d >= {{days}}");
        dash.cards.push_back(kpi);
        BiDashboardCard md;
        md.id = QStringLiteral("c2");
        md.title = QStringLiteral("Notes");
        md.cardType = BiCardType::Markdown;
        md.colSpan = 8;
        md.markdownContent = QStringLiteral("## Note\n- OK");
        dash.cards.push_back(md);
        BiDashboardCard tbl;
        tbl.id = QStringLiteral("c3");
        tbl.title = QStringLiteral("Rows");
        tbl.cardType = BiCardType::Table;
        tbl.colSpan = 12;
        dash.cards.push_back(tbl);

        QCOMPARE(substituteBiDashboardParams(kpi.sql, dash.params),
                 QStringLiteral("SELECT SUM(amount) FROM orders WHERE d >= 7"));

        const QString dashPath = dir.filePath(QStringLiteral("bi.json"));
        QVERIFY2(saveBiDashboards(dashPath, {dash}, &err), qPrintable(err));
        QVector<BiDashboard> loadedDash;
        QVERIFY2(loadBiDashboards(dashPath, loadedDash, &err), qPrintable(err));
        QCOMPARE(loadedDash.size(), 1);
        QCOMPARE(loadedDash[0].params.size(), 1);
        QCOMPARE(loadedDash[0].cards.size(), 3);
        QCOMPARE(loadedDash[0].cards[0].cardType, BiCardType::Kpi);
        QCOMPARE(loadedDash[0].cards[0].database, QStringLiteral("analytics_db"));
        QCOMPARE(loadedDash[0].cards[0].schema, QStringLiteral("sales"));
        QCOMPARE(loadedDash[0].cards[0].colSpan, 4);
        QCOMPARE(loadedDash[0].cards[1].cardType, BiCardType::Markdown);
        QCOMPARE(loadedDash[0].cards[2].cardType, BiCardType::Table);

        // Legacy v1 migration: colSpan 1->6, 2->12
        const QJsonObject v1Obj{
            {QStringLiteral("id"), QStringLiteral("legacy")},
            {QStringLiteral("name"), QStringLiteral("Legacy")},
            {QStringLiteral("cards"), QJsonArray{
                QJsonObject{{QStringLiteral("id"), QStringLiteral("a")}, {QStringLiteral("colSpan"), 1}},
                QJsonObject{{QStringLiteral("id"), QStringLiteral("b")}, {QStringLiteral("colSpan"), 2}}
            }}
        };
        const BiDashboard migrated = biDashboardFromJson(v1Obj);
        QCOMPARE(migrated.cards[0].colSpan, 6);
        QCOMPARE(migrated.cards[1].colSpan, 12);

        QHash<QString, QueryResult> tables;
        QueryResult tr;
        tr.columns = QStringList{QStringLiteral("name"), QStringLiteral("val")};
        tr.rows = {{QStringLiteral("Alpha"), 42}};
        tables.insert(QStringLiteral("c3"), tr);
        const QByteArray html = exportBiDashboardHtml(dash, {}, false, nullptr, &tables);
        QVERIFY(html.contains("grid-template-columns:repeat(12"));
        QVERIFY(html.contains("Alpha"));
        QVERIFY(html.contains("span-4"));
    }
};

QTEST_GUILESS_MAIN(ChartFederatedTest)
#include "chart_federated_test.moc"
