// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/memcached_workbench.hpp"
#include "quesail/i18n.hpp"

#include <QElapsedTimer>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QRegularExpression>
#include <QSet>
#include <QSslSocket>
#include <QUrl>
#include <algorithm>
#include <limits>

namespace quesail {
namespace {

constexpr int kDefaultTimeoutMs = 8000;
constexpr int kMaxProtocolResponseBytes = 8 * 1024 * 1024;
constexpr int kMaxSingleLineBytes = 1024 * 1024;
constexpr int kMaxStoreValueBytes = 16 * 1024 * 1024;
constexpr int kMaxHexPreviewBytes = 4096;
constexpr int kMaxScanKeysLimit = 50000;

bool isValidMemcachedKey(const QString &key) {
    if (key.isEmpty() || key.size() > 250)
        return false;
    for (int i = 0; i < int(key.size()); ++i) {
        const ushort code = key.at(i).unicode();
        if (code <= 0x20 || code == 0x7F)
            return false;
    }
    return true;
}

bool isErrorLine(const QString &line) {
    return line.startsWith(QStringLiteral("ERROR")) ||
           line.startsWith(QStringLiteral("CLIENT_ERROR")) ||
           line.startsWith(QStringLiteral("SERVER_ERROR")) ||
           line.startsWith(QStringLiteral("BUSY"));
}

QMap<QString, QString> parseInfoKeyValues(const QString &infoServerText) {
    QMap<QString, QString> kv;
    const QStringList lines = infoServerText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const int colon = line.indexOf(QLatin1Char(':'));
        if (colon <= 0)
            continue;
        const QString k = line.left(colon).trimmed().toLower();
        const QString v = line.mid(colon + 1).trimmed();
        if (!k.isEmpty())
            kv.insert(k, v);
    }
    return kv;
}

bool isValidUtf8Bytes(const QByteArray &data) {
    const int n = int(data.size());
    int i = 0;
    while (i < n) {
        const unsigned char b0 = static_cast<unsigned char>(data.at(i));
        if (b0 < 0x80) {
            ++i;
        } else if ((b0 & 0xE0) == 0xC0) {
            if (i + 1 >= n)
                return false;
            const unsigned char b1 = static_cast<unsigned char>(data.at(i + 1));
            if ((b1 & 0xC0) != 0x80 || b0 < 0xC2)
                return false;
            i += 2;
        } else if ((b0 & 0xF0) == 0xE0) {
            if (i + 2 >= n)
                return false;
            const unsigned char b1 = static_cast<unsigned char>(data.at(i + 1));
            const unsigned char b2 = static_cast<unsigned char>(data.at(i + 2));
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
                return false;
            if (b0 == 0xE0 && b1 < 0xA0)
                return false;
            if (b0 == 0xED && b1 >= 0xA0)
                return false;
            i += 3;
        } else if ((b0 & 0xF8) == 0xF0) {
            if (i + 3 >= n)
                return false;
            const unsigned char b1 = static_cast<unsigned char>(data.at(i + 1));
            const unsigned char b2 = static_cast<unsigned char>(data.at(i + 2));
            const unsigned char b3 = static_cast<unsigned char>(data.at(i + 3));
            if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
                return false;
            if (b0 == 0xF0 && b1 < 0x90)
                return false;
            if (b0 > 0xF4 || (b0 == 0xF4 && b1 >= 0x90))
                return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

bool containsBinaryControlBytes(const QByteArray &data) {
    const int n = int(data.size());
    for (int i = 0; i < n; ++i) {
        const unsigned char ch = static_cast<unsigned char>(data.at(i));
        if (ch == 0x00 || (ch < 0x20 && ch != '\t' && ch != '\r' && ch != '\n'))
            return true;
    }
    return false;
}

QString formatHexPreview(const QByteArray &raw) {
    const int total = int(raw.size());
    const int shown = qMin(total, kMaxHexPreviewBytes);
    QString out;
    out.reserve(shown * 4 + 128);
    for (int offset = 0; offset < shown; offset += 16) {
        const int lineLen = qMin(16, shown - offset);
        out += QStringLiteral("%1  ").arg(offset, 8, 16, QLatin1Char('0'));
        for (int j = 0; j < 16; ++j) {
            if (j < lineLen) {
                const unsigned char b = static_cast<unsigned char>(raw.at(offset + j));
                out += QStringLiteral("%1 ").arg(b, 2, 16, QLatin1Char('0'));
            } else {
                out += QStringLiteral("   ");
            }
            if (j == 7)
                out += QLatin1Char(' ');
        }
        out += QLatin1Char(' ');
        for (int j = 0; j < lineLen; ++j) {
            const unsigned char b = static_cast<unsigned char>(raw.at(offset + j));
            out += (b >= 0x20 && b <= 0x7E) ? QLatin1Char(static_cast<char>(b)) : QLatin1Char('.');
        }
        out += QLatin1Char('\n');
    }
    if (total > shown) {
        out += quesail::trText(QStringLiteral("...（已截断，仅显示前 %1 / %2 字节）"))
                   .arg(shown)
                   .arg(total);
    }
    return out.trimmed();
}

QVector<int> parseItemsSlabIds(const QString &itemsRawText) {
    QSet<int> ids;
    const QRegularExpression re(QStringLiteral("^STAT\\s+items:(\\d+):([A-Za-z0-9_]+)\\s+(.*)$"));
    const QStringList lines = itemsRawText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        const QRegularExpressionMatch m = re.match(line);
        if (!m.hasMatch())
            continue;
        bool ok = false;
        const int id = m.captured(1).toInt(&ok);
        if (ok && id > 0)
            ids.insert(id);
    }
    QVector<int> sorted;
    sorted.reserve(int(ids.size()));
    for (auto it = ids.constBegin(); it != ids.constEnd(); ++it)
        sorted.append(*it);
    std::sort(sorted.begin(), sorted.end());
    return sorted;
}

class MemcachedClient {
public:
    explicit MemcachedClient(const ConnectionProfile &profile)
        : profile_(profile),
          timeoutMs_(kDefaultTimeoutMs) {
        host_ = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        port_ = profile.transportPort ? profile.transportPort : (profile.port ? profile.port : 11211);
    }

    ~MemcachedClient() {
        if (socket_.isOpen()) {
            socket_.write("quit\r\n");
            socket_.flush();
            socket_.disconnectFromHost();
        }
    }

    bool connectToServer(QString *errorOut) {
        if (host_.trimmed().isEmpty()) {
            if (errorOut)
                *errorOut = quesail::trText(QStringLiteral("请输入有效的 Memcached 主机地址"));
            return false;
        }
        buffer_.clear();
        if (profile_.tls) {
            socket_.connectToHostEncrypted(host_, quint16(port_));
            if (!socket_.waitForEncrypted(timeoutMs_)) {
                if (errorOut)
                    *errorOut = socket_.errorString();
                return false;
            }
        } else {
            socket_.connectToHost(host_, quint16(port_));
            if (!socket_.waitForConnected(timeoutMs_)) {
                if (errorOut)
                    *errorOut = socket_.errorString();
                return false;
            }
        }
        return true;
    }

    bool sendRaw(const QByteArray &payload, QString *errorOut) {
        socket_.write(payload);
        if (!socket_.waitForBytesWritten(timeoutMs_)) {
            if (errorOut)
                *errorOut = socket_.errorString();
            return false;
        }
        return true;
    }

    bool sendLine(const QByteArray &line, QString *errorOut) {
        return sendRaw(line + "\r\n", errorOut);
    }

    bool readLine(QString &lineOut, QString *errorOut) {
        QElapsedTimer timer;
        timer.start();
        for (;;) {
            const int nl = buffer_.indexOf('\n');
            if (nl >= 0) {
                QByteArray line = buffer_.left(nl);
                buffer_.remove(0, nl + 1);
                if (line.endsWith('\r'))
                    line.chop(1);
                lineOut = QString::fromUtf8(line);
                return true;
            }
            if (int(buffer_.size()) > kMaxSingleLineBytes) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("Memcached 响应行超出大小上限"));
                return false;
            }
            const int remaining = qMax(50, timeoutMs_ - int(timer.elapsed()));
            if (timer.elapsed() >= timeoutMs_ || !socket_.waitForReadyRead(remaining)) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("读取 Memcached 响应超时"));
                return false;
            }
            buffer_ += socket_.readAll();
        }
    }

    bool readUntilEnd(QString &textOut, QString *errorOut, int maxBytes = kMaxProtocolResponseBytes) {
        textOut.clear();
        QByteArray acc;
        QElapsedTimer timer;
        timer.start();
        for (;;) {
            const int nl = buffer_.indexOf('\n');
            if (nl >= 0) {
                QByteArray line = buffer_.left(nl);
                buffer_.remove(0, nl + 1);
                if (line.endsWith('\r'))
                    line.chop(1);
                if (line == "END") {
                    textOut = QString::fromUtf8(acc);
                    return true;
                }
                if (int(acc.size()) + int(line.size()) + 1 > maxBytes) {
                    textOut = QString::fromUtf8(acc);
                    return true;
                }
                acc.append(line);
                acc.append('\n');
                continue;
            }
            const int remaining = qMax(50, timeoutMs_ - int(timer.elapsed()));
            if (timer.elapsed() >= timeoutMs_ || !socket_.waitForReadyRead(remaining)) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("读取 Memcached 响应超时"));
                return false;
            }
            buffer_ += socket_.readAll();
            if (int(buffer_.size()) > maxBytes) {
                if (errorOut)
                    *errorOut = quesail::trText(QStringLiteral("Memcached 响应超出大小上限"));
                return false;
            }
        }
    }

    bool readBytesBounded(int totalBytes, int maxKeepBytes, QByteArray &out, bool &truncated, QString *errorOut) {
        out.clear();
        truncated = false;
        const int keep = qMin(totalBytes, maxKeepBytes);
        if (totalBytes > maxKeepBytes)
            truncated = true;
        out.reserve(qMin(keep, 1024 * 1024));

        int remainingTotal = totalBytes;
        QElapsedTimer timer;
        timer.start();
        while (remainingTotal > 0) {
            if (buffer_.isEmpty()) {
                const int remTime = qMax(50, timeoutMs_ - int(timer.elapsed()));
                if (timer.elapsed() >= timeoutMs_ || !socket_.waitForReadyRead(remTime)) {
                    if (errorOut)
                        *errorOut = quesail::trText(QStringLiteral("读取 Memcached 数据超时"));
                    return false;
                }
                buffer_ += socket_.readAll();
            }
            const int take = qMin(int(buffer_.size()), remainingTotal);
            if (int(out.size()) < keep) {
                const int copyCount = qMin(take, keep - int(out.size()));
                out.append(buffer_.constData(), copyCount);
            }
            buffer_.remove(0, take);
            remainingTotal -= take;
        }
        return true;
    }

