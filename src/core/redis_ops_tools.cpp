#include "quesail/redis_ops_tools.hpp"

#include "quesail/i18n.hpp"
#include "quesail/redis_commands.hpp"
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <vector>

namespace quesail {
namespace {

QString cleanRedisToken(QString token) {
    token = token.trimmed();
    if (token.size() >= 2 &&
        ((token.startsWith(QLatin1Char('"')) && token.endsWith(QLatin1Char('"'))) ||
         (token.startsWith(QLatin1Char('\'')) && token.endsWith(QLatin1Char('\''))))) {
        token = token.mid(1, token.size() - 2);
    }
    return token;
}

std::optional<qint64> parseRedisInt(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return std::nullopt;
    if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::Int ||
        value.userType() == QMetaType::ULongLong || value.userType() == QMetaType::UInt) {
        return value.toLongLong();
    }
    QString text = cleanRedisToken(value.toString());
    if (text.isEmpty() || text.compare(QLatin1String("(nil)"), Qt::CaseInsensitive) == 0 ||
        text.compare(QLatin1String("nil"), Qt::CaseInsensitive) == 0 ||
        text.compare(QLatin1String("null"), Qt::CaseInsensitive) == 0) {
        return std::nullopt;
    }
    static const QRegularExpression intPrefixRe(QStringLiteral("^\\(integer\\)\\s*(-?\\d+)$"),
                                                QRegularExpression::CaseInsensitiveOption);
    const auto m = intPrefixRe.match(text);
    if (m.hasMatch())
        text = m.captured(1);
    bool ok = false;
    const qint64 parsed = text.toLongLong(&ok);
    return ok ? std::optional<qint64>(parsed) : std::nullopt;
}

bool isFlattenedRespResult(const QueryResult &result) {
    return result.columns.size() >= 2 &&
           result.columns.at(0) == QStringLiteral("位置") &&
           result.columns.at(1) == QStringLiteral("返回值");
}

struct RespItem {
    int topIndex = -1;
    QVector<int> subPath;
    QVariant value;
    QString type;
};

QVector<RespItem> extractRespItems(const QueryResult &result) {
    QVector<RespItem> items;
    items.reserve(result.rows.size());
    for (const auto &row : result.rows) {
        if (row.size() < 2)
            continue;
        const QString path = row.at(0).toString();
        const QStringList parts = path.split(QLatin1Char('/'), Qt::SkipEmptyParts);
        if (parts.isEmpty())
            continue;
        bool ok = false;
        const int top = parts.at(0).toInt(&ok);
        if (!ok || top <= 0)
            continue;
        RespItem item;
        item.topIndex = top;
        for (int i = 1; i < parts.size(); ++i) {
            bool subOk = false;
            const int sub = parts.at(i).toInt(&subOk);
            if (subOk)
                item.subPath.append(sub);
        }
        item.value = row.at(1);
        item.type = row.value(2).toString();
        items.append(std::move(item));
    }
    return items;
}

QVector<QVector<QPair<QString, QVariant>>> groupRespKeyValueBlocks(const QueryResult &result) {
    const auto items = extractRespItems(result);
    QMap<int, QVector<RespItem>> byTop;
    for (const auto &item : items)
        byTop[item.topIndex].append(item);

    QVector<QVector<QPair<QString, QVariant>>> blocks;
    for (auto it = byTop.cbegin(); it != byTop.cend(); ++it) {
        const auto &groupItems = it.value();
        QVector<QPair<QString, QVariant>> pairs;
        for (int i = 0; i + 1 < groupItems.size(); i += 2) {
            pairs.append({cleanRedisToken(groupItems.at(i).value.toString()).toLower(),
                          groupItems.at(i + 1).value});
        }
        if (!pairs.isEmpty())
            blocks.append(std::move(pairs));
    }
    return blocks;
}

QStringList tokenizeRedisCliTokens(const QString &blockText) {
    QStringList tokens;
    const QString s = blockText;
    const int n = s.size();
    int i = 0;
    while (i < n) {
        while (i < n && s.at(i).isSpace())
            ++i;
        if (i >= n)
            break;
        // Skip numbered redis-cli prefix like "1)" or "10)"
        if (s.at(i).isDigit()) {
            int j = i;
            while (j < n && s.at(j).isDigit())
                ++j;
            if (j < n && s.at(j) == QLatin1Char(')')) {
                i = j + 1;
                continue;
            }
        }
        // Handle "(integer) 123" or "(nil)" or "(empty array)"
        if (s.at(i) == QLatin1Char('(')) {
            const int close = s.indexOf(QLatin1Char(')'), i);
            if (close > i) {
                const QString tag = s.mid(i, close - i + 1).toLower();
                i = close + 1;
                if (tag == QLatin1String("(integer)")) {
                    while (i < n && s.at(i).isSpace())
                        ++i;
                    int j = i;
                    if (j < n && s.at(j) == QLatin1Char('-'))
                        ++j;
                    while (j < n && s.at(j).isDigit())
                        ++j;
                    if (j > i) {
                        tokens.append(s.mid(i, j - i));
                        i = j;
                    }
                    continue;
                }
                if (tag == QLatin1String("(nil)")) {
                    tokens.append(QStringLiteral("(nil)"));
                }
                continue;
            }
        }
        if (s.at(i) == QLatin1Char('"') || s.at(i) == QLatin1Char('\'')) {
            const QChar quote = s.at(i++);
            QString buf;
            while (i < n) {
                const QChar ch = s.at(i++);
                if (ch == QLatin1Char('\\') && i < n) {
                    const QChar next = s.at(i++);
                    if (next == QLatin1Char('n'))
                        buf.append(QLatin1Char('\n'));
                    else if (next == QLatin1Char('r'))
                        buf.append(QLatin1Char('\r'));
                    else if (next == QLatin1Char('t'))
                        buf.append(QLatin1Char('\t'));
                    else
                        buf.append(next);
                } else if (ch == quote) {
                    break;
                } else {
                    buf.append(ch);
                }
            }
            tokens.append(buf);
            continue;
        }
        int j = i;
        while (j < n && !s.at(j).isSpace())
            ++j;
        tokens.append(s.mid(i, j - i));
        i = j;
    }
    return tokens;
}

QVector<QStringList> splitTopLevelNumberedBlocks(const QString &rawText) {
    QVector<QStringList> blocks;
    const QStringList lines = rawText.split(QLatin1Char('\n'));
    static const QRegularExpression numberedLineRe(QStringLiteral("^(\\s*)(\\d+)\\)\\s+(.*)$"));
    int topIndent = -1;
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty())
            continue;
        const auto m = numberedLineRe.match(line);
        if (m.hasMatch()) {
            topIndent = m.captured(1).size();
            break;
        }
        return {};
    }
    if (topIndent < 0)
        return {};

    QString current;
    bool hasAnyTop = false;
    for (const QString &line : lines) {
        if (line.trimmed().isEmpty())
            continue;
        const auto m = numberedLineRe.match(line);
        if (m.hasMatch() && m.captured(1).size() == topIndent) {
            hasAnyTop = true;
            if (!current.isEmpty())
                blocks.append(tokenizeRedisCliTokens(current));
            current = line;
        } else {
            if (!current.isEmpty())
                current.append(QLatin1Char('\n'));
            current.append(line);
        }
    }
    if (!current.isEmpty())
        blocks.append(tokenizeRedisCliTokens(current));
    if (!hasAnyTop)
        blocks.clear();
    return blocks;
}

