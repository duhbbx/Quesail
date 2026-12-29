// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/redis_flush_action.hpp"
#include "quesail/node_actions.hpp"

#include <QMenu>
#include <QWidget>
#include <QtTest>

using namespace quesail;
using namespace quesail::ui;

class RedisFlushActionTest final : public QObject {
    Q_OBJECT

private slots:
    void nodeActionsExposeFlushOnlyOnRedisNodes() {
        for (const auto engine : {DatabaseKind::Redis, DatabaseKind::Valkey, DatabaseKind::AliyunTair}) {
            const auto connActions = nodeActions(QStringLiteral("connection"), true, engine);
            QVERIFY(connActions.contains(NodeAction::FlushRedisAllDatabases));
            QVERIFY(!connActions.contains(NodeAction::FlushRedisDatabase));

            const auto dbActions = nodeActions(QStringLiteral("redisDatabase"), true, engine);
            QVERIFY(dbActions.contains(NodeAction::FlushRedisDatabase));
            QVERIFY(!dbActions.contains(NodeAction::FlushRedisAllDatabases));
        }

        for (const auto engine : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL}) {
            const auto connActions = nodeActions(QStringLiteral("connection"), true, engine);
            QVERIFY(!connActions.contains(NodeAction::FlushRedisAllDatabases));
            QVERIFY(!connActions.contains(NodeAction::FlushRedisDatabase));
        }
    }

    void normalizeDbIndexHandlesPrefixesAndDefaults() {
        QCOMPARE(normalizeRedisDbIndex(QStringLiteral("0")), QStringLiteral("0"));
        QCOMPARE(normalizeRedisDbIndex(QStringLiteral("db12")), QStringLiteral("12"));
        QCOMPARE(normalizeRedisDbIndex(QStringLiteral("DB3")), QStringLiteral("3"));
        QCOMPARE(normalizeRedisDbIndex(QString{}, QStringLiteral("db5")), QStringLiteral("5"));
        QCOMPARE(normalizeRedisDbIndex(QString{}, QString{}), QStringLiteral("0"));
    }

    void confirmationMessagesCoverModesAndProduction() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Redis;
        profile.name = QStringLiteral("cache-main");
        profile.host = QStringLiteral("127.0.0.1");
        profile.port = 6379;
        profile.database = QStringLiteral("2");

        const auto dbStandalone = buildRedisFlushConfirmation(profile, false, QStringLiteral("db4"));
        QCOMPARE(dbStandalone.command, QStringLiteral("FLUSHDB"));
        QCOMPARE(dbStandalone.dbIndex, QStringLiteral("4"));
        QVERIFY(dbStandalone.message.contains(QStringLiteral("FLUSHDB")));
        QVERIFY(dbStandalone.message.contains(QStringLiteral("db4")));
        QVERIFY(!dbStandalone.message.contains(QStringLiteral("【生产环境】")));

        profile.redis.mode = RedisMode::Cluster;
        profile.environment = ConnectionEnvironment::Production;
        const auto allClusterProd = buildRedisFlushConfirmation(profile, true);
        QCOMPARE(allClusterProd.command, QStringLiteral("FLUSHALL"));
        QVERIFY(allClusterProd.message.contains(QStringLiteral("FLUSHALL")));
        QVERIFY(allClusterProd.message.contains(QStringLiteral("集群命令连接所在节点的")));
        QVERIFY(allClusterProd.message.contains(QStringLiteral("【生产环境】")));

        profile.redis.mode = RedisMode::Sentinel;
        profile.environment = ConnectionEnvironment::Development;
        const auto dbSentinel = buildRedisFlushConfirmation(profile, false);
        QVERIFY(dbSentinel.message.contains(QStringLiteral("当前主节点的")));
        QVERIFY(dbSentinel.message.contains(QStringLiteral("db2")));
    }

    void contextActionMetadataAndEnabledState() {
        QWidget host;
        QMenu menu(&host);
        CatalogNode node;
        node.kind = QStringLiteral("redisDatabase");
        node.database = QStringLiteral("3");

        auto *dbAct = addRedisFlushContextAction(
            menu, &host, false, QStringLiteral("r1"), node, true, {}, {}, {});
        QVERIFY(dbAct != nullptr);
        QCOMPARE(dbAct->objectName(), QStringLiteral("contextFlushRedisDatabase"));
        QCOMPARE(dbAct->text(), QStringLiteral("清空数据库"));
        QVERIFY(dbAct->isEnabled());
        QVERIFY(!dbAct->text().contains(QStringLiteral("…")));
        QVERIFY(!dbAct->text().contains(QStringLiteral("...")));

        auto *allAct = addRedisFlushContextAction(
            menu, &host, true, QStringLiteral("r1"), {}, false, {}, {}, {});
        QVERIFY(allAct != nullptr);
        QCOMPARE(allAct->objectName(), QStringLiteral("contextFlushRedisAllDatabases"));
        QCOMPARE(allAct->text(), QStringLiteral("清空所有数据库"));
        QVERIFY(!allAct->isEnabled());
        QVERIFY(!allAct->text().contains(QStringLiteral("…")));
        QVERIFY(!allAct->text().contains(QStringLiteral("...")));
    }
};

QTEST_MAIN(RedisFlushActionTest)
#include "redis_flush_action_test.moc"
