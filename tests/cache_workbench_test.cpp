// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/memcached_browser_pane.hpp"
#include "quesail/database_types.hpp"
#include "quesail/memcached_workbench.hpp"
#include "quesail/types.hpp"

#include <QMap>
#include <QTabWidget>
#include <QTcpServer>
#include <QTcpSocket>
#include <QtTest>
#include <QUrl>
#include <atomic>
#include <future>
#include <thread>

using namespace quesail;

namespace {

struct MockMemcachedItem {
    QByteArray value;
    int flags = 0;
    qint64 exp = 0;
    quint64 cas = 1;
};

class MockMemcachedServer {
public:
    explicit MockMemcachedServer(bool enableLruCrawler = true)
        : enableLruCrawler_(enableLruCrawler) {
        std::promise<int> portPromise;
        auto portFuture = portPromise.get_future();

        worker_ = std::thread([this, &portPromise] {
            QTcpServer server;
            if (!server.listen(QHostAddress::LocalHost, 0)) {
                portPromise.set_value(0);
                return;
            }
            portPromise.set_value(int(server.serverPort()));

            QMap<QString, MockMemcachedItem> store;
            store.insert(QStringLiteral("user:1"), {QByteArrayLiteral("{\"name\":\"alice\"}"), 1, 1893456000, 10});
            store.insert(QStringLiteral("user:2"), {QByteArrayLiteral("bob"), 0, -1, 11});
            store.insert(QStringLiteral("session:abc"), {QByteArrayLiteral("tok-123"), 2, 1893456100, 12});
            quint64 nextCas = 13;

            while (!done_.load()) {
                if (!server.waitForNewConnection(50))
                    continue;
                QTcpSocket *sock = server.nextPendingConnection();
                if (!sock)
                    continue;
                handleClient(sock, store, nextCas);
                sock->close();
                delete sock;
            }
        });
        port_ = portFuture.get();
    }

    ~MockMemcachedServer() {
        done_.store(true);
        if (worker_.joinable())
            worker_.join();
    }

