#include "quesail/xlsx_codec.hpp"
#include "quesail/result_export.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>
#include <cmath>

using namespace quesail;

class XlsxCodecTest final : public QObject {
    Q_OBJECT

private slots:
    void roundTripMultiSheetAndTypes();
    void previewTruncationAndCancellation();
    void exportResultNewFormats();
};

void XlsxCodecTest::roundTripMultiSheetAndTypes() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("roundtrip.xlsx"));

    XlsxSheetData sheet1;
    sheet1.name = QStringLiteral("订单明细");
    sheet1.columns = {
        QStringLiteral("code"),
        QStringLiteral("title"),
        QStringLiteral("qty"),
        QStringLiteral("price"),
        QStringLiteral("active"),
        QStringLiteral("notes"),
        QStringLiteral("raw"),
    };
    sheet1.rows = {
        {
            QStringLiteral("00123"),
            QStringLiteral("中文测试 🎉"),
            42,
            3.14159,
            true,
            QStringLiteral("A & B <tag> \"quote\""),
            QByteArray::fromHex("00ff"),
        },
        {
            QStringLiteral("00000"),
            QStringLiteral("  padded  "),
            QVariant(),
            -7.5,
            false,
            QStringLiteral("line1\nline2"),
            QVariant(),
        },
        {
            QStringLiteral(""),
            QVariant::fromValue<qlonglong>(9876543210LL),
            0,
            0.0,
            true,
            QVariant(),
            QStringLiteral("tail"),
        },
    };

    XlsxSheetData sheet2;
    sheet2.name = QStringLiteral("汇总 & 统计");
    sheet2.columns = QStringList{QStringLiteral("k"), QStringLiteral("v")};
    sheet2.rows = {{QStringLiteral("total"), 100}};

    const TaskResult written = writeXlsxFile(path, {sheet1, sheet2});
    QVERIFY2(written.error.isEmpty(), qPrintable(written.error));
    QVERIFY(!written.cancelled);
    QCOMPARE(written.artifacts, QStringList{path});

    const QStringList names = readXlsxSheetNames(path);
    QCOMPARE(names, (QStringList{QStringLiteral("订单明细"), QStringLiteral("汇总 & 统计")}));

    const XlsxPreview p0 = readXlsxPreview(path, 0);
    QCOMPARE(p0.sheets, names);
    QCOMPARE(p0.selectedSheet, 0);
    QCOMPARE(p0.columns, sheet1.columns);
    QVERIFY(!p0.truncated);
    QCOMPARE(p0.rows.size(), 3);

    QCOMPARE(p0.rows[0][0].userType(), QMetaType::QString);
    QCOMPARE(p0.rows[0][0].toString(), QStringLiteral("00123"));
    QCOMPARE(p0.rows[0][1].toString(), QStringLiteral("中文测试 🎉"));
    QCOMPARE(p0.rows[0][2].toLongLong(), 42LL);
    QVERIFY(std::abs(p0.rows[0][3].toDouble() - 3.14159) < 1e-9);
    QCOMPARE(p0.rows[0][4].userType(), QMetaType::Bool);
    QCOMPARE(p0.rows[0][4].toBool(), true);
    QCOMPARE(p0.rows[0][5].toString(), QStringLiteral("A & B <tag> \"quote\""));
    QCOMPARE(p0.rows[0][6].toString(), QStringLiteral("00ff"));

    QCOMPARE(p0.rows[1][0].toString(), QStringLiteral("00000"));
    QCOMPARE(p0.rows[1][1].toString(), QStringLiteral("  padded  "));
    QVERIFY(!p0.rows[1][2].isValid() || p0.rows[1][2].isNull());
    QVERIFY(std::abs(p0.rows[1][3].toDouble() - (-7.5)) < 1e-9);
    QCOMPARE(p0.rows[1][4].toBool(), false);
    QCOMPARE(p0.rows[1][5].toString(), QStringLiteral("line1\nline2"));
    QVERIFY(!p0.rows[1][6].isValid() || p0.rows[1][6].isNull());

    QCOMPARE(p0.rows[2][0].toString(), QStringLiteral(""));
    QCOMPARE(p0.rows[2][1].toLongLong(), 9876543210LL);
    QCOMPARE(p0.rows[2][2].toLongLong(), 0LL);
    QCOMPARE(p0.rows[2][3].toLongLong(), 0LL);
    QCOMPARE(p0.rows[2][4].toBool(), true);
    QVERIFY(!p0.rows[2][5].isValid() || p0.rows[2][5].isNull());
    QCOMPARE(p0.rows[2][6].toString(), QStringLiteral("tail"));

    const XlsxPreview p1 = readXlsxPreview(path, 1);
    QCOMPARE(p1.columns, sheet2.columns);
    QCOMPARE(p1.rows.size(), 1);
    QCOMPARE(p1.rows[0][0].toString(), QStringLiteral("total"));
    QCOMPARE(p1.rows[0][1].toLongLong(), 100LL);

    QVector<QVector<QVariant>> streamed;
    const bool ok = streamXlsxRows(path, 0, [&](const QVector<QVariant> &row) {
        streamed.push_back(row);
        return true;
    });
    QVERIFY(ok);
    QCOMPARE(streamed.size(), 4);
    QCOMPARE(streamed[0][0].toString(), QStringLiteral("code"));
    QCOMPARE(streamed[1][0].toString(), QStringLiteral("00123"));
    QCOMPARE(streamed[3][6].toString(), QStringLiteral("tail"));

    // Verify WPS Office / Excel compatibility markers in the raw XLSX zip archive
    QFile rawFile(path);
    QVERIFY(rawFile.open(QIODevice::ReadOnly));
    const QByteArray zipBytes = rawFile.readAll();
    QVERIFY(zipBytes.contains("xl/sharedStrings.xml"));
    QVERIFY(zipBytes.contains("xl/workbook.xml"));
    QVERIFY(zipBytes.contains("xl/worksheets/sheet1.xml"));
}

