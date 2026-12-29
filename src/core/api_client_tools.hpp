// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// HTTP / REST / GraphQL
struct ApiHttpRequest {
    QString method = QStringLiteral("GET");
    QString url;
    QMap<QString, QString> headers;
    QByteArray body;
    int timeoutMs = 15000;
    int maxResponseBytes = 4 * 1024 * 1024;
    bool ignoreSslErrors = false;
};

struct ApiHttpResponse {
    int statusCode = 0;
    QMap<QString, QString> headers;
    QByteArray body;
    qint64 elapsedMs = 0;
    bool truncated = false;
    QString error;
};

QByteArray buildGraphQlRequestBody(const QString &query, const QString &variablesJson = {}, const QString &operationName = {});
ApiHttpResponse executeApiHttpRequest(const ApiHttpRequest &req);
QString prettyPrintJsonIfValid(const QByteArray &data);

// RFC 6455 WebSocket helper & lightweight client
QByteArray computeWebSocketAcceptKey(const QByteArray &clientKeyBase64);
QByteArray encodeWebSocketClientFrame(const QByteArray &payload, quint8 opcode = 0x1, const QByteArray &maskKey = {});
bool decodeWebSocketServerFrame(const QByteArray &buffer, quint8 *opcodeOut, QByteArray *payloadOut, int *consumedOut);
bool probeWebSocketEndpoint(const QString &urlStr, QString *statusOut = nullptr, QString *errorOut = nullptr, int timeoutMs = 5000);

// gRPC via grpcurl bridge
struct GrpcCallResult {
    bool ok = false;
    QString output;
    QString error;
};

QStringList listGrpcServices(const QString &target, bool plaintext = true, const QString &protoPath = {}, QString *errorOut = nullptr);
GrpcCallResult invokeGrpcUnary(const QString &target,
                               const QString &fullMethod,
                               const QString &jsonPayload,
                               const QMap<QString, QString> &metadata = {},
                               bool plaintext = true,
                               const QString &protoPath = {},
                               int timeoutMs = 15000);

} // namespace quesail
