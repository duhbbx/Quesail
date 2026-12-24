// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "hbase_tools_dialog.hpp"
#include "quesail/hbase_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QComboBox>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QTableWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class HBaseDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void restCommandBuildersAndValidation() {
        QCOMPARE(buildHBaseTablesCommand(), QStringLiteral("{\"operation\":\"tables\"}"));
        QCOMPARE(buildHBaseSchemaCommand(QStringLiteral("ns:users")),
                 QStringLiteral("{\"operation\":\"schema\",\"table\":\"ns:users\"}"));
        QCOMPARE(buildHBaseRowsCommand(QStringLiteral("ns:users")),
                 QStringLiteral("{\"operation\":\"rows\",\"table\":\"ns:users\"}"));
        QCOMPARE(buildHBaseRowsCommand(QStringLiteral("ns:users"), QStringLiteral("u#100")),
                 QStringLiteral("{\"operation\":\"rows\",\"startRow\":\"u#100\",\"table\":\"ns:users\"}"));

        // Verify JSON keys parse cleanly
        const QJsonObject rowsObj = QJsonDocument::fromJson(
            buildHBaseRowsCommand(QStringLiteral("orders"), QStringLiteral("2026-")).toUtf8()).object();
        QCOMPARE(rowsObj.value(QStringLiteral("operation")).toString(), QStringLiteral("rows"));
        QCOMPARE(rowsObj.value(QStringLiteral("table")).toString(), QStringLiteral("orders"));
        QCOMPARE(rowsObj.value(QStringLiteral("startRow")).toString(), QStringLiteral("2026-"));

        // Invalid identifiers must throw
        QVERIFY_EXCEPTION_THROWN(validateHBaseTableName(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateHBaseTableName(QStringLiteral("bad/table")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateHBaseTableName(QStringLiteral("a:b:c")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateHBaseColumnFamily(QStringLiteral("cf:bad")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateHBaseSnapshotName(QStringLiteral("bad snap")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildHBaseRowsCommand(QStringLiteral("t"), QStringLiteral("bad\x01key")), std::runtime_error);
    }

    void schemaParsingAndDdlBuilders() {
        QueryResult tablesRes;
        tablesRes.columns = QStringList{QStringLiteral("表")};
        tablesRes.rows.append(QVector<QVariant>{QStringLiteral("default:users")});
        tablesRes.rows.append(QVector<QVariant>{QStringLiteral("analytics:events")});
        const QStringList parsedTables = parseHBaseTablesResult(tablesRes);
        QCOMPARE(parsedTables, (QStringList{QStringLiteral("default:users"), QStringLiteral("analytics:events")}));

        const QString schemaJson = QStringLiteral(R"({
            "name": "ns:users",
            "IS_META": false,
            "ColumnSchema": [
                {
                    "name": "cf",
                    "VERSIONS": "5",
                    "MIN_VERSIONS": "1",
                    "TTL": "604800",
                    "COMPRESSION": "SNAPPY",
                    "BLOOMFILTER": "ROWCOL",
                    "BLOCKSIZE": "32768",
                    "IN_MEMORY": "true",
                    "DATA_BLOCK_ENCODING": "FAST_DIFF"
                },
                {
                    "name": "meta",
                    "VERSIONS": 2,
                    "TTL": "FOREVER",
                    "COMPRESSION": "NONE",
                    "BLOOMFILTER": "ROW",
                    "BLOCKSIZE": 65536,
                    "IN_MEMORY": false,
                    "DATA_BLOCK_ENCODING": "NONE"
                }
            ]
        })");

        QueryResult schemaRes;
        schemaRes.columns = QStringList{QStringLiteral("表"), QStringLiteral("结构")};
        schemaRes.rows.append(QVector<QVariant>{QStringLiteral("ns:users"), schemaJson});
        const HBaseTableSchema schema = parseHBaseTableSchema(schemaRes);
        QCOMPARE(schema.name, QStringLiteral("ns:users"));
        QCOMPARE(int(schema.columnFamilies.size()), 2);

        const auto &cf0 = schema.columnFamilies.at(0);
        QCOMPARE(cf0.name, QStringLiteral("cf"));
        QCOMPARE(cf0.versions, 5);
        QCOMPARE(cf0.minVersions, 1);
        QCOMPARE(cf0.ttlSeconds, 604800);
        QCOMPARE(cf0.compression, QStringLiteral("SNAPPY"));
        QCOMPARE(cf0.bloomFilter, QStringLiteral("ROWCOL"));
        QCOMPARE(cf0.blockSizeBytes, 32768);
        QCOMPARE(cf0.inMemory, true);
        QCOMPARE(cf0.dataBlockEncoding, QStringLiteral("FAST_DIFF"));

        const auto &cf1 = schema.columnFamilies.at(1);
        QCOMPARE(cf1.name, QStringLiteral("meta"));
        QCOMPARE(cf1.ttlSeconds, -1);
        QCOMPARE(cf1.inMemory, false);

        const QString createDdl = buildHBaseCreateTableShell(
            QStringLiteral("ns:users"), schema.columnFamilies,
            QStringList{QStringLiteral("202601"), QStringLiteral("202602")});
        QVERIFY(createDdl.contains(QStringLiteral("create 'ns:users'")));
        QVERIFY(createDdl.contains(QStringLiteral("NAME => 'cf'")));
        QVERIFY(createDdl.contains(QStringLiteral("COMPRESSION => 'SNAPPY'")));
        QVERIFY(createDdl.contains(QStringLiteral("SPLITS => ['202601', '202602']")));

        const QString alterDdl = buildHBaseAlterColumnFamilyShell(QStringLiteral("ns:users"), cf0, false);
        QVERIFY(alterDdl.contains(QStringLiteral("alter 'ns:users'")));
        QVERIFY(alterDdl.contains(QStringLiteral("VERSIONS => 5")));

        const QString deleteCfDdl = buildHBaseAlterColumnFamilyShell(QStringLiteral("ns:users"), cf0, true);
        QCOMPARE(deleteCfDdl, QStringLiteral("alter 'ns:users', {NAME => 'cf', METHOD => 'delete'}"));

        const QString restJson = buildHBaseRestSchemaJson(QStringLiteral("ns:users"), schema.columnFamilies);
        const QJsonObject restObj = QJsonDocument::fromJson(restJson.toUtf8()).object();
        QCOMPARE(restObj.value(QStringLiteral("name")).toString(), QStringLiteral("ns:users"));
        QCOMPARE(int(restObj.value(QStringLiteral("ColumnSchema")).toArray().size()), 2);
    }

    void base64DecoderAndMultiVersionTimelineAndExport() {
        const QString helloB64 = encodeHBaseBase64(QStringLiteral("Hello"));
        QCOMPARE(decodeHBaseBase64(helloB64, HBaseValueEncoding::Utf8), QStringLiteral("Hello"));
        QCOMPARE(decodeHBaseBase64(helloB64, HBaseValueEncoding::Hex), QStringLiteral("48 65 6C 6C 6F"));

        // Binary payload with NUL falls back to 0x hex in UTF-8 mode
        const QByteArray rawBin("\x00\x01\xff", 3);
        const QString binB64 = QString::fromLatin1(rawBin.toBase64());
        QCOMPARE(decodeHBaseBase64(binB64, HBaseValueEncoding::Utf8), QStringLiteral("0x00 01 FF"));
        QCOMPARE(decodeHBaseBase64(binB64, HBaseValueEncoding::Hex), QStringLiteral("00 01 FF"));

        // Build multi-version HBase REST row JSON (intentionally unsorted timestamps)
        const QString rowKeyB64 = encodeHBaseBase64(QStringLiteral("user#1"));
        const QString colNameB64 = encodeHBaseBase64(QStringLiteral("cf:name"));
        const QString colAgeB64 = encodeHBaseBase64(QStringLiteral("cf:age"));
        QJsonArray cells;
        cells.append(QJsonObject{
            {QStringLiteral("column"), colNameB64},
            {QStringLiteral("timestamp"), qint64(1700000001000)},
            {QStringLiteral("$"), encodeHBaseBase64(QStringLiteral("Alice, Jr."))}
        });
        cells.append(QJsonObject{
            {QStringLiteral("column"), colNameB64},
            {QStringLiteral("timestamp"), qint64(1700000003000)},
            {QStringLiteral("$"), encodeHBaseBase64(QStringLiteral("Alice \"Pro\""))}
        });
        cells.append(QJsonObject{
            {QStringLiteral("column"), colAgeB64},
            {QStringLiteral("timestamp"), qint64(1700000002000)},
            {QStringLiteral("$"), encodeHBaseBase64(QStringLiteral("30"))}
        });
        QJsonObject rowEntryObj;
        rowEntryObj.insert(QStringLiteral("key"), rowKeyB64);
        rowEntryObj.insert(QStringLiteral("Cell"), cells);

        QueryResult rowsRes;
        rowsRes.columns = QStringList{QStringLiteral("key"), QStringLiteral("cells")};
        rowsRes.rows.append(QVector<QVariant>{
            rowKeyB64, QString::fromUtf8(QJsonDocument(rowEntryObj).toJson(QJsonDocument::Compact))
        });

        const QVector<HBaseRowEntry> parsed = parseHBaseRowsResult(rowsRes);
        QCOMPARE(int(parsed.size()), 1);
        QCOMPARE(parsed.at(0).keyUtf8, QStringLiteral("user#1"));
        QCOMPARE(int(parsed.at(0).timelines.size()), 2);

        // Timelines sorted by column ascending: cf:age, cf:name
        QCOMPARE(parsed.at(0).timelines.at(0).column, QStringLiteral("cf:age"));
        QCOMPARE(parsed.at(0).timelines.at(1).column, QStringLiteral("cf:name"));

        // Versions inside cf:name sorted descending by timestampMs
        const auto &nameVers = parsed.at(0).timelines.at(1).versions;
        QCOMPARE(int(nameVers.size()), 2);
        QCOMPARE(nameVers.at(0).timestampMs, qint64(1700000003000));
        QCOMPARE(nameVers.at(0).valueUtf8, QStringLiteral("Alice \"Pro\""));
        QCOMPARE(nameVers.at(1).timestampMs, qint64(1700000001000));
        QCOMPARE(nameVers.at(1).valueUtf8, QStringLiteral("Alice, Jr."));

        // Export JSON & CSV checks
        const QString jsonUtf8 = exportHBaseCellsJson(parsed, HBaseValueEncoding::Utf8);
        QVERIFY(jsonUtf8.contains(QStringLiteral("user#1")));
        QVERIFY(jsonUtf8.contains(QStringLiteral("cf:name")));
        QCOMPARE(int(QJsonDocument::fromJson(jsonUtf8.toUtf8()).array().size()), 1);

        const QString csvUtf8 = exportHBaseCellsCsv(parsed, HBaseValueEncoding::Utf8);
        QVERIFY(csvUtf8.contains(QStringLiteral("row_key,column,timestamp_ms,timestamp_utc,value")));
        QVERIFY(csvUtf8.contains(QStringLiteral("\"Alice \"\"Pro\"\"\"")));
        QVERIFY(csvUtf8.contains(QStringLiteral("\"Alice, Jr.\"")));

        const QString csvHex = exportHBaseCellsCsv(parsed, HBaseValueEncoding::Hex);
        QVERIFY(csvHex.contains(QStringLiteral("33 30"))); // "30"
    }

    void crudAndDbaShellBuildersAndSkewAnalyzer() {
        HBaseCrudInput in;
        in.table = QStringLiteral("ns:users");
        in.rowKey = QStringLiteral("u'1");
        in.columnFamily = QStringLiteral("cf");
        in.qualifier = QStringLiteral("score");
        in.value = QStringLiteral("100");
        in.timestampMs = 1700000000000;
        in.incrementAmount = 5;

        QVERIFY(buildHBaseGetShell(in.table, in.rowKey, in.columnFamily, in.qualifier, 3)
                    .contains(QStringLiteral("VERSIONS => 3")));
        QCOMPARE(buildHBasePutShell(in),
                 QStringLiteral("put 'ns:users', 'u\\'1', 'cf:score', '100', 1700000000000"));
        QCOMPARE(buildHBaseDeleteShell(in, false),
                 QStringLiteral("delete 'ns:users', 'u\\'1', 'cf:score', 1700000000000"));
        QCOMPARE(buildHBaseDeleteShell(in, true),
                 QStringLiteral("deleteall 'ns:users', 'u\\'1', 'cf:score'"));
        QCOMPARE(buildHBaseIncrementShell(in),
                 QStringLiteral("incr 'ns:users', 'u\\'1', 'cf:score', 5"));
        QCOMPARE(buildHBaseAppendShell(in),
                 QStringLiteral("append 'ns:users', 'u\\'1', 'cf:score', '100'"));

        // DBA Shell scripts
        QCOMPARE(buildHBaseClusterStatusShell(true), QStringLiteral("status 'detailed'"));
        QVERIFY(buildHBaseMetaRegionScanShell(QStringLiteral("ns:users")).contains(QStringLiteral("ROWPREFIXFILTER => 'ns:users,'")));
        QCOMPARE(buildHBaseTableToggleShell(QStringLiteral("ns:users"), true), QStringLiteral("enable 'ns:users'"));
        QCOMPARE(buildHBaseTableToggleShell(QStringLiteral("ns:users"), false), QStringLiteral("disable 'ns:users'"));
        QCOMPARE(buildHBaseFlushShell(QStringLiteral("ns:users")), QStringLiteral("flush 'ns:users'"));
        QCOMPARE(buildHBaseCompactionShell(QStringLiteral("ns:users"), false), QStringLiteral("compact 'ns:users'"));
        QCOMPARE(buildHBaseCompactionShell(QStringLiteral("ns:users"), true), QStringLiteral("major_compact 'ns:users'"));
        QCOMPARE(buildHBaseSplitShell(QStringLiteral("ns:users"), QStringLiteral("mid")), QStringLiteral("split 'ns:users', 'mid'"));
        QCOMPARE(buildHBaseMergeRegionShell(QStringLiteral("regA"), QStringLiteral("regB"), true),
                 QStringLiteral("merge_region 'regA', 'regB', true"));
        QCOMPARE(buildHBaseSnapshotShell(QStringLiteral("ns:users"), QStringLiteral("snap1")),
                 QStringLiteral("snapshot 'ns:users', 'snap1'"));
        QCOMPARE(buildHBaseCloneSnapshotShell(QStringLiteral("snap1"), QStringLiteral("ns:users_v2")),
                 QStringLiteral("clone_snapshot 'snap1', 'ns:users_v2'"));
        QCOMPARE(buildHBaseRestoreSnapshotShell(QStringLiteral("snap1")),
                 QStringLiteral("restore_snapshot 'snap1'"));
        QCOMPARE(buildHBaseDeleteSnapshotShell(QStringLiteral("snap1")),
                 QStringLiteral("delete_snapshot 'snap1'"));
        QCOMPARE(buildHBaseListSnapshotsShell(), QStringLiteral("list_snapshots"));
        QCOMPARE(buildHBaseBalancerShell(true, true, true), QStringLiteral("balance_switch true\nbalancer"));

        // Skew analyzer: hot spot vs balanced
        QVector<HBaseRegionMetric> hotMetrics;
        hotMetrics.append(HBaseRegionMetric{QStringLiteral("rs-1"), QStringLiteral("r1"), 500, 128});
        hotMetrics.append(HBaseRegionMetric{QStringLiteral("rs-1"), QStringLiteral("r2"), 900, 256});
        hotMetrics.append(HBaseRegionMetric{QStringLiteral("rs-1"), QStringLiteral("r3"), 400, 100});
        hotMetrics.append(HBaseRegionMetric{QStringLiteral("rs-2"), QStringLiteral("r4"), 100, 64});
        const HBaseRegionSkewReport hot = analyzeHBaseRegionSkew(hotMetrics);
        QCOMPARE(hot.totalRegions, 4);
        QCOMPARE(hot.serverCount, 2);
        QCOMPARE(hot.hottestServer, QStringLiteral("rs-1"));
        QCOMPARE(hot.hottestRegion, QStringLiteral("r2"));
        QVERIFY(hot.isHotSpot);
        QVERIFY(hot.skewRatio >= 1.5);

        QVector<HBaseRegionMetric> evenMetrics;
        evenMetrics.append(HBaseRegionMetric{QStringLiteral("rs-1"), QStringLiteral("r1"), 100, 64});
        evenMetrics.append(HBaseRegionMetric{QStringLiteral("rs-2"), QStringLiteral("r2"), 110, 64});
        const HBaseRegionSkewReport even = analyzeHBaseRegionSkew(evenMetrics);
        QVERIFY(!even.isHotSpot);
    }

    void dialogOffscreenTabsPreviewsEncodingAndThemes() {
        ConnectionProfile profile;
        profile.name = QStringLiteral("Test HBase");
        profile.driver = DatabaseKind::HBase;
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 8080;

        QPointer<ui::HBaseToolsDialog> dlg(
            new ui::HBaseToolsDialog(profile, nullptr, 1, QStringLiteral("ns:orders")));
        QVERIFY(!dlg.isNull());
        QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));
        QCOMPARE(dlg->currentPageIndex(), 1);

        auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("hbaseDbaSidebar"));
        auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("hbaseDbaPages"));
        auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("hbaseDbaConsole"));
        auto *scanTable = dlg->findChild<QTableWidget *>(QStringLiteral("hbaseScanTable"));
        auto *encSelect = dlg->findChild<QComboBox *>(QStringLiteral("hbaseValueEncodingSelect"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(scanTable != nullptr);
        QVERIFY(encSelect != nullptr);
        QCOMPARE(pages->count(), 4);

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dlg->currentPageIndex(), i);
        }

        // Page 0: schema & create DDL preview
        dlg->switchToPage(0);
        dlg->setTableFormValues(QStringLiteral("ns:orders"), QStringLiteral("cf"), 5,
                                QStringLiteral("SNAPPY"), QStringLiteral("ROWCOL"));
        dlg->previewTablesCommand();
        dlg->previewSchemaCommand();
        dlg->previewCreateTableShell();
        dlg->previewRestSchemaJson();
        QVERIFY(console->toPlainText().contains(QStringLiteral("\"operation\":\"tables\"")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("\"operation\":\"schema\"")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("create 'ns:orders'")));

        // Page 1: load synthetic row and toggle UTF-8 <-> Hex display
        dlg->switchToPage(1);
        HBaseRowEntry sample;
        sample.rawKeyBase64 = encodeHBaseBase64(QStringLiteral("rk1"));
        sample.keyUtf8 = QStringLiteral("rk1");
        sample.keyHex = QStringLiteral("72 6B 31");
        HBaseCellVersion ver;
        ver.columnFamily = QStringLiteral("cf");
        ver.qualifier = QStringLiteral("val");
        ver.column = QStringLiteral("cf:val");
        ver.timestampMs = 1700000000000;
        ver.timestampFormatted = formatHBaseTimestamp(ver.timestampMs);
        ver.rawValueBase64 = encodeHBaseBase64(QStringLiteral("Hi"));
        ver.valueUtf8 = QStringLiteral("Hi");
        ver.valueHex = QStringLiteral("48 69");
        HBaseCellTimeline tl;
        tl.column = ver.column;
        tl.columnFamily = ver.columnFamily;
        tl.qualifier = ver.qualifier;
        tl.versions.append(ver);
        sample.timelines.append(tl);
        sample.allCells.append(ver);
        dlg->loadRowsForDisplay(QVector<HBaseRowEntry>{sample});

        QCOMPARE(scanTable->rowCount(), 1);
        QCOMPARE(scanTable->item(0, 5)->text(), QStringLiteral("Hi"));
        dlg->setScanFormValues(QStringLiteral("ns:orders"), QStringLiteral("rk"), 50, HBaseValueEncoding::Hex);
        QCOMPARE(scanTable->item(0, 0)->text(), QStringLiteral("72 6B 31"));
        QCOMPARE(scanTable->item(0, 5)->text(), QStringLiteral("48 69"));
        dlg->exportLoadedRowsJson();
        dlg->exportLoadedRowsCsv();
        dlg->previewRowsCommand();

        // Page 2: CRUD previews
        dlg->switchToPage(2);
        dlg->setCrudFormValues(QStringLiteral("ns:orders"), QStringLiteral("rk1"),
                               QStringLiteral("cf"), QStringLiteral("val"),
                               QStringLiteral("ok"), 0, 2);
        dlg->previewGetShell();
        dlg->previewPutShell();
        dlg->previewDeleteShell();
        dlg->previewIncrementShell();
        dlg->previewAppendShell();
        QVERIFY(console->toPlainText().contains(QStringLiteral("put 'ns:orders', 'rk1', 'cf:val', 'ok'")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("incr 'ns:orders', 'rk1', 'cf:val', 2")));

        // Page 3: DBA operations & skew preview
        dlg->switchToPage(3);
        dlg->setOpsFormValues(QStringLiteral("ns:orders"), QStringLiteral("m"),
                              QStringLiteral("snap_01"), QStringLiteral("ns:orders_clone"));
        dlg->previewClusterStatusShell(true);
        dlg->previewMetaRegionScanShell();
        dlg->previewCompactionShell(true);
        dlg->previewSplitShell();
        dlg->previewSnapshotShell();
        dlg->previewCloneSnapshotShell();
        dlg->previewBalancerShell();
        QVERIFY(console->toPlainText().contains(QStringLiteral("major_compact 'ns:orders'")));
        QVERIFY(console->toPlainText().contains(QStringLiteral("snapshot 'ns:orders', 'snap_01'")));

        // 4-theme refresh
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"), QStringLiteral("dark"),
            QStringLiteral("light-yellow"), QStringLiteral("light-green")
        };
        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();

        dlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dlg.isNull());
    }
};

QTEST_MAIN(HBaseDbaTest)
#include "hbase_dba_test.moc"
