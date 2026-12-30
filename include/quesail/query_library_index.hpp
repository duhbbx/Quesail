// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "query_snippets.hpp"

#include <QString>
#include <QVector>
#include <functional>

namespace quesail {

struct QueryLibraryScope {
    QString profileId;
    QString database;
    QString schema;
};

struct QueryLibraryEntry {
    QString id;           // stable UUID
    QString name;         // display name without ".sql"
    QString relativePath; // relative to "<workspace>/queries/", e.g. "files/orders.sql" or "<sha256>/orders.sql"
    QString profileId;    // mutable bound connection profile ID (empty = unbound/orphan)
    QString database;     // mutable bound database name
    QString schema;       // mutable bound schema name
    QString groupId;      // optional QuerySnippetGroup ID
    QString createdAt;    // ISO-8601 UTC timestamp
    QString updatedAt;    // ISO-8601 UTC timestamp
};

struct QueryLibraryIndex {
    QVector<QueryLibraryEntry> entries;

    const QueryLibraryEntry *findById(const QString &id) const;
    const QueryLibraryEntry *findByRelativePath(const QString &relPath) const;
    const QueryLibraryEntry *findByScopeAndName(const QString &profileId,
                                                const QString &database,
                                                const QString &schema,
                                                const QString &name) const;
};

// Human-readable directory for newly saved query files: "<workspace>/queries/files".
QString queryLibraryFilesDirectory(const QString &workspace);

// Validates and resolves a relative path inside "<workspace>/queries/". Returns empty if unsafe.
QString resolveQueryLibraryFilePath(const QString &workspace, const QString &relativePath);

// Computes a unique relative path under "files/<name>.sql" (adding "-2", "-3", ... if taken on disk).
QString allocateQueryLibraryFilePath(const QString &workspace, const QString &desiredFileName);

// Loads the persisted index from LocalStore ("query-library-index").
QueryLibraryIndex loadQueryLibraryIndex(const QString &storePath);

// Atomically updates the persisted index inside a LocalStore transaction.
void updateQueryLibraryIndex(const QString &storePath,
                             const std::function<void(QueryLibraryIndex &)> &change);

// Reconciles disk files under "<workspace>/queries/" (both "files/" and legacy "<sha256>/" dirs)
// with the SQLite index. Existing bindings are preserved; unknown legacy folders become unbound.
// Writes to LocalStore only when changes are detected.
QueryLibraryIndex syncQueryLibraryIndex(const QString &workspace,
                                        const QString &storePath,
                                        const QVector<QueryLibraryScope> &knownScopes,
                                        const QVector<QueryFileGroup> &legacyFileGroups = {});

// Inserts or updates an indexed entry by relativePath and returns the stored entry.
QueryLibraryEntry registerQueryLibraryFile(const QString &workspace,
                                           const QString &storePath,
                                           const QString &name,
                                           const QString &relativePath,
                                           const QueryLibraryScope &scope,
                                           const QString &groupId = {});

// Syncs and returns all indexed entries bound to the given (profileId, database, schema).
QVector<QueryLibraryEntry> listIndexedQueriesForScope(const QString &workspace,
                                                      const QString &storePath,
                                                      const QueryLibraryScope &scope,
                                                      const QVector<QueryFileGroup> &legacyFileGroups = {});

// Resolves a saved query's absolute file path by bound scope and name (or "<name>.sql"),
// falling back to the legacy hash directory if not present in the index.
QString findSavedQueryFilePath(const QString &workspace,
                               const QString &storePath,
                               const QString &profileId,
                               const QString &database,
                               const QString &schema,
                               const QString &nameOrFileName);

} // namespace quesail
