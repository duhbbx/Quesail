#include "quesail/bi_dashboard.hpp"
#include "quesail/chart_model.hpp"
#include "quesail/sql_folding.hpp"

#include <QDir>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>
#include <QXmlStreamReader>

using namespace quesail;

namespace {

bool hasRegion(const QVector<SqlFoldRegion> &regions, int startLine, int endLine, SqlFoldKind kind) {
    for (const auto &r : regions) {
        if (r.startLine == startLine && r.endLine == endLine && r.kind == kind)
            return true;
    }
    return false;
}

void verifyInvariants(const QVector<SqlFoldRegion> &regions) {
    QSet<QPair<int, int>> seen;
    for (int i = 0; i < regions.size(); ++i) {
        const auto &r = regions.at(i);
        QVERIFY(r.startLine >= 0);
        QVERIFY(r.endLine > r.startLine);
        const QPair<int, int> key{r.startLine, r.endLine};
        QVERIFY2(!seen.contains(key), "Duplicate (startLine, endLine) fold region");
        seen.insert(key);
        if (i > 0) {
            const auto &prev = regions.at(i - 1);
            QVERIFY(prev.startLine <= r.startLine);
            if (prev.startLine == r.startLine)
                QVERIFY(prev.endLine > r.endLine);
        }
    }
}

} // namespace

class SqlFoldingDashboardTest final : public QObject {
    Q_OBJECT

private slots:
    void foldSingleLineHasNoRegions() {
        const auto regions = findSqlFoldRegions(QStringLiteral("SELECT id, name FROM users WHERE active = 1;"));
        QVERIFY(regions.isEmpty());
    }

    void foldMultiLineCteSubqueryAndMultiStatements() {
        const QString sql = QStringLiteral(
            "-- Header line 1\n"            // 0
            "-- Header line 2\n"            // 1
            "/* Block comment\n"            // 2
            "   second line */\n"           // 3
            "WITH monthly_totals AS (\n"    // 4
            "    SELECT dept,\n"            // 5
            "           SUM(amount) AS total\n" // 6
            "    FROM orders\n"             // 7
            "    GROUP BY dept\n"           // 8
            ")\n"                           // 9
            "SELECT m.dept,\n"              // 10
            "       sub.cnt\n"              // 11
            "FROM monthly_totals m\n"       // 12
            "JOIN (\n"                      // 13
            "    SELECT dept,\n"            // 14
            "           COUNT(*) AS cnt\n"  // 15
            "    FROM items\n"              // 16
            "    GROUP BY dept\n"           // 17
            ") sub ON sub.dept = m.dept;\n" // 18
            "\n"                            // 19
            "SELECT CASE\n"                 // 20
            "           WHEN x > 0 THEN 1\n"// 21
            "           ELSE 0\n"           // 22
            "       END AS flag\n"          // 23
            "FROM t;\n"                     // 24
        );

        const auto regions = findSqlFoldRegions(sql, sql::Dialect::PostgreSQL);
        verifyInvariants(regions);

        QVERIFY(hasRegion(regions, 0, 1, SqlFoldKind::Comment));
        QVERIFY(hasRegion(regions, 2, 3, SqlFoldKind::Comment));
        QVERIFY(hasRegion(regions, 4, 18, SqlFoldKind::Statement));
        QVERIFY(hasRegion(regions, 4, 9, SqlFoldKind::Cte));
        QVERIFY(hasRegion(regions, 13, 18, SqlFoldKind::Subquery));
        QVERIFY(hasRegion(regions, 20, 24, SqlFoldKind::Statement));
        QVERIFY(hasRegion(regions, 20, 23, SqlFoldKind::Block));
    }