bool parseHostPortString(const QString &endpointText, QString &hostOut, int &portOut) {
    const QString trimmed = cleanRedisToken(endpointText);
    if (trimmed.isEmpty())
        return false;
    const int atPos = trimmed.indexOf(QLatin1Char('@'));
    const QString clean = atPos >= 0 ? trimmed.left(atPos) : trimmed;
    const int lastColon = clean.lastIndexOf(QLatin1Char(':'));
    if (lastColon <= 0)
        return false;
    bool ok = false;
    const int port = clean.mid(lastColon + 1).toInt(&ok);
    if (!ok || port <= 0 || port > 65535)
        return false;
    QString host = clean.left(lastColon).trimmed();
    if (host.startsWith(QLatin1Char('[')) && host.endsWith(QLatin1Char(']')) && host.size() > 2)
        host = host.mid(1, host.size() - 2).trimmed();
    if (host.isEmpty())
        return false;
    hostOut = host;
    portOut = port;
    return true;
}

RedisClusterSlotSummary finalizeClusterSlotSummary(QVector<RedisClusterSlotRange> ranges,
                                                   const QSet<QString> &extraMasters,
                                                   const QSet<QString> &extraReplicas) {
    RedisClusterSlotSummary summary;
    std::sort(ranges.begin(), ranges.end(), [](const RedisClusterSlotRange &a, const RedisClusterSlotRange &b) {
        if (a.startSlot != b.startSlot)
            return a.startSlot < b.startSlot;
        return a.endSlot < b.endSlot;
    });

    std::vector<bool> covered(16384, false);
    QSet<QString> masters = extraMasters;
    QSet<QString> replicas = extraReplicas;

    for (auto &range : ranges) {
        if (range.startSlot < 0 || range.endSlot < range.startSlot || range.endSlot >= 16384)
            continue;
        const QString masterEp = range.masterEndpoint();
        if (!masterEp.isEmpty())
            masters.insert(masterEp);
        for (const QString &rep : std::as_const(range.replicas)) {
            if (!rep.isEmpty())
                replicas.insert(rep);
        }
        int rangeUnique = 0;
        for (int slot = range.startSlot; slot <= range.endSlot; ++slot) {
            if (!covered[size_t(slot)]) {
                covered[size_t(slot)] = true;
                ++summary.coveredSlots;
                ++rangeUnique;
            }
        }
        if (!masterEp.isEmpty())
            summary.slotsPerMaster[masterEp] += rangeUnique;
        summary.ranges.append(range);
    }

    summary.totalSlots = 16384;
    summary.missingSlots = qMax(0, 16384 - summary.coveredSlots);
    summary.completeCoverage = (summary.coveredSlots == 16384);
    summary.masterCount = masters.size();
    summary.replicaCount = replicas.size();
    return summary;
}

bool parseSlotRangeToken(const QString &text, int &startSlot, int &endSlot) {
    const QString trimmed = text.trimmed();
    if (trimmed.isEmpty())
        return false;
    static const QRegularExpression rangeRe(QStringLiteral("^(\\d+)\\s*(?:–|-|\\.\\.)\\s*(\\d+)$"));
    const auto m = rangeRe.match(trimmed);
    if (m.hasMatch()) {
        bool ok1 = false, ok2 = false;
        const int a = m.captured(1).toInt(&ok1);
        const int b = m.captured(2).toInt(&ok2);
        if (ok1 && ok2 && a >= 0 && b >= a && b < 16384) {
            startSlot = a;
            endSlot = b;
            return true;
        }
        return false;
    }
    bool ok = false;
    const int single = trimmed.toInt(&ok);
    if (ok && single >= 0 && single < 16384) {
        startSlot = single;
        endSlot = single;
        return true;
    }
    return false;
}

} // namespace

QString normalizeRedisKeyType(const QString &rawType) {
    QString t = cleanRedisToken(rawType).toLower();
    if (t.startsWith(QLatin1Char('+')))
        t = t.mid(1).trimmed();
    if (t == QLatin1String("none") || t == QLatin1String("null"))
        return {};
    return t;
}

qint64 parseRedisMemoryUsageValue(const QVariant &value) {
    const auto parsed = parseRedisInt(value);
    if (!parsed || *parsed < 0)
        return -1;
    return *parsed;
}

qint64 parseRedisDebugObjectSerializedLength(const QString &debugOutput) {
    static const QRegularExpression re(QStringLiteral("\\bserializedlength:(\\d+)\\b"),
                                       QRegularExpression::CaseInsensitiveOption);
    const auto m = re.match(debugOutput);
    if (!m.hasMatch())
        return -1;
    bool ok = false;
    const qint64 bytes = m.captured(1).toLongLong(&ok);
    return (ok && bytes >= 0) ? bytes : -1;
}

