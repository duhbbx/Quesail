// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QJsonObject>

namespace quesail {
constexpr bool supportsSearchIndexManagement(DatabaseKind kind) {
    return isSearchService(kind) || kind == DatabaseKind::Solr || kind == DatabaseKind::Meilisearch;
}

struct SearchIndexChange {
    QByteArray method, path, body;
    QString name, expectedUuid;
};

struct SearchHttpRequest {
    QByteArray method, path, contentType, body;
    QString target, expectedUuid;
    bool writes = false;
    bool refreshesCatalog = false;
};

QByteArray searchServiceAuthorization(const QString& user, const QString& password);
bool isSearchIndexChange(const QString& operation);
bool isSearchCatalogChange(const QString& operation);
bool isSearchManagementOperation(const QString& operation);
SearchIndexChange searchIndexChange(DatabaseKind, bool readOnly, const QJsonObject&);
SearchHttpRequest searchManagementRequest(DatabaseKind, bool readOnly, const QJsonObject&);
QString searchIndexUuid(const QString& name, const QJsonObject& settings);
}