private:
    ConnectionProfile profile_;
    QString host_;
    int port_ = 11211;
    int timeoutMs_ = kDefaultTimeoutMs;
    QSslSocket socket_;
    QByteArray buffer_;
};

} // namespace

RedisEngineIdentity detectRedisEngineInfo(const QString &infoServerText) {
    RedisEngineIdentity id;
    const QMap<QString, QString> kv = parseInfoKeyValues(infoServerText);
    const QString lowerAll = infoServerText.toLower();

    const QString dragonflyVer = kv.value(QStringLiteral("dragonfly_version"));
    if (!dragonflyVer.isEmpty()) {
        id.detectedKind = DatabaseKind::Dragonfly;
        id.engineName = QStringLiteral("Dragonfly");
        id.version = dragonflyVer;
        id.isDragonfly = true;
        return id;
    }

    const QString garnetVer = kv.value(QStringLiteral("garnet_version"));
    const QString redisMode = kv.value(QStringLiteral("redis_mode")).toLower();
    const QString serverName = kv.value(QStringLiteral("server_name")).toLower();
    const QString executable = kv.value(QStringLiteral("executable")).toLower();
    if (!garnetVer.isEmpty() ||
        redisMode == QLatin1String("garnet") ||
        serverName.contains(QStringLiteral("garnet")) ||
        executable.contains(QStringLiteral("garnet"))) {
        id.detectedKind = DatabaseKind::Garnet;
        id.engineName = QStringLiteral("Garnet");
        id.version = !garnetVer.isEmpty() ? garnetVer : kv.value(QStringLiteral("redis_version"));
        id.isGarnet = true;
        return id;
    }

    if (lowerAll.contains(QStringLiteral("falkordb"))) {
        id.detectedKind = DatabaseKind::FalkorDb;
        id.engineName = QStringLiteral("FalkorDB");
        id.version = kv.value(QStringLiteral("redis_version"));
        return id;
    }

    const QString valkeyVer = kv.value(QStringLiteral("valkey_version"));
    if (!valkeyVer.isEmpty()) {
        id.detectedKind = DatabaseKind::Valkey;
        id.engineName = QStringLiteral("Valkey");
        id.version = valkeyVer;
        id.isValkey = true;
        return id;
    }

    const QString kvrocksVer = kv.value(QStringLiteral("kvrocks_version"));
    const bool hasKvrocksMarker = !kvrocksVer.isEmpty() ||
                                  kv.contains(QStringLiteral("kvrocks_git_sha1")) ||
                                  lowerAll.contains(QStringLiteral("kvrocks"));
    const bool hasRocksDbMarker = lowerAll.contains(QStringLiteral("# rocksdb")) ||
                                  kv.contains(QStringLiteral("rocksdb_sequence_number")) ||
                                  kv.contains(QStringLiteral("block_cache_usage")) ||
                                  lowerAll.contains(QStringLiteral("rocksdb.estimate"));
    if (hasKvrocksMarker || hasRocksDbMarker) {
        id.detectedKind = DatabaseKind::Kvrocks;
        id.engineName = QStringLiteral("Apache Kvrocks");
        id.version = !kvrocksVer.isEmpty()
                         ? kvrocksVer
                         : kv.value(QStringLiteral("redis_version"));
        return id;
    }

    const QString tairVer = kv.value(QStringLiteral("tair_version"));
    if (!tairVer.isEmpty() ||
        kv.contains(QStringLiteral("tair_mode")) ||
        lowerAll.contains(QStringLiteral("aliyun_tair")) ||
        lowerAll.contains(QStringLiteral("tair"))) {
        id.detectedKind = DatabaseKind::AliyunTair;
        id.engineName = QStringLiteral("阿里云 Tair");
        id.version = !tairVer.isEmpty()
                         ? tairVer
                         : (!kv.value(QStringLiteral("redis_version")).isEmpty()
                                ? kv.value(QStringLiteral("redis_version"))
                                : kv.value(QStringLiteral("proxy_version")));
        id.isTair = true;
        return id;
    }

    id.detectedKind = DatabaseKind::Redis;
    id.engineName = QStringLiteral("Redis");
    id.version = kv.value(QStringLiteral("redis_version"));
    return id;
}

