#include "quesail/compare_runtime.hpp"
#include "quesail/worker_protocol.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QtEndian>
#include <QtTest>

#include <sqlite3.h>
#include <memory>

#ifndef Q_OS_WIN
#include <sys/stat.h>
#endif

using namespace quesail;

namespace {

QByteArray makeFrameFromObj(const QJsonObject &obj) {
    return encodeWorkerRpcFrame(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

QJsonObject readOneRpcResponse(QLocalSocket &socket, QByteArray &rxBuf, int timeoutMs = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < timeoutMs) {
        rxBuf += socket.readAll();
        QByteArray payload;
        QString err;
        const WorkerFrameDecodeStatus st = tryDecodeWorkerRpcFrame(rxBuf, payload, &err);
        if (st == WorkerFrameDecodeStatus::Ok)
            return QJsonDocument::fromJson(payload).object();
        if (st == WorkerFrameDecodeStatus::Invalid)
            return QJsonObject{{QStringLiteral("_decodeError"), err}};

        if (socket.state() != QLocalSocket::ConnectedState && socket.bytesAvailable() == 0)
            break;

        QEventLoop loop;
        QObject::connect(&socket, &QLocalSocket::readyRead, &loop, &QEventLoop::quit);
        QObject::connect(&socket, &QLocalSocket::disconnected, &loop, &QEventLoop::quit);
        QTimer::singleShot(qMax(10, timeoutMs - static_cast<int>(timer.elapsed())), &loop, &QEventLoop::quit);
        if (socket.bytesAvailable() == 0 && socket.state() == QLocalSocket::ConnectedState)
            loop.exec();
    }
    return {};
}

QJsonObject sendRpcOverSocket(QLocalSocket &socket, const QJsonObject &req, int timeoutMs = 10000) {
    const QByteArray frame = makeFrameFromObj(req);
    if (frame.isEmpty())
        return {};
    if (socket.write(frame) != frame.size() || !socket.flush())
        return {};

    QByteArray rxBuf;
    return readOneRpcResponse(socket, rxBuf, timeoutMs);
}

bool createSampleSqliteDb(const QString &dbPath) {
    sqlite3 *raw = nullptr;
    if (sqlite3_open(dbPath.toUtf8().constData(), &raw) != SQLITE_OK) {
        if (raw)
            sqlite3_close(raw);
        return false;
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, &sqlite3_close);
    const char *ddl =
        "CREATE TABLE users (id INTEGER PRIMARY KEY, email TEXT NOT NULL, role TEXT);"
        "INSERT INTO users (id, email, role) VALUES (1, 'alice@example.com', 'admin');"
        "INSERT INTO users (id, email, role) VALUES (2, 'bob@example.com', 'viewer');";
    return sqlite3_exec(db.get(), ddl, nullptr, nullptr, nullptr) == SQLITE_OK;
}

bool createWorkbenchSqliteDb(const QString &dbPath) {
    if (!createSampleSqliteDb(dbPath))
        return false;
    sqlite3 *raw = nullptr;
    if (sqlite3_open(dbPath.toUtf8().constData(), &raw) != SQLITE_OK) {
        if (raw)
            sqlite3_close(raw);
        return false;
    }
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db(raw, &sqlite3_close);
    const char *viewDdl =
        "CREATE VIEW active_users AS SELECT id, email FROM users WHERE role IS NOT NULL;";
    return sqlite3_exec(db.get(), viewDdl, nullptr, nullptr, nullptr) == SQLITE_OK;
}

QJsonObject sqliteProfileJson(const QString &dbPath, bool readOnly = true) {
    return QJsonObject{
        {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
        {QStringLiteral("driver"), QStringLiteral("sqlite")},
        {QStringLiteral("database"), dbPath},
        {QStringLiteral("environment"), QStringLiteral("dev")},
        {QStringLiteral("readOnly"), readOnly},
        {QStringLiteral("password"), QStringLiteral("super-secret-pass-123")},
    };
}

} // namespace

class WorkerProtocolTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { quesail::installCompareRuntimeHooks(); }
    void encodesAndDecodesFramesAndRejectsOversized() {
        const QByteArray payload = R"({"jsonrpc":"2.0","id":"1","method":"worker.ping","params":{}})";
        QString err;
        const QByteArray frame = encodeWorkerRpcFrame(payload, &err);
        QVERIFY2(!frame.isEmpty(), qPrintable(err));
        QCOMPARE(frame.size(), 4 + payload.size());

        // Split into partial chunks and append a second frame to test pipelining.
        const QByteArray payload2 = R"({"jsonrpc":"2.0","id":"2","result":{"status":"ok"}})";
        const QByteArray frame2 = encodeWorkerRpcFrame(payload2);
        QByteArray stream = frame + frame2;

        QByteArray partial = stream.left(3);
        QByteArray decoded;
        QCOMPARE(tryDecodeWorkerRpcFrame(partial, decoded, &err), WorkerFrameDecodeStatus::Incomplete);

        partial.append(stream.mid(3, 12));
        QCOMPARE(tryDecodeWorkerRpcFrame(partial, decoded, &err), WorkerFrameDecodeStatus::Incomplete);

        partial.append(stream.mid(15));
        QCOMPARE(tryDecodeWorkerRpcFrame(partial, decoded, &err), WorkerFrameDecodeStatus::Ok);
        QCOMPARE(decoded, payload);

        QCOMPARE(tryDecodeWorkerRpcFrame(partial, decoded, &err), WorkerFrameDecodeStatus::Ok);
        QCOMPARE(decoded, payload2);
        QVERIFY(partial.isEmpty());

        // Reject payload > 16 MiB on encode.
        const QByteArray tooLarge(static_cast<int>(kMaxWorkerRpcFrameBytes) + 1, 'a');
        QVERIFY(encodeWorkerRpcFrame(tooLarge, &err).isEmpty());
        QVERIFY(!err.isEmpty());

        // Reject oversized frame header (> 16 MiB) on decode.
        QByteArray oversizedHeader(8, '\0');
        qToBigEndian<quint32>(kMaxWorkerRpcFrameBytes + 1u,
                              reinterpret_cast<uchar *>(oversizedHeader.data()));
        QCOMPARE(tryDecodeWorkerRpcFrame(oversizedHeader, decoded, &err), WorkerFrameDecodeStatus::Invalid);

        // Reject too-small frame header (< 2 bytes) on decode.
        QByteArray tinyHeader(6, '\0');
        qToBigEndian<quint32>(1u, reinterpret_cast<uchar *>(tinyHeader.data()));
        QCOMPARE(tryDecodeWorkerRpcFrame(tinyHeader, decoded, &err), WorkerFrameDecodeStatus::Invalid);
    }

    void rejectsOversizedFrameOverUnixSocket() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        WorkerServerConfig cfg;
        cfg.socketPath = dir.filePath(QStringLiteral("w.sock"));
        cfg.fastWorkers = 2;
        cfg.queryWorkers = 4;

        WorkerRpcServer server(cfg);
        QString startErr;
        QVERIFY2(server.start(&startErr), qPrintable(startErr));
        QVERIFY(server.isListening());

#ifndef Q_OS_WIN
        struct stat st{};
        QCOMPARE(::stat(QFile::encodeName(cfg.socketPath).constData(), &st), 0);
        QCOMPARE(static_cast<int>(st.st_mode & 0777), 0600);
#endif

        QLocalSocket client;
        client.connectToServer(cfg.socketPath);
        QVERIFY(client.waitForConnected(3000));

        QByteArray badHeader(4, '\0');
        qToBigEndian<quint32>(kMaxWorkerRpcFrameBytes + 64u,
                              reinterpret_cast<uchar *>(badHeader.data()));
        client.write(badHeader);
        client.flush();

        QByteArray rxBuf;
        const QJsonObject resp = readOneRpcResponse(client, rxBuf, 3000);

        QCOMPARE(resp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(WorkerRpcErrorCode::ParseError));

        server.stop();
        QVERIFY(!server.isListening());
    }

