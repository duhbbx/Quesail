// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/object_management.hpp"

namespace quesail {

bool isCassandraExtendedFolder(const QString &kind);
bool isCassandraExtendedObject(const QString &kind);
void appendCassandraSchemaFolders(const CatalogNode &parent, QVector<CatalogNode> &out);
CatalogResult loadCassandraExtendedCatalog(Database &db, const ConnectionProfile &profile,
                                           const CatalogNode &parent, const Cancellation &cancel);
CatalogObjectDetails readCassandraObjectDetails(Database &db, const ConnectionProfile &profile,
                                                const CatalogNode &node, const Cancellation &cancel);
void enrichCassandraTableProperties(const QJsonObject &entry,
                                    QVector<QPair<QString, QString>> &props);
void enrichCassandraTableProperties(Database &db, const CatalogNode &node,
                                    QVector<QPair<QString, QString>> &props,
                                    const Cancellation &cancel);

} // namespace quesail
