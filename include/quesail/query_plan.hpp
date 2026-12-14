#pragma once
#include "database.hpp"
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
}
