// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QString>

#include <memory>

namespace quesail {

inline constexpr quint32 kMinWorkerRpcFrameBytes = 2u;
inline constexpr quint32 kMaxWorkerRpcFrameBytes = 16u * 1024u * 1024u;

/**
 * Standard JSON-RPC 2.0 and Quesail worker error codes.
 */
enum class WorkerRpcErrorCode : int {
    ParseError = -32700,
    InvalidRequest = -32600,
    MethodNotFound = -32601,
    InvalidParams = -32602,
    ExecutionError = -32603,
    ConnectionFailed = -32001,
    Cancelled = -32002,
    WorkerBusy = -32003,
    ReadOnlyViolation = -32004,
};

/**
 * Frame decode status for length-prefixed JSON-RPC 2.0 messages.
 */
enum class WorkerFrameDecodeStatus {
    Ok,
    Incomplete,
    Invalid,
};

/**
 * Encodes a UTF-8 JSON-RPC 2.0 payload with a 4-byte big-endian uint32 length prefix.
 * Returns an empty QByteArray if payload length is outside [2, 16 MiB].
 */
QByteArray encodeWorkerRpcFrame(const QByteArray &jsonPayload, QString *error = nullptr);

/**
 * Decodes one length-prefixed JSON-RPC 2.0 frame from buffer, removing consumed bytes on Ok.
 */
WorkerFrameDecodeStatus tryDecodeWorkerRpcFrame(QByteArray &buffer,
                                                QByteArray &payloadOut,
                                                QString *error = nullptr);

/**
 * Encodes a JSON-RPC 2.0 success response object into a length-prefixed frame.
 */
QByteArray encodeWorkerRpcSuccessFrame(const QJsonValue &id, const QJsonValue &result);

/**
 * Encodes a JSON-RPC 2.0 error response object into a length-prefixed frame.
 */
QByteArray encodeWorkerRpcErrorFrame(const QJsonValue &id,
                                     int code,
                                     const QString &message,
                                     const QJsonValue &data = QJsonValue());

/**
 * Parses a driver key (including common aliases such as "postgresql") into DatabaseKind.
 */
DatabaseKind parseWorkerDriverKind(const QString &driverKey);

/**
 * Parses a transient ConnectionProfile payload from RPC params without persisting secrets.
 */
bool parseWorkerConnectionProfile(const QJsonObject &obj,
                                  const QString &databaseOverride,
                                  ConnectionProfile &profileOut,
                                  QString *error = nullptr);

/**
 * Scrubs any occurrence of a transient password from diagnostic or error strings.
 */
QString scrubWorkerSecret(const QString &text, const QString &password);

/**
 * Configuration for the resident Quesail Worker JSON-RPC 2.0 Unix socket server.
 */
struct WorkerServerConfig {
    QString socketPath;
    int fastWorkers = 8;
    int queryWorkers = 32;
    int poolIdleSeconds = 300;
    int maxPoolConnections = 64;
    int maxPendingFastTasks = 128;
    int maxPendingQueryTasks = 128;
};

/**
 * Resident JSON-RPC 2.0 execution engine listening on a 0600 Unix Domain Socket
 * with dual-lane worker pools and a tenant/connection/readOnly-isolated session pool.
 */
class WorkerRpcServer final : public QObject {
    Q_OBJECT
public:
    explicit WorkerRpcServer(WorkerServerConfig config, QObject *parent = nullptr);
    ~WorkerRpcServer() override;

    bool start(QString *error = nullptr);
    void stop();
    bool isListening() const;
    QString socketPath() const;

    int pooledConnectionCount() const;
    int evictIdleConnections(qint64 maxIdleMs = -1);

    /**
     * Dispatches a single JSON-RPC request synchronously on the calling thread.
     */
    QJsonObject handleRpcRequestForTest(const QJsonObject &request,
                                        const Cancellation &cancel = cancellation());

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace quesail
