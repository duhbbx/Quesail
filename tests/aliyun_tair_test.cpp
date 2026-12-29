// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/tair_support.hpp"

#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QDir>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>
#include <atomic>
#include <memory>

using namespace quesail;

namespace {

// Minimal RESP2 mock server simulating an Aliyun Tair 5.0 Proxy endpoint.
class MockTairServer final : public QObject {
    Q_OBJECT
public:
    explicit MockTairServer(QObject *parent = nullptr) : QObject(parent), server_(this) {
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *sock = server_.nextPendingConnection()) {
                connect(sock, &QTcpSocket::readyRead, this, [this, sock] { onReadyRead(sock); });
                connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
            }
        });
    }

    bool start() { return server_.listen(QHostAddress::LocalHost, 0); }
    quint16 port() const { return server_.serverPort(); }
    void stop() { server_.close(); }
    std::atomic<int> twoArgAuthCount{0};
    std::atomic<int> singleArgAuthCount{0};
    std::atomic<int> clusterSlotsCount{0};
    std::atomic<int> evalPexpireFallbackCount{0};
    QStringList recordedVerbs;
    QMutex recordMutex;

private:
    static bool tryParseRespArray(QByteArray &buf, QVector<QByteArray> &argsOut) {
        if (buf.isEmpty())
            return false;
        if (buf.at(0) != '*')
            return false;
        const int firstCrLf = buf.indexOf("\r\n");
        if (firstCrLf < 0)
            return false;
        bool ok = false;
        const int count = buf.mid(1, firstCrLf - 1).toInt(&ok);
        if (!ok || count < 0)
            return false;
        int pos = firstCrLf + 2;
        QVector<QByteArray> args;
        args.reserve(count);
        for (int i = 0; i < count; ++i) {
            if (pos >= buf.size() || buf.at(pos) != '$')
                return false;
            const int lenCrLf = buf.indexOf("\r\n", pos);
            if (lenCrLf < 0)
                return false;
            const int len = buf.mid(pos + 1, lenCrLf - pos - 1).toInt(&ok);
            if (!ok || len < 0)
                return false;
            pos = lenCrLf + 2;
            if (pos + len + 2 > buf.size())
                return false;
            args.push_back(buf.mid(pos, len));
            pos += len + 2;
        }
        buf.remove(0, pos);
        argsOut = std::move(args);
        return true;
    }

    static QByteArray bulk(const QByteArray &s) {
        return '$' + QByteArray::number(s.size()) + "\r\n" + s + "\r\n";
    }

    void onReadyRead(QTcpSocket *sock) {
        QByteArray &buf = buffers_[sock];
        buf.append(sock->readAll());
        QVector<QByteArray> args;
        while (tryParseRespArray(buf, args)) {
            if (args.isEmpty())
                continue;
            const QByteArray verb = args.at(0).toUpper();
            {
                QMutexLocker locker(&recordMutex);
                recordedVerbs.append(QString::fromLatin1(verb));
            }
            QByteArray resp;
            if (verb == "AUTH") {
                if (args.size() == 3) {
                    ++twoArgAuthCount;
                    resp = "-ERR wrong number of arguments for 'auth' command\r\n";
                } else if (args.size() == 2 && args.at(1) == "acct:secret") {
                    ++singleArgAuthCount;
                    resp = "+OK\r\n";
                } else {
                    resp = "-ERR invalid password\r\n";
                }
            } else if (verb == "INFO") {
                resp = bulk("redis_version:5.0.14\r\nredis_mode:cluster\r\ntair_version:2.3.1\r\n");
            } else if (verb == "MODULE" && args.size() >= 2 && args.at(1).toUpper() == "LIST") {
                resp = "*4\r\n"
                       "*2\r\n" + bulk("name") + bulk("exstrtype") +
                       "*2\r\n" + bulk("name") + bulk("tairhash-") +
                       "*2\r\n" + bulk("name") + bulk("tairzset_") +
                       "*2\r\n" + bulk("name") + bulk("TairDoc--");
            } else if (verb == "CLUSTER" && args.size() >= 2 && args.at(1).toUpper() == "SLOTS") {
                ++clusterSlotsCount;
                resp = "-ERR unknown command 'CLUSTER'\r\n";
            } else if (verb == "TYPE" && args.size() == 2) {
                const QByteArray k = args.at(1);
                if (k == "k_str") resp = "+exstrtype\r\n";
                else if (k == "k_doc") resp = "+TairDoc--\r\n";
                else if (k == "k_hash") resp = "+tairhash-\r\n";
                else if (k == "k_zset") resp = "+tairzset_\r\n";
                else if (k == "k_gis") resp = "+tairgis--\r\n";
                else resp = "+none\r\n";
            } else if (verb == "PTTL") {
                resp = ":-1\r\n";
            } else if (verb == "EXISTS") {
                resp = ":0\r\n";
            } else if (verb == "EXGET") {
                resp = "*2\r\n" + bulk("hello") + ":42\r\n";
            } else if (verb == "EXSET") {
                resp = "+OK\r\n";
            } else if (verb == "JSON.GET") {
                resp = bulk("{\"a\":1}");
            } else if (verb == "JSON.SET") {
                resp = "+OK\r\n";
            } else if (verb == "EXHLEN") {
                resp = ":1\r\n";
            } else if (verb == "EXHSCAN") {
                resp = "*2\r\n" + bulk("0") + "*2\r\n" + bulk("f1") + bulk("v1");
            } else if (verb == "EXHTTL") {
                resp = ":120\r\n";
            } else if (verb == "EXHVER") {
                resp = ":7\r\n";
            } else if (verb == "EXHSET") {
                resp = ":1\r\n";
            } else if (verb == "EXHDEL") {
                resp = ":1\r\n";
            } else if (verb == "EXZCARD") {
                resp = ":1\r\n";
            } else if (verb == "EXZRANGE") {
                resp = "*2\r\n" + bulk("m1") + bulk("1.5");
            } else if (verb == "EXZADD") {
                resp = ":1\r\n";
            } else if (verb == "EXZREM") {
                resp = ":1\r\n";
            } else if (verb == "GIS.ADD") {
                resp = ":1\r\n";
            } else if (verb == "GIS.DEL") {
                resp = ":1\r\n";
            } else if (verb == "BF.ADD") {
                resp = ":1\r\n";
            } else if (verb == "TR.SETBIT") {
                resp = ":0\r\n";
            } else if (verb == "CPC.UPDATE") {
                resp = "+OK\r\n";
            } else if (verb == "EVAL") {
                if (args.size() >= 2 && args.at(1).contains("PEXPIRETIME")) {
                    ++evalPexpireFallbackCount;
                    resp = "-ERR Error running script: unknown command 'PEXPIRETIME'\r\n";
                } else {
                    resp = ":1\r\n";
                }
            } else if (verb == "PING") {
                resp = "+PONG\r\n";
            } else {
                resp = "-ERR unknown command\r\n";
            }
            sock->write(resp);
        }
        sock->flush();
    }

    QTcpServer server_;
    QHash<QTcpSocket *, QByteArray> buffers_;
};

} // namespace

