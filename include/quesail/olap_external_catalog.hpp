// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct CatalogNode;

/**
 * @brief Parsed Doris / SelectDB / StarRocks catalog + database pair.
 *
 * Internal catalogs ("internal" for Doris/SelectDB, "default_catalog" for StarRocks)
 * normalize to an empty @ref catalog string so existing two-part internal callers
 * continue to behave identically.
 */
struct OlapCatalogDatabaseRef {
    QString catalog;
    QString database;
};

/**
 * @brief Specification for creating an external Catalog on Doris / SelectDB / StarRocks.
 */
struct OlapCreateCatalogSpec {
    QString name;
    QString catalogType;
    QString comment;
    QVector<QPair<QString, QString>> properties;
    bool ifNotExists = true;
};

QString olapDefaultInternalCatalogName(DatabaseKind kind);
bool isOlapInternalCatalogName(const QString &name);
bool isOlapExternalCatalogNodeKind(const QString &kind);

OlapCatalogDatabaseRef parseOlapCatalogDatabase(const QString &encoded);
QString encodeOlapCatalogDatabase(const QString &catalog, const QString &database);

QString olapCatalogName(const CatalogNode &node, const ConnectionProfile &profile = {});
QString olapQualifiedDatabaseName(const QString &catalog,
                                  const QString &database,
                                  DatabaseKind kind);
QString olapQualifiedTableName(const QString &catalog,
                               const QString &database,
                               const QString &table,
                               DatabaseKind kind);

ConnectionProfile scopeOlapCatalogDatabase(ConnectionProfile profile, const CatalogNode &node);

QString buildOlapSwitchCatalogSql(DatabaseKind kind, const QString &catalog);
QString buildOlapUseDatabaseSql(DatabaseKind kind,
                                const QString &catalog,
                                const QString &database);

QStringList validateOlapCreateCatalogSpec(const OlapCreateCatalogSpec &spec);
QString buildOlapCreateCatalogSql(DatabaseKind kind, const OlapCreateCatalogSpec &spec);
QString buildOlapDropCatalogSql(DatabaseKind kind, const QString &catalog, bool ifExists = false);
QString buildOlapRefreshCatalogSql(DatabaseKind kind, const QString &catalog);
QString buildOlapCreateDatabaseSql(DatabaseKind kind,
                                   const QString &catalog,
                                   const QString &database,
                                   bool ifNotExists = true);
QString buildOlapDropDatabaseSql(DatabaseKind kind,
                                 const QString &catalog,
                                 const QString &database,
                                 bool ifExists = false,
                                 bool force = false);

QVector<QPair<QString, QString>> olapCatalogPresetProperties(const QString &presetKey);

} // namespace quesail