MemcachedServerSummary parseMemcachedStats(const QString &rawText) {
    MemcachedServerSummary summary;
    const QStringList lines = rawText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line == QLatin1String("END"))
            break;
        if (!line.startsWith(QStringLiteral("STAT ")))
            continue;
        const QString rest = line.mid(5);
        const int sp = rest.indexOf(QLatin1Char(' '));
        const QString key = sp > 0 ? rest.left(sp).trimmed() : rest.trimmed();
        const QString value = sp > 0 ? rest.mid(sp + 1).trimmed() : QString{};
        if (!key.isEmpty())
            summary.rawStats.insert(key, value);
    }

    summary.version = summary.rawStats.value(QStringLiteral("version"));
    summary.uptimeSeconds = summary.rawStats.value(QStringLiteral("uptime")).toLongLong();
    summary.currItems = summary.rawStats.value(QStringLiteral("curr_items")).toLongLong();
    summary.totalItems = summary.rawStats.value(QStringLiteral("total_items")).toLongLong();
    summary.bytesUsed = summary.rawStats.value(QStringLiteral("bytes")).toLongLong();
    summary.limitMaxBytes = summary.rawStats.value(QStringLiteral("limit_maxbytes")).toLongLong();
    summary.getHits = summary.rawStats.value(QStringLiteral("get_hits")).toLongLong();
    summary.getMisses = summary.rawStats.value(QStringLiteral("get_misses")).toLongLong();
    summary.evictions = summary.rawStats.value(QStringLiteral("evictions")).toLongLong();
    summary.currConnections = summary.rawStats.value(QStringLiteral("curr_connections")).toLongLong();

    const qint64 totalGets = summary.getHits + summary.getMisses;
    if (totalGets > 0)
        summary.hitRatePercent = (double(summary.getHits) * 100.0) / double(totalGets);
    else
        summary.hitRatePercent = 0.0;
    return summary;
}

