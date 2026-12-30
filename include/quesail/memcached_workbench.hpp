// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace quesail {

/**
 * Detected engine identity for Redis-protocol compatible servers.
 */
struct RedisEngineIdentity {
    DatabaseKind detectedKind = DatabaseKind::Redis;
    QString engineName;
    QString version;
    bool isDragonfly = false;
    bool isGarnet = false;
    bool isValkey = false;
    bool isTair = false;
};

/**
 * Detects whether a Redis INFO SERVER response belongs to Dragonfly, Garnet,
 * Valkey, Aliyun Tair, or standard Redis.
 */
RedisEngineIdentity detectRedisEngineInfo(const QString &infoServerText);

/**
 * Per-slab memory and traffic metrics parsed from `stats slabs` and `stats items`.
 */
struct MemcachedSlabInfo {
    int slabId = 0;
    qint64 chunkSize = 0;
    qint64 chunksPerPage = 0;
    qint64 totalPages = 0;
    qint64 totalChunks = 0;
    qint64 usedChunks = 0;
    qint64 freeChunks = 0;
    qint64 memRequested = 0;
    qint64 getHits = 0;
    qint64 cmdSet = 0;
    qint64 evictions = 0;
};

/**
 * Aggregated server overview parsed from Memcached `stats`.
 */
struct MemcachedServerSummary {
    QString version;
    qint64 uptimeSeconds = 0;
    qint64 currItems = 0;
    qint64 totalItems = 0;
    qint64 bytesUsed = 0;
    qint64 limitMaxBytes = 0;
    qint64 getHits = 0;
    qint64 getMisses = 0;
    double hitRatePercent = 0.0;
    qint64 evictions = 0;
    qint64 currConnections = 0;
    QMap<QString, QString> rawStats;
};

/**
 * Metadata entry for a single cached item returned by key enumeration.
 */
struct MemcachedKeyEntry {
    QString key;
    qint64 sizeBytes = 0;
    qint64 expiresEpoch = 0;
    int slabId = 0;
};

/**
 * Bounded value payload returned by Memcached `gets` / `get`.
 */
struct MemcachedValueItem {
    bool found = false;
    QString key;
    int flags = 0;
    QByteArray value;
    quint64 casToken = 0;
    bool truncated = false;
    QString error;
};

/**
 * Generic outcome for mutating Memcached commands.
 */
struct MemcachedOpResult {
    bool ok = false;
    QString message;
    QString error;
};

/**
 * Bounded result for Memcached key scanning (`lru_crawler` or `cachedump`).
 */
struct MemcachedScanResult {
    bool ok = false;
    bool truncated = false;
    QString error;
    QVector<MemcachedKeyEntry> keys;
    QString methodUsed;
};

MemcachedServerSummary parseMemcachedStats(const QString &rawText);
QVector<MemcachedSlabInfo> parseMemcachedSlabsStats(const QString &rawText,
                                                    const QString &itemsRawText = {});
QVector<MemcachedKeyEntry> parseMemcachedCachedump(const QString &rawText, int slabId);
QVector<MemcachedKeyEntry> parseMemcachedLruCrawlerMetadump(const QString &rawText);
QString formatMemcachedValuePretty(const QByteArray &raw, bool *isJsonOut = nullptr);

MemcachedServerSummary fetchMemcachedSummary(const ConnectionProfile &profile,
                                             QString *errorOut = nullptr);
QVector<MemcachedSlabInfo> fetchMemcachedSlabs(const ConnectionProfile &profile,
                                               QString *errorOut = nullptr);
MemcachedScanResult scanMemcachedKeys(const ConnectionProfile &profile,
                                      const QString &prefix = {},
                                      int maxKeys = 500);
MemcachedValueItem getMemcachedValue(const ConnectionProfile &profile,
                                     const QString &key,
                                     int maxBytes = 1024 * 1024);
MemcachedOpResult setMemcachedValue(const ConnectionProfile &profile,
                                    const QString &key,
                                    const QByteArray &value,
                                    int exptime = 0,
                                    int flags = 0);
MemcachedOpResult touchMemcachedKey(const ConnectionProfile &profile,
                                    const QString &key,
                                    int exptime);
MemcachedOpResult deleteMemcachedKey(const ConnectionProfile &profile,
                                     const QString &key);
MemcachedOpResult flushMemcachedAll(const ConnectionProfile &profile);

} // namespace quesail
