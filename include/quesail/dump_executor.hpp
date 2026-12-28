// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "dump_config.hpp"
#include "sql.hpp"

#include <QMap>
#include <functional>

namespace quesail {

enum class DumpStatementBucket {
    PreTables,
    Tables,
    Data,
    Indexes,
    Constraints,
    Views,
    Routines,
    Triggers,
    Grants,
    Other,
};

struct DumpSplitBuckets {
    QMap<DumpStatementBucket, QByteArray> sections;
    QByteArray combinedSql(bool cycleFreeOrder) const;
};

struct DumpExecutionResult {
    bool allSucceeded = true;
    bool cancelled = false;
    QVector<DumpTargetProgress> targetResults;
    QStringList allOutputFiles;
    QVector<int> failedTargetIndices;
};

QByteArray rewriteDumpStatementOmitQualifier(
    const QByteArray& statement,
    sql::Dialect dialect,
    const QString& sourceQualifier,
    bool* dropStatement = nullptr);

DumpSplitBuckets filterAndOrderDumpSql(
    const QByteArray& rawSql,
    sql::Dialect dialect,
    const DumpContentOptions& options,
    const QStringList& excludeTablePatterns = {},
    const QStringList& includeTablePatterns = {},
    const QString& sourceQualifier = {});

// Uses zlib when QUESAIL_DUMP_ZLIB is enabled; returns false if unavailable or failed.
bool compressGzipBytes(const QByteArray& input, int level, QByteArray* output, QString* error = nullptr);

QString resolveUniqueDumpOutputPath(const QString& desiredPath, bool overwrite);
QString resolveUniqueDumpDirectoryPath(const QString& desiredDirPath, bool overwrite);

QStringList writeDumpOutputFiles(
    const QString& basePath,
    const QByteArray& content,
    qint64 splitFileSizeMb,
    bool compress,
    int compressionLevel,
    bool overwrite,
    QString* error = nullptr);

QStringList writeSplitObjectDirectory(
    const QString& targetDirectory,
    const DumpSplitBuckets& buckets,
    const DumpContentOptions& options,
    bool compress,
    int compressionLevel,
    bool overwrite,
    QString* error = nullptr);

QStringList buildMysqlDumpCliArgs(
    const ConnectionProfile& profile,
    const DumpConfig& config,
    const DumpTargetItem& target,
    const QString& defaultsFilePath,
    bool withStructure,
    bool withData,
    bool includeNoLoginPaths = true,
    bool includeSetGtidPurged = true,
    bool includeColumnStatisticsOff = true,
    bool includeCompress = true);

DumpExecutionResult executeConfigurableDump(
    const ConnectionProfile& profile,
    const DumpConfig& config,
    const QVector<int>& targetIndices,
    const TaskContext& task,
    const std::function<void(const DumpTargetProgress&)>& onProgress = {});

} // namespace quesail
