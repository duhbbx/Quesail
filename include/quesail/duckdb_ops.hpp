// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/duckdb_schema_export.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct DuckDbRuntimeSettings {
    QString duckdbVersion;
    QString memoryLimit;
    int threads = 0;
    QString tempDirectory;
    bool preserveInsertionOrder = true;
    QString accessMode;
    QString extensionDirectory;
    qint64 databaseSizeBytes = 0;
    qint64 memoryUsageBytes = 0;
};

struct DuckDbExtensionInfo {
    QString name;
    bool loaded = false;
    bool installed = false;
    QString version;
    QString installMode;
    QString installedFrom;
    QString description;
};

struct DuckDbSecretInfo {
    QString name;
    QString type;
    QString provider;
    bool persistent = false;
    QString scope;
};

// Runtime-only credentials; never serialized to profiles, logs, or source control.
struct DuckDbS3SecretRequest {
    DuckDbS3EndpointSpec spec;
    QString accessKeyId;
    QString secretAccessKey;
    bool persistent = false;
};

enum class DuckDbMaintenanceOp {
    Checkpoint,
    ForceCheckpoint,
    Vacuum,
    Analyze,
    InvalidObjectsCheck,
};

enum class DuckDbExtensionAction {
    Install,
    Load,
    InstallAndLoad,
    UpdateAll,
};

enum class DuckDbExportFormat {
    Parquet,
    Csv,
};

struct DuckDbOpResult {
    bool ok = false;
    QString summary;
    QString error;
};

struct DuckDbAttachSpec {
    QString alias;
    QString target;
    QString type; // Optional: DUCKDB, SQLITE, POSTGRES, MYSQL, DUCKLAKE, ICEBERG
    bool readOnly = false;
    QString encryptionKey; // Runtime only; never serialized or logged.
};

DuckDbOpResult attachDuckDbCatalog(const ConnectionProfile &profile,
                                   const DuckDbAttachSpec &spec,
                                   const Cancellation &cancel);
DuckDbOpResult detachDuckDbCatalog(const ConnectionProfile &profile,
                                   const QString &alias,
                                   const Cancellation &cancel);

// Pure SQL builders (unit-testable without a live DuckDB engine).
QStringList buildDuckDbRuntimeSettingsSql(const DuckDbRuntimeSettings &settings);
QString buildDuckDbExportDatabaseSql(const QString &targetDir, DuckDbExportFormat format,
                                     const QString &compression = QStringLiteral("ZSTD"));
QString buildDuckDbImportDatabaseSql(const QString &sourceDir);
QStringList buildDuckDbCompactDatabaseSql(const QString &destinationFile,
                                          const QString &alias = QStringLiteral("quesail_compact_dst"),
                                          const QString &sourceCatalog = QStringLiteral("main"));
QString buildDuckDbTableToParquetSql(const QString &schema, const QString &table,
                                     const QString &destinationFile,
                                     const QString &compression = QStringLiteral("ZSTD"));
QString buildDuckDbImportFileToTableSql(const QString &schema, const QString &table,
                                        const QString &sourceFile, bool replaceExisting);
QString buildDuckDbDropSecretSql(const QString &secretName, bool persistent);

// Database-executing operations (run off GUI thread).
DuckDbRuntimeSettings readDuckDbRuntimeSettings(const ConnectionProfile &profile,
                                                const Cancellation &cancel,
                                                QString *errorOut = nullptr);
DuckDbOpResult applyDuckDbRuntimeSettings(const ConnectionProfile &profile,
                                          const DuckDbRuntimeSettings &settings,
                                          const Cancellation &cancel);
DuckDbOpResult runDuckDbMaintenance(const ConnectionProfile &profile, DuckDbMaintenanceOp op,
                                    const Cancellation &cancel);
QVector<DuckDbExtensionInfo> listDuckDbExtensions(const ConnectionProfile &profile,
                                                  const Cancellation &cancel,
                                                  QString *errorOut = nullptr);
DuckDbOpResult manageDuckDbExtension(const ConnectionProfile &profile, const QString &extensionName,
                                     DuckDbExtensionAction action, const QString &repository,
                                     const Cancellation &cancel);
QVector<DuckDbSecretInfo> listDuckDbSecrets(const ConnectionProfile &profile,
                                            const Cancellation &cancel,
                                            QString *errorOut = nullptr);
DuckDbOpResult createDuckDbS3Secret(const ConnectionProfile &profile,
                                    const DuckDbS3SecretRequest &request,
                                    const Cancellation &cancel);
DuckDbOpResult dropDuckDbSecret(const ConnectionProfile &profile, const QString &secretName,
                                bool persistent, const Cancellation &cancel);
DuckDbOpResult exportDuckDbDatabase(const ConnectionProfile &profile, const QString &targetDir,
                                    DuckDbExportFormat format, const QString &compression,
                                    const Cancellation &cancel);
DuckDbOpResult importDuckDbDatabase(const ConnectionProfile &profile, const QString &sourceDir,
                                    const Cancellation &cancel);
DuckDbOpResult compactDuckDbDatabaseTo(const ConnectionProfile &profile, const QString &destinationFile,
                                       const Cancellation &cancel);
QString listDuckDbMemoryAndStorage(const ConnectionProfile &profile, const Cancellation &cancel,
                                   QString *errorOut = nullptr);
QString listDuckDbAttachedDatabases(const ConnectionProfile &profile, const Cancellation &cancel,
                                    QString *errorOut = nullptr);
DuckDbOpResult exportDuckDbTableToParquet(const ConnectionProfile &profile, const QString &schema,
                                          const QString &table, const QString &destinationFile,
                                          const QString &compression, const Cancellation &cancel);
DuckDbOpResult importFileIntoDuckDbTable(const ConnectionProfile &profile, const QString &schema,
                                         const QString &table, const QString &sourceFile,
                                         bool replaceExisting, const Cancellation &cancel);
QString explainDuckDbAnalyze(const ConnectionProfile &profile, const QString &sql,
                             bool jsonFormat, const Cancellation &cancel,
                             QString *errorOut = nullptr);

} // namespace quesail
