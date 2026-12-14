#include "quesail/navigation_display.hpp"
#include "quesail/i18n.hpp"

#include <QJsonObject>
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

QString buildPostgresTablesCatalogSql(const QString &schema,
                                      const PostgresTableListOptions &options) {
    const QString trimmedSchema = schema.trimmed();
    if (trimmedSchema.isEmpty())
        return {};

    auto escapeSqlLit = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return s;
    };
    auto escapeLike = [&](QString s) {
        s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        s.replace(QLatin1Char('%'), QStringLiteral("\\%"));
        s.replace(QLatin1Char('_'), QStringLiteral("\\_"));
        return escapeSqlLit(std::move(s));
    };

    QStringList clauses;
    clauses << QStringLiteral("n.nspname = '%1'").arg(escapeSqlLit(trimmedSchema));
    clauses << (options.includeForeignTables
                    ? QStringLiteral("c.relkind IN ('r', 'p', 'f')")
                    : QStringLiteral("c.relkind IN ('r', 'p')"));
    if (options.excludeChildPartitions)
        clauses << QStringLiteral("NOT c.relispartition");
    const QString filter = options.nameFilter.trimmed();
    if (!filter.isEmpty())
        clauses << QStringLiteral("c.relname ILIKE '%%1%' ESCAPE '\\'").arg(escapeLike(filter));

    const int cap = qBound(1, options.maxTables, 50000);
    return QStringLiteral(
               "SELECT c.relname, c.relkind::text\n"
               "FROM pg_catalog.pg_class c\n"
               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace\n"
               "WHERE %1\n"
               "ORDER BY c.relname\n"
               "LIMIT %2;")
        .arg(clauses.join(QStringLiteral("\n  AND ")))
        .arg(cap);
}

BatchSchemaRefreshPlan planBatchTableStructureRefresh(const QStringList &tableNames,
                                                      int batchSize,
                                                      int maxTables) {
    BatchSchemaRefreshPlan plan;
    plan.batchSize = qBound(1, batchSize, 200);
    const int cap = qBound(1, maxTables, 10000);

    QSet<QString> seenLower;
    for (const QString &raw : tableNames) {
        const QString name = raw.trimmed();
        if (name.isEmpty())
            continue;
        const QString lower = name.toLower();
        if (seenLower.contains(lower))
            continue;
        seenLower.insert(lower);
        if (plan.normalizedTables.size() >= cap) {
            plan.truncated = true;
            break;
        }
        plan.normalizedTables.append(name);
    }

    if (!plan.normalizedTables.isEmpty())
        plan.batchCount = (plan.normalizedTables.size() + plan.batchSize - 1) / plan.batchSize;
    return plan;
}

