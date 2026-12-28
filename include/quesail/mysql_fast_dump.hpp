// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "database.hpp"
#include "database_types.hpp"

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <functional>
#include <memory>

class QIODevice;

namespace quesail {

struct MysqlFastDumpOptions {
    bool includeStructure = true;
    bool includeData = true;
    bool includeIndexes = true;
    bool includeConstraints = true;
    bool includeTriggers = true;
    bool includeViews = true;
    bool includeRoutines = true;
    bool includeEvents = true;
    bool includePartitions = true;
    bool cycleFreeOrder = true;
    bool addDropStatements = false;
    bool omitSchemaQualifier = false;
    int parallelism = 6;
    int maxRowsPerInsert = 500;
    int maxBytesPerInsert = 256 * 1024;
    int dataPageRows = 4000;
    qint64 dataPageMaxBytes = 32LL * 1024 * 1024;
    QStringList includeTablePatterns;
    QStringList excludeTablePatterns;
    QString globalWhereClause;
    QMap<QString, QString> tableWhereClauses;
    // Optional per-table partition filter (key: "table" or "db.table", value: partition names).
    QMap<QString, QStringList> tablePartitions;
    // Optional factory for worker connections (used for parallel table export or tests).
    std::function<std::unique_ptr<Database>()> connectionFactory;
    // Optional progress callback (invoked from worker threads under mutex).
    std::function<void(int doneObjects, int totalObjects, const QString& phase)> onProgress;
};

bool usesFastMysqlDump(DatabaseKind kind);
bool isLoopbackHost(const QString& host);
QString mysqlQuoteIdentifier(const QString& ident);
bool isMysqlNumericDataType(const QString& dataType);
bool isMysqlIntegerDataType(const QString& dataType);
bool isMysqlBinaryDataType(const QString& dataType);
bool isMysqlBitDataType(const QString& dataType);
bool isMysqlGeometryDataType(const QString& dataType);
bool isMysqlGeneratedColumnExtra(const QString& extra);
QByteArray stripMysqlCreateTablePartitionClause(const QByteArray& createTableSql);

QByteArray formatMysqlSqlLiteral(const QVariant& value,
                                 const QString& columnDataType,
                                 bool isBinaryType = false);

void writeMysqlFastDumpSql(Database& metadataDb,
                           const QString& databaseName,
                           QIODevice& output,
                           const TaskContext& task,
                           const MysqlFastDumpOptions& options = {});

void writeMysqlFastDumpSql(const ConnectionProfile& profile,
                           const QString& databaseName,
                           QIODevice& output,
                           const TaskContext& task,
                           const MysqlFastDumpOptions& options = {});

QString exportMysqlFastDumpSql(const ConnectionProfile& profile,
                               const QString& databaseName,
                               const QString& destination,
                               const TaskContext& task,
                               const MysqlFastDumpOptions& options = {},
                               bool overwrite = false);

} // namespace quesail
