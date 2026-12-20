// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/database.hpp"
#include <QJsonObject>

namespace quesail {
bool supportsHttpDocumentEditor(DatabaseKind, const QString& nodeKind);
bool isHttpDocumentOperation(const QString& operation);
QJsonObject httpDocumentScope(DatabaseKind, const CatalogNode&);

struct HttpDocumentRequest {
    QByteArray method, path;
    QJsonObject body;
    QVector<QPair<QByteArray,QByteArray>> headers;
};

HttpDocumentRequest httpDocumentRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeHttpDocumentResult(DatabaseKind, const QJsonObject&, int status, const QByteArray& body, QueryLimits);

QJsonObject buildElasticsearchSearchBody(const QString& queryString,
                                         const QStringList& sourceFields = {},
                                         const QString& sortField = {},
                                         bool sortDescending = true,
                                         int from = 0,
                                         int size = 200);
struct EsShardProfileSummary {
    QString shardId;
    double queryTimeMs = 0.0;
    double rewriteTimeMs = 0.0;
    QString topQueryType;
};
QJsonObject enableElasticsearchSearchProfiling(QJsonObject searchBody);
QVector<EsShardProfileSummary> parseElasticsearchProfileShards(const QJsonObject& responseRoot);
}