QString formatNavigatorColumnLabel(const QString &columnName,
                                   const QString &dataType,
                                   bool nullable,
                                   const QString &comment,
                                   const NavigatorColumnLabelOptions &options) {
    const QString name = columnName.trimmed();
    QStringList modifiers;
    if (options.showType) {
        const QString t = dataType.trimmed();
        if (!t.isEmpty())
            modifiers << t;
    }
    if (options.showNullability)
        modifiers << (nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
    if (options.showComment) {
        const QString c = comment.trimmed();
        if (!c.isEmpty())
            modifiers << c;
    }
    if (modifiers.isEmpty())
        return name;
    return QStringLiteral("%1 (%2)").arg(name, modifiers.join(QStringLiteral(", ")));
}

QStringList sortNavigatorEntries(const QStringList &names,
                                 bool isColumnOrParameterList,
                                 const NavigatorSortPolicy &policy) {
    const bool shouldSort = isColumnOrParameterList
        ? policy.sortColumnsAlphabetically
        : policy.sortObjectsAlphabetically;
    if (!shouldSort || names.size() <= 1)
        return names;

    QStringList sorted = names;
    const bool ci = policy.caseInsensitive;
    std::stable_sort(sorted.begin(), sorted.end(), [ci](const QString &a, const QString &b) {
        if (ci) {
            const int cmp = QString::compare(a, b, Qt::CaseInsensitive);
            if (cmp != 0)
                return cmp < 0;
        }
        return QString::compare(a, b, Qt::CaseSensitive) < 0;
    });
    return sorted;
}

namespace {
bool keyBelongsToConnection(const QString &nodeKey, const QString &connId) {
    if (connId.isEmpty() || nodeKey.isEmpty())
        return false;
    return nodeKey == connId ||
           nodeKey.startsWith(connId + QLatin1Char('/')) ||
           nodeKey.startsWith(connId + QLatin1Char('|'));
}
} // namespace

NavigatorSubtreeState captureNavigatorSubtreeState(const QString &connectionId,
                                                   const QStringList &allExpandedKeys,
                                                   const QString &currentSelectedKey) {
    NavigatorSubtreeState state;
    const QString conn = connectionId.trimmed();
    state.connectionId = conn;
    if (conn.isEmpty())
        return state;

    QSet<QString> seen;
    for (const QString &raw : allExpandedKeys) {
        const QString k = raw.trimmed();
        if (k == conn || !keyBelongsToConnection(k, conn) || seen.contains(k))
            continue;
        seen.insert(k);
        state.expandedNodeKeys.append(k);
    }

    const QString sel = currentSelectedKey.trimmed();
    if (keyBelongsToConnection(sel, conn))
        state.activeNodeKey = sel;
    return state;
}

QStringList mergeRestoredSubtreeExpandedKeys(const QStringList &currentExpandedKeys,
                                             const NavigatorSubtreeState &savedState,
                                             int maxExpandedKeys) {
    const int cap = qBound(10, maxExpandedKeys, 10000);
    QSet<QString> seen;
    QStringList merged;

    auto addKey = [&](const QString &raw) {
        const QString k = raw.trimmed();
        if (k.isEmpty() || seen.contains(k) || merged.size() >= cap)
            return;
        seen.insert(k);
        merged.append(k);
    };

    for (const QString &k : currentExpandedKeys)
        addKey(k);
    addKey(savedState.connectionId);
    for (const QString &k : savedState.expandedNodeKeys)
        addKey(k);
    return merged;
}

bool togglePinnedCatalogObject(QVector<PinnedCatalogObject> &pins,
                               const PinnedCatalogObject &item,
                               int maxPins) {
    auto sameIdentity = [&](const PinnedCatalogObject &a, const PinnedCatalogObject &b) {
        return a.connectionId.trimmed() == b.connectionId.trimmed() &&
               a.database.trimmed().compare(b.database.trimmed(), Qt::CaseInsensitive) == 0 &&
               a.schema.trimmed().compare(b.schema.trimmed(), Qt::CaseInsensitive) == 0 &&
               a.objectName.trimmed().compare(b.objectName.trimmed(), Qt::CaseInsensitive) == 0 &&
               a.objectKind.trimmed().compare(b.objectKind.trimmed(), Qt::CaseInsensitive) == 0;
    };
    for (int i = 0; i < pins.size(); ++i) {
        if (sameIdentity(pins.at(i), item)) {
            pins.removeAt(i);
            return false;
        }
    }
    const int cap = qBound(1, maxPins, 1000);
    if (pins.size() >= cap)
        pins.removeFirst();
    pins.append(item);
    return true;
}

QJsonArray serializePinnedCatalogObjects(const QVector<PinnedCatalogObject> &pins) {
    QJsonArray arr;
    for (const auto &p : pins) {
        if (p.objectName.trimmed().isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("connectionId"), p.connectionId.trimmed());
        obj.insert(QStringLiteral("database"), p.database.trimmed());
        obj.insert(QStringLiteral("schema"), p.schema.trimmed());
        obj.insert(QStringLiteral("objectName"), p.objectName.trimmed());
        obj.insert(QStringLiteral("objectKind"), p.objectKind.trimmed());
        obj.insert(QStringLiteral("label"), p.label.trimmed());
        arr.append(obj);
    }
    return arr;
}

QVector<PinnedCatalogObject> parsePinnedCatalogObjects(const QJsonArray &array) {
    QVector<PinnedCatalogObject> out;
    out.reserve(array.size());
    for (const QJsonValue &v : array) {
        if (!v.isObject())
            continue;
        const QJsonObject obj = v.toObject();
        PinnedCatalogObject p;
        p.connectionId = obj.value(QStringLiteral("connectionId")).toString().trimmed();
        p.database = obj.value(QStringLiteral("database")).toString().trimmed();
        p.schema = obj.value(QStringLiteral("schema")).toString().trimmed();
        p.objectName = obj.value(QStringLiteral("objectName")).toString().trimmed();
        p.objectKind = obj.value(QStringLiteral("objectKind")).toString().trimmed();
        p.label = obj.value(QStringLiteral("label")).toString().trimmed();
        if (!p.objectName.isEmpty())
            out.append(std::move(p));
    }
    return out;
}

QVector<ConnectionProfile> filterQuerySelectorProfiles(const QVector<ConnectionProfile> &allProfiles,
                                                       const QSet<QString> &connectedProfileIds,
                                                       bool connectedOnly,
                                                       const QString &alwaysKeepProfileId) {
    if (!connectedOnly)
        return allProfiles;
    const QString keepId = alwaysKeepProfileId.trimmed();
    QVector<ConnectionProfile> out;
    for (const auto &p : allProfiles) {
        if (connectedProfileIds.contains(p.id) || (!keepId.isEmpty() && p.id == keepId))
            out.append(p);
    }
    return out;
}

QString buildPostgresSchemasCatalogSql(const PostgresSchemaListOptions &options) {
    QStringList predicates;
    if (options.currentSchemaOnly) {
        predicates << QStringLiteral("n.nspname = pg_catalog.current_schema()");
    } else if (options.excludeSystemSchemas) {
        predicates << QStringLiteral("n.nspname NOT IN ('pg_catalog', 'information_schema')")
                   << QStringLiteral("n.nspname NOT LIKE 'pg_toast%'")
                   << QStringLiteral("n.nspname NOT LIKE 'pg_temp_%'");
    }
    if (options.filterByUsagePrivilege)
        predicates << QStringLiteral("pg_catalog.has_schema_privilege(current_user, n.oid, 'USAGE')");

    const QString filter = options.nameFilter.trimmed();
    if (!filter.isEmpty()) {
        QString esc = filter;
        esc.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        esc.replace(QLatin1Char('%'), QStringLiteral("\\%"));
        esc.replace(QLatin1Char('_'), QStringLiteral("\\_"));
        esc.replace(QLatin1Char('\''), QStringLiteral("''"));
        predicates << QStringLiteral("n.nspname ILIKE '%%1%' ESCAPE '\\'").arg(esc);
    }

    const QString whereSql = predicates.isEmpty()
        ? QString()
        : (QStringLiteral("\nWHERE ") + predicates.join(QStringLiteral("\n  AND ")));
    const int limit = qBound(1, options.limit, 10000);
    const int offset = qMax(0, options.offset);

    return QStringLiteral(
               "SELECT n.nspname\n"
               "FROM pg_catalog.pg_namespace n%1\n"
               "ORDER BY n.nspname\n"
               "LIMIT %2 OFFSET %3;")
        .arg(whereSql)
        .arg(limit)
        .arg(offset);
}

bool shouldFetchChildrenOnNodeExpand(bool hasCachedChildren,
                                     bool autoRefreshOnExpand,
                                     bool forceManualRefresh) {
    return forceManualRefresh || !hasCachedChildren || autoRefreshOnExpand;
}

QVector<TableOverviewItem> filterAndSortTableOverview(
    const QVector<TableOverviewItem> &tables,
    const QString &nameOrCommentQuery,
    TableOverviewSortField sortField,
    bool ascending) {
    const QString query = nameOrCommentQuery.trimmed();
    QVector<TableOverviewItem> out;
    out.reserve(tables.size());
    for (const auto &t : tables) {
        if (query.isEmpty() ||
            t.name.contains(query, Qt::CaseInsensitive) ||
            t.comment.contains(query, Qt::CaseInsensitive) ||
            t.schema.contains(query, Qt::CaseInsensitive)) {
            out.append(t);
        }
    }

    auto nameCmp = [](const TableOverviewItem &a, const TableOverviewItem &b) {
        const int c = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        if (c != 0)
            return c;
        return QString::compare(a.schema, b.schema, Qt::CaseInsensitive);
    };

    std::stable_sort(out.begin(), out.end(), [&](const TableOverviewItem &a, const TableOverviewItem &b) {
        int cmp = 0;
        switch (sortField) {
        case TableOverviewSortField::Name:
            cmp = nameCmp(a, b);
            break;
        case TableOverviewSortField::RowCount:
            if (a.rowCount != b.rowCount)
                cmp = (a.rowCount < b.rowCount) ? -1 : 1;
            else
                cmp = nameCmp(a, b);
            break;
        case TableOverviewSortField::TotalBytes:
            if (a.totalBytes != b.totalBytes)
                cmp = (a.totalBytes < b.totalBytes) ? -1 : 1;
            else
                cmp = nameCmp(a, b);
            break;
        }
        return ascending ? (cmp < 0) : (cmp > 0);
    });
    return out;
}

NavigatorFilterEmptyState evaluateNavigatorEmptyFilterState(
    const QString &activeFilterText,
    int totalUnfilteredCount,
    int visibleFilteredCount) {
    NavigatorFilterEmptyState state;
    const QString trimmed = activeFilterText.trimmed();
    state.hasActiveFilter = !trimmed.isEmpty();
    state.totalUnfilteredCount = qMax(0, totalUnfilteredCount);
    state.visibleFilteredCount = qMax(0, visibleFilteredCount);
    state.shouldOfferClearFilter =
        state.hasActiveFilter && state.totalUnfilteredCount > 0 && state.visibleFilteredCount == 0;
    if (state.shouldOfferClearFilter) {
        state.hintMessage = quesail::trText(QStringLiteral("当前筛选关键字“%1”未匹配对象（共 %2 项），可清除筛选恢复显示"))
                                .arg(trimmed)
                                .arg(state.totalUnfilteredCount);
    }
    return state;
}

RefreshedSchemaSelection mergeRefreshedSchemaDropdown(
    const QStringList &discoveredSchemas,
    const QString &previousSelectedSchema,
    const QString &defaultFallbackSchema) {
    RefreshedSchemaSelection res;
    QSet<QString> seen;
    for (const QString &raw : discoveredSchemas) {
        const QString s = raw.trimmed();
        if (s.isEmpty() || seen.contains(s))
            continue;
        seen.insert(s);
        res.sortedSchemas.append(s);
    }
    std::sort(res.sortedSchemas.begin(), res.sortedSchemas.end(), [](const QString &a, const QString &b) {
        const int cmp = QString::compare(a, b, Qt::CaseInsensitive);
        return cmp != 0 ? (cmp < 0) : (a < b);
    });

    if (res.sortedSchemas.isEmpty())
        return res;

    const QString prev = previousSelectedSchema.trimmed();
    if (!prev.isEmpty()) {
        if (res.sortedSchemas.contains(prev)) {
            res.selectedSchema = prev;
            return res;
        }
        for (const QString &cand : res.sortedSchemas) {
            if (QString::compare(cand, prev, Qt::CaseInsensitive) == 0) {
                res.selectedSchema = cand;
                return res;
            }
        }
        res.previousSelectionLost = true;
    }

    const QString fallback = defaultFallbackSchema.trimmed();
    if (!fallback.isEmpty()) {
        if (res.sortedSchemas.contains(fallback)) {
            res.selectedSchema = fallback;
            return res;
        }
        for (const QString &cand : res.sortedSchemas) {
            if (QString::compare(cand, fallback, Qt::CaseInsensitive) == 0) {
                res.selectedSchema = cand;
                return res;
            }
        }
    }

    res.selectedSchema = res.sortedSchemas.first();
    return res;
}

ConnectionGroupVisualBadge normalizeConnectionGroupVisualBadge(
    const QString &rawColorHex,
    const QString &rawIconKey) {
    ConnectionGroupVisualBadge badge;
    const QString hex = rawColorHex.trimmed();
    static const QRegularExpression kHex3Re(QStringLiteral("^#([0-9A-Fa-f]{3})$"));
    static const QRegularExpression kHex6Re(QStringLiteral("^#([0-9A-Fa-f]{6})$"));
    const auto m6 = kHex6Re.match(hex);
    if (m6.hasMatch()) {
        badge.normalizedColorHex = QLatin1Char('#') + m6.captured(1).toUpper();
        badge.valid = true;
    } else {
        const auto m3 = kHex3Re.match(hex);
        if (m3.hasMatch()) {
            const QString s = m3.captured(1).toUpper();
            badge.normalizedColorHex = QStringLiteral("#%1%1%2%2%3%3").arg(s.at(0)).arg(s.at(1)).arg(s.at(2));
            badge.valid = true;
        }
    }

    const QString rawKey = rawIconKey.trimmed().toLower();
    static const QRegularExpression kIconRe(QStringLiteral("^[a-z0-9_-]{1,32}$"));
    badge.iconKey = kIconRe.match(rawKey).hasMatch() ? rawKey : QStringLiteral("folder");
    return badge;
}

QStringList filterTablesPreservingAlphabeticalOrder(const QStringList &tables,
                                                     const QString &searchQuery,
                                                     bool caseInsensitive) {
    const QString needle = searchQuery.trimmed();
    const Qt::CaseSensitivity cs = caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive;
    QStringList out;
    out.reserve(tables.size());
    for (const QString &t : tables) {
        if (needle.isEmpty() || t.contains(needle, cs))
            out.append(t);
    }
    std::sort(out.begin(), out.end(), [cs](const QString &a, const QString &b) {
        const int cmp = QString::compare(a, b, cs);
        return cmp != 0 ? (cmp < 0) : (a < b);
    });
    return out;
}

bool shouldThrottleSchemaDiscoveryRefresh(qint64 lastRefreshEpochMs,
                                          qint64 nowEpochMs,
                                          int minIntervalSeconds,
                                          bool forceManualRefresh) {
    if (forceManualRefresh || lastRefreshEpochMs <= 0 || nowEpochMs < lastRefreshEpochMs)
        return false;
    const qint64 minWindowMs = qint64(qBound(1, minIntervalSeconds, 3600)) * 1000;
    return (nowEpochMs - lastRefreshEpochMs) < minWindowMs;
}

CatalogPagingPlan computeLargeCatalogPagingPlan(int totalTableCount,
                                                int currentPage,
                                                int requestedPageSize,
                                                int lazyThreshold) {
    CatalogPagingPlan plan;
    const int boundedTotal = qMax(0, totalTableCount);
    plan.pageSize = qBound(50, requestedPageSize, 2000);
    plan.totalPages = (boundedTotal == 0) ? 0 : ((boundedTotal + plan.pageSize - 1) / plan.pageSize);
    const int maxPageIdx = qMax(0, plan.totalPages - 1);
    const int boundedPage = qBound(0, currentPage, maxPageIdx);
    plan.offset = boundedPage * plan.pageSize;
    plan.lazyDetailsRecommended = boundedTotal >= qMax(100, lazyThreshold);
    return plan;
}

QSet<QString> intersectExpandedTreeKeysOnRefresh(const QSet<QString> &previouslyExpandedKeys,
                                                   const QSet<QString> &currentNodeKeys) {
    QSet<QString> kept;
    for (const QString &key : previouslyExpandedKeys) {
        if (currentNodeKeys.contains(key))
            kept.insert(key);
    }
    return kept;
}

QStringList fuzzyRankTableFilterMatches(const QStringList &tables,
                                        const QString &query,
                                        int maxResults) {
    if (maxResults <= 0)
        return {};
    const QString q = query.trimmed();
    const int cap = qMin(maxResults, 5000);
    if (q.isEmpty())
        return tables.mid(0, cap);

    struct Ranked {
        QString name;
        int score = 0;
    };
    QVector<Ranked> ranked;
    const QString qLower = q.toLower();

    for (const QString &tbl : tables) {
        int score = 0;
        if (QString::compare(tbl, q, Qt::CaseInsensitive) == 0) {
            score = 1000;
        } else if (tbl.startsWith(q, Qt::CaseInsensitive)) {
            score = 750;
        } else {
            const int idx = tbl.indexOf(q, 0, Qt::CaseInsensitive);
            if (idx > 0) {
                const QChar prev = tbl.at(idx - 1);
                score = (prev == QLatin1Char('_') || prev == QLatin1Char('.')) ? 550 : 350;
            } else {
                const QString tLower = tbl.toLower();
                int qi = 0;
                int gaps = 0;
                int lastPos = -1;
                for (int ti = 0; ti < tLower.size() && qi < qLower.size(); ++ti) {
                    if (tLower.at(ti) == qLower.at(qi)) {
                        if (lastPos >= 0)
                            gaps += (ti - lastPos - 1);
                        lastPos = ti;
                        ++qi;
                    }
                }
                if (qi == qLower.size())
                    score = qMax(10, 150 - gaps * 2);
            }
        }
        if (score > 0)
            ranked.append({tbl, score});
    }

    std::sort(ranked.begin(), ranked.end(), [](const Ranked &a, const Ranked &b) {
        if (a.score != b.score)
            return a.score > b.score;
        const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
        return cmp != 0 ? (cmp < 0) : (a.name < b.name);
    });

    QStringList out;
    out.reserve(qMin(ranked.size(), cap));
    for (int i = 0; i < ranked.size() && i < cap; ++i)
        out.append(ranked.at(i).name);
    return out;
}

QString preserveExactQuotedObjectName(const QString &rawName, bool stripOuterQuotesOnly) {
    if (!stripOuterQuotesOnly || rawName.size() < 2)
        return rawName;
    const QChar first = rawName.front();
    const QChar last = rawName.back();
    if (first == QLatin1Char('"') && last == QLatin1Char('"')) {
        QString inner = rawName.mid(1, rawName.size() - 2);
        inner.replace(QStringLiteral("\"\""), QStringLiteral("\""));
        return inner;
    }
    if (first == QLatin1Char('`') && last == QLatin1Char('`')) {
        QString inner = rawName.mid(1, rawName.size() - 2);
        inner.replace(QStringLiteral("``"), QStringLiteral("`"));
        return inner;
    }
    if (first == QLatin1Char('[') && last == QLatin1Char(']')) {
        QString inner = rawName.mid(1, rawName.size() - 2);
        inner.replace(QStringLiteral("]]"), QStringLiteral("]"));
        return inner;
    }
    return rawName;
}

bool isIrisSystemSchemaOrTable(const QString &schemaName) {
    const QString s = schemaName.trimmed();
    if (s.isEmpty())
        return false;
    return s.startsWith(QLatin1Char('%')) ||
           QString::compare(s, QLatin1String("INFORMATION_SCHEMA"), Qt::CaseInsensitive) == 0 ||
           s.startsWith(QLatin1String("Ens_"), Qt::CaseInsensitive) ||
           s.startsWith(QLatin1String("Ens."), Qt::CaseInsensitive);
}

QStringList sortTablesWithPinnedFirst(const QStringList &tables,
                                      const QSet<QString> &pinnedTables,
                                      bool caseInsensitive) {
    QStringList pinned;
    QStringList unpinned;
    pinned.reserve(pinnedTables.size());
    unpinned.reserve(tables.size());
    for (const QString &t : tables) {
        if (pinnedTables.contains(t))
            pinned.append(t);
        else
            unpinned.append(t);
    }

    const Qt::CaseSensitivity cs = caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive;
    auto cmpFn = [cs](const QString &a, const QString &b) {
        const int c = QString::compare(a, b, cs);
        return c != 0 ? (c < 0) : (a < b);
    };
    std::sort(pinned.begin(), pinned.end(), cmpFn);
    std::sort(unpinned.begin(), unpinned.end(), cmpFn);

    QStringList out;
    out.reserve(pinned.size() + unpinned.size());
    out << pinned << unpinned;
    return out;
}

QStringList upsertSavedSearchPattern(const QStringList &existingPatterns,
                                     const QString &newPattern,
                                     int maxPatterns) {
    const QString pat = newPattern.trimmed();
    const int cap = qBound(1, maxPatterns, 200);
    QStringList out;
    out.reserve(cap);
    if (!pat.isEmpty())
        out.append(pat);

    for (const QString &item : existingPatterns) {
        if (out.size() >= cap)
            break;
        const QString t = item.trimmed();
        if (t.isEmpty() || t == pat || out.contains(t))
            continue;
        out.append(t);
    }
    return out;
}

QStringList reorderConnectionIds(const QStringList &currentOrder,
                                 const QString &movedId,
                                 int targetIndex) {
    QStringList out = currentOrder;
    const int fromIdx = out.indexOf(movedId);
    if (fromIdx < 0)
        return out;
    const int boundedTarget = qBound(0, targetIndex, out.size() - 1);
    if (fromIdx == boundedTarget)
        return out;
    const QString item = out.takeAt(fromIdx);
    out.insert(boundedTarget, item);
    return out;
}

QVector<ConnectionSidebarEntry> groupAndSortConnections(
    const QVector<ConnectionSidebarEntry> &entries,
    ConnectionGroupSortMode sortMode) {
    QVector<ConnectionSidebarEntry> out = entries;
    std::stable_sort(out.begin(), out.end(),
                     [sortMode](const ConnectionSidebarEntry &a, const ConnectionSidebarEntry &b) {
                         const QString ga = a.group.trimmed();
                         const QString gb = b.group.trimmed();
                         if (ga.isEmpty() != gb.isEmpty())
                             return !ga.isEmpty(); // Named groups before ungrouped
                         const int groupCmp = QString::compare(ga, gb, Qt::CaseInsensitive);
                         if (groupCmp != 0)
                             return groupCmp < 0;

                         if (sortMode == ConnectionGroupSortMode::CustomOrder) {
                             if (a.customOrder != b.customOrder) {
                                 if (a.customOrder < 0) return false;
                                 if (b.customOrder < 0) return true;
                                 return a.customOrder < b.customOrder;
                             }
                         }
                         const int nameCmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
                         return (sortMode == ConnectionGroupSortMode::NameDesc) ? (nameCmp > 0)
                                                                                : (nameCmp < 0);
                     });
    return out;
}

QVector<ConnectionSidebarEntry> rankConnectionsForQuickSwitch(
    const QVector<ConnectionSidebarEntry> &entries,
    const QString &query,
    const QStringList &recentIds,
    int maxResults) {
    const QString q = query.trimmed().toLower();
    const int cap = qBound(1, maxResults, 200);

    QHash<QString, int> recentBoost;
    for (int i = 0; i < recentIds.size(); ++i) {
        if (!recentBoost.contains(recentIds.at(i)))
            recentBoost.insert(recentIds.at(i), (recentIds.size() - i) * 5);
    }

    struct Scored {
        ConnectionSidebarEntry entry;
        int score = 0;
        int originalIndex = 0;
    };
    QVector<Scored> matches;
    matches.reserve(entries.size());

    for (int idx = 0; idx < entries.size(); ++idx) {
        const ConnectionSidebarEntry &e = entries.at(idx);
        int score = recentBoost.value(e.id, 0);
        if (!q.isEmpty()) {
            const QString nameL = e.name.toLower();
            const QString groupL = e.group.toLower();
            const QString hostL = e.host.toLower();
            const QString kindL = e.kindLabel.toLower();
            if (nameL == q) {
                score += 1000;
            } else if (nameL.startsWith(q)) {
                score += 600;
            } else if (nameL.contains(q)) {
                score += 350;
            } else if (groupL.contains(q) || hostL.contains(q) || kindL.contains(q)) {
                score += 200;
            } else {
                // Subsequence match on connection name
                int qi = 0;
                for (int ni = 0; ni < nameL.size() && qi < q.size(); ++ni) {
                    if (nameL.at(ni) == q.at(qi))
                        ++qi;
                }
                if (qi < q.size())
                    continue;
                score += 100;
            }
        }
        matches.append({e, score, idx});
    }

    std::stable_sort(matches.begin(), matches.end(), [](const Scored &a, const Scored &b) {
        if (a.score != b.score)
            return a.score > b.score;
        const int cmp = QString::compare(a.entry.name, b.entry.name, Qt::CaseInsensitive);
        return cmp != 0 ? (cmp < 0) : (a.originalIndex < b.originalIndex);
    });

    QVector<ConnectionSidebarEntry> out;
    const int take = qMin(cap, matches.size());
    out.reserve(take);
    for (int i = 0; i < take; ++i)
        out.append(matches.at(i).entry);
    return out;
}

QStringList filterAndSortTableNames(const QStringList &tables,
                                    const QString &filterQuery,
                                    bool ascending) {
    const QString q = filterQuery.trimmed();
    QStringList filtered;
    filtered.reserve(tables.size());
    for (const QString &t : tables) {
        if (q.isEmpty() || t.contains(q, Qt::CaseInsensitive))
            filtered.append(t);
    }

    std::sort(filtered.begin(), filtered.end(), [ascending](const QString &a, const QString &b) {
        int cmp = QString::compare(a, b, Qt::CaseInsensitive);
        if (cmp == 0)
            cmp = QString::compare(a, b, Qt::CaseSensitive);
        return ascending ? (cmp < 0) : (cmp > 0);
    });
    return filtered;
}

QStringList populateFilterColumnCandidates(const QStringList &gridColumns,
                                         const QStringList &schemaMetadataColumns) {
    const QStringList &source = !gridColumns.isEmpty() ? gridColumns : schemaMetadataColumns;
    QStringList out;
    out.reserve(source.size());
    QSet<QString> seen;
    for (const QString &raw : source) {
        const QString col = raw.trimmed();
        if (!col.isEmpty() && !seen.contains(col)) {
            seen.insert(col);
            out.append(col);
        }
    }
    return out;
}

QString formatNavigatorIdentifierLabel(const QString &identifier,
                                       DatabaseKind kind,
                                       bool showQuotesWhenNeeded) {
    const QString id = identifier.trimmed();
    if (!showQuotesWhenNeeded || id.isEmpty())
        return id;

    const bool hasWhitespaceOrSpecial = std::any_of(id.cbegin(), id.cend(), [](QChar ch) {
        return !ch.isLetterOrNumber() && ch != QLatin1Char('_');
    });
    const bool startsWithDigit = id.at(0).isDigit();
    const bool hasUppercase = std::any_of(id.cbegin(), id.cend(), [](QChar ch) {
        return ch.isLetter() && ch.isUpper();
    });
    const bool foldsLowerByDefault =
        (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Redshift ||
         kind == DatabaseKind::CockroachDb || kind == DatabaseKind::YugabyteDb ||
         kind == DatabaseKind::TimescaleDb || kind == DatabaseKind::Kingbase ||
         kind == DatabaseKind::OpenGauss || kind == DatabaseKind::GaussDb ||
         kind == DatabaseKind::PolarDbPostgres);

    if (!hasWhitespaceOrSpecial && !startsWithDigit && !(foldsLowerByDefault && hasUppercase))
        return id;

    QString esc = id;
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX ||
        kind == DatabaseKind::ClickHouse || kind == DatabaseKind::Hive ||
        kind == DatabaseKind::SparkSql || kind == DatabaseKind::DatabricksSql ||
        kind == DatabaseKind::BigQuery) {
        esc.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + esc + QLatin1Char('`');
    }
    if (kind == DatabaseKind::SQLServer) {
        esc.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QLatin1Char('[') + esc + QLatin1Char(']');
    }
    esc.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + esc + QLatin1Char('"');
}

