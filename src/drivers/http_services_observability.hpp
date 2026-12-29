// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/http_services.hpp"
#include <QByteArray>
#include <QVector>
#include <memory>

namespace quesail {

const QVector<HttpServiceInfo> &observabilityHttpServiceInfos();
bool isObservabilityTimeSeriesKind(DatabaseKind kind);
bool validateObservabilityHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> tryConnectObservabilityHttpService(const ConnectionProfile &profile);

// Reusable parsers for unit testing and UI chart mapping.
QueryResult parsePrometheusQueryResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parseLokiQueryResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parseVictoriaLogsNdjson(const QByteArray &ndjson, const QueryLimits &limits);
QueryResult parseKsqlResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parseIcebergTableMetadata(const QByteArray &json);

} // namespace quesail
