// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "database.hpp"
#include <QJsonObject>
namespace quesail {
bool supportsExplainStatement(DatabaseKind kind, const QString &firstKeyword,
                              const QString &secondKeyword = {});
// Estimated plan in an isolated session; never runs the submitted DML.
QueryResult readQueryPlan(const ConnectionProfile&,const QString&,QueryLimits,const Cancellation&,const std::function<void()>& connected={},const QString& schema={},PlanRequestTrace* trace=nullptr,const BoundQueryStatement* binding=nullptr);

struct LiveExplainRequest {
    ConnectionProfile profile;
    QString sql;
    QString schema;
    bool analyze = true;
    QueryLimits limits{10000, 1024 * 1024, 4 * 1024 * 1024};
};
struct LiveExplainResponse {
    bool ok = false;
    bool cancelled = false;
    bool usedAnalyze = false;
    QString planText;
    QString issuedCommand;
    QString error;
    qint64 elapsedMs = 0;
};
// Executes EXPLAIN ANALYZE on read-only queries inside an isolated rolled-back
// transaction, or falls back to safe estimated EXPLAIN for DML/older servers.
LiveExplainResponse runLiveExplainForCalibration(
    const LiveExplainRequest &request,
    const Cancellation &cancel);
struct TrinoExplainAnalyzeSummary {
    bool valid = false;
    QString fragmentCount;
    QString cpuTime;
    QString wallTime;
    QString outputRows;
};
TrinoExplainAnalyzeSummary parseTrinoExplainAnalyzeSummary(const QString &planText);
QString buildDialectExplainSql(DatabaseKind kind,
                               const QString &sql,
                               bool analyze = false,
                               bool genericPlan = false,
                               int pgMajorVersion = 16);
QJsonObject buildMongoExplainCommand(const QString &collection,
                                     const QJsonObject &filter,
                                     const QString &verbosity = QStringLiteral("executionStats"));

bool statementSupportsExecutionPlan(DatabaseKind kind, const QString &sql);
QStringList extractTopLevelCteNamesFromExplainOrQuery(const QString &sql);
double computeExplainGraphZoomScale(double currentScale,
                                    double factor,
                                    double minScale = 0.25,
                                    double maxScale = 3.0);
}
