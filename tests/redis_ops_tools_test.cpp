#include <QApplication>
#include <QComboBox>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QSpinBox>
#include <QTabWidget>
#include <QTableView>
#include <QTest>
#include <QToolButton>
#include <QTreeWidget>

#include "quesail/query_service.hpp"
#include "quesail/redis_ops_tools.hpp"
#include "quesail/ui_theme.hpp"
#include "redis_browser_pane.hpp"
#include "redis_workspace_tools.hpp"

using namespace quesail;

class RedisOpsToolsTest final : public QObject {
    Q_OBJECT

private slots:
    void bigKeyAggregationAndParsers();
    void batchTtlPlannerAndSafetyCap();
    void streamGroupConsumerPendingParsers();
    void clusterSlots16384CoverageAndTopology();
    void monitorLineParserAndRingBuffer();
    void desktopToolsTabsReadOnlyAndSessionRestore();
    void clusterSlotsBarCustomPaintingAcrossThemes();
};

void RedisOpsToolsTest::bigKeyAggregationAndParsers() {
    QCOMPARE(parseRedisMemoryUsageValue(QVariant(4096)), qint64(4096));
    QCOMPARE(parseRedisMemoryUsageValue(QStringLiteral("(integer) 8192")), qint64(8192));
    QCOMPARE(parseRedisMemoryUsageValue(QStringLiteral("(nil)")), qint64(-1));
    QCOMPARE(parseRedisDebugObjectSerializedLength(
                 QStringLiteral("Value at:0x7f12 refcount:1 encoding:hashtable serializedlength:10240 lru:123")),
             qint64(10240));
    QCOMPARE(normalizeRedisTtlSeconds(QVariant(-1), true), qint64(-1));
    QCOMPARE(normalizeRedisTtlSeconds(QVariant(-2), true), qint64(-2));
    QCOMPARE(normalizeRedisTtlSeconds(QVariant(1500), true), qint64(2));
    QCOMPARE(normalizeRedisKeyType(QStringLiteral("+hash")), QStringLiteral("hash"));

    QVector<RedisBigKeyEntry> entries;
    entries.reserve(620);
    for (int i = 0; i < 600; ++i) {
        RedisBigKeyEntry e;
        e.rawKey = QByteArray("key:") + QByteArray::number(i);
        e.displayKey = QString::fromUtf8(e.rawKey);
        e.type = (i % 3 == 0) ? QStringLiteral("hash")
               : (i % 3 == 1) ? QStringLiteral("string")
                              : QStringLiteral("zset");
        e.memoryBytes = qint64(i + 1) * 100;
        e.ttlSeconds = (i % 2 == 0) ? -1 : 3600;
        entries.append(e);
    }
    // Duplicate key with larger byte count should supersede smaller duplicate.
    RedisBigKeyEntry dup;
    dup.rawKey = QByteArrayLiteral("key:0");
    dup.displayKey = QStringLiteral("key:0");
    dup.type = QStringLiteral("hash");
    dup.memoryBytes = 999999;
    entries.append(dup);

    const RedisBigKeyReport report = aggregateRedisBigKeys(entries, 500);
    QVERIFY(report.truncated);
    QCOMPARE(report.totalSampledKeys, 600);
    QCOMPARE(report.topKeys.size(), 500);
    QCOMPARE(report.topKeys.first().rawKey, QByteArrayLiteral("key:0"));
    QCOMPARE(report.topKeys.first().memoryBytes, qint64(999999));
    QCOMPARE(report.topKeys.at(1).memoryBytes, qint64(60000));
    QCOMPARE(report.typeSummaries.size(), 3);
    QCOMPARE(report.typeSummaries.first().type, QStringLiteral("hash"));
    QCOMPARE(report.typeSummaries.first().keyCount, 200);
    QCOMPARE(report.typeSummaries.first().maxKeyBytes, qint64(999999));

    // Upper cap enforcement even if caller asks for > 500
    const RedisBigKeyReport clamped = aggregateRedisBigKeys(entries, 9999);
    QCOMPARE(clamped.topKeys.size(), kRedisBigKeyMaxEntries);
}