QStringList sortSchemasDeterministically(const QStringList &schemas,
                                         const QString &activeSchema,
                                         bool pinActiveFirst) {
    QStringList sorted;
    sorted.reserve(schemas.size());
    QSet<QString> seen;
    for (const QString &s : schemas) {
        const QString t = s.trimmed();
        if (!t.isEmpty() && !seen.contains(t)) {
            seen.insert(t);
            sorted.append(t);
        }
    }
    const QString active = activeSchema.trimmed();
    std::stable_sort(sorted.begin(), sorted.end(), [&](const QString &a, const QString &b) {
        if (pinActiveFirst && !active.isEmpty()) {
            const bool aActive = (a.compare(active, Qt::CaseInsensitive) == 0);
            const bool bActive = (b.compare(active, Qt::CaseInsensitive) == 0);
            if (aActive != bActive)
                return aActive;
        }
        const int ci = QString::compare(a, b, Qt::CaseInsensitive);
        if (ci != 0)
            return ci < 0;
        return a < b;
    });
    return sorted;
}

QVector<VirtualTableGroup> assignTableToVirtualGroup(QVector<VirtualTableGroup> groups,
                                                     const QString &groupName,
                                                     const QString &tableName) {
    const QString grp = groupName.trimmed();
    const QString tbl = tableName.trimmed();
    if (grp.isEmpty() || tbl.isEmpty())
        return groups;

    for (VirtualTableGroup &g : groups) {
        if (g.groupName.compare(grp, Qt::CaseInsensitive) == 0) {
            for (const QString &existing : g.tableNames) {
                if (existing.compare(tbl, Qt::CaseInsensitive) == 0)
                    return groups;
            }
            g.tableNames.append(tbl);
            return groups;
        }
    }
    VirtualTableGroup created;
    created.groupName = grp;
    created.tableNames.append(tbl);
    groups.append(created);
    return groups;
}

