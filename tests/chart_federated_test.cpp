#include "quesail/chart_model.hpp"
#include "quesail/database.hpp"
#include "quesail/federated_query.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/interpreter.hpp"

#include <QFile>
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
};

QTEST_GUILESS_MAIN(ChartFederatedTest)
#include "chart_federated_test.moc"
