#include "quesail/navigation_display.hpp"

#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>

namespace quesail {

QStringList parseHiddenTablePrefixes(const QString &raw) {
    static const QRegularExpression separator(QStringLiteral("[,;\\r\\n]+"));
    const QStringList parts = raw.split(separator, Qt::SkipEmptyParts);
    QStringList prefixes;
    QSet<QString> seen;
    for (const QString &part : parts) {
        const QString trimmed = part.trimmed();
        if (trimmed.isEmpty())
            continue;
        const QString key = trimmed.toCaseFolded();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        prefixes << trimmed;
    }
    std::sort(prefixes.begin(), prefixes.end(), [](const QString &a, const QString &b) {
        return a.size() > b.size();
    });
    return prefixes;
}

QString formatTableDisplayName(const QString &tableName, const QStringList &hiddenPrefixes) {
    for (const QString &prefix : hiddenPrefixes) {
        if (prefix.isEmpty() || tableName.size() <= prefix.size())
            continue;
        if (tableName.startsWith(prefix, Qt::CaseInsensitive))
            return tableName.mid(prefix.size());
    }
    return tableName;
}

QString formatCompactRowCount(qint64 count) {
    if (count < 0)
        return {};
    if (count < 1000)
        return QString::number(count);
    auto formatScaled = [](double value, char suffix) {
        const QString num = value >= 10.0
            ? QString::number(qRound64(value))
            : QString::number(value, 'f', 1);
        return num + QLatin1Char(suffix);
    };
    if (count < 1000000)
        return formatScaled(static_cast<double>(count) / 1000.0, 'K');
    if (count < 1000000000LL)
        return formatScaled(static_cast<double>(count) / 1000000.0, 'M');
    return formatScaled(static_cast<double>(count) / 1000000000.0, 'B');
}

std::optional<qint64> extractTableRowCount(const QVariantMap &tableProperties) {
    static constexpr const char *kKeys[] = {
        "TABLE_ROWS", "ROW_COUNT", "NUM_ROWS", "APPROX_ROWS", "REL_TUPLES"
    };
    for (const char *key : kKeys) {
        const QVariant val = tableProperties.value(QString::fromLatin1(key));
        if (!val.isValid() || val.isNull())
            continue;
        bool ok = false;
        const qint64 n = val.toLongLong(&ok);
        if (ok && n >= 0)
            return n;
    }
    return std::nullopt;
}

QString defaultCloneTableName(const QString &tableName) {
    const QString base = tableName.trimmed();
    return base.isEmpty() ? QStringLiteral("table_copy") : base + QStringLiteral("_copy");
}

namespace {

QVector<QPoint> mergeHighlightPositions(const QVector<int> &positions) {
    QVector<QPoint> ranges;
    if (positions.isEmpty())
        return ranges;
    int start = positions.first();
    int length = 1;
    for (int i = 1; i < positions.size(); ++i) {
        if (positions[i] == start + length) {
            ++length;
        } else {
            ranges.push_back(QPoint(start, length));
            start = positions[i];
            length = 1;
        }
    }
    ranges.push_back(QPoint(start, length));
    return ranges;
}

QVector<QPoint> allLiteralSubstringRanges(const QVector<QChar> &cFold, const QVector<QChar> &qFold) {
    QVector<QPoint> ranges;
    const int n = cFold.size();
    const int m = qFold.size();
    if (m <= 0 || m > n)
        return ranges;
    for (int i = 0; i <= n - m;) {
        bool matched = true;
        for (int j = 0; j < m; ++j) {
            if (cFold[i + j] != qFold[j]) {
                matched = false;
                break;
            }
        }
        if (matched) {
            ranges.push_back(QPoint(i, m));
            i += m;
        } else {
            ++i;
        }
    }
    return ranges;
}

} // namespace

FuzzyMatchResult fuzzyMatchObjectName(const QString &query, const QString &candidate) {
    if (query.isEmpty())
        return {true, 0, {}};
    if (candidate.isEmpty() || query.size() > candidate.size())
        return {};

    const int m = query.size();
    const int n = candidate.size();

    QVector<QChar> qFold(m);
    for (int i = 0; i < m; ++i)
        qFold[i] = query.at(i).toCaseFolded();

    QVector<QChar> cFold(n);
    QVector<bool> wordStart(n, false);
    QVector<int> wordIndices;
    wordIndices.reserve(n);
    for (int i = 0; i < n; ++i) {
        const QChar cur = candidate.at(i);
        cFold[i] = cur.toCaseFolded();
        if (!cur.isLetterOrNumber())
            continue;
        bool isStart = false;
        if (i == 0) {
            isStart = true;
        } else {
            const QChar prev = candidate.at(i - 1);
            if (!prev.isLetterOrNumber()) {
                isStart = true;
            } else if (prev.isLower() && cur.isUpper()) {
                isStart = true;
            } else if (prev.isUpper() && cur.isUpper() && i + 1 < n && candidate.at(i + 1).isLower()) {
                isStart = true;
            } else if ((prev.isLetter() && cur.isDigit()) || (prev.isDigit() && cur.isLetter())) {
                isStart = true;
            }
        }
        if (isStart) {
            wordStart[i] = true;
            wordIndices.push_back(i);
        }
    }

    // Tier 1: Exact match
    if (m == n && qFold == cFold) {
        const int score = 100000 + (candidate == query ? 100 : 0);
        return {true, score, {QPoint(0, n)}};
    }

    // Tier 2: Prefix match
    bool isPrefix = true;
    int prefixCaseHits = 0;
    for (int i = 0; i < m; ++i) {
        if (cFold[i] != qFold[i]) {
            isPrefix = false;
            break;
        }
        if (candidate.at(i) == query.at(i))
            ++prefixCaseHits;
    }
    if (isPrefix) {
        const int score = std::max(70000, 80000 + prefixCaseHits * 2 - std::min(n - m, 5000));
        QVector<QPoint> ranges = allLiteralSubstringRanges(cFold, qFold);
        if (ranges.isEmpty())
            ranges.push_back(QPoint(0, m));
        return {true, score, std::move(ranges)};
    }

    // Tier 3: Word-boundary / '_' / CamelCase acronym match
    constexpr int kNegInf = -100000000;
    const int wordCount = wordIndices.size();
    if (m <= wordCount && m <= 64) {
        QVector<int> dp(m * wordCount, kNegInf);
        QVector<int> prev(m * wordCount, -1);
        for (int k = 0; k < wordCount; ++k) {
            const int idx = wordIndices[k];
            if (cFold[idx] == qFold[0]) {
                dp[k] = (k == 0 ? 500 : -k * 50) + (candidate.at(idx) == query.at(0) ? 5 : 0);
            }
        }
        for (int j = 1; j < m; ++j) {
            for (int k = j; k < wordCount; ++k) {
                const int idx = wordIndices[k];
                if (cFold[idx] != qFold[j])
                    continue;
                int best = kNegInf;
                int bestPrev = -1;
                for (int pk = j - 1; pk < k; ++pk) {
                    const int prevScore = dp[(j - 1) * wordCount + pk];
                    if (prevScore == kNegInf)
                        continue;
                    const int gapWords = k - pk - 1;
                    const int step = gapWords == 0 ? 200 : -std::min(gapWords * 40, 240);
                    const int total = prevScore + step;
                    if (total > best) {
                        best = total;
                        bestPrev = pk;
                    }
                }
                if (best != kNegInf) {
                    dp[j * wordCount + k] = best + (candidate.at(idx) == query.at(j) ? 5 : 0);
                    prev[j * wordCount + k] = bestPrev;
                }
            }
        }
        int bestEndScore = kNegInf;
        int bestK = -1;
        for (int k = m - 1; k < wordCount; ++k) {
            const int s = dp[(m - 1) * wordCount + k];
            if (s > bestEndScore) {
                bestEndScore = s;
                bestK = k;
            }
        }
        if (bestK >= 0) {
            QVector<int> positions(m);
            int curK = bestK;
            for (int j = m - 1; j >= 0; --j) {
                positions[j] = wordIndices[curK];
                curK = prev[j * wordCount + curK];
            }
            const int exactWordBonus = (wordCount == m ? 100 : 0);
            const int score = std::clamp(60000 + bestEndScore + exactWordBonus - std::min(n - m, 1000),
                                         55000, 69999);
            return {true, score, mergeHighlightPositions(positions)};
        }
    }

    // Tier 4: Contiguous substring match
    int bestSubStart = -1;
    int bestSubScore = kNegInf;
    for (int start = 0; start <= n - m; ++start) {
        bool matched = true;
        int caseHits = 0;
        for (int j = 0; j < m; ++j) {
            if (cFold[start + j] != qFold[j]) {
                matched = false;
                break;
            }
            if (candidate.at(start + j) == query.at(j))
                ++caseHits;
        }
        if (!matched)
            continue;
        int s = 0;
        if (wordStart[start])
            s += 5000;
        if (start + m == n || wordStart[start + m] || !candidate.at(start + m).isLetterOrNumber())
            s += 1000;
        s -= std::min(start * 10, 2000);
        s += caseHits * 5;
        if (s > bestSubScore) {
            bestSubScore = s;
            bestSubStart = start;
        }
    }
    if (bestSubStart >= 0) {
        const int score = std::clamp(40000 + bestSubScore - std::min(n - m, 2000), 30000, 49999);
        QVector<QPoint> ranges = allLiteralSubstringRanges(cFold, qFold);
        if (ranges.isEmpty())
            ranges.push_back(QPoint(bestSubStart, m));
        return {true, score, std::move(ranges)};
    }

    // Tier 5: Ordered subsequence match
    int qi = 0;
    QVector<int> greedyPositions;
    greedyPositions.reserve(m);
    for (int ci = 0; ci < n && qi < m; ++ci) {
        if (cFold[ci] == qFold[qi]) {
            greedyPositions.push_back(ci);
            ++qi;
        }
    }
    if (qi < m)
        return {};

    if (m <= 64 && n <= 256) {
        QVector<int> dp(m * n, kNegInf);
        QVector<int> prev(m * n, -1);
        for (int i = 0; i < n; ++i) {
            if (cFold[i] != qFold[0])
                continue;
            int s = 100;
            if (wordStart[i])
                s += 200;
            if (i == 0)
                s += 150;
            if (candidate.at(i) == query.at(0))
                s += 10;
            s -= std::min(i * 10, 200);
            dp[i] = s;
        }
        constexpr int kSatGap = 14; // 14 * 15 > 200
        for (int j = 1; j < m; ++j) {
            int bestSatScore = kNegInf;
            int bestSatIdx = -1;
            for (int i = j; i < n; ++i) {
                const int satIdx = i - kSatGap - 1;
                if (satIdx >= j - 1) {
                    const int satScore = dp[(j - 1) * n + satIdx];
                    if (satScore > bestSatScore) {
                        bestSatScore = satScore;
                        bestSatIdx = satIdx;
                    }
                }
                if (cFold[i] != qFold[j])
                    continue;
                int best = kNegInf;
                int bestPrev = -1;
                if (bestSatIdx >= 0) {
                    best = bestSatScore - 200;
                    bestPrev = bestSatIdx;
                }
                const int windowStart = std::max(j - 1, i - kSatGap);
                for (int p = i - 1; p >= windowStart; --p) {
                    const int prevScore = dp[(j - 1) * n + p];
                    if (prevScore == kNegInf)
                        continue;
                    const int step = (p == i - 1) ? 250 : -std::min((i - p - 1) * 15, 200);
                    const int total = prevScore + step;
                    if (total > best) {
                        best = total;
                        bestPrev = p;
                    }
                }
                if (best != kNegInf) {
                    int bonus = 100;
                    if (wordStart[i])
                        bonus += 200;
                    if (candidate.at(i) == query.at(j))
                        bonus += 10;
                    dp[j * n + i] = best + bonus;
                    prev[j * n + i] = bestPrev;
                }
            }
        }
        int bestEndScore = kNegInf;
        int bestEndIdx = -1;
        for (int i = m - 1; i < n; ++i) {
            const int s = dp[(m - 1) * n + i];
            if (s > bestEndScore) {
                bestEndScore = s;
                bestEndIdx = i;
            }
        }
        if (bestEndIdx >= 0) {
            QVector<int> positions(m);
            int cur = bestEndIdx;
            for (int j = m - 1; j >= 0; --j) {
                positions[j] = cur;
                cur = prev[j * n + cur];
            }
            const int score = std::clamp(10000 + bestEndScore - std::min(n - m, 2000), 1000, 25000);
            return {true, score, mergeHighlightPositions(positions)};
        }
    }

    const int fallbackScore = std::clamp(1000 + m * 10 - std::min(n - m, 500), 500, 9999);
    return {true, fallbackScore, mergeHighlightPositions(greedyPositions)};
}

QString buildQuesailDeepLink(const DeepLinkTarget &target) {
    QUrl url;
    url.setScheme(QStringLiteral("quesail"));
    const QString action = target.action.trimmed().toLower();
    url.setHost(action.isEmpty() ? QStringLiteral("open") : action);

    QUrlQuery query;
    const auto addParam = [&](const QString &key, const QString &val) {
        const QString trimmed = val.trimmed();
        if (!trimmed.isEmpty())
            query.addQueryItem(key, trimmed);
    };
    addParam(QStringLiteral("connection"), target.connection);
    addParam(QStringLiteral("database"), target.database);
    addParam(QStringLiteral("schema"), target.schema);
    addParam(QStringLiteral("table"), target.table);
    addParam(QStringLiteral("filter"), target.filter);
    addParam(QStringLiteral("pk"), target.primaryKey);
    if (!query.isEmpty())
        url.setQuery(query);
    return url.toString(QUrl::FullyEncoded);
}

std::optional<DeepLinkTarget> parseQuesailDeepLink(const QString &uri, QString *error) {
    if (error)
        error->clear();
    const QString trimmed = uri.trimmed();
    if (trimmed.isEmpty()) {
        if (error)
            *error = QStringLiteral("深链 URI 不能为空");
        return std::nullopt;
    }

    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.scheme().compare(QLatin1String("quesail"), Qt::CaseInsensitive) != 0) {
        if (error)
            *error = QStringLiteral("仅支持 quesail:// 协议深链");
        return std::nullopt;
    }