QVector<MemcachedSlabInfo> parseMemcachedSlabsStats(const QString &rawText,
                                                    const QString &itemsRawText) {
    QMap<int, MemcachedSlabInfo> map;
    const QRegularExpression slabRe(QStringLiteral("^STAT\\s+(\\d+):([A-Za-z0-9_]+)\\s+(.*)$"));
    const QStringList slabLines = rawText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(slabLines.size()); ++i) {
        const QString line = slabLines.at(i).trimmed();
        if (line == QLatin1String("END"))
            break;
        const QRegularExpressionMatch m = slabRe.match(line);
        if (!m.hasMatch())
            continue;
        const int slabId = m.captured(1).toInt();
        const QString metric = m.captured(2);
        const qint64 val = m.captured(3).trimmed().toLongLong();
        MemcachedSlabInfo &info = map[slabId];
        info.slabId = slabId;
        if (metric == QLatin1String("chunk_size"))
            info.chunkSize = val;
        else if (metric == QLatin1String("chunks_per_page"))
            info.chunksPerPage = val;
        else if (metric == QLatin1String("total_pages"))
            info.totalPages = val;
        else if (metric == QLatin1String("total_chunks"))
            info.totalChunks = val;
        else if (metric == QLatin1String("used_chunks"))
            info.usedChunks = val;
        else if (metric == QLatin1String("free_chunks"))
            info.freeChunks = val;
        else if (metric == QLatin1String("mem_requested"))
            info.memRequested = val;
        else if (metric == QLatin1String("get_hits"))
            info.getHits = val;
        else if (metric == QLatin1String("cmd_set"))
            info.cmdSet = val;
        else if (metric == QLatin1String("evictions"))
            info.evictions = val;
    }

    if (!itemsRawText.isEmpty()) {
        const QRegularExpression itemRe(QStringLiteral("^STAT\\s+items:(\\d+):([A-Za-z0-9_]+)\\s+(.*)$"));
        const QStringList itemLines = itemsRawText.split(QLatin1Char('\n'));
        for (int i = 0; i < int(itemLines.size()); ++i) {
            const QString line = itemLines.at(i).trimmed();
            if (line == QLatin1String("END"))
                break;
            const QRegularExpressionMatch m = itemRe.match(line);
            if (!m.hasMatch())
                continue;
            const int slabId = m.captured(1).toInt();
            const QString metric = m.captured(2);
            const qint64 val = m.captured(3).trimmed().toLongLong();
            MemcachedSlabInfo &info = map[slabId];
            info.slabId = slabId;
            if (metric == QLatin1String("evicted") && info.evictions == 0)
                info.evictions = val;
        }
    }

    QVector<MemcachedSlabInfo> out;
    out.reserve(int(map.size()));
    for (auto it = map.constBegin(); it != map.constEnd(); ++it)
        out.append(it.value());
    return out;
}

