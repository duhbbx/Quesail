// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "kv_browser_export.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QStringList>
#include <algorithm>

namespace quesail {
namespace {

QString escapePropertiesKey(const QString &key) {
    QString out;
    out.reserve(int(key.size()) + 8);
    for (int i = 0; i < int(key.size()); ++i) {
        const QChar ch = key.at(i);
        if (ch == QLatin1Char('\\'))
            out += QStringLiteral("\\\\");
        else if (ch == QLatin1Char('=') || ch == QLatin1Char(':') ||
                 (i == 0 && (ch == QLatin1Char('#') || ch == QLatin1Char('!')))) {
            out += QLatin1Char('\\');
            out += ch;
        } else if (ch == QLatin1Char(' ')) {
            out += QStringLiteral("\\ ");
        } else if (ch == QLatin1Char('\n')) {
            out += QStringLiteral("\\n");
        } else if (ch == QLatin1Char('\r')) {
            out += QStringLiteral("\\r");
        } else if (ch == QLatin1Char('\t')) {
            out += QStringLiteral("\\t");
        } else {
            out += ch;
        }
    }
    return out;
}

QString escapePropertiesValue(const QString &val) {
    QString out;
    out.reserve(int(val.size()) + 16);
    bool leadingSpace = true;
    for (int i = 0; i < int(val.size()); ++i) {
        const QChar ch = val.at(i);
        if (ch == QLatin1Char('\\')) {
            out += QStringLiteral("\\\\");
            leadingSpace = false;
        } else if (ch == QLatin1Char('\n')) {
            out += QStringLiteral("\\n");
            leadingSpace = false;
        } else if (ch == QLatin1Char('\r')) {
            out += QStringLiteral("\\r");
            leadingSpace = false;
        } else if (ch == QLatin1Char('\t')) {
            out += leadingSpace ? QStringLiteral("\\t") : QStringLiteral("\\t");
            leadingSpace = false;
        } else if (ch == QLatin1Char(' ') && leadingSpace) {
            out += QStringLiteral("\\ ");
        } else {
            out += ch;
            leadingSpace = false;
        }
    }
    return out;
}

bool yamlNeedsQuotes(const QString &s) {
    if (s.isEmpty())
        return true;
    if (s.at(0).isSpace() || s.at(int(s.size()) - 1).isSpace())
        return true;
    const QString lower = s.toLower();
    if (lower == QLatin1String("true") || lower == QLatin1String("false") ||
        lower == QLatin1String("null") || lower == QLatin1String("~") ||
        lower == QLatin1String("yes") || lower == QLatin1String("no")) {
        return true;
    }
    bool okNum = false;
    s.toDouble(&okNum);
    if (okNum)
        return true;
    for (const QChar ch : s) {
        if (ch == QLatin1Char(':') || ch == QLatin1Char('#') ||
            ch == QLatin1Char('[') || ch == QLatin1Char(']') ||
            ch == QLatin1Char('{') || ch == QLatin1Char('}') ||
            ch == QLatin1Char(',') || ch == QLatin1Char('&') ||
            ch == QLatin1Char('*') || ch == QLatin1Char('!') ||
            ch == QLatin1Char('|') || ch == QLatin1Char('>') ||
            ch == QLatin1Char('\'') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('%') || ch == QLatin1Char('@') ||
            ch == QLatin1Char('`')) {
            return true;
        }
    }
    return false;
}

QString yamlQuote(const QString &s) {
    QString escaped = s;
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QStringList splitDiffLines(const QString &text) {
    if (text.isEmpty())
        return {};
    QString normalized = text;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    return normalized.split(QLatin1Char('\n'));
}

} // namespace

QString kvExportFormatExtension(KvExportFormat format) {
    switch (format) {
    case KvExportFormat::Json: return QStringLiteral(".json");
    case KvExportFormat::Yaml: return QStringLiteral(".yaml");
    case KvExportFormat::Properties: return QStringLiteral(".properties");
    }
    return QStringLiteral(".json");
}

QString kvEntryExportKey(DatabaseKind kind, const KvTreeEntry &entry) {
    if (kind == DatabaseKind::Nacos &&
        !entry.group.isEmpty() &&
        entry.group != QLatin1String("DEFAULT_GROUP")) {
        return entry.group + QLatin1Char('/') + entry.fullKey;
    }
    return entry.fullKey;
}

QString serializeKvEntries(const QVector<KvTreeEntry> &entries,
                           KvExportFormat format,
                           DatabaseKind kind) {
    if (format == KvExportFormat::Json) {
        QJsonObject obj;
        for (const auto &entry : entries)
            obj.insert(kvEntryExportKey(kind, entry), entry.valuePreview);
        return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
    }
    if (format == KvExportFormat::Yaml) {
        QStringList lines;
        for (const auto &entry : entries) {
            const QString rawKey = kvEntryExportKey(kind, entry);
            const QString k = yamlNeedsQuotes(rawKey) ? yamlQuote(rawKey) : rawKey;
            QString val = entry.valuePreview;
            val.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
            if (val.contains(QLatin1Char('\n'))) {
                lines << (k + QStringLiteral(": |"));
                const QStringList parts = val.split(QLatin1Char('\n'));
                for (const QString &part : parts)
                    lines << (QStringLiteral("  ") + part);
            } else {
                lines << (k + QStringLiteral(": ") + (yamlNeedsQuotes(val) ? yamlQuote(val) : val));
            }
        }
        return lines.isEmpty() ? QStringLiteral("{}\n") : (lines.join(QLatin1Char('\n')) + QLatin1Char('\n'));
    }
    QStringList lines;
    for (const auto &entry : entries) {
        lines << (escapePropertiesKey(kvEntryExportKey(kind, entry)) +
                  QLatin1Char('=') +
                  escapePropertiesValue(entry.valuePreview));
    }
    return lines.isEmpty() ? QString{} : (lines.join(QLatin1Char('\n')) + QLatin1Char('\n'));
}

QVector<KvDiffLine> computeKvLineDiff(const QString &leftText,
                                      const QString &rightText,
                                      int maxLines) {
    const QStringList left = splitDiffLines(leftText);
    const QStringList right = splitDiffLines(rightText);
    const int m = int(left.size());
    const int n = int(right.size());
    QVector<KvDiffLine> out;

    // Trim common prefix and suffix first to keep DP table minimal.
    int prefix = 0;
    while (prefix < m && prefix < n && left.at(prefix) == right.at(prefix))
        ++prefix;
    int suffix = 0;
    while (suffix < (m - prefix) && suffix < (n - prefix) &&
           left.at(m - 1 - suffix) == right.at(n - 1 - suffix)) {
        ++suffix;
    }

    for (int i = 0; i < prefix; ++i)
        out.push_back({KvDiffLine::Kind::Equal, i + 1, i + 1, left.at(i)});

    const int midM = m - prefix - suffix;
    const int midN = n - prefix - suffix;
    const qint64 cellBudget = 250000;
    const bool useDp = midM <= maxLines && midN <= maxLines &&
                       qint64(midM) * qint64(midN) <= cellBudget;

    if (useDp && midM > 0 && midN > 0) {
        const int cols = midN + 1;
        QVector<int> dp((midM + 1) * cols, 0);
        for (int i = midM - 1; i >= 0; --i) {
            for (int j = midN - 1; j >= 0; --j) {
                if (left.at(prefix + i) == right.at(prefix + j))
                    dp[i * cols + j] = dp[(i + 1) * cols + (j + 1)] + 1;
                else
                    dp[i * cols + j] = qMax(dp[(i + 1) * cols + j], dp[i * cols + (j + 1)]);
            }
        }
        int i = 0;
        int j = 0;
        while (i < midM && j < midN) {
            if (left.at(prefix + i) == right.at(prefix + j)) {
                out.push_back({KvDiffLine::Kind::Equal, prefix + i + 1, prefix + j + 1, left.at(prefix + i)});
                ++i;
                ++j;
            } else if (dp[(i + 1) * cols + j] >= dp[i * cols + (j + 1)]) {
                out.push_back({KvDiffLine::Kind::Removed, prefix + i + 1, 0, left.at(prefix + i)});
                ++i;
            } else {
                out.push_back({KvDiffLine::Kind::Added, 0, prefix + j + 1, right.at(prefix + j)});
                ++j;
            }
        }
        while (i < midM) {
            out.push_back({KvDiffLine::Kind::Removed, prefix + i + 1, 0, left.at(prefix + i)});
            ++i;
        }
        while (j < midN) {
            out.push_back({KvDiffLine::Kind::Added, 0, prefix + j + 1, right.at(prefix + j)});
            ++j;
        }
    } else {
        for (int i = 0; i < midM; ++i)
            out.push_back({KvDiffLine::Kind::Removed, prefix + i + 1, 0, left.at(prefix + i)});
        for (int j = 0; j < midN; ++j)
            out.push_back({KvDiffLine::Kind::Added, 0, prefix + j + 1, right.at(prefix + j)});
    }

    for (int i = 0; i < suffix; ++i) {
        const int li = m - suffix + i;
        const int ri = n - suffix + i;
        out.push_back({KvDiffLine::Kind::Equal, li + 1, ri + 1, left.at(li)});
    }
    return out;
}

QString formatKvUnifiedDiff(const QString &leftTitle,
                            const QString &leftText,
                            const QString &rightTitle,
                            const QString &rightText) {
    const auto lines = computeKvLineDiff(leftText, rightText);
    QStringList out;
    out << (QStringLiteral("--- ") + leftTitle);
    out << (QStringLiteral("+++ ") + rightTitle);
    for (const auto &line : lines) {
        if (line.kind == KvDiffLine::Kind::Removed)
            out << (QStringLiteral("- ") + line.text);
        else if (line.kind == KvDiffLine::Kind::Added)
            out << (QStringLiteral("+ ") + line.text);
        else
            out << (QStringLiteral("  ") + line.text);
    }
    return out.join(QLatin1Char('\n'));
}

} // namespace quesail