DatabaseListWindow sliceNavigatorDatabaseWindow(const QStringList &allDatabases,
                                                const QString &filterQuery,
                                                int offset,
                                                int pageSize) {
    DatabaseListWindow win;
    const QString q = filterQuery.trimmed();
    QStringList filtered;
    for (const QString &db : allDatabases) {
        if (q.isEmpty() || db.contains(q, Qt::CaseInsensitive))
            filtered.append(db);
    }
    win.totalCount = filtered.size();
    const int cappedPage = qBound(1, pageSize, 500);
    win.offset = qBound(0, offset, win.totalCount);
    win.visibleItems = filtered.mid(win.offset, cappedPage);
    win.hasMore = (win.offset + win.visibleItems.size() < win.totalCount);
    return win;
}

QStringList insertCatalogNodeIntoSortedList(QStringList existingNames,
                                            const QString &newlyCreatedName,
                                            bool ascending) {
    const QString added = newlyCreatedName.trimmed();
    if (added.isEmpty())
        return existingNames;
    for (const QString &item : existingNames) {
        if (item.compare(added, Qt::CaseInsensitive) == 0)
            return existingNames;
    }
    existingNames.append(added);
    std::stable_sort(existingNames.begin(), existingNames.end(), [ascending](const QString &a, const QString &b) {
        const int ci = QString::compare(a, b, Qt::CaseInsensitive);
        if (ci != 0)
            return ascending ? (ci < 0) : (ci > 0);
        return ascending ? (a < b) : (a > b);
    });
    return existingNames;
}

