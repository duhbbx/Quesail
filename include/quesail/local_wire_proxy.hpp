// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QByteArray>
#include <QHash>
#include <QMetaType>
#include <QMutex>
#include <QObject>
#include <QQueue>
#include <QString>
#include <QThread>
#include <QVector>
#include <QtGlobal>

namespace quesail {

/** Supported wire protocol modes for the local transparent SQL proxy. */
enum class WireProtocolKind {
    Auto,
    MySql,
    PostgreSql,
    SqlServerTds,
    HttpSql,
    RedisResp,
    GenericTcp
};

/** Returns a human-readable display name for a wire protocol kind. */
QString wireProtocolName(WireProtocolKind kind);

/** Configuration for starting LocalWireProxyServer. */
struct WireProxyConfig {
    QString listenHost = QStringLiteral("127.0.0.1");
    quint16 listenPort = 13306;
    QString upstreamHost = QStringLiteral("127.0.0.1");
    quint16 upstreamPort = 3306;
    WireProtocolKind protocol = WireProtocolKind::Auto;
    bool upstreamTls = false;
    bool ignoreTlsErrors = false;
    int slowThresholdMs = 200;
    int maxEvents = 5000;
    int maxSqlPreviewBytes = 32768;
    int nPlusOneWindowMs = 2000;
    int nPlusOneThreshold = 5;
};

/** A single captured request/response event observed on the wire proxy. */
struct WireCaptureEvent {
    quint64 id = 0;
    quint64 sessionId = 0;
    qint64 timestampMs = 0;
    WireProtocolKind protocol = WireProtocolKind::GenericTcp;
    QString command;
    QString sqlText;
    QString fingerprint;
    QString paramsSummary;
    double durationMs = 0.0;
    qint64 requestBytes = 0;
    qint64 responseBytes = 0;
    bool isError = false;
    QString errorMessage;
    bool isSlow = false;
    bool isNPlusOne = false;
    int nPlusOneCount = 0;
};

/** Aggregate runtime statistics for LocalWireProxyServer. */
struct WireProxyStats {
    bool running = false;
    quint16 boundPort = 0;
    int activeSessions = 0;
    quint64 totalSessions = 0;
    quint64 capturedCount = 0;
    quint64 slowCount = 0;
    quint64 errorCount = 0;
    quint64 nPlusOneCount = 0;
    qint64 bytesUp = 0;
    qint64 bytesDown = 0;
};

/** Aggregated hotspot statistics for a normalized SQL fingerprint. */
struct WireNPlusOneHotspot {
    QString fingerprint;
    QString sampleSql;
    int count = 0;
    double avgMs = 0.0;
    double maxMs = 0.0;
};

/** Normalizes SQL/commands into a bounded fingerprint for N+1 grouping. */
QString normalizeSqlFingerprint(const QString &sql);

/** Rolling-window detector for repeated normalized SQL fingerprints (N+1). */
class WireNPlusOneDetector {
public:
    explicit WireNPlusOneDetector(int windowMs = 2000, int threshold = 5, int maxFingerprints = 500);
    void configure(int windowMs, int threshold, int maxFingerprints = 500);
    void clear();
    int observe(const QString &fingerprint, const QString &sampleSql, qint64 nowMs, double durationMs,
                bool *isNPlusOne = nullptr);
    QVector<WireNPlusOneHotspot> hotspots() const;

private:
    struct Entry {
        QString sampleSql;
        QQueue<qint64> timestampsMs;
        int totalCount = 0;
        double totalMs = 0.0;
        double maxMs = 0.0;
        qint64 lastSeenMs = 0;
    };

    int windowMs_ = 2000;
    int threshold_ = 5;
    int maxFingerprints_ = 500;
    QHash<QString, Entry> entries_;
};

/** Pure incremental wire protocol decoder (bounded <= 2 MiB per direction). */
class WireProtocolSessionDecoder {
public:
    static constexpr int kMaxBufferBytes = 2 * 1024 * 1024;

    explicit WireProtocolSessionDecoder(quint64 sessionId = 0,
                                        WireProtocolKind initialProtocol = WireProtocolKind::Auto,
                                        int maxSqlPreviewBytes = 32768);
    void setProtocol(WireProtocolKind protocol);
    WireProtocolKind detectedProtocol() const { return protocol_; }
    void setMaxSqlPreviewBytes(int bytes);
    void reset();

