// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/metadata_cache.hpp"
#include "quesail/sql/compiler/language_options.hpp"
#include "quesail/sql/compiler/workspace_index.hpp"
#include <QString>
#include <vector>

namespace quesail {

/**
 * SQLite WAL-backed persistent store for SqlWorkspaceStubIndex.
 * Stores document stubs incrementally by (content_hash, mtime_ns, byte_size)
 * and indexes symbol references for fast cross-workspace impact queries.
 */
class WorkspaceIndexSqliteStore {
public:
  explicit WorkspaceIndexSqliteStore(QString dbPath);

  static QString defaultPath(const QString &baseDir, const QString &scopeKey);
  const QString &path() const noexcept { return dbPath_; }

  bool save(const sql::compiler::SqlWorkspaceStubIndex &index,
            QString *errorOut = nullptr) const;
  bool load(sql::compiler::SqlWorkspaceStubIndex &index,
            QString *errorOut = nullptr) const;

  std::vector<sql::compiler::WorkspaceReferenceHit> queryReferences(
      const QString &objectName,
      const QString &columnName = {}) const;

private:
  QString dbPath_;
};

/**
 * Ingests live database View / MaterializedView / Procedure / Function / Package / Trigger
 * definitions from a MetadataSnapshot into the unified workspace symbol index.
 * Returns the number of object definitions ingested/updated.
 */
int ingestMetadataObjectsIntoWorkspaceIndex(
    sql::compiler::SqlWorkspaceStubIndex &index,
    const MetadataSnapshotPtr &metadata,
    sql::compiler::Dialect dialect,
    const QString &profileId,
    const sql::compiler::LanguageOptions &lang = {});

} // namespace quesail
