// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tabular_import.hpp"

#include "quesail/database.hpp"
#include "quesail/xlsx_codec.hpp"

#include <QByteArray>
#include <QDateTime>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

QString writeFileBytes(const QTemporaryDir &dir, const QString &name, const QByteArray &bytes) {
    const QString path = dir.filePath(name);
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return {};
    f.write(bytes);
    f.close();
    return path;
}

ConnectionProfile makeSqliteProfile(const QTemporaryDir &dir, const QString &name) {
    ConnectionProfile p;
    p.id = QStringLiteral("sqlite-test");
    p.name = QStringLiteral("sqlite-test");
    p.driver = DatabaseKind::SQLite;
    p.database = dir.filePath(name);
    QFile init(p.database);
    if (init.open(QIODevice::WriteOnly))
        init.close();
    return p;
}

TableColumn makeCol(const QString &name, const QString &type, bool nullable = true, int pk = 0) {
    TableColumn c;
    c.name = name;
    c.type = type;
    c.nullable = nullable;
    c.primaryKey = pk;
    return c;
}

} // namespace

class TabularImportTest final : public QObject {
    Q_OBJECT

private slots:
    void csvEncodingDelimiterMultilineAndHeaderRows() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // UTF-8 BOM + semicolon + multiline quotes + 2 preamble rows (headerRow=3, dataStartRow=4)
        const QByteArray bomCsv =
            QByteArray("\xEF\xBB\xBF") +
            QByteArray("# report title\n# generated\nid;name;note\n1;Alice;\"line1\nline2\"\n2;Bob;\"a\"\"b\"\n");
        const QString bomPath = writeFileBytes(dir, QStringLiteral("bom.csv"), bomCsv);
        QVERIFY(!bomPath.isEmpty());

        TabularSourceOptions opts;
        opts.headerRow = 3;
        opts.dataStartRow = 4;
        const auto preview = loadTabularPreview(bomPath, opts, 50, 20);
        QVERIFY2(preview.error.isEmpty(), qPrintable(preview.error));
        QCOMPARE(preview.resolvedFormat, TabularSourceFormat::Csv);
        QCOMPARE(preview.detectedDelimiter, QLatin1Char(';'));
        QCOMPARE(preview.headers, (QStringList{QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("note")}));
        QCOMPARE(int(preview.rows.size()), 2);
        QCOMPARE(preview.rows.at(0).at(2).toString(), QStringLiteral("line1\nline2"));
        QCOMPARE(preview.rows.at(1).at(2).toString(), QStringLiteral("a\"b"));

        // TSV & pipe delimiter detection
        const QString tsvPath = writeFileBytes(dir, QStringLiteral("sample.tsv"), "a\tb\n1\t2\n");
        QCOMPARE(detectTabularCsvDelimiter(tsvPath), QLatin1Char('\t'));
        const QString pipePath = writeFileBytes(dir, QStringLiteral("pipe.csv"), "a|b|c\n1|2|3\n4|5|6\n");
        QCOMPARE(detectTabularCsvDelimiter(pipePath), QLatin1Char('|'));