class AliyunTairTest final : public QObject {
    Q_OBJECT

private slots:
    void typeRegistrationAndVersionDetection() {
        QVERIFY(isRedisFamily(DatabaseKind::AliyunTair));
        QCOMPARE(databaseKindKey(DatabaseKind::AliyunTair), QStringLiteral("aliyun_tair"));
        QCOMPARE(databaseKindName(DatabaseKind::AliyunTair), QStringLiteral("阿里云 Tair"));
        QCOMPARE(detectVersion(DatabaseKind::AliyunTair, QStringLiteral("5.0.14")), DatabaseVersion::Redis5);
        QCOMPARE(detectVersion(DatabaseKind::AliyunTair, QStringLiteral("6.2.10")), DatabaseVersion::Redis6);
        QCOMPARE(detectVersion(DatabaseKind::Redis, QStringLiteral("5.0.14")), DatabaseVersion::Redis5);
    }

    void moduleTypesCommandsAndAuthHelpers() {
        QCOMPARE(int(tairModuleTypes().size()), 11);
        QVERIFY(isTairModuleType("exstrtype"));
        QVERIFY(isTairModuleType("TairDoc--"));
        QVERIFY(isTairModuleType("tairhash-"));
        QVERIFY(isTairModuleType("tairzset_"));
        QVERIFY(isTairModuleType("tairbloom"));
        QVERIFY(isTairModuleType("tairgis--"));
        QVERIFY(isTairModuleType("tairroari"));
        QVERIFY(isTairModuleType("taircpc--"));
        QVERIFY(isTairModuleType("tairts---"));
        QVERIFY(isTairModuleType("tairsearc"));
        QVERIFY(isTairModuleType("tairvecto"));
        QVERIFY(!isTairModuleType("string"));

        QCOMPARE(tairModuleDisplayName(QStringLiteral("exstrtype")), QStringLiteral("TairString"));
        QCOMPARE(tairModuleDisplayName(QStringLiteral("TairDoc--")), QStringLiteral("TairDoc"));
        QVERIFY(isTairTextPreviewType(QStringLiteral("exstrtype")));
        QVERIFY(isTairTextPreviewType(QStringLiteral("TairDoc--")));
        QVERIFY(!isTairTextPreviewType(QStringLiteral("tairhash-")));

        // Edit kinds & multi-dimensional score validation
        QVERIFY(isTairEditKind(RedisEditKind::TairString));
        QVERIFY(isTairEditKind(RedisEditKind::TairHashField));
        QVERIFY(isTairEditKind(RedisEditKind::TairZsetMember));
        QVERIFY(isTairEditKind(RedisEditKind::TairDoc));
        QVERIFY(isTairEditKind(RedisEditKind::TairGisField));
        QVERIFY(isTairEditKind(RedisEditKind::TairBloomItem));
        QVERIFY(isTairEditKind(RedisEditKind::TairRoaringBit));
        QVERIFY(isTairEditKind(RedisEditKind::TairCpcItem));
        QVERIFY(!isTairEditKind(RedisEditKind::String));
        QVERIFY(tairEditKindForRawType(QStringLiteral("TairDoc--")) == RedisEditKind::TairDoc);
        QVERIFY(isTairEditableType(QStringLiteral("tairhash-")));
        QVERIFY(isTairMemberRemovableType(QStringLiteral("tairhash-")));
        QVERIFY(isTairMemberRemovableType(QStringLiteral("tairzset_")));
        QVERIFY(isTairMemberRemovableType(QStringLiteral("tairgis--")));
        QVERIFY(!isTairMemberRemovableType(QStringLiteral("exstrtype")));
        QVERIFY(isValidTairZsetScore(QStringLiteral("1.5")));
        QVERIFY(isValidTairZsetScore(QStringLiteral("10#20.5#-3")));
        QVERIFY(!isValidTairZsetScore(QStringLiteral("")));
        QVERIFY(!isValidTairZsetScore(QStringLiteral("abc")));
        QVERIFY(!isValidTairZsetScore(QStringLiteral("10##20")));

        // Read-only classification
        QVERIFY(isRedisReadCommand({"EXGET", "k"}));
        QVERIFY(isRedisReadCommand({"EXHGET", "k", "f"}));
        QVERIFY(isRedisReadCommand({"EXZRANGE", "k", "0", "10"}));
        QVERIFY(isRedisReadCommand({"JSON.GET", "k", "."}));
        QVERIFY(isRedisReadCommand({"BF.EXISTS", "k", "x"}));
        QVERIFY(isRedisReadCommand({"GIS.GETALL", "k"}));
        QVERIFY(isRedisReadCommand({"TR.BITCOUNT", "k"}));
        QVERIFY(isRedisReadCommand({"CPC.ESTIMATE", "k"}));
        QVERIFY(isRedisReadCommand({"EXTS.S.GET", "k"}));
        QVERIFY(isRedisReadCommand({"TFT.SEARCH", "k", "q"}));
        QVERIFY(isRedisReadCommand({"TVS.KNNSEARCH", "k", "3", "v"}));
        QVERIFY(!isRedisReadCommand({"EXSET", "k", "v"}));
        QVERIFY(!isRedisReadCommand({"EXHSET", "k", "f", "v"}));
        QVERIFY(!isRedisReadCommand({"EXZADD", "k", "1", "m"}));
        QVERIFY(!isRedisReadCommand({"JSON.SET", "k", ".", "{}"}));
        QVERIFY(!isRedisReadCommand({"BF.ADD", "k", "x"}));
        QVERIFY(!isRedisReadCommand({"GIS.ADD", "k", "f", "POINT(0 0)"}));
        QVERIFY(!isRedisReadCommand({"TR.SETBIT", "k", "1", "1"}));
        QVERIFY(!isRedisReadCommand({"CPC.UPDATE", "k", "x"}));
        QVERIFY(!isRedisReadCommand({"EXTS.S.ADD", "k", "1", "2"}));

        QVERIFY(isTairKeyedCommand("EXGET"));
        QVERIFY(isTairKeyedCommand("JSON.GET"));
        QVERIFY(isTairKeyedCommand("EXHSCAN"));
        QVERIFY(!isTairKeyedCommand("JSON.MGET"));
        QVERIFY(looksLikeTairOrProxyInfo("redis_version:5.0.14\r\ntair_version:2.3.1\r\n"));
        QVERIFY(shouldFallbackSingleArgAuth("-ERR wrong number of arguments for 'auth' command", DatabaseKind::Redis));
        QVERIFY(isClusterSlotsUnsupportedOnProxy("-ERR unknown command 'CLUSTER'"));
        QVERIFY(redisCommandNames().contains(QStringLiteral("EXGET")));
        QVERIFY(redisCommandNames().contains(QStringLiteral("JSON.GET")));
    }