void RedisOpsToolsTest::batchTtlPlannerAndSafetyCap() {
    QVector<QByteArray> keys;
    keys.reserve(5205);
    keys.append(QByteArray()); // empty should be skipped
    for (int i = 0; i < 5200; ++i)
        keys.append(QByteArray("session:") + QByteArray::number(i));
    keys.append(QByteArrayLiteral("session:0")); // duplicate

    const RedisBatchTtlPlan invalidTtl = buildRedisBatchTtlCommands(keys, RedisBatchTtlAction::SetTtl, 0);
    QVERIFY(!invalidTtl.valid);
    QVERIFY(!invalidTtl.error.isEmpty());

    const RedisBatchTtlPlan setPlan = buildRedisBatchTtlCommands(keys, RedisBatchTtlAction::SetTtl, 1800, 99999);
    QVERIFY(setPlan.valid);
    QVERIFY(setPlan.capped);
    QCOMPARE(setPlan.matchedCount, 5200);
    QCOMPARE(setPlan.plannedCount, kRedisBatchTtlMaxKeys);
    QCOMPARE(setPlan.commands.size(), kRedisBatchTtlMaxKeys);
    QVERIFY(setPlan.commands.first().startsWith(QStringLiteral("EXPIRE \"session:0\" 1800")));

    const RedisBatchTtlPlan persistPlan = buildRedisBatchTtlCommands(
        {QByteArrayLiteral("a b"), QByteArrayLiteral("c")}, RedisBatchTtlAction::Persist, 0);
    QVERIFY(persistPlan.valid);
    QVERIFY(!persistPlan.capped);
    QCOMPARE(persistPlan.commands.size(), 2);
    QCOMPARE(persistPlan.commands.at(0), QStringLiteral("PERSIST \"a b\""));

    const RedisBatchTtlPlan deletePlan = buildRedisBatchTtlCommands(
        {QByteArrayLiteral("tmp:1")}, RedisBatchTtlAction::Delete, 0);
    QVERIFY(deletePlan.valid);
    QCOMPARE(deletePlan.commands.first(), QStringLiteral("UNLINK \"tmp:1\""));

    const QStringList chunks = chunkRedisCommandLines(setPlan.commands, 128);
    QCOMPARE(chunks.size(), (5000 + 127) / 128);
}

