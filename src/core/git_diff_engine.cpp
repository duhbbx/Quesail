// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/git_diff_engine.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <algorithm>
#include <vector>

namespace quesail {
namespace {

constexpr const char *kRepoConfigFileName = ".quesail-scripts.json";
constexpr int kMaxLcsWindow = 1200;

QStringList splitNormalizedLines(const QString &text, bool *hadTrailingNewline = nullptr) {
    QString norm = text;
    norm.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    norm.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const bool trailing = norm.endsWith(QLatin1Char('\n'));
    if (hadTrailingNewline)
        *hadTrailingNewline = trailing;
    if (norm.isEmpty())
        return {};
    QStringList lines = norm.split(QLatin1Char('\n'));
    if (trailing && !lines.isEmpty())
        lines.removeLast();
    return lines;
}

QString lineCompareKey(const QString &line, bool ignoreWhitespace) {
    if (!ignoreWhitespace)
        return line;
    QString out;
    out.reserve(int(line.size()));
    bool lastSpace = false;
    for (const QChar ch : line) {
        if (ch.isSpace()) {
            if (!lastSpace && !out.isEmpty())
                out.append(QLatin1Char(' '));
            lastSpace = true;
        } else {
            out.append(ch);
            lastSpace = false;
        }
    }
    if (out.endsWith(QLatin1Char(' ')))
        out.chop(1);
    return out;
}

struct EditOp {
    enum Kind { Equal, Delete, Insert } kind = Equal;
    int oldIdx = -1;
    int newIdx = -1;
};

QVector<EditOp> diffMiddleWindow(const QStringList &oldLines, int oldStart, int oldEnd,
                                 const QStringList &newLines, int newStart, int newEnd,
                                 bool ignoreWhitespace) {
    const int n = oldEnd - oldStart;
    const int m = newEnd - newStart;
    QVector<EditOp> ops;
    if (n <= 0 && m <= 0)
        return ops;
    if (n <= 0) {
        for (int j = 0; j < m; ++j)
            ops.append(EditOp{EditOp::Insert, -1, newStart + j});
        return ops;
    }
    if (m <= 0) {
        for (int i = 0; i < n; ++i)
            ops.append(EditOp{EditOp::Delete, oldStart + i, -1});
        return ops;
    }

    if (n > kMaxLcsWindow || m > kMaxLcsWindow || (qint64(n) * qint64(m) > 900000)) {
        for (int i = 0; i < n; ++i)
            ops.append(EditOp{EditOp::Delete, oldStart + i, -1});
        for (int j = 0; j < m; ++j)
            ops.append(EditOp{EditOp::Insert, -1, newStart + j});
        return ops;
    }

    QVector<QString> oldKeys(n);
    QVector<QString> newKeys(m);
    for (int i = 0; i < n; ++i)
        oldKeys[i] = lineCompareKey(oldLines.at(oldStart + i), ignoreWhitespace);
    for (int j = 0; j < m; ++j)
        newKeys[j] = lineCompareKey(newLines.at(newStart + j), ignoreWhitespace);

    const int stride = m + 1;
    std::vector<int> dp(std::size_t(n + 1) * std::size_t(stride), 0);
    for (int i = n - 1; i >= 0; --i) {
        for (int j = m - 1; j >= 0; --j) {
            if (oldKeys.at(i) == newKeys.at(j)) {
                dp[std::size_t(i) * stride + j] = dp[std::size_t(i + 1) * stride + (j + 1)] + 1;
            } else {
                const int a = dp[std::size_t(i + 1) * stride + j];
                const int b = dp[std::size_t(i) * stride + (j + 1)];
                dp[std::size_t(i) * stride + j] = (a >= b) ? a : b;
            }
        }
    }

    int i = 0;
    int j = 0;
    while (i < n && j < m) {
        if (oldKeys.at(i) == newKeys.at(j)) {
            ops.append(EditOp{EditOp::Equal, oldStart + i, newStart + j});
            ++i;
            ++j;
        } else if (dp[std::size_t(i + 1) * stride + j] >= dp[std::size_t(i) * stride + (j + 1)]) {
            ops.append(EditOp{EditOp::Delete, oldStart + i, -1});
            ++i;
        } else {
            ops.append(EditOp{EditOp::Insert, -1, newStart + j});
            ++j;
        }
    }
    while (i < n) {
        ops.append(EditOp{EditOp::Delete, oldStart + i, -1});
        ++i;
    }
    while (j < m) {
        ops.append(EditOp{EditOp::Insert, -1, newStart + j});
        ++j;
    }
    return ops;
}

QRegularExpression globToRegex(const QString &pattern) {
    QString rx = QStringLiteral("\\A");
    const QString clean = QDir::fromNativeSeparators(pattern.trimmed());
    const int len = int(clean.size());
    for (int i = 0; i < len; ++i) {
        const QChar ch = clean.at(i);
        if (ch == QLatin1Char('*')) {
            if (i + 1 < len && clean.at(i + 1) == QLatin1Char('*')) {
                rx += QStringLiteral(".*");
                ++i;
                if (i + 1 < len && clean.at(i + 1) == QLatin1Char('/'))
                    ++i;
            } else {
                rx += QStringLiteral("[^/]*");
            }
        } else if (ch == QLatin1Char('?')) {
            rx += QStringLiteral("[^/]");
        } else {
            rx += QRegularExpression::escape(QString(ch));
        }
    }
    rx += QStringLiteral("\\z");
    return QRegularExpression(rx, QRegularExpression::CaseInsensitiveOption);
}

} // namespace

GitTextDiffResult computeTextLineDiff(const QString &oldText,
                                      const QString &newText,
                                      bool ignoreWhitespace) {
    GitTextDiffResult result;
    const QStringList oldLines = splitNormalizedLines(oldText);
    const QStringList newLines = splitNormalizedLines(newText);

    int prefix = 0;
    const int minLen = qMin(int(oldLines.size()), int(newLines.size()));
    while (prefix < minLen &&
           lineCompareKey(oldLines.at(prefix), ignoreWhitespace) ==
               lineCompareKey(newLines.at(prefix), ignoreWhitespace)) {
        ++prefix;
    }

    int suffix = 0;
    while (suffix < (minLen - prefix) &&
           lineCompareKey(oldLines.at(int(oldLines.size()) - 1 - suffix), ignoreWhitespace) ==
               lineCompareKey(newLines.at(int(newLines.size()) - 1 - suffix), ignoreWhitespace)) {
        ++suffix;
    }

    const int oldMidEnd = int(oldLines.size()) - suffix;
    const int newMidEnd = int(newLines.size()) - suffix;

    QVector<EditOp> allOps;
    allOps.reserve(int(oldLines.size()) + int(newLines.size()));
    for (int i = 0; i < prefix; ++i)
        allOps.append(EditOp{EditOp::Equal, i, i});
    const auto midOps = diffMiddleWindow(oldLines, prefix, oldMidEnd, newLines, prefix, newMidEnd, ignoreWhitespace);
    for (const auto &op : midOps)
        allOps.append(op);
    for (int k = 0; k < suffix; ++k)
        allOps.append(EditOp{EditOp::Equal, oldMidEnd + k, newMidEnd + k});

    int idx = 0;
    int oldCursor = 0;
    int newCursor = 0;
    while (idx < int(allOps.size())) {
        if (allOps.at(idx).kind == EditOp::Equal) {
            const int oi = allOps.at(idx).oldIdx;
            const int ni = allOps.at(idx).newIdx;
            result.rows.append(TextDiffRow{oi + 1, ni + 1, oldLines.at(oi), newLines.at(ni), TextDiffRowKind::Equal});
            oldCursor = oi + 1;
            newCursor = ni + 1;
            ++idx;
            continue;
        }

        QStringList dels;
        QStringList adds;
        QVector<int> delLines;
        QVector<int> addLines;
        while (idx < int(allOps.size()) && allOps.at(idx).kind != EditOp::Equal) {
            const auto &op = allOps.at(idx);
            if (op.kind == EditOp::Delete) {
                dels.append(oldLines.at(op.oldIdx));
                delLines.append(op.oldIdx + 1);
            } else {
                adds.append(newLines.at(op.newIdx));
                addLines.append(op.newIdx + 1);
            }
            ++idx;
        }

        TextDiffHunk hunk;
        hunk.oldLines = dels;
        hunk.newLines = adds;
        hunk.oldCount = int(dels.size());
        hunk.newCount = int(adds.size());
        hunk.oldStart = dels.isEmpty() ? oldCursor : delLines.first();
        hunk.newStart = adds.isEmpty() ? newCursor : addLines.first();
        if (dels.isEmpty())
            hunk.kind = TextDiffHunkKind::Added;
        else if (adds.isEmpty())
            hunk.kind = TextDiffHunkKind::Deleted;
        else
            hunk.kind = TextDiffHunkKind::Modified;
        result.hunks.append(hunk);

        result.removedLines += int(dels.size());
        result.addedLines += int(adds.size());
        oldCursor += int(dels.size());
        newCursor += int(adds.size());

        const int paired = qMin(int(dels.size()), int(adds.size()));
        for (int p = 0; p < paired; ++p) {
            result.rows.append(TextDiffRow{delLines.at(p), addLines.at(p),
                                           dels.at(p), adds.at(p), TextDiffRowKind::Modified});
        }
        for (int p = paired; p < int(dels.size()); ++p) {
            result.rows.append(TextDiffRow{delLines.at(p), 0, dels.at(p), QString(), TextDiffRowKind::Removed});
        }
        for (int p = paired; p < int(adds.size()); ++p) {
            result.rows.append(TextDiffRow{0, addLines.at(p), QString(), adds.at(p), TextDiffRowKind::Added});
        }
    }
    return result;
}

QString buildHunkUnifiedPatch(const QString &relativePath, const TextDiffHunk &hunk) {
    const QString path = QDir::fromNativeSeparators(relativePath.trimmed());
    if (path.isEmpty() || (hunk.oldCount == 0 && hunk.newCount == 0))
        return {};
    const int oldStart = (hunk.oldCount == 0) ? hunk.oldStart : qMax(1, hunk.oldStart);
    const int newStart = (hunk.newCount == 0) ? hunk.newStart : qMax(1, hunk.newStart);
    QString out = QStringLiteral("diff --git a/%1 b/%1\n--- a/%1\n+++ b/%1\n@@ -%2,%3 +%4,%5 @@\n")
                      .arg(path)
                      .arg(oldStart)
                      .arg(hunk.oldCount)
                      .arg(newStart)
                      .arg(hunk.newCount);
    for (const QString &line : hunk.oldLines)
        out += QLatin1Char('-') + line + QLatin1Char('\n');
    for (const QString &line : hunk.newLines)
        out += QLatin1Char('+') + line + QLatin1Char('\n');
    return out;
}

QString revertHunkInText(const QString &currentText, const TextDiffHunk &hunk) {
    bool hadTrailing = false;
    QStringList lines = splitNormalizedLines(currentText, &hadTrailing);
    int insertAt = 0;
    if (hunk.newCount == 0) {
        insertAt = qBound(0, hunk.newStart, int(lines.size()));
    } else {
        insertAt = qBound(0, hunk.newStart - 1, int(lines.size()));
        const int removeEnd = qBound(insertAt, insertAt + hunk.newCount, int(lines.size()));
        for (int i = removeEnd - 1; i >= insertAt; --i)
            lines.removeAt(i);
    }
    for (int i = 0; i < int(hunk.oldLines.size()); ++i)
        lines.insert(insertAt + i, hunk.oldLines.at(i));
    QString result = lines.join(QLatin1Char('\n'));
    if (hadTrailing && !result.isEmpty())
        result += QLatin1Char('\n');
    return result;
}

GitRepoScriptConfig loadGitRepoScriptConfig(const QString &repoRoot) {
    GitRepoScriptConfig cfg;
    if (repoRoot.trimmed().isEmpty())
        return cfg;
    QFile file(QDir(repoRoot).filePath(QLatin1String(kRepoConfigFileName)));
    if (!file.open(QIODevice::ReadOnly))
        return cfg;
    const QJsonDocument doc = QJsonDocument::fromJson(file.read(256 * 1024));
    if (!doc.isObject())
        return cfg;
    const QJsonObject root = doc.object();
    cfg.defaultDialectKey = root.value(QStringLiteral("defaultDialect")).toString().trimmed().toLower();
    const QJsonArray arr = root.value(QStringLiteral("rules")).toArray();
    for (const QJsonValue &val : arr) {
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        GitScriptDialectRule rule;
        rule.pattern = obj.value(QStringLiteral("pattern")).toString().trimmed();
        rule.dialectKey = obj.value(QStringLiteral("dialect")).toString().trimmed().toLower();
        rule.database = obj.value(QStringLiteral("database")).toString().trimmed();
        rule.schema = obj.value(QStringLiteral("schema")).toString().trimmed();
        if (!rule.pattern.isEmpty() && int(cfg.rules.size()) < 256)
            cfg.rules.append(rule);
    }
    return cfg;
}

bool saveGitRepoScriptConfig(const QString &repoRoot,
                             const GitRepoScriptConfig &config,
                             QString *errorOut) {
    if (repoRoot.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("仓库路径为空");
        return false;
    }
    QJsonArray rulesArr;
    for (const auto &rule : config.rules) {
        if (rule.pattern.trimmed().isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("pattern"), QDir::fromNativeSeparators(rule.pattern.trimmed()));
        if (!rule.dialectKey.trimmed().isEmpty())
            obj.insert(QStringLiteral("dialect"), rule.dialectKey.trimmed().toLower());
        if (!rule.database.trimmed().isEmpty())
            obj.insert(QStringLiteral("database"), rule.database.trimmed());
        if (!rule.schema.trimmed().isEmpty())
            obj.insert(QStringLiteral("schema"), rule.schema.trimmed());
        rulesArr.append(obj);
    }
    QJsonObject root;
    root.insert(QStringLiteral("version"), 1);
    if (!config.defaultDialectKey.trimmed().isEmpty())
        root.insert(QStringLiteral("defaultDialect"), config.defaultDialectKey.trimmed().toLower());
    root.insert(QStringLiteral("rules"), rulesArr);

    QSaveFile file(QDir(repoRoot).filePath(QLatin1String(kRepoConfigFileName)));
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    const QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (file.write(bytes) != bytes.size() || !file.commit()) {
        if (errorOut)
            *errorOut = file.errorString();
        return false;
    }
    return true;
}

std::optional<GitScriptDialectRule> matchGitScriptRule(const GitRepoScriptConfig &config,
                                                       const QString &relativePath) {
    const QString rel = QDir::fromNativeSeparators(relativePath.trimmed());
    if (rel.isEmpty())
        return std::nullopt;
    for (const auto &rule : config.rules) {
        if (globToRegex(rule.pattern).match(rel).hasMatch())
            return rule;
    }
    if (!config.defaultDialectKey.isEmpty()) {
        GitScriptDialectRule fallback;
        fallback.pattern = QStringLiteral("*");
        fallback.dialectKey = config.defaultDialectKey;
        return fallback;
    }
    return std::nullopt;
}

} // namespace quesail