qint64 normalizeRedisTtlSeconds(const QVariant &ttlValue, bool isMilliseconds) {
    const auto parsed = parseRedisInt(ttlValue);
    if (!parsed)
        return -2;
    const qint64 raw = *parsed;
    if (raw == -1 || raw <= -2)
        return raw;
    if (!isMilliseconds)
        return raw;
    if (raw == 0)
        return 0;
    return qMax<qint64>(1, (raw + 500) / 1000);
}

qint64 estimateRedisFallbackBytes(const QString &type, qint64 lengthOrCount) {
    if (lengthOrCount <= 0)
        return 0;
    const QString norm = normalizeRedisKeyType(type);
    if (norm == QLatin1String("string"))
        return lengthOrCount + 48;
    // Heuristic overhead per element for hash/list/set/zset/stream when MEMORY USAGE is unavailable
    return lengthOrCount * 64 + 64;
}

QString formatRedisMemoryBytes(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("—");
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024)
        return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    if (bytes < 1024LL * 1024 * 1024)
        return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 2);
    return QStringLiteral("%1 GiB").arg(double(bytes) / (1024.0 * 1024.0 * 1024.0), 0, 'f', 2);
}

QString formatRedisDisplayKey(const QByteArray &rawKey) {
    const QString text = QString::fromUtf8(rawKey);
    const bool printable = !rawKey.isEmpty() && text.toUtf8() == rawKey &&
        std::none_of(text.cbegin(), text.cend(), [](QChar ch) { return ch.category() == QChar::Other_Control; });
    return printable ? text : quoteRedisArgument(rawKey);
}

QVector<RedisBigKeyEntry> parseRedisAnalyzeResult(const QueryResult &result) {
    QVector<RedisBigKeyEntry> entries;
    entries.reserve(result.rows.size());
    for (const auto &row : result.rows) {
        if (row.size() < 4)
            continue;
        RedisBigKeyEntry entry;
        entry.displayKey = row.at(0).toString();
        entry.rawKey = entry.displayKey.toUtf8();
        entry.memoryBytes = qMax<qint64>(0, parseRedisMemoryUsageValue(row.at(1)));
        const auto freq = parseRedisInt(row.at(2));
        entry.lfuFreq = freq ? *freq : -1;
        entry.type = normalizeRedisKeyType(row.at(3).toString());
        if (entry.type.isEmpty())
            entry.type = QStringLiteral("unknown");
        entries.append(std::move(entry));
    }
    return entries;
}

RedisBigKeyReport aggregateRedisBigKeys(const QVector<RedisBigKeyEntry> &entries, int maxEntries) {
    RedisBigKeyReport report;
    const int cappedLimit = qBound(1, maxEntries, kRedisBigKeyMaxEntries);

    QHash<QByteArray, RedisBigKeyEntry> deduped;
    deduped.reserve(entries.size());
    QVector<RedisBigKeyEntry> normalized;
    normalized.reserve(entries.size());

    for (RedisBigKeyEntry entry : entries) {
        if (entry.rawKey.isEmpty() && !entry.displayKey.isEmpty())
            entry.rawKey = entry.displayKey.toUtf8();
        if (entry.displayKey.isEmpty() && !entry.rawKey.isEmpty())
            entry.displayKey = formatRedisDisplayKey(entry.rawKey);
        if (entry.rawKey.isEmpty() && entry.displayKey.isEmpty())
            continue;
        entry.type = normalizeRedisKeyType(entry.type);
        if (entry.type.isEmpty())
            entry.type = QStringLiteral("unknown");
        entry.memoryBytes = qMax<qint64>(0, entry.memoryBytes);

        const QByteArray dedupKey = entry.rawKey;
        auto existing = deduped.find(dedupKey);
        if (existing != deduped.end()) {
            if (entry.memoryBytes > existing->memoryBytes)
                *existing = entry;
            continue;
        }
        deduped.insert(dedupKey, entry);
    }

    normalized = deduped.values().toVector();
    report.totalSampledKeys = normalized.size();

    QHash<QString, RedisMemoryTypeSummary> byType;
    for (const auto &entry : std::as_const(normalized)) {
        report.totalMemoryBytes += entry.memoryBytes;
        auto &typeSummary = byType[entry.type];
        typeSummary.type = entry.type;
        ++typeSummary.keyCount;
        typeSummary.totalBytes += entry.memoryBytes;
        typeSummary.maxKeyBytes = qMax(typeSummary.maxKeyBytes, entry.memoryBytes);
    }

    std::sort(normalized.begin(), normalized.end(), [](const RedisBigKeyEntry &a, const RedisBigKeyEntry &b) {
        if (a.memoryBytes != b.memoryBytes)
            return a.memoryBytes > b.memoryBytes;
        return QString::compare(a.displayKey, b.displayKey, Qt::CaseSensitive) < 0;
    });

    if (normalized.size() > cappedLimit) {
        report.truncated = true;
        normalized.resize(cappedLimit);
    }
    report.topKeys = std::move(normalized);

    report.typeSummaries = byType.values().toVector();
    std::sort(report.typeSummaries.begin(), report.typeSummaries.end(),
              [](const RedisMemoryTypeSummary &a, const RedisMemoryTypeSummary &b) {
                  if (a.totalBytes != b.totalBytes)
                      return a.totalBytes > b.totalBytes;
                  if (a.keyCount != b.keyCount)
                      return a.keyCount > b.keyCount;
                  return QString::compare(a.type, b.type, Qt::CaseSensitive) < 0;
              });

    return report;
}

QString normalizeRedisPrefixPattern(const QString &rawPrefix) {
    const QString trimmed = rawPrefix.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("*");
    if (trimmed.contains(QLatin1Char('*')) || trimmed.contains(QLatin1Char('?')) ||
        trimmed.contains(QLatin1Char('['))) {
        return trimmed;
    }
    return trimmed + QLatin1Char('*');
}

