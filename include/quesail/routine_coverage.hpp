// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/debugger.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVector>

namespace quesail {

struct RoutineHotLine {
    int line = 0;
    int hitCount = 0;
    qint64 totalMicros = 0;
    double sharePercent = 0.0;
};

struct RoutineCoverageSummary {
    QString routine;
    QString schema;
    QString sourceKey;
    int totalExecutableLines = 0;
    int coveredLines = 0;
    int uncoveredLines = 0;
    double coveragePercent = 0.0;
    qint64 totalHits = 0;
    qint64 totalMicros = 0;
    QVector<int> coveredLineNumbers;
    QVector<int> uncoveredLineNumbers;
    QMap<int, int> lineHits;
    QVector<RoutineHotLine> hotLines;
};

RoutineCoverageSummary computeRoutineCoverage(const DebugSnapshot &snapshot,
                                              int maxHotLines = 10);

QString formatRoutineCoverageReport(const RoutineCoverageSummary &summary);

QByteArray exportRoutineCoverageLcov(const RoutineCoverageSummary &summary,
                                     const QString &sourceFile = QString());

QByteArray exportRoutineCoverageJson(const RoutineCoverageSummary &summary);

} // namespace quesail