    void foldSharedLineKeepsFollowingSql() {
        for (const auto &newline : {QStringLiteral("\n"), QStringLiteral("\r\n")}) {
            const auto check = [&](QString text, int start, int end, SqlFoldKind kind) {
                text.replace(QStringLiteral("\n"), newline);
                const auto semantic = findSqlFoldRegions(text);
                const auto display = sqlEditorFoldRegions(text, sql::Dialect::PostgreSQL);
                verifyInvariants(display);
                QVERIFY(hasRegion(semantic, start, end, kind));
                QVERIFY(hasRegion(display, start, end - 1, kind));
                QVERIFY(!hasRegion(display, start, end, kind));
            };
            check(QStringLiteral("SELECT id\nFROM (\n SELECT '订单'\n) t;"), 1, 3, SqlFoldKind::Subquery);
            check(QStringLiteral("SELECT\n CASE WHEN x THEN 1\n ELSE 2\n END AS n;"), 1, 3, SqlFoldKind::Block);
            check(QStringLiteral("SELECT 1\n/* note\n details\n*/ WHERE true;"), 1, 3, SqlFoldKind::Comment);
            check(QStringLiteral("SELECT 1\nFROM t\nWHERE x=1; SELECT 2;"), 0, 2, SqlFoldKind::Statement);
        }
        const auto mysql = sqlEditorFoldRegions(QStringLiteral(
            "DELIMITER $$\nCREATE PROCEDURE p()\nBEGIN\n SELECT 1;\nEND$$\nDELIMITER ;"), sql::Dialect::MySQL);
        QVERIFY(hasRegion(mysql, 2, 4, SqlFoldKind::Block));
    }

    void foldNamedRegionsAndJoins() {
        const auto nested = findSqlFoldRegions(QStringLiteral(
            "-- #REGION 订单\r\nSELECT 1;\r\n  /* region details */\r\nSELECT 2;\r\n"
            "/* endregion */\r\n-- #endregion\r\n-- ordinary\r\nSELECT 3;"));
        verifyInvariants(nested);
        QVERIFY(hasRegion(nested, 0, 5, SqlFoldKind::NamedRegion));
        QVERIFY(hasRegion(nested, 2, 4, SqlFoldKind::NamedRegion));
        QCOMPARE(nested.front().label, QStringLiteral("订单"));
        const auto opaque = findSqlFoldRegions(QStringLiteral(
            "SELECT $x$\n--region\nSELECT 1;\n--endregion\n$x$;\n"
            "SELECT \"id\n-- region fake\n-- endregion\n\" FROM t;\n"
            "SELECT 1; -- region inline\n/* region also inline */ SELECT 2;\n-- endregion\n"
            "-- regional\n-- endregion\n--region unfinished\nSELECT 3;"));
        for (const auto &r : opaque)
            QVERIFY(r.kind != SqlFoldKind::NamedRegion);

        const auto joins = findSqlFoldRegions(QStringLiteral(
            "SELECT * FROM sales s\nLEFT /* join */ OUTER JOIN (\n SELECT * FROM a\n"
            " JOIN b\n ON b.id=a.id\n WHERE a.n='WHERE'\n) t\n ON s.id=t.id\n"
            "INNER JOIN c\n ON s.c=c.id AND coalesce(c.x,1)=1\nORDER BY s.id;"));
        verifyInvariants(joins);
        QVERIFY(hasRegion(joins, 1, 7, SqlFoldKind::Join));
        QVERIFY(hasRegion(joins, 3, 4, SqlFoldKind::Join));
        QVERIFY(hasRegion(joins, 8, 9, SqlFoldKind::Join));
        for (const auto &suffix : {QString(), QStringLiteral(";"), QStringLiteral(";\nSELECT 1;")}) {
            const auto last = findSqlFoldRegions(QStringLiteral("SELECT * FROM a\nJOIN b\n ON b.id=a.id") + suffix);
            QVERIFY(hasRegion(last, 1, 2, SqlFoldKind::Join));
        }
        const auto adjacent = findSqlFoldRegions(QStringLiteral(
            "SELECT * FROM a\nJOIN b\n ON b.id=a.id\n AND b.k=a.k WHERE b.id=7;"));
        QVERIFY(hasRegion(adjacent, 1, 2, SqlFoldKind::Join));
    }