QVector<MemcachedKeyEntry> parseMemcachedCachedump(const QString &rawText, int slabId) {
    QVector<MemcachedKeyEntry> entries;
    const QRegularExpression re(QStringLiteral("^ITEM\\s+(\\S+)\\s+\\[(\\d+)\\s+b;\\s+(-?\\d+)\\s+s\\]$"));
    const QStringList lines = rawText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line == QLatin1String("END"))
            break;
        const QRegularExpressionMatch m = re.match(line);
        if (!m.hasMatch())
            continue;
        MemcachedKeyEntry e;
        e.key = m.captured(1);
        e.sizeBytes = m.captured(2).toLongLong();
        e.expiresEpoch = m.captured(3).toLongLong();
        e.slabId = slabId;
        entries.append(std::move(e));
    }
    return entries;
}

QVector<MemcachedKeyEntry> parseMemcachedLruCrawlerMetadump(const QString &rawText) {
    QVector<MemcachedKeyEntry> entries;
    const QStringList lines = rawText.split(QLatin1Char('\n'));
    for (int i = 0; i < int(lines.size()); ++i) {
        const QString line = lines.at(i).trimmed();
        if (line == QLatin1String("END"))
            break;
        if (!line.startsWith(QStringLiteral("key=")))
            continue;
        MemcachedKeyEntry e;
        bool hasKey = false;
        const QStringList parts = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (int j = 0; j < int(parts.size()); ++j) {
            const QString &part = parts.at(j);
            if (part.startsWith(QStringLiteral("key="))) {
                e.key = QUrl::fromPercentEncoding(part.mid(4).toUtf8());
                hasKey = true;
            } else if (part.startsWith(QStringLiteral("exp="))) {
                e.expiresEpoch = part.mid(4).toLongLong();
            } else if (part.startsWith(QStringLiteral("cls="))) {
                e.slabId = part.mid(4).toInt();
            } else if (part.startsWith(QStringLiteral("size="))) {
                e.sizeBytes = part.mid(5).toLongLong();
            }
        }
        if (hasKey && !e.key.isEmpty())
            entries.append(std::move(e));
    }
    return entries;
}