TableOverviewSortState preserveTableOverviewSortOnRefresh(const TableOverviewSortState &beforeRefresh) {
    TableOverviewSortState out = beforeRefresh;
    out.sortColumn = qMax(0, beforeRefresh.sortColumn);
    return out;
}

std::optional<int> findNavigatorNodeIndexSafe(const QStringList &nodePaths,
                                              const QString &targetPath) {
    const QString target = targetPath.trimmed();
    if (target.isEmpty())
        return std::nullopt;
    for (int i = 0; i < nodePaths.size(); ++i) {
        if (nodePaths.at(i).compare(target, Qt::CaseInsensitive) == 0)
            return i;
    }
    return std::nullopt;
}

QVector<NavigatorBookmark> filterNavigatorBookmarks(const QVector<NavigatorBookmark> &bookmarks,
                                                    const QString &searchQuery,
                                                    bool hideStale) {
    const QString needle = searchQuery.trimmed().toLower();
    QVector<NavigatorBookmark> out;
    out.reserve(bookmarks.size());
    for (const NavigatorBookmark &bm : bookmarks) {
        if (hideStale && !bm.existsInCatalog)
            continue;
        if (!needle.isEmpty()) {
            const bool matched =
                bm.label.toLower().contains(needle) ||
                bm.objectName.toLower().contains(needle) ||
                bm.schema.toLower().contains(needle) ||
                bm.database.toLower().contains(needle) ||
                bm.objectKind.toLower().contains(needle);
            if (!matched)
                continue;
        }
        out.append(bm);
    }
    return out;
}

