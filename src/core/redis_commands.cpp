#include "quesail/redis_commands.hpp"
#include "quesail/types.hpp"
#include <QHostAddress>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>
#include <algorithm>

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
}