    int port() const { return port_; }
    void setEnableLruCrawler(bool enabled) { enableLruCrawler_.store(enabled); }

private:
    void handleClient(QTcpSocket *sock, QMap<QString, MockMemcachedItem> &store, quint64 &nextCas) {
        QByteArray buf;
        while (!done_.load() && sock->state() == QAbstractSocket::ConnectedState) {
            if (!sock->waitForReadyRead(50))
                continue;
            buf += sock->readAll();
            for (;;) {
                const int nl = buf.indexOf('\n');
                if (nl < 0)
                    break;
                QByteArray line = buf.left(nl);
                buf.remove(0, nl + 1);
                if (line.endsWith('\r'))
                    line.chop(1);
                const QString cmdLine = QString::fromUtf8(line).trimmed();
                if (cmdLine.isEmpty())
                    continue;

                if (cmdLine == QLatin1String("quit")) {
                    return;
                }
                if (cmdLine == QLatin1String("version")) {
                    sock->write("VERSION 1.6.29\r\n");
                } else if (cmdLine == QLatin1String("stats")) {
                    sock->write(
                        "STAT version 1.6.29\r\n"
                        "STAT uptime 3600\r\n"
                        "STAT curr_items " + QByteArray::number(int(store.size())) + "\r\n"
                        "STAT total_items 42\r\n"
                        "STAT bytes 1024\r\n"
                        "STAT limit_maxbytes 67108864\r\n"
                        "STAT get_hits 75\r\n"
                        "STAT get_misses 25\r\n"
                        "STAT evictions 2\r\n"
                        "STAT curr_connections 3\r\n"
                        "END\r\n");
                } else if (cmdLine == QLatin1String("stats slabs")) {
                    sock->write(
                        "STAT 1:chunk_size 96\r\n"
                        "STAT 1:chunks_per_page 10922\r\n"
                        "STAT 1:total_pages 1\r\n"
                        "STAT 1:total_chunks 10922\r\n"
                        "STAT 1:used_chunks 3\r\n"
                        "STAT 1:free_chunks 10919\r\n"
                        "STAT 1:mem_requested 256\r\n"
                        "STAT 1:get_hits 75\r\n"
                        "STAT 1:cmd_set 10\r\n"
                        "STAT active_slabs 1\r\n"
                        "END\r\n");
                } else if (cmdLine == QLatin1String("stats items")) {
                    sock->write(
                        "STAT items:1:number 3\r\n"
                        "STAT items:1:evicted 2\r\n"
                        "END\r\n");
                } else if (cmdLine == QLatin1String("lru_crawler metadump all")) {
                    if (!enableLruCrawler_.load()) {
                        sock->write("ERROR lru_crawler disabled\r\n");
                    } else {
                        for (auto it = store.constBegin(); it != store.constEnd(); ++it) {
                            const QByteArray encoded = QUrl::toPercentEncoding(it.key());
                            sock->write("key=" + encoded +
                                        " exp=" + QByteArray::number(it.value().exp) +
                                        " la=100 cas=" + QByteArray::number(it.value().cas) +
                                        " fetch=yes cls=1 size=" +
                                        QByteArray::number(int(it.value().value.size())) +
                                        "\r\n");
                        }
                        sock->write("END\r\n");
                    }
                } else if (cmdLine.startsWith(QStringLiteral("stats cachedump "))) {
                    for (auto it = store.constBegin(); it != store.constEnd(); ++it) {
                        sock->write("ITEM " + it.key().toUtf8() +
                                    " [" + QByteArray::number(int(it.value().value.size())) +
                                    " b; " + QByteArray::number(it.value().exp) + " s]\r\n");
                    }
                    sock->write("END\r\n");
                } else if (cmdLine.startsWith(QStringLiteral("gets ")) ||
                           cmdLine.startsWith(QStringLiteral("get "))) {
                    const bool withCas = cmdLine.startsWith(QStringLiteral("gets "));
                    const QString key = cmdLine.mid(withCas ? 5 : 4).trimmed();
                    if (store.contains(key)) {
                        const MockMemcachedItem &item = store[key];
                        QByteArray header = "VALUE " + key.toUtf8() + " " +
                                            QByteArray::number(item.flags) + " " +
                                            QByteArray::number(int(item.value.size()));
                        if (withCas)
                            header += " " + QByteArray::number(item.cas);
                        sock->write(header + "\r\n" + item.value + "\r\n");
                    }
                    sock->write("END\r\n");
                } else if (cmdLine.startsWith(QStringLiteral("set "))) {
                    const QStringList parts = cmdLine.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                    if (parts.size() < 5) {
                        sock->write("CLIENT_ERROR bad command\r\n");
                    } else {
                        const QString key = parts.at(1);
                        const int flags = parts.at(2).toInt();
                        const qint64 exp = parts.at(3).toLongLong();
                        const int nbytes = parts.at(4).toInt();
                        while (int(buf.size()) < nbytes + 2) {
                            if (!sock->waitForReadyRead(500))
                                break;
                            buf += sock->readAll();
                        }
                        const QByteArray payload = buf.left(nbytes);
                        buf.remove(0, nbytes + 2);
                        store.insert(key, {payload, flags, exp, nextCas++});
                        sock->write("STORED\r\n");
                    }
                } else if (cmdLine.startsWith(QStringLiteral("touch "))) {
                    const QStringList parts = cmdLine.split(QLatin1Char(' '), Qt::SkipEmptyParts);
                    if (parts.size() < 3) {
                        sock->write("CLIENT_ERROR bad command\r\n");
                    } else if (store.contains(parts.at(1))) {
                        store[parts.at(1)].exp = parts.at(2).toLongLong();
                        sock->write("TOUCHED\r\n");
                    } else {
                        sock->write("NOT_FOUND\r\n");
                    }
                } else if (cmdLine.startsWith(QStringLiteral("delete "))) {
                    const QString key = cmdLine.mid(7).trimmed();
                    sock->write(store.remove(key) > 0 ? "DELETED\r\n" : "NOT_FOUND\r\n");
                } else if (cmdLine == QLatin1String("flush_all")) {
                    store.clear();
                    sock->write("OK\r\n");
                } else {
                    sock->write("ERROR\r\n");
                }
                sock->waitForBytesWritten(500);
            }
        }
    }

    std::atomic<bool> done_{false};
    std::atomic<bool> enableLruCrawler_{true};
    std::thread worker_;
    int port_ = 0;
};

} // namespace

