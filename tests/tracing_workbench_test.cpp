// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/tracing_workbench_pane.hpp"
#include "quesail/tracing_workbench.hpp"
#include "quesail/ui_theme.hpp"

#include <QHostAddress>
#include <QSignalSpy>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>

#include <functional>

using namespace quesail;
using namespace quesail::ui;

namespace {

class MockHttpServer final : public QObject {
public:
    using Handler = std::function<QPair<int, QByteArray>(const QByteArray &method,
                                                         const QByteArray &target,
                                                         const QByteArray &headers)>;

    explicit MockHttpServer(Handler handler, QObject *parent = nullptr)
        : QObject(parent), handler_(std::move(handler)) {
        connect(&server_, &QTcpServer::newConnection, this, [this]() {
            while (QTcpSocket *sock = server_.nextPendingConnection()) {
                connect(sock, &QTcpSocket::readyRead, sock, [this, sock]() {
                    QByteArray buf = buffers_.value(sock);
                    buf.append(sock->readAll());
                    buffers_[sock] = buf;
                    const int hdrEnd = buf.indexOf("\r\n\r\n");
                    if (hdrEnd < 0)
                        return;
                    const QByteArray headerBlock = buf.left(hdrEnd);
                    const QList<QByteArray> lines = headerBlock.split('\n');
                    if (lines.isEmpty()) {
                        sock->disconnectFromHost();
                        return;
                    }
                    const QList<QByteArray> reqLine = lines.at(0).trimmed().split(' ');
                    const QByteArray method = reqLine.size() > 0 ? reqLine.at(0) : QByteArrayLiteral("GET");
                    const QByteArray target = reqLine.size() > 1 ? reqLine.at(1) : QByteArrayLiteral("/");
                    const auto resp = handler_(method, target, headerBlock);
                    const QByteArray statusText = resp.first == 200 ? QByteArrayLiteral("OK")
                        : (resp.first == 404 ? QByteArrayLiteral("Not Found")
                                             : QByteArrayLiteral("Error"));
                    QByteArray wire = QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(resp.first) +
                                      QByteArrayLiteral(" ") + statusText + QByteArrayLiteral("\r\n") +
                                      QByteArrayLiteral("Content-Type: application/json\r\n") +
                                      QByteArrayLiteral("Content-Length: ") + QByteArray::number(int(resp.second.size())) +
                                      QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + resp.second;
                    sock->write(wire);
                    sock->flush();
                    sock->disconnectFromHost();
                    buffers_.remove(sock);
                });
                connect(sock, &QTcpSocket::disconnected, sock, [this, sock]() {
                    buffers_.remove(sock);
                    sock->deleteLater();
                });
            }
        });
    }

    bool start() { return server_.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return server_.serverPort(); }

private:
    QTcpServer server_;
    Handler handler_;
    QHash<QTcpSocket *, QByteArray> buffers_;
};

} // namespace

class TracingWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void baseUrlBuilder() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Jaeger;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 16686;
        p.tls = false;
        QCOMPARE(buildTracingBaseUrl(p), QStringLiteral("http://127.0.0.1:16686"));

        p.tls = true;
        p.host = QStringLiteral("jaeger.example.com");
        p.port = 443;
        QCOMPARE(buildTracingBaseUrl(p), QStringLiteral("https://jaeger.example.com:443"));

        // Default port fallback when port is 0.
        p.driver = DatabaseKind::GrafanaTempo;
        p.tls = false;
        p.host = QStringLiteral("tempo.internal");
        p.port = 0;
        QCOMPARE(buildTracingBaseUrl(p), QStringLiteral("http://tempo.internal:3200"));

        // Respect explicit scheme + subpath and strip trailing slash and userinfo.
        p.host = QStringLiteral("https://user:secret@trace.example.com/tempo/");
        p.port = 3200;
        QCOMPARE(buildTracingBaseUrl(p), QStringLiteral("https://trace.example.com/tempo"));

        // IPv6 literal.
        p.host = QStringLiteral("::1");
        p.port = 16686;
        p.tls = false;
        QCOMPARE(buildTracingBaseUrl(p), QStringLiteral("http://[::1]:16686"));

        // transportHost/transportPort override.
        p.host = QStringLiteral("remote.internal");
        p.port = 16686;
        p.transportHost = QStringLiteral("127.0.0.1");
        p.transportPort = 43210;
        QCOMPARE(buildTracingBaseUrl(p), QStringLiteral("http://127.0.0.1:43210"));
    }

    void assignSpanDepthsAndCycleSafety() {
        QVector<TraceSpan> spans;
        TraceSpan childLate;
        childLate.spanId = QStringLiteral("c2");
        childLate.parentSpanId = QStringLiteral("root");
        childLate.startTimeUs = 300;
        spans.append(childLate);

        TraceSpan grandChild;
        grandChild.spanId = QStringLiteral("gc");
        grandChild.parentSpanId = QStringLiteral("c1");
        grandChild.startTimeUs = 250;
        spans.append(grandChild);

        TraceSpan root;
        root.spanId = QStringLiteral("root");
        root.startTimeUs = 100;
        spans.append(root);

        TraceSpan childEarly;
        childEarly.spanId = QStringLiteral("c1");
        childEarly.parentSpanId = QStringLiteral("root");
        childEarly.startTimeUs = 200;
        spans.append(childEarly);

        assignSpanDepths(spans);
        QCOMPARE(int(spans.size()), 4);
        QCOMPARE(spans.at(0).spanId, QStringLiteral("root"));
        QCOMPARE(spans.at(0).depth, 0);
        QCOMPARE(spans.at(1).spanId, QStringLiteral("c1"));
        QCOMPARE(spans.at(1).depth, 1);
        QCOMPARE(spans.at(2).spanId, QStringLiteral("gc"));
        QCOMPARE(spans.at(2).depth, 2);
        QCOMPARE(spans.at(3).spanId, QStringLiteral("c2"));
        QCOMPARE(spans.at(3).depth, 1);

        // Pure cycle A -> B -> A plus self-cycle C -> C must terminate and preserve all spans.
        QVector<TraceSpan> cyclic;
        TraceSpan a;
        a.spanId = QStringLiteral("A");
        a.parentSpanId = QStringLiteral("B");
        a.startTimeUs = 10;
        cyclic.append(a);

        TraceSpan b;
        b.spanId = QStringLiteral("B");
        b.parentSpanId = QStringLiteral("A");
        b.startTimeUs = 20;
        cyclic.append(b);

        TraceSpan c;
        c.spanId = QStringLiteral("C");
        c.parentSpanId = QStringLiteral("C");
        c.startTimeUs = 30;
        cyclic.append(c);

        assignSpanDepths(cyclic);
        QCOMPARE(int(cyclic.size()), 3);
        // C is a root (self-cycle broken), A/B visited via fallback DFS.
        QVERIFY(cyclic.at(0).depth == 0);
        QVERIFY(cyclic.at(1).depth == 0);
        QVERIFY(cyclic.at(2).depth == 1);
    }

    void jaegerParsers() {
        const QStringList svcs = parseJaegerServicesJson(R"({"data":["worker","api-gateway"]})");
        QCOMPARE(svcs, (QStringList{QStringLiteral("api-gateway"), QStringLiteral("worker")}));
        QVERIFY(parseJaegerServicesJson("bad").isEmpty());

        const QStringList ops = parseJaegerOperationsJson(
            R"({"data":["POST /pay",{"name":"GET /orders","spanKind":"server"}]})");
        QCOMPARE(ops, (QStringList{QStringLiteral("GET /orders"), QStringLiteral("POST /pay")}));

        const QByteArray tracesJson = R"({
            "data":[
                {
                    "traceID":"t1",
                    "processes":{
                        "p1":{"serviceName":"gateway","tags":[{"key":"env","value":"prod"}]},
                        "p2":{"serviceName":"billing","tags":[{"key":"pod","value":"b-1"}]}
                    },
                    "spans":[
                        {
                            "traceID":"t1","spanID":"s2","operationName":"charge",
                            "references":[{"refType":"CHILD_OF","traceID":"t1","spanID":"s1"}],
                            "startTime":1700000000005000,"duration":12000,"processID":"p2",
                            "tags":[{"key":"http.status_code","type":"int64","value":502}],
                            "logs":[{"timestamp":1700000000006000,"fields":[{"key":"event","value":"error"},{"key":"message","value":"upstream failed"}]}]
                        },
                        {
                            "traceID":"t1","spanID":"s1","operationName":"GET /checkout",
                            "references":[],
                            "startTime":1700000000000000,"duration":25000,"processID":"p1",
                            "tags":[{"key":"otel.status_code","value":"OK"}]
                        },
                        {
                            "traceID":"t1","spanID":"s3","operationName":"cache.get",
                            "references":[{"refType":"CHILD_OF","traceID":"t1","spanID":"s1"}],
                            "startTime":1700000000002000,"duration":2000,"processID":"p1",
                            "tags":[{"key":"error","type":"bool","value":true}]
                        },
                        {
                            "traceID":"t1","spanID":"s4","operationName":"notify",
                            "references":[{"refType":"CHILD_OF","traceID":"t1","spanID":"s1"}],
                            "startTime":1700000000018000,"duration":3000,"processID":"p2",
                            "tags":[{"key":"otel.status_code","value":"ERROR"}]
                        }
                    ]
                }
            ]
        })";

        const TraceSearchResult res = parseJaegerTracesJson(tracesJson);
        QVERIFY(res.ok);
        QVERIFY(!res.truncated);
        QCOMPARE(int(res.traces.size()), 1);
        const TraceRecord &tr = res.traces.at(0);
        QCOMPARE(tr.traceId, QStringLiteral("t1"));
        QCOMPARE(tr.rootService, QStringLiteral("gateway"));
        QCOMPARE(tr.rootOperation, QStringLiteral("GET /checkout"));
        QCOMPARE(tr.spanCount, 4);
        QCOMPARE(tr.errorCount, 3);
        QCOMPARE(tr.durationUs, qint64(25000));
        // DFS order by startTimeUs: s1 (root), s3 (2ms), s2 (5ms), s4 (18ms)
        QCOMPARE(tr.spans.at(0).spanId, QStringLiteral("s1"));
        QCOMPARE(tr.spans.at(0).depth, 0);
        QVERIFY(!tr.spans.at(0).isError);
        QCOMPARE(tr.spans.at(1).spanId, QStringLiteral("s3"));
        QCOMPARE(tr.spans.at(1).depth, 1);
        QVERIFY(tr.spans.at(1).isError);
        QCOMPARE(tr.spans.at(2).spanId, QStringLiteral("s2"));
        QCOMPARE(tr.spans.at(2).depth, 1);
        QVERIFY(tr.spans.at(2).isError);
        QCOMPARE(int(tr.spans.at(2).logs.size()), 1);
        QCOMPARE(tr.spans.at(2).logs.at(0).name, QStringLiteral("error"));
        QCOMPARE(int(tr.spans.at(2).processTags.size()), 1);
        QCOMPARE(tr.spans.at(3).spanId, QStringLiteral("s4"));
        QVERIFY(tr.spans.at(3).isError);

        // Truncation bound
        const TraceSearchResult trunc = parseJaegerTracesJson(
            R"({"data":[{"traceID":"a","spans":[]},{"traceID":"b","spans":[]}]})", 1);
        QVERIFY(trunc.ok);
        QVERIFY(trunc.truncated);
        QCOMPARE(int(trunc.traces.size()), 1);
    }

    void tempoParsers() {
        QCOMPARE(parseTempoTagValuesJson(R"({"tagValues":["frontend","auth"]})"),
                 (QStringList{QStringLiteral("auth"), QStringLiteral("frontend")}));
        QCOMPARE(parseTempoTagValuesJson(R"({"values":["op-b","op-a"]})"),
                 (QStringList{QStringLiteral("op-a"), QStringLiteral("op-b")}));

        const QByteArray searchJson = R"({
            "traces":[
                {"traceID":"abc","rootServiceName":"api","rootTraceName":"GET /v1/users","startTimeUnixNano":"1700000001000000000","durationMs":42,"spanSets":[{"matched":5}]},
                {"traceID":"def","rootServiceName":"worker","rootTraceName":"sync","startTimeUnixNano":"1700000005000000000","durationMs":120}
            ]
        })";
        const TraceSearchResult sRes = parseTempoSearchJson(searchJson);
        QVERIFY(sRes.ok);
        QCOMPARE(int(sRes.traces.size()), 2);
        // Sorted newest first.
        QCOMPARE(sRes.traces.at(0).traceId, QStringLiteral("def"));
        QCOMPARE(sRes.traces.at(0).durationUs, qint64(120000));
        QCOMPARE(sRes.traces.at(1).traceId, QStringLiteral("abc"));
        QCOMPARE(sRes.traces.at(1).spanCount, 5);

        const QByteArray otlpJson = R"({
            "batches":[
                {
                    "resource":{"attributes":[{"key":"service.name","value":{"stringValue":"edge"}}]},
                    "scopeSpans":[{
                        "spans":[{
                            "traceId":"abc","spanId":"r1","parentSpanId":"","name":"HTTP GET",
                            "startTimeUnixNano":"1700000000000000000","endTimeUnixNano":"1700000000050000000",
                            "attributes":[{"key":"http.method","value":{"stringValue":"GET"}}],
                            "status":{"code":0}
                        }]
                    }]
                },
                {
                    "resource":{"attributes":[{"key":"service.name","value":{"stringValue":"db"}}]},
                    "scopeSpans":[{
                        "spans":[{
                            "traceId":"abc","spanId":"c1","parentSpanId":"r1","name":"SELECT orders",
                            "startTimeUnixNano":"1700000000010000000","endTimeUnixNano":"1700000000035000000",
                            "attributes":[{"key":"db.system","value":{"stringValue":"postgresql"}}],
                            "events":[{"timeUnixNano":"1700000000020000000","name":"timeout","attributes":[{"key":"retry","value":{"intValue":"2"}}]}],
                            "status":{"code":2}
                        }]
                    }]
                }
            ]
        })";
        const auto otlp = parseTempoOtlpTraceJson(otlpJson);
        QVERIFY(otlp.has_value());
        QCOMPARE(otlp->traceId, QStringLiteral("abc"));
        QCOMPARE(otlp->rootService, QStringLiteral("edge"));
        QCOMPARE(otlp->spanCount, 2);
        QCOMPARE(otlp->errorCount, 1);
        QCOMPARE(otlp->durationUs, qint64(50000));
        QCOMPARE(otlp->spans.at(0).depth, 0);
        QCOMPARE(otlp->spans.at(1).depth, 1);
        QCOMPARE(otlp->spans.at(1).serviceName, QStringLiteral("db"));
        QVERIFY(otlp->spans.at(1).isError);
        QCOMPARE(int(otlp->spans.at(1).logs.size()), 1);
        QCOMPARE(otlp->spans.at(1).logs.at(0).name, QStringLiteral("timeout"));

        // Standard OTLP resourceSpans key with string status code.
        const QByteArray rsJson = R"({
            "resourceSpans":[{
                "resource":{"attributes":[{"key":"service.name","value":{"stringValue":"svc"}}]},
                "scopeSpans":[{
                    "spans":[{
                        "traceId":"z1","spanId":"sp1","name":"op",
                        "startTimeUnixNano":"1700000000000000000","endTimeUnixNano":"1700000000005000000",
                        "status":{"code":"STATUS_CODE_ERROR"}
                    }]
                }]
            }]
        })";
        const auto rs = parseTempoOtlpTraceJson(rsJson);
        QVERIFY(rs.has_value());
        QCOMPARE(rs->errorCount, 1);
    }

    void loopbackJaegerHttpOps() {
        QByteArray lastAuth;
        MockHttpServer server([&](const QByteArray &, const QByteArray &target, const QByteArray &headers) {
            const int authIdx = headers.toLower().indexOf("authorization:");
            if (authIdx >= 0) {
                const int end = headers.indexOf('\r', authIdx);
                lastAuth = headers.mid(authIdx, end > authIdx ? end - authIdx : -1).trimmed();
            }
            if (target.startsWith("/api/services/") && target.endsWith("/operations")) {
                return qMakePair(200, QByteArrayLiteral(R"({"data":["GET /health","GET /orders"]})"));
            }
            if (target == "/api/services") {
                return qMakePair(200, QByteArrayLiteral(R"({"data":["orders","gateway"]})"));
            }
            if (target.startsWith("/api/traces/t99")) {
                return qMakePair(200, QByteArrayLiteral(
                    R"({"data":[{"traceID":"t99","processes":{"p1":{"serviceName":"orders"}},"spans":[{"traceID":"t99","spanID":"s1","operationName":"GET /orders","startTime":1000000,"duration":5000,"processID":"p1","tags":[]}]}]})"));
            }
            if (target.startsWith("/api/traces?")) {
                return qMakePair(200, QByteArrayLiteral(
                    R"({"data":[{"traceID":"t99","processes":{"p1":{"serviceName":"orders"}},"spans":[{"traceID":"t99","spanID":"s1","operationName":"GET /orders","startTime":1000000,"duration":5000,"processID":"p1","tags":[{"key":"error","value":true}]}]}]})"));
            }
            return qMakePair(404, QByteArrayLiteral("{}"));
        });
        QVERIFY(server.start());

        ConnectionProfile p;
        p.driver = DatabaseKind::Jaeger;
        p.host = QStringLiteral("127.0.0.1");
        p.port = int(server.port());
        p.tls = false;
        p.user = QStringLiteral("alice");
        p.password = QStringLiteral("s3cr3t");

        QString info, err;
        QVERIFY(testTracingConnection(p, &info, &err, 3000));
        QVERIFY(info.contains(QStringLiteral("2")));
        QVERIFY(lastAuth.contains("Basic "));

        const QStringList svcs = fetchTracingServices(p, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(svcs, (QStringList{QStringLiteral("gateway"), QStringLiteral("orders")}));

        const QStringList ops = fetchTracingOperations(p, QStringLiteral("orders"), &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(ops, (QStringList{QStringLiteral("GET /health"), QStringLiteral("GET /orders")}));

        TraceSearchFilter f;
        f.service = QStringLiteral("orders");
        f.errorsOnly = true;
        const TraceSearchResult sr = searchTraces(p, f);
        QVERIFY(sr.ok);
        QCOMPARE(int(sr.traces.size()), 1);
        QCOMPARE(sr.traces.at(0).traceId, QStringLiteral("t99"));

        const auto detail = fetchTraceById(p, QStringLiteral("t99"), &err);
        QVERIFY(detail.has_value());
        QCOMPARE(detail->spanCount, 1);

        // Pre-cancelled token short-circuits cleanly.
        Cancellation cancelled = cancellation();
        cancelled->store(true);
        QVERIFY(!testTracingConnection(p, &info, &err, 3000, cancelled));
    }

    void loopbackTempoHttpOps() {
        QByteArray lastAuth;
        MockHttpServer server([&](const QByteArray &, const QByteArray &target, const QByteArray &headers) {
            const int authIdx = headers.toLower().indexOf("authorization:");
            if (authIdx >= 0) {
                const int end = headers.indexOf('\r', authIdx);
                lastAuth = headers.mid(authIdx, end > authIdx ? end - authIdx : -1).trimmed();
            }
            if (target == "/ready") {
                return qMakePair(200, QByteArrayLiteral("ready"));
            }
            if (target == "/api/search/tag/service.name/values") {
                return qMakePair(200, QByteArrayLiteral(R"({"tagValues":["checkout","inventory"]})"));
            }
            if (target.startsWith("/api/search?")) {
                return qMakePair(200, QByteArrayLiteral(
                    R"({"traces":[{"traceID":"tempo-1","rootServiceName":"checkout","rootTraceName":"POST /buy","startTimeUnixNano":"1700000000000000000","durationMs":33}]})"));
            }
            if (target == "/api/traces/tempo-1") {
                return qMakePair(200, QByteArrayLiteral(
                    R"({"batches":[{"resource":{"attributes":[{"key":"service.name","value":{"stringValue":"checkout"}}]},"scopeSpans":[{"spans":[{"traceId":"tempo-1","spanId":"s1","name":"POST /buy","startTimeUnixNano":"1700000000000000000","endTimeUnixNano":"1700000000033000000","status":{"code":1}}]}]}]})"));
            }
            return qMakePair(404, QByteArrayLiteral("{}"));
        });
        QVERIFY(server.start());

        ConnectionProfile p;
        p.driver = DatabaseKind::GrafanaTempo;
        p.host = QStringLiteral("127.0.0.1");
        p.port = int(server.port());
        p.tls = false;
        p.password = QStringLiteral("tok_12345");

        QString info, err;
        QVERIFY(testTracingConnection(p, &info, &err, 3000));
        QVERIFY(lastAuth.contains("Bearer tok_12345"));

        const QStringList svcs = fetchTracingServices(p, &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(svcs, (QStringList{QStringLiteral("checkout"), QStringLiteral("inventory")}));

        TraceSearchFilter f;
        f.service = QStringLiteral("checkout");
        const TraceSearchResult sr = searchTraces(p, f);
        QVERIFY(sr.ok);
        QCOMPARE(int(sr.traces.size()), 1);
        QCOMPARE(sr.traces.at(0).traceId, QStringLiteral("tempo-1"));

        const auto detail = fetchTraceById(p, QStringLiteral("tempo-1"), &err);
        QVERIFY(detail.has_value());
        QCOMPARE(detail->rootService, QStringLiteral("checkout"));
        QCOMPARE(detail->durationUs, qint64(33000));
    }

    void workbenchPaneAndWaterfallSmokeTest() {
        setCurrentThemeId(QStringLiteral("light"));

        for (DatabaseKind kind : {DatabaseKind::Jaeger, DatabaseKind::GrafanaTempo}) {
            ConnectionProfile p;
            p.driver = kind;
            p.host = QStringLiteral("127.0.0.1");
            p.port = (kind == DatabaseKind::Jaeger) ? 16686 : 3200;
            p.tls = false;

            TracingWorkbenchPane pane(p);
            pane.resize(1024, 640);
            QVERIFY(pane.serviceSelect() != nullptr);
            QVERIFY(pane.operationSelect() != nullptr);
            QVERIFY(pane.traceTable() != nullptr);
            QVERIFY(pane.waterfallWidget() != nullptr);
            QVERIFY(pane.detailTabs() != nullptr);
            QCOMPARE(pane.detailTabs()->count(), 3);

            TraceRecord trace;
            trace.traceId = QStringLiteral("demo-trace");
            trace.startTimeUs = 1000000;
            trace.durationUs = 40000;
            trace.spanCount = 2;
            trace.errorCount = 1;

            TraceSpan root;
            root.traceId = trace.traceId;
            root.spanId = QStringLiteral("s1");
            root.serviceName = QStringLiteral("gateway");
            root.operationName = QStringLiteral("GET /api/orders");
            root.startTimeUs = 1000000;
            root.durationUs = 40000;
            root.depth = 0;
            trace.spans.append(root);

            TraceSpan child;
            child.traceId = trace.traceId;
            child.spanId = QStringLiteral("s2");
            child.parentSpanId = QStringLiteral("s1");
            child.serviceName = QStringLiteral("orders-db");
            child.operationName = QStringLiteral("SELECT orders");
            child.startTimeUs = 1005000;
            child.durationUs = 25000;
            child.depth = 1;
            child.isError = true;
            trace.spans.append(child);

            SpanWaterfallWidget *wf = pane.waterfallWidget();
            wf->resize(680, 220);
            wf->setTrace(trace);

            QSignalSpy spy(wf, &SpanWaterfallWidget::spanSelected);
            // Click row index 1 (below 28px header + 26px row 0).
            QTest::mouseClick(wf, Qt::LeftButton, Qt::NoModifier, QPoint(120, 28 + 26 + 12));
            QCOMPARE(spy.count(), 1);
            QCOMPARE(spy.at(0).at(0).toInt(), 1);

            const QPixmap pxLight = wf->grab();
            QVERIFY(!pxLight.isNull());

            setCurrentThemeId(QStringLiteral("dark"));
            const QPixmap pxDark = wf->grab();
            QVERIFY(!pxDark.isNull());
            setCurrentThemeId(QStringLiteral("light"));
        }
    }
};

QTEST_MAIN(TracingWorkbenchTest)
#include "tracing_workbench_test.moc"
