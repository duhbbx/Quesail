// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_wire_proxy.hpp"

#include <QAbstractSocket>
#include <QDateTime>
#include <QHash>
#include <QHostAddress>
#include <QMetaObject>
#include <QMutexLocker>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#ifndef QT_NO_SSL
#include <QSslError>
#include <QSslSocket>
#endif
#include <algorithm>

namespace quesail {
namespace {

constexpr int kMaxPreparedEntries = 512;
constexpr int kMaxFingerprintLength = 1024;
constexpr int kMaxBatchFlushSize = 128;
constexpr int kFlushIntervalMs = 50;
constexpr int kMaxTdsPacketSize = 65535;
constexpr int kMaxMySqlPacketSize = 16777215;

inline quint8 u8(const QByteArray &b, int o) { return static_cast<quint8>(b.at(o)); }
inline quint16 readU16Le(const QByteArray &b, int o) { return quint16(u8(b, o)) | quint16(u8(b, o + 1) << 8); }
inline quint16 readU16Be(const QByteArray &b, int o) { return quint16(u8(b, o) << 8) | quint16(u8(b, o + 1)); }
inline quint32 readU24Le(const QByteArray &b, int o) {
    return quint32(u8(b, o)) | (quint32(u8(b, o + 1)) << 8) | (quint32(u8(b, o + 2)) << 16);
}
inline quint32 readU32Le(const QByteArray &b, int o) {
    return readU24Le(b, o) | (quint32(u8(b, o + 3)) << 24);
}
inline quint32 readU32Be(const QByteArray &b, int o) {
    return (quint32(u8(b, o)) << 24) | (quint32(u8(b, o + 1)) << 16) | (quint32(u8(b, o + 2)) << 8) | quint32(u8(b, o + 3));
}

QString decodeUtf16Le(const QByteArray &bytes, int offset, int byteLen) {
    if (offset < 0 || byteLen <= 0 || offset + byteLen > bytes.size())
        return {};
    const int units = byteLen / 2;
    QString out;
    out.reserve(units);
    for (int i = 0; i < units; ++i)
        out.append(QChar(readU16Le(bytes, offset + i * 2)));
    return out;
}

QString readCString(const QByteArray &bytes, int &pos, int end) {
    if (pos >= end)
        return {};
    const int nul = bytes.indexOf('\0', pos);
    const int stop = (nul < 0 || nul >= end) ? end : nul;
    const QString s = QString::fromUtf8(bytes.mid(pos, stop - pos));
    pos = (stop == end) ? end : (stop + 1);
    return s;
}

bool isMostlyPrintable(const QString &s) {
    if (s.isEmpty())
        return false;
    int printable = 0;
    for (int i = 0; i < s.size(); ++i) {
        const QChar ch = s.at(i);
        if (ch.isPrint() || ch == QLatin1Char('\n') || ch == QLatin1Char('\r') || ch == QLatin1Char('\t'))
            ++printable;
    }
    return printable * 10 >= s.size() * 8;
}

bool isAsciiDigits(const QByteArray &bytes, int from, int to) {
    if (to <= from || to > bytes.size())
        return false;
    for (int i = from; i < to; ++i) {
        if (bytes.at(i) < '0' || bytes.at(i) > '9')
            return false;
    }
    return true;
}

bool isIdentChar(QChar c) { return c.isLetterOrNumber() || c == QLatin1Char('_'); }

QString extractFirstWordUpper(const QString &sql) {
    const QString t = sql.trimmed();
    int end = 0;
    while (end < t.size() && isIdentChar(t.at(end)))
        ++end;
    return t.left(end).toUpper();
}

bool looksLikeSqlKeywordStart(const QString &word) {
    static const QSet<QString> kStarts = {
        QStringLiteral("SELECT"), QStringLiteral("INSERT"), QStringLiteral("UPDATE"), QStringLiteral("DELETE"),
        QStringLiteral("WITH"),   QStringLiteral("CREATE"), QStringLiteral("ALTER"),  QStringLiteral("DROP"),
        QStringLiteral("EXPLAIN"), QStringLiteral("SHOW"),  QStringLiteral("DESCRIBE"), QStringLiteral("BEGIN"),
        QStringLiteral("COMMIT"), QStringLiteral("ROLLBACK"), QStringLiteral("PRAGMA"), QStringLiteral("USE"),
        QStringLiteral("SET")
    };
    return kStarts.contains(word);
}

QString extractQueryParam(const QByteArray &encoded) {
    const QList<QByteArray> pairs = encoded.split('&');
    for (int i = 0; i < pairs.size(); ++i) {
        const int eq = pairs.at(i).indexOf('=');
        if (eq <= 0)
            continue;
        const QByteArray key = pairs.at(i).left(eq).trimmed().toLower();
        if (key == "query" || key == "sql" || key == "q") {
            QByteArray val = pairs.at(i).mid(eq + 1);
            val.replace('+', ' ');
            return QUrl::fromPercentEncoding(val);
        }
    }
    return {};
}

QStringList redactRedisArgs(const QStringList &args) {
    if (args.isEmpty())
        return args;
    QStringList out = args;
    const QString cmd = out.at(0).toUpper();
    if (cmd == QLatin1String("AUTH")) {
        if (out.size() == 2)
            out[1] = QStringLiteral("***");
        else
            for (int i = 2; i < out.size(); ++i)
                out[i] = QStringLiteral("***");
    } else if (cmd == QLatin1String("HELLO")) {
        for (int i = 1; i < out.size(); ++i) {
            if (out.at(i).compare(QLatin1String("AUTH"), Qt::CaseInsensitive) == 0) {
                const int target = (i + 2 < out.size()) ? (i + 2) : (i + 1);
                if (target < out.size())
                    out[target] = QStringLiteral("***");
                break;
            }
        }
    }
    return out;
}

bool parseRespValue(const QByteArray &buf, int &pos, int depth, QString *outSummary, bool *outIsError) {
    if (depth > 16 || pos >= buf.size()) return false;
    const char type = buf.at(pos);
    const int crlf = buf.indexOf("\r\n", pos);
    if (crlf < 0) return false;
    if (type == '+' || type == '-' || type == ':' || type == '_' || type == '#' || type == ',') {
        if (outIsError && type == '-') *outIsError = true;
        if (outSummary && outSummary->isEmpty()) *outSummary = QString::fromUtf8(buf.mid(pos + 1, crlf - pos - 1));
        pos = crlf + 2; return true;
    }
    if (type == '$' || type == '=') {
        bool ok = false; const int len = buf.mid(pos + 1, crlf - pos - 1).toInt(&ok);
        if (!ok) return false;
        if (len < 0) { pos = crlf + 2; return true; }
        if (crlf + 2 + len + 2 > buf.size()) return false;
        if (outSummary && outSummary->isEmpty()) *outSummary = QString::fromUtf8(buf.mid(crlf + 2, qMin(len, 128)));
        pos = crlf + 2 + len + 2; return true;
    }
    if (type == '*' || type == '~' || type == '%' || type == '>') {
        bool ok = false; const int count = buf.mid(pos + 1, crlf - pos - 1).toInt(&ok);
        if (!ok) return false;
        pos = crlf + 2;
        if (count < 0) return true;
        const int items = (type == '%') ? count * 2 : count;
        if (items > 4096) return false;
        for (int i = 0; i < items; ++i)
            if (!parseRespValue(buf, pos, depth + 1, nullptr, nullptr)) return false;
        return true;
    }
    pos = crlf + 2; return true;
}

bool skipTdsAllHeaders(const QByteArray &msg, int &offset) {
    if (msg.size() - offset < 10) return false;
    const quint32 totalLen = readU32Le(msg, offset);
    if (totalLen < 10 || totalLen > static_cast<quint32>(msg.size() - offset)) return false;
    const quint32 hdrLen = readU32Le(msg, offset + 4);
    const quint16 hdrType = readU16Le(msg, offset + 8);
    if ((hdrType != 1 && hdrType != 2 && hdrType != 3) || hdrLen < 6 || hdrLen > totalLen - 4) return false;
    offset += static_cast<int>(totalLen); return true;
}

QString tdsProcNameById(quint16 id) {
    switch (id) {
    case 1: return QStringLiteral("sp_cursor"); case 2: return QStringLiteral("sp_cursoropen");
    case 3: return QStringLiteral("sp_cursorprepare"); case 4: return QStringLiteral("sp_cursorexecute");
    case 10: return QStringLiteral("sp_executesql"); case 11: return QStringLiteral("sp_prepare");
    case 12: return QStringLiteral("sp_execute"); case 13: return QStringLiteral("sp_prepexec");
    case 14: return QStringLiteral("sp_prepexecrpc"); case 15: return QStringLiteral("sp_unprepare");
    default: return QStringLiteral("proc#%1").arg(id);
    }
}

QString extractTdsErrorToken(const QByteArray &msg) {
    for (int i = 0; i + 12 <= msg.size(); ++i) {
        if (u8(msg, i) != 0xAA) continue;
        const quint16 tokenLen = readU16Le(msg, i + 1);
        const int tokenEnd = i + 3 + static_cast<int>(tokenLen);
        if (tokenLen < 10 || tokenEnd > msg.size() || u8(msg, i + 8) > 26) continue;
        const int msgBytes = static_cast<int>(readU16Le(msg, i + 9)) * 2;
        if (i + 11 + msgBytes > tokenEnd) continue;
        const QString text = decodeUtf16Le(msg, i + 11, msgBytes).trimmed();
        if (!text.isEmpty() && isMostlyPrintable(text))
            return QStringLiteral("MSG %1: %2").arg(readU32Le(msg, i + 3)).arg(text);
    }
    return {};
}

bool parseChunkedBodyEnd(const QByteArray &buf, int bodyStart, int &totalEnd, QByteArray *decodedBody) {
    int pos = bodyStart;
    while (pos < buf.size()) {
        const int crlf = buf.indexOf("\r\n", pos);
        if (crlf < 0) return false;
        QByteArray szLine = buf.mid(pos, crlf - pos);
        const int semi = szLine.indexOf(';');
        if (semi >= 0) szLine = szLine.left(semi);
        bool ok = false; const int chunk = szLine.trimmed().toInt(&ok, 16);
        if (!ok || chunk < 0) return false;
        pos = crlf + 2;
        if (chunk == 0) {
            if (pos + 2 <= buf.size() && buf.mid(pos, 2) == "\r\n") { totalEnd = pos + 2; return true; }
            const int endTr = buf.indexOf("\r\n\r\n", pos);
            if (endTr < 0) return false;
            totalEnd = endTr + 4; return true;
        }
        if (pos + chunk + 2 > buf.size()) return false;
        if (decodedBody && decodedBody->size() < 65536)
            decodedBody->append(buf.mid(pos, qMin(chunk, 65536 - decodedBody->size())));
        pos += chunk + 2;
    }
    return false;
}

bool parseHttpMessage(QByteArray &buf, QList<QByteArray> &lines, QByteArray &body, int &totalLen,
                      bool allowUnbounded, int maxBodyPreview) {
    const int headerEnd = buf.indexOf("\r\n\r\n");
    if (headerEnd < 0) return false;
    lines = buf.left(headerEnd).split('\n');
    int contentLength = -1;
    bool isChunked = false;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray line = lines.at(i).trimmed();
        const int colon = line.indexOf(':');
        if (colon <= 0) continue;
        const QByteArray key = line.left(colon).trimmed().toLower();
        const QByteArray val = line.mid(colon + 1).trimmed();
        if (key == "content-length") contentLength = qMax(0, val.toInt());
        else if (key == "transfer-encoding" && val.toLower().contains("chunked")) isChunked = true;
    }
    const int bodyStart = headerEnd + 4;
    totalLen = bodyStart;
    body.clear();
    if (isChunked) {
        if (!parseChunkedBodyEnd(buf, bodyStart, totalLen, &body)) return false;
    } else if (contentLength >= 0) {
        if (buf.size() < bodyStart + contentLength) return false;
        body = buf.mid(bodyStart, qMin(contentLength, maxBodyPreview));
        totalLen = bodyStart + contentLength;
    } else if (allowUnbounded) {
        body = buf.mid(bodyStart, qMin(buf.size() - bodyStart, maxBodyPreview));
        totalLen = buf.size();
    }
    buf.remove(0, totalLen);
    return true;
}

bool readMySqlFrame(QByteArray &buf, quint8 &seq, QByteArray &payload, int &frameLen, int maxBytes) {
    if (buf.size() < 4) return false;
    const quint32 len = readU24Le(buf, 0);
    if (len > static_cast<quint32>(maxBytes)) { buf.clear(); return false; }
    frameLen = 4 + static_cast<int>(len);
    if (buf.size() < frameLen) return false;
    seq = u8(buf, 3);
    payload = buf.mid(4, static_cast<int>(len));
    buf.remove(0, frameLen);
    return true;
}

bool readTdsPacket(QByteArray &buf, quint8 &type, quint8 &status, QByteArray &payload) {
    if (buf.size() < 8) return false;
    type = u8(buf, 0); status = u8(buf, 1);
    const quint16 len = readU16Be(buf, 2);
    if (len < 8 || len > kMaxTdsPacketSize) { buf.clear(); return false; }
    if (buf.size() < static_cast<int>(len)) return false;
    payload = buf.mid(8, static_cast<int>(len) - 8);
    buf.remove(0, static_cast<int>(len));
    return true;
}

bool readPgFrame(QByteArray &buf, char &tag, QByteArray &payload, int &totalLen, int maxBytes) {
    if (buf.size() < 5) return false;
    tag = buf.at(0);
    const quint32 len = readU32Be(buf, 1);
    if (len < 4 || len > static_cast<quint32>(maxBytes)) { buf.clear(); return false; }
    totalLen = 1 + static_cast<int>(len);
    if (buf.size() < totalLen) return false;
    payload = buf.mid(5, static_cast<int>(len) - 4);
    buf.remove(0, totalLen);
    return true;
}

template <typename Map> void capMapSize(Map &map, int maxSize) {
    if (map.size() > maxSize) map.clear();
}

} // namespace