class CacheWorkbenchTest final : public QObject {
    Q_OBJECT

private slots:
    void detectRedisEngineInfoVariants() {
        const auto df = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:7.4.0\r\ndragonfly_version:df-v1.25.0\r\n"));
        QCOMPARE(df.detectedKind, DatabaseKind::Dragonfly);
        QCOMPARE(df.engineName, QStringLiteral("Dragonfly"));
        QCOMPARE(df.version, QStringLiteral("df-v1.25.0"));
        QVERIFY(df.isDragonfly);
        QVERIFY(!df.isGarnet);

        const auto gn = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:7.0.0\r\ngarnet_version:1.0.48\r\n"));
        QCOMPARE(gn.detectedKind, DatabaseKind::Garnet);
        QCOMPARE(gn.engineName, QStringLiteral("Garnet"));
        QCOMPARE(gn.version, QStringLiteral("1.0.48"));
        QVERIFY(gn.isGarnet);

        const auto gnMode = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:7.2.0\r\nredis_mode:garnet\r\nexecutable:/opt/GarnetServer\r\n"));
        QCOMPARE(gnMode.detectedKind, DatabaseKind::Garnet);
        QVERIFY(gnMode.isGarnet);

        const auto vk = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nvalkey_version:8.0.1\r\nredis_version:7.2.4\r\n"));
        QCOMPARE(vk.detectedKind, DatabaseKind::Valkey);
        QCOMPARE(vk.engineName, QStringLiteral("Valkey"));
        QCOMPARE(vk.version, QStringLiteral("8.0.1"));
        QVERIFY(vk.isValkey);

        const auto kv = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nkvrocks_version:2.10.0\r\nredis_version:4.0.0\r\n"));
        QCOMPARE(kv.detectedKind, DatabaseKind::Kvrocks);
        QCOMPARE(kv.engineName, QStringLiteral("Apache Kvrocks"));
        QCOMPARE(kv.version, QStringLiteral("2.10.0"));
        QVERIFY(!kv.isDragonfly);
        QVERIFY(!kv.isGarnet);
        QVERIFY(!kv.isValkey);
        QVERIFY(!kv.isTair);

        const auto kvRocksStats = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:4.0.0\r\n# RocksDB\r\nblock_cache_usage:1048576\r\n"));
        QCOMPARE(kvRocksStats.detectedKind, DatabaseKind::Kvrocks);
        QCOMPARE(kvRocksStats.engineName, QStringLiteral("Apache Kvrocks"));
        QCOMPARE(kvRocksStats.version, QStringLiteral("4.0.0"));

        const auto kvExec = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:4.0.0\r\nexecutable:/usr/bin/kvrocks\r\n"));
        QCOMPARE(kvExec.detectedKind, DatabaseKind::Kvrocks);
        QCOMPARE(kvExec.engineName, QStringLiteral("Apache Kvrocks"));

        const auto tair = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:6.0.0\r\ntair_version:1.8.0\r\n"));
        QCOMPARE(tair.detectedKind, DatabaseKind::AliyunTair);
        QCOMPARE(tair.engineName, QStringLiteral("阿里云 Tair"));
        QCOMPARE(tair.version, QStringLiteral("1.8.0"));
        QVERIFY(tair.isTair);

        const auto tairMarker = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:6.2.0\r\nserver_name:aliyun_tair\r\n"));
        QCOMPARE(tairMarker.detectedKind, DatabaseKind::AliyunTair);
        QVERIFY(tairMarker.isTair);

        const auto rd = detectRedisEngineInfo(QStringLiteral(
            "# Server\r\nredis_version:7.4.1\r\nredis_mode:standalone\r\n"));
        QCOMPARE(rd.detectedKind, DatabaseKind::Redis);
        QCOMPARE(rd.engineName, QStringLiteral("Redis"));
        QCOMPARE(rd.version, QStringLiteral("7.4.1"));
        QVERIFY(!rd.isDragonfly);
        QVERIFY(!rd.isGarnet);
        QVERIFY(!rd.isValkey);
        QVERIFY(!rd.isTair);
    }

