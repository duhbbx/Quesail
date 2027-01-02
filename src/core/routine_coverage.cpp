// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/routine_coverage.hpp"

#include "quesail/i18n.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <algorithm>

namespace quesail {

RoutineCoverageSummary computeRoutineCoverage(const DebugSnapshot &snapshot, int maxHotLines) {
    RoutineCoverageSummary summary;
    summary.routine = snapshot.routine;
    summary.schema = snapshot.schema;
    summary.sourceKey = snapshot.sourceKey;

    QVector<int> execLines;
    execLines.reserve(int(snapshot.executableLines.size()));
    for (int ln : snapshot.executableLines) {
        if (ln > 0)
            execLines.push_back(ln);
    }
    std::sort(execLines.begin(), execLines.end());

    QVector<RoutineHotLine> allHits;
    for (int ln : execLines) {
        const auto it = snapshot.lineStats.constFind(ln);
        if (it != snapshot.lineStats.cend() && it->hitCount > 0) {
            summary.coveredLineNumbers.push_back(ln);
            summary.lineHits.insert(ln, it->hitCount);
            summary.totalHits += it->hitCount;
            summary.totalMicros += qMax<qint64>(0, it->totalMicros);
            RoutineHotLine hot;
            hot.line = ln;
            hot.hitCount = it->hitCount;
            hot.totalMicros = qMax<qint64>(0, it->totalMicros);
            allHits.push_back(hot);
        } else {
            summary.uncoveredLineNumbers.push_back(ln);
        }
    }

    // Also include any profiled line that was not in executableLines.
    for (auto it = snapshot.lineStats.cbegin(); it != snapshot.lineStats.cend(); ++it) {
        if (it.key() <= 0 || snapshot.executableLines.contains(it.key()) || it->hitCount <= 0)
            continue;
        summary.totalHits += it->hitCount;
        summary.totalMicros += qMax<qint64>(0, it->totalMicros);
        RoutineHotLine hot;
        hot.line = it.key();
        hot.hitCount = it->hitCount;
        hot.totalMicros = qMax<qint64>(0, it->totalMicros);
        allHits.push_back(hot);
    }

    summary.totalExecutableLines = int(execLines.size());
    summary.coveredLines = int(summary.coveredLineNumbers.size());
    summary.uncoveredLines = int(summary.uncoveredLineNumbers.size());
    if (summary.totalExecutableLines > 0) {
        summary.coveragePercent =
            100.0 * static_cast<double>(summary.coveredLines) /
            static_cast<double>(summary.totalExecutableLines);
    }

    for (auto &hot : allHits) {
        if (summary.totalMicros > 0) {
            hot.sharePercent = 100.0 * static_cast<double>(hot.totalMicros) /
                               static_cast<double>(summary.totalMicros);
        } else if (summary.totalHits > 0) {
            hot.sharePercent = 100.0 * static_cast<double>(hot.hitCount) /
                               static_cast<double>(summary.totalHits);
        }
    }
    std::sort(allHits.begin(), allHits.end(), [](const RoutineHotLine &a, const RoutineHotLine &b) {
        if (a.totalMicros != b.totalMicros)
            return a.totalMicros > b.totalMicros;
        if (a.hitCount != b.hitCount)
            return a.hitCount > b.hitCount;
        return a.line < b.line;
    });
    const int cap = maxHotLines > 0 ? qMin(maxHotLines, int(allHits.size())) : int(allHits.size());
    summary.hotLines.reserve(cap);
    for (int i = 0; i < cap; ++i)
        summary.hotLines.push_back(allHits.at(i));

    return summary;
}

QString formatRoutineCoverageReport(const RoutineCoverageSummary &summary) {
    QStringList lines;
    const QString qualified = summary.schema.isEmpty()
                                  ? summary.routine
                                  : (summary.schema + QLatin1Char('.') + summary.routine);
    lines << quesail::trText(QStringLiteral("存储过程覆盖率：%1")).arg(qualified);
    lines << quesail::trText(QStringLiteral("可执行行：%1 · 已覆盖：%2 · 未覆盖：%3 · 覆盖率：%4%"))
                 .arg(summary.totalExecutableLines)
                 .arg(summary.coveredLines)
                 .arg(summary.uncoveredLines)
                 .arg(QString::number(summary.coveragePercent, 'f', 1));
    if (!summary.uncoveredLineNumbers.isEmpty()) {
        QStringList uncovered;
        for (int ln : summary.uncoveredLineNumbers)
            uncovered << QString::number(ln);
        lines << quesail::trText(QStringLiteral("未覆盖行：%1")).arg(uncovered.join(QStringLiteral(", ")));
    }
    if (!summary.hotLines.isEmpty()) {
        lines << quesail::trText(QStringLiteral("热点行（Top %1）：")).arg(int(summary.hotLines.size()));
        for (const auto &hot : summary.hotLines) {
            lines << quesail::trText(QStringLiteral("  第 %1 行 · 命中 %2 次 · %3 us (%4%)"))
                         .arg(hot.line)
                         .arg(hot.hitCount)
                         .arg(hot.totalMicros)
                         .arg(QString::number(hot.sharePercent, 'f', 1));
        }
    }
    return lines.join(QLatin1Char('\n'));
}

QByteArray exportRoutineCoverageLcov(const RoutineCoverageSummary &summary,
                                     const QString &sourceFile) {
    QStringList lines;
    const QString testName = summary.routine.isEmpty() ? QStringLiteral("routine") : summary.routine;
    const QString sf = !sourceFile.trimmed().isEmpty()
                           ? sourceFile.trimmed()
                           : (!summary.sourceKey.trimmed().isEmpty()
                                  ? summary.sourceKey.trimmed()
                                  : (testName + QStringLiteral(".sql")));
    lines << (QStringLiteral("TN:") + testName);
    lines << (QStringLiteral("SF:") + sf);

    QVector<int> allLines;
    allLines.reserve(summary.coveredLines + summary.uncoveredLines);
    for (int ln : summary.coveredLineNumbers)
        allLines.push_back(ln);
    for (int ln : summary.uncoveredLineNumbers)
        allLines.push_back(ln);
    std::sort(allLines.begin(), allLines.end());

    for (int ln : allLines) {
        const int hits = summary.lineHits.value(ln, 0);
        lines << QStringLiteral("DA:%1,%2").arg(ln).arg(hits);
    }
    lines << QStringLiteral("LF:%1").arg(summary.totalExecutableLines);
    lines << QStringLiteral("LH:%1").arg(summary.coveredLines);
    lines << QStringLiteral("end_of_record");
    return (lines.join(QLatin1Char('\n')) + QLatin1Char('\n')).toUtf8();
}

QByteArray exportRoutineCoverageJson(const RoutineCoverageSummary &summary) {
    QJsonObject obj;
    obj.insert(QStringLiteral("routine"), summary.routine);
    obj.insert(QStringLiteral("schema"), summary.schema);
    obj.insert(QStringLiteral("sourceKey"), summary.sourceKey);
    obj.insert(QStringLiteral("totalExecutableLines"), summary.totalExecutableLines);
    obj.insert(QStringLiteral("coveredLines"), summary.coveredLines);
    obj.insert(QStringLiteral("uncoveredLines"), summary.uncoveredLines);
    obj.insert(QStringLiteral("coveragePercent"), summary.coveragePercent);
    obj.insert(QStringLiteral("totalHits"), static_cast<double>(summary.totalHits));
    obj.insert(QStringLiteral("totalMicros"), static_cast<double>(summary.totalMicros));

    QJsonArray covered;
    for (int ln : summary.coveredLineNumbers)
        covered.append(ln);
    obj.insert(QStringLiteral("coveredLineNumbers"), covered);

    QJsonArray uncovered;
    for (int ln : summary.uncoveredLineNumbers)
        uncovered.append(ln);
    obj.insert(QStringLiteral("uncoveredLineNumbers"), uncovered);

    QJsonArray hotArr;
    for (const auto &hot : summary.hotLines) {
        QJsonObject h;
        h.insert(QStringLiteral("line"), hot.line);
        h.insert(QStringLiteral("hitCount"), hot.hitCount);
        h.insert(QStringLiteral("totalMicros"), static_cast<double>(hot.totalMicros));
        h.insert(QStringLiteral("sharePercent"), hot.sharePercent);
        hotArr.append(h);
    }
    obj.insert(QStringLiteral("hotLines"), hotArr);
    return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

} // namespace quesail