    void foldProceduralPairs() {
        using Dialect = sql::Dialect;
        const auto mysql = findSqlFoldRegions(QStringLiteral(
            "DELIMITER $$\nCREATE PROCEDURE x()\nBEGIN\n IF 1 THEN\n WHILE 1 DO\n"
            " SELECT IF(1,2,3);\n END WHILE;\n END IF;\nEND$$\nDELIMITER ;"), Dialect::MySQL);
        QVERIFY(hasRegion(mysql, 2, 8, SqlFoldKind::Block));
        QVERIFY(hasRegion(mysql, 3, 7, SqlFoldKind::Block));
        QVERIFY(hasRegion(mysql, 4, 6, SqlFoldKind::Block));
        const auto oracle = findSqlFoldRegions(QStringLiteral(
            "BEGIN\n IF x THEN\n FOR i IN 1..5 LOOP\n SELECT 'END' FROM dual;\n END LOOP;\n END IF;\nEND;"),
            Dialect::Oracle);
        QVERIFY(hasRegion(oracle, 0, 6, SqlFoldKind::Block));
        QVERIFY(hasRegion(oracle, 1, 5, SqlFoldKind::Block));
        QVERIFY(hasRegion(oracle, 2, 4, SqlFoldKind::Block));
        const auto pg = findSqlFoldRegions(QStringLiteral(
            "DO $body$\nBEGIN\n IF true THEN\n PERFORM 1;\n END IF;\nEND;\n$body$;"), Dialect::PostgreSQL);
        QVERIFY(hasRegion(pg, 1, 5, SqlFoldKind::Block));
        QVERIFY(hasRegion(pg, 2, 4, SqlFoldKind::Block));
        const auto pairs = [](std::string_view src, Dialect dialect) {
            return sqlBlockPairs(src, dialect, sql::lex(src, dialect).tokens);
        };
        const auto guarded = pairs("BEGIN TRY\n BEGIN TRANSACTION; SELECT 1;\n END TRY\n"
                                   "BEGIN CATCH\n THROW;\n END CATCH", Dialect::SQLServer);
        QCOMPARE(guarded.size(), std::size_t(2));
        QVERIFY(pairs("BEGIN\nGO -- next batch\nEND", Dialect::SQLServer).empty());
        QVERIFY(pairs("BEGIN DISTRIBUTED TRANSACTION; SELECT 2; END", Dialect::SQLServer).empty());
        QCOMPARE(pairs("BEGIN SELECT 1 END\nIF 1=1 BEGIN SELECT 2 END", Dialect::SQLServer).size(),
                 std::size_t(2));
        QCOMPARE(pairs("DO LANGUAGE plpgsql $$ BEGIN NULL; END $$;", Dialect::PostgreSQL).size(),
                 std::size_t(1));
        QVERIFY(pairs("DO LANGUAGE plpythonu $$ BEGIN NULL; END $$;", Dialect::PostgreSQL).empty());
        QVERIFY(pairs("SELECT $$ BEGIN IF true THEN END IF; END $$", Dialect::PostgreSQL).empty());
        QVERIFY(pairs("CREATE FUNCTION f() RETURNS text AS $$ BEGIN END $$ LANGUAGE plpythonu",
                      Dialect::PostgreSQL).empty());
        QCOMPARE(pairs("CREATE FUNCTION f() RETURNS void AS $$ BEGIN NULL; END $$ LANGUAGE plpgsql",
                       Dialect::PostgreSQL).size(), std::size_t(1));
        QVERIFY(pairs("SELECT 'BEGIN', `END`; /* BEGIN END */", Dialect::MySQL).empty());
        QVERIFY(pairs("BEGIN IF 1 THEN SELECT 2; END LOOP;", Dialect::Oracle).empty());
    }

    void foldBeginEndBlockAndIgnoresTransactionBegin() {
        const QString sql = QStringLiteral(
            "BEGIN TRANSACTION;\n"          // 0
            "CREATE PROCEDURE demo()\n"     // 1
            "BEGIN\n"                       // 2
            "    IF x > 0 THEN\n"           // 3
            "        SET y = 1;\n"          // 4
            "    END IF;\n"                 // 5
            "    SELECT CASE\n"             // 6
            "               WHEN y = 1 THEN 'ok'\n" // 7
            "               ELSE 'no'\n"    // 8
            "           END;\n"             // 9
            "END;\n"                        // 10
        );

        const auto regions = findSqlFoldRegions(sql, sql::Dialect::SQLServer);
        verifyInvariants(regions);

        // Single-line BEGIN TRANSACTION must not create a fold region or misalign BEGIN..END.
        QVERIFY(!hasRegion(regions, 0, 10, SqlFoldKind::Block));
        QVERIFY(hasRegion(regions, 1, 10, SqlFoldKind::Statement));
        QVERIFY(hasRegion(regions, 2, 10, SqlFoldKind::Block));
        QVERIFY(hasRegion(regions, 6, 9, SqlFoldKind::Block));
    }