QVector<NavigatorBookmark> pruneStaleNavigatorBookmarks(const QVector<NavigatorBookmark> &bookmarks,
                                                        const QSet<QString> &liveObjectKeys) {
    QVector<NavigatorBookmark> out;
    out.reserve(bookmarks.size());
    for (NavigatorBookmark bm : bookmarks) {
        const QString key = QStringLiteral("%1/%2/%3/%4")
            .arg(bm.connectionId, bm.database, bm.schema, bm.objectName)
            .toLower();
        bm.existsInCatalog = liveObjectKeys.contains(key);
        if (bm.existsInCatalog)
            out.append(bm);
    }
    return out;
}

QVector<VirtualTableFolder> groupTablesIntoVirtualFolders(const QStringList &tableNames,
                                                          const QHash<QString, QString> &customAssignments,
                                                          bool autoGroupByPrefix) {
    QHash<QString, QStringList> buckets;
    QStringList folderOrder;
    auto addToBucket = [&](const QString &folder, const QString &table) {
        if (!buckets.contains(folder))
            folderOrder << folder;
        buckets[folder].append(table);
    };
    for (const QString &raw : tableNames) {
        const QString tbl = raw.trimmed();
        if (tbl.isEmpty())
            continue;
        QString folder = customAssignments.value(tbl).trimmed();
        if (folder.isEmpty() && autoGroupByPrefix) {
            const int usIdx = tbl.indexOf(QLatin1Char('_'));
            if (usIdx > 0)
                folder = tbl.left(usIdx);
        }
        if (folder.isEmpty())
            folder = QStringLiteral("Ungrouped");
        addToBucket(folder, tbl);
    }
    QVector<VirtualTableFolder> out;
    out.reserve(folderOrder.size());
    for (const QString &folder : folderOrder) {
        VirtualTableFolder vtf;
        vtf.folderName = folder;
        vtf.tables = buckets.value(folder);
        out.append(vtf);
    }
    return out;
}

