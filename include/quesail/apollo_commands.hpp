// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QVector>

namespace quesail {

struct ApolloRequest {
    QByteArray method;
    QByteArray path;
    QByteArray body;
    QByteArray contentType;
    QString operation;
    bool writes = false;
    QString appId;
    QString env;
    QString cluster;
    QString namespaceName;
    QString key;
    QString releaseId;
    int page = 0;
};

struct ApolloCommandTemplate {
    QString label;
    QJsonObject command;
    bool writes = false;
};

bool apolloWriteOperation(const QString &operation);
ApolloRequest apolloCommand(const QJsonObject &command);
ApolloRequest apolloCommand(const ConnectionProfile &profile, const QJsonObject &command);
QueryResult apolloReadResult(const ApolloRequest &request,
                             const QByteArray &body,
                             int status = 200,
                             QueryLimits limits = {4096, 8 * 1024 * 1024, 65536},
                             const Cancellation &cancel = {});
QJsonObject apolloNodeCommand(const CatalogNode &node, bool definition = false);
QJsonObject apolloMutationCommand(const QString &operation,
                                  const QString &appId,
                                  const QString &env,
                                  const QString &cluster,
                                  const QString &namespaceName,
                                  const QJsonObject &params = {});
QVector<ApolloCommandTemplate> apolloTemplates(const CatalogNode &node);
CatalogResult apolloCatalog(Database &service,
                            const ConnectionProfile &profile,
                            const CatalogNode &parent,
                            const Cancellation &cancel);

} // namespace quesail