void RedisOpsToolsTest::streamGroupConsumerPendingParsers() {
    // 1. Flattened RESP QueryResult for XINFO GROUPS
    QueryResult groupsResp;
    groupsResp.columns = QStringList{QStringLiteral("位置"), QStringLiteral("返回值"), QStringLiteral("类型")};
    groupsResp.rows = {
        {QStringLiteral("/1/1"), QStringLiteral("name"), QStringLiteral("string")},
        {QStringLiteral("/1/2"), QStringLiteral("workers"), QStringLiteral("string")},
        {QStringLiteral("/1/3"), QStringLiteral("consumers"), QStringLiteral("integer")},
        {QStringLiteral("/1/4"), qlonglong(3), QStringLiteral("integer")},
        {QStringLiteral("/1/5"), QStringLiteral("pending"), QStringLiteral("integer")},
        {QStringLiteral("/1/6"), qlonglong(7), QStringLiteral("integer")},
        {QStringLiteral("/1/7"), QStringLiteral("last-delivered-id"), QStringLiteral("string")},
        {QStringLiteral("/1/8"), QStringLiteral("1700000000000-4"), QStringLiteral("string")},
        {QStringLiteral("/1/9"), QStringLiteral("lag"), QStringLiteral("integer")},
        {QStringLiteral("/1/10"), qlonglong(2), QStringLiteral("integer")},
    };
    const auto parsedGroups = parseRedisStreamGroupsResult(groupsResp);
    QCOMPARE(parsedGroups.size(), 1);
    QCOMPARE(parsedGroups.first().name, QStringLiteral("workers"));
    QCOMPARE(parsedGroups.first().consumers, qint64(3));
    QCOMPARE(parsedGroups.first().pending, qint64(7));
    QCOMPARE(parsedGroups.first().lastDeliveredId, QStringLiteral("1700000000000-4"));
    QCOMPARE(parsedGroups.first().lag.value_or(-1), qint64(2));

    // 2. Raw text XINFO GROUPS
    const QString groupsText = QStringLiteral(
        "1) 1) \"name\"\n"
        "   2) \"audit\"\n"
        "   3) \"consumers\"\n"
        "   4) (integer) 2\n"
        "   5) \"pending\"\n"
        "   6) (integer) 4\n"
        "   7) \"last-delivered-id\"\n"
        "   8) \"1700000000001-0\"\n"
        "   9) \"lag\"\n"
        "   10) (nil)\n");
    const auto parsedGroupsText = parseRedisStreamGroupsText(groupsText);
    QCOMPARE(parsedGroupsText.size(), 1);
    QCOMPARE(parsedGroupsText.first().name, QStringLiteral("audit"));
    QCOMPARE(parsedGroupsText.first().consumers, qint64(2));
    QCOMPARE(parsedGroupsText.first().pending, qint64(4));
    QVERIFY(!parsedGroupsText.first().lag.has_value());

    // 3. Flattened RESP & raw text for XINFO CONSUMERS
    QueryResult consumersResp;
    consumersResp.columns = QStringList{QStringLiteral("位置"), QStringLiteral("返回值"), QStringLiteral("类型")};
    consumersResp.rows = {
        {QStringLiteral("/1/1"), QStringLiteral("name"), QStringLiteral("string")},
        {QStringLiteral("/1/2"), QStringLiteral("c-alpha"), QStringLiteral("string")},
        {QStringLiteral("/1/3"), QStringLiteral("pending"), QStringLiteral("integer")},
        {QStringLiteral("/1/4"), qlonglong(5), QStringLiteral("integer")},
        {QStringLiteral("/1/5"), QStringLiteral("idle"), QStringLiteral("integer")},
        {QStringLiteral("/1/6"), qlonglong(12500), QStringLiteral("integer")},
    };
    const auto consumers = parseRedisStreamConsumersResult(consumersResp);
    QCOMPARE(consumers.size(), 1);
    QCOMPARE(consumers.first().name, QStringLiteral("c-alpha"));
    QCOMPARE(consumers.first().pending, qint64(5));
    QCOMPARE(consumers.first().idleMs, qint64(12500));

    const auto consumersText = parseRedisStreamConsumersText(
        QStringLiteral("name=c-beta pending=1 idle=400 inactive=800"));
    QCOMPARE(consumersText.size(), 1);
    QCOMPARE(consumersText.first().name, QStringLiteral("c-beta"));
    QCOMPARE(consumersText.first().inactiveMs.value_or(-1), qint64(800));

    // 4. Flattened RESP & raw text for XPENDING
    QueryResult pendingResp;
    pendingResp.columns = QStringList{QStringLiteral("位置"), QStringLiteral("返回值"), QStringLiteral("类型")};
    pendingResp.rows = {
        {QStringLiteral("/1/1"), QStringLiteral("1700000000000-0"), QStringLiteral("string")},
        {QStringLiteral("/1/2"), QStringLiteral("c-alpha"), QStringLiteral("string")},
        {QStringLiteral("/1/3"), qlonglong(3400), QStringLiteral("integer")},
        {QStringLiteral("/1/4"), qlonglong(2), QStringLiteral("integer")},
    };
    const auto pending = parseRedisStreamPendingResult(pendingResp);
    QCOMPARE(pending.size(), 1);
    QCOMPARE(pending.first().messageId, QStringLiteral("1700000000000-0"));
    QCOMPARE(pending.first().consumer, QStringLiteral("c-alpha"));
    QCOMPARE(pending.first().idleMs, qint64(3400));
    QCOMPARE(pending.first().deliveryCount, qint64(2));

    const auto pendingText = parseRedisStreamPendingText(QStringLiteral(
        "1) 1) \"1700000000002-1\"\n"
        "   2) \"c-beta\"\n"
        "   3) (integer) 900\n"
        "   4) (integer) 1\n"));
    QCOMPARE(pendingText.size(), 1);
    QCOMPARE(pendingText.first().messageId, QStringLiteral("1700000000002-1"));

    QCOMPARE(buildRedisXGroupCreateCommand("orders:stream", "workers", "0", true),
             QStringLiteral("XGROUP CREATE \"orders:stream\" \"workers\" \"0\" MKSTREAM"));
    QCOMPARE(buildRedisXAckCommand("orders:stream", "workers", {"1700-0", "1700-1"}),
             QStringLiteral("XACK \"orders:stream\" \"workers\" \"1700-0\" \"1700-1\""));
}

