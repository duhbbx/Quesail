// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

constexpr qint64 kTiKvPdMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kTiKvPdDefaultTimeoutMs = 15000;
constexpr int kTiKvPdDefaultPort = 2379;
constexpr int kTiKvPdDefaultRegionsLimit = 200;
constexpr int kTiKvPdMaxItems = 2000;

enum class TiKvPdResourceKind {
    Stores,
    Regions,
    HotRead,
    HotWrite,
    Rules,
    Health
};

struct TiKvPdStore {
    QString id;
    QString address;
    QString version;
    QString state;
    QString capacity;
    QString available;
    QString usedSize;
    qint64 regionCount = 0;
    qint64 leaderCount = 0;
    QString labels;
    QString rawJson;
};

struct TiKvPdRegion {
    QString id;
    QString startKey;
    QString endKey;
    QString leaderStoreId;
    qint64 approximateSizeMb = 0;
    qint64 approximateKeys = 0;
    QString peers;
    QString rawJson;
};

struct TiKvPdHotStat {
    QString storeId;
    QString regionId;
    QString role; // leader / peer
    qint64 flowBytes = 0;
    qint64 flowKeys = 0;
    qint64 flowQuery = 0;
    qint64 hotDegree = 0;
    QString lastUpdateTime;
    QString rawJson;
};

struct TiKvPdPlacementRule {
    QString groupId;
    QString id;
    QString role;
    qint64 count = 0;
    QString startKey;
    QString endKey;
    QString constraints;
    QString rawJson;
};

struct TiKvPdHealthMember {
    QString name;
    QString memberId;
    QString clientUrls;
    bool healthy = false;
    QString rawJson;
};

struct TiKvPdSnapshot {
    QString version;
    QVector<TiKvPdStore> stores;
    QVector<TiKvPdRegion> regions;
    QVector<TiKvPdHotStat> hotReads;
    QVector<TiKvPdHotStat> hotWrites;
    QVector<TiKvPdPlacementRule> rules;
    QVector<TiKvPdHealthMember> healthMembers;
    bool truncated = false;
};

struct TiKvPdTestResult {
    bool ok = false;
    QString version;
    int totalMembers = 0;
    int healthyMembers = 0;
    QString summary;
    QString error;
    int statusCode = 0;
};

/**
 * Builds the normalized HTTP/HTTPS base URL for TiKV Placement Driver (PD) HTTP API.
 * Preserves an explicit scheme/port/base-path in profile.host without double-prefixing.
 */
QString buildTiKvPdBaseUrl(const ConnectionProfile &profile);

/**
 * Returns the localized display label for a TiKV / PD workbench tab.
 */
QString tikvPdResourceDisplayName(TiKvPdResourceKind kind);

/**
 * Pretty-prints a JSON object/array string for the detail viewer; returns trimmed input if invalid JSON.
 */
QString formatTiKvPdPrettyJson(const QString &rawJson);

/**
 * Redacts credentials (password, user:password base64, URL-encoded password, proxy password) from error text.
 */
QString redactTiKvPdSecrets(QString text, const ConnectionProfile &profile);

// Pure JSON parsers (bounded to kTiKvPdMaxItems).
QString parseTiKvPdVersionJson(const QByteArray &json, QString *errorOut = nullptr);
QVector<TiKvPdHealthMember> parseTiKvPdHealthJson(const QByteArray &json,
                                                   QString *errorOut = nullptr,
                                                   bool *truncatedOut = nullptr);
QVector<TiKvPdStore> parseTiKvPdStoresJson(const QByteArray &json,
                                            QString *errorOut = nullptr,
                                            bool *truncatedOut = nullptr);
QVector<TiKvPdRegion> parseTiKvPdRegionsJson(const QByteArray &json,
                                              QString *errorOut = nullptr,
                                              bool *truncatedOut = nullptr);
QVector<TiKvPdHotStat> parseTiKvPdHotspotJson(const QByteArray &json,
                                              QString *errorOut = nullptr,
                                              bool *truncatedOut = nullptr);
QVector<TiKvPdPlacementRule> parseTiKvPdRulesJson(const QByteArray &json,
                                                  QString *errorOut = nullptr,
                                                  bool *truncatedOut = nullptr);

// Runtime HTTP operations (worker-thread safe; 8 MB response cap; credentials stay in memory only).
TiKvPdTestResult testTiKvPdConnection(const ConnectionProfile &profile, int timeoutMs = 6000);
TiKvPdSnapshot fetchTiKvPdSnapshot(const ConnectionProfile &profile,
                                   QString *errorOut = nullptr,
                                   int regionsLimit = kTiKvPdDefaultRegionsLimit,
                                   int timeoutMs = kTiKvPdDefaultTimeoutMs);
QVector<TiKvPdStore> listTiKvPdStores(const ConnectionProfile &profile,
                                      QString *errorOut = nullptr,
                                      int timeoutMs = kTiKvPdDefaultTimeoutMs);
QVector<TiKvPdRegion> listTiKvPdRegions(const ConnectionProfile &profile,
                                        int limit = kTiKvPdDefaultRegionsLimit,
                                        QString *errorOut = nullptr,
                                        int timeoutMs = kTiKvPdDefaultTimeoutMs);
QVector<TiKvPdHotStat> listTiKvPdHotspot(const ConnectionProfile &profile,
                                         bool isWrite,
                                         QString *errorOut = nullptr,
                                         int timeoutMs = kTiKvPdDefaultTimeoutMs);
QVector<TiKvPdPlacementRule> listTiKvPdRules(const ConnectionProfile &profile,
                                             QString *errorOut = nullptr,
                                             int timeoutMs = kTiKvPdDefaultTimeoutMs);
QVector<TiKvPdHealthMember> listTiKvPdHealth(const ConnectionProfile &profile,
                                             QString *errorOut = nullptr,
                                             int timeoutMs = kTiKvPdDefaultTimeoutMs);

} // namespace quesail
