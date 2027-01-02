// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "debugger.hpp"
#include <QSet>
#include <QString>
#include <QVector>

namespace quesail {

struct WhyNotStep {
    QString predicate;
    QString substitutedSql;
    QString error;
    qint64 remainingRows = -1;
    qint64 droppedRows = 0;
    bool isCulprit = false;
};

struct WhyNotReport {
    QString sourceStatement;
    QString fromClause;
    QString summary;
    QString error;
    QVector<WhyNotStep> steps;
};

struct DynamicSliceResult {
    QString variableName;
    QSet<int> writeLines;
    QSet<int> readLines;
    QVector<int> changedSteps;
};

// Bounded lexical statement extraction, variable substitution, and predicate
// splitting helpers for paused-state debugging diagnostics.
// Not a complete SQL parser.
QString extractDebugStatementAtLine(const QString &routineSql, int targetLine,
                                    DatabaseKind driver);

QString substituteDebugVariablesInSql(const QString &sql,
                                      const QVector<DebugVariable> &variables,
                                      DatabaseKind driver);

QVector<QString> splitTopLevelAndPredicates(const QString &whereClause,
                                            DatabaseKind driver);

// Executes strictly read-only bounded COUNT(*) funnel queries to pinpoint
// which WHERE predicate dropped matching rows.
WhyNotReport diagnoseWhyNot(Database &db, const ConnectionProfile &profile,
                            const QString &defaultSchema,
                            const QString &statementSql,
                            const QVector<DebugVariable> &variables,
                            const Cancellation &cancel);

// Computes executed read/write source lines and timeline change indices for a
// variable.
DynamicSliceResult computeDynamicVariableSlice(
    const QString &routineSql, DatabaseKind driver, const QString &variableName,
    const QVector<DebugSnapshot> &timelineSteps);

// Formats a logpoint template by substituting {varName} placeholders
// case-insensitively from variables (unmatched placeholders remain intact).
QString formatDebugLogpoint(const QString &templateText,
                            const QVector<DebugVariable> &variables);

// Formats a standardized logpoint output line with line number prefix.
QString formatDebugLogpointLine(int line, const QString &templateText,
                                const QVector<DebugVariable> &variables);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::WhyNotReport)