RedisBatchTtlPlan buildRedisBatchTtlCommands(const QVector<QByteArray> &keys,
                                             RedisBatchTtlAction action,
                                             qint64 ttlSeconds,
                                             int maxKeys) {
    RedisBatchTtlPlan plan;
    plan.action = action;
    plan.ttlSeconds = ttlSeconds;
    const int cap = qBound(1, maxKeys, kRedisBatchTtlMaxKeys);

    if (action == RedisBatchTtlAction::SetTtl &&
        (ttlSeconds < 1 || ttlSeconds > 365LL * 24 * 60 * 60)) {
        plan.error = QStringLiteral("TTL 秒数必须在 1 秒至 365 天（31536000 秒）之间。");
        return plan;
    }

    QVector<QByteArray> uniqueKeys;
    uniqueKeys.reserve(keys.size());
    QSet<QByteArray> seen;
    for (const QByteArray &key : keys) {
        if (key.isEmpty()) {
            ++plan.skippedCount;
            continue;
        }
        if (seen.contains(key)) {
            ++plan.skippedCount;
            continue;
        }
        seen.insert(key);
        uniqueKeys.append(key);
    }

    plan.matchedCount = uniqueKeys.size();
    if (uniqueKeys.isEmpty()) {
        plan.error = QStringLiteral("没有匹配到可执行变更的有效键。");
        return plan;
    }

    if (uniqueKeys.size() > cap) {
        plan.capped = true;
        plan.skippedCount += (uniqueKeys.size() - cap);
        uniqueKeys.resize(cap);
    }

    plan.plannedKeys = uniqueKeys;
    plan.plannedCount = uniqueKeys.size();
    plan.commands.reserve(uniqueKeys.size());
    for (const QByteArray &key : std::as_const(uniqueKeys)) {
        const QString quoted = quoteRedisArgument(key);
        switch (action) {
        case RedisBatchTtlAction::SetTtl:
            plan.commands.append(QStringLiteral("EXPIRE %1 %2").arg(quoted).arg(ttlSeconds));
            break;
        case RedisBatchTtlAction::Persist:
            plan.commands.append(QStringLiteral("PERSIST %1").arg(quoted));
            break;
        case RedisBatchTtlAction::Delete:
            plan.commands.append(QStringLiteral("UNLINK %1").arg(quoted));
            break;
        }
    }

    plan.valid = true;
    const QString actionLabel = action == RedisBatchTtlAction::SetTtl
        ? quesail::trText(QStringLiteral("设置 TTL=%1s")).arg(ttlSeconds)
        : action == RedisBatchTtlAction::Persist
            ? QStringLiteral("移除过期时间 (PERSIST)")
            : QStringLiteral("异步删除 (UNLINK)");
    if (plan.capped) {
        plan.summary = quesail::trText(QStringLiteral("匹配 %1 个键，已按安全上限截断为 %2 个键（%3）"))
                           .arg(plan.matchedCount)
                           .arg(plan.plannedCount)
                           .arg(actionLabel);
    } else {
        plan.summary = quesail::trText(QStringLiteral("计划处理 %1 个键（%2）"))
                           .arg(plan.plannedCount)
                           .arg(actionLabel);
    }
    return plan;
}

QStringList chunkRedisCommandLines(const QStringList &commands, int chunkSize) {
    const int safeChunk = qBound(1, chunkSize, 256);
    QStringList chunks;
    for (int i = 0; i < commands.size(); i += safeChunk) {
        QStringList slice;
        const int end = qMin(commands.size(), i + safeChunk);
        slice.reserve(end - i);
        for (int j = i; j < end; ++j)
            slice.append(commands.at(j));
        chunks.append(slice.join(QLatin1Char('\n')));
    }
    return chunks;
}

QVector<RedisStreamGroupInfo> parseRedisStreamGroupsResult(const QueryResult &result) {
    QVector<RedisStreamGroupInfo> groups;
    if (isFlattenedRespResult(result)) {
        const auto blocks = groupRespKeyValueBlocks(result);
        for (const auto &pairs : blocks) {
            RedisStreamGroupInfo g;
            for (const auto &pair : pairs) {
                if (pair.first == QLatin1String("name"))
                    g.name = cleanRedisToken(pair.second.toString());
                else if (pair.first == QLatin1String("consumers"))
                    g.consumers = parseRedisInt(pair.second).value_or(0);
                else if (pair.first == QLatin1String("pending"))
                    g.pending = parseRedisInt(pair.second).value_or(0);
                else if (pair.first == QLatin1String("last-delivered-id"))
                    g.lastDeliveredId = cleanRedisToken(pair.second.toString());
                else if (pair.first == QLatin1String("entries-read"))
                    g.entriesRead = parseRedisInt(pair.second);
                else if (pair.first == QLatin1String("lag"))
                    g.lag = parseRedisInt(pair.second);
            }
            if (!g.name.isEmpty())
                groups.append(std::move(g));
        }
        return groups;
    }

    // Tabular QueryResult (e.g. redisPreview(..., streamGroups=true))
    for (const auto &row : result.rows) {
        if (row.size() < 4)
            continue;
        RedisStreamGroupInfo g;
        g.name = row.at(0).toString();
        g.consumers = parseRedisInt(row.at(1)).value_or(0);
        g.pending = parseRedisInt(row.at(2)).value_or(0);
        g.lastDeliveredId = row.at(3).toString();
        if (row.size() >= 5)
            g.lag = parseRedisInt(row.at(4));
        if (!g.name.isEmpty())
            groups.append(std::move(g));
    }
    return groups;
}

