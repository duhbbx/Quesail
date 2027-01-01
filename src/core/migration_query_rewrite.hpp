// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_engine.hpp"
#include "quesail/table_design.hpp"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>

namespace quesail {
namespace migration_qrw {

/**
 * Ensures schema-global case-insensitive uniqueness for foreign key constraint names
 * on targets where constraintNamesCaseSensitive == false (e.g. MySQL / InnoDB family).
 * Appends _2, _3, ... (truncating the base name to maxIdentLength) when a collision occurs.
 */
void disambiguateForeignKeyName(TableObject &tobj,
                                const QString &targetSchema,
                                DatabaseKind targetKind,
                                QHash<QString, QSet<QString>> &seenBySchema,
                                QStringList &notes,
                                DdlConversionStatus &status,
                                bool manuallyEdited);

/**
 * Disambiguates all foreign key names across an entire MigrationTaskPlan in deterministic order.
 */
void disambiguatePlanForeignKeyNames(MigrationTaskPlan &plan, DatabaseKind targetKind);

/**
 * Reserves a relation/table name inside the schema-scoped index namespace so generated
 * or renamed indexes cannot collide with tables/views in engines sharing pg_class / schema namespaces.
 */
void seedSchemaIndexNamespace(const QString &targetSchema,
                              const QString &relationName,
                              QHash<QString, QSet<QString>> &seenBySchema);

/**
 * Ensures schema-global uniqueness for secondary index names on targets where index names
 * are scoped to the schema rather than the table (e.g. PostgreSQL, openGauss/Gauss, Oracle, Dameng, SQLite).
 */
void disambiguateIndexName(TableObject &tobj,
                           const QString &tableName,
                           const QString &targetSchema,
                           DatabaseKind targetKind,
                           QHash<QString, QSet<QString>> &seenBySchema,
                           QStringList &notes);

/**
 * Rewrites Oracle/Dameng hierarchical queries (START WITH ... CONNECT BY [NOCYCLE] PRIOR ...)
 * including LEVEL and SYS_CONNECT_BY_PATH(...) into ANSI WITH RECURSIVE CTEs for targets
 * that lack native CONNECT BY support.
 */
QString rewriteConnectByToRecursiveCte(const QString &querySql,
                                       DatabaseKind sourceKind,
                                       DatabaseKind targetKind,
                                       QStringList &notes,
                                       DdlConversionStatus &status);

/**
 * True when a view query has already been rewritten to standard ANSI SQL (WITH RECURSIVE,
 * no remaining CONNECT BY / SYS_CONNECT_BY_PATH) and the target supports ANSI CTE + NTILE.
 */
bool canEmitLoweredHierarchicalView(const QString &normalizedQuery, DatabaseKind targetKind);

} // namespace migration_qrw
} // namespace quesail