QVector<ObjectOverviewRow> filterObjectOverviewRows(const QVector<ObjectOverviewRow> &rows,
                                                    const QString &query,
                                                    const QString &kindFilter) {
    const QString needle = query.trimmed().toLower();
    const QString kFilter = kindFilter.trimmed().toLower();
    QVector<ObjectOverviewRow> out;
    out.reserve(rows.size());
    for (const ObjectOverviewRow &row : rows) {
        if (!kFilter.isEmpty() && row.kind.trimmed().toLower() != kFilter)
            continue;
        if (!needle.isEmpty()) {
            const bool matched =
                row.name.toLower().contains(needle) ||
                row.engineOrType.toLower().contains(needle) ||
                row.comment.toLower().contains(needle);
            if (!matched)
                continue;
        }
        out.append(row);
    }
    return out;
}

QVector<CrossSchemaSearchEntry> searchObjectsAcrossSchemasFuzzy(
    const QVector<CrossSchemaSearchEntry> &entries,
    const QString &query,
    bool includeProcedures,
    int maxResults) {
    const QString needle = query.trimmed().toLower();
    const int cap = qBound(1, maxResults, 500);
    QVector<CrossSchemaSearchEntry> out;
    out.reserve(qMin(cap, entries.size()));
    for (const CrossSchemaSearchEntry &entry : entries) {
        if (!includeProcedures &&
            (entry.kind.compare(QLatin1String("PROCEDURE"), Qt::CaseInsensitive) == 0 ||
             entry.kind.compare(QLatin1String("FUNCTION"), Qt::CaseInsensitive) == 0)) {
            continue;
        }
        if (!needle.isEmpty()) {
            const QString qualified = (entry.schema.trimmed().isEmpty()
                ? entry.name
                : (entry.schema + QLatin1Char('.') + entry.name)).toLower();
            if (!qualified.contains(needle) && !entry.name.toLower().contains(needle))
                continue;
        }
        out.append(entry);
        if (out.size() >= cap)
            break;
    }
    return out;
}

