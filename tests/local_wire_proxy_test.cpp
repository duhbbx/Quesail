// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_wire_proxy.hpp"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <cstdio>
#include <cstdlib>

using namespace quesail;

namespace {

int gFailures = 0;

void check(bool cond, const char *expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "FAIL line %d: %s\n", line, expr);
        ++gFailures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void appendU16Le(QByteArray &b, quint16 v) {
    b.append(static_cast<char>(v & 0xFF));
    b.append(static_cast<char>((v >> 8) & 0xFF));
}

void appendU16Be(QByteArray &b, quint16 v) {
    b.append(static_cast<char>((v >> 8) & 0xFF));
    b.append(static_cast<char>(v & 0xFF));
}

void appendU24Le(QByteArray &b, quint32 v) {
    b.append(static_cast<char>(v & 0xFF));
    b.append(static_cast<char>((v >> 8) & 0xFF));
    b.append(static_cast<char>((v >> 16) & 0xFF));
}

void appendU32Le(QByteArray &b, quint32 v) {
    b.append(static_cast<char>(v & 0xFF));
    b.append(static_cast<char>((v >> 8) & 0xFF));
    b.append(static_cast<char>((v >> 16) & 0xFF));
    b.append(static_cast<char>((v >> 24) & 0xFF));
}

void appendU32Be(QByteArray &b, quint32 v) {
    b.append(static_cast<char>((v >> 24) & 0xFF));
    b.append(static_cast<char>((v >> 16) & 0xFF));
    b.append(static_cast<char>((v >> 8) & 0xFF));
    b.append(static_cast<char>(v & 0xFF));
}

void appendUtf16Le(QByteArray &b, const QString &s) {
    for (int i = 0; i < s.size(); ++i)
        appendU16Le(b, s.at(i).unicode());
}

QByteArray makeMySqlPacket(quint8 seq, const QByteArray &payload) {
    QByteArray out;
    appendU24Le(out, static_cast<quint32>(payload.size()));
    out.append(static_cast<char>(seq));
    out.append(payload);
    return out;
}

QByteArray makePgPacket(char tag, const QByteArray &payload) {
    QByteArray out;
    out.append(tag);
    appendU32Be(out, static_cast<quint32>(payload.size() + 4));
    out.append(payload);
    return out;
}

QByteArray makeTdsPacket(quint8 type, quint8 status, const QByteArray &payload) {
    QByteArray out;
    out.append(static_cast<char>(type));
    out.append(static_cast<char>(status));
    appendU16Be(out, static_cast<quint16>(payload.size() + 8));
    out.append(QByteArray(4, '\0'));
    out.append(payload);
    return out;
}

QByteArray makeRespArray(const QStringList &args) {
    QByteArray out = "*" + QByteArray::number(args.size()) + "\r\n";
    for (int i = 0; i < args.size(); ++i) {
        const QByteArray raw = args.at(i).toUtf8();
        out += "$" + QByteArray::number(raw.size()) + "\r\n" + raw + "\r\n";
    }
    return out;
}

void testFingerprintAndNPlusOne() {
    const QString fp1 = normalizeSqlFingerprint(QStringLiteral("/* c */ SELECT * FROM users WHERE id = 42 AND name = 'alice' -- end"));
    const QString fp2 = normalizeSqlFingerprint(QStringLiteral("select  *  from users where id=999 and name='bob'"));
    CHECK(!fp1.isEmpty());
    CHECK(fp1 == fp2);
    CHECK(fp1.contains(QStringLiteral("?")));
    CHECK(!fp1.contains(QStringLiteral("42")));
    CHECK(!fp1.contains(QStringLiteral("ALICE")));

    const QString fpHex = normalizeSqlFingerprint(QStringLiteral("SELECT * FROM blob_t WHERE data = 0xDEADBEEF"));
    CHECK(fpHex == QStringLiteral("SELECT * FROM BLOB_T WHERE DATA = ?"));

    WireNPlusOneDetector detector(2000, 5, 500);
    for (int i = 0; i < 4; ++i) {
        bool flagged = false;
        const int count = detector.observe(fp1, QStringLiteral("SELECT * FROM users WHERE id = %1").arg(i), 1000 + i * 100, 1.5, &flagged);
        CHECK(count == i + 1);
        CHECK(!flagged);
    }
    bool flagged5 = false;
    const int count5 = detector.observe(fp1, QStringLiteral("SELECT * FROM users WHERE id = 5"), 1500, 3.0, &flagged5);
    CHECK(count5 == 5);
    CHECK(flagged5);

    const QVector<WireNPlusOneHotspot> hotspots = detector.hotspots();
    CHECK(hotspots.size() == 1);
    CHECK(hotspots.at(0).count == 5);
    CHECK(hotspots.at(0).maxMs >= 3.0);
}

void testMySqlDecoder() {
    WireProtocolSessionDecoder dec(1, WireProtocolKind::Auto);

    // COM_QUERY + ERR_Packet
    QByteArray qPayload;
    qPayload.append(char(0x03));
    qPayload.append("SELECT * FROM orders WHERE id = 7");
    CHECK(dec.feedClient(makeMySqlPacket(0, qPayload), 100).isEmpty());
    CHECK(dec.detectedProtocol() == WireProtocolKind::MySql);

    QByteArray errPayload;
    errPayload.append(char(0xFF));
    appendU16Le(errPayload, 1146);
    errPayload.append("#42S02Table 'orders' doesn't exist");
    const auto errEvents = dec.feedServer(makeMySqlPacket(1, errPayload), 125);
    CHECK(errEvents.size() == 1);
    CHECK(errEvents.at(0).command == QStringLiteral("COM_QUERY"));
    CHECK(errEvents.at(0).sqlText == QStringLiteral("SELECT * FROM orders WHERE id = 7"));
    CHECK(errEvents.at(0).isError);
    CHECK(errEvents.at(0).errorMessage.contains(QStringLiteral("1146")));
    CHECK(errEvents.at(0).durationMs == 25.0);

    // COM_STMT_PREPARE -> OK (stmt_id=42) -> COM_STMT_EXECUTE
    QByteArray prepPayload;
    prepPayload.append(char(0x16));
    prepPayload.append("SELECT name FROM users WHERE id = ?");
    dec.feedClient(makeMySqlPacket(0, prepPayload), 200);

    QByteArray prepOk;
    prepOk.append(char(0x00));
    appendU32Le(prepOk, 42);
    appendU16Le(prepOk, 1);
    appendU16Le(prepOk, 1);
    prepOk.append(char(0x00));
    appendU16Le(prepOk, 0);
    const auto prepEvents = dec.feedServer(makeMySqlPacket(1, prepOk), 205);
    CHECK(prepEvents.size() == 1);
    CHECK(prepEvents.at(0).command == QStringLiteral("COM_STMT_PREPARE"));

    QByteArray execPayload;
    execPayload.append(char(0x17));
    appendU32Le(execPayload, 42);
    execPayload.append(char(0x00));
    appendU32Le(execPayload, 1);
    execPayload.append(QByteArray::fromHex("0001030007"));
    dec.feedClient(makeMySqlPacket(0, execPayload), 300);

    QByteArray okPayload;
    okPayload.append(char(0x00));
    okPayload.append(QByteArray(4, '\0'));
    const auto execEvents = dec.feedServer(makeMySqlPacket(1, okPayload), 312);
    CHECK(execEvents.size() == 1);
    CHECK(execEvents.at(0).command == QStringLiteral("COM_STMT_EXECUTE"));
    CHECK(execEvents.at(0).sqlText == QStringLiteral("SELECT name FROM users WHERE id = ?"));
    CHECK(execEvents.at(0).paramsSummary.contains(QStringLiteral("stmt_id=42")));
}

void testPgDecoder() {
    WireProtocolSessionDecoder dec(2, WireProtocolKind::Auto);

    // SSLRequest -> 'N'
    QByteArray sslReq;
    appendU32Be(sslReq, 8);
    appendU32Be(sslReq, 80877103u);
    CHECK(dec.feedClient(sslReq, 10).isEmpty());
    CHECK(dec.detectedProtocol() == WireProtocolKind::PostgreSql);
    CHECK(dec.feedServer(QByteArray("N"), 11).isEmpty());

    // StartupMessage (v3.0)
    QByteArray startupBody;
    appendU32Be(startupBody, 196608u);
    startupBody.append("user\0postgres\0\0", 15);
    QByteArray startup;
    appendU32Be(startup, static_cast<quint32>(startupBody.size() + 4));
    startup.append(startupBody);
    dec.feedClient(startup, 15);

    // Simple Query 'Q' + ErrorResponse 'E' + ReadyForQuery 'Z'
    QByteArray qBody("SELECT * FROM missing_tbl\0", 26);
    dec.feedClient(makePgPacket('Q', qBody), 100);
    QByteArray errBody;
    errBody.append('C');
    errBody.append("42P01\0", 6);
    errBody.append('M');
    errBody.append("relation \"missing_tbl\" does not exist\0", 38);
    errBody.append('\0');
    CHECK(dec.feedServer(makePgPacket('E', errBody), 108).isEmpty());
    const auto qEvents = dec.feedServer(makePgPacket('Z', QByteArray("I")), 110);
    CHECK(qEvents.size() == 1);
    CHECK(qEvents.at(0).command == QStringLiteral("Query"));
    CHECK(qEvents.at(0).isError);
    CHECK(qEvents.at(0).errorMessage.contains(QStringLiteral("missing_tbl")));
    CHECK(qEvents.at(0).durationMs == 10.0);

    // Extended Query: Parse 'P' -> Bind 'B' (with param) -> Execute 'E' -> ReadyForQuery 'Z'
    QByteArray pBody;
    pBody.append("stmt1\0", 6);
    pBody.append("SELECT * FROM items WHERE sku = $1\0", 35);
    appendU16Be(pBody, 0);
    dec.feedClient(makePgPacket('P', pBody), 200);

    QByteArray bBody;
    bBody.append("p1\0", 3);
    bBody.append("stmt1\0", 6);
    appendU16Be(bBody, 0); // format count
    appendU16Be(bBody, 1); // param count
    appendU32Be(bBody, 7);
    bBody.append("SKU-123");
    dec.feedClient(makePgPacket('B', bBody), 201);

    QByteArray eBody;
    eBody.append("p1\0", 3);
    appendU32Be(eBody, 0);
    dec.feedClient(makePgPacket('E', eBody), 202);

    const auto extEvents = dec.feedServer(makePgPacket('Z', QByteArray("I")), 220);
    CHECK(extEvents.size() == 1);
    CHECK(extEvents.at(0).command == QStringLiteral("Execute"));
    CHECK(extEvents.at(0).sqlText == QStringLiteral("SELECT * FROM items WHERE sku = $1"));
    CHECK(extEvents.at(0).paramsSummary.contains(QStringLiteral("SKU-123")));
}

void testTdsDecoder() {
    WireProtocolSessionDecoder dec(3, WireProtocolKind::Auto);

    // Build ALL_HEADERS with transaction descriptor (type=2, length=18, total=22)
    QByteArray allHeaders;
    appendU32Le(allHeaders, 22);
    appendU32Le(allHeaders, 18);
    appendU16Le(allHeaders, 2);
    allHeaders.append(QByteArray(12, '\0'));

    QByteArray sqlPayload = allHeaders;
    appendUtf16Le(sqlPayload, QStringLiteral("SELECT TOP 5 * FROM accounts"));
    dec.feedClient(makeTdsPacket(0x01, 0x01, sqlPayload), 500);
    CHECK(dec.detectedProtocol() == WireProtocolKind::SqlServerTds);

    // Server TABULAR_RESULT with ERROR token (0xAA)
    const QString errText = QStringLiteral("Invalid object name 'accounts'.");
    QByteArray errTokenBody;
    appendU32Le(errTokenBody, 208); // msg number
    errTokenBody.append(char(1));   // state
    errTokenBody.append(char(16));  // class
    appendU16Le(errTokenBody, static_cast<quint16>(errText.size()));
    appendUtf16Le(errTokenBody, errText);
    errTokenBody.append(char(0)); // serverNameLen
    errTokenBody.append(char(0)); // procNameLen
    appendU32Le(errTokenBody, 1); // line number

    QByteArray srvPayload;
    srvPayload.append(char(0xAA));
    appendU16Le(srvPayload, static_cast<quint16>(errTokenBody.size()));
    srvPayload.append(errTokenBody);

    const auto events = dec.feedServer(makeTdsPacket(0x04, 0x01, srvPayload), 540);
    CHECK(events.size() == 1);
    CHECK(events.at(0).command == QStringLiteral("SQL_BATCH"));
    CHECK(events.at(0).sqlText == QStringLiteral("SELECT TOP 5 * FROM accounts"));
    CHECK(events.at(0).isError);
    CHECK(events.at(0).errorMessage.contains(QStringLiteral("208")));
    CHECK(events.at(0).errorMessage.contains(QStringLiteral("Invalid object name")));
}

void testHttpSqlDecoder() {
    WireProtocolSessionDecoder dec(4, WireProtocolKind::Auto);

    const QByteArray getReq =
        "GET /?query=SELECT+count%28%2A%29+FROM+events HTTP/1.1\r\nHost: localhost\r\n\r\n";
    dec.feedClient(getReq, 100);
    CHECK(dec.detectedProtocol() == WireProtocolKind::HttpSql);
    const QByteArray okResp = "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\n42";
    const auto ev1 = dec.feedServer(okResp, 115);
    CHECK(ev1.size() == 1);
    CHECK(ev1.at(0).command == QStringLiteral("GET"));
    CHECK(ev1.at(0).sqlText == QStringLiteral("SELECT count(*) FROM events"));
    CHECK(!ev1.at(0).isError);

    const QByteArray body = "query=SELECT+1+FROM+bad_table";
    const QByteArray postReq =
        "POST / HTTP/1.1\r\nContent-Length: " + QByteArray::number(body.size()) + "\r\n\r\n" + body;
    dec.feedClient(postReq, 200);
    const QByteArray errBody = "Code: 60. Table bad_table does not exist";
    const QByteArray errResp =
        "HTTP/1.1 500 Internal Server Error\r\nContent-Length: " + QByteArray::number(errBody.size()) +
        "\r\n\r\n" + errBody;
    const auto ev2 = dec.feedServer(errResp, 230);
    CHECK(ev2.size() == 1);
    CHECK(ev2.at(0).command == QStringLiteral("POST"));
    CHECK(ev2.at(0).sqlText == QStringLiteral("SELECT 1 FROM bad_table"));
    CHECK(ev2.at(0).isError);
    CHECK(ev2.at(0).errorMessage.contains(QStringLiteral("500")));
}

void testRedisDecoderAndRedaction() {
    WireProtocolSessionDecoder dec(5, WireProtocolKind::Auto);

    dec.feedClient(makeRespArray(QStringList{QStringLiteral("AUTH"), QStringLiteral("super-secret-pw")}), 10);
    CHECK(dec.detectedProtocol() == WireProtocolKind::RedisResp);
    const auto authEv = dec.feedServer(QByteArray("+OK\r\n"), 12);
    CHECK(authEv.size() == 1);
    CHECK(authEv.at(0).sqlText == QStringLiteral("AUTH ***"));
    CHECK(!authEv.at(0).sqlText.contains(QStringLiteral("super-secret-pw")));

    dec.feedClient(makeRespArray(QStringList{QStringLiteral("HELLO"), QStringLiteral("3"),
                                             QStringLiteral("AUTH"), QStringLiteral("admin"),
                                             QStringLiteral("top-secret-99")}),
                   20);
    const auto helloEv = dec.feedServer(QByteArray("-ERR invalid password\r\n"), 25);
    CHECK(helloEv.size() == 1);
    CHECK(helloEv.at(0).sqlText == QStringLiteral("HELLO 3 AUTH admin ***"));
    CHECK(!helloEv.at(0).sqlText.contains(QStringLiteral("top-secret-99")));
    CHECK(helloEv.at(0).isError);
    CHECK(helloEv.at(0).errorMessage.contains(QStringLiteral("invalid password")));

    dec.feedClient(makeRespArray(QStringList{QStringLiteral("SET"), QStringLiteral("k1"), QStringLiteral("v1")}), 30);
    const auto setEv = dec.feedServer(QByteArray("+OK\r\n"), 33);
    CHECK(setEv.size() == 1);
    CHECK(setEv.at(0).command == QStringLiteral("SET"));
    CHECK(setEv.at(0).sqlText == QStringLiteral("SET k1 v1"));
}

void testLoopbackProxyEndToEnd() {
    QTcpServer mockServer;
    CHECK(mockServer.listen(QHostAddress::LocalHost, 0));
    const quint16 mockPort = mockServer.serverPort();

    QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&mockServer] {
        QTcpSocket *srv = mockServer.nextPendingConnection();
        QObject::connect(srv, &QTcpSocket::readyRead, srv, [srv] {
            const QByteArray in = srv->readAll();
            if (in.contains("AUTH"))
                srv->write("+OK\r\n");
            else if (in.contains("GET"))
                srv->write("$5\r\nhello\r\n");
        });
    });

    LocalWireProxyServer proxy;
    bool started = false;
    quint16 boundPort = 0;
    QVector<WireCaptureEvent> captured;

    QObject::connect(&proxy, &LocalWireProxyServer::statusChanged, &proxy,
                     [&started, &boundPort](bool running, quint16 port, const QString &) {
                         if (running) {
                             started = true;
                             boundPort = port;
                         }
                     });
    QObject::connect(&proxy, &LocalWireProxyServer::eventsBatch, &proxy,
                     [&captured](const QVector<WireCaptureEvent> &events) {
                         for (int i = 0; i < events.size(); ++i)
                             captured.append(events.at(i));
                     });

    WireProxyConfig cfg;
    cfg.listenHost = QStringLiteral("127.0.0.1");
    cfg.listenPort = 0;
    cfg.upstreamHost = QStringLiteral("127.0.0.1");
    cfg.upstreamPort = mockPort;
    cfg.protocol = WireProtocolKind::Auto;
    proxy.start(cfg);

    QElapsedTimer timer;
    timer.start();
    while (!started && timer.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    CHECK(started);
    CHECK(boundPort > 0);

    QTcpSocket client;
    client.connectToHost(QHostAddress::LocalHost, boundPort);
    timer.restart();
    while (client.state() != QAbstractSocket::ConnectedState && timer.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    CHECK(client.state() == QAbstractSocket::ConnectedState);

    client.write(makeRespArray(QStringList{QStringLiteral("AUTH"), QStringLiteral("leak-me-not")}));
    client.flush();
    QByteArray reply;
    timer.restart();
    while (!reply.contains("+OK\r\n") && timer.elapsed() < 3000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        reply += client.readAll();
    }
    CHECK(reply.contains("+OK\r\n"));

    client.write(makeRespArray(QStringList{QStringLiteral("GET"), QStringLiteral("greeting")}));
    client.flush();
    timer.restart();
    while (!reply.contains("hello") && timer.elapsed() < 3000) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        reply += client.readAll();
    }
    CHECK(reply.contains("$5\r\nhello\r\n"));

    timer.restart();
    while (captured.size() < 2 && timer.elapsed() < 3000)
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);

    CHECK(captured.size() == 2);
    if (captured.size() >= 2) {
        CHECK(captured.at(0).sqlText == QStringLiteral("AUTH ***"));
        CHECK(!captured.at(0).sqlText.contains(QStringLiteral("leak-me-not")));
        CHECK(captured.at(1).sqlText == QStringLiteral("GET greeting"));
    }

    client.close();
    proxy.stop();
    QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
}

} // namespace

int main(int argc, char **argv) {
    QCoreApplication app(argc, argv);
    testFingerprintAndNPlusOne();
    testMySqlDecoder();
    testPgDecoder();
    testTdsDecoder();
    testHttpSqlDecoder();
    testRedisDecoderAndRedaction();
    testLoopbackProxyEndToEnd();

    if (gFailures > 0) {
        std::fprintf(stderr, "local_wire_proxy_test FAILED (%d failures)\n", gFailures);
        return EXIT_FAILURE;
    }
    std::printf("local_wire_proxy_test PASSED\n");
    return EXIT_SUCCESS;
}
