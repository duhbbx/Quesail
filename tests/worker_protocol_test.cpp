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
};

QTEST_MAIN(WorkerProtocolTest)
#include "worker_protocol_test.moc"
