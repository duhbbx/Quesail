#include "quesail/local_file_analytics.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QDir>
#include <QFile>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

QString writeTextFile(const QString &path, const QByteArray &utf8Bytes) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    file.write(utf8Bytes);
    file.close();
    return path;
}

} // namespace

class LocalFileAnalyticsTest final : public QObject {
    Q_OBJECT

private slots:
    void formatDetectionAndLabels() {
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/events.parquet")), LocalFileFormat::Parquet);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/SALES.CSV")), LocalFileFormat::Csv);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/metrics.tsv")), LocalFileFormat::Tsv);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/users.json")), LocalFileFormat::Json);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/logs.ndjson")), LocalFileFormat::Ndjson);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/logs.jsonl")), LocalFileFormat::Ndjson);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/report.xlsx")), LocalFileFormat::Xlsx);
        QCOMPARE(detectLocalFileFormat(QStringLiteral("/tmp/readme.txt")), LocalFileFormat::Auto);

        QCOMPARE(localFileFormatLabel(LocalFileFormat::Parquet), QStringLiteral("Parquet"));
        QCOMPARE(localFileFormatLabel(LocalFileFormat::Csv), QStringLiteral("CSV"));
        QCOMPARE(localFileFormatLabel(LocalFileFormat::Tsv), QStringLiteral("TSV"));
        QCOMPARE(localFileFormatLabel(LocalFileFormat::Json), QStringLiteral("JSON"));
        QCOMPARE(localFileFormatLabel(LocalFileFormat::Ndjson), QStringLiteral("NDJSON"));
        QCOMPARE(localFileFormatLabel(LocalFileFormat::Xlsx), QStringLiteral("XLSX"));
        QCOMPARE(localFileFormatLabel(LocalFileFormat::Auto), QStringLiteral("Auto"));
    }

    void sanitizeAliasProducesValidSqlIdentifiers() {
        const QRegularExpression valid(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
        for (const QString &sample : {
                 QStringLiteral("/tmp/2026-sales data (final).csv"),
                 QStringLiteral("orders.parquet"),
                 QStringLiteral("12345.json"),
                 QStringLiteral("sqlite_master.csv"),
                 QStringLiteral("---.tsv"),
                 QStringLiteral("a b-c.ndjson"),
             }) {
            const QString alias = sanitizeFileAlias(sample);
            QVERIFY2(valid.match(alias).hasMatch(), qPrintable(alias));
        }
        QCOMPARE(sanitizeFileAlias(QStringLiteral("orders.parquet")), QStringLiteral("orders"));
        QCOMPARE(sanitizeFileAlias(QStringLiteral("/dir/2026-sales data.csv")), QStringLiteral("t_2026_sales_data"));
    }

    void duckDbReadExpressionsAndEscaping() {
        LocalFileSource parquet;
        parquet.path = QStringLiteral("/data/O'Brien's \"files\"/events.parquet");
        parquet.format = LocalFileFormat::Parquet;
        QCOMPARE(duckDbReadExpression(parquet),
                 QStringLiteral("read_parquet('/data/O''Brien''s \"files\"/events.parquet')"));

        LocalFileSource csv;
        csv.path = QStringLiteral("/data/a'b.csv");
        QCOMPARE(duckDbReadExpression(csv), QStringLiteral("read_csv_auto('/data/a''b.csv')"));

        LocalFileSource tsv;
        tsv.path = QStringLiteral("/data/metrics.tsv");
        QCOMPARE(duckDbReadExpression(tsv), QStringLiteral("read_csv_auto('/data/metrics.tsv', delim='\\t')"));

        LocalFileSource json;
        json.path = QStringLiteral("/data/items.ndjson");
        QCOMPARE(duckDbReadExpression(json), QStringLiteral("read_json_auto('/data/items.ndjson')"));

        LocalFileSource xlsx;
        xlsx.path = QStringLiteral("/data/book.xlsx");
        QVERIFY(duckDbReadExpression(xlsx).isEmpty());
    }

    void csvInspectionAndGroupByQuery() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString csvPath = writeTextFile(
            QDir(dir.path()).filePath(QStringLiteral("sales_2026.csv")),
            QByteArray("\xEF\xBB\xBF"
                       "id,category,region,amount\n"
                       "1,Books,\"North, East\",12.5\n"
                       "2,Books,West,7.5\n"
                       "3,Games,East,30.0\n"
                       "4,Games,West,\n"));
        QVERIFY(!csvPath.isEmpty());

        const LocalFileSource src = inspectLocalFile(csvPath, 100);
        QVERIFY2(src.preview.error.isEmpty(), qPrintable(src.preview.error));
        QCOMPARE(src.format, LocalFileFormat::Csv);
        QCOMPARE(src.alias, QStringLiteral("sales_2026"));
        QCOMPARE(src.columns, (QStringList{QStringLiteral("id"), QStringLiteral("category"),
                                            QStringLiteral("region"), QStringLiteral("amount")}));
        QCOMPARE(src.preview.rows.size(), 4);
        QCOMPARE(src.preview.rows.at(0).at(2).toString(), QStringLiteral("North, East"));
        QVERIFY(src.preview.rows.at(3).at(3).isNull());

        const LocalFileQueryResult res = queryLocalFiles(
            {src},
            QStringLiteral("SELECT category, COUNT(*) AS cnt, SUM(amount) AS total "
                           "FROM sales_2026 GROUP BY category ORDER BY category"));
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QVERIFY(res.engineUsed == QLatin1String("DuckDB") || res.engineUsed == QLatin1String("SQLite"));
        QCOMPARE(res.result.rows.size(), 2);
        QCOMPARE(res.result.rows.at(0).at(0).toString(), QStringLiteral("Books"));
        QCOMPARE(res.result.rows.at(0).at(1).toLongLong(), 2LL);
        QCOMPARE(res.result.rows.at(0).at(2).toDouble(), 20.0);
        QCOMPARE(res.result.rows.at(1).at(0).toString(), QStringLiteral("Games"));
        QCOMPARE(res.result.rows.at(1).at(1).toLongLong(), 2LL);
        QCOMPARE(res.result.rows.at(1).at(2).toDouble(), 30.0);
    }

    void tsvInspectionAndQuery() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString tsvPath = writeTextFile(
            QDir(dir.path()).filePath(QStringLiteral("events.tsv")),
            QByteArray("service\tlatency_ms\n"
                       "auth\t15\n"
                       "auth\t25\n"
                       "billing\t40\n"));
        QVERIFY(!tsvPath.isEmpty());

        const LocalFileSource src = inspectLocalFile(tsvPath, 100);
        QVERIFY2(src.preview.error.isEmpty(), qPrintable(src.preview.error));
        QCOMPARE(src.format, LocalFileFormat::Tsv);
        QCOMPARE(src.preview.rows.size(), 3);

        const LocalFileQueryResult res = queryLocalFiles(
            {src},
            QStringLiteral("SELECT service, AVG(latency_ms) AS avg_ms FROM events "
                           "GROUP BY service ORDER BY service"));
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.result.rows.size(), 2);
        QCOMPARE(res.result.rows.at(0).at(0).toString(), QStringLiteral("auth"));
        QCOMPARE(res.result.rows.at(0).at(1).toDouble(), 20.0);
    }

    void jsonAndNdjsonJoinQuery() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString jsonPath = writeTextFile(
            QDir(dir.path()).filePath(QStringLiteral("orders.json")),
            QByteArray(R"([
                {"order_id": 101, "customer_id": 1, "total": 50.0},
                {"order_id": 102, "customer_id": 2, "total": 75.5},
                {"order_id": 103, "customer_id": 1, "total": 25.0}
            ])"));
        const QString ndjsonPath = writeTextFile(
            QDir(dir.path()).filePath(QStringLiteral("customers.ndjson")),
            QByteArray("{\"customer_id\": 1, \"name\": \"Alice\"}\n"
                       "{\"customer_id\": 2, \"name\": \"Bob\"}\n"));
        QVERIFY(!jsonPath.isEmpty());
        QVERIFY(!ndjsonPath.isEmpty());

        const LocalFileSource orders = inspectLocalFile(jsonPath, 100);
        const LocalFileSource customers = inspectLocalFile(ndjsonPath, 100);
        QVERIFY2(orders.preview.error.isEmpty(), qPrintable(orders.preview.error));
        QVERIFY2(customers.preview.error.isEmpty(), qPrintable(customers.preview.error));
        QCOMPARE(orders.format, LocalFileFormat::Json);
        QCOMPARE(customers.format, LocalFileFormat::Ndjson);

        const LocalFileQueryResult joined = queryLocalFiles(
            {orders, customers},
            QStringLiteral("SELECT c.name, SUM(o.total) AS spend "
                           "FROM orders o "
                           "JOIN customers c ON o.customer_id = c.customer_id "
                           "GROUP BY c.name ORDER BY spend DESC"));
        QVERIFY2(joined.error.isEmpty(), qPrintable(joined.error));
        QCOMPARE(joined.result.rows.size(), 2);
        QCOMPARE(joined.result.rows.at(0).at(0).toString(), QStringLiteral("Bob"));
        QCOMPARE(joined.result.rows.at(0).at(1).toDouble(), 75.5);
        QCOMPARE(joined.result.rows.at(1).at(0).toString(), QStringLiteral("Alice"));
        QCOMPARE(joined.result.rows.at(1).at(1).toDouble(), 75.0);
    }

    void xlsxInspectionAndGroupByQuery() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        XlsxSheetData sheet;
        sheet.name = QStringLiteral("Ledger");
        sheet.columns = {QStringLiteral("dept"), QStringLiteral("qty"), QStringLiteral("cost")};
        sheet.rows = {
            {QStringLiteral("eng"), 2, 100.5},
            {QStringLiteral("eng"), 3, 200.5},
            {QStringLiteral("ops"), 5, 50.0},
        };
        const QString xlsxPath = QDir(dir.path()).filePath(QStringLiteral("ledger.xlsx"));
        const TaskResult written = writeXlsxFile(xlsxPath, {sheet});
        QVERIFY2(written.error.isEmpty(), qPrintable(written.error));

        const LocalFileSource src = inspectLocalFile(xlsxPath, 100);
        QVERIFY2(src.preview.error.isEmpty(), qPrintable(src.preview.error));
        QCOMPARE(src.format, LocalFileFormat::Xlsx);
        QCOMPARE(src.alias, QStringLiteral("ledger"));
        QCOMPARE(src.columns, (QStringList{QStringLiteral("dept"), QStringLiteral("qty"), QStringLiteral("cost")}));
        QCOMPARE(src.preview.rows.size(), 3);

        const LocalFileQueryResult res = queryLocalFiles(
            {src},
            QStringLiteral("SELECT dept, SUM(qty) AS total_qty, SUM(cost) AS total_cost "
                           "FROM ledger GROUP BY dept ORDER BY dept"));
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.engineUsed, QStringLiteral("SQLite"));
        QCOMPARE(res.result.rows.size(), 2);
        QCOMPARE(res.result.rows.at(0).at(0).toString(), QStringLiteral("eng"));
        QCOMPARE(res.result.rows.at(0).at(1).toLongLong(), 5LL);
        QCOMPARE(res.result.rows.at(0).at(2).toDouble(), 301.0);
        QCOMPARE(res.result.rows.at(1).at(0).toString(), QStringLiteral("ops"));
        QCOMPARE(res.result.rows.at(1).at(1).toLongLong(), 5LL);
        QCOMPARE(res.result.rows.at(1).at(2).toDouble(), 50.0);
    }

    void boundedRowLimitsAndValidation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        QByteArray csv("id,grp\n");
        for (int i = 1; i <= 25; ++i) {
            csv += QByteArray::number(i) + "," + (i % 2 == 0 ? "even" : "odd") + "\n";
        }
        const QString csvPath = writeTextFile(QDir(dir.path()).filePath(QStringLiteral("numbers.csv")), csv);
        QVERIFY(!csvPath.isEmpty());

        const LocalFileSource previewLimited = inspectLocalFile(csvPath, 5);
        QVERIFY2(previewLimited.preview.error.isEmpty(), qPrintable(previewLimited.preview.error));
        QCOMPARE(previewLimited.preview.rows.size(), 5);
        QVERIFY(previewLimited.preview.truncated);

        QueryLimits limits;
        limits.maxRows = 5;
        const LocalFileQueryResult bounded = queryLocalFiles(
            {previewLimited}, QStringLiteral("SELECT id, grp FROM numbers ORDER BY id"), limits);
        QVERIFY2(bounded.error.isEmpty(), qPrintable(bounded.error));
        QCOMPARE(bounded.result.rows.size(), 5);
        QVERIFY(bounded.result.truncated);

        // Full aggregation still sees all rows even when result output limit is small.
        const LocalFileQueryResult countRes = queryLocalFiles(
            {previewLimited}, QStringLiteral("SELECT COUNT(*) AS n FROM numbers"), limits);
        QVERIFY2(countRes.error.isEmpty(), qPrintable(countRes.error));
        QCOMPARE(countRes.result.rows.size(), 1);
        QCOMPARE(countRes.result.rows.at(0).at(0).toLongLong(), 25LL);

        // Reject mutating/non-analytics statements.
        const LocalFileQueryResult unsafe = queryLocalFiles(
            {previewLimited}, QStringLiteral("DROP TABLE numbers"));
        QVERIFY(!unsafe.error.isEmpty());

        // Reject duplicate aliases.
        LocalFileSource dup = previewLimited;
        const LocalFileQueryResult dupRes = queryLocalFiles(
            {previewLimited, dup}, QStringLiteral("SELECT * FROM numbers"));
        QVERIFY(!dupRes.error.isEmpty());

        // Handle nonexistent file gracefully.
        const LocalFileSource missing = inspectLocalFile(QDir(dir.path()).filePath(QStringLiteral("missing.csv")));
        QVERIFY(!missing.preview.error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(LocalFileAnalyticsTest)
#include "local_file_analytics_test.moc"