QString wireProtocolName(WireProtocolKind kind) {
    switch (kind) {
    case WireProtocolKind::Auto: return QStringLiteral("Auto");
    case WireProtocolKind::MySql: return QStringLiteral("MySQL");
    case WireProtocolKind::PostgreSql: return QStringLiteral("PostgreSQL");
    case WireProtocolKind::SqlServerTds: return QStringLiteral("SQL Server (TDS)");
    case WireProtocolKind::HttpSql: return QStringLiteral("HTTP SQL");
    case WireProtocolKind::RedisResp: return QStringLiteral("Redis (RESP)");
    case WireProtocolKind::GenericTcp: return QStringLiteral("Generic TCP");
    }
    return QStringLiteral("Unknown");
}

QString normalizeSqlFingerprint(const QString &sql) {
    if (sql.isEmpty()) return {};
    const int n = sql.size();
    QString out; out.reserve(qMin(n, kMaxFingerprintLength));
    bool lastSpace = true;
    auto pushSpace = [&]() { if (!lastSpace && out.size() < kMaxFingerprintLength) { out.append(QLatin1Char(' ')); lastSpace = true; } };
    auto pushQ = [&]() { if (out.size() < kMaxFingerprintLength) { out.append(QLatin1Char('?')); lastSpace = false; } };
    auto prevIdent = [&]() { return !out.isEmpty() && !lastSpace && isIdentChar(out.at(out.size() - 1)); };
    for (int i = 0; i < n && out.size() < kMaxFingerprintLength; ) {
        const QChar c = sql.at(i);
        if (c == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            for (i += 2; i < n && sql.at(i) != QLatin1Char('\n'); ++i) {}
            pushSpace();
        } else if (c == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            for (i += 2; i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')); ++i) {}
            i = qMin(n, i + 2); pushSpace();
        } else if (c.isSpace()) { pushSpace(); ++i; }
        else if (c == QLatin1Char('\'')) {
            for (++i; i < n; ) {
                if (sql.at(i) == QLatin1Char('\\') && i + 1 < n) { i += 2; continue; }
                if (sql.at(i) == QLatin1Char('\'')) { if (i + 1 < n && sql.at(i + 1) == QLatin1Char('\'')) { i += 2; continue; } ++i; break; }
                ++i;
            }
            pushQ();
        } else if (c == QLatin1Char('0') && i + 1 < n && !prevIdent() && (sql.at(i + 1) == QLatin1Char('x') || sql.at(i + 1) == QLatin1Char('X'))) {
            for (i += 2; i < n && (sql.at(i).isDigit() || (sql.at(i).toLower() >= QLatin1Char('a') && sql.at(i).toLower() <= QLatin1Char('f'))); ++i) {}
            pushQ();
        } else if ((c == QLatin1Char('x') || c == QLatin1Char('X')) && i + 1 < n && !prevIdent() && sql.at(i + 1) == QLatin1Char('\'')) {
            for (i += 2; i < n && sql.at(i) != QLatin1Char('\''); ++i) {}
            if (i < n) ++i;
            pushQ();
        } else if (c.isDigit() && !prevIdent()) {
            for (++i; i < n && (sql.at(i).isDigit() || sql.at(i) == QLatin1Char('.')); ++i) {}
            if (i < n && (sql.at(i) == QLatin1Char('e') || sql.at(i) == QLatin1Char('E'))) {
                const int j = i + 1 + ((i + 1 < n && (sql.at(i + 1) == QLatin1Char('+') || sql.at(i + 1) == QLatin1Char('-'))) ? 1 : 0);
                if (j < n && sql.at(j).isDigit()) for (i = j; i < n && sql.at(i).isDigit(); ++i) {}
            }
            pushQ();
        } else if (c == QLatin1Char('=') &&
                   !(i > 0 && (sql.at(i - 1) == QLatin1Char('<') || sql.at(i - 1) == QLatin1Char('>') ||
                               sql.at(i - 1) == QLatin1Char('!') || sql.at(i - 1) == QLatin1Char('='))) &&
                   !(i + 1 < n && sql.at(i + 1) == QLatin1Char('='))) {
            pushSpace();
            if (out.size() < kMaxFingerprintLength) { out.append(c); lastSpace = false; }
            pushSpace();
            ++i;
        } else { out.append(c.toUpper()); lastSpace = false; ++i; }
    }
    return out.trimmed();
}

// --- WireNPlusOneDetector ---

WireNPlusOneDetector::WireNPlusOneDetector(int windowMs, int threshold, int maxFingerprints) {
    configure(windowMs, threshold, maxFingerprints);
}

void WireNPlusOneDetector::configure(int windowMs, int threshold, int maxFingerprints) {
    windowMs_ = qMax(100, windowMs);
    threshold_ = qMax(2, threshold);
    maxFingerprints_ = qMax(16, maxFingerprints);
}

void WireNPlusOneDetector::clear() { entries_.clear(); }

int WireNPlusOneDetector::observe(const QString &fingerprint, const QString &sampleSql, qint64 nowMs,
                                  double durationMs, bool *isNPlusOne) {
    if (isNPlusOne) *isNPlusOne = false;
    if (fingerprint.isEmpty()) return 0;
    if (!entries_.contains(fingerprint) && entries_.size() >= maxFingerprints_) {
        QString oldestKey;
        qint64 oldestTime = 0;
        bool hasOldest = false;
        for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
            if (!hasOldest || it.value().lastSeenMs < oldestTime) {
                hasOldest = true;
                oldestTime = it.value().lastSeenMs;
                oldestKey = it.key();
            }
        }
        if (hasOldest) entries_.remove(oldestKey);
    }
    Entry &e = entries_[fingerprint];
    if (e.sampleSql.isEmpty()) e.sampleSql = sampleSql.left(512);
    e.lastSeenMs = nowMs;
    e.totalCount += 1;
    e.totalMs += durationMs;
    if (durationMs > e.maxMs) e.maxMs = durationMs;
    const qint64 cutoff = nowMs - static_cast<qint64>(windowMs_);
    while (!e.timestampsMs.isEmpty() && e.timestampsMs.head() < cutoff)
        e.timestampsMs.dequeue();
    e.timestampsMs.enqueue(nowMs);
    if (e.timestampsMs.size() > 1000) e.timestampsMs.dequeue();
    const int windowCount = e.timestampsMs.size();
    if (isNPlusOne && windowCount >= threshold_) *isNPlusOne = true;
    return windowCount;
}

