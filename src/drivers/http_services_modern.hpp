// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/http_services.hpp"
#include <QByteArray>
#include <QVector>
#include <memory>

namespace quesail {

const QVector<HttpServiceInfo> &modernHttpServiceInfos();
bool validateModernHttpService(const ConnectionProfile &profile);
std::unique_ptr<Database> tryConnectModernHttpService(const ConnectionProfile &profile);

// Reusable parsers for unit testing.
QueryResult parseSurrealSqlResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parsePineconeQueryResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parseTypesenseSearchResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parseArangoCursorResponse(const QByteArray &json, const QueryLimits &limits, bool *hasMoreOut = nullptr, QString *cursorIdOut = nullptr);
QueryResult parseHugeGraphGremlinResponse(const QByteArray &json, const QueryLimits &limits);
QueryResult parseVaultKvDataResponse(const QByteArray &json);

} // namespace quesail
