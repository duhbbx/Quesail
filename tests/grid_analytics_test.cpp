#include "quesail/grid_analytics.hpp"

#include <QDateTime>
#include <QTimeZone>
#include <QtTest>
#include <cmath>

using namespace quesail;

class GridAnalyticsTest : public QObject {
    Q_OBJECT

private slots:
    void selectionSummaryEmpty();
    void selectionSummaryMixedNullsAndNumericStrings();
    void selectionSummaryTruncation();
    void inspectCellNullAndPlain();
    void inspectCellJson();
    void inspectCellXmlAndHtml();
    void inspectCellImageAndBinary();
    void inspectCellGeometryWkt();
    void inspectCellUnixTimestamp();
    void quickFilterSqlDialects();
};

#ifndef Q_MOC_RUN

void GridAnalyticsTest::selectionSummaryEmpty() {
    const auto s = computeSelectionSummary({});
    QCOMPARE(s.totalCells, qint64(0));
    QCOMPARE(s.nonNullCells, qint64(0));
    QCOMPARE(s.distinctValues, qint64(0));
    QCOMPARE(s.numericCount, qint64(0));
    QVERIFY(!s.hasNumeric);
    QVERIFY(!s.truncated);
    QVERIFY(s.formattedStatus.contains(QStringLiteral("选中 0 格")));
}

void GridAnalyticsTest::selectionSummaryMixedNullsAndNumericStrings() {
    const QVector<QVariant> values{
        QVariant(10),
        QVariant(QStringLiteral("20.5")),
        QVariant(),
        QVariant(QStringLiteral(" 10 ")),
        QVariant(QStringLiteral("abc")),
        QVariant(true),
        QVariant(-0.5),
    };
    const auto s = computeSelectionSummary(values);
    QCOMPARE(s.totalCells, qint64(7));
    QCOMPARE(s.nonNullCells, qint64(6));
    QCOMPARE(s.numericCount, qint64(4)); // 10, "20.5", " 10 ", -0.5
    QVERIFY(s.hasNumeric);
    QVERIFY(!s.truncated);
    QVERIFY(std::abs(s.sum - 40.0) < 1e-9);
    QVERIFY(std::abs(s.average - 10.0) < 1e-9);
    QVERIFY(std::abs(s.minValue - (-0.5)) < 1e-9);
    QVERIFY(std::abs(s.maxValue - 20.5) < 1e-9);
    QCOMPARE(s.distinctValues, qint64(6)); // "10" vs " 10 " differ as raw strings, plus 20.5, abc, true, -0.5

    QVERIFY(s.formattedStatus.contains(QStringLiteral("选中 7 格")));
    QVERIFY(s.formattedStatus.contains(QStringLiteral("非空 6")));
    QVERIFY(s.formattedStatus.contains(QStringLiteral("求和 40")));
    QVERIFY(s.formattedStatus.contains(QStringLiteral("均值 10")));
    QVERIFY(s.formattedStatus.contains(QStringLiteral("最小 -0.5")));
    QVERIFY(s.formattedStatus.contains(QStringLiteral("最大 20.5")));
    QVERIFY(s.formattedStatus.contains(QStringLiteral("去重 6")));
}

void GridAnalyticsTest::selectionSummaryTruncation() {
    QVector<QVariant> values;
    values.reserve(25);
    for (int i = 0; i < 25; ++i)
        values.append(i + 1);

    const auto s = computeSelectionSummary(values, 10);
    QVERIFY(s.truncated);
    QCOMPARE(s.totalCells, qint64(10));
    QCOMPARE(s.nonNullCells, qint64(10));
    QCOMPARE(s.numericCount, qint64(10));
    QVERIFY(std::abs(s.sum - 55.0) < 1e-9);
    QVERIFY(std::abs(s.maxValue - 10.0) < 1e-9);
    QVERIFY(s.formattedStatus.contains(QStringLiteral("已截断")));
}

void GridAnalyticsTest::inspectCellNullAndPlain() {
    const auto nullInfo = inspectCellValue(QVariant());
    QCOMPARE(nullInfo.kind, CellContentKind::Null);
    QCOMPARE(nullInfo.kindLabel, QStringLiteral("NULL"));
    QCOMPARE(nullInfo.formattedText, QStringLiteral("NULL"));

    const auto plainInfo = inspectCellValue(QStringLiteral("hello world"), QStringLiteral("varchar"), 5);
    QCOMPARE(plainInfo.kind, CellContentKind::Plain);
    QVERIFY(plainInfo.truncated);
    QCOMPARE(plainInfo.formattedText, QStringLiteral("hello"));
}

void GridAnalyticsTest::inspectCellJson() {
    const auto objInfo = inspectCellValue(QStringLiteral("{\"user\":{\"id\":42,\"name\":\"alice\"},\"ok\":true}"));
    QCOMPARE(objInfo.kind, CellContentKind::Json);
    QVERIFY(objInfo.formattedText.contains(QLatin1Char('\n')));
    QVERIFY(objInfo.formattedText.contains(QStringLiteral("\"name\": \"alice\"")));
    QVERIFY(objInfo.summary.contains(QStringLiteral("2 个键")));

    const auto arrInfo = inspectCellValue(QStringLiteral("[1, 2, 3]"));
    QCOMPARE(arrInfo.kind, CellContentKind::Json);
    QVERIFY(arrInfo.summary.contains(QStringLiteral("3 项")));
}