void RedisOpsToolsTest::clusterSlots16384CoverageAndTopology() {
    QueryResult topo;
    topo.columns = QStringList{QStringLiteral("节点"), QStringLiteral("槽位"), QStringLiteral("角色"),
                               QStringLiteral("状态"), QStringLiteral("复制来源")};
    topo.rows = {
        {QStringLiteral("10.0.0.1:7001"), QStringLiteral("0–5460"), QStringLiteral("主分片"), QStringLiteral("connected · master"), QString()},
        {QStringLiteral("10.0.0.2:7002"), QStringLiteral("5461–10922"), QStringLiteral("主分片"), QStringLiteral("connected · master"), QString()},
        {QStringLiteral("10.0.0.3:7003"), QStringLiteral("10923–16383"), QStringLiteral("主分片"), QStringLiteral("connected · master"), QString()},
        {QStringLiteral("10.0.0.4:7004"), QString(), QStringLiteral("副本"), QStringLiteral("connected · slave"), QStringLiteral("10.0.0.1:7001")},
        {QStringLiteral("10.0.0.5:7005"), QString(), QStringLiteral("副本"), QStringLiteral("connected · slave"), QStringLiteral("10.0.0.2:7002")},
    };
    const RedisClusterSlotSummary summary = parseRedisClusterSlotsResult(topo);
    QCOMPARE(summary.ranges.size(), 3);
    QCOMPARE(summary.coveredSlots, 16384);
    QCOMPARE(summary.missingSlots, 0);
    QVERIFY(summary.completeCoverage);
    QCOMPARE(summary.masterCount, 3);
    QCOMPARE(summary.replicaCount, 2);
    QCOMPARE(summary.ranges.first().replicas, QStringList{QStringLiteral("10.0.0.4:7004")});

    // Partial coverage raw CLUSTER SLOTS text
    const QString slotsText = QStringLiteral(
        "1) 1) (integer) 0\n"
        "   2) (integer) 5460\n"
        "   3) 1) \"127.0.0.1\"\n"
        "      2) (integer) 7001\n"
        "      3) \"nodeA\"\n"
        "   4) 1) \"127.0.0.1\"\n"
        "      2) (integer) 7004\n"
        "      3) \"nodeD\"\n");
    const RedisClusterSlotSummary partial = parseRedisClusterSlotsText(slotsText);
    QCOMPARE(partial.ranges.size(), 1);
    QCOMPARE(partial.coveredSlots, 5461);
    QCOMPARE(partial.missingSlots, 16384 - 5461);
    QVERIFY(!partial.completeCoverage);
    QCOMPARE(partial.masterCount, 1);
    QCOMPARE(partial.replicaCount, 1);
}