void XlsxCodecTest::previewTruncationAndCancellation() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = dir.filePath(QStringLiteral("many.xlsx"));

    XlsxSheetData sheet;
    sheet.columns = QStringList{QStringLiteral("id")};
    for (int i = 1; i <= 5; ++i)
        sheet.rows.push_back({i});

    const TaskResult written = writeXlsxFile(path, {sheet});
    QVERIFY(written.error.isEmpty());

    const XlsxPreview truncated = readXlsxPreview(path, 0, 2, 256);
    QVERIFY(truncated.truncated);
    QCOMPARE(truncated.rows.size(), 2);
    QCOMPARE(truncated.rows[0][0].toLongLong(), 1LL);
    QCOMPARE(truncated.rows[1][0].toLongLong(), 2LL);

    auto cancel = cancellation();
    cancel->store(true);
    int seen = 0;
    const bool completed = streamXlsxRows(path, 0, [&](const QVector<QVariant> &) {
        ++seen;
        return true;
    }, cancel);
    QVERIFY(!completed);
    QCOMPARE(seen, 0);

    const TaskResult cancelledWrite = writeXlsxFile(dir.filePath(QStringLiteral("cancelled.xlsx")), {sheet}, cancel);
    QVERIFY(cancelledWrite.cancelled);
}

void XlsxCodecTest::exportResultNewFormats() {
    QueryResult result;
    result.columns = QStringList{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("note"), QStringLiteral("blob")};
    result.rows = {
        {1, QStringLiteral("Alice | Bob"), QStringLiteral("line1\nline2"), QByteArray::fromHex("ab12")},
        {QVariant::fromValue<qlonglong>(9223372036854775806LL), QStringLiteral("<script>&\"x\""), QVariant(), QVariant()},
    };

    const QByteArray md = exportResult(result, ResultExportFormat::Markdown, DatabaseKind::SQLite, QStringLiteral("users"));
    QVERIFY(md.contains("| id | name | note | blob |\n"));
    QVERIFY(md.contains("| --- | --- | --- | --- |\n"));
    QVERIFY(md.contains("Alice \\| Bob"));
    QVERIFY(md.contains("line1<br>line2"));
    QVERIFY(md.contains("| NULL |"));

    const QByteArray html = exportResult(result, ResultExportFormat::Html, DatabaseKind::SQLite, QStringLiteral("users"));
    QVERIFY(html.contains("<!DOCTYPE html>"));
    QVERIFY(html.contains("<meta charset=\"utf-8\">"));
    QVERIFY(html.contains("<table>"));
    QVERIFY(html.contains("&lt;script&gt;&amp;&quot;x&quot;"));
    QVERIFY(html.contains("<td class=\"null\">NULL</td>"));

    const QByteArray ndjson = exportResult(result, ResultExportFormat::Ndjson, DatabaseKind::SQLite, QStringLiteral("users"));
    const QList<QByteArray> lines = ndjson.trimmed().split('\n');
    QCOMPARE(lines.size(), 2);
    const QJsonObject obj0 = QJsonDocument::fromJson(lines[0]).object();
    const QJsonObject obj1 = QJsonDocument::fromJson(lines[1]).object();
    QCOMPARE(obj0.value(QStringLiteral("name")).toString(), QStringLiteral("Alice | Bob"));
    QCOMPARE(obj0.value(QStringLiteral("blob")).toObject().value(QStringLiteral("base64")).toString(),
             QString::fromLatin1(QByteArray::fromHex("ab12").toBase64()));
    QCOMPARE(obj1.value(QStringLiteral("id")).toObject().value(QStringLiteral("integer")).toString(),
             QStringLiteral("9223372036854775806"));
    QVERIFY(obj1.value(QStringLiteral("note")).isNull());

    const QByteArray xlsxBytes = exportResult(result, ResultExportFormat::Xlsx, DatabaseKind::SQLite, QStringLiteral("users"));
    QVERIFY(xlsxBytes.startsWith("PK\x03\x04"));

    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString xlsxPath = dir.filePath(QStringLiteral("exported.xlsx"));
    const TaskResult fileResult = exportResultFile(
        xlsxPath, result, ResultExportFormat::Xlsx, DatabaseKind::SQLite, QStringLiteral("users"), {cancellation(), {}});
    QVERIFY(fileResult.error.isEmpty());
    QVERIFY(!fileResult.cancelled);
    QCOMPARE(fileResult.artifacts, QStringList{xlsxPath});

    const XlsxPreview preview = readXlsxPreview(xlsxPath);
    QCOMPARE(preview.sheets, QStringList{QStringLiteral("users")});
    QCOMPARE(preview.columns, result.columns);
    QCOMPARE(preview.rows.size(), 2);
    QCOMPARE(preview.rows[0][1].toString(), QStringLiteral("Alice | Bob"));
    QCOMPARE(preview.rows[0][3].toString(), QStringLiteral("ab12"));
    QVERIFY(!preview.rows[1][2].isValid() || preview.rows[1][2].isNull());
}

QTEST_GUILESS_MAIN(XlsxCodecTest)
#include "xlsx_codec_test.moc"