    void parseMemcachedStatsAndSlabs() {
        const QString statsText = QStringLiteral(
            "STAT version 1.6.29\r\n"
            "STAT uptime 120\r\n"
            "STAT curr_items 5\r\n"
            "STAT total_items 20\r\n"
            "STAT bytes 4096\r\n"
            "STAT limit_maxbytes 67108864\r\n"
            "STAT get_hits 30\r\n"
            "STAT get_misses 10\r\n"
            "STAT evictions 1\r\n"
            "STAT curr_connections 4\r\n"
            "END\r\n");
        const auto s = parseMemcachedStats(statsText);
        QCOMPARE(s.version, QStringLiteral("1.6.29"));
        QCOMPARE(s.uptimeSeconds, qint64(120));
        QCOMPARE(s.currItems, qint64(5));
        QCOMPARE(s.totalItems, qint64(20));
        QCOMPARE(s.bytesUsed, qint64(4096));
        QCOMPARE(s.limitMaxBytes, qint64(67108864));
        QCOMPARE(s.getHits, qint64(30));
        QCOMPARE(s.getMisses, qint64(10));
        QVERIFY(qAbs(s.hitRatePercent - 75.0) < 0.001);
        QCOMPARE(s.evictions, qint64(1));
        QCOMPARE(s.currConnections, qint64(4));

        // 0/0 hit rate must be safe.
        const auto emptyStats = parseMemcachedStats(QStringLiteral("STAT get_hits 0\r\nSTAT get_misses 0\r\nEND\r\n"));
        QCOMPARE(emptyStats.hitRatePercent, 0.0);

        const QString slabsText = QStringLiteral(
            "STAT 3:chunk_size 152\r\n"
            "STAT 3:total_pages 2\r\n"
            "STAT 1:chunk_size 96\r\n"
            "STAT 1:chunks_per_page 10922\r\n"
            "STAT 1:total_pages 1\r\n"
            "STAT 1:total_chunks 10922\r\n"
            "STAT 1:used_chunks 4\r\n"
            "STAT 1:free_chunks 10918\r\n"
            "STAT 1:mem_requested 300\r\n"
            "STAT 1:get_hits 15\r\n"
            "STAT 1:cmd_set 8\r\n"
            "STAT active_slabs 2\r\n"
            "END\r\n");
        const QString itemsText = QStringLiteral(
            "STAT items:1:number 4\r\n"
            "STAT items:1:evicted 3\r\n"
            "END\r\n");
        const auto slabs = parseMemcachedSlabsStats(slabsText, itemsText);
        QCOMPARE(int(slabs.size()), 2);
        QCOMPARE(slabs.at(0).slabId, 1);
        QCOMPARE(slabs.at(0).chunkSize, qint64(96));
        QCOMPARE(slabs.at(0).usedChunks, qint64(4));
        QCOMPARE(slabs.at(0).evictions, qint64(3));
        QCOMPARE(slabs.at(1).slabId, 3);
        QCOMPARE(slabs.at(1).totalPages, qint64(2));
    }

    void parseMemcachedKeysAndPrettyFormat() {
        const auto cd = parseMemcachedCachedump(QStringLiteral(
            "ITEM foo [12 b; 1893456000 s]\r\n"
            "ITEM bar [5 b; 0 s]\r\n"
            "END\r\n"), 2);
        QCOMPARE(int(cd.size()), 2);
        QCOMPARE(cd.at(0).key, QStringLiteral("foo"));
        QCOMPARE(cd.at(0).sizeBytes, qint64(12));
        QCOMPARE(cd.at(0).expiresEpoch, qint64(1893456000));
        QCOMPARE(cd.at(0).slabId, 2);

        const auto md = parseMemcachedLruCrawlerMetadump(QStringLiteral(
            "key=user%3A42 exp=-1 la=10 cas=99 fetch=yes cls=1 size=64\r\n"
            "END\r\n"));
        QCOMPARE(int(md.size()), 1);
        QCOMPARE(md.at(0).key, QStringLiteral("user:42"));
        QCOMPARE(md.at(0).expiresEpoch, qint64(-1));
        QCOMPARE(md.at(0).slabId, 1);
        QCOMPARE(md.at(0).sizeBytes, qint64(64));

        bool isJson = false;
        const QString jsonPretty = formatMemcachedValuePretty(QByteArrayLiteral("{\"a\":1,\"b\":[2,3]}"), &isJson);
        QVERIFY(isJson);
        QVERIFY(jsonPretty.contains(QLatin1Char('\n')));
        QVERIFY(jsonPretty.contains(QStringLiteral("\"a\": 1")));

        const QString arrPretty = formatMemcachedValuePretty(QByteArrayLiteral("[1,2,3]"), &isJson);
        QVERIFY(isJson);
        QVERIFY(arrPretty.contains(QLatin1Char('\n')));

        const QString textPretty = formatMemcachedValuePretty(QByteArrayLiteral("plain hello"), &isJson);
        QVERIFY(!isJson);
        QCOMPARE(textPretty, QStringLiteral("plain hello"));

        const QByteArray binary = QByteArray::fromHex("000102ff4142");
        const QString hexPretty = formatMemcachedValuePretty(binary, &isJson);
        QVERIFY(!isJson);
        QVERIFY(hexPretty.contains(QStringLiteral("00000000")));
        QVERIFY(hexPretty.contains(QStringLiteral("ff")));
    }