    if (!url.userName().isEmpty() || !url.password().isEmpty()) {
        if (error)
            *error = QStringLiteral("深链 URL 禁止包含密码或凭据");
        return std::nullopt;
    }

    const QUrlQuery query(url);
    for (const auto &pair : query.queryItems(QUrl::FullyDecoded)) {
        const QString k = pair.first.trimmed().toLower();
        if (k == QLatin1String("password") || k == QLatin1String("passwd") ||
            k == QLatin1String("pwd") || k == QLatin1String("secret") ||
            k == QLatin1String("token")) {
            if (error)
                *error = QStringLiteral("深链 URL 禁止包含密码或凭据");
            return std::nullopt;
        }
    }

    DeepLinkTarget out;
    QString action = url.host().trimmed().toLower();
    if (action.isEmpty())
        action = url.path().trimmed().remove(QLatin1Char('/')).toLower();
    out.action = action.isEmpty() ? QStringLiteral("open") : action;
    out.connection = query.queryItemValue(QStringLiteral("connection"), QUrl::FullyDecoded).trimmed();
    out.database = query.queryItemValue(QStringLiteral("database"), QUrl::FullyDecoded).trimmed();
    out.schema = query.queryItemValue(QStringLiteral("schema"), QUrl::FullyDecoded).trimmed();
    out.table = query.queryItemValue(QStringLiteral("table"), QUrl::FullyDecoded).trimmed();
    out.filter = query.queryItemValue(QStringLiteral("filter"), QUrl::FullyDecoded).trimmed();
    out.primaryKey = query.queryItemValue(QStringLiteral("pk"), QUrl::FullyDecoded).trimmed();