void RedisOpsToolsTest::monitorLineParserAndRingBuffer() {
    const auto parsed = parseRedisMonitorLine(
        QStringLiteral("1700000123.456789 [0 127.0.0.1:51234] \"SET\" \"user:42\" \"alice\""));
    QVERIFY(parsed.has_value());
    QCOMPARE(parsed->timestamp, QStringLiteral("1700000123.456789"));
    QCOMPARE(parsed->db, QStringLiteral("0"));
    QCOMPARE(parsed->client, QStringLiteral("127.0.0.1:51234"));
    QCOMPARE(parsed->command, QStringLiteral("SET"));
    QCOMPARE(parsed->argsPreview, QStringLiteral("user:42 alice"));

    const auto clients = parseRedisClientListToEntries(
        QStringLiteral("id=9 addr=10.1.0.5:41000 fd=12 name=api age=120 idle=1 flags=N db=2 cmd=hgetall user=app\n"),
        QStringLiteral("12:00:00"));
    QCOMPARE(clients.size(), 1);
    QCOMPARE(clients.first().command, QStringLiteral("HGETALL"));
    QCOMPARE(clients.first().db, QStringLiteral("2"));

    RedisMonitorRingBuffer ring(1500); // should clamp to hard cap 1000
    QCOMPARE(ring.maxEntries(), kRedisMonitorMaxEntries);
    for (int i = 0; i < 1200; ++i) {
        RedisMonitorEntry e;
        e.timestamp = QString::number(i);
        e.command = (i % 2 == 0) ? QStringLiteral("GET") : QStringLiteral("HSET");
        e.argsPreview = QStringLiteral("k:%1").arg(i);
        ring.push(e);
    }
    QCOMPARE(ring.size(), 1000);
    const auto allEntries = ring.entries();
    QCOMPARE(allEntries.first().timestamp, QStringLiteral("200"));
    const auto filtered = ring.entries(QStringLiteral("HSET"));
    QCOMPARE(filtered.size(), 500);
}

void RedisOpsToolsTest::desktopToolsTabsReadOnlyAndSessionRestore() {
    QueryService service;

    ConnectionProfile rwProfile;
    rwProfile.id = QStringLiteral("redis-ops-rw");
    rwProfile.name = QStringLiteral("Redis 运维测试");
    rwProfile.driver = DatabaseKind::Redis;
    rwProfile.host = QStringLiteral("127.0.0.1");
    rwProfile.port = 6379;
    rwProfile.database = QStringLiteral("0");
    rwProfile.readOnly = false;

    RedisBrowserPane pane(rwProfile, service, [rwProfile] { return std::optional{rwProfile}; }, {}, nullptr);
    auto *tools = pane.findChild<RedisWorkspaceTools *>(QStringLiteral("redisWorkspaceTools"));
    QVERIFY(tools);
    QCOMPARE(tools->count(), 8);

    // Quick menu actions in RedisBrowserPane
    auto *toolsBtn = pane.findChild<QToolButton *>(QStringLiteral("redisOpenTools"));
    QVERIFY(toolsBtn && toolsBtn->menu());
    QVERIFY(toolsBtn->menu()->findChild<QAction *>(QStringLiteral("redisToolsActionBigKeys")));
    QVERIFY(toolsBtn->menu()->findChild<QAction *>(QStringLiteral("redisToolsActionBatchTtl")));
    QVERIFY(toolsBtn->menu()->findChild<QAction *>(QStringLiteral("redisToolsActionStreams")));
    QVERIFY(toolsBtn->menu()->findChild<QAction *>(QStringLiteral("redisToolsActionClusterMonitor")));

    // Switch pages via openTools(RedisWorkspaceToolsPage) and verify sessionState / restoreView
    pane.openTools(RedisWorkspaceToolsPage::BigKeys);
    QCOMPARE(tools->currentPage(), RedisWorkspaceToolsPage::BigKeys);
    pane.openTools(RedisWorkspaceToolsPage::Streams);
    QCOMPARE(tools->currentPage(), RedisWorkspaceToolsPage::Streams);

    const QJsonObject saved = pane.sessionState();
    QCOMPARE(saved.value(QStringLiteral("toolsPage")).toString(), QStringLiteral("streams"));

    RedisBrowserPane restoredPane(rwProfile, service, [rwProfile] { return std::optional{rwProfile}; }, {}, nullptr);
    restoredPane.restoreView(saved);
    auto *restoredTools = restoredPane.findChild<RedisWorkspaceTools *>(QStringLiteral("redisWorkspaceTools"));
    QVERIFY(restoredTools);
    QCOMPARE(restoredTools->currentPage(), RedisWorkspaceToolsPage::Streams);

    // Verify openKeyRequested signal wires through to RedisBrowserPane tree & switches back to Details
    QSignalSpy keySpy(tools, &RedisWorkspaceTools::openKeyRequested);
    emit tools->openKeyRequested(QByteArrayLiteral("user:999"));
    QCOMPARE(keySpy.count(), 1);
    QCOMPARE(tools->currentPage(), RedisWorkspaceToolsPage::Details);
    auto *tree = pane.findChild<QTreeWidget *>(QStringLiteral("redisKeyResults"));
    QVERIFY(tree && tree->currentItem());
    QCOMPARE(tree->currentItem()->data(0, Qt::UserRole).toByteArray(), QByteArrayLiteral("user:999"));

    // Read-only gating verification
    ConnectionProfile roProfile = rwProfile;
    roProfile.id = QStringLiteral("redis-ops-ro");
    roProfile.readOnly = true;
    RedisBrowserPane roPane(roProfile, service, [roProfile] { return std::optional{roProfile}; }, {}, nullptr);
    auto *roTools = roPane.findChild<RedisWorkspaceTools *>(QStringLiteral("redisWorkspaceTools"));
    QVERIFY(roTools);

    auto *ttlApply = roTools->findChild<QAbstractButton *>(QStringLiteral("redisBatchTtlApply"));
    auto *ttlAction = roTools->findChild<QComboBox *>(QStringLiteral("redisBatchTtlAction"));
    auto *ttlSeconds = roTools->findChild<QSpinBox *>(QStringLiteral("redisBatchTtlSeconds"));
    auto *streamCreate = roTools->findChild<QAbstractButton *>(QStringLiteral("redisStreamCreateGroup"));
    auto *streamAck = roTools->findChild<QAbstractButton *>(QStringLiteral("redisStreamAck"));
    auto *monitorMode = roTools->findChild<QComboBox *>(QStringLiteral("redisMonitorMode"));
    auto *monitorStart = roTools->findChild<QAbstractButton *>(QStringLiteral("redisMonitorStart"));
    QVERIFY(ttlApply && ttlAction && ttlSeconds && streamCreate && streamAck && monitorMode && monitorStart);

    QVERIFY(!ttlApply->isEnabled());
    QVERIFY(!ttlAction->isEnabled());
    QVERIFY(!ttlSeconds->isEnabled());
    QVERIFY(!streamCreate->isEnabled());
    QVERIFY(!streamAck->isEnabled());

    // CLIENT LIST mode allowed in readOnly; MONITOR mode blocked in readOnly
    QVERIFY(monitorStart->isEnabled());
    monitorMode->setCurrentIndex(1);
    QVERIFY(!monitorStart->isEnabled());

    pane.disconnect();
    restoredPane.disconnect();
    roPane.disconnect();
}