    void foldDeduplicatesIdenticalSpan() {
        const QString sql = QStringLiteral(
            "BEGIN\n"
            "    SELECT 1;\n"
            "END\n"
        );
        const auto regions = findSqlFoldRegions(sql, sql::Dialect::SQLServer);
        verifyInvariants(regions);
        QCOMPARE(regions.size(), 1);
        QCOMPARE(regions.first().startLine, 0);
        QCOMPARE(regions.first().endLine, 2);
        QCOMPARE(regions.first().kind, SqlFoldKind::Block);
    }

    void foldIncompleteSqlDoesNotThrow() {
        const QString sql = QStringLiteral(
            "WITH partial AS (\n"
            "    SELECT 'unclosed\n"
            "FROM t\n"
        );
        const auto regions = findSqlFoldRegions(sql, sql::Dialect::PostgreSQL);
        verifyInvariants(regions);
    }

    void biDashboardJsonAndDiskRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString filePath = dir.filePath(QStringLiteral("nested/bi_dashboards.json"));

        // Non-existent file should load cleanly with empty vector.
        QVector<BiDashboard> emptyLoaded;
        QString err;
        QVERIFY(loadBiDashboards(filePath, emptyLoaded, &err));
        QVERIFY(emptyLoaded.isEmpty());
        QVERIFY(err.isEmpty());

        BiDashboard d1;
        d1.id = QStringLiteral("dash-1");
        d1.name = QStringLiteral("Sales KPI");
        d1.description = QStringLiteral("Revenue and order volume");

        BiDashboardCard c1;
        c1.id = QStringLiteral("card-1");
        c1.title = QStringLiteral("Monthly Revenue");
        c1.connectionId = QStringLiteral("conn-pg-1");
        c1.schema = QStringLiteral("analytics");
        c1.sql = QStringLiteral("SELECT month, SUM(revenue) FROM sales GROUP BY month");
        c1.spec.kind = ChartKind::Line;
        c1.spec.aggregation = ChartAggregation::Sum;
        c1.spec.xColumn = 0;
        c1.spec.yColumn = 1;
        c1.spec.maxCategories = 30;
        c1.spec.title = QStringLiteral("Monthly Revenue");
        c1.colSpan = 2;
        c1.refreshSeconds = 60;

        BiDashboardCard c2;
        c2.id = QStringLiteral("card-2");
        c2.title = QStringLiteral("Channel Share");
        c2.connectionId = QStringLiteral("conn-pg-1");
        c2.sql = QStringLiteral("SELECT channel, COUNT(*) FROM orders GROUP BY channel");
        c2.spec.kind = ChartKind::Pie;
        c2.spec.aggregation = ChartAggregation::Count;
        c2.spec.xColumn = 0;
        c2.spec.yColumn = 1;
        c2.spec.maxCategories = 10;
        c2.colSpan = 1;
        c2.refreshSeconds = 0;

        d1.cards = {c1, c2};

        // Direct JSON round-trip
        const QJsonObject jsonObj = biDashboardToJson(d1);
        const BiDashboard decoded = biDashboardFromJson(jsonObj);
        QCOMPARE(decoded.id, d1.id);
        QCOMPARE(decoded.name, d1.name);
        QCOMPARE(decoded.description, d1.description);
        QCOMPARE(decoded.cards.size(), 2);
        QCOMPARE(decoded.cards[0].spec.kind, ChartKind::Line);
        QCOMPARE(decoded.cards[0].spec.aggregation, ChartAggregation::Sum);
        QCOMPARE(decoded.cards[0].spec.maxCategories, 30);
        QCOMPARE(decoded.cards[0].colSpan, 2);
        QCOMPARE(decoded.cards[0].refreshSeconds, 60);
        QCOMPARE(decoded.cards[1].spec.kind, ChartKind::Pie);
        QCOMPARE(decoded.cards[1].spec.aggregation, ChartAggregation::Count);