QVector<WireNPlusOneHotspot> WireNPlusOneDetector::hotspots() const {
    QVector<WireNPlusOneHotspot> out;
    out.reserve(entries_.size());
    for (auto it = entries_.constBegin(); it != entries_.constEnd(); ++it) {
        const Entry &e = it.value();
        out.append({it.key(), e.sampleSql, e.totalCount,
                    e.totalCount > 0 ? (e.totalMs / e.totalCount) : 0.0, e.maxMs});
    }
    std::sort(out.begin(), out.end(), [](const WireNPlusOneHotspot &a, const WireNPlusOneHotspot &b) {
        return a.count != b.count ? a.count > b.count : a.maxMs > b.maxMs;
    });
    return out;
}

// --- WireProtocolSessionDecoder ---

WireProtocolSessionDecoder::WireProtocolSessionDecoder(quint64 sessionId, WireProtocolKind initialProtocol,
                                                       int maxSqlPreviewBytes)
    : sessionId_(sessionId), configuredProtocol_(initialProtocol), protocol_(initialProtocol),
      maxSqlPreviewBytes_(qMax(256, maxSqlPreviewBytes)) {}

void WireProtocolSessionDecoder::setProtocol(WireProtocolKind p) { configuredProtocol_ = p; protocol_ = p; }
void WireProtocolSessionDecoder::setMaxSqlPreviewBytes(int bytes) { maxSqlPreviewBytes_ = qMax(256, bytes); }

