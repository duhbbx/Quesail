// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/workflow_scheduler_pane.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/workflow_scheduler.hpp"

#include <QApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHostAddress>
#include <QLabel>
#include <QMap>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QTableWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QtTest>

#include <atomic>
#include <functional>
#include <future>
#include <thread>

using namespace quesail;
using namespace quesail::ui;

namespace {

struct RecordedRequest {
    QByteArray method;
    QByteArray target;
    QMap<QByteArray, QByteArray> headers; // lowercased keys
    QByteArray body;
};

struct MockResponse {
    int statusCode = 200;
    QByteArray contentType = QByteArrayLiteral("application/json");
    QByteArray body;
};

class LoopbackHttpServer {
public:
    using Handler = std::function<MockResponse(const RecordedRequest &)>;

    explicit LoopbackHttpServer(Handler handler) : handler_(std::move(handler)) {}
    ~LoopbackHttpServer() { stop(); }

    bool start() {
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();
        thread_ = std::thread([this, &portPromise]() {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            const int boundPort = int(server.serverPort());
            portPromise.set_value(boundPort);

            while (!stopFlag_.load()) {
                if (!server.waitForNewConnection(30)) {
                    continue;
                }
                while (QTcpSocket *sock = server.nextPendingConnection()) {
                    handleConnection(sock);
                }
            }
            server.close();
        });
        port_ = portFuture.get();
        return port_ > 0;
    }

    void stop() {
        stopFlag_.store(true);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    int port() const { return port_; }

    QVector<RecordedRequest> recorded() const {
        QMutexLocker locker(&mutex_);
        return requests_;
    }

private:
    void handleConnection(QTcpSocket *sock) {
        QByteArray buffer;
        QElapsedTimer timer;
        timer.start();

        int headerEnd = -1;
        int contentLength = 0;
        while (timer.elapsed() < 3000) {
            if (sock->bytesAvailable() == 0 && !sock->waitForReadyRead(50)) {
                if (sock->state() != QAbstractSocket::ConnectedState) {
                    break;
                }
                continue;
            }
            buffer.append(sock->readAll());
            if (headerEnd < 0) {
                headerEnd = buffer.indexOf(QByteArrayLiteral("\r\n\r\n"));
                if (headerEnd >= 0) {
                    const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
                    for (int i = 1; i < int(lines.size()); ++i) {
                        const QByteArray line = lines.at(i).trimmed();
                        const int colon = line.indexOf(':');
                        if (colon > 0 && line.left(colon).trimmed().toLower() == QByteArrayLiteral("content-length")) {
                            contentLength = line.mid(colon + 1).trimmed().toInt();
                        }
                    }
                }
            }
            if (headerEnd >= 0 && int(buffer.size()) >= headerEnd + 4 + contentLength) {
                break;
            }
        }

        MockResponse resp;
        if (headerEnd >= 0) {
            RecordedRequest rec;
            const QList<QByteArray> lines = buffer.left(headerEnd).split('\n');
            if (!lines.isEmpty()) {
                const QList<QByteArray> reqParts = lines.at(0).trimmed().split(' ');
                if (reqParts.size() >= 2) {
                    rec.method = reqParts.at(0).trimmed();
                    rec.target = reqParts.at(1).trimmed();
                }
            }
            for (int i = 1; i < int(lines.size()); ++i) {
                const QByteArray line = lines.at(i).trimmed();
                const int colon = line.indexOf(':');
                if (colon > 0) {
                    rec.headers.insert(line.left(colon).trimmed().toLower(),
                                       line.mid(colon + 1).trimmed());
                }
            }
            rec.body = buffer.mid(headerEnd + 4, contentLength);
            {
                QMutexLocker locker(&mutex_);
                requests_.append(rec);
            }
            resp = handler_(rec);
        } else {
            resp.statusCode = 400;
            resp.body = QByteArrayLiteral("{\"error\":\"bad request\"}");
        }

        const QByteArray statusText = resp.statusCode == 200 ? QByteArrayLiteral("OK")
                                      : resp.statusCode == 201 ? QByteArrayLiteral("Created")
                                      : resp.statusCode == 404 ? QByteArrayLiteral("Not Found")
                                                               : QByteArrayLiteral("Error");
        QByteArray wire = QByteArrayLiteral("HTTP/1.1 ") + QByteArray::number(resp.statusCode) +
                          QByteArrayLiteral(" ") + statusText + QByteArrayLiteral("\r\n") +
                          QByteArrayLiteral("Content-Type: ") + resp.contentType + QByteArrayLiteral("\r\n") +
                          QByteArrayLiteral("Content-Length: ") + QByteArray::number(int(resp.body.size())) +
                          QByteArrayLiteral("\r\nConnection: close\r\n\r\n") + resp.body;
        sock->write(wire);
        sock->flush();
        sock->waitForBytesWritten(1000);
        sock->disconnectFromHost();
        sock->deleteLater();
    }

    Handler handler_;
    std::atomic<bool> stopFlag_{false};
    std::thread thread_;
    int port_ = 0;
    mutable QMutex mutex_;
    QVector<RecordedRequest> requests_;
};

} // namespace

class WorkflowSchedulerTest final : public QObject {
    Q_OBJECT

private slots:
    void baseUrlBuilder() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Airflow;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 8080;
        p.tls = false;
        QCOMPARE(buildWorkflowBaseUrl(p), QStringLiteral("http://127.0.0.1:8080"));