        // GB18030/GBK auto-detect ("编号,姓名\n1,张三\n2,李四\n")
        const QByteArray gbkBytes = QByteArrayLiteral(
            "\xb1\xe0\xba\xc5,\xd0\xd5\xc3\xfb\n1,\xd5\xc5\xc8\xfd\n2,\xc0\xee\xcb\xc4\n");
        const QString gbkPath = writeFileBytes(dir, QStringLiteral("gbk.csv"), gbkBytes);
        QVERIFY(!gbkPath.isEmpty());
        const QString enc = detectTextFileEncoding(gbkPath);
        QVERIFY(enc.contains(QStringLiteral("GB"), Qt::CaseInsensitive));
        const auto gbkPreview = loadTabularPreview(gbkPath, TabularSourceOptions{}, 20, 20);
        QVERIFY2(gbkPreview.error.isEmpty(), qPrintable(gbkPreview.error));
        QCOMPARE(gbkPreview.headers.value(1), QStringLiteral("姓名"));
        QCOMPARE(gbkPreview.rows.at(0).at(1).toString(), QStringLiteral("张三"));
    }

    void xlsxPreviewCustomHeaderAndMultiSheetImport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString xlsxPath = dir.filePath(QStringLiteral("multi.xlsx"));
        XlsxSheetData s1;
        s1.name = QStringLiteral("Users");
        s1.columns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
        s1.rows = {{1, QStringLiteral("Alice")}, {2, QStringLiteral("Bob")}};
        XlsxSheetData s2;
        s2.name = QStringLiteral("Orders");
        s2.columns = QStringList{QStringLiteral("order_id"), QStringLiteral("amount")};
        s2.rows = {{100, 42.5}, {101, 99.0}};
        const TaskResult wr = writeXlsxFile(xlsxPath, {s1, s2});
        QVERIFY2(wr.error.isEmpty(), qPrintable(wr.error));

        const auto p = loadTabularPreview(xlsxPath, TabularSourceOptions{}, 20, 20);
        QVERIFY2(p.error.isEmpty(), qPrintable(p.error));
        QCOMPARE(p.resolvedFormat, TabularSourceFormat::Xlsx);
        QCOMPARE(p.sheets, (QStringList{QStringLiteral("Users"), QStringLiteral("Orders")}));
        QCOMPARE(int(p.rows.size()), 2);

        const ConnectionProfile sqlite = makeSqliteProfile(dir, QStringLiteral("multi.sqlite"));
        TabularImportJob job;
        job.profile = sqlite;
        job.sourceFiles = QStringList{xlsxPath};
        job.preferBulkFastPath = false;

        TabularSheetImportTarget t1{0, QStringLiteral("Users"), QStringLiteral("users_tbl"), true};
        TabularSheetImportTarget t2{1, QStringLiteral("Orders"), QStringLiteral("orders_tbl"), true};
        const auto res = executeMultiSheetXlsxImport(job, xlsxPath, {t1, t2});
        QVERIFY2(res.fatalError.isEmpty(), qPrintable(res.fatalError));
        QCOMPARE(res.importedRows, qint64(4));

        auto db = connectDatabase(sqlite);
        const auto c1 = db->execute(QStringLiteral("SELECT COUNT(*) FROM \"users_tbl\""), {10, 4096, 256}, cancellation());
        const auto c2 = db->execute(QStringLiteral("SELECT COUNT(*) FROM \"orders_tbl\""), {10, 4096, 256}, cancellation());
        QCOMPARE(c1.rows.at(0).at(0).toInt(), 2);
        QCOMPARE(c2.rows.at(0).at(0).toInt(), 2);
    }

    void jsonArrayRootPathNestingAndJsonLines() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QByteArray nestedJson = R"({
            "meta": {"ok": true},
            "data": {
                "items": [
                    {"id": 1, "user": {"name": "Alice", "city": "BJ"}, "tags": ["a", "b"]},
                    {"id": 2, "user": {"name": "Bob"}, "extra": "sparse"}
                ]
            }
        })";
        const QString jsonPath = writeFileBytes(dir, QStringLiteral("payload.json"), nestedJson);

        TabularSourceOptions opts;
        opts.jsonRootPath = QStringLiteral("$.data.items");
        opts.jsonNesting = TabularJsonNestingMode::FlattenUnderscore;
        const auto pUnder = loadTabularPreview(jsonPath, opts, 20, 32);
        QVERIFY2(pUnder.error.isEmpty(), qPrintable(pUnder.error));
        QCOMPARE(pUnder.resolvedFormat, TabularSourceFormat::JsonArray);
        QVERIFY(pUnder.headers.contains(QStringLiteral("user_name")));
        QVERIFY(pUnder.headers.contains(QStringLiteral("user_city")));
        QVERIFY(pUnder.headers.contains(QStringLiteral("extra")));
        QCOMPARE(int(pUnder.rows.size()), 2);

        opts.jsonNesting = TabularJsonNestingMode::FlattenDot;
        const auto pDot = loadTabularPreview(jsonPath, opts, 20, 32);
        QVERIFY(pDot.headers.contains(QStringLiteral("user.name")));

        opts.jsonNesting = TabularJsonNestingMode::KeepJsonString;
        const auto pKeep = loadTabularPreview(jsonPath, opts, 20, 32);
        QVERIFY(pKeep.headers.contains(QStringLiteral("user")));
        const int userIdx = pKeep.headers.indexOf(QStringLiteral("user"));
        QVERIFY(pKeep.rows.at(0).at(userIdx).toString().contains(QStringLiteral("\"Alice\"")));

        const QByteArray jsonl = "{\"id\":1,\"a\":\"x\"}\n{\"id\":2,\"b\":\"y\"}\n\n";
        const QString jsonlPath = writeFileBytes(dir, QStringLiteral("stream.jsonl"), jsonl);
        const auto pLines = loadTabularPreview(jsonlPath, TabularSourceOptions{}, 20, 32);
        QVERIFY2(pLines.error.isEmpty(), qPrintable(pLines.error));
        QCOMPARE(pLines.resolvedFormat, TabularSourceFormat::JsonLines);
        QVERIFY(pLines.headers.contains(QStringLiteral("a")));
        QVERIFY(pLines.headers.contains(QStringLiteral("b")));
        QCOMPARE(int(pLines.rows.size()), 2);
    }

    void columnTransformsCoverAllRules() {
        TabularColumnTransform t;
        t.trimWhitespace = true;
        t.nullTokens = QStringList{QStringLiteral("N/A"), QStringLiteral("\\N")};
        QCOMPARE(applyColumnTransform(QStringLiteral("  hi  "), QStringLiteral("TEXT"), t).toString(), QStringLiteral("hi"));
        QVERIFY(applyColumnTransform(QStringLiteral(" N/A "), QStringLiteral("TEXT"), t).isNull());
        QVERIFY(applyColumnTransform(QStringLiteral("\\N"), QStringLiteral("TEXT"), t).isNull());

        t.commaDecimal = true;
        QCOMPARE(applyColumnTransform(QStringLiteral("1.234,56"), QStringLiteral("DECIMAL(10,2)"), t).toString(),
                 QStringLiteral("1234.56"));

        TabularColumnTransform dFmt;
        dFmt.dateInputFormat = QStringLiteral("yyyy/MM/dd");
        QCOMPARE(applyColumnTransform(QStringLiteral("2026/05/09"), QStringLiteral("DATE"), dFmt).toString(),
                 QStringLiteral("2026-05-09"));

        TabularColumnTransform unixS;
        unixS.dateInputFormat = QStringLiteral("unix_s");
        QVERIFY(applyColumnTransform(QStringLiteral("1700000000"), QStringLiteral("TIMESTAMP"), unixS).toString().startsWith(QStringLiteral("2023-11-14")));

        TabularColumnTransform unixMs;
        unixMs.dateInputFormat = QStringLiteral("unix_ms");
        QVERIFY(applyColumnTransform(QStringLiteral("1700000000000"), QStringLiteral("TIMESTAMP"), unixMs).toString().startsWith(QStringLiteral("2023-11-14")));

        TabularColumnTransform excelSerial;
        excelSerial.dateInputFormat = QStringLiteral("excel_serial");
        QCOMPARE(applyColumnTransform(QStringLiteral("45292"), QStringLiteral("DATE"), excelSerial).toString(),
                 QStringLiteral("2024-01-01"));

        TabularColumnTransform defT;
        defT.emptyAsNull = true;
        defT.defaultValue = QStringLiteral("fallback");
        QCOMPARE(applyColumnTransform(QStringLiteral(""), QStringLiteral("TEXT"), defT).toString(), QStringLiteral("fallback"));

        TabularColumnTransform constT;
        constT.useConstant = true;
        constT.defaultValue = QStringLiteral("CONST_V");
        QCOMPARE(applyColumnTransform(QStringLiteral("ignored"), QStringLiteral("TEXT"), constT).toString(), QStringLiteral("CONST_V"));
    }

    void multiDialectSchemaAndInsertPlans() {
        const QStringList headers{QStringLiteral("id"), QStringLiteral("amount"), QStringLiteral("created_at"), QStringLiteral("label")};
        const QVector<QVector<QVariant>> rows{
            {1, 12.5, QStringLiteral("2026-01-01"), QStringLiteral("alpha")},
            {2, 99.0, QStringLiteral("2026-01-02"), QStringLiteral("beta")}
        };
        CatalogNode scope;
        scope.schema = QStringLiteral("app");
        scope.database = QStringLiteral("app");

        for (DatabaseKind kind : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL, DatabaseKind::Oracle,
                                  DatabaseKind::SQLServer, DatabaseKind::Dameng, DatabaseKind::ClickHouse,
                                  DatabaseKind::SQLite}) {
            const auto plan = inferTabularNewTablePlan(kind, scope, QStringLiteral("demo.csv"), {}, headers, rows);
            QVERIFY2(plan.valid, qPrintable(plan.error));
            QVERIFY(plan.createTableSql.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive));
        }

        // Doris internal & external 3-part catalog
        CatalogNode dorisExt;
        dorisExt.tableProperties.insert(QStringLiteral("catalogName"), QStringLiteral("iceberg"));
        dorisExt.database = QStringLiteral("demo_db");
        const auto dorisPlan = inferTabularNewTablePlan(DatabaseKind::Doris, dorisExt, QStringLiteral("t.csv"), QStringLiteral("t_user"), headers, rows);
        QVERIFY2(dorisPlan.valid, qPrintable(dorisPlan.error));
        QVERIFY2(dorisPlan.createTableSql.contains(QStringLiteral("`iceberg`.`demo_db`.`t_user`")),
                 qPrintable(dorisPlan.createTableSql));

        // MERGE plans for Oracle, Dameng, SQL Server
        const auto oraUpsert = buildTabularInsertPlan(DatabaseKind::Oracle, QStringLiteral("\"APP\".\"T\""),
                                                      {QStringLiteral("ID"), QStringLiteral("NAME")},
                                                      TabularConflictMode::UpsertByPrimaryKey, {QStringLiteral("ID")});
        QVERIFY(oraUpsert.usesMerge);
        QVERIFY(oraUpsert.prefix.contains(QStringLiteral("MERGE INTO")));
        QVERIFY(oraUpsert.suffix.contains(QStringLiteral("WHEN MATCHED THEN UPDATE SET")));

        const auto dmIgnore = buildTabularInsertPlan(DatabaseKind::Dameng, QStringLiteral("\"APP\".\"T\""),
                                                     {QStringLiteral("ID"), QStringLiteral("NAME")},
                                                     TabularConflictMode::IgnoreDuplicates, {QStringLiteral("ID")});
        QVERIFY(dmIgnore.usesMerge);
        QVERIFY(dmIgnore.suffix.contains(QStringLiteral("WHEN NOT MATCHED THEN INSERT")));

        const auto mssqlUpsert = buildTabularInsertPlan(DatabaseKind::SQLServer, QStringLiteral("[dbo].[T]"),
                                                        {QStringLiteral("id"), QStringLiteral("name")},
                                                        TabularConflictMode::UpsertByPrimaryKey, {QStringLiteral("id")});
        QVERIFY(mssqlUpsert.usesMerge);
        QVERIFY(mssqlUpsert.prefix.contains(QStringLiteral("MERGE INTO")));
    }

    void sqliteExecutionTiersAndRejectedRows() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const ConnectionProfile sqlite = makeSqliteProfile(dir, QStringLiteral("exec.sqlite"));
        {
            auto db = connectDatabase(sqlite);
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE \"items\" (\"id\" INTEGER PRIMARY KEY, \"name\" TEXT NOT NULL)"),
                                {1, 4096, 256}, cancellation()).error.isEmpty());
        }

        const QString csv1 = writeFileBytes(dir, QStringLiteral("items1.csv"), "id,name\n1,one\n2,two\n3,three\n");
        CatalogNode tbl;
        tbl.kind = QStringLiteral("table");
        tbl.object = QStringLiteral("items");

        TabularColumnMapping m1{0, QStringLiteral("id"), makeCol(QStringLiteral("id"), QStringLiteral("INTEGER"), false, 1), {}};
        TabularColumnMapping m2{1, QStringLiteral("name"), makeCol(QStringLiteral("name"), QStringLiteral("TEXT"), false, 0), {}};

        // Tier 1: IBulkIngest fast path (Append)
        TabularImportJob bulkJob;
        bulkJob.profile = sqlite;
        bulkJob.targetNode = tbl;
        bulkJob.sourceFiles = QStringList{csv1};
        bulkJob.mappings = {m1, m2};
        bulkJob.preferBulkFastPath = true;
        const auto bulkRes = executeTabularImport(bulkJob);
        QVERIFY2(bulkRes.fatalError.isEmpty(), qPrintable(bulkRes.fatalError));
        QCOMPARE(bulkRes.importedRows, qint64(3));
        QVERIFY(!bulkRes.engineUsed.isEmpty());

        // Tier 2: UpsertByPrimaryKey + multi-row
        const QString csv2 = writeFileBytes(dir, QStringLiteral("items2.csv"), "id,name\n2,TWO_UPDATED\n4,four\n");
        TabularImportJob upsertJob = bulkJob;
        upsertJob.sourceFiles = QStringList{csv2};
        upsertJob.preferBulkFastPath = false;
        upsertJob.conflictMode = TabularConflictMode::UpsertByPrimaryKey;
        upsertJob.conflictKeyColumns = QStringList{QStringLiteral("id")};
        const auto upRes = executeTabularImport(upsertJob);
        QVERIFY2(upRes.fatalError.isEmpty(), qPrintable(upRes.fatalError));
        QCOMPARE(upRes.importedRows, qint64(2));

        // Tier 3: Bad-row isolation + rejected_rows.csv (duplicate PK 1)
        const QString csvBad = writeFileBytes(dir, QStringLiteral("bad.csv"), "id,name\n1,dup\n5,five\n");
        const QString rejPath = dir.filePath(QStringLiteral("rejected.csv"));
        TabularImportJob badJob = bulkJob;
        badJob.sourceFiles = QStringList{csvBad};
        badJob.preferBulkFastPath = false;
        badJob.stopOnError = false;
        badJob.rejectedRowsOutputPath = rejPath;
        const auto badRes = executeTabularImport(badJob);
        QVERIFY2(badRes.fatalError.isEmpty(), qPrintable(badRes.fatalError));
        QCOMPARE(badRes.importedRows, qint64(1));
        QCOMPARE(badRes.failedRows, qint64(1));
        QCOMPARE(badRes.rejectedRowsPath, rejPath);
        QFile rejFile(rejPath);
        QVERIFY(rejFile.open(QIODevice::ReadOnly));
        const QByteArray rejBytes = rejFile.readAll();
        QVERIFY(rejBytes.startsWith("\xEF\xBB\xBF"));
        QVERIFY(rejBytes.contains("dup"));

        // TruncateAndLoad
        TabularImportJob truncJob = bulkJob;
        truncJob.sourceFiles = QStringList{csv1};
        truncJob.writeMode = TabularWriteMode::TruncateAndLoad;
        const auto truncRes = executeTabularImport(truncJob);
        QVERIFY2(truncRes.fatalError.isEmpty(), qPrintable(truncRes.fatalError));
        QCOMPARE(truncRes.importedRows, qint64(3));
    }

    void importTemplateRoundTripOmitsCredentials() {
        TabularImportTemplate tpl;
        tpl.name = QStringLiteral("daily_users");
        tpl.source.encoding = QStringLiteral("GB18030");
        tpl.source.headerRow = 2;
        tpl.source.dataStartRow = 3;
        tpl.source.jsonRootPath = QStringLiteral("$.rows");
        tpl.source.jsonNesting = TabularJsonNestingMode::FlattenDot;
        tpl.writeMode = TabularWriteMode::TruncateAndLoad;
        tpl.conflictMode = TabularConflictMode::UpsertByPrimaryKey;
        tpl.conflictKeyColumns = QStringList{QStringLiteral("id")};
        TabularColumnTransform tr;
        tr.trimWhitespace = true;
        tr.nullTokens = QStringList{QStringLiteral("NULL"), QStringLiteral("-")};
        tr.dateInputFormat = QStringLiteral("yyyy/MM/dd");
        tpl.mappings.push_back({0, QStringLiteral("user_id"), makeCol(QStringLiteral("id"), QStringLiteral("BIGINT")), tr});

        const QJsonObject json = tpl.toJson();
        const QByteArray raw = QJsonDocument(json).toJson(QJsonDocument::Compact);
        QVERIFY(!raw.contains("password"));
        QVERIFY(!raw.contains("secret"));

        QString err;
        const TabularImportTemplate back = TabularImportTemplate::fromJson(json, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(back.name, tpl.name);
        QCOMPARE(back.source.encoding, tpl.source.encoding);
        QCOMPARE(back.source.headerRow, 2);
        QCOMPARE(back.source.dataStartRow, 3);
        QCOMPARE(back.source.jsonRootPath, QStringLiteral("$.rows"));
        QCOMPARE(back.source.jsonNesting, TabularJsonNestingMode::FlattenDot);
        QCOMPARE(back.writeMode, TabularWriteMode::TruncateAndLoad);
        QCOMPARE(back.conflictMode, TabularConflictMode::UpsertByPrimaryKey);
        QCOMPARE(int(back.mappings.size()), 1);
        QCOMPARE(back.mappings.at(0).transform.trimWhitespace, true);
        QCOMPARE(back.mappings.at(0).transform.dateInputFormat, QStringLiteral("yyyy/MM/dd"));
    }
};

QTEST_MAIN(TabularImportTest)
#include "tabular_import_test.moc"
