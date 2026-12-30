// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/data_folder_workbench_pane.hpp"
#include "quesail/data_folder_workbench.hpp"
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

void writeFixtureFile(const QString &baseDir, const QString &relativePath, const QByteArray &content) {
    const QString fullPath = baseDir + QLatin1Char('/') + relativePath;
    QDir().mkpath(QFileInfo(fullPath).absolutePath());
    QFile f(fullPath);
    QVERIFY2(f.open(QIODevice::WriteOnly | QIODevice::Truncate), qPrintable(fullPath));
    QCOMPARE(f.write(content), qint64(content.size()));
    f.close();
}

const DataFolderFileEntry *findBySuffix(const DataFolderScanSummary &summary, const QString &suffix) {
    for (int i = 0; i < int(summary.entries.size()); ++i) {
        if (summary.entries.at(i).relativePath.endsWith(suffix))
            return &summary.entries.at(i);
    }
    return nullptr;
}

} // namespace

class DataFolderWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void scanFormatsCountsAndSkipsJunkDirs() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());

        writeFixtureFile(tmp.path(), QStringLiteral("orders.csv"), "id,name,amount\n1,alice,10\n2,bob,25\n");
        writeFixtureFile(tmp.path(), QStringLiteral("metrics.tsv"), "id\tscore\n1\t99\n2\t88\n");
        writeFixtureFile(tmp.path(), QStringLiteral("nested/events.jsonl"), "{\"id\":1,\"ev\":\"open\"}\n{\"id\":2,\"ev\":\"buy\"}\n");
        writeFixtureFile(tmp.path(), QStringLiteral("it's.csv"), "id,note\n1,ok\n");
        writeFixtureFile(tmp.path(), QStringLiteral("README.txt"), "ignored");
        writeFixtureFile(tmp.path(), QStringLiteral(".git/ignored.json"), "{\"x\":1}");
        writeFixtureFile(tmp.path(), QStringLiteral("node_modules/pkg/ignored.csv"), "id\n1\n");
        writeFixtureFile(tmp.path(), QStringLiteral("delta_tbl/_delta_log/000000.json"), "{}");
        writeFixtureFile(tmp.path(), QStringLiteral("delta_tbl/part-0.parquet"), "PAR1");
        writeFixtureFile(tmp.path(), QStringLiteral("iceberg_tbl/metadata/v1.metadata.json"), "{}");

        const DataFolderScanSummary summary = scanDataFolder(tmp.path(), 50);
        QVERIFY2(summary.error.isEmpty(), qPrintable(summary.error));
        QVERIFY(!summary.truncated);
        QCOMPARE(int(summary.entries.size()), 6);
        QCOMPARE(summary.formatCounts.value(dataFolderFormatLabel(DataFolderFileKind::Csv)), 2);
        QCOMPARE(summary.formatCounts.value(dataFolderFormatLabel(DataFolderFileKind::Tsv)), 1);
        QCOMPARE(summary.formatCounts.value(dataFolderFormatLabel(DataFolderFileKind::JsonLines)), 1);
        QCOMPARE(summary.formatCounts.value(dataFolderFormatLabel(DataFolderFileKind::DeltaLake)), 1);
        QCOMPARE(summary.formatCounts.value(dataFolderFormatLabel(DataFolderFileKind::Iceberg)), 1);
        QVERIFY(summary.totalBytes > 0);

        QVERIFY(findBySuffix(summary, QStringLiteral("it's.csv")) != nullptr);
        QVERIFY(findBySuffix(summary, QStringLiteral("ignored.json")) == nullptr);
        QVERIFY(findBySuffix(summary, QStringLiteral("ignored.csv")) == nullptr);
        QVERIFY(findBySuffix(summary, QStringLiteral("delta_tbl/part-0.parquet")) == nullptr);
        QVERIFY(sanitizeDataFolderViewName(QStringLiteral("2026-it's data!")) == QStringLiteral("t2026_it_s_data"));
    }

    void sqlBuildersAndQuoteEscaping() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        writeFixtureFile(tmp.path(), QStringLiteral("orders.csv"), "id,amount\n1,10\n");
        writeFixtureFile(tmp.path(), QStringLiteral("metrics.tsv"), "id\tscore\n1\t99\n");
        writeFixtureFile(tmp.path(), QStringLiteral("events.jsonl"), "{\"id\":1}\n");
        writeFixtureFile(tmp.path(), QStringLiteral("it's.csv"), "id,note\n1,hi\n");

        const DataFolderScanSummary summary = scanDataFolder(tmp.path());
        QVERIFY(summary.error.isEmpty());

        const auto *quotedEntry = findBySuffix(summary, QStringLiteral("it's.csv"));
        const auto *tsvEntry = findBySuffix(summary, QStringLiteral("metrics.tsv"));
        const auto *jsonlEntry = findBySuffix(summary, QStringLiteral("events.jsonl"));
        const auto *csvEntry = findBySuffix(summary, QStringLiteral("orders.csv"));
        QVERIFY(quotedEntry && tsvEntry && jsonlEntry && csvEntry);

        const QString escaped = escapeDuckDbPathLiteral(QStringLiteral("/tmp/it's/data.csv"));
        QCOMPARE(escaped, QStringLiteral("'/tmp/it''s/data.csv'"));

        const QString previewQuoted = buildDataFolderPreviewSql(*quotedEntry, 25);
        QVERIFY(previewQuoted.contains(QStringLiteral("read_csv_auto(")));
        QVERIFY(previewQuoted.contains(QStringLiteral("it''s.csv")));
        QVERIFY(previewQuoted.contains(QStringLiteral("LIMIT 25;")));

        const QString previewTsv = buildDataFolderPreviewSql(*tsvEntry, 50);
        QVERIFY(previewTsv.contains(QStringLiteral("delim='\\t'")));

        const QString previewJsonl = buildDataFolderPreviewSql(*jsonlEntry, 50);
        QVERIFY(previewJsonl.contains(QStringLiteral("format='newline_delimited'")));

        const QString schemaSql = buildDataFolderSchemaSql(*csvEntry);
        QVERIFY(schemaSql.startsWith(QStringLiteral("DESCRIBE SELECT * FROM read_csv_auto(")));

        const QString countSql = buildDataFolderCountSql(*csvEntry);
        QVERIFY(countSql.startsWith(QStringLiteral("SELECT COUNT(*) AS row_count FROM read_csv_auto(")));

        QVector<DataFolderFileEntry> joinTargets;
        joinTargets.append(*csvEntry);
        joinTargets.append(*tsvEntry);
        const QString joinSql = buildDataFolderJoinSql(joinTargets,
                                                       QStringLiteral("LEFT JOIN"),
                                                       QStringLiteral("user_id"));
        QVERIFY(joinSql.contains(QStringLiteral("AS t1")));
        QVERIFY(joinSql.contains(QStringLiteral("LEFT JOIN ")));
        QVERIFY(joinSql.contains(QStringLiteral("AS t2")));
        QVERIFY(joinSql.contains(QStringLiteral("ON t1.\"user_id\" = t2.\"user_id\"")));
        QVERIFY(joinSql.contains(QStringLiteral("LIMIT 200;")));

        const QString exportSql = buildDataFolderExportParquetSql(
            QStringLiteral("SELECT * FROM t1;   \n;"),
            QStringLiteral("/tmp/it's/out.parquet"),
            QStringLiteral("ZSTD"));
        QVERIFY(exportSql.contains(QStringLiteral("COPY (\nSELECT * FROM t1\n) TO '/tmp/it''s/out.parquet'")));
        QVERIFY(exportSql.contains(QStringLiteral("(FORMAT PARQUET, COMPRESSION ZSTD);")));
        QVERIFY(!exportSql.contains(QStringLiteral("t1;")));
    }

    void executeDataFolderSqlEndToEnd() {
        const auto drivers = availableDrivers();
        if (!drivers.contains(DatabaseKind::DataFiles))
            QSKIP("DataFiles driver not compiled in");

        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        writeFixtureFile(tmp.path(), QStringLiteral("orders.csv"), "id,name\n1,alice\n2,bob\n");

        const DataFolderScanSummary summary = scanDataFolder(tmp.path());
        const auto *csvEntry = findBySuffix(summary, QStringLiteral("orders.csv"));
        QVERIFY(csvEntry != nullptr);

        ConnectionProfile profile;
        profile.driver = DatabaseKind::DataFiles;
        profile.database = tmp.path();

        const QString previewSql = buildDataFolderPreviewSql(*csvEntry, 10);
        const QueryResult res = executeDataFolderSql(profile, previewSql);
        if (!res.error.isEmpty() && res.error.contains(QStringLiteral("DuckDB"), Qt::CaseInsensitive))
            QSKIP("DuckDB engine/worker unavailable in this build");
        if (res.title.contains(QStringLiteral("metadata-only"), Qt::CaseInsensitive) ||
            res.title.contains(QStringLiteral("未启用 DuckDB"))) {
            QSKIP("DataFiles running in metadata-only mode without DuckDB engine/worker");
        }

        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(int(res.rows.size()), 2);
        QVERIFY(res.columns.contains(QStringLiteral("name")));
        const int nameCol = res.columns.indexOf(QStringLiteral("name"));
        QCOMPARE(res.rows.at(0).at(nameCol).toString(), QStringLiteral("alice"));
        QCOMPARE(res.rows.at(1).at(nameCol).toString(), QStringLiteral("bob"));
    }

    void workbenchPaneSmokeTest() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        writeFixtureFile(tmp.path(), QStringLiteral("sample.csv"), "id,val\n1,42\n");

        ConnectionProfile profile;
        profile.driver = DatabaseKind::DataFiles;
        profile.database = tmp.path();

        quesail::ui::DataFolderWorkbenchPane pane(profile);
        pane.resize(960, 640);
        pane.refreshFiles();
        QTest::qWait(100);
        QVERIFY(pane.width() > 0);
        QVERIFY(pane.height() > 0);
    }
};

QTEST_MAIN(DataFolderWorkbenchTest)
#include "data_folder_workbench_test.moc"