    void unixSocketRoundTripAndCoreMethods() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("test.sqlite"));
        QVERIFY(createSampleSqliteDb(dbPath));

        WorkerServerConfig cfg;
        cfg.socketPath = dir.filePath(QStringLiteral("rpc.sock"));
        cfg.fastWorkers = 4;
        cfg.queryWorkers = 8;
        cfg.poolIdleSeconds = 60;

        WorkerRpcServer server(cfg);
        QString startErr;
        QVERIFY2(server.start(&startErr), qPrintable(startErr));

        QLocalSocket client;
        client.connectToServer(cfg.socketPath);
        QVERIFY(client.waitForConnected(3000));

        // 1. worker.ping
        const QJsonObject pingResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("p1")},
            {QStringLiteral("method"), QStringLiteral("worker.ping")},
            {QStringLiteral("params"), QJsonObject{}},
        });
        const QJsonObject pingRes = pingResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(pingRes.value(QStringLiteral("status")).toString(), QStringLiteral("ok"));
        QCOMPARE(pingRes.value(QStringLiteral("fastWorkers")).toInt(), 4);
        QCOMPARE(pingRes.value(QStringLiteral("queryWorkers")).toInt(), 8);

        // 2. worker.policy_check
        const QJsonObject policyResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("pol1")},
            {QStringLiteral("method"), QStringLiteral("worker.policy_check")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("postgresql")},
                {QStringLiteral("environment"), QStringLiteral("prod")},
                {QStringLiteral("sql"), QStringLiteral("DELETE FROM orders;")},
                {QStringLiteral("ruleSet"), QJsonObject{
                    {QStringLiteral("maxWriteStatementsPerRun"), 50},
                    {QStringLiteral("rules"), QJsonArray{}},
                }},
            }},
        });
        const QJsonObject policyRes = policyResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(policyRes.value(QStringLiteral("allowed")).toBool(), false);
        QCOMPARE(policyRes.value(QStringLiteral("effectiveAction")).toString(), QStringLiteral("block"));
        QVERIFY(!policyRes.value(QStringLiteral("violations")).toArray().isEmpty());

        // 3. worker.rollback_plan
        const QJsonObject rbResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("rb1")},
            {QStringLiteral("method"), QStringLiteral("worker.rollback_plan")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("mysql")},
                {QStringLiteral("schema"), QStringLiteral("app")},
                {QStringLiteral("sql"), QStringLiteral("UPDATE users SET status = 0 WHERE id = 1;")},
            }},
        });
        const QJsonObject rbRes = rbResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(rbRes.value(QStringLiteral("supported")).toBool(), true);
        QCOMPARE(rbRes.value(QStringLiteral("reversible")).toBool(), true);
        QCOMPARE(rbRes.value(QStringLiteral("operation")).toString(), QStringLiteral("UPDATE"));
        QVERIFY(rbRes.value(QStringLiteral("snapshotBackupSql")).toString().contains(QStringLiteral("users")));
        QVERIFY(rbRes.value(QStringLiteral("rollbackSql")).toString().contains(QStringLiteral("UPDATE")));

        // 4. worker.format_sql
        const QJsonObject fmtResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("fmt1")},
            {QStringLiteral("method"), QStringLiteral("worker.format_sql")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("postgresql")},
                {QStringLiteral("sql"), QStringLiteral("select a,b from t where x=1")},
            }},
        });
        const QString formatted = fmtResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("formattedSql")).toString();
        QVERIFY(formatted.contains(QStringLiteral("select"), Qt::CaseInsensitive));
        QVERIFY(formatted.contains(QStringLiteral("from t"), Qt::CaseInsensitive));
        QVERIFY(formatted.contains(QStringLiteral("where"), Qt::CaseInsensitive));

        // 5. worker.schema on temp SQLite DB
        const QJsonObject schemaResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("sch1")},
            {QStringLiteral("method"), QStringLiteral("worker.schema")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-sch-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-schema")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), QStringLiteral("main")},
            }},
        });
        const QJsonObject schemaRes = schemaResp.value(QStringLiteral("result")).toObject();
        QVERIFY(schemaRes.value(QStringLiteral("databases")).toArray().contains(QStringLiteral("main")));
        const QJsonArray tables = schemaRes.value(QStringLiteral("tables")).toArray();
        QCOMPARE(tables.size(), 1);
        QCOMPARE(tables.at(0).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("users"));
        QVERIFY(tables.at(0).toObject().value(QStringLiteral("columns")).toArray().size() == 3);

        // 6. worker.query read-only + bounded limits
        const QJsonObject queryResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("q1")},
            {QStringLiteral("method"), QStringLiteral("worker.query")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-q-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-query")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users ORDER BY id;")},
                {QStringLiteral("ticketExec"), false},
                {QStringLiteral("limits"), QJsonObject{
                    {QStringLiteral("maxRows"), 1},
                    {QStringLiteral("maxBytes"), 4096},
                    {QStringLiteral("maxCellBytes"), 1024},
                }},
            }},
        });
        const QJsonObject queryRes = queryResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(queryRes.value(QStringLiteral("columns")).toArray().size(), 2);
        QCOMPARE(queryRes.value(QStringLiteral("rows")).toArray().size(), 1);
        QCOMPARE(queryRes.value(QStringLiteral("truncated")).toBool(), true);
        QCOMPARE(queryRes.value(QStringLiteral("error")).toString(), QString());

        // Read-only violation (-32004)
        const QJsonObject roResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("ro1")},
            {QStringLiteral("method"), QStringLiteral("worker.query")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-query")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("sql"), QStringLiteral("DELETE FROM users WHERE id = 1;")},
            }},
        });
        QCOMPARE(roResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(WorkerRpcErrorCode::ReadOnlyViolation));

        // 7. worker.health_inspect on temp SQLite DB
        const QJsonObject healthResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("h1")},
            {QStringLiteral("method"), QStringLiteral("worker.health_inspect")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-health")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
            }},
        });
        const QJsonObject healthRes = healthResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(healthRes.value(QStringLiteral("driver")).toString(), QStringLiteral("sqlite"));
        QVERIFY(healthRes.value(QStringLiteral("score")).toInt() > 0);
        QVERIFY(!healthRes.value(QStringLiteral("findings")).toArray().isEmpty());

        // 8. worker.server_ops_parse
        const QJsonObject opsResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("ops1")},
            {QStringLiteral("method"), QStringLiteral("worker.server_ops_parse")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("nginx")},
                {QStringLiteral("rawOutput"), QStringLiteral("server { listen 80; server_name example.com; }")},
            }},
        });
        const QJsonObject opsRes = opsResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(opsRes.value(QStringLiteral("kind")).toString(), QStringLiteral("nginx"));
        QVERIFY(opsRes.value(QStringLiteral("summary")).toObject().value(QStringLiteral("servers")).toArray().contains(QStringLiteral("example.com")));

        const QJsonObject psResp = sendRpcOverSocket(client, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("ops2")},
            {QStringLiteral("method"), QStringLiteral("worker.server_ops_parse")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("processes")},
                {QStringLiteral("rawOutput"), QStringLiteral("USER PID %CPU %MEM VSZ RSS TTY STAT START TIME COMMAND\nroot 123 0.1 0.5 100 200 ? Ss 10:00 0:01 /usr/sbin/sshd -D\n")},
            }},
        });
        QCOMPARE(psResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("items")).toArray().size(), 1);

        // 9. Password scrubbing check on connection error
        QJsonObject badProfile = sqliteProfileJson(dir.filePath(QStringLiteral("missing_nonexistent.sqlite")), true);
        badProfile.insert(QStringLiteral("driver"), QStringLiteral("postgres"));
        badProfile.insert(QStringLiteral("host"), QStringLiteral("127.0.0.1"));
        badProfile.insert(QStringLiteral("port"), 1);
        badProfile.insert(QStringLiteral("password"), QStringLiteral("NeverLeakThisSecret99"));
        QCOMPARE(scrubWorkerSecret(QStringLiteral("auth failed for NeverLeakThisSecret99 on db"),
                                   QStringLiteral("NeverLeakThisSecret99")),
                 QStringLiteral("auth failed for [REDACTED] on db"));

        server.stop();
    }

    void isolatesSessionPoolByTenantAndReadOnlyAndBypassTicketExec() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("pool.sqlite"));
        QVERIFY(createSampleSqliteDb(dbPath));

        WorkerServerConfig cfg;
        cfg.socketPath = dir.filePath(QStringLiteral("pool.sock"));
        cfg.fastWorkers = 2;
        cfg.queryWorkers = 4;
        cfg.poolIdleSeconds = 60;
        cfg.maxPoolConnections = 16;

        WorkerRpcServer server(cfg);
        QVERIFY(server.start());
        QCOMPARE(server.pooledConnectionCount(), 0);

        const auto runQuery = [&](const QString &tenantUserId, bool readOnly, bool ticketExec, const QString &sql) {
            return server.handleRpcRequestForTest(QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("id-pool")},
                {QStringLiteral("method"), QStringLiteral("worker.query")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("tenantUserId"), tenantUserId},
                    {QStringLiteral("profile"), sqliteProfileJson(dbPath, readOnly)},
                    {QStringLiteral("sql"), sql},
                    {QStringLiteral("ticketExec"), ticketExec},
                }},
            });
        };

        // Tenant A readOnly=true -> 1 pooled session
        QVERIFY(!runQuery(QStringLiteral("tenant-a"), true, false, QStringLiteral("SELECT COUNT(*) FROM users;")).contains(QStringLiteral("error")));
        QCOMPARE(server.pooledConnectionCount(), 1);

        // Tenant A readOnly=true again -> reuses existing pooled session (still 1)
        QVERIFY(!runQuery(QStringLiteral("tenant-a"), true, false, QStringLiteral("SELECT id FROM users;")).contains(QStringLiteral("error")));
        QCOMPARE(server.pooledConnectionCount(), 1);

        // Tenant B readOnly=true -> distinct pool key (now 2)
        QVERIFY(!runQuery(QStringLiteral("tenant-b"), true, false, QStringLiteral("SELECT id FROM users;")).contains(QStringLiteral("error")));
        QCOMPARE(server.pooledConnectionCount(), 2);

        // Tenant A readOnly=false -> distinct pool key by readOnly (now 3)
        QVERIFY(!runQuery(QStringLiteral("tenant-a"), false, false, QStringLiteral("SELECT id FROM users;")).contains(QStringLiteral("error")));
        QCOMPARE(server.pooledConnectionCount(), 3);

        // ticketExec=true -> bypasses pool and closes immediately (still 3)
        QVERIFY(!runQuery(QStringLiteral("tenant-c"), false, true, QStringLiteral("INSERT INTO users (id, email, role) VALUES (3, 'carol@example.com', 'ops');")).contains(QStringLiteral("error")));
        QCOMPARE(server.pooledConnectionCount(), 3);

        // Evict idle sessions
        QCOMPARE(server.evictIdleConnections(0), 3);
        QCOMPARE(server.pooledConnectionCount(), 0);

        server.stop();
    }

    void cancelsInFlightQueryViaWorkerCancel() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("cancel.sqlite"));
        QVERIFY(createSampleSqliteDb(dbPath));

        WorkerServerConfig cfg;
        cfg.socketPath = dir.filePath(QStringLiteral("cancel.sock"));
        cfg.fastWorkers = 2;
        cfg.queryWorkers = 4;

        WorkerRpcServer server(cfg);
        QVERIFY(server.start());

        QLocalSocket querySocket;
        querySocket.connectToServer(cfg.socketPath);
        QVERIFY(querySocket.waitForConnected(3000));

        QLocalSocket cancelSocket;
        cancelSocket.connectToServer(cfg.socketPath);
        QVERIFY(cancelSocket.waitForConnected(3000));

        // Launch a heavy recursive CTE query on SQLite that takes noticeable time until cancelled.
        const QByteArray slowFrame = makeFrameFromObj(QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("q-slow")},
            {QStringLiteral("method"), QStringLiteral("worker.query")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-cancel-target")},
                {QStringLiteral("tenantUserId"), QStringLiteral("tenant-cancel")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("sql"), QStringLiteral("WITH RECURSIVE cnt(x) AS (SELECT 1 UNION ALL SELECT x+1 FROM cnt WHERE x < 50000000) SELECT SUM(x) FROM cnt;")},
            }},
        });
        QCOMPARE(querySocket.write(slowFrame), slowFrame.size());
        QVERIFY(querySocket.flush());

        // Give the query thread a brief moment to enter sqlite3_step before cancelling.
        QTest::qWait(40);

        const QJsonObject cancelResp = sendRpcOverSocket(cancelSocket, QJsonObject{
            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
            {QStringLiteral("id"), QStringLiteral("c1")},
            {QStringLiteral("method"), QStringLiteral("worker.cancel")},
            {QStringLiteral("params"), QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-cancel-target")},
            }},
        });
        QCOMPARE(cancelResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("cancelled")).toBool(), true);

        QByteArray rxBuf;
        const QJsonObject queryResp = readOneRpcResponse(querySocket, rxBuf, 5000);

        QVERIFY2(queryResp.contains(QStringLiteral("error")),
                 qPrintable(QStringLiteral("queryResp was: ") +
                            QString::fromUtf8(QJsonDocument(queryResp).toJson(QJsonDocument::Compact))));
        QCOMPARE(queryResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(WorkerRpcErrorCode::Cancelled));

        server.stop();
    }

    void workbenchRpcMethodsRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("workbench.sqlite"));
        QVERIFY(createWorkbenchSqliteDb(dbPath));

        WorkerServerConfig cfg;
        cfg.socketPath = dir.filePath(QStringLiteral("wb.sock"));
        cfg.fastWorkers = 4;
        cfg.queryWorkers = 4;
        cfg.poolIdleSeconds = 60;

        WorkerRpcServer server(cfg);
        QString startErr;
        QVERIFY2(server.start(&startErr), qPrintable(startErr));

        QLocalSocket client;
        client.connectToServer(cfg.socketPath);
        QVERIFY(client.waitForConnected(3000));

        const auto callRpc = [&](const QString &id, const QString &method, const QJsonObject &params) {
            return sendRpcOverSocket(client, QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), id},
                {QStringLiteral("method"), method},
                {QStringLiteral("params"), params},
            });
        };

        // 1. Multi-statement worker.query with resultSets
        const QJsonObject multiResp = callRpc(
            QStringLiteral("mq1"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-mq-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users ORDER BY id; SELECT COUNT(*) AS total FROM users;")},
            });
        QVERIFY2(!multiResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(multiResp).toJson(QJsonDocument::Compact))));
        const QJsonObject multiRes = multiResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(multiRes.value(QStringLiteral("columns")).toArray(), QJsonArray{QStringLiteral("total")});
        QCOMPARE(multiRes.value(QStringLiteral("rows")).toArray().at(0).toArray().at(0).toInt(), 2);
        const QJsonArray resultSets = multiRes.value(QStringLiteral("resultSets")).toArray();
        QCOMPARE(resultSets.size(), 2);
        QCOMPARE(resultSets.at(0).toObject().value(QStringLiteral("statementIndex")).toInt(), 0);
        QCOMPARE(resultSets.at(0).toObject().value(QStringLiteral("rows")).toArray().size(), 2);
        QVERIFY(resultSets.at(0).toObject().value(QStringLiteral("statementPreview")).toString().contains(QStringLiteral("SELECT id, email")));
        QCOMPARE(resultSets.at(1).toObject().value(QStringLiteral("statementIndex")).toInt(), 1);
        QCOMPARE(resultSets.at(1).toObject().value(QStringLiteral("rows")).toArray().at(0).toArray().at(0).toInt(), 2);

        // Multi-statement partial failure still records executed statements in error.data.resultSets
        const QJsonObject multiErrResp = callRpc(
            QStringLiteral("mq2"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-mq-2")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("sql"), QStringLiteral("SELECT id FROM users ORDER BY id; SELECT * FROM missing_table;")},
            });
        QCOMPARE(multiErrResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(WorkerRpcErrorCode::ExecutionError));
        const QJsonArray errSets = multiErrResp.value(QStringLiteral("error")).toObject()
            .value(QStringLiteral("data")).toObject().value(QStringLiteral("resultSets")).toArray();
        QCOMPARE(errSets.size(), 2);
        QCOMPARE(errSets.at(0).toObject().value(QStringLiteral("rows")).toArray().size(), 2);
        QVERIFY(!errSets.at(1).toObject().value(QStringLiteral("error")).toString().isEmpty());

        // 2. worker.catalog (root -> database -> tables)
        const QJsonObject catRootResp = callRpc(
            QStringLiteral("cat1"),
            QStringLiteral("worker.catalog"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-cat-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
            });
        QVERIFY2(!catRootResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(catRootResp).toJson(QJsonDocument::Compact))));
        const QJsonArray rootNodes = catRootResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("nodes")).toArray();
        QVERIFY(!rootNodes.isEmpty());
        QJsonObject mainDbNode;
        for (const auto &v : rootNodes) {
            const QJsonObject n = v.toObject();
            if (n.value(QStringLiteral("kind")).toString() == QLatin1String("database")) {
                mainDbNode = n;
                break;
            }
        }
        QVERIFY(!mainDbNode.isEmpty());

        const QJsonObject catTablesResp = callRpc(
            QStringLiteral("cat2"),
            QStringLiteral("worker.catalog"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-cat-2")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("node"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("tables")},
                    {QStringLiteral("name"), QStringLiteral("tables")},
                    {QStringLiteral("database"), mainDbNode.value(QStringLiteral("database")).toString()},
                    {QStringLiteral("schema"), QStringLiteral("main")},
                }},
            });
        const QJsonArray tableNodes = catTablesResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("nodes")).toArray();
        QCOMPARE(tableNodes.size(), 1);
        QCOMPARE(tableNodes.at(0).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("users"));
        QCOMPARE(tableNodes.at(0).toObject().value(QStringLiteral("health")).toString(), QStringLiteral("normal"));

        // 3. worker.table_detail
        const QJsonObject detailResp = callRpc(
            QStringLiteral("td1"),
            QStringLiteral("worker.table_detail"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-td-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), QStringLiteral("main")},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("table"), QStringLiteral("users")},
            });
        QVERIFY2(!detailResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(detailResp).toJson(QJsonDocument::Compact))));
        const QJsonObject detailRes = detailResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(detailRes.value(QStringLiteral("exists")).toBool(), true);
        QCOMPARE(detailRes.value(QStringLiteral("columns")).toArray().size(), 3);
        QVERIFY(detailRes.value(QStringLiteral("ddl")).toString().contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive));
        QVERIFY(detailRes.value(QStringLiteral("partitions")).isArray());

        // 4. worker.table_ddl_preview (CREATE and ALTER)
        const QJsonObject createDdlResp = callRpc(
            QStringLiteral("ddl1"),
            QStringLiteral("worker.table_ddl_preview"),
            QJsonObject{
                {QStringLiteral("profile"), QJsonObject{
                    {QStringLiteral("driver"), QStringLiteral("sqlite")},
                    {QStringLiteral("database"), dbPath},
                }},
                {QStringLiteral("before"), QJsonObject{{QStringLiteral("exists"), false}}},
                {QStringLiteral("after"), QJsonObject{
                    {QStringLiteral("table"), QStringLiteral("orders")},
                    {QStringLiteral("schema"), QStringLiteral("main")},
                    {QStringLiteral("columns"), QJsonArray{
                        QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("id")},
                            {QStringLiteral("type"), QStringLiteral("INTEGER")},
                            {QStringLiteral("primaryKey"), 1},
                            {QStringLiteral("nullable"), false},
                        },
                        QJsonObject{
                            {QStringLiteral("name"), QStringLiteral("amount")},
                            {QStringLiteral("type"), QStringLiteral("REAL")},
                            {QStringLiteral("nullable"), false},
                        },
                    }},
                }},
            });
        QVERIFY2(!createDdlResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(createDdlResp).toJson(QJsonDocument::Compact))));
        const QJsonObject createDdlRes = createDdlResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(createDdlRes.value(QStringLiteral("statements")).toArray().size(), 1);
        QVERIFY(createDdlRes.value(QStringLiteral("previewSql")).toString().contains(QStringLiteral("CREATE TABLE")));
        QVERIFY(!createDdlRes.value(QStringLiteral("previewSql")).toString().contains(QStringLiteral(";;")));

        QJsonObject beforeDef = detailRes.value(QStringLiteral("definition")).toObject();
        QJsonObject afterDef = beforeDef;
        QJsonArray afterCols = afterDef.value(QStringLiteral("columns")).toArray();
        afterCols.append(QJsonObject{
            {QStringLiteral("name"), QStringLiteral("status")},
            {QStringLiteral("type"), QStringLiteral("TEXT")},
            {QStringLiteral("nullable"), true},
        });
        afterDef.insert(QStringLiteral("columns"), afterCols);

        const QJsonObject alterDdlResp = callRpc(
            QStringLiteral("ddl2"),
            QStringLiteral("worker.table_ddl_preview"),
            QJsonObject{
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("before"), beforeDef},
                {QStringLiteral("after"), afterDef},
            });
        QVERIFY2(!alterDdlResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(alterDdlResp).toJson(QJsonDocument::Compact))));
        const QJsonObject alterDdlRes = alterDdlResp.value(QStringLiteral("result")).toObject();
        QVERIFY(!alterDdlRes.value(QStringLiteral("statements")).toArray().isEmpty());
        QVERIFY(alterDdlRes.value(QStringLiteral("previewSql")).toString().contains(QStringLiteral("ALTER TABLE")));

        // 5. worker.object_source (table + view)
        const QJsonObject tblSrcResp = callRpc(
            QStringLiteral("src1"),
            QStringLiteral("worker.object_source"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-src-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("node"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("table")},
                    {QStringLiteral("name"), QStringLiteral("users")},
                    {QStringLiteral("object"), QStringLiteral("users")},
                    {QStringLiteral("schema"), QStringLiteral("main")},
                }},
            });
        QVERIFY2(!tblSrcResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(tblSrcResp).toJson(QJsonDocument::Compact))));
        QCOMPARE(tblSrcResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("exists")).toBool(), true);
        QVERIFY(tblSrcResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("sql")).toString().contains(QStringLiteral("CREATE TABLE")));

        const QJsonObject viewSrcResp = callRpc(
            QStringLiteral("src2"),
            QStringLiteral("worker.object_source"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-src-2")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("node"), QJsonObject{
                    {QStringLiteral("kind"), QStringLiteral("view")},
                    {QStringLiteral("name"), QStringLiteral("active_users")},
                    {QStringLiteral("object"), QStringLiteral("active_users")},
                    {QStringLiteral("schema"), QStringLiteral("main")},
                }},
            });
        QVERIFY2(!viewSrcResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(viewSrcResp).toJson(QJsonDocument::Compact))));
        QCOMPARE(viewSrcResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("exists")).toBool(), true);
        QVERIFY(viewSrcResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("sql")).toString().contains(QStringLiteral("active_users")));

        // 6. worker.diagnose_sql (valid + syntax error)
        const QJsonObject diagOkResp = callRpc(
            QStringLiteral("diag1"),
            QStringLiteral("worker.diagnose_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("postgresql")},
                {QStringLiteral("database"), QStringLiteral("app")},
                {QStringLiteral("schema"), QStringLiteral("public")},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users;\nINSERT INTO users (id, email) VALUES (3, 'c@example.com');")},
            });
        QVERIFY2(!diagOkResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(diagOkResp).toJson(QJsonDocument::Compact))));
        const QJsonObject diagOkRes = diagOkResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(diagOkRes.value(QStringLiteral("diagnostics")).toArray().size(), 0);
        const QJsonArray diagStmts = diagOkRes.value(QStringLiteral("statements")).toArray();
        QCOMPARE(diagStmts.size(), 2);
        QCOMPARE(diagStmts.at(0).toObject().value(QStringLiteral("line")).toInt(), 1);
        QCOMPARE(diagStmts.at(0).toObject().value(QStringLiteral("state")).toString(), QStringLiteral("parsed"));
        QCOMPARE(diagStmts.at(1).toObject().value(QStringLiteral("line")).toInt(), 2);
        QCOMPARE(diagStmts.at(1).toObject().value(QStringLiteral("kind")).toString(), QStringLiteral("INSERT"));

        const QJsonObject diagErrResp = callRpc(
            QStringLiteral("diag2"),
            QStringLiteral("worker.diagnose_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("sql"), QStringLiteral("SELECT id FROM users;\nSELECT * FROM WHERE")},
            });
        const QJsonArray diags = diagErrResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("diagnostics")).toArray();
        QVERIFY(!diags.isEmpty());
        QCOMPARE(diags.at(0).toObject().value(QStringLiteral("severity")).toString(), QStringLiteral("error"));
        QCOMPARE(diags.at(0).toObject().value(QStringLiteral("line")).toInt(), 2);
        QVERIFY(diags.at(0).toObject().value(QStringLiteral("column")).toInt() >= 1);
        QVERIFY(!diags.at(0).toObject().value(QStringLiteral("message")).toString().isEmpty());
        QVERIFY(!diags.at(0).toObject().value(QStringLiteral("code")).toString().isEmpty());

        // 7. worker.table_data (pagination, ordering, filtering, editability)
        const QJsonObject pageResp = callRpc(
            QStringLiteral("tdat1"),
            QStringLiteral("worker.table_data"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-tdat-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, false)},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("table"), QStringLiteral("users")},
                {QStringLiteral("pageSize"), 1},
                {QStringLiteral("offset"), 0},
                {QStringLiteral("order"), QJsonArray{
                    QJsonObject{{QStringLiteral("column"), QStringLiteral("id")}, {QStringLiteral("descending"), false}},
                }},
            });
        QVERIFY2(!pageResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(pageResp).toJson(QJsonDocument::Compact))));
        const QJsonObject pageRes = pageResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(pageRes.value(QStringLiteral("columns")).toArray().size(), 3);
        QCOMPARE(pageRes.value(QStringLiteral("rows")).toArray().size(), 1);
        QCOMPARE(pageRes.value(QStringLiteral("hasMore")).toBool(), true);
        QCOMPARE(pageRes.value(QStringLiteral("editable")).toBool(), true);
        QCOMPARE(pageRes.value(QStringLiteral("primaryKeyColumns")).toArray(), QJsonArray{QStringLiteral("id")});

        const QJsonObject filterPageResp = callRpc(
            QStringLiteral("tdat2"),
            QStringLiteral("worker.table_data"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-tdat-2")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("table"), QStringLiteral("users")},
                {QStringLiteral("filters"), QJsonArray{
                    QJsonObject{
                        {QStringLiteral("column"), QStringLiteral("role")},
                        {QStringLiteral("operation"), QStringLiteral("eq")},
                        {QStringLiteral("value"), QStringLiteral("viewer")},
                    },
                }},
            });
        QVERIFY2(!filterPageResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(filterPageResp).toJson(QJsonDocument::Compact))));
        const QJsonObject filterPageRes = filterPageResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(filterPageRes.value(QStringLiteral("editable")).toBool(), false);
        QCOMPARE(filterPageRes.value(QStringLiteral("hasMore")).toBool(), false);
        QCOMPARE(filterPageRes.value(QStringLiteral("rows")).toArray().size(), 1);
        QCOMPARE(filterPageRes.value(QStringLiteral("rows")).toArray().at(0).toArray().at(1).toString(), QStringLiteral("bob@example.com"));

        // 8. worker.data_commit (previewOnly, readOnly violation, and actual commit)
        const QJsonArray changesPayload{
            QJsonObject{
                {QStringLiteral("state"), QStringLiteral("inserted")},
                {QStringLiteral("original"), QJsonArray{}},
                {QStringLiteral("values"), QJsonArray{3, QStringLiteral("carol@example.com"), QStringLiteral("ops")}},
                {QStringLiteral("touched"), QJsonArray{0, 1, 2}},
            },
            QJsonObject{
                {QStringLiteral("state"), QStringLiteral("modified")},
                {QStringLiteral("original"), QJsonArray{2, QStringLiteral("bob@example.com"), QStringLiteral("viewer")}},
                {QStringLiteral("values"), QJsonArray{2, QStringLiteral("bob@example.com"), QStringLiteral("editor")}},
                {QStringLiteral("touched"), QJsonArray{2}},
            },
            QJsonObject{
                {QStringLiteral("state"), QStringLiteral("deleted")},
                {QStringLiteral("original"), QJsonArray{1, QStringLiteral("alice@example.com"), QStringLiteral("admin")}},
                {QStringLiteral("values"), QJsonArray{1, QStringLiteral("alice@example.com"), QStringLiteral("admin")}},
                {QStringLiteral("touched"), QJsonArray{}},
            },
        };

        const QJsonObject previewCommitResp = callRpc(
            QStringLiteral("dc1"),
            QStringLiteral("worker.data_commit"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-dc-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("table"), QStringLiteral("users")},
                {QStringLiteral("previewOnly"), true},
                {QStringLiteral("changes"), changesPayload},
            });
        QVERIFY2(!previewCommitResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(previewCommitResp).toJson(QJsonDocument::Compact))));
        const QJsonObject previewCommitRes = previewCommitResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(previewCommitRes.value(QStringLiteral("inserted")).toInt(), 0);
        QCOMPARE(previewCommitRes.value(QStringLiteral("statements")).toArray().size(), 3);
        QVERIFY(previewCommitRes.value(QStringLiteral("previewSql")).toString().contains(QStringLiteral("INSERT INTO")));
        QVERIFY(previewCommitRes.value(QStringLiteral("previewSql")).toString().contains(QStringLiteral("UPDATE")));
        QVERIFY(previewCommitRes.value(QStringLiteral("previewSql")).toString().contains(QStringLiteral("DELETE FROM")));

        const QJsonObject roCommitResp = callRpc(
            QStringLiteral("dc2"),
            QStringLiteral("worker.data_commit"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-dc-2")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("table"), QStringLiteral("users")},
                {QStringLiteral("previewOnly"), false},
                {QStringLiteral("changes"), changesPayload},
            });
        QCOMPARE(roCommitResp.value(QStringLiteral("error")).toObject().value(QStringLiteral("code")).toInt(),
                 static_cast<int>(WorkerRpcErrorCode::ReadOnlyViolation));

        const QJsonObject realCommitResp = callRpc(
            QStringLiteral("dc3"),
            QStringLiteral("worker.data_commit"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-dc-3")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, false)},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("table"), QStringLiteral("users")},
                {QStringLiteral("previewOnly"), false},
                {QStringLiteral("changes"), changesPayload},
            });
        QVERIFY2(!realCommitResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(realCommitResp).toJson(QJsonDocument::Compact))));
        const QJsonObject realCommitRes = realCommitResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(realCommitRes.value(QStringLiteral("inserted")).toInt(), 1);
        QCOMPARE(realCommitRes.value(QStringLiteral("updated")).toInt(), 1);
        QCOMPARE(realCommitRes.value(QStringLiteral("deleted")).toInt(), 1);
        QCOMPARE(realCommitRes.value(QStringLiteral("rolledBack")).toBool(), false);

        const QJsonObject verifyResp = callRpc(
            QStringLiteral("dc-verify"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email, role FROM users ORDER BY id;")},
            });
        const QJsonArray verifyRows = verifyResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("rows")).toArray();
        QCOMPARE(verifyRows.size(), 2);
        QCOMPARE(verifyRows.at(0).toArray().at(0).toInt(), 2);
        QCOMPARE(verifyRows.at(0).toArray().at(2).toString(), QStringLiteral("editor"));
        QCOMPARE(verifyRows.at(1).toArray().at(0).toInt(), 3);
        QCOMPARE(verifyRows.at(1).toArray().at(1).toString(), QStringLiteral("carol@example.com"));

        // 9. worker.explain
        const QJsonObject explainResp = callRpc(
            QStringLiteral("exp1"),
            QStringLiteral("worker.explain"),
            QJsonObject{
                {QStringLiteral("requestId"), QStringLiteral("req-exp-1")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("schema"), QStringLiteral("main")},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users WHERE id = 2;")},
            });
        QVERIFY2(!explainResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(explainResp).toJson(QJsonDocument::Compact))));
        const QJsonObject explainRes = explainResp.value(QStringLiteral("result")).toObject();
        QVERIFY(!explainRes.value(QStringLiteral("columns")).toArray().isEmpty());
        QVERIFY(!explainRes.value(QStringLiteral("rows")).toArray().isEmpty());
        QVERIFY(!explainRes.value(QStringLiteral("planText")).toString().isEmpty());
        QCOMPARE(explainRes.value(QStringLiteral("error")).toString(), QString());

        // 10. worker.warm_metadata & cache reuse
        const QJsonObject warm1 = callRpc(
            QStringLiteral("warm1"),
            QStringLiteral("worker.warm_metadata"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("forceRefresh"), false},
            });
        QVERIFY2(!warm1.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(warm1).toJson(QJsonDocument::Compact))));
        const QJsonObject warm1Res = warm1.value(QStringLiteral("result")).toObject();
        QCOMPARE(warm1Res.value(QStringLiteral("ready")).toBool(), true);
        QCOMPARE(warm1Res.value(QStringLiteral("fromCache")).toBool(), false);
        QVERIFY(warm1Res.value(QStringLiteral("objectCount")).toInt() >= 1);
        const QJsonArray usersCols = warm1Res.value(QStringLiteral("tables")).toObject().value(QStringLiteral("users")).toArray();
        QVERIFY(usersCols.contains(QStringLiteral("id")));
        QVERIFY(usersCols.contains(QStringLiteral("email")));

        const QJsonObject warm2 = callRpc(
            QStringLiteral("warm2"),
            QStringLiteral("worker.warm_metadata"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("forceRefresh"), false},
            });
        QCOMPARE(warm2.value(QStringLiteral("result")).toObject().value(QStringLiteral("fromCache")).toBool(), true);

        // 11. worker.diagnose_sql uses cached MetadataCatalog for semantic checks
        const QJsonObject semOk = callRpc(
            QStringLiteral("sem-ok"),
            QStringLiteral("worker.diagnose_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users;")},
            });
        const QJsonObject semOkRes = semOk.value(QStringLiteral("result")).toObject();
        QCOMPARE(semOkRes.value(QStringLiteral("metadataFresh")).toBool(), true);
        QCOMPARE(semOkRes.value(QStringLiteral("diagnostics")).toArray().size(), 0);

        const QJsonObject semBad = callRpc(
            QStringLiteral("sem-bad"),
            QStringLiteral("worker.diagnose_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("SELECT no_such_col FROM users;\nSELECT * FROM no_such_table;")},
            });
        const QJsonArray semBadDiags = semBad.value(QStringLiteral("result")).toObject().value(QStringLiteral("diagnostics")).toArray();
        QVERIFY2(semBadDiags.size() >= 2,
                 qPrintable(QString::fromUtf8(QJsonDocument(semBad).toJson(QJsonDocument::Compact))));
        bool sawUnknownCol = false;
        bool sawUnknownTable = false;
        for (const auto &v : semBadDiags) {
            const QString code = v.toObject().value(QStringLiteral("code")).toString();
            if (code == QLatin1String("unknown_column"))
                sawUnknownCol = true;
            if (code == QLatin1String("unknown_table"))
                sawUnknownTable = true;
        }
        QVERIFY(sawUnknownCol);
        QVERIFY(sawUnknownTable);

        // 12. worker.complete_sql with alias column resolution + table suggestions
        const QString aliasSql = QStringLiteral("SELECT u. FROM users u;");
        const int dotCursor = aliasSql.indexOf(QLatin1Char('.')) + 1;
        const QJsonObject compAlias = callRpc(
            QStringLiteral("comp-alias"),
            QStringLiteral("worker.complete_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), aliasSql},
                {QStringLiteral("cursor"), dotCursor},
                {QStringLiteral("automatic"), true},
            });
        QVERIFY2(!compAlias.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(compAlias).toJson(QJsonDocument::Compact))));
        const QJsonObject compAliasRes = compAlias.value(QStringLiteral("result")).toObject();
        QCOMPARE(compAliasRes.value(QStringLiteral("metadataFresh")).toBool(), true);
        QCOMPARE(compAliasRes.value(QStringLiteral("suppressed")).toBool(), false);
        const QJsonArray compItems = compAliasRes.value(QStringLiteral("items")).toArray();
        bool sawEmailCol = false;
        for (const auto &v : compItems) {
            const QJsonObject item = v.toObject();
            if (item.value(QStringLiteral("label")).toString() == QLatin1String("email") &&
                item.value(QStringLiteral("kind")).toString() == QLatin1String("column")) {
                sawEmailCol = true;
                break;
            }
        }
        QVERIFY2(sawEmailCol,
                 qPrintable(QString::fromUtf8(QJsonDocument(compAlias).toJson(QJsonDocument::Compact))));
        QVERIFY(compAliasRes.contains(QStringLiteral("truncated")));

        const QString clauseSql = QStringLiteral("SELECT * FROM ");
        const QJsonObject compClause = callRpc(
            QStringLiteral("comp-clause"),
            QStringLiteral("worker.complete_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), clauseSql},
                {QStringLiteral("cursor"), clauseSql.size()},
                {QStringLiteral("automatic"), true},
            });
        const QJsonObject compClauseRes = compClause.value(QStringLiteral("result")).toObject();
        QCOMPARE(compClauseRes.value(QStringLiteral("suppressed")).toBool(), false);
        const QJsonArray clauseItems = compClauseRes.value(QStringLiteral("items")).toArray();
        bool sawUsersTbl = false;
        for (const auto &v : clauseItems) {
            const QJsonObject item = v.toObject();
            if (item.value(QStringLiteral("label")).toString() == QLatin1String("users") &&
                item.contains(QStringLiteral("cursor")) &&
                item.contains(QStringLiteral("selection"))) {
                sawUsersTbl = true;
                break;
            }
        }
        QVERIFY2(sawUsersTbl,
                 qPrintable(QString::fromUtf8(QJsonDocument(compClause).toJson(QJsonDocument::Compact))));

        // 12b. worker.complete_sql after SELECT offers * FROM and * snippets
        const QString selectPrefixSql = QStringLiteral("SELECT ");
        const QJsonObject compSelect = callRpc(
            QStringLiteral("comp-select"),
            QStringLiteral("worker.complete_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), selectPrefixSql},
                {QStringLiteral("cursor"), selectPrefixSql.size()},
                {QStringLiteral("automatic"), true},
            });
        const QJsonArray selectItems = compSelect.value(QStringLiteral("result")).toObject().value(QStringLiteral("items")).toArray();
        bool sawStarFromSnippet = false;
        for (const auto &v : selectItems) {
            const QJsonObject item = v.toObject();
            if (item.value(QStringLiteral("kind")).toString() == QLatin1String("snippet") &&
                item.value(QStringLiteral("label")).toString() == QLatin1String("* FROM") &&
                item.value(QStringLiteral("insertText")).toString() == QLatin1String("* FROM table_name")) {
                sawStarFromSnippet = true;
                break;
            }
        }
        QVERIFY2(sawStarFromSnippet,
                 qPrintable(QString::fromUtf8(QJsonDocument(compSelect).toJson(QJsonDocument::Compact))));

        // 12c. worker.format_sql uses compiler formatter and inserts blank lines between statements
        const QJsonObject fmtResp = callRpc(
            QStringLiteral("fmt1"),
            QStringLiteral("worker.format_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("sql"), QStringLiteral("select id,email from users where id=1;select * from users;")},
            });
        QVERIFY2(!fmtResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(fmtResp).toJson(QJsonDocument::Compact))));
        const QString formattedSql = fmtResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("formattedSql")).toString();
        QVERIFY2(formattedSql.contains(QStringLiteral("\n\nSELECT")),
                 qPrintable(formattedSql));

        // 13. Schema caching + DDL auto-invalidation + manual invalidate
        const QJsonObject schema1 = callRpc(
            QStringLiteral("sch1"),
            QStringLiteral("worker.schema"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
            });
        QCOMPARE(schema1.value(QStringLiteral("result")).toObject().value(QStringLiteral("cached")).toBool(), false);
        const QJsonObject schema2 = callRpc(
            QStringLiteral("sch2"),
            QStringLiteral("worker.schema"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
            });
        QCOMPARE(schema2.value(QStringLiteral("result")).toObject().value(QStringLiteral("cached")).toBool(), true);

        const QJsonObject ddlResp = callRpc(
            QStringLiteral("ddl1"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, false)},
                {QStringLiteral("sql"), QStringLiteral("CREATE TABLE orders_new (oid INTEGER PRIMARY KEY, total REAL);")},
            });
        QVERIFY2(!ddlResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(ddlResp).toJson(QJsonDocument::Compact))));

        const QJsonObject warmAfterDdl = callRpc(
            QStringLiteral("warm3"),
            QStringLiteral("worker.warm_metadata"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("forceRefresh"), false},
            });
        const QJsonObject warmAfterDdlRes = warmAfterDdl.value(QStringLiteral("result")).toObject();
        QCOMPARE(warmAfterDdlRes.value(QStringLiteral("fromCache")).toBool(), false);
        QVERIFY(warmAfterDdlRes.value(QStringLiteral("tables")).toObject().contains(QStringLiteral("orders_new")));

        // 14. worker.symbol_info (table, alias.column, orders_new, and not-found)
        const QString symSql = QStringLiteral("SELECT u.email, o.total FROM users u JOIN orders_new o ON u.id = o.oid;");
        const int usersCursor = symSql.indexOf(QStringLiteral("users")) + 2;
        const QJsonObject symTableResp = callRpc(
            QStringLiteral("sym1"),
            QStringLiteral("worker.symbol_info"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), symSql},
                {QStringLiteral("cursor"), usersCursor},
            });
        QVERIFY2(!symTableResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(symTableResp).toJson(QJsonDocument::Compact))));
        const QJsonObject symTableRes = symTableResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(symTableRes.value(QStringLiteral("found")).toBool(), true);
        QCOMPARE(symTableRes.value(QStringLiteral("kind")).toString(), QStringLiteral("table"));
        QCOMPARE(symTableRes.value(QStringLiteral("name")).toString(), QStringLiteral("users"));
        QCOMPARE(symTableRes.value(QStringLiteral("targetKind")).toString(), QStringLiteral("table"));
        QVERIFY(!symTableRes.value(QStringLiteral("columns")).toArray().isEmpty());
        QVERIFY(symTableRes.value(QStringLiteral("from")).toInt() < symTableRes.value(QStringLiteral("to")).toInt());

        const int emailCursor = symSql.indexOf(QStringLiteral("u.email")) + 3;
        const QJsonObject symColResp = callRpc(
            QStringLiteral("sym2"),
            QStringLiteral("worker.symbol_info"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), symSql},
                {QStringLiteral("cursor"), emailCursor},
            });
        QVERIFY2(!symColResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(symColResp).toJson(QJsonDocument::Compact))));
        const QJsonObject symColRes = symColResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(symColRes.value(QStringLiteral("found")).toBool(), true);
        QCOMPARE(symColRes.value(QStringLiteral("kind")).toString(), QStringLiteral("column"));
        QCOMPARE(symColRes.value(QStringLiteral("name")).toString(), QStringLiteral("email"));
        QCOMPARE(symColRes.value(QStringLiteral("tableName")).toString(), QStringLiteral("users"));
        QCOMPARE(symColRes.value(QStringLiteral("targetKind")).toString(), QStringLiteral("table"));

        const int ordersCursor = symSql.indexOf(QStringLiteral("orders_new")) + 3;
        const QJsonObject symOrdersResp = callRpc(
            QStringLiteral("sym3"),
            QStringLiteral("worker.symbol_info"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), symSql},
                {QStringLiteral("cursor"), ordersCursor},
            });
        QCOMPARE(symOrdersResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("found")).toBool(), true);
        QCOMPARE(symOrdersResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("name")).toString(), QStringLiteral("orders_new"));

        const QJsonObject symMissingResp = callRpc(
            QStringLiteral("sym4"),
            QStringLiteral("worker.symbol_info"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("SELECT nonexistent_symbol FROM users;")},
                {QStringLiteral("cursor"), 10},
            });
        QCOMPARE(symMissingResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("found")).toBool(), false);

        // 15. worker.optimize_sql (valid + syntax error)
        const QJsonObject optResp = callRpc(
            QStringLiteral("opt1"),
            QStringLiteral("worker.optimize_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("SELECT id, email FROM users WHERE id = 1;")},
            });
        QVERIFY2(!optResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(optResp).toJson(QJsonDocument::Compact))));
        const QJsonObject optRes = optResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(optRes.value(QStringLiteral("ok")).toBool(), true);
        QVERIFY(optRes.value(QStringLiteral("baselineCost")).isDouble());
        QVERIFY(optRes.value(QStringLiteral("bestCost")).isDouble());
        QVERIFY(optRes.value(QStringLiteral("baselineCost")).toDouble() > 0.0);
        QVERIFY(optRes.value(QStringLiteral("bestCost")).toDouble() > 0.0);
        QVERIFY(!optRes.value(QStringLiteral("planReport")).toString().isEmpty());
        QVERIFY(optRes.value(QStringLiteral("rulesApplied")).isArray());
        QVERIFY(optRes.value(QStringLiteral("advice")).isArray());

        const QJsonObject optErrResp = callRpc(
            QStringLiteral("opt2"),
            QStringLiteral("worker.optimize_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("sqlite")},
                {QStringLiteral("sql"), QStringLiteral("SELECT * FROM WHERE")},
            });
        const QJsonObject optErrRes = optErrResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(optErrRes.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(!optErrRes.value(QStringLiteral("diagnostics")).toArray().isEmpty());

        // 16. worker.convert_sql (MySQL -> PostgreSQL)
        const QJsonObject convResp = callRpc(
            QStringLiteral("conv1"),
            QStringLiteral("worker.convert_sql"),
            QJsonObject{
                {QStringLiteral("sourceDriver"), QStringLiteral("mysql")},
                {QStringLiteral("targetDriver"), QStringLiteral("postgresql")},
                {QStringLiteral("sql"), QStringLiteral("SELECT IFNULL(NULL, 0), `email` FROM `users` LIMIT 5;")},
            });
        QVERIFY2(!convResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(convResp).toJson(QJsonDocument::Compact))));
        const QJsonObject convRes = convResp.value(QStringLiteral("result")).toObject();
        QVERIFY2(convRes.value(QStringLiteral("ok")).toBool(),
                 qPrintable(QString::fromUtf8(QJsonDocument(convRes).toJson(QJsonDocument::Compact))));
        QCOMPARE(convRes.value(QStringLiteral("targetValidated")).toBool(), true);
        QVERIFY(!convRes.value(QStringLiteral("convertedSql")).toString().isEmpty());
        QVERIFY(convRes.value(QStringLiteral("convertedSql")).toString().contains(QStringLiteral("COALESCE"), Qt::CaseInsensitive));
        QVERIFY(!convRes.value(QStringLiteral("changes")).toArray().isEmpty());

        const QJsonObject convFailResp = callRpc(
            QStringLiteral("conv2"),
            QStringLiteral("worker.convert_sql"),
            QJsonObject{
                {QStringLiteral("sourceDriver"), QStringLiteral("mysql")},
                {QStringLiteral("targetDriver"), QStringLiteral("postgresql")},
                {QStringLiteral("sql"), QStringLiteral("SELECT IFNULL(email, 'none') FROM users LIMIT 5;")},
            });
        const QJsonObject convFailRes = convFailResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(convFailRes.value(QStringLiteral("ok")).toBool(), false);
        QVERIFY(!convFailRes.value(QStringLiteral("diagnostics")).toArray().isEmpty());

        const QJsonObject outlineEmptyResp = callRpc(
            QStringLiteral("outline_empty"),
            QStringLiteral("worker.outline_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("postgresql")},
                {QStringLiteral("sql"), QStringLiteral("   \n\t  ")},
            });
        QVERIFY2(!outlineEmptyResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(outlineEmptyResp).toJson(QJsonDocument::Compact))));
        const QJsonObject outlineEmptyRes = outlineEmptyResp.value(QStringLiteral("result")).toObject();
        QVERIFY(outlineEmptyRes.value(QStringLiteral("roots")).toArray().isEmpty());
        QCOMPARE(outlineEmptyRes.value(QStringLiteral("partial")).toBool(), false);
        QCOMPARE(outlineEmptyRes.value(QStringLiteral("truncated")).toBool(), false);

        const QString outlineSqlScript = QStringLiteral(
            "-- 中文注释\n"
            "WITH recent_users AS (\n"
            "  SELECT id, name FROM users WHERE active = true\n"
            ")\n"
            "SELECT r.id, r.name FROM recent_users r;\n"
            "DELETE FROM audit_logs WHERE id = 1;\n");
        const QJsonObject outlineResp = callRpc(
            QStringLiteral("outline1"),
            QStringLiteral("worker.outline_sql"),
            QJsonObject{
                {QStringLiteral("driver"), QStringLiteral("postgresql")},
                {QStringLiteral("sql"), outlineSqlScript},
            });
        QVERIFY2(!outlineResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(outlineResp).toJson(QJsonDocument::Compact))));
        const QJsonArray outlineRoots =
            outlineResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("roots")).toArray();
        QVERIFY2(outlineRoots.size() >= 2,
                 qPrintable(QString::fromUtf8(QJsonDocument(outlineResp).toJson(QJsonDocument::Compact))));
        const QJsonObject firstRoot = outlineRoots.at(0).toObject();
        QCOMPARE(firstRoot.value(QStringLiteral("line")).toInt(), 2);
        const int expectedFirstBegin = outlineSqlScript.indexOf(QStringLiteral("WITH"));
        QCOMPARE(firstRoot.value(QStringLiteral("begin")).toInt(), expectedFirstBegin);
        QVERIFY(firstRoot.value(QStringLiteral("end")).toInt() > expectedFirstBegin);
        QVERIFY(!firstRoot.value(QStringLiteral("children")).toArray().isEmpty());
        const QJsonObject secondRoot = outlineRoots.at(1).toObject();
        QCOMPARE(secondRoot.value(QStringLiteral("line")).toInt(), 6);
        const QJsonArray outlineFolds =
            outlineResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("folds")).toArray();
        QVERIFY2(!outlineFolds.isEmpty(),
                 qPrintable(QString::fromUtf8(QJsonDocument(outlineResp).toJson(QJsonDocument::Compact))));
        const QJsonObject firstFold = outlineFolds.at(0).toObject();
        QVERIFY(firstFold.value(QStringLiteral("startLine")).toInt() >= 1);
        QVERIFY(firstFold.value(QStringLiteral("endLine")).toInt() >
                firstFold.value(QStringLiteral("startLine")).toInt());

        // P0-1: continueOnError multi-statement execution on SQLite.
        const QJsonObject stopOnErrResp = callRpc(
            QStringLiteral("coe_off"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("SELECT 1 AS v; SELECT * FROM missing_tbl_xyz; SELECT 2 AS v;")},
                {QStringLiteral("continueOnError"), false},
            });
        QVERIFY(stopOnErrResp.contains(QStringLiteral("error")));

        const QJsonObject contErrResp = callRpc(
            QStringLiteral("coe_on"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("SELECT 1 AS v; SELECT * FROM missing_tbl_xyz; SELECT 2 AS v;")},
                {QStringLiteral("continueOnError"), true},
            });
        QVERIFY2(!contErrResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(contErrResp).toJson(QJsonDocument::Compact))));
        const QJsonObject contErrRes = contErrResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(contErrRes.value(QStringLiteral("failedStatements")).toInt(), 1);
        QVERIFY(!contErrRes.value(QStringLiteral("error")).toString().isEmpty());
        const QJsonArray contSets = contErrRes.value(QStringLiteral("resultSets")).toArray();
        QCOMPARE(contSets.size(), 3);
        QVERIFY(contSets.at(0).toObject().value(QStringLiteral("error")).toString().isEmpty());
        QVERIFY(!contSets.at(1).toObject().value(QStringLiteral("error")).toString().isEmpty());
        QVERIFY(contSets.at(2).toObject().value(QStringLiteral("error")).toString().isEmpty());
        QCOMPARE(contErrRes.value(QStringLiteral("rows")).toArray().at(0).toArray().at(0).toInt(), 2);

        // P0-3: XLSX export with sheetName, two_row header mode, and column comments.
        const QJsonObject xlsxResp = callRpc(
            QStringLiteral("xlsx_adv"),
            QStringLiteral("worker.export_result"),
            QJsonObject{
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("format"), QStringLiteral("xlsx")},
                {QStringLiteral("sheetName"), QStringLiteral("Orders")},
                {QStringLiteral("columns"), QJsonArray{QStringLiteral("id"), QStringLiteral("name")}},
                {QStringLiteral("rows"), QJsonArray{QJsonArray{1, QStringLiteral("Alice")}}},
                {QStringLiteral("options"), QJsonObject{
                    {QStringLiteral("xlsxHeaderMode"), QStringLiteral("two_row")},
                    {QStringLiteral("columnComments"), QJsonArray{QStringLiteral("主键"), QStringLiteral("名称")}},
                }},
            });
        QVERIFY2(!xlsxResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(xlsxResp).toJson(QJsonDocument::Compact))));
        const QJsonObject xlsxRes = xlsxResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(xlsxRes.value(QStringLiteral("encoding")).toString(), QStringLiteral("base64"));
        const QByteArray xlsxBytes = QByteArray::fromBase64(xlsxRes.value(QStringLiteral("content")).toString().toLatin1());
        QVERIFY(xlsxBytes.startsWith("PK\x03\x04"));
        QVERIFY(xlsxBytes.contains("xl/workbook.xml"));
        QVERIFY(xlsxBytes.contains("xl/sharedStrings.xml"));
        QVERIFY(xlsxBytes.contains("xl/worksheets/sheet1.xml"));

        const QJsonObject invResp = callRpc(
            QStringLiteral("inv1"),
            QStringLiteral("worker.invalidate_metadata"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("connectionId"), QStringLiteral("conn-sqlite-1")},
                {QStringLiteral("database"), dbPath},
            });
        QVERIFY(invResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("invalidated")).toInt() >= 1);

        // P1-6: table_child_batch (create/drop DDL + transactional batch drop of 2 SQLite indexes).
        const QJsonObject mkIdxResp = callRpc(
            QStringLiteral("mk_idx"),
            QStringLiteral("worker.query"),
            QJsonObject{
                {QStringLiteral("tenantUserId"), QStringLiteral("user-wb")},
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, false)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("sql"), QStringLiteral("CREATE TABLE batch_t(id INTEGER PRIMARY KEY, a INT, b INT); CREATE INDEX idx_batch_a ON batch_t(a); CREATE INDEX idx_batch_b ON batch_t(b);")},
            });
        QVERIFY2(!mkIdxResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(mkIdxResp).toJson(QJsonDocument::Compact))));
        const QJsonObject batchDdlResp = callRpc(
            QStringLiteral("batch_ddl"),
            QStringLiteral("worker.table_child_batch"),
            QJsonObject{
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("table"), QStringLiteral("batch_t")},
                {QStringLiteral("kind"), QStringLiteral("index")},
                {QStringLiteral("names"), QJsonArray{QStringLiteral("idx_batch_a"), QStringLiteral("idx_batch_b")}},
                {QStringLiteral("action"), QStringLiteral("ddl_create")},
            });
        QVERIFY2(!batchDdlResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(batchDdlResp).toJson(QJsonDocument::Compact))));
        QVERIFY(batchDdlResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("sql")).toString().contains(QStringLiteral("idx_batch_a")));
        const QJsonObject dropResp = callRpc(
            QStringLiteral("batch_drop"),
            QStringLiteral("worker.table_child_batch"),
            QJsonObject{
                {QStringLiteral("profile"), sqliteProfileJson(dbPath, false)},
                {QStringLiteral("database"), dbPath},
                {QStringLiteral("table"), QStringLiteral("batch_t")},
                {QStringLiteral("kind"), QStringLiteral("index")},
                {QStringLiteral("names"), QJsonArray{QStringLiteral("idx_batch_a"), QStringLiteral("idx_batch_b")}},
                {QStringLiteral("action"), QStringLiteral("drop")},
            });
        QVERIFY2(!dropResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(dropResp).toJson(QJsonDocument::Compact))));
        QCOMPARE(dropResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("removed")).toArray().size(), 2);

        server.stop();
    }

    void verifyChangePlanRoutesThroughQuesailEngineAndUsesWarmedGraph() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("engine_plan.sqlite"));
        QVERIFY(createSampleSqliteDb(dbPath));
        QTemporaryDir sockDir(QStringLiteral("/tmp/qwp-XXXXXX"));
        QVERIFY(sockDir.isValid());
        const QString sockPath = sockDir.filePath(QStringLiteral("w.sock"));

        WorkerServerConfig cfg;
        cfg.socketPath = sockPath;
        WorkerRpcServer server(cfg);
        QString startErr;
        QVERIFY2(server.start(&startErr), qPrintable(startErr));

        QLocalSocket socket;
        socket.connectToServer(sockPath);
        QVERIFY(socket.waitForConnected(3000));

        // 1. Warm metadata so QuesailEngine's live SemanticGraph ingests SQLite tables
        const QJsonObject warmResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("warm-1")},
                {QStringLiteral("method"), QStringLiteral("worker.warm_metadata")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("profile"), sqliteProfileJson(dbPath, true)},
                    {QStringLiteral("database"), dbPath},
                }},
            });
        QVERIFY2(!warmResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(warmResp).toJson(QJsonDocument::Compact))));

        // 2. Verify safe SELECT -> ready
        const QJsonObject selectResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("cp-1")},
                {QStringLiteral("method"), QStringLiteral("worker.verify_change_plan")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("profileId"), QStringLiteral("conn-sqlite-1")},
                    {QStringLiteral("driver"), QStringLiteral("sqlite")},
                    {QStringLiteral("database"), dbPath},
                    {QStringLiteral("sql"), QStringLiteral("SELECT id FROM users;")},
                    {QStringLiteral("permission"), QStringLiteral("read_only")},
                }},
            });
        QVERIFY2(!selectResp.contains(QStringLiteral("error")),
                 qPrintable(QString::fromUtf8(QJsonDocument(selectResp).toJson(QJsonDocument::Compact))));
        QCOMPARE(selectResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("verdict")).toString(),
                 QStringLiteral("ready"));

        // 3. Verify syntax error -> blocked
        const QJsonObject badResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("cp-2")},
                {QStringLiteral("method"), QStringLiteral("worker.verify_change_plan")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("profileId"), QStringLiteral("conn-sqlite-1")},
                    {QStringLiteral("driver"), QStringLiteral("sqlite")},
                    {QStringLiteral("database"), dbPath},
                    {QStringLiteral("sql"), QStringLiteral("SELECT FROM WHERE;")},
                    {QStringLiteral("permission"), QStringLiteral("full_access")},
                }},
            });
        QCOMPARE(badResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("verdict")).toString(),
                 QStringLiteral("blocked"));

        // 4. Verify CREATE TABLE -> needs_approval with rollback SQL
        const QJsonObject createResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("cp-3")},
                {QStringLiteral("method"), QStringLiteral("worker.verify_change_plan")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("profileId"), QStringLiteral("conn-sqlite-1")},
                    {QStringLiteral("driver"), QStringLiteral("sqlite")},
                    {QStringLiteral("database"), dbPath},
                    {QStringLiteral("sql"), QStringLiteral("CREATE TABLE audit_log (id INT);")},
                    {QStringLiteral("permission"), QStringLiteral("full_access")},
                    {QStringLiteral("requireWriteConfirmation"), false},
                }},
            });
        const QJsonObject createResult = createResp.value(QStringLiteral("result")).toObject();
        QCOMPARE(createResult.value(QStringLiteral("verdict")).toString(), QStringLiteral("needs_approval"));
        QVERIFY(createResult.value(QStringLiteral("rollbackReversible")).toBool());

        // 5. Verify SemanticGraph RPC routes through the same live QuesailEngine instance
        const QJsonObject scriptResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("sg-1")},
                {QStringLiteral("method"), QStringLiteral("engine.ingest_script")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("profileId"), QStringLiteral("conn-sqlite-1")},
                    {QStringLiteral("driver"), QStringLiteral("sqlite")},
                    {QStringLiteral("database"), dbPath},
                    {QStringLiteral("scriptId"), QStringLiteral("tab:users_report")},
                    {QStringLiteral("sql"), QStringLiteral("SELECT id FROM users;")},
                }},
            });
        QVERIFY(scriptResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("ok")).toBool());

        const QJsonObject statsResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("sg-2")},
                {QStringLiteral("method"), QStringLiteral("engine.graph_stats")},
            });
        QVERIFY(statsResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("tableCount")).toInt() >= 1);
        QCOMPARE(statsResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("scriptCount")).toInt(), 1);

        const QJsonObject impactResp = sendRpcOverSocket(
            socket,
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), QStringLiteral("sg-3")},
                {QStringLiteral("method"), QStringLiteral("engine.impact")},
                {QStringLiteral("params"), QJsonObject{
                    {QStringLiteral("profileId"), QStringLiteral("conn-sqlite-1")},
                    {QStringLiteral("database"), dbPath},
                    {QStringLiteral("kind"), QStringLiteral("table")},
                    {QStringLiteral("name"), QStringLiteral("users")},
                }},
            });
        QVERIFY(impactResp.value(QStringLiteral("result")).toObject().value(QStringLiteral("scriptCount")).toInt() >= 1);

        server.stop();
    }
};

QTEST_MAIN(WorkerProtocolTest)
#include "worker_protocol_test.moc"