    void memcachedMockProtocolEndToEnd() {
        MockMemcachedServer server(true);
        QVERIFY(server.port() > 0);

        ConnectionProfile p;
        p.driver = DatabaseKind::Memcached;
        p.host = QStringLiteral("127.0.0.1");
        p.port = server.port();
        p.tls = false;

        QString err;
        const auto summary = fetchMemcachedSummary(p, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(summary.version, QStringLiteral("1.6.29"));
        QCOMPARE(summary.currItems, qint64(3));
        QVERIFY(qAbs(summary.hitRatePercent - 75.0) < 0.001);

        const auto slabs = fetchMemcachedSlabs(p, &err);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(int(slabs.size()), 1);
        QCOMPARE(slabs.at(0).chunkSize, qint64(96));
        QCOMPARE(slabs.at(0).evictions, qint64(2));

        // lru_crawler primary scan with prefix filtering.
        const auto scan = scanMemcachedKeys(p, QStringLiteral("user:"), 10);
        QVERIFY2(scan.ok, qPrintable(scan.error));
        QCOMPARE(scan.methodUsed, QStringLiteral("lru_crawler"));
        QCOMPARE(int(scan.keys.size()), 2);

        // Truncation check.
        const auto truncScan = scanMemcachedKeys(p, {}, 1);
        QVERIFY(truncScan.ok);
        QVERIFY(truncScan.truncated);
        QCOMPARE(int(truncScan.keys.size()), 1);

        // Automatic fallback to stats items + stats cachedump when lru_crawler is disabled.
        server.setEnableLruCrawler(false);
        const auto fallbackScan = scanMemcachedKeys(p, QStringLiteral("session:"), 10);
        QVERIFY2(fallbackScan.ok, qPrintable(fallbackScan.error));
        QCOMPARE(fallbackScan.methodUsed, QStringLiteral("cachedump"));
        QCOMPARE(int(fallbackScan.keys.size()), 1);
        QCOMPARE(fallbackScan.keys.at(0).key, QStringLiteral("session:abc"));

        // GET existing key + CAS token.
        const auto g = getMemcachedValue(p, QStringLiteral("user:1"));
        QVERIFY2(g.error.isEmpty(), qPrintable(g.error));
        QVERIFY(g.found);
        QCOMPARE(g.flags, 1);
        QCOMPARE(g.casToken, quint64(10));
        QCOMPARE(g.value, QByteArrayLiteral("{\"name\":\"alice\"}"));

        // GET missing key.
        const auto missing = getMemcachedValue(p, QStringLiteral("nope:404"));
        QVERIFY(missing.error.isEmpty());
        QVERIFY(!missing.found);

        // SET, TOUCH, DELETE.
        const auto setRes = setMemcachedValue(p, QStringLiteral("k:new"), QByteArrayLiteral("val-new"), 60, 7);
        QVERIFY2(setRes.ok, qPrintable(setRes.error));
        const auto gNew = getMemcachedValue(p, QStringLiteral("k:new"));
        QVERIFY(gNew.found);
        QCOMPARE(gNew.flags, 7);
        QCOMPARE(gNew.value, QByteArrayLiteral("val-new"));

        const auto touchRes = touchMemcachedKey(p, QStringLiteral("k:new"), 300);
        QVERIFY2(touchRes.ok, qPrintable(touchRes.error));

        const auto delRes = deleteMemcachedKey(p, QStringLiteral("k:new"));
        QVERIFY2(delRes.ok, qPrintable(delRes.error));
        QVERIFY(!getMemcachedValue(p, QStringLiteral("k:new")).found);

        // FLUSH_ALL.
        const auto flushRes = flushMemcachedAll(p);
        QVERIFY2(flushRes.ok, qPrintable(flushRes.error));
        QVERIFY(!getMemcachedValue(p, QStringLiteral("user:1")).found);
    }

    void browserPaneSmoke() {
        ConnectionProfile p;
        p.driver = DatabaseKind::Memcached;
        p.host = QStringLiteral("127.0.0.1");
        p.port = 11211;
        p.tls = false;

        quesail::ui::MemcachedBrowserPane pane(p);
        QCOMPARE(pane.objectName(), QStringLiteral("memcachedBrowserPane"));
        QVERIFY(pane.tabs() != nullptr);
        QCOMPARE(pane.tabs()->count(), 3);
        pane.refreshTheme();
        pane.resize(960, 640);
    }
};

QTEST_MAIN(CacheWorkbenchTest)
#include "cache_workbench_test.moc"
