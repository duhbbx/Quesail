// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database.hpp"
#include "migration_scale.hpp"
#include "migration_sharding.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct StagedObjectFile {
    QString chunkId;
    QString localPath;
    QString remoteUri;
    qint64 rowCount = 0;
    qint64 byteSize = 0;
    QString format;
};

struct ObjectStageLoadPlan {
    bool nativeSupported = false;
    QString engineLabel;
    QString loadSql;
    QString notes;
};

/**
 * Builds canonical object-storage URIs (s3://, oss://, file://) for sharded
 * staging files.
 */
QString buildObjectStageUri(const ObjectStorageStageOptions &opts,
                            const QString &taskId,
                            const QString &tableName,
                            const QString &chunkId);

/**
 * Exports a single shard's rows into a local staging file (CSV or JSONL) using
 * streaming reads and bounded memory.
 */
StagedObjectFile writeShardStagingFile(Database &srcDb,
                                       const ConnectionProfile &source,
                                       const CatalogNode &srcTableNode,
                                       const MigrationShard &shard,
                                       const QStringList &srcQuotedCols,
                                       const QString &outputDir,
                                       const QString &format = QStringLiteral("csv"),
                                       const Cancellation &cancel = cancellation());

/**
 * Generates native parallel bulk-load DDL/SQL pulling staged files directly
 * into analytical/cloud/relational engines (DuckDB, PostgreSQL, ClickHouse,
 * Doris/StarRocks, Snowflake, MySQL).
 */
ObjectStageLoadPlan buildObjectStageLoadSql(DatabaseKind targetKind,
                                            const QString &qualifiedTargetTable,
                                            const QStringList &quotedColumns,
                                            const QString &stageUri,
                                            const ObjectStorageStageOptions &opts);

} // namespace quesail