        // Save & load round-trip
        QVERIFY2(saveBiDashboards(filePath, {d1}, &err), qPrintable(err));
        QFile savedFile(filePath);
        QVERIFY(savedFile.open(QIODevice::ReadOnly));
        const QByteArray rawJson = savedFile.readAll();
        QVERIFY(!rawJson.contains("password"));

        QVector<BiDashboard> reloaded;
        QVERIFY2(loadBiDashboards(filePath, reloaded, &err), qPrintable(err));
        QCOMPARE(reloaded.size(), 1);
        QCOMPARE(reloaded[0].id, d1.id);
        QCOMPARE(reloaded[0].cards.size(), 2);
        QCOMPARE(reloaded[0].cards[0].sql, c1.sql);
        QCOMPARE(reloaded[0].cards[0].schema, c1.schema);

        // Invalid JSON fails cleanly
        const QString badPath = dir.filePath(QStringLiteral("bad.json"));
        QFile badFile(badPath);
        QVERIFY(badFile.open(QIODevice::WriteOnly));
        badFile.write("{not valid json");
        badFile.close();
        QVERIFY(!loadBiDashboards(badPath, reloaded, &err));
        QVERIFY(!err.isEmpty());
    }

    void exportBiDashboardHtmlEscapesAndEmbedsSvg() {
        BiDashboard dashboard;
        dashboard.id = QStringLiteral("d-xss");
        dashboard.name = QStringLiteral("Q1 <Report> & \"KPI\" '2026'");
        dashboard.description = QStringLiteral("<script>alert('desc')</script>");

        BiDashboardCard card1;
        card1.id = QStringLiteral("c1");
        card1.title = QStringLiteral("Sales <img src=x onerror=alert(1)> & Total");
        card1.colSpan = 2;
        card1.spec.kind = ChartKind::Bar;
        card1.spec.aggregation = ChartAggregation::Sum;
        card1.spec.xColumn = 0;
        card1.spec.yColumn = 1;

        BiDashboardCard card2;
        card2.id = QStringLiteral("c2");
        card2.title = QStringLiteral("Empty Card");
        card2.colSpan = 1;

        dashboard.cards = {card1, card2};

        QueryResult qr;
        qr.columns = {QStringLiteral("region"), QStringLiteral("total")};
        qr.rows = {
            {QStringLiteral("North & East"), 120},
            {QStringLiteral("South <West>"), 240},
        };
        const ChartSeriesData series = buildChartSeries(qr, card1.spec);
        const QByteArray svg = renderChartSvg(series, card1.spec, 800, 420);

        const QByteArray htmlBytes = exportBiDashboardHtml(dashboard, {{card1.id, svg}}, true);
        const QString html = QString::fromUtf8(htmlBytes);

        QVERIFY(html.contains(QStringLiteral("<!DOCTYPE html>")));
        QVERIFY(html.contains(QStringLiteral("grid-template-columns: repeat(2")));
        QVERIFY(html.contains(QStringLiteral("card span-2")));

        // Verify XSS payloads are escaped and raw <script>/<img tags are not injected.
        QVERIFY(!html.contains(QStringLiteral("<script>alert('desc')</script>")));
        QVERIFY(html.contains(QStringLiteral("&lt;script&gt;alert(&#39;desc&#39;)&lt;/script&gt;")));
        QVERIFY(!html.contains(QStringLiteral("<img src=x")));
        QVERIFY(html.contains(QStringLiteral("&lt;img src=x onerror=alert(1)&gt;")));
        QVERIFY(html.contains(QStringLiteral("Q1 &lt;Report&gt; &amp; &quot;KPI&quot; &#39;2026&#39;")));

        // Verify embedded inline <svg> without duplicate <?xml declaration.
        QVERIFY(html.contains(QStringLiteral("<svg")));
        QVERIFY(html.contains(QStringLiteral("</svg>")));
        QVERIFY(!html.contains(QStringLiteral("<?xml")));
        QVERIFY(html.contains(QStringLiteral("暂无图表数据")));
    }
};

QTEST_GUILESS_MAIN(SqlFoldingDashboardTest)
#include "sql_folding_dashboard_test.moc"