void GridAnalyticsTest::inspectCellXmlAndHtml() {
    const auto xmlInfo = inspectCellValue(QStringLiteral("<root><item id=\"1\">hello</item></root>"));
    QCOMPARE(xmlInfo.kind, CellContentKind::XmlHtml);
    QVERIFY(xmlInfo.formattedText.contains(QLatin1Char('\n')));
    QVERIFY(xmlInfo.formattedText.contains(QStringLiteral("<item id=\"1\">hello</item>")) ||
            xmlInfo.formattedText.contains(QStringLiteral("<item id=\"1\">")));

    const auto htmlInfo = inspectCellValue(QStringLiteral("<!DOCTYPE html><div><br><p>Hi</p></div>"));
    QCOMPARE(htmlInfo.kind, CellContentKind::XmlHtml);
    QVERIFY(htmlInfo.formattedText.contains(QStringLiteral("<p>")));
}

void GridAnalyticsTest::inspectCellImageAndBinary() {
    static const char kPng[] = {'\x89', 'P', 'N', 'G', '\r', '\n', '\x1a', '\n', 0x00, 0x00, 0x00, 0x0d};
    const QByteArray pngBytes(kPng, sizeof(kPng));
    const auto pngInfo = inspectCellValue(pngBytes);
    QCOMPARE(pngInfo.kind, CellContentKind::ImageBytes);
    QVERIFY(pngInfo.summary.startsWith(QStringLiteral("图片字节 · 12 B")));
    QVERIFY(pngInfo.kindLabel.contains(QStringLiteral("PNG")));

    const QByteArray rawBytes("Hello\x00\x01\x02World!", 14);
    const auto hexInfo = inspectCellValue(rawBytes, QStringLiteral("bytea"), 8);
    QCOMPARE(hexInfo.kind, CellContentKind::HexBinary);
    QVERIFY(hexInfo.truncated);
    QVERIFY(hexInfo.formattedText.contains(QStringLiteral("00000000:")));
    QVERIFY(hexInfo.formattedText.contains(QStringLiteral("48 65 6c 6c 6f")));
    QVERIFY(hexInfo.formattedText.contains(QStringLiteral("|Hello...|")));
}

void GridAnalyticsTest::inspectCellGeometryWkt() {
    const auto ptInfo = inspectCellValue(QStringLiteral("POINT (116.397128 39.916527)"));
    QCOMPARE(ptInfo.kind, CellContentKind::GeometryWkt);
    QVERIFY(ptInfo.summary.contains(QStringLiteral("POINT")));
    QCOMPARE(ptInfo.formattedText, QStringLiteral("POINT (116.397128 39.916527)"));

    const auto polyInfo = inspectCellValue(QStringLiteral("SRID=4326;POLYGON ((0 0, 10 0, 10 10, 0 10, 0 0))"));
    QCOMPARE(polyInfo.kind, CellContentKind::GeometryWkt);
    QVERIFY(polyInfo.summary.contains(QStringLiteral("POLYGON")));
    QVERIFY(polyInfo.summary.contains(QStringLiteral("4326")));
}

void GridAnalyticsTest::inspectCellUnixTimestamp() {
    const qint64 sec = 1700000000LL;
    const auto secInfo = inspectCellValue(sec);
    QCOMPARE(secInfo.kind, CellContentKind::UnixTimestamp);
    const QString expectedUtc =
        QDateTime::fromSecsSinceEpoch(sec, QTimeZone::utc()).toString(Qt::ISODate);
    const QString expectedLocal =
        QDateTime::fromSecsSinceEpoch(sec, QTimeZone::utc()).toLocalTime().toString(Qt::ISODate);
    QVERIFY(secInfo.formattedText.contains(expectedUtc));
    QVERIFY(secInfo.formattedText.contains(expectedLocal));

    const qint64 ms = 1700000000123LL;
    const auto msInfo = inspectCellValue(QString::number(ms), QStringLiteral("created_at"));
    QCOMPARE(msInfo.kind, CellContentKind::UnixTimestamp);
    const QString expectedMsUtc =
        QDateTime::fromMSecsSinceEpoch(ms, QTimeZone::utc()).toString(Qt::ISODateWithMs);
    QVERIFY(msInfo.formattedText.contains(expectedMsUtc));
}

void GridAnalyticsTest::quickFilterSqlDialects() {
    QCOMPARE(buildQuickFilterSql(QStringLiteral("email"), QStringLiteral("a@b.com"),
                                 QuickFilterOp::Equals, DatabaseKind::PostgreSQL),
             QStringLiteral("\"email\" = 'a@b.com'"));

    QCOMPARE(buildQuickFilterSql(QStringLiteral("user`name"), QStringLiteral("O'Reilly\\dev"),
                                 QuickFilterOp::Equals, DatabaseKind::MySQL),
             QStringLiteral("`user``name` = 'O''Reilly\\\\dev'"));

    QCOMPARE(buildQuickFilterSql(QStringLiteral("col]1"), 42,
                                 QuickFilterOp::NotEquals, DatabaseKind::SQLServer),
             QStringLiteral("[col]]1] <> 42"));

    QCOMPARE(buildQuickFilterSql(QStringLiteral("notes"), QStringLiteral("it's"),
                                 QuickFilterOp::Contains, DatabaseKind::PostgreSQL),
             QStringLiteral("\"notes\" LIKE '%it''s%'"));

    QCOMPARE(buildQuickFilterSql(QStringLiteral("deleted_at"), QVariant(),
                                 QuickFilterOp::IsNull, DatabaseKind::PostgreSQL),
             QStringLiteral("\"deleted_at\" IS NULL"));

    QCOMPARE(buildQuickFilterSql(QStringLiteral("deleted_at"), QVariant(),
                                 QuickFilterOp::IsNotNull, DatabaseKind::MySQL),
             QStringLiteral("`deleted_at` IS NOT NULL"));
}

#endif

QTEST_GUILESS_MAIN(GridAnalyticsTest)
#include "grid_analytics_test.moc"
