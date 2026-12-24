// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "collector.hpp"
#include "http_json.hpp"
#include "http_service_probes.hpp"
#include "quesail/apollo_commands.hpp"
#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QJsonDocument>
#include <QJsonObject>

namespace quesail::http_apollo {

inline QString detect(native::HttpJsonTransport &transport,
                      const native::HttpHeaders &headers,
                      int timeoutMs,
                      const Cancellation &cancel) {
    const auto reply = transport.request("GET", "/openapi/v1/apps", {}, headers, cancel, timeoutMs);
    if (reply.cancelled)
        throw native::ServiceProbeCancelled{};
    if (reply.status != 200)
        return {};
    const auto doc = QJsonDocument::fromJson(reply.body);
    return doc.isArray() ? QStringLiteral("OpenAPI v1") : QString{};
}

inline QueryResult execute(const ConnectionProfile &profile,
                           native::HttpJsonTransport &transport,
                           const native::HttpHeaders &headers,
                           int timeoutMs,
                           const QJsonObject &command,
                           QueryLimits limits,
                           const Cancellation &cancel) {
    QueryResult out;
    try {
        const auto request = apolloCommand(profile, command);
        if (request.writes && profile.readOnly)
            native::fail("此 Apollo 连接处于只读模式。");
        if (request.writes)
            out.executionUnknown = true;
        native::HttpHeaders reqHeaders = headers;
        if (!request.contentType.isEmpty())
            reqHeaders << qMakePair(QByteArray("Content-Type"), request.contentType);
        const auto reply = transport.request(
            request.method, request.path, request.body, reqHeaders, cancel, timeoutMs);
        if (reply.cancelled)
            throw native::ServiceProbeCancelled{};
        return apolloReadResult(request, reply.body, reply.status, limits, cancel);
    } catch (const native::ServiceProbeCancelled &) {
        out.cancelled = true;
    } catch (const std::exception &error) {
        out.error = QString::fromUtf8(error.what());
    }
    return out;
}

} // namespace quesail::http_apollo