QVector<RedisStreamGroupInfo> parseRedisStreamGroupsText(const QString &rawText) {
    QVector<RedisStreamGroupInfo> groups;
    const auto blocks = splitTopLevelNumberedBlocks(rawText);
    if (!blocks.isEmpty()) {
        for (const QStringList &tokens : blocks) {
            RedisStreamGroupInfo g;
            for (int i = 0; i + 1 < tokens.size(); i += 2) {
                const QString k = tokens.at(i).toLower();
                const QString &v = tokens.at(i + 1);
                if (k == QLatin1String("name"))
                    g.name = v;
                else if (k == QLatin1String("consumers"))
                    g.consumers = parseRedisInt(v).value_or(0);
                else if (k == QLatin1String("pending"))
                    g.pending = parseRedisInt(v).value_or(0);
                else if (k == QLatin1String("last-delivered-id"))
                    g.lastDeliveredId = v;
                else if (k == QLatin1String("entries-read"))
                    g.entriesRead = parseRedisInt(v);
                else if (k == QLatin1String("lag"))
                    g.lag = parseRedisInt(v);
            }
            if (!g.name.isEmpty())
                groups.append(std::move(g));
        }
        return groups;
    }

    // Key=Value line fallback
    const QStringList lines = rawText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QStringList tokens = tokenizeRedisCliTokens(line);
        RedisStreamGroupInfo g;
        for (const QString &tok : tokens) {
            const int eq = tok.indexOf(QLatin1Char('='));
            if (eq <= 0)
                continue;
            const QString k = tok.left(eq).toLower();
            const QString v = cleanRedisToken(tok.mid(eq + 1));
            if (k == QLatin1String("name"))
                g.name = v;
            else if (k == QLatin1String("consumers"))
                g.consumers = parseRedisInt(v).value_or(0);
            else if (k == QLatin1String("pending"))
                g.pending = parseRedisInt(v).value_or(0);
            else if (k == QLatin1String("last-delivered-id"))
                g.lastDeliveredId = v;
            else if (k == QLatin1String("entries-read"))
                g.entriesRead = parseRedisInt(v);
            else if (k == QLatin1String("lag"))
                g.lag = parseRedisInt(v);
        }
        if (!g.name.isEmpty())
            groups.append(std::move(g));
    }
    return groups;
}

QVector<RedisStreamConsumerInfo> parseRedisStreamConsumersResult(const QueryResult &result) {
    QVector<RedisStreamConsumerInfo> consumers;
    if (isFlattenedRespResult(result)) {
        const auto blocks = groupRespKeyValueBlocks(result);
        for (const auto &pairs : blocks) {
            RedisStreamConsumerInfo c;
            for (const auto &pair : pairs) {
                if (pair.first == QLatin1String("name"))
                    c.name = cleanRedisToken(pair.second.toString());
                else if (pair.first == QLatin1String("pending"))
                    c.pending = parseRedisInt(pair.second).value_or(0);
                else if (pair.first == QLatin1String("idle"))
                    c.idleMs = parseRedisInt(pair.second).value_or(0);
                else if (pair.first == QLatin1String("inactive"))
                    c.inactiveMs = parseRedisInt(pair.second);
            }
            if (!c.name.isEmpty())
                consumers.append(std::move(c));
        }
        return consumers;
    }

    for (const auto &row : result.rows) {
        if (row.size() < 3)
            continue;
        RedisStreamConsumerInfo c;
        c.name = row.at(0).toString();
        c.pending = parseRedisInt(row.at(1)).value_or(0);
        c.idleMs = parseRedisInt(row.at(2)).value_or(0);
        if (row.size() >= 4)
            c.inactiveMs = parseRedisInt(row.at(3));
        if (!c.name.isEmpty())
            consumers.append(std::move(c));
    }
    return consumers;
}

QVector<RedisStreamConsumerInfo> parseRedisStreamConsumersText(const QString &rawText) {
    QVector<RedisStreamConsumerInfo> consumers;
    const auto blocks = splitTopLevelNumberedBlocks(rawText);
    if (!blocks.isEmpty()) {
        for (const QStringList &tokens : blocks) {
            RedisStreamConsumerInfo c;
            for (int i = 0; i + 1 < tokens.size(); i += 2) {
                const QString k = tokens.at(i).toLower();
                const QString &v = tokens.at(i + 1);
                if (k == QLatin1String("name"))
                    c.name = v;
                else if (k == QLatin1String("pending"))
                    c.pending = parseRedisInt(v).value_or(0);
                else if (k == QLatin1String("idle"))
                    c.idleMs = parseRedisInt(v).value_or(0);
                else if (k == QLatin1String("inactive"))
                    c.inactiveMs = parseRedisInt(v);
            }
            if (!c.name.isEmpty())
                consumers.append(std::move(c));
        }
        return consumers;
    }

    const QStringList lines = rawText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QStringList tokens = tokenizeRedisCliTokens(line);
        RedisStreamConsumerInfo c;
        for (const QString &tok : tokens) {
            const int eq = tok.indexOf(QLatin1Char('='));
            if (eq <= 0)
                continue;
            const QString k = tok.left(eq).toLower();
            const QString v = cleanRedisToken(tok.mid(eq + 1));
            if (k == QLatin1String("name"))
                c.name = v;
            else if (k == QLatin1String("pending"))
                c.pending = parseRedisInt(v).value_or(0);
            else if (k == QLatin1String("idle"))
                c.idleMs = parseRedisInt(v).value_or(0);
            else if (k == QLatin1String("inactive"))
                c.inactiveMs = parseRedisInt(v);
        }
        if (!c.name.isEmpty())
            consumers.append(std::move(c));
    }
    return consumers;
}

QVector<RedisStreamPendingEntry> parseRedisStreamPendingResult(const QueryResult &result) {
    QVector<RedisStreamPendingEntry> entries;
    if (isFlattenedRespResult(result)) {
        const auto items = extractRespItems(result);
        QMap<int, QVector<RespItem>> byTop;
        for (const auto &item : items) {
            if (!item.subPath.isEmpty())
                byTop[item.topIndex].append(item);
        }
        for (auto it = byTop.cbegin(); it != byTop.cend(); ++it) {
            const auto &rowItems = it.value();
            if (rowItems.size() < 4)
                continue;
            RedisStreamPendingEntry p;
            p.messageId = cleanRedisToken(rowItems.at(0).value.toString());
            p.consumer = cleanRedisToken(rowItems.at(1).value.toString());
            p.idleMs = parseRedisInt(rowItems.at(2).value).value_or(0);
            p.deliveryCount = parseRedisInt(rowItems.at(3).value).value_or(0);
            if (!p.messageId.isEmpty())
                entries.append(std::move(p));
        }
        return entries;
    }

    for (const auto &row : result.rows) {
        if (row.size() < 4)
            continue;
        RedisStreamPendingEntry p;
        p.messageId = row.at(0).toString();
        p.consumer = row.at(1).toString();
        p.idleMs = parseRedisInt(row.at(2)).value_or(0);
        p.deliveryCount = parseRedisInt(row.at(3)).value_or(0);
        if (!p.messageId.isEmpty())
            entries.append(std::move(p));
    }
    return entries;
}

