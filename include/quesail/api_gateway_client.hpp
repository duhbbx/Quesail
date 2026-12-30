// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QByteArray>
#include <QString>
#include <QVector>

namespace quesail {

constexpr qint64 kApiGatewayMaxReplyBytes = 8 * 1024 * 1024;
constexpr int kApiGatewayDefaultTimeoutMs = 15000;
constexpr int kApiGatewayMaxItems = 2000;

enum class ApiGatewayResourceKind {
    Routes,
    Services,
    Upstreams,
    Plugins,
    Consumers
};

struct ApiGatewayRoute {
    QString id;
    QString name;
    QString uri;
    QString methods;
    QString hosts;
    QString serviceId;
    QString upstreamId;
    QString status;
    QString rawJson;
};

struct ApiGatewayService {
    QString id;
    QString name;
    QString host;
    QString protocol;
    QString port;
    QString upstreamId;
    QString rawJson;
};

struct ApiGatewayUpstream {
    QString id;
    QString name;
    QString type;
    QString nodes;
    QString scheme;
    QString rawJson;
};

struct ApiGatewayPlugin {
    QString id;
    QString name;
    QString scope;
    QString routeId;
    QString serviceId;
    QString consumerId;
    QString status;
    QString rawJson;
};

struct ApiGatewayConsumer {
    QString id;
    QString username;
    QString customId;
    QString tags;
    QString pluginsSummary;
    QString rawJson;
};

struct ApiGatewaySnapshot {
    QVector<ApiGatewayRoute> routes;
    QVector<ApiGatewayService> services;
    QVector<ApiGatewayUpstream> upstreams;
    QVector<ApiGatewayPlugin> plugins;
    QVector<ApiGatewayConsumer> consumers;
    bool truncated = false;
};

struct ApiGatewayOpResult {
    bool ok = false;
    QString message;
    QString error;
    int statusCode = 0;
};

struct ApiGatewayTestResult {
    bool ok = false;
    QString version;
    QString summary;
    QString error;
    int statusCode = 0;
};

/**
 * Builds the normalized HTTP/HTTPS Admin API base URL for Apache APISIX or Kong Gateway.
 * Preserves an explicit scheme/port/base-path in profile.host without double-prefixing.
 */
QString buildApiGatewayBaseUrl(const ConnectionProfile &profile);

/**
 * Returns the localized display label for an API Gateway resource tab.
 */
QString apiGatewayResourceDisplayName(ApiGatewayResourceKind kind);

/**
 * Pretty-prints a JSON object/array string for the detail viewer; returns trimmed input if invalid JSON.
 */
QString formatApiGatewayPrettyJson(const QString &rawJson);

// Apache APISIX Admin API pure parsers (bounded to kApiGatewayMaxItems).
QVector<ApiGatewayRoute> parseApisixRoutesJson(const QByteArray &json,
                                               QString *errorOut = nullptr,
                                               bool *truncatedOut = nullptr);
QVector<ApiGatewayService> parseApisixServicesJson(const QByteArray &json,
                                                   QString *errorOut = nullptr,
                                                   bool *truncatedOut = nullptr);
QVector<ApiGatewayUpstream> parseApisixUpstreamsJson(const QByteArray &json,
                                                     QString *errorOut = nullptr,
                                                     bool *truncatedOut = nullptr);
QVector<ApiGatewayPlugin> parseApisixPluginsJson(const QByteArray &json,
                                                 QString *errorOut = nullptr,
                                                 bool *truncatedOut = nullptr);
QVector<ApiGatewayConsumer> parseApisixConsumersJson(const QByteArray &json,
                                                     QString *errorOut = nullptr,
                                                     bool *truncatedOut = nullptr);

// Kong Admin API pure parsers (bounded to kApiGatewayMaxItems).
ApiGatewayTestResult parseKongStatusJson(const QByteArray &json);
QVector<ApiGatewayRoute> parseKongRoutesJson(const QByteArray &json,
                                             QString *errorOut = nullptr,
                                             bool *truncatedOut = nullptr);
QVector<ApiGatewayService> parseKongServicesJson(const QByteArray &json,
                                                 QString *errorOut = nullptr,
                                                 bool *truncatedOut = nullptr);
QVector<ApiGatewayUpstream> parseKongUpstreamsJson(const QByteArray &json,
                                                   QString *errorOut = nullptr,
                                                   bool *truncatedOut = nullptr);
QVector<ApiGatewayPlugin> parseKongPluginsJson(const QByteArray &json,
                                               QString *errorOut = nullptr,
                                               bool *truncatedOut = nullptr);
QVector<ApiGatewayConsumer> parseKongConsumersJson(const QByteArray &json,
                                                   QString *errorOut = nullptr,
                                                   bool *truncatedOut = nullptr);

// Runtime HTTP operations (worker-thread safe; 8 MB response cap; credentials stay in memory only).
ApiGatewayTestResult testApiGatewayConnection(const ConnectionProfile &profile,
                                              int timeoutMs = 6000);
ApiGatewaySnapshot fetchApiGatewaySnapshot(const ConnectionProfile &profile,
                                           QString *errorOut = nullptr,
                                           int timeoutMs = kApiGatewayDefaultTimeoutMs);
QVector<ApiGatewayRoute> listApiGatewayRoutes(const ConnectionProfile &profile,
                                              QString *errorOut = nullptr,
                                              int timeoutMs = kApiGatewayDefaultTimeoutMs);
QVector<ApiGatewayService> listApiGatewayServices(const ConnectionProfile &profile,
                                                  QString *errorOut = nullptr,
                                                  int timeoutMs = kApiGatewayDefaultTimeoutMs);
QVector<ApiGatewayUpstream> listApiGatewayUpstreams(const ConnectionProfile &profile,
                                                    QString *errorOut = nullptr,
                                                    int timeoutMs = kApiGatewayDefaultTimeoutMs);
QVector<ApiGatewayPlugin> listApiGatewayPlugins(const ConnectionProfile &profile,
                                                QString *errorOut = nullptr,
                                                int timeoutMs = kApiGatewayDefaultTimeoutMs);
QVector<ApiGatewayConsumer> listApiGatewayConsumers(const ConnectionProfile &profile,
                                                    QString *errorOut = nullptr,
                                                    int timeoutMs = kApiGatewayDefaultTimeoutMs);
ApiGatewayOpResult deleteApiGatewayRoute(const ConnectionProfile &profile,
                                         const QString &routeId,
                                         int timeoutMs = kApiGatewayDefaultTimeoutMs);

} // namespace quesail
