// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include <QMetaType>
#include <QString>
#include <QVector>

namespace quesail {
// A catalog identity that participates in a dependency edge. A trigger keeps
// its parent relation in container so same-named triggers on different tables
// stay distinct.
struct CatalogDependencyObject {
    QString kind, database, schema, object, container, detail;
    bool operator==(const CatalogDependencyObject &other) const {
        return kind == other.kind && database == other.database && schema == other.schema &&
               object == other.object && container == other.container;
    }
    bool operator!=(const CatalogDependencyObject &other) const { return !(*this == other); }
};

// "dependent" uses "referenced". The arrow in the UI points at the referenced
// object.
struct CatalogDependencyEdge {
    CatalogDependencyObject dependent, referenced;
};

struct CatalogDependencyResult {
    QVector<CatalogDependencyEdge> edges;
    bool metadata = false, truncated = false, cancelled = false;
    QString warning, error;
};

// Object kinds whose direct dependencies and dependents can be browsed.
bool supportsObjectDependencies(DatabaseKind, const QString &kind);
// True when the driver can enumerate a database-wide dependency graph.
bool supportsDependencyGraph(DatabaseKind);
QString catalogDependencyObjectLabel(const CatalogDependencyObject &);
QString catalogDependencyLocation(const CatalogDependencyObject &);
bool catalogDependencyMatches(const CatalogDependencyObject &object,
                              const CatalogDependencyObject &focus);
bool isDependencySystemSchema(DatabaseKind driver, const QString &schema);
bool isDependencySystemObject(DatabaseKind driver, const CatalogDependencyObject &object);
QString dependencyPostgresSystemSchemaSql(DatabaseKind driver, const QString &column);
QString dependencyOracleSystemOwnerSql(DatabaseKind driver, const QString &column);
// Reads the direct dependencies and dependents of one object, or the complete
// dependency graph of its database when completeGraph is true.
CatalogDependencyResult readCatalogDependencies(Database &, const ConnectionProfile &,
                                                const CatalogNode &, bool completeGraph,
                                                const Cancellation &);

struct CatalogDependencyReference {
    QString database, schema, object;
    bool functionCall = false, procedureCall = false;
};
// Lexical relation reference extraction used as the fallback when a database
// has no dependency catalog. It is deliberately conservative and is not a
// complete SQL parser.
QVector<CatalogDependencyReference> extractCatalogDependencyReferences(
    const QString &sql, DatabaseKind, const QString &defaultSchema = {});
QString formatHumanReadableDependencyKind(const QString &rawKindCode);
} // namespace quesail

Q_DECLARE_METATYPE(quesail::CatalogDependencyObject)
Q_DECLARE_METATYPE(quesail::CatalogDependencyEdge)
Q_DECLARE_METATYPE(quesail::CatalogDependencyResult)
