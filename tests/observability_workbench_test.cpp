// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/observability_workbench_pane.hpp"
#include "quesail/observability_workbench.hpp"
#include "quesail/ui_theme.hpp"

#include <QPlainTextEdit>
#include <QTableWidget>
#include <QTreeWidget>
#include <QtTest>
#include <cmath>

using namespace quesail;
using namespace quesail::ui;

class ObservabilityWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void timeRangeAndDurationHelpers() {
        const auto opts = observabilityTimeRangeOptions();
        QCOMPARE(int(opts.size()), 6);

        const auto win = observabilityRangeWindow(ObservabilityTimeRange::Last1h, 1700003600);
        QCOMPARE(win.startSec, qint64(1700000000));
        QCOMPARE(win.endSec, qint64(1700003600));
        QVERIFY(win.suggestedStepSec > 0);

        QCOMPARE(formatObservabilityDurationSec(15), QStringLiteral("15s"));
        QCOMPARE(formatObservabilityDurationSec(60), QStringLiteral("1m"));
        QCOMPARE(formatObservabilityDurationSec(300), QStringLiteral("5m"));
        QCOMPARE(formatObservabilityDurationSec(3600), QStringLiteral("1h"));
        QCOMPARE(formatObservabilityDurationSec(86400), QStringLiteral("1d"));
    }

    void urlBuilders() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Prometheus;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 9090;
        p.tls = false;
        QCOMPARE(buildObservabilityBaseUrl(p), QStringLiteral("http://127.0.0.1:9090"));

        p.tls = true;
        p.host = QStringLiteral("prom.example.com");
        p.port = 9443;
        QCOMPARE(buildObservabilityBaseUrl(p), QStringLiteral("https://prom.example.com:9443"));

        // Avoid double scheme / double port when host already contains URL.
        p.host = QStringLiteral("http://10.0.0.5:9091/prometheus/");
        p.port = 9090;
        QCOMPARE(buildObservabilityBaseUrl(p), QStringLiteral("http://10.0.0.5:9091/prometheus"));

        p.host = QStringLiteral("10.0.0.5:9092");
        p.tls = false;
        p.port = 9090;
        QCOMPARE(buildObservabilityBaseUrl(p), QStringLiteral("http://10.0.0.5:9092"));

        p.host = QStringLiteral("https://metrics.internal/prom/");
        p.port = 9090;
        QCOMPARE(buildObservabilityBaseUrl(p), QStringLiteral("https://metrics.internal/prom"));

        p.host = QStringLiteral("::1");
        p.port = 9090;
        p.tls = false;
        QCOMPARE(buildObservabilityBaseUrl(p), QStringLiteral("http://[::1]:9090"));

        // Endpoint builders
        p.host = QStringLiteral("127.0.0.1");
        p.port = 9090;
        p.tls = false;
        const QString instUrl = buildPrometheusQueryUrl(p, QStringLiteral("up{job=\"api\"}"), false);
        QVERIFY(instUrl.startsWith(QStringLiteral("http://127.0.0.1:9090/api/v1/query?query=")));
        QVERIFY(instUrl.contains(QStringLiteral("%7Bjob%3D%22api%22%7D")));

        const QString rangeUrl = buildPrometheusQueryUrl(
            p, QStringLiteral("rate(http_requests_total[5m])"), true, 1000, 2000, 30);
        QVERIFY(rangeUrl.startsWith(QStringLiteral("http://127.0.0.1:9090/api/v1/query_range?query=")));
        QVERIFY(rangeUrl.contains(QStringLiteral("&start=1000&end=2000&step=30")));

        QCOMPARE(buildPrometheusLabelsUrl(p), QStringLiteral("http://127.0.0.1:9090/api/v1/labels"));
        QCOMPARE(buildPrometheusMetricsUrl(p), QStringLiteral("http://127.0.0.1:9090/api/v1/label/__name__/values"));

        p.driver = DatabaseKind::GrafanaLoki;
        p.port = 3100;
        QCOMPARE(buildLokiLabelsUrl(p), QStringLiteral("http://127.0.0.1:3100/loki/api/v1/labels"));
        QCOMPARE(buildLokiLabelValuesUrl(p, QStringLiteral("app")),
                 QStringLiteral("http://127.0.0.1:3100/loki/api/v1/label/app/values"));
        const QString lokiUrl = buildLokiQueryRangeUrl(p, QStringLiteral("{app=\"web\"}"), 100, 200, 250);
        QVERIFY(lokiUrl.startsWith(QStringLiteral("http://127.0.0.1:3100/loki/api/v1/query_range?query=")));
        QVERIFY(lokiUrl.contains(QStringLiteral("&start=100&end=200&limit=250")));

        p.driver = DatabaseKind::VictoriaLogs;
        p.port = 9428;
        const QString vlUrl = buildVictoriaLogsQueryUrl(p, QStringLiteral("level:error"), 10, 20, 100);
        QVERIFY(vlUrl.startsWith(QStringLiteral("http://127.0.0.1:9428/select/logsql/query?query=")));
        QVERIFY(vlUrl.contains(QStringLiteral("&limit=100&start=10&end=20")));
    }

    void prometheusStringListParser() {
        const QByteArray body = R"({"status":"success","data":["up","node_cpu_seconds_total","process_resident_memory_bytes"]})";
        const QStringList list = parsePrometheusStringListJson(body);
        QCOMPARE(int(list.size()), 3);
        QCOMPARE(list.at(0), QStringLiteral("up"));
        QCOMPARE(list.at(2), QStringLiteral("process_resident_memory_bytes"));

        QVERIFY(parsePrometheusStringListJson(R"({"status":"error","error":"bad"})").isEmpty());
        QVERIFY(parsePrometheusStringListJson("not json").isEmpty());
    }

    void prometheusQueryVectorMatrixAndNaN() {
        const QByteArray vecJson = R"({
            "status":"success",
            "data":{
                "resultType":"vector",
                "result":[
                    {"metric":{"__name__":"up","job":"api","instance":"a:9090"},"value":[1700000000,"1"]},
                    {"metric":{"__name__":"up","job":"db"},"value":[1700000000,"NaN"]}
                ]
            }
        })";
        const auto vec = parsePrometheusQueryJson(vecJson);
        QVERIFY(vec.ok);
        QVERIFY(!vec.truncated);
        QCOMPARE(int(vec.series.size()), 2);
        QCOMPARE(vec.series.at(0).metricName, QStringLiteral("up"));
        QCOMPARE(vec.series.at(0).lastValue, 1.0);
        QCOMPARE(vec.series.at(0).minValue, 1.0);
        QCOMPARE(vec.series.at(0).maxValue, 1.0);
        QCOMPARE(vec.series.at(0).avgValue, 1.0);
        QVERIFY(vec.series.at(0).labelsSummary.contains(QStringLiteral("job=\"api\"")));
        QVERIFY(!vec.series.at(0).labelsSummary.contains(QStringLiteral("__name__")));
        // NaN should be skipped cleanly with finite zero stats.
        QCOMPARE(int(vec.series.at(1).points.size()), 0);
        QVERIFY(std::isfinite(vec.series.at(1).avgValue));

        const QByteArray matJson = R"({
            "status":"success",
            "data":{
                "resultType":"matrix",
                "result":[
                    {
                        "metric":{"__name__":"cpu_usage","host":"n1"},
                        "values":[
                            [1700000000,"10"],
                            [1700000015,"20"],
                            [1700000030,"+Inf"],
                            [1700000045,"30"],
                            [1700000060,"-Inf"]
                        ]
                    }
                ]
            }
        })";
        const auto mat = parsePrometheusQueryJson(matJson);
        QVERIFY(mat.ok);
        QCOMPARE(int(mat.series.size()), 1);
        QCOMPARE(int(mat.series.at(0).points.size()), 3);
        QCOMPARE(mat.series.at(0).minValue, 10.0);
        QCOMPARE(mat.series.at(0).maxValue, 30.0);
        QCOMPARE(mat.series.at(0).avgValue, 20.0);
        QCOMPARE(mat.series.at(0).lastValue, 30.0);

        // Enforce point truncation bound.
        const auto truncPts = parsePrometheusQueryJson(matJson, 500, 2);
        QVERIFY(truncPts.ok);
        QVERIFY(truncPts.truncated);
        QCOMPARE(int(truncPts.series.at(0).points.size()), 2);

        // Enforce series truncation bound.
        const auto truncSeries = parsePrometheusQueryJson(vecJson, 1, 100);
        QVERIFY(truncSeries.ok);
        QVERIFY(truncSeries.truncated);
        QCOMPARE(int(truncSeries.series.size()), 1);

        // Error response.
        const auto errRes = parsePrometheusQueryJson(R"({"status":"error","error":"parse error"})");
        QVERIFY(!errRes.ok);
        QVERIFY(errRes.error.contains(QStringLiteral("parse error")));
    }

    void logSeverityAndLokiParser() {
        QMap<QString, QString> fields;
        fields.insert(QStringLiteral("level"), QStringLiteral("warning"));
        QCOMPARE(classifyLogSeverity(QStringLiteral("all good"), fields), QStringLiteral("WARN"));
        QCOMPARE(classifyLogSeverity(QStringLiteral(R"({"level":"error","msg":"boom"})")), QStringLiteral("ERROR"));
        QCOMPARE(classifyLogSeverity(QStringLiteral("ts=1 level=debug msg=trace")), QStringLiteral("DEBUG"));
        QCOMPARE(classifyLogSeverity(QStringLiteral("INFO server started")), QStringLiteral("INFO"));
        QCOMPARE(classifyLogSeverity(QStringLiteral("FATAL crash")), QStringLiteral("ERROR"));
        QCOMPARE(classifyLogSeverity(QStringLiteral("just a plain message")), QStringLiteral("OTHER"));

        const QByteArray lokiJson = R"({
            "status":"success",
            "data":{
                "result":[
                    {
                        "stream":{"app":"api","env":"prod"},
                        "values":[
                            ["1700000001000000000","ERROR db timeout"],
                            ["1700000003000000000","INFO request completed"]
                        ]
                    },
                    {
                        "stream":{"app":"worker"},
                        "values":[
                            ["1700000002000000000","WARN queue depth high"]
                        ]
                    }
                ]
            }
        })";
        const auto loki = parseLokiStreamsJson(lokiJson);
        QVERIFY(loki.ok);
        QVERIFY(!loki.truncated);
        QCOMPARE(int(loki.logs.size()), 3);
        // Sorted newest first.
        QCOMPARE(loki.logs.at(0).level, QStringLiteral("INFO"));
        QCOMPARE(loki.logs.at(1).level, QStringLiteral("WARN"));
        QCOMPARE(loki.logs.at(2).level, QStringLiteral("ERROR"));
        QVERIFY(loki.logs.at(2).streamSummary.contains(QStringLiteral("app=\"api\"")));
        QVERIFY(!loki.logs.at(2).rawJson.isEmpty());

        const auto lokiTrunc = parseLokiStreamsJson(lokiJson, 2);
        QVERIFY(lokiTrunc.ok);
        QVERIFY(lokiTrunc.truncated);
        QCOMPARE(int(lokiTrunc.logs.size()), 2);
    }

    void victoriaLogsNdjsonParser() {
        const QByteArray ndjson =
            "{\"_time\":\"2026-01-01T00:00:01.250Z\",\"_msg\":\"request failed\",\"level\":\"error\",\"service\":\"billing\"}\n"
            "not-valid-json\n"
            "\n"
            "{\"_time\":\"2026-01-01T00:00:02Z\",\"message\":\"health ok\",\"service\":\"gateway\"}\n";
        const auto vl = parseVictoriaLogsNdjson(ndjson);
        QVERIFY(vl.ok);
        QVERIFY(!vl.truncated);
        QCOMPARE(int(vl.logs.size()), 2);
        QCOMPARE(vl.logs.at(0).level, QStringLiteral("ERROR"));
        QCOMPARE(vl.logs.at(0).line, QStringLiteral("request failed"));
        QCOMPARE(vl.logs.at(0).fields.value(QStringLiteral("service")), QStringLiteral("billing"));
        QCOMPARE(vl.logs.at(1).line, QStringLiteral("health ok"));
        QCOMPARE(vl.logs.at(1).level, QStringLiteral("OTHER"));

        const auto vlTrunc = parseVictoriaLogsNdjson(ndjson, 1);
        QVERIFY(vlTrunc.ok);
        QVERIFY(vlTrunc.truncated);
        QCOMPARE(int(vlTrunc.logs.size()), 1);
    }

    void snippetBuilders() {
        QCOMPARE(buildObservabilitySnippet(DatabaseKind::Prometheus, QStringLiteral("up"), true),
                 QStringLiteral("up"));
        QCOMPARE(buildObservabilitySnippet(DatabaseKind::Prometheus, QStringLiteral("api"), false, QStringLiteral("job")),
                 QStringLiteral("job=\"api\""));
        QCOMPARE(buildObservabilitySnippet(DatabaseKind::GrafanaLoki, QStringLiteral("api"), false, QStringLiteral("app")),
                 QStringLiteral("{app=\"api\"}"));
        QCOMPARE(buildObservabilitySnippet(DatabaseKind::VictoriaLogs, QStringLiteral("a\"b"), false, QStringLiteral("msg")),
                 QStringLiteral("msg:\"a\\\"b\""));
        QCOMPARE(buildObservabilitySnippet(DatabaseKind::VictoriaLogs, QStringLiteral("host"), false),
                 QStringLiteral("host:*"));
    }

    void workbenchPaneSmokeTest() {
        setCurrentThemeId(QStringLiteral("light"));

        for (DatabaseKind kind : {DatabaseKind::Prometheus, DatabaseKind::GrafanaLoki, DatabaseKind::VictoriaLogs}) {
            ConnectionProfile p;
            p.driver = kind;
            p.host = QStringLiteral("127.0.0.1");
            p.port = (kind == DatabaseKind::Prometheus) ? 9090 : (kind == DatabaseKind::GrafanaLoki ? 3100 : 9428);

            ObservabilityWorkbenchPane pane(p);
            pane.resize(960, 600);
            QVERIFY(pane.queryEditor() != nullptr);
            QVERIFY(pane.metadataTree() != nullptr);
            QVERIFY(pane.resultTable() != nullptr);

            if (kind == DatabaseKind::Prometheus) {
                QVERIFY(pane.sparklineChart() != nullptr);
                ObservabilitySeries s;
                s.metricName = QStringLiteral("up");
                s.labelsSummary = QStringLiteral("{job=\"api\"}");
                s.points.append(ObservabilityPoint{1700000000000LL, 1.0});
                s.points.append(ObservabilityPoint{1700000015000LL, 0.8});
                s.minValue = 0.8;
                s.maxValue = 1.0;
                s.avgValue = 0.9;
                s.lastValue = 0.8;
                pane.sparklineChart()->setSeries(QVector<ObservabilitySeries>{s});
                const QPixmap pxLight = pane.sparklineChart()->grab();
                QVERIFY(!pxLight.isNull());

                setCurrentThemeId(QStringLiteral("dark"));
                const QPixmap pxDark = pane.sparklineChart()->grab();
                QVERIFY(!pxDark.isNull());
                setCurrentThemeId(QStringLiteral("light"));
            } else {
                QVERIFY(pane.sparklineChart() == nullptr);
            }
        }
    }
};

QTEST_MAIN(ObservabilityWorkbenchTest)
#include "observability_workbench_test.moc"