        p.tls = true;
        p.port = 0;
        QCOMPARE(buildWorkflowBaseUrl(p), QStringLiteral("https://127.0.0.1:8080"));

        p.driver = DatabaseKind::DolphinScheduler;
        p.host = QStringLiteral("https://ds.internal:12345/dolphinscheduler/");
        QCOMPARE(buildWorkflowBaseUrl(p), QStringLiteral("https://ds.internal:12345/dolphinscheduler"));

        p.driver = DatabaseKind::Temporal;
        p.host = QStringLiteral("::1");
        p.port = 7233;
        p.tls = false;
        QCOMPARE(buildWorkflowBaseUrl(p), QStringLiteral("http://[::1]:7233"));

        p.host = QStringLiteral("10.0.0.5:8088");
        p.port = 7233;
        QCOMPARE(buildWorkflowBaseUrl(p), QStringLiteral("http://10.0.0.5:8088"));

        p.host.clear();
        QVERIFY(buildWorkflowBaseUrl(p).isEmpty());
    }

    void airflowParsers() {
        QString err;
        const auto dags = parseAirflowDagsJson(
            R"({"dags":[
                {"dag_id":"etl_orders","is_paused":false,"owners":["data","ops"],"description":"Daily ETL","schedule_interval":{"__type":"CronExpression","value":"0 2 * * *"}},
                {"dag_id":"hourly_sync","is_paused":true,"owners":["bi"],"schedule_interval":{"__type":"TimeDelta","seconds":3600}}
            ]})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(dags.size()), 2);
        QCOMPARE(dags.at(0).id, QStringLiteral("etl_orders"));
        QVERIFY(!dags.at(0).paused);
        QCOMPARE(dags.at(0).schedule, QStringLiteral("0 2 * * *"));
        QCOMPARE(dags.at(0).owners, QStringLiteral("data, ops"));
        QVERIFY(dags.at(1).paused);
        QCOMPARE(dags.at(1).schedule, QStringLiteral("3600s"));

        const auto runs = parseAirflowRunsJson(
            R"({"dag_runs":[{"dag_run_id":"manual__2026","dag_id":"etl_orders","state":"success","start_date":"2026-01-01T00:00:00Z","end_date":"2026-01-01T00:05:00Z","run_type":"manual"}]})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(runs.size()), 1);
        QCOMPARE(runs.at(0).runId, QStringLiteral("manual__2026"));
        QCOMPARE(runs.at(0).state, QStringLiteral("success"));
        QCOMPARE(runs.at(0).triggerType, QStringLiteral("manual"));

        const auto tasks = parseAirflowTasksJson(
            R"({"task_instances":[{"task_id":"extract","state":"success","try_number":2,"duration":12.75,"hostname":"worker-01","start_date":"2026-01-01T00:00:01Z"}]})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tasks.size()), 1);
        QCOMPARE(tasks.at(0).taskId, QStringLiteral("extract"));
        QCOMPARE(tasks.at(0).tryNumber, 2);
        QCOMPARE(tasks.at(0).durationSec, 12.75);
        QCOMPARE(tasks.at(0).hostName, QStringLiteral("worker-01"));

        QCOMPARE(parseAirflowLogResponse(QByteArrayLiteral("plain log line\nline 2"), &err),
                 QStringLiteral("plain log line\nline 2"));
        QVERIFY(err.isEmpty());
        QCOMPARE(parseAirflowLogResponse(QByteArrayLiteral("{\"content\":\"hello airflow\"}"), &err),
                 QStringLiteral("hello airflow"));
        QVERIFY(err.isEmpty());
        QVERIFY(parseAirflowLogResponse(QByteArrayLiteral("{\"content\":[[\"h1\",\"ok\"],[\"h1\",\"done\"]]}"), &err)
                    .contains(QStringLiteral("[h1] done")));
        QString logErr;
        QVERIFY(parseAirflowLogResponse(QByteArrayLiteral("{\"title\":\"Not Found\",\"detail\":\"missing log\"}"), &logErr).isEmpty());
        QCOMPARE(logErr, QStringLiteral("missing log"));
    }

    void dolphinSchedulerParsers() {
        QString err;
        const auto projects = parseDolphinProjectsJson(
            R"({"code":0,"msg":"success","data":{"totalList":[{"code":1234567890123,"name":"analytics"}]}})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(projects.size()), 1);
        QCOMPARE(projects.at(0), QStringLiteral("analytics (1234567890123)"));

        const auto defs = parseDolphinDefinitionsJson(
            R"({"code":0,"data":{"totalList":[{"code":9876543210001,"name":"daily_mart","releaseState":"OFFLINE","userName":"alice","description":"Mart build","projectCode":1234567890123}]}})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(defs.size()), 1);
        QCOMPARE(defs.at(0).id, QStringLiteral("9876543210001"));
        QVERIFY(defs.at(0).paused);
        QCOMPARE(defs.at(0).owners, QStringLiteral("alice"));

        const auto runs = parseDolphinInstancesJson(
            R"({"code":0,"data":{"totalList":[{"id":1001,"processDefinitionCode":9876543210001,"state":"SUCCESS","startTime":"2026-01-01 01:00:00","endTime":"2026-01-01 01:03:00","commandType":"SCHEDULER"}]}})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(runs.size()), 1);
        QCOMPARE(runs.at(0).runId, QStringLiteral("1001"));
        QCOMPARE(runs.at(0).state, QStringLiteral("SUCCESS"));

        const auto tasks = parseDolphinTaskInstancesJson(
            R"({"code":0,"data":{"totalList":[{"id":501,"name":"load_dim","state":"FAILURE","retryTimes":2,"duration":"1m 5s","host":"10.0.0.9:1234","startTime":"2026-01-01 01:00:10"}]}})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(tasks.size()), 1);
        QCOMPARE(tasks.at(0).taskId, QStringLiteral("501"));
        QCOMPARE(tasks.at(0).tryNumber, 3);
        QCOMPARE(tasks.at(0).durationSec, 65.0);

        QCOMPARE(parseDolphinLogJson(R"({"code":0,"data":{"lineNum":2,"message":"lineA\nlineB"}})", &err),
                 QStringLiteral("lineA\nlineB"));
        QCOMPARE(parseDolphinLogJson(R"({"code":0,"data":"raw string log"})", &err),
                 QStringLiteral("raw string log"));

        QString apiErr;
        QVERIFY(parseDolphinDefinitionsJson(R"({"code":50001,"msg":"project missing","data":null})", &apiErr).isEmpty());
        QCOMPARE(apiErr, QStringLiteral("project missing"));
    }

    void temporalParsers() {
        QString err;
        const auto namespaces = parseTemporalNamespacesJson(
            R"({"namespaces":[{"namespaceInfo":{"name":"default"}},{"name":"payments"}]})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(namespaces, QStringList({QStringLiteral("default"), QStringLiteral("payments")}));

        const auto runs = parseTemporalWorkflowsJson(
            R"({"executions":[{"execution":{"workflowId":"order-42","runId":"run-xyz"},"type":{"name":"OrderWorkflow"},"status":"WORKFLOW_EXECUTION_STATUS_RUNNING","startTime":"2026-01-01T00:00:00Z","closeTime":""}]})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(runs.size()), 1);
        QCOMPARE(runs.at(0).workflowId, QStringLiteral("order-42"));
        QCOMPARE(runs.at(0).runId, QStringLiteral("run-xyz"));
        QCOMPARE(runs.at(0).state, QStringLiteral("RUNNING"));
        QCOMPARE(runs.at(0).triggerType, QStringLiteral("OrderWorkflow"));

        const auto events = parseTemporalHistoryJson(
            R"({"history":{"events":[{"eventId":"1","eventTime":"2026-01-01T00:00:00Z","eventType":"EVENT_TYPE_WORKFLOW_EXECUTION_STARTED","workflowExecutionStartedEventAttributes":{"attempt":2,"identity":"worker-a"}}]}})",
            &err);
        QVERIFY(err.isEmpty());
        QCOMPARE(int(events.size()), 1);
        QVERIFY(events.at(0).taskId.contains(QStringLiteral("WORKFLOW_EXECUTION_STARTED")));
        QCOMPARE(events.at(0).state, QStringLiteral("STARTED"));
        QCOMPARE(events.at(0).tryNumber, 2);
        QCOMPARE(events.at(0).hostName, QStringLiteral("worker-a"));
    }

    void airflowLoopbackHttp() {
        LoopbackHttpServer server([](const RecordedRequest &req) {
            MockResponse resp;
            if (req.target.startsWith("/api/v1/health")) {
                resp.body = R"({"metadatabase":{"status":"healthy"},"scheduler":{"status":"healthy"}})";
            } else if (req.method == "GET" && req.target.startsWith("/api/v1/dags?")) {
                resp.body = R"({"dags":[{"dag_id":"dag_a","is_paused":false,"owners":["data"],"description":"demo","schedule_interval":"@daily"}]})";
            } else if (req.method == "GET" && req.target.contains("/dagRuns?")) {
                resp.body = R"({"dag_runs":[{"dag_run_id":"run_1","dag_id":"dag_a","state":"success","start_date":"2026-01-01T00:00:00Z","end_date":"2026-01-01T00:01:00Z","run_type":"manual"}]})";
            } else if (req.method == "GET" && req.target.contains("/taskInstances?")) {
                resp.body = R"({"task_instances":[{"task_id":"task_1","state":"success","try_number":1,"duration":3.5,"hostname":"w1","start_date":"2026-01-01T00:00:01Z"}]})";
            } else if (req.method == "GET" && req.target.contains("/logs/1")) {
                resp.contentType = QByteArrayLiteral("text/plain");
                resp.body = QByteArrayLiteral("airflow task log ok");
            } else if (req.method == "POST" && req.target == "/api/v1/dags/dag_a/dagRuns") {
                resp.body = R"({"dag_run_id":"manual__new","state":"queued"})";
            } else if (req.method == "PATCH" && req.target == "/api/v1/dags/dag_a") {
                resp.body = R"({"dag_id":"dag_a","is_paused":true})";
            } else {
                resp.statusCode = 404;
                resp.body = R"({"detail":"not found"})";
            }
            return resp;
        });
        QVERIFY(server.start());

        ConnectionProfile p;
        p.driver = DatabaseKind::Airflow;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.user = QStringLiteral("admin");
        p.password = QStringLiteral("secret");

        QString info, err;
        QVERIFY(testWorkflowSchedulerConnection(p, &info, &err));
        QVERIFY(info.contains(QStringLiteral("healthy")));
        QCOMPARE(listWorkflowScopes(p, &err), QStringList{QStringLiteral("default")});
        const auto defs = listWorkflowDefinitions(p, QStringLiteral("default"), &err);
        QCOMPARE(int(defs.size()), 1);
        const auto runs = listWorkflowRuns(p, QStringLiteral("dag_a"), {}, &err);
        QCOMPARE(int(runs.size()), 1);
        const auto tasks = listWorkflowTasks(p, QStringLiteral("dag_a"), QStringLiteral("run_1"), {}, &err);
        QCOMPARE(int(tasks.size()), 1);
        QCOMPARE(fetchWorkflowTaskLog(p, QStringLiteral("dag_a"), QStringLiteral("run_1"), QStringLiteral("task_1"), 1, {}, &err),
                 QStringLiteral("airflow task log ok"));
        QVERIFY(triggerWorkflowRun(p, QStringLiteral("dag_a")).ok);
        QVERIFY(setWorkflowPaused(p, QStringLiteral("dag_a"), true).ok);

        const auto recorded = server.recorded();
        QVERIFY(!recorded.isEmpty());
        const QByteArray expectedAuth = QByteArrayLiteral("Basic ") + QByteArrayLiteral("admin:secret").toBase64();
        QCOMPARE(recorded.first().headers.value(QByteArrayLiteral("authorization")), expectedAuth);
        bool sawPatchPaused = false;
        for (int i = 0; i < int(recorded.size()); ++i) {
            if (recorded.at(i).method == "PATCH" && recorded.at(i).body.contains("\"is_paused\":true")) {
                sawPatchPaused = true;
            }
        }
        QVERIFY(sawPatchPaused);

        p.readOnly = true;
        QVERIFY(!triggerWorkflowRun(p, QStringLiteral("dag_a")).ok);
        QVERIFY(!setWorkflowPaused(p, QStringLiteral("dag_a"), false).ok);
    }

    void dolphinSchedulerLoopbackHttp() {
        LoopbackHttpServer server([](const RecordedRequest &req) {
            MockResponse resp;
            if (req.headers.value(QByteArrayLiteral("token")) != QByteArrayLiteral("ds-tok")) {
                resp.statusCode = 401;
                resp.body = R"({"code":401,"msg":"unauthorized"})";
                return resp;
            }
            if (req.method == "GET" && req.target.startsWith("/dolphinscheduler/projects?")) {
                resp.body = R"({"code":0,"data":{"totalList":[{"code":111222333,"name":"dw"}]}})";
            } else if (req.method == "GET" && req.target.contains("/process-definition?")) {
                resp.body = R"({"code":0,"data":{"totalList":[{"code":999,"name":"job_a","releaseState":"ONLINE","userName":"bob"}]}})";
            } else if (req.method == "GET" && req.target.contains("/process-instances?")) {
                resp.body = R"({"code":0,"data":{"totalList":[{"id":42,"processDefinitionCode":999,"state":"SUCCESS","startTime":"2026-01-01 00:00:00"}]}})";
            } else if (req.method == "GET" && req.target.contains("/task-instances?")) {
                resp.body = R"({"code":0,"data":{"totalList":[{"id":77,"name":"t1","state":"SUCCESS","retryTimes":0,"duration":"5s","host":"n1"}]}})";
            } else if (req.method == "GET" && req.target.startsWith("/dolphinscheduler/log/detail?")) {
                resp.body = R"({"code":0,"data":{"lineNum":1,"message":"dolphin log ok"}})";
            } else if (req.method == "POST" && req.target.contains("/executors/start-process-instance")) {
                resp.body = R"({"code":0,"msg":"success","data":true})";
            } else if (req.method == "POST" && req.target.contains("/process-definition/999/release")) {
                resp.body = R"({"code":0,"msg":"success","data":true})";
            } else {
                resp.statusCode = 404;
                resp.body = R"({"code":404,"msg":"not found"})";
            }
            return resp;
        });
        QVERIFY(server.start());

        ConnectionProfile p;
        p.driver = DatabaseKind::DolphinScheduler;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.password = QStringLiteral("ds-tok");

        QString info, err;
        QVERIFY(testWorkflowSchedulerConnection(p, &info, &err));
        const auto scopes = listWorkflowScopes(p, &err);
        QCOMPARE(int(scopes.size()), 1);
        const auto defs = listWorkflowDefinitions(p, scopes.first(), &err);
        QCOMPARE(int(defs.size()), 1);
        QCOMPARE(defs.at(0).id, QStringLiteral("999"));
        const auto runs = listWorkflowRuns(p, QStringLiteral("999"), scopes.first(), &err);
        QCOMPARE(int(runs.size()), 1);
        const auto tasks = listWorkflowTasks(p, QStringLiteral("999"), QStringLiteral("42"), scopes.first(), &err);
        QCOMPARE(int(tasks.size()), 1);
        QCOMPARE(fetchWorkflowTaskLog(p, QStringLiteral("999"), QStringLiteral("42"), QStringLiteral("77"), 1, scopes.first(), &err),
                 QStringLiteral("dolphin log ok"));
        QVERIFY(triggerWorkflowRun(p, QStringLiteral("999"), scopes.first()).ok);
        QVERIFY(setWorkflowPaused(p, QStringLiteral("999"), true, scopes.first()).ok);
    }

    void temporalLoopbackHttp() {
        LoopbackHttpServer server([](const RecordedRequest &req) {
            MockResponse resp;
            if (req.headers.value(QByteArrayLiteral("authorization")) != QByteArrayLiteral("Bearer temp-jwt")) {
                resp.statusCode = 401;
                resp.body = R"({"message":"unauthorized"})";
                return resp;
            }
            if (req.target.startsWith("/api/v1/namespaces?")) {
                resp.body = R"({"namespaces":[{"namespaceInfo":{"name":"default"}}]})";
            } else if (req.target == "/api/v1/namespaces") {
                resp.body = R"({"namespaces":[{"namespaceInfo":{"name":"default"}}]})";
            } else if (req.target.startsWith("/api/v1/namespaces/default/workflows?")) {
                resp.body = R"({"executions":[{"execution":{"workflowId":"wf-pay","runId":"r-1"},"type":{"name":"PayWorkflow"},"status":"WORKFLOW_EXECUTION_STATUS_COMPLETED","startTime":"2026-01-01T00:00:00Z","closeTime":"2026-01-01T00:00:05Z"}]})";
            } else if (req.target.startsWith("/api/v1/namespaces/default/workflows/wf-pay/history")) {
                resp.body = R"({"history":{"events":[{"eventId":"1","eventTime":"2026-01-01T00:00:00Z","eventType":"EVENT_TYPE_WORKFLOW_EXECUTION_COMPLETED","workflowExecutionCompletedEventAttributes":{"identity":"worker-t1"}}]}})";
            } else {
                resp.statusCode = 404;
                resp.body = R"({"message":"not found"})";
            }
            return resp;
        });
        QVERIFY(server.start());

        ConnectionProfile p;
        p.driver = DatabaseKind::Temporal;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;
        p.password = QStringLiteral("temp-jwt");

        QString info, err;
        QVERIFY(testWorkflowSchedulerConnection(p, &info, &err));
        const auto scopes = listWorkflowScopes(p, &err);
        QCOMPARE(scopes, QStringList{QStringLiteral("default")});
        const auto defs = listWorkflowDefinitions(p, QStringLiteral("default"), &err);
        QCOMPARE(int(defs.size()), 1);
        const auto runs = listWorkflowRuns(p, QStringLiteral("wf-pay"), QStringLiteral("default"), &err);
        QCOMPARE(int(runs.size()), 1);
        const auto tasks = listWorkflowTasks(p, QStringLiteral("wf-pay"), QStringLiteral("r-1"), QStringLiteral("default"), &err);
        QCOMPARE(int(tasks.size()), 1);
        const QString log = fetchWorkflowTaskLog(p, QStringLiteral("wf-pay"), QStringLiteral("r-1"), {}, 1, QStringLiteral("default"), &err);
        QVERIFY(log.contains(QStringLiteral("worker-t1")));
        QVERIFY(!triggerWorkflowRun(p, QStringLiteral("wf-pay")).ok);
        QVERIFY(!setWorkflowPaused(p, QStringLiteral("wf-pay"), true).ok);
    }

    void paneSmokeTest() {
        setCurrentThemeId(QStringLiteral("light"));
        for (DatabaseKind kind : {DatabaseKind::Airflow, DatabaseKind::DolphinScheduler, DatabaseKind::Temporal}) {
            ConnectionProfile p;
            p.driver = kind;
            p.host = QStringLiteral("127.0.0.1");
            p.port = 8080;
            p.tls = false;

            WorkflowSchedulerPane pane(p);
            pane.resize(960, 600);
            QVERIFY(pane.engineBadge() != nullptr);
            QVERIFY(pane.scopeSelect() != nullptr);
            QVERIFY(pane.searchInput() != nullptr);
            QVERIFY(pane.workflowsTable() != nullptr);
            QVERIFY(pane.runsTable() != nullptr);
            QVERIFY(pane.tasksTable() != nullptr);
            QVERIFY(pane.logsEdit() != nullptr);
            QVERIFY(pane.detailTabs() != nullptr);
            QCOMPARE(pane.detailTabs()->count(), 2);

            setCurrentThemeId(QStringLiteral("dark"));
            QApplication::processEvents();
            setCurrentThemeId(QStringLiteral("light"));
            QApplication::processEvents();
        }
    }
};

QTEST_MAIN(WorkflowSchedulerTest)
#include "workflow_scheduler_test.moc"