    void loopbackTair5ProxyStandaloneAndClusterFallback() {
        auto *server = new MockTairServer();
        QVERIFY(server->start());

        QThread serverThread;
        server->moveToThread(&serverThread);
        serverThread.start();
        auto cleanup = qScopeGuard([&] {
            QMetaObject::invokeMethod(server, [server] { server->stop(); delete server; }, Qt::BlockingQueuedConnection);
            serverThread.quit();
            serverThread.wait(3000);
        });

        const auto runMode = [&](RedisMode mode) {
            ConnectionProfile p;
            p.driver = DatabaseKind::AliyunTair;
            p.host = QStringLiteral("127.0.0.1");
            p.port = int(server->port());
            p.tls = false;
            p.user = QStringLiteral("acct");
            p.password = QStringLiteral("secret");
            p.database = QStringLiteral("0");
            p.redis.mode = mode;

            auto db = connectDatabase(p);
            QVERIFY(db != nullptr);
            QCOMPARE(db->serverVersion(), QStringLiteral("5.0.14"));

            const auto cancel = std::make_shared<std::atomic_bool>(false);
            const auto strRes = db->redisPreview("k_str", QueryLimits{}, cancel, {});
            QVERIFY2(strRes.error.isEmpty(), qPrintable(strRes.error));
            QCOMPARE(strRes.redisType, QStringLiteral("exstrtype"));
            QCOMPARE(int(strRes.rows.size()), 1);
            QCOMPARE(strRes.rows.at(0).at(0).toString(), QStringLiteral("hello"));

            const auto docRes = db->redisPreview("k_doc", QueryLimits{}, cancel, {});
            QVERIFY2(docRes.error.isEmpty(), qPrintable(docRes.error));
            QCOMPARE(docRes.redisType, QStringLiteral("TairDoc--"));
            QCOMPARE(docRes.rows.at(0).at(0).toString(), QStringLiteral("{\"a\":1}"));

            const auto hashRes = db->redisPreview("k_hash", QueryLimits{}, cancel, {});
            QVERIFY2(hashRes.error.isEmpty(), qPrintable(hashRes.error));
            QCOMPARE(hashRes.columns, (QStringList{QStringLiteral("字段"), QStringLiteral("值"),
                                                   QStringLiteral("TTL (s)"), QStringLiteral("版本")}));
            QCOMPARE(hashRes.rows.at(0).at(0).toString(), QStringLiteral("f1"));
            QCOMPARE(hashRes.rows.at(0).at(1).toString(), QStringLiteral("v1"));
            QCOMPARE(hashRes.rows.at(0).at(2).toString(), QStringLiteral("120"));
            QCOMPARE(hashRes.rows.at(0).at(3).toString(), QStringLiteral("7"));
            QCOMPARE(int(hashRes.redisMembers.size()), 1);
            QVERIFY(hashRes.redisMembers.at(0).has_value());
            QCOMPARE(*hashRes.redisMembers.at(0), QByteArrayLiteral("f1"));

            const auto zsetRes = db->redisPreview("k_zset", QueryLimits{}, cancel, {});
            QVERIFY2(zsetRes.error.isEmpty(), qPrintable(zsetRes.error));
            QCOMPARE(zsetRes.rows.at(0).at(0).toString(), QStringLiteral("m1"));
            QCOMPARE(zsetRes.rows.at(0).at(1).toString(), QStringLiteral("1.5"));
            QCOMPARE(int(zsetRes.redisMembers.size()), 1);
            QCOMPARE(*zsetRes.redisMembers.at(0), QByteArrayLiteral("m1"));

            // Diagnostics: INFO reports tair_version & tair_modules; Cluster fallback reports Tair Proxy.
            RedisOperationRequest infoReq;
            infoReq.operation = RedisOperation::Info;
            const auto infoRes = db->redisOperation(infoReq, QueryLimits{}, cancel, {});
            QVERIFY2(infoRes.error.isEmpty(), qPrintable(infoRes.error));
            bool sawTairVersion = false;
            bool sawTairModules = false;
            for (int i = 0; i < int(infoRes.rows.size()); ++i) {
                const QString metric = infoRes.rows.at(i).at(1).toString();
                if (metric == QLatin1String("tair_version")) sawTairVersion = true;
                if (metric == QLatin1String("tair_modules")) {
                    sawTairModules = true;
                    QVERIFY(infoRes.rows.at(i).at(2).toString().contains(QLatin1String("tairhash-")));
                }
            }
            QVERIFY(sawTairVersion);
            QVERIFY(sawTairModules);

            if (mode == RedisMode::Cluster) {
                RedisOperationRequest topoReq;
                topoReq.operation = RedisOperation::Topology;
                const auto topoRes = db->redisOperation(topoReq, QueryLimits{}, cancel, {});
                QVERIFY2(topoRes.error.isEmpty(), qPrintable(topoRes.error));
                QCOMPARE(topoRes.rows.at(0).at(2).toString(), QStringLiteral("Tair Proxy"));
            }

            // Full CRUD across Tair modules
            const auto runCreate = [&](RedisEditKind kind, const QByteArray &k, const QByteArray &f,
                                       const QByteArray &v, const QByteArray &s, qint64 ttl = 0) {
                RedisOperationRequest req;
                req.operation = RedisOperation::Create;
                req.editKind = kind;
                req.keys = {k};
                req.field = f;
                req.value = v;
                req.score = s;
                req.fieldTtlSeconds = ttl;
                const auto res = db->redisOperation(req, QueryLimits{}, cancel, {});
                QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
                QCOMPARE(res.affectedRows, qint64(1));
            };
            runCreate(RedisEditKind::TairString, "ns", {}, "val", {}, 60);
            runCreate(RedisEditKind::TairHashField, "nh", "f1", "v1", {}, 30);
            runCreate(RedisEditKind::TairZsetMember, "nz", {}, "m1", "10#20");
            runCreate(RedisEditKind::TairDoc, "nd", {}, "{\"ok\":true}", {});
            runCreate(RedisEditKind::TairGisField, "ng", "p1", "POINT(1 2)", {});
            runCreate(RedisEditKind::TairBloomItem, "nb", {}, "item1", {});
            runCreate(RedisEditKind::TairRoaringBit, "nr", "42", "1", {});
            runCreate(RedisEditKind::TairCpcItem, "nc", {}, "u1", {});

            const auto runEdit = [&](RedisEditKind kind, const QByteArray &k, const QByteArray &f,
                                     const QByteArray &v, const QByteArray &s, qint64 ver = -1) {
                RedisOperationRequest req;
                req.operation = RedisOperation::Edit;
                req.editKind = kind;
                req.entries = {{k, QByteArrayLiteral("__tair_module__"), -1}};
                req.field = f;
                req.value = v;
                req.score = s;
                req.version = ver;
                const auto res = db->redisOperation(req, QueryLimits{}, cancel, {});
                QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
                QCOMPARE(res.affectedRows, qint64(1));
            };
            runEdit(RedisEditKind::TairString, "k_str", {}, "updated", {}, 42);
            runEdit(RedisEditKind::TairHashField, "k_hash", "f1", "v2", {});
            runEdit(RedisEditKind::TairZsetMember, "k_zset", {}, "m1", "10#99");
            runEdit(RedisEditKind::TairDoc, "k_doc", {}, "{\"ok\":2}", {});
            runEdit(RedisEditKind::TairGisField, "k_gis", "p1", "POINT(3 4)", {});
            runEdit(RedisEditKind::TairRoaringBit, "nr", "42", "0", {});

            const auto runRemoveMember = [&](RedisEditKind kind, const QByteArray &k, const QByteArray &f) {
                RedisOperationRequest req;
                req.operation = RedisOperation::RemoveMember;
                req.editKind = kind;
                req.entries = {{k, QByteArrayLiteral("__tair_module__"), -1}};
                req.field = f;
                const auto res = db->redisOperation(req, QueryLimits{}, cancel, {});
                QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
                QCOMPARE(res.affectedRows, qint64(1));
            };
            runRemoveMember(RedisEditKind::TairHashField, "k_hash", "f1");
            runRemoveMember(RedisEditKind::TairZsetMember, "k_zset", "m1");
            runRemoveMember(RedisEditKind::TairGisField, "k_gis", "p1");

            // Redis 5.0 / Tair 5.0 PEXPIRETIME fallback for Expire & Remove
            RedisOperationRequest expReq;
            expReq.operation = RedisOperation::Expire;
            expReq.entries = {{"k_plain", QByteArrayLiteral("dumpbytes"), -1}};
            expReq.number = 5000;
            const auto expRes = db->redisOperation(expReq, QueryLimits{}, cancel, {});
            QVERIFY2(expRes.error.isEmpty(), qPrintable(expRes.error));
            QCOMPARE(expRes.affectedRows, qint64(1));
        };

        // Both Standalone (ignoring redis_mode:cluster) and Cluster (fallback to Proxy) succeed!
        runMode(RedisMode::Standalone);
        runMode(RedisMode::Cluster);

        QVERIFY(server->twoArgAuthCount.load() >= 2);
        QVERIFY(server->singleArgAuthCount.load() >= 2);
        QVERIFY(server->clusterSlotsCount.load() >= 1);
        QVERIFY(server->evalPexpireFallbackCount.load() >= 2);
    }

    void iconAssetsRegistered() {
        const QDir repoRoot = QFileInfo(QStringLiteral(__FILE__)).dir();
        QVERIFY(QFile::exists(repoRoot.filePath(QStringLiteral("../resources/database-icons/png/aliyun_tair.png"))));
        QVERIFY(QFile::exists(repoRoot.filePath(QStringLiteral("../resources/database-icons/originals/aliyun_tair.svg"))));
        QFile qrc(repoRoot.filePath(QStringLiteral("../resources/database-icons/database_icons.qrc")));
        QVERIFY(qrc.open(QIODevice::ReadOnly));
        QVERIFY(qrc.readAll().contains("aliyun_tair.png"));
    }
};

QTEST_MAIN(AliyunTairTest)
#include "aliyun_tair_test.moc"
