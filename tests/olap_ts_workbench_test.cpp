#include "olap_ts_workbench_pane.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/query_service.hpp"
#include "quesail/ui_theme.hpp"

#include <QApplication>
#include <QDateTime>
#include <QImage>
#include <QJsonObject>
#include <QLabel>
#include <QMouseEvent>
#include <QPainter>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTableWidget>
#include <QTest>
#include <QToolButton>
#include <cmath>

using namespace quesail;

namespace {

ConnectionProfile makeProfile(DatabaseKind driver, const QString &id, const QString &db = QString(), bool iotdbTable = false) {
    ConnectionProfile p;
    p.id = id;
    p.name = QStringLiteral("Test-") + id;
    p.driver = driver;
    p.host = QStringLiteral("127.0.0.1");
    p.port = 9000;
    p.database = db;
    p.iotdbTable = iotdbTable;
    return p;
}

} // namespace

class OlapTsWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void modeDetectionAndSupport() {
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::ClickHouse));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::Doris));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::StarRocks));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::SelectDb));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::Tdengine));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::IoTDb));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::QuestDb));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::CnosDb));
        QVERIFY(supportsOlapTsWorkbench(DatabaseKind::KwDb));

        QVERIFY(!supportsOlapTsWorkbench(DatabaseKind::MySQL));
        QVERIFY(!supportsOlapTsWorkbench(DatabaseKind::PostgreSQL));
        QVERIFY(!supportsOlapTsWorkbench(DatabaseKind::SQLite));
        QVERIFY(!supportsOlapTsWorkbench(DatabaseKind::Elasticsearch));

        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::ClickHouse), OlapTsWorkbenchMode::OlapAnalytics);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::Doris), OlapTsWorkbenchMode::OlapAnalytics);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::StarRocks), OlapTsWorkbenchMode::OlapAnalytics);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::SelectDb), OlapTsWorkbenchMode::OlapAnalytics);

        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::Tdengine), OlapTsWorkbenchMode::TimeSeries);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::IoTDb), OlapTsWorkbenchMode::TimeSeries);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::QuestDb), OlapTsWorkbenchMode::TimeSeries);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::CnosDb), OlapTsWorkbenchMode::TimeSeries);
        QCOMPARE(olapTsWorkbenchMode(DatabaseKind::KwDb), OlapTsWorkbenchMode::TimeSeries);
    }

    void clickHouseSqlBuildersAndParsers() {
        const QString partSql = buildClickHousePartitionsSql(QStringLiteral("analytics"), QStringLiteral("events'v2"), true);
        QVERIFY(partSql.contains(QStringLiteral("system.parts")));
        QVERIFY(partSql.contains(QStringLiteral("active = 1")));
        QVERIFY(partSql.contains(QStringLiteral("database = 'analytics'")));
        QVERIFY(partSql.contains(QStringLiteral("table = 'events''v2'")));
        QVERIFY(partSql.contains(QStringLiteral("join_use_nulls = 0")));

        const QString slowSql = buildClickHouseSlowQueriesSql(60, 250, 9999);
        QVERIFY(slowSql.contains(QStringLiteral("system.query_log")));
        QVERIFY(slowSql.contains(QStringLiteral("INTERVAL 60 MINUTE")));
        QVERIFY(slowSql.contains(QStringLiteral("query_duration_ms >= 250")));
        QVERIFY(slowSql.contains(QStringLiteral("LIMIT 200")));
        QVERIFY(slowSql.contains(QStringLiteral("join_use_nulls = 0")));

        const QString mergesSql = buildClickHouseMergesSql(500);
        QVERIFY(mergesSql.contains(QStringLiteral("system.merges")));
        QVERIFY(mergesSql.contains(QStringLiteral("LIMIT 200")));
        QVERIFY(mergesSql.contains(QStringLiteral("join_use_nulls = 0")));

        const QString mutSql = buildClickHouseMutationsSql(true, 50);
        QVERIFY(mutSql.contains(QStringLiteral("system.mutations")));
        QVERIFY(mutSql.contains(QStringLiteral("is_done = 0")));
        QVERIFY(mutSql.contains(QStringLiteral("LIMIT 50")));

        const QString repSql = buildClickHouseReplicasSql(QStringLiteral("analytics"));
        QVERIFY(repSql.contains(QStringLiteral("system.replicas")));
        QVERIFY(repSql.contains(QStringLiteral("database = 'analytics'")));
        QVERIFY(repSql.contains(QStringLiteral("join_use_nulls = 0")));

        const QString topoSql = buildClickHouseTopologySql(QStringLiteral("analytics"));
        QVERIFY(topoSql.contains(QStringLiteral("system.tables")));
        QVERIFY(topoSql.contains(QStringLiteral("MaterializedView")));
        QVERIFY(topoSql.contains(QStringLiteral("Distributed")));

        QCOMPARE(computeCompressionRatio(1024000, 256000), 4.0);
        QCOMPARE(computeCompressionRatio(1024, 0), 0.0);
        QCOMPARE(formatCompressionRatio(4.0), QStringLiteral("4.00x"));
        QCOMPARE(formatCompressionRatio(0.0), QStringLiteral("-"));

        QueryResult partRes;
        partRes.columns = {
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("partition"),
            QStringLiteral("parts_count"), QStringLiteral("total_rows"),
            QStringLiteral("uncompressed_bytes"), QStringLiteral("compressed_bytes"),
            QStringLiteral("has_active"), QStringLiteral("last_modified")
        };
        partRes.rows = {
            {QStringLiteral("analytics"), QStringLiteral("events"), QStringLiteral("202612"),
             12, 1000000, 4096000, 1024000, 1, QStringLiteral("2026-12-15 10:00:00")}
        };
        const auto parsedParts = parseClickHousePartitions(partRes);
        QCOMPARE(parsedParts.size(), 1);
        QCOMPARE(parsedParts.first().partsCount, qint64(12));
        QCOMPARE(parsedParts.first().rows, qint64(1000000));
        QCOMPARE(parsedParts.first().compressionRatio, 4.0);
        QVERIFY(parsedParts.first().active);

        QueryResult mergeRes;
        mergeRes.columns = {
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("elapsed"),
            QStringLiteral("progress"), QStringLiteral("num_parts"), QStringLiteral("total_size_bytes_compressed"),
            QStringLiteral("rows_read"), QStringLiteral("rows_written"),
            QStringLiteral("result_part_name"), QStringLiteral("merge_type")
        };
        mergeRes.rows = {{QStringLiteral("analytics"), QStringLiteral("events"), 14.5, 0.65, 6, 1048576, 5000, 4500, QStringLiteral("202612_1_6_1"), QStringLiteral("REGULAR")}};
        const auto merges = parseClickHouseMerges(mergeRes);
        QCOMPARE(merges.size(), 1);
        QCOMPARE(merges.first().jobKind, QStringLiteral("MERGE"));
        QVERIFY(std::abs(merges.first().progressPercent - 65.0) < 0.01);

        QueryResult repRes;
        repRes.columns = {
            QStringLiteral("database"), QStringLiteral("table"), QStringLiteral("is_leader"),
            QStringLiteral("is_readonly"), QStringLiteral("is_session_expired"),
            QStringLiteral("queue_size"), QStringLiteral("absolute_delay"),
            QStringLiteral("active_replicas"), QStringLiteral("total_replicas"),
            QStringLiteral("zookeeper_exception")
        };
        repRes.rows = {{QStringLiteral("analytics"), QStringLiteral("events_local"), 1, 0, 0, 2, 0, 2, 2, QString()}};
        const auto reps = parseClickHouseReplicas(repRes);
        QCOMPARE(reps.size(), 1);
        QVERIFY(reps.first().healthy);
        QCOMPARE(reps.first().status, QStringLiteral("HEALTHY"));
    }

    void dorisAndStarRocksSqlBuildersAndParsers() {
        QCOMPARE(buildDorisShowDataSql(DatabaseKind::Doris, QStringLiteral("ods")), QStringLiteral("SHOW DATA FROM `ods`"));
        QCOMPARE(buildDorisShowPartitionsSql(DatabaseKind::StarRocks, QStringLiteral("ods"), QStringLiteral("orders")),
                 QStringLiteral("SHOW PARTITIONS FROM `ods`.`orders`"));
        QCOMPARE(buildDorisShowAlterColumnSql(DatabaseKind::SelectDb, QStringLiteral("ods")),
                 QStringLiteral("SHOW ALTER TABLE COLUMN FROM `ods`"));
        QVERIFY(buildDorisShowLoadSql(DatabaseKind::Doris, QStringLiteral("ods"), 500).contains(QStringLiteral("LIMIT 200")));
        QCOMPARE(buildDorisShowBackendsSql(), QStringLiteral("SHOW BACKENDS"));

        QueryResult dataRes;
        dataRes.columns = {QStringLiteral("TableName"), QStringLiteral("Size"), QStringLiteral("ReplicaCount")};
        dataRes.rows = {
            {QStringLiteral("orders"), QStringLiteral("2.00 MB"), 3},
            {QStringLiteral("Total"), QStringLiteral("2.00 MB"), 3}
        };
        const auto dataEntries = parseDorisShowData(dataRes, QStringLiteral("ods"));
        QCOMPARE(dataEntries.size(), 1);
        QCOMPARE(dataEntries.first().table, QStringLiteral("orders"));
        QCOMPARE(dataEntries.first().compressedBytes, qint64(2 * 1024 * 1024));

        QueryResult alterRes;
        alterRes.columns = {QStringLiteral("JobId"), QStringLiteral("TableName"), QStringLiteral("CreateTime"), QStringLiteral("State"), QStringLiteral("Msg"), QStringLiteral("Progress")};
        alterRes.rows = {{1001, QStringLiteral("orders"), QStringLiteral("2026-12-15 09:00:00"), QStringLiteral("RUNNING"), QString(), QStringLiteral("45%")}};
        const auto alters = parseDorisAlterJobs(alterRes, QStringLiteral("ods"));
        QCOMPARE(alters.size(), 1);
        QCOMPARE(alters.first().jobKind, QStringLiteral("ALTER"));
        QCOMPARE(alters.first().progressPercent, 45.0);

        QueryResult beRes;
        beRes.columns = {QStringLiteral("BackendId"), QStringLiteral("Host"), QStringLiteral("HeartbeatPort"), QStringLiteral("Alive"), QStringLiteral("TabletNum"), QStringLiteral("DataUsedCapacity"), QStringLiteral("TotalCapacity"), QStringLiteral("UsedPct"), QStringLiteral("ErrMsg")};
        beRes.rows = {{10001, QStringLiteral("10.0.0.5"), 9050, true, 128, QStringLiteral("10 GB"), QStringLiteral("100 GB"), QStringLiteral("10%"), QString()}};
        const auto backends = parseDorisBackends(beRes);
        QCOMPARE(backends.size(), 1);
        QVERIFY(backends.first().healthy);
        QCOMPARE(backends.first().nodeNameOrHost, QStringLiteral("10.0.0.5:9050"));
    }

    void timeSeriesSqlBuildersAndExtraction() {
        const QString tdStables = buildTimeSeriesCatalogSql(DatabaseKind::Tdengine, QStringLiteral("power"), true);
        QVERIFY(tdStables.contains(QStringLiteral("information_schema.ins_stables")));
        QVERIFY(tdStables.contains(QStringLiteral("db_name = 'power'")));

        TimeSeriesQueryOptions tdOpts;
        tdOpts.kind = DatabaseKind::Tdengine;
        tdOpts.database = QStringLiteral("power");
        tdOpts.tableOrDevice = QStringLiteral("meters");
        tdOpts.valueColumns = {QStringLiteral("voltage"), QStringLiteral("current")};
        tdOpts.aggregation = QStringLiteral("AVG");
        tdOpts.timeRange = QStringLiteral("6h");
        tdOpts.interval = QStringLiteral("5m");
        const QString tdSql = buildTimeSeriesQuerySql(tdOpts);
        QVERIFY(tdSql.contains(QStringLiteral("_wstart AS ts")));
        QVERIFY(tdSql.contains(QStringLiteral("AVG(`voltage`)")));
        QVERIFY(tdSql.contains(QStringLiteral("INTERVAL(5m)")));
        QVERIFY(tdSql.contains(QStringLiteral("NOW - 6h")));

        TimeSeriesQueryOptions iotTreeOpts;
        iotTreeOpts.kind = DatabaseKind::IoTDb;
        iotTreeOpts.iotdbTable = false;
        iotTreeOpts.database = QStringLiteral("root.sg");
        iotTreeOpts.tableOrDevice = QStringLiteral("d1");
        iotTreeOpts.valueColumns = {QStringLiteral("temp")};
        iotTreeOpts.aggregation = QStringLiteral("MAX");
        iotTreeOpts.timeRange = QStringLiteral("1h");
        iotTreeOpts.interval = QStringLiteral("1m");
        const QString iotTreeSql = buildTimeSeriesQuerySql(iotTreeOpts);
        QVERIFY(iotTreeSql.contains(QStringLiteral("root.sg.d1")));
        QVERIFY(iotTreeSql.contains(QStringLiteral("GROUP BY ([now() - 1h, now()), 1m)")));

        TimeSeriesQueryOptions iotTableOpts = iotTreeOpts;
        iotTableOpts.iotdbTable = true;
        iotTableOpts.database = QStringLiteral("factory");
        iotTableOpts.tableOrDevice = QStringLiteral("turbine");
        const QString iotTableSql = buildTimeSeriesQuerySql(iotTableOpts);
        QVERIFY(iotTableSql.contains(QStringLiteral("DATE_BIN(1m, \"time\")")));

        TimeSeriesQueryOptions qdbOpts;
        qdbOpts.kind = DatabaseKind::QuestDb;
        qdbOpts.tableOrDevice = QStringLiteral("trades");
        qdbOpts.valueColumns = {QStringLiteral("price")};
        const QString qdbSql = buildTimeSeriesQuerySql(qdbOpts);
        QVERIFY(qdbSql.contains(QStringLiteral("SAMPLE BY 1m ALIGN TO CALENDAR")));

        TimeSeriesQueryOptions cnosOpts;
        cnosOpts.kind = DatabaseKind::CnosDb;
        cnosOpts.database = QStringLiteral("ocean");
        cnosOpts.tableOrDevice = QStringLiteral("buoys");
        cnosOpts.valueColumns = {QStringLiteral("wave")};
        const QString cnosSql = buildTimeSeriesQuerySql(cnosOpts);
        QVERIFY(cnosSql.contains(QStringLiteral("DATE_BIN(INTERVAL '1 minute'")));

        TimeSeriesQueryOptions kwOpts;
        kwOpts.kind = DatabaseKind::KwDb;
        kwOpts.database = QStringLiteral("grid");
        kwOpts.tableOrDevice = QStringLiteral("smart_meter");
        kwOpts.valueColumns = {QStringLiteral("kwh")};
        const QString kwSql = buildTimeSeriesQuerySql(kwOpts);
        QVERIFY(kwSql.contains(QStringLiteral("time_bucket(\"k_timestamp\", '1m')")));

        // Extraction & downsampling bound check (5000 rows -> maxPoints=2000)
        QueryResult largeRes;
        largeRes.columns = {QStringLiteral("ts"), QStringLiteral("temp"), QStringLiteral("label")};
        largeRes.columnTypes = {QStringLiteral("TIMESTAMP"), QStringLiteral("DOUBLE"), QStringLiteral("VARCHAR")};
        const qint64 baseMs = 1765800000000LL;
        largeRes.rows.reserve(5000);
        for (int i = 0; i < 5000; ++i) {
            largeRes.rows.append({
                QDateTime::fromMSecsSinceEpoch(baseMs + static_cast<qint64>(i) * 1000LL),
                20.0 + std::sin(i * 0.05) * 5.0,
                QStringLiteral("ok")
            });
        }
        const TimeSeriesPlotData plot = extractTimeSeriesPlot(largeRes, 2000);
        QCOMPARE(plot.totalRows, 5000);
        QVERIFY(plot.truncated);
        QVERIFY(plot.sampledRows <= 2000);
        QCOMPARE(plot.series.size(), 1); // ignores non-numeric 'label'
        QCOMPARE(plot.series.first().name, QStringLiteral("temp"));
        QCOMPARE(plot.series.first().points.size(), plot.sampledRows);
        QCOMPARE(plot.minTimestampMs, baseMs);
        QCOMPARE(plot.maxTimestampMs, baseMs + 4999LL * 1000LL);
    }

    void olapPaneOffscreenClickHouseAndDoris() {
        QueryService svc;
        const auto chProfile = makeProfile(DatabaseKind::ClickHouse, QStringLiteral("ch-1"), QStringLiteral("analytics"));
        OlapTsWorkbenchPane chPane(
            chProfile, svc,
            [chProfile]() -> std::optional<ConnectionProfile> { return chProfile; },
            nullptr);

        QCOMPARE(chPane.mode(), OlapTsWorkbenchMode::OlapAnalytics);
        auto *tabs = chPane.findChild<QTabWidget *>(QStringLiteral("olapTsWorkbenchTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->count(), 4);

        chPane.openSection(QStringLiteral("slowQueries"), QStringLiteral("analytics"), QStringLiteral("events"));
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(chPane.currentSectionKey(), QStringLiteral("slowQueries"));

        const QJsonObject state = chPane.sessionState();
        QCOMPARE(state.value(QStringLiteral("kind")).toString(), QStringLiteral("olapTsWorkbench"));
        QCOMPARE(state.value(QStringLiteral("mode")).toString(), QStringLiteral("olapAnalytics"));
        QCOMPARE(state.value(QStringLiteral("activeSection")).toString(), QStringLiteral("slowQueries"));
        QCOMPARE(state.value(QStringLiteral("database")).toString(), QStringLiteral("analytics"));
        QCOMPARE(state.value(QStringLiteral("table")).toString(), QStringLiteral("events"));

        OlapTsWorkbenchPane chRestored(
            chProfile, svc,
            [chProfile]() -> std::optional<ConnectionProfile> { return chProfile; },
            nullptr);
        chRestored.restoreView(state);
        QCOMPARE(chRestored.currentSectionKey(), QStringLiteral("slowQueries"));
        QCOMPARE(chRestored.sessionState().value(QStringLiteral("database")).toString(), QStringLiteral("analytics"));

        const auto dorisProfile = makeProfile(DatabaseKind::Doris, QStringLiteral("doris-1"), QStringLiteral("ods"));
        OlapTsWorkbenchPane dorisPane(
            dorisProfile, svc,
            [dorisProfile]() -> std::optional<ConnectionProfile> { return dorisProfile; },
            nullptr);
        QCOMPARE(dorisPane.mode(), OlapTsWorkbenchMode::OlapAnalytics);
        auto *dorisTabs = dorisPane.findChild<QTabWidget *>(QStringLiteral("olapTsWorkbenchTabs"));
        QVERIFY(dorisTabs != nullptr);
        QCOMPARE(dorisTabs->count(), 4);
        dorisPane.openSection(QStringLiteral("replicas"), QStringLiteral("ods"));
        QCOMPARE(dorisPane.currentSectionKey(), QStringLiteral("replicas"));

        chPane.disconnect();
        chRestored.disconnect();
        dorisPane.disconnect();
    }

    void timeSeriesPaneOffscreenTdengineAndIotdb() {
        QueryService svc;
        QString draftedDb;
        QString draftedSql;

        const auto tdProfile = makeProfile(DatabaseKind::Tdengine, QStringLiteral("td-1"), QStringLiteral("power"));
        OlapTsWorkbenchPane tdPane(
            tdProfile, svc,
            [tdProfile]() -> std::optional<ConnectionProfile> { return tdProfile; },
            [&](const QString &db, const QString &sql) {
                draftedDb = db;
                draftedSql = sql;
            });

        QCOMPARE(tdPane.mode(), OlapTsWorkbenchMode::TimeSeries);
        auto *tabs = tdPane.findChild<QTabWidget *>(QStringLiteral("olapTsWorkbenchTabs"));
        QVERIFY(tabs != nullptr);
        QCOMPARE(tabs->count(), 3);

        tdPane.openSection(QStringLiteral("timeseries"), QStringLiteral("power"), QStringLiteral("meters"));
        QCOMPARE(tabs->currentIndex(), 1);
        QCOMPARE(tdPane.currentSectionKey(), QStringLiteral("timeseries"));

        auto *sqlEditor = tdPane.findChild<QPlainTextEdit *>(QStringLiteral("tsSqlEditor"));
        QVERIFY(sqlEditor != nullptr);
        QVERIFY(sqlEditor->toPlainText().contains(QStringLiteral("INTERVAL(1m)")));
        QVERIFY(sqlEditor->toPlainText().contains(QStringLiteral("meters")));

        auto *openBtn = tdPane.findChild<QToolButton *>(QStringLiteral("tsOpenQueryBtn"));
        QVERIFY(openBtn != nullptr);
        openBtn->click();
        QCOMPARE(draftedDb, QStringLiteral("power"));
        QVERIFY(draftedSql.contains(QStringLiteral("INTERVAL(1m)")));

        const QJsonObject tdState = tdPane.sessionState();
        QCOMPARE(tdState.value(QStringLiteral("kind")).toString(), QStringLiteral("olapTsWorkbench"));
        QCOMPARE(tdState.value(QStringLiteral("mode")).toString(), QStringLiteral("timeSeries"));
        QCOMPARE(tdState.value(QStringLiteral("activeSection")).toString(), QStringLiteral("timeseries"));
        QCOMPARE(tdState.value(QStringLiteral("table")).toString(), QStringLiteral("meters"));

        OlapTsWorkbenchPane tdRestored(
            tdProfile, svc,
            [tdProfile]() -> std::optional<ConnectionProfile> { return tdProfile; },
            nullptr);
        tdRestored.restoreView(tdState);
        QCOMPARE(tdRestored.currentSectionKey(), QStringLiteral("timeseries"));
        QCOMPARE(tdRestored.sessionState().value(QStringLiteral("table")).toString(), QStringLiteral("meters"));

        const auto iotProfile = makeProfile(DatabaseKind::IoTDb, QStringLiteral("iot-1"), QStringLiteral("root.sg"), false);
        OlapTsWorkbenchPane iotPane(
            iotProfile, svc,
            [iotProfile]() -> std::optional<ConnectionProfile> { return iotProfile; },
            nullptr);
        QCOMPARE(iotPane.mode(), OlapTsWorkbenchMode::TimeSeries);
        iotPane.openSection(QStringLiteral("timeseries"), QStringLiteral("root.sg"), QStringLiteral("d1"));
        auto *iotSql = iotPane.findChild<QPlainTextEdit *>(QStringLiteral("tsSqlEditor"));
        QVERIFY(iotSql != nullptr);
        QVERIFY(iotSql->toPlainText().contains(QStringLiteral("root.sg.d1")));
        QVERIFY(iotSql->toPlainText().contains(QStringLiteral("GROUP BY ([now() - 1h, now()), 1m)")));

        tdPane.disconnect();
        tdRestored.disconnect();
        iotPane.disconnect();
    }

    void timeSeriesChartWidgetPaintAndHover() {
        TimeSeriesChartWidget chart;
        chart.resize(640, 320);

        QueryResult res;
        res.columns = {QStringLiteral("ts"), QStringLiteral("cpu"), QStringLiteral("mem")};
        const qint64 baseMs = 1765800000000LL;
        for (int i = 0; i < 25; ++i) {
            res.rows.append({
                QDateTime::fromMSecsSinceEpoch(baseMs + i * 60000LL),
                30.0 + i * 1.5,
                60.0 - i * 0.5
            });
        }
        const TimeSeriesPlotData plot = extractTimeSeriesPlot(res, 2000);
        chart.setPlotData(plot);
        QCOMPARE(chart.plotData().series.size(), 2);

        // Render under multiple built-in themes
        for (const QString &themeId : quesail::builtinThemeIds()) {
            quesail::setCurrentThemeId(themeId);
            chart.refreshTheme();
            QImage img(chart.size(), QImage::Format_ARGB32_Premultiplied);
            img.fill(Qt::transparent);
            QPainter p(&img);
            chart.render(&p);
            p.end();
            QVERIFY(!img.isNull());
        }
        quesail::setCurrentThemeId(QStringLiteral("light"));

        // Simulate hover inside plot area
        const QPointF insidePos(320.0, 160.0);
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        QMouseEvent moveEv(QEvent::MouseMove, insidePos, chart.mapToGlobal(insidePos),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
#else
        QMouseEvent moveEv(QEvent::MouseMove, insidePos, chart.mapToGlobal(insidePos.toPoint()),
                           Qt::NoButton, Qt::NoButton, Qt::NoModifier);
#endif
        QApplication::sendEvent(&chart, &moveEv);
        QVERIFY(chart.hoveredIndex() >= 0);
        QVERIFY(chart.hoveredTooltipText().contains(QStringLiteral("cpu:")));
        QVERIFY(chart.hoveredTooltipText().contains(QStringLiteral("mem:")));

        QImage hoverImg(chart.size(), QImage::Format_ARGB32_Premultiplied);
        hoverImg.fill(Qt::transparent);
        QPainter hp(&hoverImg);
        chart.render(&hp);
        hp.end();

        QEvent leaveEv(QEvent::Leave);
        QApplication::sendEvent(&chart, &leaveEv);
        QCOMPARE(chart.hoveredIndex(), -1);
        QVERIFY(chart.hoveredTooltipText().isEmpty());
    }
};

QTEST_MAIN(OlapTsWorkbenchTest)
#include "olap_ts_workbench_test.moc"
