#include "quesail/redis_commands.hpp"
#include "quesail/i18n.hpp"
#include "quesail/types.hpp"
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>
#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace quesail {
RedisCommand parseRedisCommand(const QString& line) {
    RedisCommand command;
    const auto text = line.toUtf8();
    const auto hex = [](char value) {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    const auto space = [](char value) { return value == ' ' || value == '\t' || value == '\r'; };
    for (int i = 0; i < text.size();) {
        if (space(text[i])) { ++i; continue; }
        if (command.arguments.isEmpty() && text[i] == '#') break;
        QByteArray argument;
        char quote = 0;
        while (i < text.size()) {
            const char value = text[i++];
            if (!quote && space(value)) break;
            if (value == quote) {
                quote = 0;
                if (i < text.size() && !space(text[i])) command.error = "引号结束后需要空格";
                break;
            }
            if (!quote && (value == '"' || value == '\'')) { quote = value; continue; }
            if (value != '\\' || !quote) { argument += value; continue; }
            if (i == text.size()) break;
            const char escaped = text[i++];
            if (quote == '\'') {
                if (escaped != '\'') argument += '\\';
                argument += escaped;
            } else if (escaped == 'x' && i + 1 < text.size() && hex(text[i]) >= 0 && hex(text[i + 1]) >= 0) {
                argument += char(hex(text[i]) * 16 + hex(text[i + 1]));
                i += 2;
            } else {
                switch (escaped) {
                case 'n': argument += '\n'; break;
                case 'r': argument += '\r'; break;
                case 't': argument += '\t'; break;
                case 'b': argument += '\b'; break;
                case 'a': argument += '\a'; break;
                default: argument += escaped; break;
                }
            }
        }
        if (quote) command.error = "命令参数的引号未闭合";
        if (!command.error.isEmpty()) break;
        command.arguments << argument;
    }
    if (command.error.isEmpty() && !command.arguments.isEmpty()) {
        struct Arity { const char* name; int min; int max; };
        static constexpr Arity common[] = {
            {"PING", 0, 1}, {"GET", 1, 1}, {"TYPE", 1, 1}, {"TTL", 1, 1},
            {"SET", 2, -1}, {"DEL", 1, -1}, {"EXISTS", 1, -1}, {"HGET", 2, 2},
            {"LRANGE", 3, 3}, {"SADD", 2, -1}, {"DBSIZE", 0, 0},
        };
        const auto name = command.arguments.first().toUpper();
        const auto count = command.arguments.size() - 1;
        if (name == "FLUSHDB" || name == "FLUSHALL") {
            const auto mode = command.arguments.value(1).toUpper();
            if (count > 1 || (count == 1 && mode != "SYNC" && mode != "ASYNC"))
                command.error = "清库命令只接受可选参数 SYNC 或 ASYNC";
        }
        for (const auto& arity : common)
            if (name == arity.name && (count < arity.min || (arity.max >= 0 && count > arity.max))) {
                command.error = "Redis 命令参数数量不正确";
                break;
            }
    }
    return command;
}

RedisConsoleCommand classifyRedisConsoleCommand(const RedisCommand &command) {
    const auto verb = command.arguments.value(0).toUpper();
    if (verb == "SELECT" || verb == "RESET") return RedisConsoleCommand::SwitchDatabase;
    if (verb == "FLUSHDB") return RedisConsoleCommand::FlushDatabase;
    if (verb == "FLUSHALL") return RedisConsoleCommand::FlushInstance;
    return RedisConsoleCommand::Ordinary;
}

bool isRedisReadCommand(const QVector<QByteArray>& arguments) {
    static const QSet<QByteArray> reads{
        "PING", "ECHO", "INFO", "DBSIZE", "SCAN", "TYPE", "EXISTS", "TTL", "PTTL",
        "GET", "MGET", "GETRANGE", "STRLEN", "HGET", "HMGET", "HEXISTS", "HLEN", "HSCAN",
        "LINDEX", "LLEN", "LRANGE", "SCARD", "SISMEMBER", "SMISMEMBER", "SSCAN",
        "ZCARD", "ZCOUNT", "ZLEXCOUNT", "ZRANGE", "ZREVRANGE", "ZRANGEBYSCORE",
        "ZSCORE", "ZMSCORE", "ZRANK", "ZREVRANK", "ZSCAN", "XRANGE", "XREVRANGE", "XLEN",
        "XPENDING", "SELECT"
    };
    if (arguments.isEmpty()) return false;
    const auto verb = arguments.front().toUpper();
    if (reads.contains(verb)) return true;
    if (arguments.size() < 2) return false;
    const auto subcommand = arguments.at(1).toUpper();
    if (verb == "CLIENT") return subcommand == "LIST" || subcommand == "INFO" || subcommand == "ID";
    if (verb == "SLOWLOG") return subcommand == "GET" || subcommand == "LEN";
    if (verb == "MEMORY") return subcommand == "USAGE" || subcommand == "STATS";
    if (verb == "OBJECT") return subcommand == "ENCODING" || subcommand == "FREQ" ||
                                 subcommand == "IDLETIME" || subcommand == "REFCOUNT";
    if (verb == "XINFO") return subcommand == "STREAM" || subcommand == "GROUPS" ||
                                subcommand == "CONSUMERS";
    return false;
}

bool supportsClusterLogicalDatabases(DatabaseKind kind,const QString& version) {
    return kind==DatabaseKind::Valkey && QVersionNumber::fromString(version)>=QVersionNumber(9,0);
}

QStringList redisCommandNames() {
    return {"APPEND", "DBSIZE", "DECR", "DEL", "EXISTS", "EXPIRE", "GET", "GETDEL",
            "HDEL", "HEXISTS", "HGET", "HGETALL", "HKEYS", "HLEN", "HSCAN", "HSET",
            "INCR", "INFO", "LINDEX", "LLEN", "LPOP", "LPUSH", "LRANGE", "MGET",
            "MSET", "PERSIST", "PING", "PTTL", "PUBLISH", "RENAME", "RPOP", "RPUSH", "SADD",
            "SCAN", "SCARD", "SELECT", "SET", "SISMEMBER", "SMEMBERS", "SLOWLOG", "SREM", "SSCAN", "STRLEN",
            "TTL", "TYPE", "UNLINK", "XADD", "XLEN", "XRANGE", "ZADD", "ZCARD", "ZRANGE",
            "ZREM", "ZSCAN", "ZSCORE"};
}

QString quoteRedisArgument(const QByteArray& value) {
    QByteArray quoted(1, '"');
    for (const unsigned char byte : value) {
        if (byte < 32 || byte > 126) quoted += "\\x" + QByteArray(1, char(byte)).toHex();
        else {
            if (byte == '"' || byte == '\\') quoted += '\\';
            quoted += char(byte);
        }
    }
    return QString::fromLatin1(quoted + '"');
}

namespace {
bool hasActiveRedisScanFilter(const RedisScanRequest& request) {
    return !request.pattern.isEmpty() || !request.valueContains.isEmpty() ||
           !request.type.isEmpty() || request.persistentOnly;
}
}

int redisScanCountHint(const RedisScanRequest& request) {
    return hasActiveRedisScanFilter(request) ? 500 : 64;
}

int redisScanMaxEmptyPages(const RedisScanRequest& request) {
    return hasActiveRedisScanFilter(request) ? 32 : 4;
}

RedisClusterRedirect parseRedisClusterRedirect(const QString& errorMessage) {
    static const QRegularExpression re(
        QStringLiteral("\\A\\s*(?:-\\s*)?(?:ERR\\s+)?(MOVED|ASK)\\s+(\\d+)\\s+(\\[[^\\]]+\\]|[^\\s:]+):(\\d+)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = re.match(errorMessage);
    if (!match.hasMatch())
        return {};

    bool slotOk = false;
    bool portOk = false;
    const int slot = match.captured(2).toInt(&slotOk);
    const int port = match.captured(4).toInt(&portOk);
    QString host = match.captured(3).trimmed();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2)
        host = host.mid(1, host.size() - 2).trimmed();

    if (!slotOk || !portOk || slot < 0 || slot >= 16384 || port <= 0 || port > 65535 || host.isEmpty())
        return {};

    RedisClusterRedirect out;
    out.kind = match.captured(1).compare(QLatin1String("ASK"), Qt::CaseInsensitive) == 0
        ? RedisClusterRedirectKind::Ask
        : RedisClusterRedirectKind::Moved;
    out.slot = slot;
    out.host = host;
    out.port = port;
    return out;
}

bool shouldFollowRedisRedirect(int hopCount, int maxHops) {
    const int clampedMax = std::clamp(maxHops, 1, 16);
    return hopCount >= 0 && hopCount < clampedMax;
}

QVector<RedisKeyspaceDbStats> parseRedisKeyspaceInfo(const QString& infoOutput) {
    static const QRegularExpression lineRe(
        QStringLiteral("^db(\\d+):keys=(\\d+),expires=(\\d+)(?:,avg_ttl=(\\d+))?\\b"),
        QRegularExpression::CaseInsensitiveOption);
    QMap<int, RedisKeyspaceDbStats> byDb;
    const QStringList lines = infoOutput.split(QLatin1Char('\n'));
    for (const QString& raw : lines) {
        const QString line = raw.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        const auto m = lineRe.match(line);
        if (!m.hasMatch())
            continue;
        RedisKeyspaceDbStats stats;
        stats.dbIndex = m.captured(1).toInt();
        stats.keys = m.captured(2).toLongLong();
        stats.expires = m.captured(3).toLongLong();
        stats.avgTtlMs = m.captured(4).isEmpty() ? 0 : m.captured(4).toLongLong();
        byDb.insert(stats.dbIndex, stats);
    }
    return byDb.values().toVector();
}

RedisClusterKeySummary aggregateRedisClusterKeyCounts(const QStringList& masterNodeInfoOutputs) {
    RedisClusterKeySummary summary;
    summary.nodeCount = masterNodeInfoOutputs.size();
    QMap<int, RedisKeyspaceDbStats> merged;
    for (const QString& info : masterNodeInfoOutputs) {
        const auto dbs = parseRedisKeyspaceInfo(info);
        for (const auto& db : dbs) {
            auto& acc = merged[db.dbIndex];
            acc.dbIndex = db.dbIndex;
            acc.keys += db.keys;
            acc.expires += db.expires;
            summary.totalKeys += db.keys;
            summary.totalExpires += db.expires;
        }
    }
    summary.databases = merged.values().toVector();
    return summary;
}

QString encodeRedisClusterScanCursor(const RedisClusterScanCursor& state) {
    if (state.completed)
        return QStringLiteral("0");
    const QByteArray cur = state.nodeCursor.trimmed().isEmpty() ? QByteArrayLiteral("0") : state.nodeCursor.trimmed();
    return QStringLiteral("%1:%2").arg(std::max(0, state.nodeIndex)).arg(QString::fromLatin1(cur));
}

RedisClusterScanCursor decodeRedisClusterScanCursor(const QString& encoded) {
    RedisClusterScanCursor state;
    const QString trimmed = encoded.trimmed();
    if (trimmed.isEmpty() || trimmed == QLatin1String("0"))
        return state;
    const int colon = trimmed.indexOf(QLatin1Char(':'));
    if (colon <= 0)
        return state;
    bool ok = false;
    const int nodeIdx = trimmed.left(colon).toInt(&ok);
    const QByteArray cur = trimmed.mid(colon + 1).toLatin1().trimmed();
    if (!ok || nodeIdx < 0)
        return state;
    state.nodeIndex = nodeIdx;
    state.nodeCursor = cur.isEmpty() ? QByteArrayLiteral("0") : cur;
    return state;
}

RedisClusterScanCursor advanceRedisClusterScanCursor(const RedisClusterScanCursor& current,
                                                     const QByteArray& nextNodeCursor,
                                                     int totalMasterNodes) {
    if (totalMasterNodes <= 0)
        return {0, QByteArrayLiteral("0"), true};
    const QByteArray cleanNext = nextNodeCursor.trimmed();
    if (!cleanNext.isEmpty() && cleanNext != QByteArrayLiteral("0"))
        return {std::max(0, current.nodeIndex), cleanNext, false};
    const int nextNode = std::max(0, current.nodeIndex) + 1;
    if (nextNode < totalMasterNodes)
        return {nextNode, QByteArrayLiteral("0"), false};
    return {0, QByteArrayLiteral("0"), true};
}

QString remapRedisClusterRedirectHost(const QString& redirectHost, const QString& configuredSeedHost) {
    const QString redir = redirectHost.trimmed();
    const QString seed = configuredSeedHost.trimmed();
    auto isLoopback = [](const QString& h) {
        return h.isEmpty() ||
               h == QLatin1String("127.0.0.1") ||
               h == QLatin1String("0.0.0.0") ||
               h.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 ||
               h == QLatin1String("::1") ||
               h == QLatin1String("[::1]");
    };
    if (isLoopback(redir) && !isLoopback(seed))
        return seed;
    return redir;
}

QStringList buildRedisSafeScanCommand(const QByteArray& cursor, const QString& pattern, int count) {
    QStringList cmd;
    const QString cur = QString::fromUtf8(cursor).trimmed();
    cmd << QStringLiteral("SCAN") << (cur.isEmpty() ? QStringLiteral("0") : cur);
    const QString pat = pattern.trimmed();
    if (!pat.isEmpty())
        cmd << QStringLiteral("MATCH") << pat;
    cmd << QStringLiteral("COUNT") << QString::number(std::clamp(count, 10, 5000));
    return cmd;
}

RedisTlsEndpointConfig resolveRedisTlsEndpoint(const QString& host, bool tlsEnabled,
                                               const QString& overrideSni) {
    RedisTlsEndpointConfig cfg;
    cfg.useTls = tlsEnabled;
    const QString h = host.trimmed();
    const QString lower = h.toLower();
    cfg.requiresServerNameIndication =
        lower.endsWith(QLatin1String(".cache.amazonaws.com")) ||
        lower.endsWith(QLatin1String(".cache.amazonaws.com.cn")) ||
        lower.endsWith(QLatin1String(".redis.cache.windows.net")) ||
        lower.endsWith(QLatin1String(".upstash.io"));

    const QString sni = overrideSni.trimmed();
    if (!sni.isEmpty()) {
        cfg.sniHost = sni;
    } else if (!h.isEmpty()) {
        QHostAddress addr;
        if (!addr.setAddress(h))
            cfg.sniHost = h;
    }
    if (cfg.requiresServerNameIndication)
        cfg.useTls = true;
    return cfg;
}

RedisNewKeyPlan buildRedisCreateKeyCommands(const RedisNewKeySpec& spec) {
    RedisNewKeyPlan plan;
    const QString key = spec.key.trimmed();
    if (key.isEmpty()) {
        plan.error = QStringLiteral("Redis 键名不能为空。");
        return plan;
    }
    if (spec.ttlSeconds < 0) {
        plan.error = QStringLiteral("Redis 过期时间（TTL）不能为负数。");
        return plan;
    }
    if (spec.value.isEmpty() && !spec.allowEmptyValue) {
        plan.error = QStringLiteral("键值不能为空（如需创建空字符串键请显式允许空值）。");
        return plan;
    }

    const QString kind = spec.type.trimmed().toLower();
    if (kind == QLatin1String("string") || kind.isEmpty()) {
        QStringList cmd{QStringLiteral("SET"), key, spec.value};
        if (spec.ttlSeconds > 0)
            cmd << QStringLiteral("EX") << QString::number(spec.ttlSeconds);
        plan.commands.push_back(cmd);
        plan.valid = true;
        return plan;
    }
    if (kind == QLatin1String("hash")) {
        const QString field = spec.field.trimmed();
        if (field.isEmpty()) {
            plan.error = QStringLiteral("Hash 类型必须填写字段名（field）。");
            return plan;
        }
        plan.commands.push_back({QStringLiteral("HSET"), key, field, spec.value});
    } else if (kind == QLatin1String("list")) {
        plan.commands.push_back({QStringLiteral("RPUSH"), key, spec.value});
    } else if (kind == QLatin1String("set")) {
        plan.commands.push_back({QStringLiteral("SADD"), key, spec.value});
    } else if (kind == QLatin1String("zset")) {
        if (!std::isfinite(spec.score)) {
            plan.error = QStringLiteral("ZSet 分值必须是有限数值。");
            return plan;
        }
        plan.commands.push_back({QStringLiteral("ZADD"), key, QString::number(spec.score, 'g', 17), spec.value});
    } else {
        plan.error = quesail::trText(QStringLiteral("不支持的 Redis 数据类型：%1。")).arg(spec.type);
        return plan;
    }

    if (spec.ttlSeconds > 0)
        plan.commands.push_back({QStringLiteral("EXPIRE"), key, QString::number(spec.ttlSeconds)});
    plan.valid = true;
    return plan;
}

QString formatRedisTtlLabel(qint64 ttlSeconds) {
    if (ttlSeconds == -1)
        return QStringLiteral("永不过期");
    if (ttlSeconds < -1)
        return QStringLiteral("不存在");
    if (ttlSeconds < 60)
        return QStringLiteral("%1s").arg(ttlSeconds);
    if (ttlSeconds < 3600)
        return QStringLiteral("%1m %2s").arg(ttlSeconds / 60).arg(ttlSeconds % 60);
    if (ttlSeconds < 86400)
        return QStringLiteral("%1h %2m").arg(ttlSeconds / 3600).arg((ttlSeconds % 3600) / 60);
    return QStringLiteral("%1d %2h").arg(ttlSeconds / 86400).arg((ttlSeconds % 86400) / 3600);
}

QVector<RedisKeyRowSummary> filterRedisKeyRows(const QVector<RedisKeyRowSummary>& rows,
                                               const QString& keyPattern,
                                               RedisTtlFilter ttlFilter,
                                               qint64 maxTtlSeconds) {
    const QString pat = keyPattern.trimmed();
    const qint64 safeMaxTtl = qMax<qint64>(0, maxTtlSeconds);
    QVector<RedisKeyRowSummary> out;
    out.reserve(rows.size());
    for (const RedisKeyRowSummary& row : rows) {
        if (!pat.isEmpty() && !row.key.contains(pat, Qt::CaseInsensitive))
            continue;
        switch (ttlFilter) {
        case RedisTtlFilter::All:
            break;
        case RedisTtlFilter::PersistentOnly:
            if (row.ttlSeconds != -1)
                continue;
            break;
        case RedisTtlFilter::ExpiringOnly:
            if (row.ttlSeconds < 0)
                continue;
            break;
        case RedisTtlFilter::ExpiringWithinSeconds:
            if (row.ttlSeconds < 0 || row.ttlSeconds > safeMaxTtl)
                continue;
            break;
        }
        out.append(row);
    }
    return out;
}

QVector<RedisKeyRowSummary> sortRedisKeyRows(const QVector<RedisKeyRowSummary>& rows,
                                             RedisKeySortField field,
                                             bool ascending) {
    QVector<RedisKeyRowSummary> sorted = rows;
    auto keyLess = [](const QString& a, const QString& b) {
        const int ci = QString::compare(a, b, Qt::CaseInsensitive);
        if (ci != 0)
            return ci < 0;
        return QString::compare(a, b, Qt::CaseSensitive) < 0;
    };

    auto effectiveTtl = [](qint64 ttl) -> qint64 {
        if (ttl == -1) // Persistent key (no expiry)
            return std::numeric_limits<qint64>::max() - 1;
        if (ttl < -1)  // Missing / invalid key
            return std::numeric_limits<qint64>::max();
        return ttl;
    };

    std::stable_sort(sorted.begin(), sorted.end(), [&](const RedisKeyRowSummary& a, const RedisKeyRowSummary& b) {
        int cmp = 0;
        switch (field) {
        case RedisKeySortField::KeyName:
            cmp = QString::compare(a.key, b.key, Qt::CaseInsensitive);
            if (cmp == 0)
                cmp = QString::compare(a.key, b.key, Qt::CaseSensitive);
            break;
        case RedisKeySortField::Type:
            cmp = QString::compare(a.type, b.type, Qt::CaseInsensitive);
            if (cmp == 0)
                cmp = keyLess(a.key, b.key) ? -1 : (keyLess(b.key, a.key) ? 1 : 0);
            break;
        case RedisKeySortField::Ttl: {
            const qint64 ta = effectiveTtl(a.ttlSeconds);
            const qint64 tb = effectiveTtl(b.ttlSeconds);
            if (ta != tb)
                cmp = (ta < tb) ? -1 : 1;
            else
                cmp = keyLess(a.key, b.key) ? -1 : (keyLess(b.key, a.key) ? 1 : 0);
            break;
        }
        }
        return ascending ? (cmp < 0) : (cmp > 0);
    });
    return sorted;
}

PhpSerializedPreviewResult inspectPhpSerializedRedisValue(const QByteArray& rawBytes, int maxPreviewBytes) {
    PhpSerializedPreviewResult result;
    result.rawBytes = rawBytes;
    if (rawBytes.isEmpty())
        return result;

    result.containsNullBytes = rawBytes.contains('\0');

    // Quick structural signature check for PHP serialize() formats
    static const QRegularExpression kPhpSerializedRe(
        QStringLiteral("^(?:O:\\d+:\"[^\"]+\":\\d+:\\{|C:\\d+:\"[^\"]+\":\\d+:\\{|a:\\d+:\\{|s:\\d+:\"[^\"]*\"|i:-?\\d+;|d:[^;]+;|b:[01];|N;)"));
    const QByteArray probe = rawBytes.left(256);
    QString probeEscaped;
    probeEscaped.reserve(probe.size());
    for (const char ch : probe) {
        if (ch == '\0')
            probeEscaped.append(QStringLiteral("\\0"));
        else
            probeEscaped.append(QLatin1Char(ch));
    }
    result.looksLikePhpSerialized = kPhpSerializedRe.match(probeEscaped).hasMatch();

    const int cappedBytes = qBound(64, maxPreviewBytes, 512 * 1024);
    const QByteArray slice = rawBytes.left(cappedBytes);
    QByteArray out;
    out.reserve(slice.size() + 16);
    for (const char ch : slice) {
        if (ch == '\\') {
            out.append("\\\\");
        } else if (ch == '\0') {
            out.append("\\0");
        } else {
            out.append(ch);
        }
    }
    result.displayPreview = QString::fromUtf8(out);
    if (rawBytes.size() > cappedBytes)
        result.displayPreview += QStringLiteral("...[truncated]");
    return result;
}

QByteArray decodePhpSerializedNulEscapes(const QString& escapedText) {
    const QByteArray utf8 = escapedText.toUtf8();
    QByteArray decoded;
    decoded.reserve(utf8.size());
    for (int i = 0; i < utf8.size(); ++i) {
        if (utf8.at(i) == '\\' && i + 1 < utf8.size()) {
            const char next = utf8.at(i + 1);
            if (next == '0') {
                decoded.append('\0');
                ++i;
                continue;
            }
            if (next == '\\') {
                decoded.append('\\');
                ++i;
                continue;
            }
        }
        decoded.append(utf8.at(i));
    }
    return decoded;
}

RedisBitmapPreview formatBoundedRedisBitmapPreview(const QByteArray& rawBytes,
                                                   int maxPreviewBytes,
                                                   int maxSetOffsets) {
    RedisBitmapPreview preview;
    preview.totalBytes = rawBytes.size();
    preview.totalBits = preview.totalBytes * 8;
    if (rawBytes.isEmpty())
        return preview;

    const int cappedPreviewBytes = qBound(1, maxPreviewBytes, 16384);
    const int cappedSetOffsets = qBound(0, maxSetOffsets, 4096);
    preview.truncated = rawBytes.size() > cappedPreviewBytes;

    const int previewBytesCount = qMin<int>(rawBytes.size(), cappedPreviewBytes);
    preview.bitStringPreview.reserve(previewBytesCount * 9);
    preview.firstSetOffsets.reserve(qMin(256, cappedSetOffsets));

    static constexpr int kPopcount[16] = {0, 1, 1, 2, 1, 2, 2, 3, 1, 2, 2, 3, 2, 3, 3, 4};

    for (qint64 byteIdx = 0; byteIdx < rawBytes.size(); ++byteIdx) {
        const unsigned char b = static_cast<unsigned char>(rawBytes.at(int(byteIdx)));
        preview.setBitCount += kPopcount[b >> 4] + kPopcount[b & 0x0F];

        const bool needBitsText = byteIdx < previewBytesCount;
        const bool needOffsets = preview.firstSetOffsets.size() < cappedSetOffsets;
        if (needBitsText || (needOffsets && b != 0)) {
            if (needBitsText && byteIdx > 0)
                preview.bitStringPreview.append(QLatin1Char(' '));
            for (int bit = 0; bit < 8; ++bit) {
                // Redis BITMAP stores bits MSB-first within each byte
                const bool isSet = (b & (0x80 >> bit)) != 0;
                if (needBitsText)
                    preview.bitStringPreview.append(isSet ? QLatin1Char('1') : QLatin1Char('0'));
                if (isSet && preview.firstSetOffsets.size() < cappedSetOffsets)
                    preview.firstSetOffsets.append(byteIdx * 8 + bit);
            }
        }
    }

    if (preview.truncated)
        preview.bitStringPreview.append(QStringLiteral(" ...[truncated]"));
    return preview;
}

namespace {
struct CborCursor {
    const QByteArray& bytes;
    int pos = 0;
    int itemCount = 0;
    int maxDepth = 16;
    int maxItems = 1000;
    bool truncated = false;
    QString error;

    bool readU64(quint8 addInfo, quint64& valOut) {
        if (addInfo < 24) {
            valOut = addInfo;
            return true;
        }
        int extra = 0;
        if (addInfo == 24) extra = 1;
        else if (addInfo == 25) extra = 2;
        else if (addInfo == 26) extra = 4;
        else if (addInfo == 27) extra = 8;
        else {
            error = QStringLiteral("不支持的非定长或保留 CBOR 整数编码。");
            return false;
        }
        if (pos + extra > bytes.size()) {
            error = QStringLiteral("CBOR 数据在读取整数载荷时意外截断。");
            return false;
        }
        quint64 v = 0;
        for (int i = 0; i < extra; ++i)
            v = (v << 8) | static_cast<unsigned char>(bytes.at(pos++));
        valOut = v;
        return true;
    }

    QJsonValue parseValue(int depth) {
        if (!error.isEmpty())
            return {};
        if (depth > maxDepth) {
            error = quesail::trText(QStringLiteral("CBOR 嵌套深度超过安全限制（%1）。")).arg(maxDepth);
            return {};
        }
        if (itemCount >= maxItems) {
            truncated = true;
            return QStringLiteral("[truncated]");
        }
        if (pos >= bytes.size()) {
            error = QStringLiteral("CBOR 数据流意外结束。");
            return {};
        }

        ++itemCount;
        const quint8 initial = static_cast<quint8>(bytes.at(pos++));
        const quint8 major = initial >> 5;
        const quint8 add = initial & 0x1F;

        if (major == 0 || major == 1) {
            quint64 mag = 0;
            if (!readU64(add, mag))
                return {};
            if (major == 0) {
                if (mag <= quint64(std::numeric_limits<qint64>::max()))
                    return QJsonValue(qint64(mag));
                return QString::number(mag);
            }
            if (mag <= quint64(std::numeric_limits<qint64>::max()))
                return QJsonValue(-1 - qint64(mag));
            return QStringLiteral("-%1").arg(mag + 1);
        }

        if (major == 2 || major == 3) {
            quint64 len = 0;
            if (!readU64(add, len))
                return {};
            if (len > quint64(bytes.size() - pos)) {
                error = QStringLiteral("CBOR 字符串或字节串长度超出剩余缓冲。");
                return {};
            }
            const QByteArray slice = bytes.mid(pos, int(len));
            pos += int(len);
            if (major == 3)
                return QString::fromUtf8(slice);
            return QStringLiteral("0x") + QString::fromLatin1(slice.toHex());
        }

        if (major == 4) {
            quint64 count = 0;
            if (!readU64(add, count))
                return {};
            QJsonArray arr;
            for (quint64 i = 0; i < count; ++i) {
                if (itemCount >= maxItems) {
                    truncated = true;
                    break;
                }
                const QJsonValue elem = parseValue(depth + 1);
                if (!error.isEmpty())
                    return {};
                arr.append(elem);
            }
            return arr;
        }

        if (major == 5) {
            quint64 pairs = 0;
            if (!readU64(add, pairs))
                return {};
            QJsonObject obj;
            for (quint64 i = 0; i < pairs; ++i) {
                if (itemCount >= maxItems) {
                    truncated = true;
                    break;
                }
                const QJsonValue keyVal = parseValue(depth + 1);
                if (!error.isEmpty())
                    return {};
                const QJsonValue valVal = parseValue(depth + 1);
                if (!error.isEmpty())
                    return {};
                obj.insert(keyVal.toVariant().toString(), valVal);
            }
            return obj;
        }

        if (major == 6) {
            quint64 tag = 0;
            if (!readU64(add, tag))
                return {};
            Q_UNUSED(tag);
            return parseValue(depth + 1);
        }

        if (major == 7) {
            if (add == 20) return false;
            if (add == 21) return true;
            if (add == 22 || add == 23) return QJsonValue(QJsonValue::Null);
            if (add == 25 && pos + 2 <= bytes.size()) {
                const quint16 half = qFromBigEndian<quint16>(reinterpret_cast<const uchar*>(bytes.constData() + pos));
                pos += 2;
                const int sign = (half >> 15) & 1;
                const int exp = (half >> 10) & 0x1F;
                const int frac = half & 0x3FF;
                double val = 0.0;
                if (exp == 0) val = std::ldexp(double(frac), -24);
                else if (exp == 31) val = std::numeric_limits<double>::quiet_NaN();
                else val = std::ldexp(double(frac + 1024), exp - 25);
                if (sign) val = -val;
                return std::isfinite(val) ? QJsonValue(val) : QJsonValue(QStringLiteral("NaN"));
            }
            if (add == 26 && pos + 4 <= bytes.size()) {
                const quint32 bits = qFromBigEndian<quint32>(reinterpret_cast<const uchar*>(bytes.constData() + pos));
                pos += 4;
                float f = 0.0f;
                std::memcpy(&f, &bits, sizeof(float));
                return std::isfinite(f) ? QJsonValue(double(f)) : QJsonValue(QStringLiteral("NaN"));
            }
            if (add == 27 && pos + 8 <= bytes.size()) {
                const quint64 bits = qFromBigEndian<quint64>(reinterpret_cast<const uchar*>(bytes.constData() + pos));
                pos += 8;
                double d = 0.0;
                std::memcpy(&d, &bits, sizeof(double));
                return std::isfinite(d) ? QJsonValue(d) : QJsonValue(QStringLiteral("NaN"));
            }
            error = QStringLiteral("不支持的 CBOR 简单类型或浮点载荷。");
            return {};
        }

        error = QStringLiteral("无法解析的 CBOR 主类型。");
        return {};
    }
};
} // namespace

CborDecodeResult decodeCborToJsonPreview(const QByteArray& cborBytes, int maxDepth, int maxItems) {
    CborDecodeResult res;
    if (cborBytes.isEmpty()) {
        res.error = QStringLiteral("CBOR 数据不能为空。");
        return res;
    }

    CborCursor cursor{cborBytes, 0, 0, qBound(1, maxDepth, 64), qBound(1, maxItems, 10000), false, {}};
    const QJsonValue root = cursor.parseValue(0);
    if (!cursor.error.isEmpty()) {
        res.error = cursor.error;
        return res;
    }

    res.valid = true;
    res.truncated = cursor.truncated;
    if (root.isObject()) {
        res.jsonPreview = QString::fromUtf8(QJsonDocument(root.toObject()).toJson(QJsonDocument::Indented));
    } else if (root.isArray()) {
        res.jsonPreview = QString::fromUtf8(QJsonDocument(root.toArray()).toJson(QJsonDocument::Indented));
    } else if (root.isNull()) {
        res.jsonPreview = QStringLiteral("null");
    } else if (root.isBool()) {
        res.jsonPreview = root.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    } else {
        res.jsonPreview = root.toVariant().toString();
    }
    return res;
}

QString formatRedisJsonValueOrArray(const QString& rawText, bool pretty, int maxOutputBytes) {
    const QString trimmed = rawText.trimmed();
    if (trimmed.isEmpty())
        return {};
    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray()))
        return rawText;

    const QByteArray encoded = doc.toJson(pretty ? QJsonDocument::Indented : QJsonDocument::Compact);
    const int cap = qBound(256, maxOutputBytes, 4 * 1024 * 1024);
    if (encoded.size() > cap)
        return QString::fromUtf8(encoded.left(cap)) + QStringLiteral("\n...[truncated]");
    return QString::fromUtf8(encoded);
}

RedisListRangeWindow computeRedisListRangeWindow(qint64 totalLength,
                                                 int pageIndex,
                                                 int pageSize,
                                                 bool descending) {
    RedisListRangeWindow win;
    const qint64 boundedPage = qMax(0, pageIndex);
    const qint64 boundedSize = qBound(1, pageSize, 5000);
    win.reverseDisplay = descending;
    if (totalLength <= 0) {
        win.startIndex = 0;
        win.stopIndex = -1;
        return win;
    }

    if (!descending) {
        win.startIndex = boundedPage * boundedSize;
        if (win.startIndex >= totalLength) {
            win.startIndex = 0;
            win.stopIndex = -1;
            return win;
        }
        win.stopIndex = qMin(totalLength - 1, win.startIndex + boundedSize - 1);
        return win;
    }

    const qint64 endFromTail = totalLength - 1 - boundedPage * boundedSize;
    if (endFromTail < 0) {
        win.startIndex = 0;
        win.stopIndex = -1;
        return win;
    }
    win.startIndex = qMax<qint64>(0, endFromTail - boundedSize + 1);
    win.stopIndex = endFromTail;
    return win;
}
}
