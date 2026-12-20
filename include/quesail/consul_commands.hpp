// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include <QJsonObject>

namespace quesail {

struct ConsulKvRequest {
    QByteArray method, path, body;
    QString operation, key;
    bool writes = false;
    bool explicitScope = false;
};

bool isConsulKvMutation(const QString& operation);
ConsulKvRequest consulKvRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeConsulKv(const ConsulKvRequest&, int status, const QByteArray&, QueryLimits, const Cancellation&);
QJsonObject consulKvCommand(const CatalogNode&);
CatalogResult consulKvCatalog(Database&, const CatalogNode&, const Cancellation&);
bool extractConsulStructuredJsonPayload(const QString& rawText, QJsonValue* outStructured = nullptr);

}
