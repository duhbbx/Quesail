// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/duckdb_ops.hpp"
#include "quesail/metadata_cache.hpp"
#include <QPair>
#include <QString>
#include <QVector>

namespace quesail {

// Returns a SQL expression evaluating to the target DuckDB catalog name.
// If nodeDatabase is empty or looks like a filesystem path (single-file profile),
// falls back to current_database().
QString duckDbCatalogExpr(const QString &nodeDatabase);

QString buildDuckDbAttachSql(const DuckDbAttachSpec &spec);
QString buildDuckDbDetachSql(const QString &alias);
void appendDuckDbAttachedMetadata(Database &db, const ConnectionProfile &profile,
                                  MetadataSnapshot &out, const Cancellation &cancel);

void loadDuckDbConnectionCatalog(Database &db, const CatalogNode &parent, CatalogResult &out,
                                 const Cancellation &cancel);
void loadDuckDbDatabaseSchemas(Database &db, const CatalogNode &parent, CatalogResult &out,
                               const Cancellation &cancel);
void loadDuckDbSchemaViews(Database &db, const CatalogNode &parent, CatalogResult &out,
                           const Cancellation &cancel);

QVector<QPair<QString, QString>> listDuckDbInvalidViews(Database &db, const QString &databaseName,
                                                        const Cancellation &cancel);

} // namespace quesail
