// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/estimated_plan.hpp"

#include <QJsonArray>
#include <QJsonObject>

namespace quesail {

struct CqlTraceResult {
    QueryResult result;
    QString traceId;
    QJsonObject session;
    QJsonArray events;
};

QueryResult encodeCassandraTracePlanResult(const CqlTraceResult &trace);
EstimatedPlan decodeCassandraTracePlan(DatabaseKind kind, const QueryResult &result,
                                       PlanParseLimits limits = {});

} // namespace quesail
