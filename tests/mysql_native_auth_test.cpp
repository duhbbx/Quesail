#include "mysql_native_auth.hpp"
#include "quesail/database.hpp"

#include <QCryptographicHash>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTest>
#include <QThread>
#include <QUuid>

#include <array>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>

namespace {

constexpr quint32 kClientLongPassword = 0x00000001u;
constexpr quint32 kClientFoundRows = 0x00000002u;
constexpr quint32 kClientLongFlag = 0x00000004u;
constexpr quint32 kClientConnectWithDb = 0x00000008u;
constexpr quint32 kClientProtocol41 = 0x00000200u;
constexpr quint32 kClientTransactions = 0x00002000u;
constexpr quint32 kClientSecureConnection = 0x00008000u;
constexpr quint32 kClientPluginAuth = 0x00080000u;
constexpr quint32 kClientPluginAuthLenenc = 0x00200000u;

QByteArray generateNonZeroChallenge(int seedOffset) {
    QByteArray raw = QUuid::createUuid().toRfc4122() + QUuid::createUuid().toRfc4122();
    QByteArray challenge(20, 'A');
    for (int i = 0; i < 20; ++i) {
        const unsigned char byte = static_cast<unsigned char>(raw.at((i + seedOffset) % raw.size()));
        challenge[i] = static_cast<char>(0x21 + (byte % 90));
    }
    return challenge;
}

QByteArray wrapMySqlPacket(quint8 seqId, const QByteArray& payload) {
    QByteArray out;
    out.reserve(4 + payload.size());
    const quint32 len = static_cast<quint32>(payload.size());
    out.append(static_cast<char>(len & 0xffu));
    out.append(static_cast<char>((len >> 8) & 0xffu));
    out.append(static_cast<char>((len >> 16) & 0xffu));
    out.append(static_cast<char>(seqId));
    out.append(payload);
    return out;
}

bool readMySqlPacket(QTcpSocket& sock, quint8& seqIdOut, QByteArray& payloadOut) {
    QByteArray header;
    while (header.size() < 4) {
        if (sock.bytesAvailable() < 4 - header.size() && !sock.waitForReadyRead(3000))
            return false;
        header.append(sock.read(4 - header.size()));
    }
    const quint32 len = static_cast<quint8>(header[0]) |
                        (static_cast<quint32>(static_cast<quint8>(header[1])) << 8) |
                        (static_cast<quint32>(static_cast<quint8>(header[2])) << 16);
    seqIdOut = static_cast<quint8>(header[3]);
    payloadOut.clear();
    payloadOut.reserve(static_cast<int>(len));
    while (static_cast<quint32>(payloadOut.size()) < len) {
        if (sock.bytesAvailable() == 0 && !sock.waitForReadyRead(3000))
            return false;
        payloadOut.append(sock.read(static_cast<qint64>(len) - payloadOut.size()));
    }
    return true;
}

void appendLe16(QByteArray& buf, quint16 v) {
    buf.append(static_cast<char>(v & 0xffu));
    buf.append(static_cast<char>((v >> 8) & 0xffu));
}

void appendLe32(QByteArray& buf, quint32 v) {
    buf.append(static_cast<char>(v & 0xffu));
    buf.append(static_cast<char>((v >> 8) & 0xffu));
    buf.append(static_cast<char>((v >> 16) & 0xffu));
    buf.append(static_cast<char>((v >> 24) & 0xffu));
}

quint32 readLe32(const QByteArray& buf, int offset) {
    return static_cast<quint8>(buf[offset]) |
           (static_cast<quint32>(static_cast<quint8>(buf[offset + 1])) << 8) |
           (static_cast<quint32>(static_cast<quint8>(buf[offset + 2])) << 16) |
           (static_cast<quint32>(static_cast<quint8>(buf[offset + 3])) << 24);
}

QByteArray buildHandshakeV10(const QByteArray& challenge, const QByteArray& pluginName) {
    const quint32 caps = kClientLongPassword | kClientFoundRows | kClientLongFlag |
                         kClientConnectWithDb | kClientProtocol41 | kClientTransactions |
                         kClientSecureConnection | kClientPluginAuth | kClientPluginAuthLenenc;
    QByteArray payload;
    payload.append(char(10));                     // protocol version
    payload.append("8.0.36-quesail-test");        // server version
    payload.append(char(0));
    appendLe32(payload, 42);                      // connection id
    payload.append(challenge.left(8));            // auth-plugin-data-part-1
    payload.append(char(0));                      // filler
    appendLe16(payload, static_cast<quint16>(caps & 0xffffu));
    payload.append(char(45));                     // utf8mb4
    appendLe16(payload, 0x0002);                  // SERVER_STATUS_AUTOCOMMIT
    appendLe16(payload, static_cast<quint16>((caps >> 16) & 0xffffu));
    payload.append(char(21));                     // length of combined auth-plugin-data
    payload.append(QByteArray(10, char(0)));      // reserved
    payload.append(challenge.mid(8, 12));         // auth-plugin-data-part-2 (12 bytes)
    payload.append(char(0));                      // trailing NUL
    payload.append(pluginName);
    payload.append(char(0));
    return wrapMySqlPacket(0, payload);
}

QByteArray buildAuthSwitchRequest(const QByteArray& pluginName, const QByteArray& challenge) {
    QByteArray payload;
    payload.append(char(0xfe));
    payload.append(pluginName);
    payload.append(char(0));
    payload.append(challenge.left(20));
    payload.append(char(0));
    return wrapMySqlPacket(2, payload);
}

QByteArray buildOkPacket(quint8 seqId) {
    QByteArray payload;
    payload.append(char(0x00)); // OK header
    payload.append(char(0x00)); // affected rows = 0
    payload.append(char(0x00)); // last insert id = 0
    appendLe16(payload, 0x0002); // SERVER_STATUS_AUTOCOMMIT
    appendLe16(payload, 0x0000); // warnings
    return wrapMySqlPacket(seqId, payload);
}

bool extractHandshakeAuthResponse(const QByteArray& payload, QByteArray& authOut, QString& pluginOut) {
    if (payload.size() < 34)
        return false;
    const quint32 clientFlags = readLe32(payload, 0);
    int pos = 32; // flags(4) + max_packet(4) + charset(1) + reserved(23)
    const int userEnd = payload.indexOf('\0', pos);
    if (userEnd < 0)
        return false;
    pos = userEnd + 1;

    if (pos >= payload.size())
        return false;

    if (clientFlags & kClientPluginAuthLenenc) {
        const quint8 first = static_cast<quint8>(payload[pos++]);
        int authLen = 0;
        if (first < 0xfb) {
            authLen = first;
        } else if (first == 0xfc && pos + 2 <= payload.size()) {
            authLen = static_cast<quint8>(payload[pos]) |
                      (static_cast<int>(static_cast<quint8>(payload[pos + 1])) << 8);
            pos += 2;
        } else {
            return false;
        }
        if (pos + authLen > payload.size())
            return false;
        authOut = payload.mid(pos, authLen);
        pos += authLen;
    } else if (clientFlags & kClientSecureConnection) {
        const int authLen = static_cast<quint8>(payload[pos++]);
        if (pos + authLen > payload.size())
            return false;
        authOut = payload.mid(pos, authLen);
        pos += authLen;
    } else {
        const int authEnd = payload.indexOf('\0', pos);
        if (authEnd < 0)
            return false;
        authOut = payload.mid(pos, authEnd - pos);
        pos = authEnd + 1;
    }

    if ((clientFlags & kClientConnectWithDb) && pos < payload.size()) {
        const int dbEnd = payload.indexOf('\0', pos);
        if (dbEnd < 0)
            return false;
        pos = dbEnd + 1;
    }
    if ((clientFlags & kClientPluginAuth) && pos < payload.size()) {
        const int plugEnd = payload.indexOf('\0', pos);
        pluginOut = QString::fromUtf8(plugEnd >= 0 ? payload.mid(pos, plugEnd - pos) : payload.mid(pos));
    }
    return true;
}

struct MockAuthResult {
    bool accepted = false;
    QString error;
    QString clientPlugin;
    QByteArray clientToken;
};

class MockMySqlServer {
public:
    MockMySqlServer(QByteArray initialPlugin, QByteArray initialChallenge,
                    bool sendAuthSwitch, QByteArray switchChallenge,
                    QByteArray expectedToken)
        : initialPlugin_(std::move(initialPlugin)),
          initialChallenge_(std::move(initialChallenge)),
          sendAuthSwitch_(sendAuthSwitch),
          switchChallenge_(std::move(switchChallenge)),
          expectedToken_(std::move(expectedToken)) {
        std::promise<quint16> portPromise;
        auto portFuture = portPromise.get_future();
        thread_.reset(QThread::create([this, p = std::move(portPromise)]() mutable {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                result_.error = server.errorString();
                p.set_value(0);
                return;
            }
            p.set_value(server.serverPort());
            if (!server.waitForNewConnection(5000)) {
                result_.error = QStringLiteral("Timed out waiting for client connection");
                return;
            }
            std::unique_ptr<QTcpSocket> client(server.nextPendingConnection());
            if (!client) {
                result_.error = QStringLiteral("Missing pending socket");
                return;
            }
            client->write(buildHandshakeV10(initialChallenge_, initialPlugin_));
            if (!client->waitForBytesWritten(3000)) {
                result_.error = QStringLiteral("Failed writing handshake");
                return;
            }

            quint8 seq = 0;
            QByteArray resp;
            if (!readMySqlPacket(*client, seq, resp)) {
                result_.error = QStringLiteral("Failed reading HandshakeResponse41");
                return;
            }

            QByteArray token;
            if (!extractHandshakeAuthResponse(resp, token, result_.clientPlugin)) {
                result_.error = QStringLiteral("Malformed HandshakeResponse41");
                return;
            }

            if (sendAuthSwitch_) {
                client->write(buildAuthSwitchRequest("mysql_native_password", switchChallenge_));
                if (!client->waitForBytesWritten(3000)) {
                    result_.error = QStringLiteral("Failed writing AuthSwitchRequest");
                    return;
                }
                if (!readMySqlPacket(*client, seq, token)) {
                    result_.error = QStringLiteral("Failed reading AuthSwitchResponse");
                    return;
                }
                result_.clientToken = token;
                result_.accepted = (token == expectedToken_);
                client->write(buildOkPacket(static_cast<quint8>(seq + 1)));
            } else {
                result_.clientToken = token;
                result_.accepted = (token == expectedToken_);
                client->write(buildOkPacket(static_cast<quint8>(seq + 1)));
            }
            client->waitForBytesWritten(3000);
            client->waitForDisconnected(1000);
        }));
        thread_->start();
        port_ = portFuture.get();
    }

