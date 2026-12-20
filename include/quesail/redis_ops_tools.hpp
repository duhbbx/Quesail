// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <deque>
#include <optional>

namespace quesail {

inline constexpr int kRedisBigKeyMaxEntries = 500;
inline constexpr int kRedisBatchTtlMaxKeys = 5000;
inline constexpr int kRedisMonitorMaxEntries = 1000;

struct RedisBigKeyEntry {
    QByteArray rawKey;
    QString displayKey;
    QString type;
    qint64 memoryBytes = 0;
    qint64 ttlSeconds = -2;
    qint64 lfuFreq = -1;
    qint64 elementCount = -1;
};

struct RedisMemoryTypeSummary {
    QString type;
    int keyCount = 0;
    qint64 totalBytes = 0;
    qint64 maxKeyBytes = 0;
};

struct RedisBigKeyReport {
    QVector<RedisBigKeyEntry> topKeys;
    QVector<RedisMemoryTypeSummary> typeSummaries;
    int totalSampledKeys = 0;
    qint64 totalMemoryBytes = 0;
    bool truncated = false;
};

QString normalizeRedisKeyType(const QString &rawType);
qint64 parseRedisMemoryUsageValue(const QVariant &value);
qint64 parseRedisDebugObjectSerializedLength(const QString &debugOutput);
qint64 normalizeRedisTtlSeconds(const QVariant &ttlValue, bool isMilliseconds = false);
qint64 estimateRedisFallbackBytes(const QString &type, qint64 lengthOrCount);
QString formatRedisMemoryBytes(qint64 bytes);
QString formatRedisDisplayKey(const QByteArray &rawKey);
QVector<RedisBigKeyEntry> parseRedisAnalyzeResult(const QueryResult &result);
RedisBigKeyReport aggregateRedisBigKeys(const QVector<RedisBigKeyEntry> &entries,
                                        int maxEntries = kRedisBigKeyMaxEntries);

enum class RedisBatchTtlAction {
    SetTtl,
    Persist,
    Delete
};

struct RedisBatchTtlPlan {
    RedisBatchTtlAction action = RedisBatchTtlAction::SetTtl;
    qint64 ttlSeconds = 0;
    int matchedCount = 0;
    int plannedCount = 0;
    int skippedCount = 0;
    bool capped = false;
    bool valid = false;
    QString summary;
    QString error;
    QVector<QByteArray> plannedKeys;
    QStringList commands;
};

QString normalizeRedisPrefixPattern(const QString &rawPrefix);
RedisBatchTtlPlan buildRedisBatchTtlCommands(const QVector<QByteArray> &keys,
                                             RedisBatchTtlAction action,
                                             qint64 ttlSeconds,
                                             int maxKeys = kRedisBatchTtlMaxKeys);
QStringList chunkRedisCommandLines(const QStringList &commands, int chunkSize = 128);

struct RedisStreamGroupInfo {
    QString name;
    qint64 consumers = 0;
    qint64 pending = 0;
    QString lastDeliveredId;
    std::optional<qint64> entriesRead;
    std::optional<qint64> lag;
};

struct RedisStreamConsumerInfo {
    QString name;
    qint64 pending = 0;
    qint64 idleMs = 0;
    std::optional<qint64> inactiveMs;
};

struct RedisStreamPendingEntry {
    QString messageId;
    QString consumer;
    qint64 idleMs = 0;
    qint64 deliveryCount = 0;
};

QVector<RedisStreamGroupInfo> parseRedisStreamGroupsResult(const QueryResult &result);
QVector<RedisStreamGroupInfo> parseRedisStreamGroupsText(const QString &rawText);
QVector<RedisStreamConsumerInfo> parseRedisStreamConsumersResult(const QueryResult &result);
QVector<RedisStreamConsumerInfo> parseRedisStreamConsumersText(const QString &rawText);
QVector<RedisStreamPendingEntry> parseRedisStreamPendingResult(const QueryResult &result);
QVector<RedisStreamPendingEntry> parseRedisStreamPendingText(const QString &rawText);

QString buildRedisXGroupCreateCommand(const QByteArray &streamKey,
                                      const QString &groupName,
                                      const QString &startId = QStringLiteral("$"),
                                      bool mkstream = true);
QString buildRedisXAckCommand(const QByteArray &streamKey,
                              const QString &groupName,
                              const QStringList &messageIds);

struct RedisClusterSlotRange {
    int startSlot = 0;
    int endSlot = 0;
    QString masterHost;
    int masterPort = 0;
    QString masterNodeId;
    QStringList replicas;
    QString status;

    int slotCount() const {
        return (startSlot >= 0 && endSlot >= startSlot) ? (endSlot - startSlot + 1) : 0;
    }
    QString masterEndpoint() const;
};

struct RedisClusterSlotSummary {
    QVector<RedisClusterSlotRange> ranges;
    int coveredSlots = 0;
    int totalSlots = 16384;
    int missingSlots = 16384;
    bool completeCoverage = false;
    int masterCount = 0;
    int replicaCount = 0;
    QHash<QString, int> slotsPerMaster;
};

RedisClusterSlotSummary parseRedisClusterSlotsResult(const QueryResult &result);
RedisClusterSlotSummary parseRedisClusterSlotsText(const QString &rawText);

struct RedisMonitorEntry {
    QString timestamp;
    QString db;
    QString client;
    QString command;
    QString argsPreview;
    QString rawLine;
};

std::optional<RedisMonitorEntry> parseRedisMonitorLine(const QString &line);
QVector<RedisMonitorEntry> parseRedisClientListToEntries(const QString &clientListText,
                                                         const QString &timestamp = {});

class RedisMonitorRingBuffer {
public:
    explicit RedisMonitorRingBuffer(int maxEntries = kRedisMonitorMaxEntries);

    int maxEntries() const { return maxEntries_; }
    int size() const { return int(entries_.size()); }
    void clear();
    void push(RedisMonitorEntry entry);
    void pushBatch(const QVector<RedisMonitorEntry> &entries);
    QVector<RedisMonitorEntry> entries(const QString &keywordFilter = {}) const;

private:
    int maxEntries_ = kRedisMonitorMaxEntries;
    std::deque<RedisMonitorEntry> entries_;
};

} // namespace quesail