void WireProtocolSessionDecoder::reset() {
    protocol_ = configuredProtocol_;
    clientBuf_.clear(); serverBuf_.clear(); pending_.clear();
    mysqlPrepared_.clear();
    pgInStartup_ = true; pgExpectingSingleByteReply_ = false;
    pgPrepared_.clear(); pgPortals_.clear(); pgLastParsedSql_.clear();
    tdsClientMsg_.clear(); tdsClientMsgType_ = 0;
    tdsServerMsg_.clear(); tdsServerMsgType_ = 0;
}

QString WireProtocolSessionDecoder::boundedPreview(const QString &text) const {
    return text.size() <= maxSqlPreviewBytes_ ? text : text.left(maxSqlPreviewBytes_);
}

void WireProtocolSessionDecoder::appendBounded(QByteArray &buf, const QByteArray &data) const {
    if (data.isEmpty()) return;
    if (buf.size() + data.size() > kMaxBufferBytes) {
        const int keep = qMax(0, kMaxBufferBytes - data.size());
        buf = (keep == 0) ? data.right(kMaxBufferBytes) : (buf.right(keep) + data);
        return;
    }
    buf.append(data);
}

WireCaptureEvent WireProtocolSessionDecoder::finalizePending(const PendingEvent &p, qint64 nowMs,
                                                             qint64 respBytes) const {
    WireCaptureEvent ev;
    ev.sessionId = sessionId_;
    ev.timestampMs = p.startMs;
    ev.protocol = p.protocol;
    ev.command = p.command;
    ev.sqlText = boundedPreview(p.sqlText);
    ev.fingerprint = normalizeSqlFingerprint(ev.sqlText);
    ev.paramsSummary = p.paramsSummary;
    ev.durationMs = qMax(0.0, static_cast<double>(nowMs - p.startMs));
    ev.requestBytes = p.requestBytes;
    ev.responseBytes = p.responseBytes + respBytes;
    ev.isError = p.isError;
    ev.errorMessage = p.errorMessage;
    return ev;
}

WireProtocolKind WireProtocolSessionDecoder::detectClientProtocol(const QByteArray &buf) const {
    if (buf.size() < 4) return WireProtocolKind::Auto;
    if (buf.startsWith("GET ") || buf.startsWith("POST ") || buf.startsWith("PUT ") || buf.startsWith("HEAD "))
        return WireProtocolKind::HttpSql;
    if (buf.at(0) == '*') {
        const int crlf = buf.indexOf("\r\n");
        if (crlf > 1 && isAsciiDigits(buf, 1, crlf)) return WireProtocolKind::RedisResp;
    }
    if (buf.size() >= 8) {
        const quint8 b0 = u8(buf, 0), b1 = u8(buf, 1);
        const quint16 tdsLen = readU16Be(buf, 2);
        if ((b0 == 0x01 || b0 == 0x03 || b0 == 0x10 || b0 == 0x12) && b1 <= 0x1F && tdsLen >= 8 && tdsLen <= kMaxTdsPacketSize)
            return WireProtocolKind::SqlServerTds;
        const quint32 pgLen = readU32Be(buf, 0), pgCode = readU32Be(buf, 4);
        if ((pgLen == 8 && (pgCode == 80877103u || pgCode == 80877104u)) ||
            (pgLen == 16 && pgCode == 80877102u) || (pgLen >= 8 && pgLen <= 65536u && pgCode == 196608u))
            return WireProtocolKind::PostgreSql;
    }
    if (buf.size() >= 5) {
        const char tag = buf.at(0);
        if ((tag == 'Q' || tag == 'P' || tag == 'B' || tag == 'E') && readU32Be(buf, 1) >= 4 && readU32Be(buf, 1) <= 16777216u)
            return WireProtocolKind::PostgreSql;
        const quint32 mysqlLen = readU24Le(buf, 0);
        const quint8 seq = u8(buf, 3), cmd = u8(buf, 4);
        if (mysqlLen >= 1 && mysqlLen <= kMaxMySqlPacketSize && (seq == 0 || seq == 1) &&
            (cmd == 0x01 || cmd == 0x02 || cmd == 0x03 || cmd == 0x0E || cmd == 0x16 || cmd == 0x17 || cmd == 0x19))
            return WireProtocolKind::MySql;
    }
    return WireProtocolKind::GenericTcp;
}