    ~MockMySqlServer() {
        if (thread_)
            thread_->wait(5000);
    }

    quint16 port() const { return port_; }
    MockAuthResult waitResult() {
        if (thread_)
            thread_->wait(5000);
        return result_;
    }

private:
    QByteArray initialPlugin_;
    QByteArray initialChallenge_;
    bool sendAuthSwitch_ = false;
    QByteArray switchChallenge_;
    QByteArray expectedToken_;
    quint16 port_ = 0;
    MockAuthResult result_;
    std::unique_ptr<QThread> thread_;
};

quesail::ConnectionProfile makeMySqlProfile(quint16 port, const QString& secret) {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::MySQL;
    p.host = QStringLiteral("127.0.0.1");
    p.port = port;
    p.user = QStringLiteral("quesail_test");
    p.password = secret;
    p.tls = false;
    p.readOnly = false;
    p.advanced.connectTimeout = 5;
    p.advanced.readTimeout = 5;
    p.advanced.writeTimeout = 5;
    return p;
}

}  // namespace

class MySqlNativeAuthTest final : public QObject {
    Q_OBJECT

private slots:
    void testScrambleFormulaAndEdgeCases() {
        const QByteArray secret = QUuid::createUuid().toString(QUuid::WithoutBraces).toUtf8();
        const QByteArray challenge = generateNonZeroChallenge(3);

        std::array<unsigned char, quesail::kMySqlNativePasswordScrambleLength> out{};
        QVERIFY(quesail::computeMySqlNativePasswordScramble(
            reinterpret_cast<const unsigned char*>(secret.constData()),
            static_cast<std::size_t>(secret.size()),
            reinterpret_cast<const unsigned char*>(challenge.constData()),
            static_cast<std::size_t>(challenge.size()),
            out));

        // Server-side MySQL 4.1 verification:
        // candidate_stage1 = token XOR SHA1(challenge || stage2)
        // verify SHA1(candidate_stage1) == stage2
        const QByteArray stage1 = QCryptographicHash::hash(secret, QCryptographicHash::Sha1);
        const QByteArray stage2 = QCryptographicHash::hash(stage1, QCryptographicHash::Sha1);
        const QByteArray expectedPad = QCryptographicHash::hash(challenge + stage2, QCryptographicHash::Sha1);
        QByteArray recoveredStage1(20, '\0');
        for (int i = 0; i < 20; ++i)
            recoveredStage1[i] = static_cast<char>(out[i] ^ static_cast<unsigned char>(expectedPad[i]));
        QCOMPARE(QCryptographicHash::hash(recoveredStage1, QCryptographicHash::Sha1), stage2);

        // Edge cases: null / short challenge rejected safely.
        QVERIFY(!quesail::computeMySqlNativePasswordScramble(
            reinterpret_cast<const unsigned char*>(secret.constData()),
            static_cast<std::size_t>(secret.size()),
            nullptr, 20, out));
        QVERIFY(!quesail::computeMySqlNativePasswordScramble(
            reinterpret_cast<const unsigned char*>(secret.constData()),
            static_cast<std::size_t>(secret.size()),
            reinterpret_cast<const unsigned char*>(challenge.constData()),
            19, out));
    }