    if (out.connection.isEmpty()) {
        if (error)
            *error = QStringLiteral("深链缺少必需的 connection 参数");
        return std::nullopt;
    }
    return out;
}

QString resolveRestoredTabConnectionId(const QString &savedProfileId,
                                       const QString &savedProfileName,
                                       const QVector<ConnectionProfile> &availableProfiles) {
    const QString targetId = savedProfileId.trimmed();
    if (!targetId.isEmpty()) {
        for (const ConnectionProfile &p : availableProfiles) {
            if (p.id == targetId)
                return p.id;
        }
    }
    const QString targetName = savedProfileName.trimmed();
    if (!targetName.isEmpty()) {
        for (const ConnectionProfile &p : availableProfiles) {
            if (p.name.trimmed().compare(targetName, Qt::CaseInsensitive) == 0)
                return p.id;
        }
    }
    return {};
}

PartitionGroupResult groupPartitionedTables(const QStringList &tableNames,
                                            const QHash<QString, QString> &explicitParentByTable) {
    PartitionGroupResult res;
    QHash<QString, QString> canonicalByFolded;
    canonicalByFolded.reserve(tableNames.size());
    for (const QString &t : tableNames) {
        const QString trimmed = t.trimmed();
        if (!trimmed.isEmpty() && !canonicalByFolded.contains(trimmed.toCaseFolded()))
            canonicalByFolded.insert(trimmed.toCaseFolded(), trimmed);
    }

    QHash<QString, QString> explicitFolded;
    for (auto it = explicitParentByTable.cbegin(); it != explicitParentByTable.cend(); ++it) {
        explicitFolded.insert(it.key().trimmed().toCaseFolded(), it.value().trimmed());
    }

    static const QRegularExpression suffixRe(
        QStringLiteral("^(.+?)(?:_p\\d{4}(?:_?\\d{2}){0,2}|_p\\d+|_\\d{4}_\\d{2}(?:_\\d{2})?|_\\d{6,8}|_part_?\\d+|_default)$"),
        QRegularExpression::CaseInsensitiveOption);

    for (const QString &rawTable : tableNames) {
        const QString t = rawTable.trimmed();
        if (t.isEmpty())
            continue;
        const QString tFold = t.toCaseFolded();

        QString parentCanonical;
        if (explicitFolded.contains(tFold)) {
            const QString candidate = explicitFolded.value(tFold);
            const QString cFold = candidate.toCaseFolded();
            if (cFold != tFold && canonicalByFolded.contains(cFold))
                parentCanonical = canonicalByFolded.value(cFold);
        }
        if (parentCanonical.isEmpty()) {
            const auto match = suffixRe.match(t);
            if (match.hasMatch()) {
                const QString baseFold = match.captured(1).toCaseFolded();
                if (baseFold != tFold && canonicalByFolded.contains(baseFold))
                    parentCanonical = canonicalByFolded.value(baseFold);
            }
        }

        if (!parentCanonical.isEmpty()) {
            res.partitionsByParent[parentCanonical].append(t);
        } else {
            res.topLevelTables.append(t);
        }
    }
    return res;
}

NavigatorAutoExpandDecision evaluateNavigatorFilterAutoExpand(const QString &filterQuery,
                                                              int matchedNodeCount,
                                                              int maxAutoExpandNodes) {
    if (filterQuery.trimmed().isEmpty() || matchedNodeCount <= 0)
        return {false, 0};
    const int cap = qBound(10, maxAutoExpandNodes, 2000);
    return {matchedNodeCount <= cap, qMin(matchedNodeCount, cap)};
}

} // namespace quesail
