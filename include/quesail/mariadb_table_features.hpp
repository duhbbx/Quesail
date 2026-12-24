// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <QString>
#include <QStringList>

namespace quesail {

enum class MariaDbSpecialEngine {
    S3,
    ConnectCsv,
    ConnectJson,
    Spider
};

QString buildMariaDbSystemVersioningTableDdl(const QString &schema,
                                             const QString &tableName,
                                             const QString &columnsDdl,
                                             const QString &rowStartCol = {},
                                             const QString &rowEndCol = {},
                                             const QString &partitionClause = {});

QString buildMariaDbSystemTimePartitionClause(const QString &mode,
                                              int intervalValue,
                                              const QString &intervalUnit = QStringLiteral("MONTH"),
                                              int partitionCount = 0);

QString buildMariaDbApplicationPeriodDdl(const QString &schema,
                                         const QString &tableName,
                                         const QString &periodName,
                                         const QString &startCol,
                                         const QString &endCol,
                                         const QStringList &pkCols,
                                         bool withoutOverlaps = true);

QString buildMariaDbForPortionOfSql(const QString &schema,
                                    const QString &tableName,
                                    const QString &periodName,
                                    const QString &fromVal,
                                    const QString &toVal,
                                    bool isDelete,
                                    const QString &setClause = {},
                                    const QString &whereClause = {});

QString buildMariaDbVectorColumnAndIndexSql(const QString &schema,
                                            const QString &tableName,
                                            const QString &colName,
                                            int dimensions,
                                            const QString &indexName = {},
                                            const QString &distanceMetric = QStringLiteral("cosine"),
                                            int mParam = 6);

QString buildMariaDbVectorSearchSql(const QString &schema,
                                    const QString &tableName,
                                    const QString &colName,
                                    const QString &queryVectorText,
                                    const QString &distanceMetric = QStringLiteral("cosine"),
                                    int limit = 10);

QString buildMariaDbTableStorageOptionsSql(const QString &schema,
                                           const QString &tableName,
                                           bool encrypted,
                                           int encryptionKeyId,
                                           bool pageCompressed,
                                           int compressionLevel = 6);

QString buildMariaDbColumnAttributesDdl(const QString &colName,
                                        const QString &colType,
                                        bool invisible,
                                        bool compressed,
                                        const QString &sequenceDefaultName = {});

QString buildMariaDbSpecialEngineTableSql(MariaDbSpecialEngine kind,
                                          const QString &schema,
                                          const QString &tableName,
                                          const QString &param1,
                                          const QString &param2 = {});

QString buildMariaDbFlashbackCommand(const QStringList &binlogPaths,
                                     const QString &database,
                                     const QString &tableName,
                                     const QString &startDatetime,
                                     const QString &stopDatetime,
                                     const QString &outputPath);

QString buildMariaDbMdlLocksQuerySql();

} // namespace quesail