WireProtocolKind WireProtocolSessionDecoder::detectServerProtocol(const QByteArray &buf) const {
    if (buf.size() >= 7 && readU24Le(buf, 0) >= 3 && readU24Le(buf, 0) <= 65535u && u8(buf, 3) == 0 && u8(buf, 4) == 0x0A)
        return WireProtocolKind::MySql;
    if (buf.startsWith("HTTP/")) return WireProtocolKind::HttpSql;
    if (buf.startsWith("+PONG\r\n") || buf.startsWith("+OK\r\n") || buf.startsWith("-ERR "))
        return WireProtocolKind::RedisResp;
    return WireProtocolKind::Auto;
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::feedClient(const QByteArray &data, qint64 nowMs) {
    if (data.isEmpty()) return {};
    appendBounded(clientBuf_, data);
    if (protocol_ == WireProtocolKind::Auto) {
        const WireProtocolKind detected = detectClientProtocol(clientBuf_);
        if (detected != WireProtocolKind::Auto) protocol_ = detected;
    }
    switch (protocol_) {
    case WireProtocolKind::MySql: return parseMySqlClient(nowMs);
    case WireProtocolKind::PostgreSql: return parsePgClient(nowMs);
    case WireProtocolKind::SqlServerTds: return parseTdsClient(nowMs);
    case WireProtocolKind::HttpSql: return parseHttpClient(nowMs);
    case WireProtocolKind::RedisResp: return parseRedisClient(nowMs);
    case WireProtocolKind::Auto: return {};
    case WireProtocolKind::GenericTcp: clientBuf_.clear(); return parseGenericClient(data, nowMs);
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::feedServer(const QByteArray &data, qint64 nowMs) {
    if (data.isEmpty()) return {};
    appendBounded(serverBuf_, data);
    if (protocol_ == WireProtocolKind::Auto) {
        const WireProtocolKind detected = detectServerProtocol(serverBuf_);
        if (detected != WireProtocolKind::Auto) protocol_ = detected;
    }
    switch (protocol_) {
    case WireProtocolKind::MySql: return parseMySqlServer(nowMs);
    case WireProtocolKind::PostgreSql: return parsePgServer(nowMs);
    case WireProtocolKind::SqlServerTds: return parseTdsServer(nowMs);
    case WireProtocolKind::HttpSql: return parseHttpServer(nowMs);
    case WireProtocolKind::RedisResp: return parseRedisServer(nowMs);
    case WireProtocolKind::Auto: return {};
    case WireProtocolKind::GenericTcp: serverBuf_.clear(); return parseGenericServer(data, nowMs);
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseMySqlClient(qint64 nowMs) {
    quint8 seq = 0; QByteArray payload; int frameLen = 0;
    while (readMySqlFrame(clientBuf_, seq, payload, frameLen, kMaxBufferBytes)) {
        if (seq != 0 || payload.isEmpty()) continue;
        const quint8 cmd = u8(payload, 0);
        PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::MySql; ev.requestBytes = frameLen;
        if (cmd == 0x03) {
            ev.command = QStringLiteral("COM_QUERY"); ev.sqlText = QString::fromUtf8(payload.mid(1)); pending_.append(ev);
        } else if (cmd == 0x02) {
            ev.command = QStringLiteral("COM_INIT_DB"); ev.sqlText = QStringLiteral("USE ") + QString::fromUtf8(payload.mid(1)); pending_.append(ev);
        } else if (cmd == 0x16) {
            ev.command = QStringLiteral("COM_STMT_PREPARE"); ev.sqlText = QString::fromUtf8(payload.mid(1)); pending_.append(ev);
        } else if (cmd == 0x17 && payload.size() >= 5) {
            const quint32 id = readU32Le(payload, 1);
            ev.command = QStringLiteral("COM_STMT_EXECUTE");
            ev.sqlText = mysqlPrepared_.value(id, QStringLiteral("EXECUTE STMT #%1").arg(id));
            ev.paramsSummary = QStringLiteral("stmt_id=%1").arg(id);
            if (payload.size() > 10)
                ev.paramsSummary += QStringLiteral(", param_bytes=%1, hex=%2").arg(payload.size() - 10)
                                        .arg(QString::fromLatin1(payload.mid(10, qMin(payload.size() - 10, 32)).toHex()));
            pending_.append(ev);
        } else if (cmd == 0x19 && payload.size() >= 5) {
            mysqlPrepared_.remove(readU32Le(payload, 1));
        } else if (cmd == 0x0E) {
            ev.command = QStringLiteral("COM_PING"); ev.sqlText = QStringLiteral("PING"); pending_.append(ev);
        }
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseMySqlServer(qint64 nowMs) {
    QVector<WireCaptureEvent> out;
    quint8 seq = 0; QByteArray payload; int frameLen = 0;
    while (readMySqlFrame(serverBuf_, seq, payload, frameLen, kMaxBufferBytes)) {
        if (pending_.isEmpty()) continue;
        PendingEvent p = pending_.takeFirst();
        if (!payload.isEmpty()) {
            const quint8 hdr = u8(payload, 0);
            if (hdr == 0xFF && payload.size() >= 3) {
                const int msgStart = (payload.size() >= 9 && payload.at(3) == '#') ? 9 : 3;
                p.isError = true;
                p.errorMessage = QStringLiteral("ERR %1: %2").arg(readU16Le(payload, 1)).arg(QString::fromUtf8(payload.mid(msgStart)));
            } else if (p.command == QLatin1String("COM_STMT_PREPARE") && hdr == 0x00 && payload.size() >= 5) {
                const quint32 id = readU32Le(payload, 1);
                capMapSize(mysqlPrepared_, kMaxPreparedEntries);
                mysqlPrepared_[id] = p.sqlText; p.paramsSummary = QStringLiteral("stmt_id=%1").arg(id);
            }
        }
        out.append(finalizePending(p, nowMs, frameLen));
    }
    return out;
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parsePgClient(qint64 nowMs) {
    while (!clientBuf_.isEmpty()) {
        if (pgInStartup_) {
            if (clientBuf_.size() < 8) break;
            const char f = clientBuf_.at(0);
            if (f == 'Q' || f == 'P' || f == 'B' || f == 'E' || f == 'S' || f == 'X') { pgInStartup_ = false; continue; }
            const quint32 len = readU32Be(clientBuf_, 0), code = readU32Be(clientBuf_, 4);
            if (len < 8 || len > 65536u) { pgInStartup_ = false; continue; }
            if (clientBuf_.size() < static_cast<int>(len)) break;
            clientBuf_.remove(0, static_cast<int>(len));
            if (code == 80877103u || code == 80877104u) pgExpectingSingleByteReply_ = true;
            else if (code == 196608u) pgInStartup_ = false;
            continue;
        }
        char tag = 0; QByteArray payload; int totalLen = 0;
        if (!readPgFrame(clientBuf_, tag, payload, totalLen, kMaxBufferBytes)) break;
        int pos = 0;
        if (tag == 'Q') {
            PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::PostgreSql;
            ev.command = QStringLiteral("Query"); ev.sqlText = readCString(payload, pos, payload.size());
            ev.requestBytes = totalLen; pending_.append(ev);
        } else if (tag == 'P') {
            const QString stmt = readCString(payload, pos, payload.size());
            const QString q = readCString(payload, pos, payload.size());
            capMapSize(pgPrepared_, kMaxPreparedEntries);
            pgPrepared_[stmt] = q; pgLastParsedSql_ = q;
        } else if (tag == 'B') {
            const QString portal = readCString(payload, pos, payload.size());
            const QString stmt = readCString(payload, pos, payload.size());
            if (pos + 2 <= payload.size()) pos += 2 + static_cast<int>(readU16Be(payload, pos)) * 2;
            QStringList params;
            if (pos + 2 <= payload.size()) {
                const int cnt = qMin(static_cast<int>(readU16Be(payload, pos)), 32); pos += 2;
                for (int i = 0; i < cnt && pos + 4 <= payload.size(); ++i) {
                    const qint32 pLen = static_cast<qint32>(readU32Be(payload, pos)); pos += 4;
                    if (pLen < 0) params.append(QStringLiteral("$%1=NULL").arg(i + 1));
                    else if (pos + pLen <= payload.size()) {
                        const QByteArray pb = payload.mid(pos, qMin(int(pLen), 64)); pos += pLen;
                        const QString txt = QString::fromUtf8(pb);
                        params.append(isMostlyPrintable(txt) ? QStringLiteral("$%1='%2'").arg(i + 1).arg(txt)
                                                             : QStringLiteral("$%1=0x%2").arg(i + 1).arg(QString::fromLatin1(pb.left(16).toHex())));
                    } else break;
                }
            }
            capMapSize(pgPortals_, kMaxPreparedEntries);
            pgPortals_[portal] = {stmt, pgPrepared_.value(stmt), params.join(QStringLiteral(", "))};
        } else if (tag == 'E') {
            const PgPortalState st = pgPortals_.value(readCString(payload, pos, payload.size()));
            PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::PostgreSql;
            ev.command = QStringLiteral("Execute"); ev.sqlText = !st.sql.isEmpty() ? st.sql : pgPrepared_.value(QString());
            ev.paramsSummary = st.paramsSummary; ev.requestBytes = totalLen; pending_.append(ev);
        }
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parsePgServer(qint64 nowMs) {
    QVector<WireCaptureEvent> out;
    while (!serverBuf_.isEmpty()) {
        if (pgExpectingSingleByteReply_) {
            const char b = serverBuf_.at(0); pgExpectingSingleByteReply_ = false;
            if (b == 'S' || b == 'N' || b == 'G') { serverBuf_.remove(0, 1); continue; }
        }
        char tag = 0; QByteArray payload; int totalLen = 0;
        if (!readPgFrame(serverBuf_, tag, payload, totalLen, kMaxBufferBytes)) break;
        if (!pending_.isEmpty()) pending_.last().responseBytes += totalLen;
        if (tag == 'E') {
            int pos = 0; QString code, msg;
            while (pos < payload.size() && payload.at(pos) != '\0') {
                const char field = payload.at(pos++);
                const QString val = readCString(payload, pos, payload.size());
                if (field == 'M') msg = val; else if (field == 'C') code = val;
            }
            const QString fmt = code.isEmpty() ? msg : QStringLiteral("%1: %2").arg(code, msg);
            if (!pending_.isEmpty()) { pending_.first().isError = true; pending_.first().errorMessage = fmt; }
            else {
                PendingEvent e; e.startMs = nowMs; e.protocol = WireProtocolKind::PostgreSql;
                e.command = QStringLiteral("Parse"); e.sqlText = pgLastParsedSql_;
                e.isError = true; e.errorMessage = fmt; e.responseBytes = totalLen; pending_.append(e);
            }
        } else if (tag == 'Z') {
            while (!pending_.isEmpty()) out.append(finalizePending(pending_.takeFirst(), nowMs, 0));
        }
    }
    return out;
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseTdsClient(qint64 nowMs) {
    quint8 type = 0, status = 0; QByteArray payload;
    while (readTdsPacket(clientBuf_, type, status, payload)) {
        if (tdsClientMsg_.isEmpty()) tdsClientMsgType_ = type;
        appendBounded(tdsClientMsg_, payload);
        if ((status & 0x01) == 0) continue;
        const QByteArray msg = tdsClientMsg_; const quint8 msgType = tdsClientMsgType_;
        tdsClientMsg_.clear(); tdsClientMsgType_ = 0; int offset = 0;
        if (msgType == 0x01) {
            skipTdsAllHeaders(msg, offset);
            PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::SqlServerTds;
            ev.command = QStringLiteral("SQL_BATCH"); ev.sqlText = decodeUtf16Le(msg, offset, msg.size() - offset).trimmed();
            ev.requestBytes = msg.size() + 8; pending_.append(ev);
        } else if (msgType == 0x03) {
            skipTdsAllHeaders(msg, offset); QString proc;
            if (offset + 2 <= msg.size()) {
                const quint16 nl = readU16Le(msg, offset); offset += 2;
                if (nl == 0xFFFF && offset + 2 <= msg.size()) { proc = tdsProcNameById(readU16Le(msg, offset)); offset += 2; }
                else if (offset + int(nl) * 2 <= msg.size()) { proc = decodeUtf16Le(msg, offset, int(nl) * 2); offset += int(nl) * 2; }
            }
            const QString tail = decodeUtf16Le(msg, offset, qMin(msg.size() - offset, 1024));
            PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::SqlServerTds;
            ev.command = QStringLiteral("RPC_REQUEST"); ev.sqlText = proc;
            if (isMostlyPrintable(tail)) ev.paramsSummary = tail.trimmed().left(256);
            ev.requestBytes = msg.size() + 8; pending_.append(ev);
        }
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseTdsServer(qint64 nowMs) {
    QVector<WireCaptureEvent> out; quint8 type = 0, status = 0; QByteArray payload;
    while (readTdsPacket(serverBuf_, type, status, payload)) {
        if (tdsServerMsg_.isEmpty()) tdsServerMsgType_ = type;
        appendBounded(tdsServerMsg_, payload);
        if ((status & 0x01) == 0) continue;
        const QByteArray msg = tdsServerMsg_; const quint8 msgType = tdsServerMsgType_;
        tdsServerMsg_.clear(); tdsServerMsgType_ = 0;
        if (msgType == 0x04 && !pending_.isEmpty()) {
            PendingEvent p = pending_.takeFirst();
            const QString err = extractTdsErrorToken(msg);
            if (!err.isEmpty()) { p.isError = true; p.errorMessage = err; }
            out.append(finalizePending(p, nowMs, msg.size() + 8));
        }
    }
    return out;
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseHttpClient(qint64 nowMs) {
    QList<QByteArray> lines; QByteArray body; int totalLen = 0;
    while (parseHttpMessage(clientBuf_, lines, body, totalLen, false, 65536)) {
        const QList<QByteArray> reqParts = lines.isEmpty() ? QList<QByteArray>() : lines.at(0).trimmed().split(' ');
        const QString method = reqParts.isEmpty() ? QStringLiteral("HTTP") : QString::fromLatin1(reqParts.at(0));
        const QByteArray target = reqParts.size() >= 2 ? reqParts.at(1) : QByteArray("/");
        const int qm = target.indexOf('?');
        QString sql = qm >= 0 ? extractQueryParam(target.mid(qm + 1)) : QString();
        if (sql.isEmpty() && !body.isEmpty()) {
            sql = extractQueryParam(body);
            if (sql.isEmpty()) sql = QString::fromUtf8(body).trimmed();
        }
        PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::HttpSql;
        ev.command = method; ev.sqlText = sql;
        ev.paramsSummary = QString::fromUtf8(qm >= 0 ? target.left(qm) : target);
        ev.requestBytes = totalLen; pending_.append(ev);
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseHttpServer(qint64 nowMs) {
    QVector<WireCaptureEvent> out; QList<QByteArray> lines; QByteArray body; int totalLen = 0;
    while (parseHttpMessage(serverBuf_, lines, body, totalLen, true, 4096)) {
        int statusCode = 0; QString statusLine;
        if (!lines.isEmpty()) {
            statusLine = QString::fromLatin1(lines.at(0).trimmed());
            const QList<QByteArray> parts = lines.at(0).trimmed().split(' ');
            if (parts.size() >= 2) statusCode = parts.at(1).toInt();
        }
        if (!pending_.isEmpty()) {
            PendingEvent p = pending_.takeFirst();
            if (statusCode >= 400) {
                const QString bodyText = QString::fromUtf8(body).trimmed().left(512);
                p.isError = true;
                p.errorMessage = bodyText.isEmpty() ? statusLine : QStringLiteral("HTTP %1: %2").arg(statusCode).arg(bodyText);
            }
            out.append(finalizePending(p, nowMs, totalLen));
        }
    }
    return out;
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseRedisClient(qint64 nowMs) {
    auto pushCmd = [&](const QStringList &raw, qint64 reqBytes) {
        if (raw.isEmpty()) return;
        const QStringList red = redactRedisArgs(raw);
        PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::RedisResp;
        ev.command = red.at(0).toUpper(); ev.sqlText = red.join(QLatin1Char(' '));
        ev.requestBytes = reqBytes; pending_.append(ev);
    };
    while (!clientBuf_.isEmpty()) {
        const int crlf = clientBuf_.indexOf("\r\n");
        if (crlf < 0) break;
        if (clientBuf_.at(0) == '*') {
            bool ok = false; const int argc = clientBuf_.mid(1, crlf - 1).toInt(&ok);
            if (!ok || argc < 0 || argc > 1024) { clientBuf_.remove(0, crlf + 2); continue; }
            int pos = crlf + 2; QStringList args; args.reserve(argc); bool complete = true;
            for (int i = 0; i < argc; ++i) {
                if (pos >= clientBuf_.size() || clientBuf_.at(pos) != '$') { complete = false; break; }
                const int lenEnd = clientBuf_.indexOf("\r\n", pos);
                bool lenOk = false; const int argLen = lenEnd < 0 ? -1 : clientBuf_.mid(pos + 1, lenEnd - pos - 1).toInt(&lenOk);
                if (lenEnd < 0 || !lenOk || argLen < 0 || lenEnd + 2 + argLen + 2 > clientBuf_.size()) { complete = false; break; }
                args.append(QString::fromUtf8(clientBuf_.mid(lenEnd + 2, qMin(argLen, 2048))));
                pos = lenEnd + 2 + argLen + 2;
            }
            if (!complete) break;
            clientBuf_.remove(0, pos); pushCmd(args, pos);
        } else {
            const QString line = QString::fromUtf8(clientBuf_.left(crlf)).trimmed();
            clientBuf_.remove(0, crlf + 2);
            if (!line.isEmpty())
                pushCmd(line.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts), crlf + 2);
        }
    }
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseRedisServer(qint64 nowMs) {
    QVector<WireCaptureEvent> out;
    while (!serverBuf_.isEmpty()) {
        int pos = 0; QString summary; bool isError = false;
        if (!parseRespValue(serverBuf_, pos, 0, &summary, &isError)) break;
        serverBuf_.remove(0, pos);
        if (!pending_.isEmpty()) {
            PendingEvent p = pending_.takeFirst();
            if (isError) { p.isError = true; p.errorMessage = summary; }
            out.append(finalizePending(p, nowMs, pos));
        }
    }
    return out;
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseGenericClient(const QByteArray &chunk, qint64 nowMs) {
    PendingEvent ev; ev.startMs = nowMs; ev.protocol = WireProtocolKind::GenericTcp; ev.requestBytes = chunk.size();
    const QString text = QString::fromUtf8(chunk).trimmed();
    const QString fw = extractFirstWordUpper(text);
    if (isMostlyPrintable(text) && looksLikeSqlKeywordStart(fw)) { ev.command = fw; ev.sqlText = text; }
    else { ev.command = QStringLiteral("TCP"); ev.sqlText = isMostlyPrintable(text) ? text.left(256) : QStringLiteral("[binary %1 bytes]").arg(chunk.size()); }
    if (pending_.size() < 64) pending_.append(ev);
    return {};
}

QVector<WireCaptureEvent> WireProtocolSessionDecoder::parseGenericServer(const QByteArray &chunk, qint64 nowMs) {
    QVector<WireCaptureEvent> out;
    if (!pending_.isEmpty()) out.append(finalizePending(pending_.takeFirst(), nowMs, chunk.size()));
    return out;
}

// --- LocalWireProxyServer::Worker & LocalWireProxyServer ---

class LocalWireProxyServer::Worker : public QObject {
public:
    explicit Worker(LocalWireProxyServer *owner) : owner_(owner) {}
    ~Worker() override { stopInternal(false); }

    void initialize() {
        flushTimer_ = new QTimer(this);
        flushTimer_->setInterval(kFlushIntervalMs);
        connect(flushTimer_, &QTimer::timeout, this, [this] { flush(); });
    }

    void start(const WireProxyConfig &config) {
        stopInternal(false);
        config_ = config;
        detector_.configure(config_.nPlusOneWindowMs, config_.nPlusOneThreshold, 500);
        detector_.clear();
        stats_ = WireProxyStats();
        server_ = new QTcpServer(this);
        connect(server_, &QTcpServer::newConnection, this, [this] { acceptPending(); });
        QHostAddress addr(config_.listenHost);
        if (addr.isNull()) addr = QHostAddress::LocalHost;
        if (!server_->listen(addr, config_.listenPort)) {
            const QString err = server_->errorString();
            delete server_; server_ = nullptr;
            emitStatus(false, 0, err);
            return;
        }
        stats_.running = true; stats_.boundPort = server_->serverPort();
        if (flushTimer_) flushTimer_->start();
        syncCache(); emitStatus(true, stats_.boundPort, {}); emitStats();
    }

    void stop() { stopInternal(true); }

    void clear() {
        detector_.clear(); batch_.clear();
        stats_.capturedCount = 0; stats_.slowCount = 0; stats_.errorCount = 0;
        stats_.nPlusOneCount = 0; stats_.bytesUp = 0; stats_.bytesDown = 0;
        syncCache(); emitStats();
    }

    void updateSlowThreshold(int ms) { config_.slowThresholdMs = qMax(0, ms); }

private:
    struct Session {
        quint64 id = 0;
        QPointer<QTcpSocket> client;
        QPointer<QTcpSocket> upstream;
        WireProtocolSessionDecoder decoder;
        bool closing = false;
    };

    void stopInternal(bool emitSignals) {
        if (flushTimer_) flushTimer_->stop();
        flush();
        if (server_) { server_->close(); delete server_; server_ = nullptr; }
        const QList<quint64> ids = sessions_.keys();
        for (int i = 0; i < ids.size(); ++i) closeSession(ids.at(i));
        stats_.running = false; stats_.boundPort = 0; stats_.activeSessions = 0;
        syncCache();
        if (emitSignals) { emitStatus(false, 0, {}); emitStats(); }
    }

    void acceptPending() {
        while (server_ && server_->hasPendingConnections()) {
            QTcpSocket *client = server_->nextPendingConnection();
            if (!client) continue;
            const quint64 sid = ++nextSessionId_;
            Session *s = new Session(); s->id = sid; s->client = client;
            s->decoder = WireProtocolSessionDecoder(sid, config_.protocol, config_.maxSqlPreviewBytes);
            QTcpSocket *upstream = nullptr;
#ifndef QT_NO_SSL
            if (config_.upstreamTls) {
                auto *ssl = new QSslSocket(this);
                if (config_.ignoreTlsErrors)
                    connect(ssl, QOverload<const QList<QSslError> &>::of(&QSslSocket::sslErrors), ssl,
                            [ssl](const QList<QSslError> &) { ssl->ignoreSslErrors(); });
                upstream = ssl;
            } else upstream = new QTcpSocket(this);
#else
            upstream = new QTcpSocket(this);
#endif
            s->upstream = upstream; sessions_.insert(sid, s);
            stats_.totalSessions += 1; stats_.activeSessions = sessions_.size();
            connect(client, &QTcpSocket::readyRead, this, [this, sid] { forwardData(sid, true); });
            connect(upstream, &QTcpSocket::readyRead, this, [this, sid] { forwardData(sid, false); });
            connect(client, &QTcpSocket::disconnected, this, [this, sid] { closeSession(sid); });
            connect(upstream, &QTcpSocket::disconnected, this, [this, sid] { closeSession(sid); });
#if QT_VERSION >= QT_VERSION_CHECK(5, 15, 0)
            connect(upstream, &QAbstractSocket::errorOccurred, this, [this, sid](QAbstractSocket::SocketError) { closeSession(sid); });
#else
            connect(upstream, QOverload<QAbstractSocket::SocketError>::of(&QAbstractSocket::error), this, [this, sid](QAbstractSocket::SocketError) { closeSession(sid); });
#endif
#ifndef QT_NO_SSL
            if (config_.upstreamTls) static_cast<QSslSocket *>(upstream)->connectToHostEncrypted(config_.upstreamHost, config_.upstreamPort);
            else upstream->connectToHost(config_.upstreamHost, config_.upstreamPort);
#else
            upstream->connectToHost(config_.upstreamHost, config_.upstreamPort);
#endif
        }
    }

    void forwardData(quint64 sid, bool fromClient) {
        Session *s = sessions_.value(sid, nullptr);
        if (!s || s->closing || !s->client || !s->upstream) return;
        QTcpSocket *src = fromClient ? s->client.data() : s->upstream.data();
        QTcpSocket *dst = fromClient ? s->upstream.data() : s->client.data();
        const QByteArray data = src->readAll();
        if (data.isEmpty()) return;
        (fromClient ? stats_.bytesUp : stats_.bytesDown) += data.size();
        dst->write(data);
        const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
        recordEvents(fromClient ? s->decoder.feedClient(data, nowMs) : s->decoder.feedServer(data, nowMs), nowMs);
    }

    void recordEvents(const QVector<WireCaptureEvent> &events, qint64 nowMs) {
        for (int i = 0; i < events.size(); ++i) {
            WireCaptureEvent ev = events.at(i);
            ev.id = ++nextEventId_;
            ev.isSlow = (config_.slowThresholdMs > 0 && ev.durationMs >= static_cast<double>(config_.slowThresholdMs));
            bool isNPlusOne = false;
            ev.nPlusOneCount = detector_.observe(ev.fingerprint, ev.sqlText, nowMs, ev.durationMs, &isNPlusOne);
            ev.isNPlusOne = isNPlusOne;
            stats_.capturedCount += 1;
            if (ev.isSlow) stats_.slowCount += 1;
            if (ev.isError) stats_.errorCount += 1;
            if (ev.isNPlusOne) stats_.nPlusOneCount += 1;
            if (batch_.size() >= config_.maxEvents && !batch_.isEmpty()) batch_.removeFirst();
            batch_.append(ev);
        }
        if (batch_.size() >= kMaxBatchFlushSize) flush();
    }

    void closeSession(quint64 sid) {
        Session *s = sessions_.take(sid);
        if (!s) return;
        s->closing = true;
        if (s->client) { s->client->disconnect(this); s->client->close(); s->client->deleteLater(); }
        if (s->upstream) { s->upstream->disconnect(this); s->upstream->close(); s->upstream->deleteLater(); }
        delete s; stats_.activeSessions = sessions_.size();
    }

    void flush() {
        syncCache();
        if (!batch_.isEmpty()) {
            const QVector<WireCaptureEvent> toEmit = batch_;
            batch_.clear();
            QMetaObject::invokeMethod(owner_, [o = owner_, toEmit] { emit o->eventsBatch(toEmit); }, Qt::QueuedConnection);
        }
        emitStats();
    }

    void syncCache() {
        QMutexLocker locker(&owner_->stateMutex_);
        owner_->cachedStats_ = stats_; owner_->cachedHotspots_ = detector_.hotspots();
    }

    void emitStatus(bool running, quint16 port, const QString &err) {
        QMetaObject::invokeMethod(owner_, [o = owner_, running, port, err] { emit o->statusChanged(running, port, err); }, Qt::QueuedConnection);
    }

    void emitStats() {
        const WireProxyStats snapshot = stats_;
        QMetaObject::invokeMethod(owner_, [o = owner_, snapshot] { emit o->statsUpdated(snapshot); }, Qt::QueuedConnection);
    }

    LocalWireProxyServer *owner_ = nullptr;
    WireProxyConfig config_;
    QTcpServer *server_ = nullptr;
    QTimer *flushTimer_ = nullptr;
    QHash<quint64, Session *> sessions_;
    WireNPlusOneDetector detector_;
    WireProxyStats stats_;
    QVector<WireCaptureEvent> batch_;
    quint64 nextSessionId_ = 0;
    quint64 nextEventId_ = 0;
};

LocalWireProxyServer::LocalWireProxyServer(QObject *parent) : QObject(parent) {
    qRegisterMetaType<WireProtocolKind>("quesail::WireProtocolKind");
    qRegisterMetaType<WireProxyConfig>("quesail::WireProxyConfig");
    qRegisterMetaType<WireCaptureEvent>("quesail::WireCaptureEvent");
    qRegisterMetaType<QVector<WireCaptureEvent>>("QVector<quesail::WireCaptureEvent>");
    qRegisterMetaType<WireProxyStats>("quesail::WireProxyStats");
    qRegisterMetaType<WireNPlusOneHotspot>("quesail::WireNPlusOneHotspot");
    worker_ = new Worker(this);
    worker_->moveToThread(&workerThread_);
    connect(&workerThread_, &QThread::started, worker_, [w = worker_] { w->initialize(); });
    connect(&workerThread_, &QThread::finished, worker_, &QObject::deleteLater);
    workerThread_.start();
}

LocalWireProxyServer::~LocalWireProxyServer() {
    if (workerThread_.isRunning()) {
        QMetaObject::invokeMethod(worker_, [w = worker_] { w->stop(); }, Qt::BlockingQueuedConnection);
        workerThread_.quit();
        workerThread_.wait();
    }
    worker_ = nullptr;
}

bool LocalWireProxyServer::isRunning() const { QMutexLocker locker(&stateMutex_); return cachedStats_.running; }
WireProxyStats LocalWireProxyServer::stats() const { QMutexLocker locker(&stateMutex_); return cachedStats_; }
QVector<WireNPlusOneHotspot> LocalWireProxyServer::hotspots() const { QMutexLocker locker(&stateMutex_); return cachedHotspots_; }

void LocalWireProxyServer::start(const WireProxyConfig &config) {
    if (worker_ && workerThread_.isRunning())
        QMetaObject::invokeMethod(worker_, [w = worker_, config] { w->start(config); }, Qt::QueuedConnection);
}
void LocalWireProxyServer::stop() {
    if (worker_ && workerThread_.isRunning())
        QMetaObject::invokeMethod(worker_, [w = worker_] { w->stop(); }, Qt::QueuedConnection);
}
void LocalWireProxyServer::clear() {
    if (worker_ && workerThread_.isRunning())
        QMetaObject::invokeMethod(worker_, [w = worker_] { w->clear(); }, Qt::QueuedConnection);
}
void LocalWireProxyServer::updateSlowThreshold(int ms) {
    if (worker_ && workerThread_.isRunning())
        QMetaObject::invokeMethod(worker_, [w = worker_, ms] { w->updateSlowThreshold(ms); }, Qt::QueuedConnection);
}

} // namespace quesail