void RedisOpsToolsTest::clusterSlotsBarCustomPaintingAcrossThemes() {
    RedisClusterSlotsBar bar;
    bar.resize(480, 36);

    QueryResult topo;
    topo.columns = QStringList{QStringLiteral("节点"), QStringLiteral("槽位"), QStringLiteral("角色"),
                               QStringLiteral("状态"), QStringLiteral("复制来源")};
    topo.rows = {
        {QStringLiteral("127.0.0.1:7001"), QStringLiteral("0–5460"), QStringLiteral("主分片"), QStringLiteral("connected"), QString()},
        {QStringLiteral("127.0.0.1:7002"), QStringLiteral("5461–10922"), QStringLiteral("主分片"), QStringLiteral("connected"), QString()},
        {QStringLiteral("127.0.0.1:7003"), QStringLiteral("10923–16383"), QStringLiteral("主分片"), QStringLiteral("connected"), QString()},
    };
    bar.setSummary(parseRedisClusterSlotsResult(topo));

    const QString prevTheme = currentThemeId();
    setCurrentThemeId(QStringLiteral("light"));
    const QImage lightImg = bar.grab().toImage();
    QVERIFY(!lightImg.isNull());

    setCurrentThemeId(QStringLiteral("dark"));
    QEvent paletteEvt(QEvent::PaletteChange);
    QApplication::sendEvent(&bar, &paletteEvt);
    const QImage darkImg = bar.grab().toImage();
    QVERIFY(!darkImg.isNull());
    QVERIFY(lightImg != darkImg);

    setCurrentThemeId(prevTheme);
}

QTEST_MAIN(RedisOpsToolsTest)
#include "redis_ops_tools_test.moc"
