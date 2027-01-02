// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/query_trace.hpp"

#include <QString>
#include <QVariant>
#include <QVector>
#include <functional>

namespace quesail {

class Database;
struct ConnectionProfile;
struct QueryLimits;
struct QueryResult;
struct BoundQueryStatement;

struct SqlTraceInjectionResult {
    QString sql;
    QString traceId;
    QString spanId;
    QString traceparent;
    bool injected = false;
};

bool isSqlTraceContextEnvEnabled();
QString generateW3cTraceId();
QString generateW3cSpanId();

SqlTraceInjectionResult injectSqlTraceComment(const QString &sql,
                                                DatabaseKind driver,
                                                const SqlTraceContextConfig &config);

QueryResult executeStatementInstrumented(
    Database &db,
    const ConnectionProfile &profile,
    const QString &sqlText,
    const BoundQueryStatement *bound,
    bool isCompound,
    bool usePreview,
    bool useCursorPaging,
    const QueryLimits &limits,
    const QByteArray &pageCursor,
    const Cancellation &cancel,
    const std::function<void(const QueryResult &)> &preview,
    const std::function<void(const QueryResult &)> &flushPreview,
    const SqlTraceContextConfig *traceConfig,
    qint64 connectUs,
    bool sessionReused);

} // namespace quesail
