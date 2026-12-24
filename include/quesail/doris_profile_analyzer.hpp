// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/types.hpp"

#include <QString>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// 1. Explain & Query Profile SQL Builders
// ---------------------------------------------------------------------------

enum class DorisExplainMode {
    Normal,
    Verbose,
    Graph,
    Analyze
};

QString buildDorisExplainSql(const QString &sql, DorisExplainMode mode = DorisExplainMode::Normal);
QString buildDorisShowQueryProfileSql(const QString &queryId = {});
QString buildDorisEnableProfileSessionSql(bool enable);

// ---------------------------------------------------------------------------
// 2. Query Profile List Parser
// ---------------------------------------------------------------------------

struct DorisQueryProfileSummary {
    QString queryId;
    QString user;
    QString defaultDb;
    QString sqlStmt;
    QString queryState;
    QString startTime;
    QString endTime;
    QString totalTimeMs;
};

QVector<DorisQueryProfileSummary> parseDorisQueryProfileList(const QueryResult &result);

// ---------------------------------------------------------------------------
// 3. Explain / Profile Operator & Diagnostics Analyzer
// ---------------------------------------------------------------------------

struct DorisProfileOperator {
    QString id;
    QString name;
    QString fragment;
    double timeMs = 0.0;
    double timePct = 0.0;
    qint64 rowsReturned = 0;
    qint64 rowsRead = 0;
    QString bytesRead;
    int partitionsSelected = 0;
    int partitionsTotal = 0;
    int tabletsSelected = 0;
    int tabletsTotal = 0;
    QString joinDistribution;
    QString detail;
};

struct DorisProfileDiagnostic {
    QString severity; // "critical", "warning", "info"
    QString code;
    QString title;
    QString detail;
    QString suggestion;
};

struct DorisProfileReport {
    QVector<DorisProfileOperator> operators;
    QVector<DorisProfileDiagnostic> diagnostics;
    double totalTimeMs = 0.0;
    qint64 totalRowsRead = 0;
    bool hasMvRewrite = false;
    bool hasBroadcastJoin = false;
    double beSkewRatio = 1.0;
    QString summaryText;
};

DorisProfileReport analyzeDorisExplainOrProfileText(const QString &rawText);

} // namespace quesail