QVector<RedisStreamPendingEntry> parseRedisStreamPendingText(const QString &rawText) {
    QVector<RedisStreamPendingEntry> entries;
    const auto blocks = splitTopLevelNumberedBlocks(rawText);
    if (!blocks.isEmpty()) {
        for (const QStringList &tokens : blocks) {
            if (tokens.size() < 4)
                continue;
            RedisStreamPendingEntry p;
            p.messageId = tokens.at(0);
            p.consumer = tokens.at(1);
            p.idleMs = parseRedisInt(tokens.at(2)).value_or(0);
            p.deliveryCount = parseRedisInt(tokens.at(3)).value_or(0);
            if (!p.messageId.isEmpty())
                entries.append(std::move(p));
        }
        return entries;
    }

    const QStringList lines = rawText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &line : lines) {
        const QStringList tokens = tokenizeRedisCliTokens(line);
        if (tokens.size() < 4)
            continue;
        const auto idle = parseRedisInt(tokens.at(2));
        const auto deliveries = parseRedisInt(tokens.at(3));
        if (!idle || !deliveries)
            continue;
        RedisStreamPendingEntry p;
        p.messageId = tokens.at(0);
        p.consumer = tokens.at(1);
        p.idleMs = *idle;
        p.deliveryCount = *deliveries;
        if (!p.messageId.isEmpty())
            entries.append(std::move(p));
    }
    return entries;
}

QString buildRedisXGroupCreateCommand(const QByteArray &streamKey,
                                      const QString &groupName,
                                      const QString &startId,
                                      bool mkstream) {
    const QString cleanGroup = groupName.trimmed();
    if (streamKey.isEmpty() || cleanGroup.isEmpty())
        return {};
    const QString effectiveId = startId.trimmed().isEmpty() ? QStringLiteral("$") : startId.trimmed();
    QString cmd = QStringLiteral("XGROUP CREATE %1 %2 %3")
                      .arg(quoteRedisArgument(streamKey),
                           quoteRedisArgument(cleanGroup.toUtf8()),
                           quoteRedisArgument(effectiveId.toUtf8()));
    if (mkstream)
        cmd += QStringLiteral(" MKSTREAM");
    return cmd;
}

QString buildRedisXAckCommand(const QByteArray &streamKey,
                              const QString &groupName,
                              const QStringList &messageIds) {
    const QString cleanGroup = groupName.trimmed();
    if (streamKey.isEmpty() || cleanGroup.isEmpty())
        return {};
    QStringList ids;
    ids.reserve(messageIds.size());
    for (const QString &rawId : messageIds) {
        const QString trimmed = rawId.trimmed();
        if (!trimmed.isEmpty())
            ids.append(quoteRedisArgument(trimmed.toUtf8()));
    }
    if (ids.isEmpty())
        return {};
    return QStringLiteral("XACK %1 %2 %3")
        .arg(quoteRedisArgument(streamKey),
             quoteRedisArgument(cleanGroup.toUtf8()),
             ids.join(QLatin1Char(' ')));
}

QString RedisClusterSlotRange::masterEndpoint() const {
    if (masterHost.isEmpty() || masterPort <= 0)
        return {};
    return masterHost.contains(QLatin1Char(':'))
        ? QStringLiteral("[%1]:%2").arg(masterHost).arg(masterPort)
        : QStringLiteral("%1:%2").arg(masterHost).arg(masterPort);
}

RedisClusterSlotSummary parseRedisClusterSlotsResult(const QueryResult &result) {
    QVector<RedisClusterSlotRange> ranges;
    QSet<QString> extraMasters;
    QSet<QString> extraReplicas;

    if (isFlattenedRespResult(result)) {
        // Flattened RESP output from raw `CLUSTER SLOTS` command:
        // /top/1 = startSlot, /top/2 = endSlot, /top/3/1 = masterHost, /top/3/2 = masterPort, /top/3/3 = nodeId,
        // /top/4+/1 = replicaHost, /top/4+/2 = replicaPort
        const auto items = extractRespItems(result);
        QMap<int, QVector<RespItem>> byTop;
        for (const auto &item : items)
            byTop[item.topIndex].append(item);

        for (auto it = byTop.cbegin(); it != byTop.cend(); ++it) {
            RedisClusterSlotRange r;
            bool hasStart = false, hasEnd = false;
            QMap<int, QString> nodeHosts;
            QMap<int, int> nodePorts;
            QMap<int, QString> nodeIds;
            for (const auto &item : it.value()) {
                if (item.subPath.size() == 1) {
                    if (item.subPath.at(0) == 1) {
                        const auto v = parseRedisInt(item.value);
                        if (v) { r.startSlot = int(*v); hasStart = true; }
                    } else if (item.subPath.at(0) == 2) {
                        const auto v = parseRedisInt(item.value);
                        if (v) { r.endSlot = int(*v); hasEnd = true; }
                    }
                } else if (item.subPath.size() >= 2) {
                    const int nodeIdx = item.subPath.at(0);
                    const int fieldIdx = item.subPath.at(1);
                    if (fieldIdx == 1)
                        nodeHosts[nodeIdx] = cleanRedisToken(item.value.toString());
                    else if (fieldIdx == 2)
                        nodePorts[nodeIdx] = int(parseRedisInt(item.value).value_or(0));
                    else if (fieldIdx == 3)
                        nodeIds[nodeIdx] = cleanRedisToken(item.value.toString());
                }
            }
            if (!hasStart || !hasEnd)
                continue;
            r.masterHost = nodeHosts.value(3);
            r.masterPort = nodePorts.value(3);
            r.masterNodeId = nodeIds.value(3);
            for (auto nodeIt = nodeHosts.cbegin(); nodeIt != nodeHosts.cend(); ++nodeIt) {
                if (nodeIt.key() <= 3)
                    continue;
                const QString rh = nodeIt.value();
                const int rp = nodePorts.value(nodeIt.key());
                if (!rh.isEmpty() && rp > 0) {
                    const QString ep = rh.contains(QLatin1Char(':'))
                        ? QStringLiteral("[%1]:%2").arg(rh).arg(rp)
                        : QStringLiteral("%1:%2").arg(rh).arg(rp);
                    r.replicas.append(ep);
                }
            }
            ranges.append(std::move(r));
        }
        return finalizeClusterSlotSummary(std::move(ranges), extraMasters, extraReplicas);
    }

    // Structured output from RedisOperation::Topology:
    // columns = {"节点", "槽位", "角色", "状态", "复制来源"}
    QHash<QString, QStringList> replicasByMaster;
    for (const auto &row : result.rows) {
        if (row.size() < 3)
            continue;
        const QString endpoint = row.at(0).toString().trimmed();
        const QString slotText = row.at(1).toString().trimmed();
        const QString role = row.at(2).toString().trimmed();
        const QString status = row.value(3).toString().trimmed();
        const QString masterSource = row.value(4).toString().trimmed();

        if (!masterSource.isEmpty() && !endpoint.isEmpty()) {
            replicasByMaster[masterSource].append(endpoint);
            extraReplicas.insert(endpoint);
            continue;
        }
        int s = -1, e = -1;
        if (parseSlotRangeToken(slotText, s, e)) {
            RedisClusterSlotRange r;
            r.startSlot = s;
            r.endSlot = e;
            r.status = status;
            parseHostPortString(endpoint, r.masterHost, r.masterPort);
            ranges.append(std::move(r));
        } else if (!endpoint.isEmpty() && (role.contains(QStringLiteral("主")) || role.contains(QStringLiteral("单机")))) {
            extraMasters.insert(endpoint);
        }
    }
    for (auto &range : ranges) {
        const QString ep = range.masterEndpoint();
        if (!ep.isEmpty() && replicasByMaster.contains(ep))
            range.replicas = replicasByMaster.value(ep);
    }
    return finalizeClusterSlotSummary(std::move(ranges), extraMasters, extraReplicas);
}