    void testDirectNativePasswordHandshake() {
        const QString secret = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QByteArray challenge = generateNonZeroChallenge(7);
        std::array<unsigned char, quesail::kMySqlNativePasswordScrambleLength> expected{};
        const QByteArray secretUtf8 = secret.toUtf8();
        QVERIFY(quesail::computeMySqlNativePasswordScramble(
            reinterpret_cast<const unsigned char*>(secretUtf8.constData()),
            static_cast<std::size_t>(secretUtf8.size()),
            reinterpret_cast<const unsigned char*>(challenge.constData()),
            static_cast<std::size_t>(challenge.size()),
            expected));
        const QByteArray expectedBytes(reinterpret_cast<const char*>(expected.data()),
                                       static_cast<int>(expected.size()));

        MockMySqlServer server("mysql_native_password", challenge, false, {}, expectedBytes);
        QVERIFY2(server.port() > 0, "Mock MySQL server failed to bind");

        std::unique_ptr<quesail::Database> db;
        try {
            db = quesail::connectDatabase(makeMySqlProfile(server.port(), secret));
        } catch (const std::exception& ex) {
            QFAIL(qPrintable(QString("connectDatabase failed: %1").arg(QString::fromUtf8(ex.what()))));
        }
        QVERIFY(db != nullptr);
        db.reset();

        const MockAuthResult result = server.waitResult();
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.accepted);
        QCOMPARE(result.clientToken, expectedBytes);
    }

    void testAuthSwitchToNativePassword() {
        const QString secret = QUuid::createUuid().toString(QUuid::WithoutBraces);
        const QByteArray initialChallenge = generateNonZeroChallenge(11);
        const QByteArray switchChallenge = generateNonZeroChallenge(17);
        std::array<unsigned char, quesail::kMySqlNativePasswordScrambleLength> expected{};
        const QByteArray secretUtf8 = secret.toUtf8();
        QVERIFY(quesail::computeMySqlNativePasswordScramble(
            reinterpret_cast<const unsigned char*>(secretUtf8.constData()),
            static_cast<std::size_t>(secretUtf8.size()),
            reinterpret_cast<const unsigned char*>(switchChallenge.constData()),
            static_cast<std::size_t>(switchChallenge.size()),
            expected));
        const QByteArray expectedBytes(reinterpret_cast<const char*>(expected.data()),
                                       static_cast<int>(expected.size()));

        MockMySqlServer server("caching_sha2_password", initialChallenge, true,
                               switchChallenge, expectedBytes);
        QVERIFY2(server.port() > 0, "Mock MySQL server failed to bind");

        std::unique_ptr<quesail::Database> db;
        try {
            db = quesail::connectDatabase(makeMySqlProfile(server.port(), secret));
        } catch (const std::exception& ex) {
            QFAIL(qPrintable(QString("connectDatabase auth-switch failed: %1").arg(QString::fromUtf8(ex.what()))));
        }
        QVERIFY(db != nullptr);
        db.reset();

        const MockAuthResult result = server.waitResult();
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.accepted);
        QCOMPARE(result.clientToken, expectedBytes);
    }

    void testEmptyPasswordNativeHandshake() {
        const QByteArray challenge = generateNonZeroChallenge(23);
        MockMySqlServer server("mysql_native_password", challenge, false, {}, QByteArray{});
        QVERIFY2(server.port() > 0, "Mock MySQL server failed to bind");

        std::unique_ptr<quesail::Database> db;
        try {
            db = quesail::connectDatabase(makeMySqlProfile(server.port(), QString{}));
        } catch (const std::exception& ex) {
            QFAIL(qPrintable(QString("connectDatabase empty password failed: %1").arg(QString::fromUtf8(ex.what()))));
        }
        QVERIFY(db != nullptr);
        db.reset();

        const MockAuthResult result = server.waitResult();
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QVERIFY(result.accepted);
        QCOMPARE(result.clientToken.size(), 0);
    }
};

QTEST_MAIN(MySqlNativeAuthTest)
#include "mysql_native_auth_test.moc"
