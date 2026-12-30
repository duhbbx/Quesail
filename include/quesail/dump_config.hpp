// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include "database.hpp"
#include "database_types.hpp"

#include <QDateTime>
#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

enum class DumpLevel {
    FullDatabase,
    MultiSchema,
    Tables,
};

enum class DumpOutputMode {
    SingleFile,
    PerTargetFile,
    SplitByObject,
};

enum class DumpPreset {
    FullMigration,
    SchemaBackup,
    StructureOnlySync,
    FilteredExtract,
    LargeTableBoost,
};

enum class DumpTargetRunState {
    Pending,
    Running,
    Succeeded,
    Failed,
    Cancelled,
};

struct DumpContentOptions {
    bool includeStructure = true;
    bool includeData = true;
    bool includeIndexes = true;
    bool includeConstraints = true;
    bool includeTriggers = true;
    bool includeViews = true;
    bool includeRoutines = true;
    bool includeGrants = false;
    bool includePartitions = true;
    bool cycleFreeOrder = true;
    bool addDropStatements = false;
    bool omitSchemaQualifier = true;
};

struct DumpTargetItem {
    QString database;
    QString schema;
    QString table;
    QString displayName;
    bool isSchema = false;

    // Scheme A inline per-target overrides
    bool includeData = true;
    bool includeIndexes = true;
    bool includeConstraints = true;
    bool includeTriggers = true;
    bool compress = false;

    QString targetKey() const;
    QString label() const;
    QString summaryStatusLabel(bool structureEnabled) const;
};

struct DumpConfig {
    DumpLevel level = DumpLevel::MultiSchema;
    DumpOutputMode outputMode = DumpOutputMode::PerTargetFile;
    QString outputPath;
    bool overwriteExisting = false;

    DumpContentOptions content;

    QString tableFilterPattern;
    QStringList excludeObjectTypes;
    QStringList excludeTablePatterns;
    QString globalWhereClause;
    QMap<QString, QString> tableWhereClauses;

    int parallelism = 4;
    int tableParallelism = 2;
    int tablePool = 4;

    bool compress = false;
    QString compressionAlgorithm = QStringLiteral("gzip");
    int compressionLevel = 6;
    qint64 splitFileSizeMb = 0;

    bool encrypt = false;
    QString encryptAlgorithm = QStringLiteral("AES256");
    QString encryptPassword; // Transient runtime-only; NEVER serialized or logged.

    QVector<DumpTargetItem> targets;
};

struct DumpCapabilities {
    bool supportsSchemaLevel = false;
    bool supportsParallel = false;
    bool supportsTableParallel = false;
    bool supportsNativeQueryFilter = false;
    bool supportsNativeCompression = false;
    QStringList compressionAlgorithms;
    bool supportsNativeFileSplit = false;
    bool supportsNativeEncryption = false;
    QString nativeCliTool;
    QString compatibilityNote;
};

struct DumpNamedTemplate {
    QString name;
    QString driverKey;
    DumpConfig config;
    QDateTime updatedAt;
};

struct DumpCrossDependency {
    QString sourceSchema;
    QString sourceObject;
    QString sourceKind;
    QString targetSchema;
    QString targetObject;
    QString dependencyKind;

    QString summary() const;
};

struct DumpValidationResult {
    bool valid = true;
    QStringList errors;
    QStringList warnings;
};

struct DumpTargetProgress {
    int targetIndex = 0;
    QString targetLabel;
    DumpTargetRunState state = DumpTargetRunState::Pending;
    QString phase;
    int percent = 0;
    qint64 bytesWritten = 0;
    qint64 elapsedMs = 0;
    QStringList outputFiles;
    QString error;
};

struct DumpTaskSnapshot {
    QString profileId;
    DumpConfig config; // targets + options; encryptPassword is NEVER persisted
    QVector<DumpTargetProgress> targetResults;
    bool hasStartedRun = false;
};

bool supportsConfigurableDump(DatabaseKind kind);
DumpCapabilities dumpCapabilitiesFor(DatabaseKind kind);
QString dumpLevelDisplayName(DumpLevel level);
QString dumpPresetDisplayName(DumpPreset preset);
void syncBatchDefaultsToTargets(DumpConfig& config);
void applyDumpPreset(DumpConfig& config, DumpPreset preset, DatabaseKind kind);
QVector<DumpPreset> toggleDumpPresetSelection(const QVector<DumpPreset>& current, DumpPreset clicked);
void applyDumpPresets(DumpConfig& config, const QVector<DumpPreset>& presets, DatabaseKind kind);
DumpValidationResult validateDumpConfig(const DumpConfig& config, DatabaseKind kind);
bool matchDumpWildcard(const QString& pattern, const QString& text);
QStringList parseDumpPatternList(const QString& raw);

// Serialization never persists encryptPassword or any database credentials.
QJsonObject dumpConfigToJson(const DumpConfig& config);
DumpConfig dumpConfigFromJson(const QJsonObject& json);
QJsonObject dumpTaskSnapshotToJson(const DumpTaskSnapshot& snapshot);
std::optional<DumpTaskSnapshot> dumpTaskSnapshotFromJson(const QJsonObject& json);

QVector<DumpNamedTemplate> loadDumpTemplates(const QString& storePath);
void saveDumpTemplate(const QString& storePath, const DumpNamedTemplate& tpl);
void deleteDumpTemplate(const QString& storePath, const QString& name);

// Redacts passwords (******) across all dialects.
QString buildDumpCliPreview(const ConnectionProfile& profile, const DumpConfig& config);

QVector<DumpCrossDependency> filterExternalCrossDependencies(
    const QVector<DumpCrossDependency>& allDependencies,
    const QVector<DumpTargetItem>& targets);

QVector<DumpCrossDependency> detectCrossSchemaDependencies(
    Database& db, DatabaseKind kind, const QVector<DumpTargetItem>& targets,
    const Cancellation& cancel);

} // namespace quesail