RedisClusterSlotSummary parseRedisClusterSlotsText(const QString &rawText) {
    QVector<RedisClusterSlotRange> ranges;
    QSet<QString> extraMasters;
    QSet<QString> extraReplicas;

    // 1) Try `redis-cli CLUSTER SLOTS` numbered blocks:
    // 1) 1) (integer) 0
    //    2) (integer) 5460
    //    3) 1) "127.0.0.1"
    //       2) (integer) 7001
    //       3) "nodeId"
    const auto blocks = splitTopLevelNumberedBlocks(rawText);
    if (!blocks.isEmpty()) {
        for (const QStringList &tokens : blocks) {
            if (tokens.size() < 4)
                continue;
            const auto s = parseRedisInt(tokens.at(0));
            const auto e = parseRedisInt(tokens.at(1));
            if (!s || !e || *s < 0 || *e < *s || *e >= 16384)
                continue;
            RedisClusterSlotRange r;
            r.startSlot = int(*s);
            r.endSlot = int(*e);
            r.masterHost = tokens.at(2);
            r.masterPort = int(parseRedisInt(tokens.at(3)).value_or(0));
            int idx = 4;
            if (idx < tokens.size() && !parseRedisInt(tokens.at(idx)).has_value() &&
                !tokens.at(idx).contains(QLatin1Char('.'))) {
                r.masterNodeId = tokens.at(idx);
                ++idx;
            }
            // Remaining tokens can be replica (host, port, [nodeId]) tuples
            while (idx + 1 < tokens.size()) {
                const QString repHost = tokens.at(idx);
                const auto repPort = parseRedisInt(tokens.at(idx + 1));
                if (repPort && *repPort > 0 && *repPort <= 65535) {
                    const QString ep = repHost.contains(QLatin1Char(':'))
                        ? QStringLiteral("[%1]:%2").arg(repHost).arg(*repPort)
                        : QStringLiteral("%1:%2").arg(repHost).arg(*repPort);
                    r.replicas.append(ep);
                    idx += 2;
                    if (idx < tokens.size() && !tokens.at(idx).contains(QLatin1Char('.')))
                        ++idx; // skip replica node id
                } else {
                    ++idx;
                }
            }
            ranges.append(std::move(r));
        }
        if (!ranges.isEmpty())
            return finalizeClusterSlotSummary(std::move(ranges), extraMasters, extraReplicas);
    }

    // 2) Try `CLUSTER NODES` lines:
    // <id> <ip:port@cport> <flags> <master> <ping-sent> <pong-recv> <config-epoch> <link-state> <slot>...
    const QStringList lines = rawText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    QHash<QString, QString> idToEndpoint;
    QHash<QString, QStringList> masterReplicas;
    for (const QString &rawLine : lines) {
        const QStringList fields = rawLine.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 8)
            continue;
        QString host;
        int port = 0;
        if (!parseHostPortString(fields.at(1), host, port))
            continue;
        const QString ep = host.contains(QLatin1Char(':'))
            ? QStringLiteral("[%1]:%2").arg(host).arg(port)
            : QStringLiteral("%1:%2").arg(host).arg(port);
        idToEndpoint.insert(fields.at(0), ep);
    }
    for (const QString &rawLine : lines) {
        const QStringList fields = rawLine.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
        if (fields.size() < 8)
            continue;
        QString host;
        int port = 0;
        if (!parseHostPortString(fields.at(1), host, port))
            continue;
        const QString flags = fields.at(2);
        const QString ep = host.contains(QLatin1Char(':'))
            ? QStringLiteral("[%1]:%2").arg(host).arg(port)
            : QStringLiteral("%1:%2").arg(host).arg(port);
        if (flags.contains(QLatin1String("slave")) && fields.at(3) != QLatin1String("-")) {
            extraReplicas.insert(ep);
            const QString masterEp = idToEndpoint.value(fields.at(3));
            if (!masterEp.isEmpty())
                masterReplicas[masterEp].append(ep);
            continue;
        }
        if (flags.contains(QLatin1String("master")))
            extraMasters.insert(ep);
        for (int i = 8; i < fields.size(); ++i) {
            const QString &slotField = fields.at(i);
            if (slotField.startsWith(QLatin1Char('[')))
                continue; // skip migrating/importing annotations
            int s = -1, e = -1;
            if (parseSlotRangeToken(slotField, s, e)) {
                RedisClusterSlotRange r;
                r.startSlot = s;
                r.endSlot = e;
                r.masterHost = host;
                r.masterPort = port;
                r.masterNodeId = fields.at(0);
                r.status = fields.at(7);
                ranges.append(std::move(r));
            }
        }
    }
    for (auto &r : ranges) {
        const QString ep = r.masterEndpoint();
        if (masterReplicas.contains(ep))
            r.replicas = masterReplicas.value(ep);
    }
    return finalizeClusterSlotSummary(std::move(ranges), extraMasters, extraReplicas);
}

