// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql_file_task.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>

#include <algorithm>
#include <optional>
#include <utility>

namespace quesail {
namespace {

constexpr int kContextRadius = 3;
constexpr int kFallbackMaxLines = 7;
constexpr int kMaxDisplayLineChars = 200;
constexpr int kMaxCaretColumn = 120;
constexpr int kTabSpaces = 4;

std::optional<std::pair<int, int>> extractStatementErrorPosition(const QString& error) {
    static const QRegularExpression zhPattern(
        QString(QChar(0x7B2C)) + QStringLiteral("\\s*(\\d+)\\s*") + QChar(0x884C) +
        QStringLiteral("(?:\\s*[,") + QChar(0xFF0C) + QStringLiteral("]\\s*") + QChar(0x7B2C) +
        QStringLiteral("\\s*(\\d+)\\s*") + QChar(0x5217) + QStringLiteral(")?"));
    const QRegularExpressionMatch zhMatch = zhPattern.match(error);
    if (zhMatch.hasMatch()) {
        bool okLine = false;
        const int relLine = zhMatch.captured(1).toInt(&okLine);
        if (okLine && relLine >= 1) {
            int relCol = 0;
            if (!zhMatch.captured(2).isEmpty()) {
                bool okCol = false;
                const int parsedCol = zhMatch.captured(2).toInt(&okCol);
                if (okCol && parsedCol >= 1)
                    relCol = parsedCol;
            }
            return std::make_pair(relLine, relCol);
        }
    }

    static const QRegularExpression enPattern(
        QStringLiteral("(?:^|[\\s(:：,;])(?:LINE|Line|line)\\s+(\\d+)"
                       "(?:\\s*[:,]\\s*(?:(?:col(?:umn)?|pos(?:ition)?)\\s*)?(\\d+))?"));
    const QRegularExpressionMatch enMatch = enPattern.match(error);
    if (enMatch.hasMatch()) {
        bool okLine = false;
        const int relLine = enMatch.captured(1).toInt(&okLine);
        if (okLine && relLine >= 1) {
            int relCol = 0;
            if (!enMatch.captured(2).isEmpty()) {
                bool okCol = false;
                const int parsedCol = enMatch.captured(2).toInt(&okCol);
                if (okCol && parsedCol >= 1)
                    relCol = parsedCol;
            }
            return std::make_pair(relLine, relCol);
        }
    }
    return std::nullopt;
}

QString expandTabsAndTrimRight(const QString& raw, int rawColOneBased, int* expandedColOut) {
    QString out;
    out.reserve(raw.size() + 8);
    int targetExpandedCol = rawColOneBased >= 1 ? 0 : -1;
    for (int i = 0; i < raw.size(); ++i) {
        if (rawColOneBased >= 1 && i == rawColOneBased - 1)
            targetExpandedCol = int(out.size());
        const QChar ch = raw.at(i);
        if (ch == QLatin1Char('\t')) {
            const int spaces = kTabSpaces - (int(out.size()) % kTabSpaces);
            out.append(QString(spaces, QLatin1Char(' ')));
        } else {
            out.append(ch);
        }
    }
    if (rawColOneBased >= 1 && rawColOneBased - 1 >= raw.size())
        targetExpandedCol = int(out.size());
    while (!out.isEmpty() && out.at(out.size() - 1).isSpace())
        out.chop(1);
    if (expandedColOut)
        *expandedColOut = targetExpandedCol;
    return out;
}

QString clipDisplayLine(const QString& expanded, int caretCol, int* clippedCaretOut) {
    int outCaret = caretCol;
    if (expanded.size() <= kMaxDisplayLineChars) {
        if (clippedCaretOut)
            *clippedCaretOut = outCaret;
        return expanded;
    }
    if (caretCol >= 0) {
        const int half = kMaxDisplayLineChars / 2;
        int start = std::max(0, caretCol - half);
        if (start + kMaxDisplayLineChars > int(expanded.size()))
            start = std::max(0, int(expanded.size()) - kMaxDisplayLineChars);
        const bool cutLeft = start > 0;
        const bool cutRight = start + kMaxDisplayLineChars < int(expanded.size());
        QString sliced = expanded.mid(start, kMaxDisplayLineChars);
        if (cutLeft) {
            sliced.prepend(QStringLiteral("..."));
            outCaret = caretCol - start + 3;
        } else {
            outCaret = caretCol - start;
        }
        if (cutRight)
            sliced.append(QStringLiteral("..."));
        if (clippedCaretOut)
            *clippedCaretOut = outCaret;
        return sliced;
    }
    if (clippedCaretOut)
        *clippedCaretOut = -1;
    return expanded.left(kMaxDisplayLineChars) + QStringLiteral("...");
}

} // namespace

QString diagnosePartitionSqlError(const QString& error) {
    if (error.trimmed().isEmpty())
        return {};
    const QString lower = error.toLower();
    if (lower.contains(QLatin1String("detach partition concurrently")) &&
        lower.contains(QLatin1String("transaction block"))) {
        return quesail::trText(
            QStringLiteral("分区提示：PostgreSQL 的 DETACH PARTITION CONCURRENTLY 不能在事务块内执行，请关闭外层事务后重试。"));
    }
    if (lower.contains(QLatin1String("no partition of relation")) ||
        (lower.contains(QLatin1String("found for row")) && lower.contains(QLatin1String("partition")))) {
        return quesail::trText(
            QStringLiteral("分区提示：待写入行的分区键值未命中任何现有分区，请先创建对应边界分区或 DEFAULT 分区。"));
    }
    if (lower.contains(QLatin1String("table has no partition for value")) ||
        (lower.contains(QLatin1String("1526")) && lower.contains(QLatin1String("partition")))) {
        return quesail::trText(
            QStringLiteral("分区提示：待写入数据的分区键值超出当前分区定义范围，请先执行 ADD PARTITION 或新增 MAXVALUE 分区。"));
    }
    if (lower.contains(QLatin1String("ora-14400")) ||
        lower.contains(QLatin1String("inserted partition key does not map to any partition"))) {
        return quesail::trText(
            QStringLiteral("分区提示：插入的分区键值未映射到任何分区（ORA-14400），请检查分区边界或启用自动扩展/间隔分区。"));
    }
    if (lower.contains(QLatin1String("a primary key must include all columns in the table's partitioning function")) ||
        lower.contains(QLatin1String("a unique index must include all columns in the table's partitioning function")) ||
        lower.contains(QLatin1String("unique constraint on partitioned table must include all partitioning columns")) ||
        lower.contains(QLatin1String("insufficient columns in primary key constraint definition"))) {
        return quesail::trText(
            QStringLiteral("分区提示：分区表的主键或唯一索引必须包含全部分区键列。"));
    }
    if (lower.contains(QLatin1String("invalid partition scheme")) ||
        lower.contains(QLatin1String("invalid partition function")) ||
        lower.contains(QLatin1String("is not a valid partition scheme"))) {
        return quesail::trText(
            QStringLiteral("分区提示：目标库中缺少对应的分区函数（PARTITION FUNCTION）或分区方案（PARTITION SCHEME），请确保先于建表语句执行。"));
    }
    return {};
}

QString formatSqlFileErrorEntry(const QString& file, const QString& error,
                                int statementLine, const QString& failedSql,
                                int spanStartLine) {
    QString normalizedSql = failedSql;
    normalizedSql.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalizedSql.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    const QStringList rawLines = normalizedSql.split(QLatin1Char('\n'));

    int firstNonEmpty = -1;
    int lastNonEmpty = -1;
    for (int i = 0; i < rawLines.size(); ++i) {
        if (!rawLines.at(i).trimmed().isEmpty()) {
            if (firstNonEmpty < 0)
                firstNonEmpty = i;
            lastNonEmpty = i;
        }
    }

    const int baseLine = spanStartLine > 0 ? spanStartLine : (statementLine > 0 ? statementLine : 1);
    const std::optional<std::pair<int, int>> errPos =
        firstNonEmpty >= 0 ? extractStatementErrorPosition(error) : std::nullopt;
    int targetIdx = -1;
    int relCol = 0;
    if (errPos) {
        targetIdx = std::clamp(errPos->first - 1, 0, int(rawLines.size()) - 1);
        relCol = errPos->second;
    }

    QString header = file;
    if (statementLine > 0)
        header += quesail::trText(QStringLiteral(" 第 %1 行")).arg(statementLine);
    if (targetIdx >= 0) {
        const int errorFileLine = baseLine + targetIdx;
        if (statementLine > 0 && errorFileLine != statementLine)
            header += quesail::trText(QStringLiteral("（报错位于第 %1 行）")).arg(errorFileLine);
    }

    QString out = header + QLatin1Char('\n') + error.left(500);
    const QString partHint = diagnosePartitionSqlError(error);
    if (!partHint.isEmpty())
        out += QLatin1Char('\n') + partHint;
    if (firstNonEmpty < 0)
        return out;

    const int winStart = targetIdx >= 0
        ? std::max(firstNonEmpty, targetIdx - kContextRadius)
        : firstNonEmpty;
    const int winEnd = targetIdx >= 0
        ? std::min(lastNonEmpty, targetIdx + kContextRadius)
        : std::min(lastNonEmpty, firstNonEmpty + kFallbackMaxLines - 1);
    const int numWidth = std::max(3, int(QString::number(baseLine + winEnd).size()));
    const QString gutterPad(2 + numWidth, QLatin1Char(' '));

    out += QLatin1Char('\n');
    out += quesail::trText(targetIdx >= 0
        ? QStringLiteral("报错附近 SQL：")
        : QStringLiteral("失败语句："));
    if (winStart > firstNonEmpty)
        out += QLatin1Char('\n') + gutterPad + QStringLiteral(" | ...");

    for (int i = winStart; i <= winEnd; ++i) {
        const int fileLine = baseLine + i;
        const bool isTarget = (i == targetIdx);
        int expandedCol = -1;
        const QString expanded = expandTabsAndTrimRight(
            rawLines.at(i), isTarget ? relCol : 0, isTarget ? &expandedCol : nullptr);
        int caretCol = -1;
        const QString displayLine = clipDisplayLine(expanded, isTarget ? expandedCol : -1, &caretCol);
        const QString marker = isTarget ? QStringLiteral("> ") : QStringLiteral("  ");
        out += QLatin1Char('\n') + marker + QString::number(fileLine).rightJustified(numWidth) +
               QStringLiteral(" | ") + displayLine;
        if (isTarget && relCol >= 1 && caretCol >= 0 && caretCol <= kMaxCaretColumn) {
            out += QLatin1Char('\n') + gutterPad + QStringLiteral(" | ") +
                   QString(caretCol, QLatin1Char(' ')) + QLatin1Char('^');
        }
    }

    if (winEnd < lastNonEmpty) {
        const int totalLines = lastNonEmpty - firstNonEmpty + 1;
        out += QLatin1Char('\n') + gutterPad + QStringLiteral(" | ") +
               quesail::trText(QStringLiteral("…（共 %1 行，完整语句见「导出失败 SQL」）")).arg(totalLines);
    }
    return out;
}

} // namespace quesail
