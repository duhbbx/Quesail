// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/persistent_lineage_index.hpp"

#include <QString>
#include <QStringList>

namespace quesail {

/**
 * Coordinates persistent column-level lineage indexing across live database
 * metadata snapshots and local/Git SQL & MyBatis XML repositories.
 * Strictly Qt Core only (no Qt Widgets dependency).
 */
class RepoLineageCoordinator {
public:
    RepoLineageCoordinator() = default;

    void loadCacheIfPresent(const QString &cachePath);
    void saveCacheIfConfigured() const;

    sql::compiler::LineageScanStats indexMetadataSnapshot(const MetadataSnapshotPtr &snapshot,
                                                          DatabaseKind kind);

    sql::compiler::LineageScanStats indexGitRepository(
        const QString &directoryOrRepoRoot,
        DatabaseKind kind,
        const sql::compiler::WorkspaceScanOptions &options = sql::compiler::WorkspaceScanOptions{});

    sql::compiler::ColumnImpactGraphReport analyzeColumnChange(
        const QString &schema,
        const QString &table,
        const QString &column,
        sql::compiler::ColumnSchemaChangeKind changeKind,
        const QString &proposedNewName = QString()) const;

    bool applyCrossFileRename(const sql::compiler::WorkspaceRenamePlan &plan,
                              bool dryRun,
                              QStringList *modifiedFilesOut = nullptr,
                              QString *errorOut = nullptr) const;

    const QString &cachePath() const noexcept { return cachePath_; }
    const QString &repoRoot() const noexcept { return repoRoot_; }
    const sql::compiler::PersistentLineageIndex &index() const noexcept { return index_; }
    sql::compiler::PersistentLineageIndex &index() noexcept { return index_; }

    static QString defaultCachePath(const QString &cacheDir, const QString &scopeKey);

private:
    sql::compiler::PersistentLineageIndex index_;
    QString cachePath_;
    QString repoRoot_;
};

} // namespace quesail
