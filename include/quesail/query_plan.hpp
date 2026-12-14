#pragma once
#include "database.hpp"
#include <QJsonObject>
namespace quesail {
bool supportsExplainStatement(DatabaseKind kind, const QString &firstKeyword,
                              const QString &secondKeyword = {});
// Estimated plan in an isolated session; never runs the submitted DML.
QueryResult readQueryPlan(const ConnectionProfile&,const QString&,QueryLimits,const Cancellation&,const std::function<void()>& connected={},const QString& schema={},PlanRequestTrace* trace=nullptr,const BoundQueryStatement* binding=nullptr);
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
