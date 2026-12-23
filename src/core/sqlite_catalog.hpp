// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sqlite_ops.hpp"
#include <QHash>
#include <QMap>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>

namespace quesail {

bool isSqliteVirtualShadowTable(const QString &tableName, const QSet<QString> &virtualBases);
QString detectSqliteVirtualModule(const QString &createSql);
void collectSqliteMetadataColumns(Database &db,
                                  const QString &schema,
                                  bool includeSystemObjects,
                                  const QMap<QPair<QString, QString>, int> &relations,
                                  QVector<MetadataObject> &objects,
                                  QHash<int, QVector<QPair<int, QString>>> &sqlitePks,
                                  bool &columnsComplete,
                                  const Cancellation &cancel);
QString validateSqliteView(Database &db,
                           const QString &schema,
                           const QString &viewName,
                           const Cancellation &cancel);
void validateSqliteTriggerNodes(Database &db,
                                const QString &schema,
                                QVector<CatalogNode> &nodes,
                                const QStringList &ddls,
                                const Cancellation &cancel);
QVector<SqliteInvalidObject> collectSqliteInvalidObjects(Database &db,
                                                         const QString &schema,
                                                         const Cancellation &cancel);
void loadSqliteConnectionDatabases(Database &db,
                                   const CatalogNode &parent,
                                   CatalogResult &out,
                                   const Cancellation &cancel);
void loadSqliteSchemaTables(Database &db,
                            const CatalogNode &parent,
                            int objectLimit,
                            CatalogResult &out,
                            const Cancellation &cancel);
void loadSqliteSchemaViews(Database &db,
                           const CatalogNode &parent,
                           int objectLimit,
                           CatalogResult &out,
                           const Cancellation &cancel);

} // namespace quesail