std::optional<RedisMonitorEntry> parseRedisMonitorLine(const QString &line) {
    const QString trimmed = line.trimmed();
    if (trimmed.isEmpty() || trimmed == QLatin1String("OK"))
        return std::nullopt;

    // Standard MONITOR format: 1700000000.123456 [0 127.0.0.1:52341] "GET" "key"
    static const QRegularExpression monitorRe(
        QStringLiteral("^(\\S+)\\s+\\[([^\\]]+)\\]\\s+(.+)$"));
    const auto m = monitorRe.match(trimmed);
    if (m.hasMatch()) {
        RedisMonitorEntry entry;
        entry.rawLine = trimmed;
        entry.timestamp = m.captured(1);
        const QString bracket = m.captured(2).trimmed();
        const int space = bracket.indexOf(QLatin1Char(' '));
        if (space > 0) {
            entry.db = bracket.left(space);
            entry.client = bracket.mid(space + 1).trimmed();
        } else {
            entry.client = bracket;
        }
        const QStringList tokens = tokenizeRedisCliTokens(m.captured(3));
        if (tokens.isEmpty())
            return std::nullopt;
        entry.command = tokens.first().toUpper();
        if (tokens.size() > 1)
            entry.argsPreview = tokens.mid(1).join(QLatin1Char(' ')).left(512);
        return entry;
    }

    // Simplified format: <timestamp> <client> <COMMAND> [args...]
    const QStringList tokens = tokenizeRedisCliTokens(trimmed);
    if (tokens.size() >= 3) {
        RedisMonitorEntry entry;
        entry.rawLine = trimmed;
        entry.timestamp = tokens.at(0);
        entry.client = tokens.at(1);
        entry.command = tokens.at(2).toUpper();
        if (tokens.size() > 3)
            entry.argsPreview = tokens.mid(3).join(QLatin1Char(' ')).left(512);
        return entry;
    }

    return std::nullopt;
}

QVector<RedisMonitorEntry> parseRedisClientListToEntries(const QString &clientListText,
                                                         const QString &timestamp) {
    QVector<RedisMonitorEntry> out;
    const QStringList lines = clientListText.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (const QString &rawLine : lines) {
        const QString line = rawLine.trimmed();
        if (line.isEmpty())
            continue;
        QHash<QString, QString> kv;
        const QStringList pairs = line.split(QLatin1Char(' '), Qt::SkipEmptyParts);
        for (const QString &pair : pairs) {
            const int eq = pair.indexOf(QLatin1Char('='));
            if (eq > 0)
                kv.insert(pair.left(eq), pair.mid(eq + 1));
        }
        if (!kv.contains(QLatin1String("addr")) && !kv.contains(QLatin1String("id")))
            continue;
        RedisMonitorEntry entry;
        entry.timestamp = timestamp;
        entry.db = kv.value(QStringLiteral("db"), QStringLiteral("0"));
        const QString name = kv.value(QStringLiteral("name"));
        const QString addr = kv.value(QStringLiteral("addr"));
        entry.client = name.isEmpty() ? addr : QStringLiteral("%1 (%2)").arg(addr, name);
        const QString cmd = kv.value(QStringLiteral("cmd"));
        entry.command = cmd.isEmpty() ? QStringLiteral("IDLE") : cmd.toUpper();
        entry.argsPreview = QStringLiteral("id=%1 flags=%2 idle=%3s user=%4")
                                .arg(kv.value(QStringLiteral("id")),
                                     kv.value(QStringLiteral("flags")),
                                     kv.value(QStringLiteral("idle"), QStringLiteral("0")),
                                     kv.value(QStringLiteral("user"), QStringLiteral("default")));
        entry.rawLine = line;
        out.append(std::move(entry));
    }
    return out;
}

RedisMonitorRingBuffer::RedisMonitorRingBuffer(int maxEntries)
    : maxEntries_(qBound(1, maxEntries, kRedisMonitorMaxEntries)) {}

void RedisMonitorRingBuffer::clear() {
    entries_.clear();
}

void RedisMonitorRingBuffer::push(RedisMonitorEntry entry) {
    if (int(entries_.size()) >= maxEntries_)
        entries_.pop_front();
    entries_.push_back(std::move(entry));
}

void RedisMonitorRingBuffer::pushBatch(const QVector<RedisMonitorEntry> &entries) {
    for (const auto &entry : entries)
        push(entry);
}

QVector<RedisMonitorEntry> RedisMonitorRingBuffer::entries(const QString &keywordFilter) const {
    const QString needle = keywordFilter.trimmed();
    QVector<RedisMonitorEntry> out;
    out.reserve(int(entries_.size()));
    for (const auto &entry : entries_) {
        if (!needle.isEmpty()) {
            const bool matched = entry.command.contains(needle, Qt::CaseInsensitive) ||
                                 entry.argsPreview.contains(needle, Qt::CaseInsensitive) ||
                                 entry.client.contains(needle, Qt::CaseInsensitive) ||
                                 entry.db.contains(needle, Qt::CaseInsensitive) ||
                                 entry.rawLine.contains(needle, Qt::CaseInsensitive);
            if (!matched)
                continue;
        }
        out.append(entry);
    }
    return out;
}

} // namespace quesail
