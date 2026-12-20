// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/database_types.hpp"
#include <QByteArray>
#include <QPair>
#include <QStringList>
#include <QVector>

namespace quesail {
struct RedisScanRequest;
struct RedisCommand {
    QVector<QByteArray> arguments;
    QString error;
};
enum class RedisConsoleCommand { Ordinary, SwitchDatabase, FlushDatabase, FlushInstance };
RedisCommand parseRedisCommand(const QString&);
RedisConsoleCommand classifyRedisConsoleCommand(const RedisCommand &);
bool isRedisReadCommand(const QVector<QByteArray>&);
bool supportsClusterLogicalDatabases(DatabaseKind,const QString& version);
QStringList redisCommandNames();
QString quoteRedisArgument(const QByteArray&);
int redisScanCountHint(const RedisScanRequest&);
int redisScanMaxEmptyPages(const RedisScanRequest&);

enum class RedisClusterRedirectKind { None, Moved, Ask };
struct RedisClusterRedirect {
    RedisClusterRedirectKind kind = RedisClusterRedirectKind::None;
    int slot = -1;
    QString host;
    int port = 0;
    bool isValid() const {
        return kind != RedisClusterRedirectKind::None && slot >= 0 && slot < 16384 &&
               !host.isEmpty() && port > 0 && port <= 65535;
    }
};
RedisClusterRedirect parseRedisClusterRedirect(const QString& errorMessage);
bool shouldFollowRedisRedirect(int hopCount, int maxHops = 5);

struct RedisKeyspaceDbStats {
    int dbIndex = 0;
    qint64 keys = 0;
    qint64 expires = 0;
    qint64 avgTtlMs = 0;
};
struct RedisClusterKeySummary {
    qint64 totalKeys = 0;
    qint64 totalExpires = 0;
    int nodeCount = 0;
    QVector<RedisKeyspaceDbStats> databases;
};
QVector<RedisKeyspaceDbStats> parseRedisKeyspaceInfo(const QString& infoOutput);
RedisClusterKeySummary aggregateRedisClusterKeyCounts(const QStringList& masterNodeInfoOutputs);

struct RedisClusterScanCursor {
    int nodeIndex = 0;
    QByteArray nodeCursor = QByteArrayLiteral("0");
    bool completed = false;
};
QString encodeRedisClusterScanCursor(const RedisClusterScanCursor& state);
RedisClusterScanCursor decodeRedisClusterScanCursor(const QString& encoded);
RedisClusterScanCursor advanceRedisClusterScanCursor(const RedisClusterScanCursor& current,
                                                     const QByteArray& nextNodeCursor,
                                                     int totalMasterNodes);
QString remapRedisClusterRedirectHost(const QString& redirectHost, const QString& configuredSeedHost);
QStringList buildRedisSafeScanCommand(const QByteArray& cursor, const QString& pattern = {}, int count = 200);
struct RedisTlsEndpointConfig {
    bool useTls = false;
    QString sniHost;
    bool requiresServerNameIndication = false;
};
RedisTlsEndpointConfig resolveRedisTlsEndpoint(const QString& host, bool tlsEnabled,
                                               const QString& overrideSni = {});

struct RedisNewKeySpec {
    QString key;
    QString type = QStringLiteral("string");
    QString value;
    QString field;
    double score = 0.0;
    qint64 ttlSeconds = 0;
    bool allowEmptyValue = false;
};
struct RedisNewKeyPlan {
    bool valid = false;
    QVector<QStringList> commands;
    QString error;
};
RedisNewKeyPlan buildRedisCreateKeyCommands(const RedisNewKeySpec& spec);

struct RedisKeyRowSummary {
    QString key;
    QString type;
    qint64 ttlSeconds = -2;
    QString valuePreview;
};
enum class RedisTtlFilter {
    All,
    PersistentOnly,
    ExpiringOnly,
    ExpiringWithinSeconds
};
QString formatRedisTtlLabel(qint64 ttlSeconds);
QVector<RedisKeyRowSummary> filterRedisKeyRows(const QVector<RedisKeyRowSummary>& rows,
                                               const QString& keyPattern = {},
                                               RedisTtlFilter ttlFilter = RedisTtlFilter::All,
                                               qint64 maxTtlSeconds = 3600);
enum class RedisKeySortField { KeyName, Type, Ttl };
QVector<RedisKeyRowSummary> sortRedisKeyRows(const QVector<RedisKeyRowSummary>& rows,
                                             RedisKeySortField field,
                                             bool ascending = true);

struct PhpSerializedPreviewResult {
    bool looksLikePhpSerialized = false;
    bool containsNullBytes = false;
    QString displayPreview;
    QByteArray rawBytes;
};

PhpSerializedPreviewResult inspectPhpSerializedRedisValue(const QByteArray& rawBytes,
                                                         int maxPreviewBytes = 65536);
QByteArray decodePhpSerializedNulEscapes(const QString& escapedText);

struct RedisBitmapPreview {
    qint64 totalBytes = 0;
    qint64 totalBits = 0;
    qint64 setBitCount = 0;
    bool truncated = false;
    QString bitStringPreview;
    QVector<qint64> firstSetOffsets;
};

RedisBitmapPreview formatBoundedRedisBitmapPreview(const QByteArray& rawBytes,
                                                   int maxPreviewBytes = 4096,
                                                   int maxSetOffsets = 256);

struct CborDecodeResult {
    bool valid = false;
    QString jsonPreview;
    bool truncated = false;
    QString error;
};

CborDecodeResult decodeCborToJsonPreview(const QByteArray& cborBytes,
                                           int maxDepth = 16,
                                           int maxItems = 1000);
QString formatRedisJsonValueOrArray(const QString& rawText,
                                    bool pretty = true,
                                    int maxOutputBytes = 262144);

struct RedisListRangeWindow {
    qint64 startIndex = 0;
    qint64 stopIndex = -1;
    bool reverseDisplay = false;
};

RedisListRangeWindow computeRedisListRangeWindow(qint64 totalLength,
                                                 int pageIndex,
                                                 int pageSize,
                                                 bool descending = false);

bool isRedisTimeSeriesType(const QString& typeName);
QStringList buildRedisTimeSeriesRangeArgs(const QString& key,
                                          const QString& fromTs = QStringLiteral("-"),
                                          const QString& toTs = QStringLiteral("+"),
                                          int count = 500);
QString extractRedisClusterHashTag(const QString& key);
QStringList splitRedisKeyTreeSegmentsPreservingHashTags(const QString& key,
                                                       QChar delimiter = QLatin1Char(':'));
bool shouldFallbackFromRedisCommandIntrospection(const QString& serverError);

int clampRedisScanMaxKeysLimit(int requestedMaxKeys);
bool shouldSendRedisSelectDbCommand(int dbIndex, bool isClusterMode);
QStringList filterAndCollectRedisKeys(const QStringList& allKeys,
                                       const QStringList& patternsOrKeys);
struct ManagedRedisEndpointProfile {
    QString provider;
    bool clusterMode = false;
    bool tlsRequired = false;
    int defaultPort = 6379;
    QString sniHost;
};
ManagedRedisEndpointProfile detectManagedRedisEndpointProfile(const QString& host, int port = 0);
QString normalizeRedisKeySearchPattern(const QString& rawSearch, bool escapeGlobMeta = false);
QString unescapeJsonUnicodeEscapesToUtf8(const QString& rawJsonText);
struct RedisHierarchicalScanBudget {
    int scanCount = 200;
    int maxKeysPerBatch = 1000;
    int maxDepth = 4;
    bool incremental = true;
};
struct RedisHierarchicalScanPlan {
    bool shouldLoadChildren = false;
    QString matchPattern;
    int countArg = 200;
    int maxKeysToCollect = 1000;
};
RedisHierarchicalScanPlan planRedisHierarchicalScan(const QString& prefix,
                                                    const QString& delimiter,
                                                    int currentDepth,
                                                    const RedisHierarchicalScanBudget& budget = {});
bool isRedisGetRangeOutOfBoundsError(const QString& errorText);
QStringList buildRedisBoundedStringPreviewCommand(const QString& key,
                                                  qint64 knownLength,
                                                  qint64 maxBytes = 65536);
struct RedisHScanNextStep {
    QString nextCursor;
    bool hasMore = false;
    QStringList commandArgs;
};
RedisHScanNextStep buildRedisHScanNextStep(const QString& key,
                                           const QString& previousCursor,
                                           const QString& pattern = QStringLiteral("*"),
                                           int count = 200);
struct RedisFuzzySearchScanPlan {
    bool shouldContinue = false;
    QStringList scanCommandArgs;
};
RedisFuzzySearchScanPlan planRedisFuzzySearchScanStep(const QString& keyword,
                                                      const QString& cursor,
                                                      int collectedSoFar,
                                                      int targetLimit = 500,
                                                      int scanCount = 500);
bool isRedisClientSetNameUnsupportedError(const QString& errorText);
QPair<QString, int> resolveRedisEffectiveEndpoint(const QString& configuredHost,
                                                  int configuredPort,
                                                  bool sshTunnelActive,
                                                  const QString& tunnelLocalHost,
                                                  int tunnelLocalPort);
QByteArray formatPortableRedisRestoreScript(const QVector<QPair<QString, QString>>& stringEntries);
bool shouldPipeFormatterPayloadViaStdin(qint64 payloadBytes, qint64 maxCommandLineBytes = 4096);
}