    QVector<WireCaptureEvent> feedClient(const QByteArray &data, qint64 nowMs);
    QVector<WireCaptureEvent> feedServer(const QByteArray &data, qint64 nowMs);

private:
    struct PendingEvent {
        qint64 startMs = 0;
        WireProtocolKind protocol = WireProtocolKind::GenericTcp;
        QString command;
        QString sqlText;
        QString paramsSummary;
        qint64 requestBytes = 0;
        qint64 responseBytes = 0;
        bool isError = false;
        QString errorMessage;
    };

    struct PgPortalState {
        QString stmtName;
        QString sql;
        QString paramsSummary;
    };

    WireProtocolKind detectClientProtocol(const QByteArray &buf) const;
    WireProtocolKind detectServerProtocol(const QByteArray &buf) const;
    QString boundedPreview(const QString &text) const;
    void appendBounded(QByteArray &buf, const QByteArray &data) const;
    WireCaptureEvent finalizePending(const PendingEvent &pending, qint64 nowMs, qint64 respBytes) const;

    QVector<WireCaptureEvent> parseMySqlClient(qint64 nowMs);
    QVector<WireCaptureEvent> parseMySqlServer(qint64 nowMs);
    QVector<WireCaptureEvent> parsePgClient(qint64 nowMs);
    QVector<WireCaptureEvent> parsePgServer(qint64 nowMs);
    QVector<WireCaptureEvent> parseTdsClient(qint64 nowMs);
    QVector<WireCaptureEvent> parseTdsServer(qint64 nowMs);
    QVector<WireCaptureEvent> parseHttpClient(qint64 nowMs);
    QVector<WireCaptureEvent> parseHttpServer(qint64 nowMs);
    QVector<WireCaptureEvent> parseRedisClient(qint64 nowMs);
    QVector<WireCaptureEvent> parseRedisServer(qint64 nowMs);
    QVector<WireCaptureEvent> parseGenericClient(const QByteArray &chunk, qint64 nowMs);
    QVector<WireCaptureEvent> parseGenericServer(const QByteArray &chunk, qint64 nowMs);

    quint64 sessionId_ = 0;
    WireProtocolKind configuredProtocol_ = WireProtocolKind::Auto;
    WireProtocolKind protocol_ = WireProtocolKind::Auto;
    int maxSqlPreviewBytes_ = 32768;

    QByteArray clientBuf_;
    QByteArray serverBuf_;
    QVector<PendingEvent> pending_;

    QHash<quint32, QString> mysqlPrepared_;
    bool pgInStartup_ = true;
    bool pgExpectingSingleByteReply_ = false;
    QHash<QString, QString> pgPrepared_;
    QHash<QString, PgPortalState> pgPortals_;
    QString pgLastParsedSql_;
    QByteArray tdsClientMsg_;
    quint8 tdsClientMsgType_ = 0;
    QByteArray tdsServerMsg_;
    quint8 tdsServerMsgType_ = 0;
};

/** Worker-thread transparent TCP proxy server with optional upstream TLS. */
class LocalWireProxyServer : public QObject {
    Q_OBJECT

public:
    explicit LocalWireProxyServer(QObject *parent = nullptr);
    ~LocalWireProxyServer() override;

    bool isRunning() const;
    WireProxyStats stats() const;
    QVector<WireNPlusOneHotspot> hotspots() const;

public slots:
    void start(const quesail::WireProxyConfig &config);
    void stop();
    void clear();
    void updateSlowThreshold(int ms);

signals:
    void statusChanged(bool running, quint16 boundPort, const QString &error);
    void eventsBatch(const QVector<quesail::WireCaptureEvent> &events);
    void statsUpdated(const quesail::WireProxyStats &stats);

private:
    class Worker;
    QThread workerThread_;
    Worker *worker_ = nullptr;
    mutable QMutex stateMutex_;
    WireProxyStats cachedStats_;
    QVector<WireNPlusOneHotspot> cachedHotspots_;
};

} // namespace quesail

Q_DECLARE_METATYPE(quesail::WireProtocolKind)
Q_DECLARE_METATYPE(quesail::WireProxyConfig)
Q_DECLARE_METATYPE(quesail::WireCaptureEvent)
Q_DECLARE_METATYPE(quesail::WireProxyStats)
Q_DECLARE_METATYPE(quesail::WireNPlusOneHotspot)
