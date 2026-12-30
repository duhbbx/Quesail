// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

constexpr qint64 kEmqxMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kEmqxDefaultTimeoutMs = 15000;
constexpr int kEmqxDefaultPort = 18083;
constexpr int kEmqxMaxItems = 2000;

enum class EmqxResourceKind {
    Clients,
    Subscriptions,
    Rules,
    Bridges,
    Nodes
};

struct EmqxClientInfo {
    QString clientId;
    QString username;
    QString ipAddress;
    bool connected = false;
    int keepalive = 0;
    int protoVer = 0;
    bool cleanStart = false;
    QString node;
    QString rawJson;
};

struct EmqxSubscriptionInfo {
    QString clientId;
    QString topic;
    int qos = 0;
    QString node;
    QString rawJson;
};

struct EmqxRuleInfo {
    QString id;
    bool enable = false;
    QString sql;
    QString description;
    QString rawJson;
};

struct EmqxBridgeInfo {
    QString name;
    QString type;
    bool enable = false;
    QString status;
    QString resourceType;
    QString description;
    QString rawJson;
};

struct EmqxNodeInfo {
    QString node;
    QString version;
    QString nodeStatus;
    QString role;
    qint64 connections = 0;
    QString uptime;
    QString rawJson;
};

struct EmqxSnapshot {
    QVector<EmqxClientInfo> clients;
    QVector<EmqxSubscriptionInfo> subscriptions;
    QVector<EmqxRuleInfo> rules;
    QVector<EmqxBridgeInfo> bridges;
    QVector<EmqxNodeInfo> nodes;
    bool usedConnectorsFallback = false;
    bool truncated = false;
};

struct EmqxOpResult {
    bool ok = false;
    QString message;
    QString error;
    int statusCode = 0;
};

struct EmqxTestResult {
    bool ok = false;
    QString version;
    QString summary;
    QString error;
    int statusCode = 0;
    int nodeCount = 0;
};

/**
 * Builds the normalized HTTP/HTTPS base URL for the EMQX v5 Admin REST API.
 * Defaults to port 18083 and preserves any explicit scheme, port, or base path in profile.host.
 */
QString buildEmqxBaseUrl(const ConnectionProfile &profile);

/**
 * Returns the localized display label for an EMQX workbench resource tab.
 */
QString emqxResourceDisplayName(EmqxResourceKind kind);

/**
 * Pretty-prints a JSON object/array string for the detail viewer; returns trimmed input if invalid JSON.
 */
QString formatEmqxPrettyJson(const QString &rawJson);

/**
 * Redacts in-memory secrets (password, Basic Auth base64 credentials, URL-encoded password) from text.
 */
QString redactEmqxSecret(QString text, const QString &user, const QString &password);

// Pure parsers for EMQX v5 Admin REST API responses (bounded to kEmqxMaxItems).
EmqxTestResult parseEmqxStatusResponse(const QByteArray &body);
QVector<EmqxClientInfo> parseEmqxClientsJson(const QByteArray &json,
                                             QString *errorOut = nullptr,
                                             bool *truncatedOut = nullptr);
QVector<EmqxSubscriptionInfo> parseEmqxSubscriptionsJson(const QByteArray &json,
                                                         QString *errorOut = nullptr,
                                                         bool *truncatedOut = nullptr);
QVector<EmqxRuleInfo> parseEmqxRulesJson(const QByteArray &json,
                                         QString *errorOut = nullptr,
                                         bool *truncatedOut = nullptr);
QVector<EmqxBridgeInfo> parseEmqxBridgesJson(const QByteArray &json,
                                             bool isConnector = false,
                                             QString *errorOut = nullptr,
                                             bool *truncatedOut = nullptr);
QVector<EmqxNodeInfo> parseEmqxNodesJson(const QByteArray &json,
                                         QString *errorOut = nullptr,
                                         bool *truncatedOut = nullptr);

// Runtime HTTP operations (worker-thread safe; 8 MB response cap; credentials stay in memory only).
EmqxTestResult testEmqxConnection(const ConnectionProfile &profile,
                                  int timeoutMs = 6000);
EmqxSnapshot fetchEmqxSnapshot(const ConnectionProfile &profile,
                               QString *errorOut = nullptr,
                               int timeoutMs = kEmqxDefaultTimeoutMs);
QVector<EmqxClientInfo> listEmqxClients(const ConnectionProfile &profile,
                                        int limit = 100,
                                        QString *errorOut = nullptr,
                                        int timeoutMs = kEmqxDefaultTimeoutMs);
QVector<EmqxSubscriptionInfo> listEmqxSubscriptions(const ConnectionProfile &profile,
                                                    int limit = 100,
                                                    QString *errorOut = nullptr,
                                                    int timeoutMs = kEmqxDefaultTimeoutMs);
QVector<EmqxRuleInfo> listEmqxRules(const ConnectionProfile &profile,
                                    QString *errorOut = nullptr,
                                    int timeoutMs = kEmqxDefaultTimeoutMs);
QVector<EmqxBridgeInfo> listEmqxBridges(const ConnectionProfile &profile,
                                        bool *usedConnectorsFallbackOut = nullptr,
                                        QString *errorOut = nullptr,
                                        int timeoutMs = kEmqxDefaultTimeoutMs);
QVector<EmqxNodeInfo> listEmqxNodes(const ConnectionProfile &profile,
                                    QString *errorOut = nullptr,
                                    int timeoutMs = kEmqxDefaultTimeoutMs);
EmqxOpResult kickEmqxClient(const ConnectionProfile &profile,
                            const QString &clientId,
                            int timeoutMs = kEmqxDefaultTimeoutMs);

} // namespace quesail