QString formatMemcachedValuePretty(const QByteArray &raw, bool *isJsonOut) {
    if (isJsonOut)
        *isJsonOut = false;
    if (raw.isEmpty())
        return {};
    if (containsBinaryControlBytes(raw) || !isValidUtf8Bytes(raw))
        return formatHexPreview(raw);

    const QByteArray trimmed = raw.trimmed();
    if (!trimmed.isEmpty() && (trimmed.at(0) == '{' || trimmed.at(0) == '[')) {
        QJsonParseError err;
        const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &err);
        if (err.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
            if (isJsonOut)
                *isJsonOut = true;
            return QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
        }
    }
    return QString::fromUtf8(raw);
}

MemcachedServerSummary fetchMemcachedSummary(const ConnectionProfile &profile,
                                             QString *errorOut) {
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    if (!client.sendLine("stats", &err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    QString raw;
    if (!client.readUntilEnd(raw, &err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    if (raw.trimmed().startsWith(QStringLiteral("ERROR"))) {
        if (errorOut)
            *errorOut = raw.trimmed();
        return {};
    }
    return parseMemcachedStats(raw);
}

QVector<MemcachedSlabInfo> fetchMemcachedSlabs(const ConnectionProfile &profile,
                                               QString *errorOut) {
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    if (!client.sendLine("stats slabs", &err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    QString slabsRaw;
    if (!client.readUntilEnd(slabsRaw, &err)) {
        if (errorOut)
            *errorOut = err;
        return {};
    }
    QString itemsRaw;
    if (client.sendLine("stats items", &err))
        client.readUntilEnd(itemsRaw, &err);
    return parseMemcachedSlabsStats(slabsRaw, itemsRaw);
}

MemcachedScanResult scanMemcachedKeys(const ConnectionProfile &profile,
                                      const QString &prefix,
                                      int maxKeys) {
    MemcachedScanResult result;
    const int limit = qBound(1, maxKeys, kMaxScanKeysLimit);
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        result.error = err;
        return result;
    }

    // Primary strategy: lru_crawler metadump all (non-blocking, includes key metadata).
    if (!client.sendLine("lru_crawler metadump all", &err)) {
        result.error = err;
        return result;
    }

    QString firstLine;
    if (!client.readLine(firstLine, &err)) {
        result.error = err;
        return result;
    }

    const bool metadumpSupported = !isErrorLine(firstLine);
    if (metadumpSupported) {
        result.ok = true;
        result.methodUsed = QStringLiteral("lru_crawler");
        auto consumeLine = [&](const QString &line) {
            if (!line.startsWith(QStringLiteral("key=")))
                return;
            const QVector<MemcachedKeyEntry> parsed = parseMemcachedLruCrawlerMetadump(line);
            for (int i = 0; i < int(parsed.size()); ++i) {
                const MemcachedKeyEntry &entry = parsed.at(i);
                if (!prefix.isEmpty() && !entry.key.startsWith(prefix))
                    continue;
                if (int(result.keys.size()) < limit)
                    result.keys.append(entry);
                else
                    result.truncated = true;
            }
        };

        QString line = firstLine;
        for (;;) {
            if (line == QLatin1String("END"))
                break;
            consumeLine(line);
            if (!client.readLine(line, &err)) {
                result.ok = false;
                result.error = err;
                return result;
            }
        }
        return result;
    }

    // Fallback strategy: stats items + stats cachedump <slab> <limit>.
    if (!client.sendLine("stats items", &err)) {
        result.error = err;
        return result;
    }
    QString itemsRaw;
    if (!client.readUntilEnd(itemsRaw, &err)) {
        result.error = err;
        return result;
    }
    const QVector<int> slabIds = parseItemsSlabIds(itemsRaw);
    result.ok = true;
    result.methodUsed = QStringLiteral("cachedump");

    QSet<QString> seen;
    for (int i = 0; i < int(slabIds.size()); ++i) {
        const int slabId = slabIds.at(i);
        const int perSlabLimit = prefix.isEmpty()
                                     ? qMax(1, limit - int(result.keys.size()))
                                     : qMin(1000, kMaxScanKeysLimit);
        const QByteArray cmd = QStringLiteral("stats cachedump %1 %2")
                                   .arg(slabId)
                                   .arg(perSlabLimit)
                                   .toUtf8();
        if (!client.sendLine(cmd, &err)) {
            result.ok = false;
            result.error = err;
            return result;
        }
        QString dumpLine;
        if (!client.readLine(dumpLine, &err)) {
            result.ok = false;
            result.error = err;
            return result;
        }
        if (isErrorLine(dumpLine))
            continue;

        for (;;) {
            if (dumpLine == QLatin1String("END"))
                break;
            const QVector<MemcachedKeyEntry> entries = parseMemcachedCachedump(dumpLine, slabId);
            for (int j = 0; j < int(entries.size()); ++j) {
                const MemcachedKeyEntry &entry = entries.at(j);
                if (!prefix.isEmpty() && !entry.key.startsWith(prefix))
                    continue;
                if (seen.contains(entry.key))
                    continue;
                seen.insert(entry.key);
                if (int(result.keys.size()) < limit)
                    result.keys.append(entry);
                else
                    result.truncated = true;
            }
            if (!client.readLine(dumpLine, &err)) {
                result.ok = false;
                result.error = err;
                return result;
            }
        }
        if (result.truncated)
            break;
    }
    return result;
}

MemcachedValueItem getMemcachedValue(const ConnectionProfile &profile,
                                     const QString &key,
                                     int maxBytes) {
    MemcachedValueItem item;
    item.key = key;
    if (!isValidMemcachedKey(key)) {
        item.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(key);
        return item;
    }
    const int keepBytes = qBound(1, maxBytes, kMaxStoreValueBytes);
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        item.error = err;
        return item;
    }
    if (!client.sendLine("gets " + key.toUtf8(), &err)) {
        item.error = err;
        return item;
    }

    for (;;) {
        QString header;
        if (!client.readLine(header, &err)) {
            item.error = err;
            return item;
        }
        if (header == QLatin1String("END"))
            break;
        if (isErrorLine(header)) {
            item.error = header;
            return item;
        }
        if (header.startsWith(QStringLiteral("VALUE "))) {
            const QStringList parts = header.split(QLatin1Char(' '), Qt::SkipEmptyParts);
            if (parts.size() < 4)
                continue;
            const int flags = parts.at(2).toInt();
            bool lenOk = false;
            const qint64 nbytes64 = parts.at(3).toLongLong(&lenOk);
            if (!lenOk || nbytes64 < 0 || nbytes64 > 64LL * 1024 * 1024 ||
                nbytes64 > qint64(std::numeric_limits<int>::max())) {
                item.error = quesail::trText(QStringLiteral("Memcached 返回的值长度无效"));
                return item;
            }
            const quint64 cas = parts.size() >= 5 ? parts.at(4).toULongLong() : 0;
            QByteArray payload;
            bool truncated = false;
            if (!client.readBytesBounded(int(nbytes64), keepBytes, payload, truncated, &err)) {
                item.error = err;
                return item;
            }
            QByteArray crlf;
            bool dummyTrunc = false;
            if (!client.readBytesBounded(2, 2, crlf, dummyTrunc, &err)) {
                item.error = err;
                return item;
            }
            item.found = true;
            item.key = parts.at(1);
            item.flags = flags;
            item.value = std::move(payload);
            item.casToken = cas;
            item.truncated = truncated;
        }
    }
    return item;
}

MemcachedOpResult setMemcachedValue(const ConnectionProfile &profile,
                                    const QString &key,
                                    const QByteArray &value,
                                    int exptime,
                                    int flags) {
    MemcachedOpResult res;
    if (!isValidMemcachedKey(key)) {
        res.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(key);
        return res;
    }
    if (int(value.size()) > kMaxStoreValueBytes) {
        res.error = quesail::trText(QStringLiteral("值大小超出上限（最大 %1 MiB）"))
                        .arg(kMaxStoreValueBytes / (1024 * 1024));
        return res;
    }
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        res.error = err;
        return res;
    }
    const QByteArray header = QStringLiteral("set %1 %2 %3 %4\r\n")
                                  .arg(key)
                                  .arg(flags)
                                  .arg(exptime)
                                  .arg(int(value.size()))
                                  .toUtf8();
    if (!client.sendRaw(header + value + "\r\n", &err)) {
        res.error = err;
        return res;
    }
    QString resp;
    if (!client.readLine(resp, &err)) {
        res.error = err;
        return res;
    }
    if (resp == QLatin1String("STORED")) {
        res.ok = true;
        res.message = resp;
    } else {
        res.error = resp.isEmpty() ? quesail::trText(QStringLiteral("保存键值失败")) : resp;
    }
    return res;
}

MemcachedOpResult touchMemcachedKey(const ConnectionProfile &profile,
                                    const QString &key,
                                    int exptime) {
    MemcachedOpResult res;
    if (!isValidMemcachedKey(key)) {
        res.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(key);
        return res;
    }
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        res.error = err;
        return res;
    }
    const QByteArray cmd = QStringLiteral("touch %1 %2").arg(key).arg(exptime).toUtf8();
    if (!client.sendLine(cmd, &err)) {
        res.error = err;
        return res;
    }
    QString resp;
    if (!client.readLine(resp, &err)) {
        res.error = err;
        return res;
    }
    if (resp == QLatin1String("TOUCHED")) {
        res.ok = true;
        res.message = resp;
    } else {
        res.error = resp.isEmpty() ? quesail::trText(QStringLiteral("更新 TTL 失败")) : resp;
    }
    return res;
}

MemcachedOpResult deleteMemcachedKey(const ConnectionProfile &profile,
                                     const QString &key) {
    MemcachedOpResult res;
    if (!isValidMemcachedKey(key)) {
        res.error = quesail::trText(QStringLiteral("无效的 Memcached 键名：%1")).arg(key);
        return res;
    }
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        res.error = err;
        return res;
    }
    if (!client.sendLine("delete " + key.toUtf8(), &err)) {
        res.error = err;
        return res;
    }
    QString resp;
    if (!client.readLine(resp, &err)) {
        res.error = err;
        return res;
    }
    if (resp == QLatin1String("DELETED")) {
        res.ok = true;
        res.message = resp;
    } else {
        res.error = resp.isEmpty() ? quesail::trText(QStringLiteral("删除键失败")) : resp;
    }
    return res;
}

MemcachedOpResult flushMemcachedAll(const ConnectionProfile &profile) {
    MemcachedOpResult res;
    MemcachedClient client(profile);
    QString err;
    if (!client.connectToServer(&err)) {
        res.error = err;
        return res;
    }
    if (!client.sendLine("flush_all", &err)) {
        res.error = err;
        return res;
    }
    QString resp;
    if (!client.readLine(resp, &err)) {
        res.error = err;
        return res;
    }
    if (resp == QLatin1String("OK")) {
        res.ok = true;
        res.message = resp;
    } else {
        res.error = resp.isEmpty() ? quesail::trText(QStringLiteral("清空缓存失败")) : resp;
    }
    return res;
}

} // namespace quesail