bool toggleNavigatorBranchExpanded(QSet<QString> &expandedPaths, const QString &nodePath) {
    const QString path = nodePath.trimmed();
    if (path.isEmpty())
        return false;
    if (expandedPaths.contains(path)) {
        expandedPaths.remove(path);
        return false;
    }
    expandedPaths.insert(path);
    return true;
}

QVector<QStringList> sortMetadataPanelRows(QVector<QStringList> rows,
                                           int sortColumn,
                                           bool ascending) {
    if (sortColumn < 0 || rows.size() < 2)
        return rows;
    std::stable_sort(rows.begin(), rows.end(), [sortColumn, ascending](const QStringList &a, const QStringList &b) {
        const QString left = (sortColumn < a.size()) ? a.at(sortColumn) : QString();
        const QString right = (sortColumn < b.size()) ? b.at(sortColumn) : QString();
        const int cmp = left.compare(right, Qt::CaseInsensitive);
        return ascending ? (cmp < 0) : (cmp > 0);
    });
    return rows;
}

int computeDragAutoscrollDeltaPx(int pointerY, int viewportHeight, int edgeMarginPx) {
    if (viewportHeight <= 0 || edgeMarginPx <= 0)
        return 0;
    const int margin = qMin(edgeMarginPx, viewportHeight / 3);
    if (pointerY < margin)
        return -qBound(4, (margin - pointerY) / 2 + 4, 24);
    if (pointerY > viewportHeight - margin)
        return qBound(4, (pointerY - (viewportHeight - margin)) / 2 + 4, 24);
    return 0;
}

QStringList filterDatabaseSwitcherItems(const QStringList &databases,
                                        const QString &query,
                                        const QString &activeDatabase) {
    const QString needle = query.trimmed().toLower();
    const QString active = activeDatabase.trimmed();
    QStringList prioritized;
    QStringList others;
    for (const QString &raw : databases) {
        const QString db = raw.trimmed();
        if (db.isEmpty())
            continue;
        if (!needle.isEmpty() && !db.toLower().contains(needle))
            continue;
        if (!active.isEmpty() && db.compare(active, Qt::CaseInsensitive) == 0)
            prioritized << db;
        else
            others << db;
    }
    return prioritized + others;
}

} // namespace quesail
