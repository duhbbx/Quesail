// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "database_types.hpp"
#include "table_design.hpp"
#include "types.hpp"

#include <QMap>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class MigrationObjectKind {
    Table,
    View,
    MaterializedView,
    Function,
    Procedure,
    Trigger,
    Sequence,
    Type,
    Package,
    DbLink,
    TableData,
    Index,
    Constraint,
    ForeignKey
};

enum class MigrationStage {
    SequencesAndTypes = 1,
    TablesAndPrimaryKeys = 2,
    TableData = 3,
    ForeignKeysAndIndexes = 4,
    ViewsAndMaterialized = 5,
    RoutinesAndPackages = 6,
    TriggersAndDbLinks = 7
};

QString migrationObjectKindKey(MigrationObjectKind kind);
QString migrationObjectKindLabel(MigrationObjectKind kind);
MigrationObjectKind migrationObjectKindFromKey(const QString &key);

MigrationStage migrationStageForKind(MigrationObjectKind kind);
int migrationStageOrder(MigrationObjectKind kind);
QString migrationStageLabel(MigrationStage stage);
QString migrationStageShortLabel(MigrationStage stage);

struct MigrationSchemaSummary {
    QString name;
    int objectCount = 0;
    int tableCount = 0;
    qint64 estimatedBytes = 0;
    bool exists = true;
};

struct TargetSchemaInspection {
    QString schemaName;
    bool exists = false;
    int existingObjectCount = 0;
    QStringList existingObjects;
    bool canAutoCreate = true;
    QString createSchemaSql;
    QString detail;
};

struct SourceTablePortrait {
    QString schema;
    QString name;
    qint64 rowCount = 0;
    qint64 sizeBytes = 0;
    bool hasPrimaryKey = true;
    bool hasLob = false;
    bool isPartitioned = false;
    bool hasTrigger = false;
    QStringList lobColumns;
};

struct CompatibilityRiskItem {
    QString schema;
    QString objectName;
    MigrationObjectKind kind = MigrationObjectKind::Table;
    QString riskCategory;
    QString detail;
    QString recommendedHandling; // "自动转换" / "需人工" / "AI 辅助"
};

struct CircularDependencyCycle {
    QStringList tables;
    QString detail;
};

struct SourceDatabasePortrait {
    DatabaseKind databaseKind = DatabaseKind::Unknown;
    QString version;
    QString charset;
    QString collation;
    QString instanceName;
    QMap<MigrationObjectKind, int> objectCounts;
    QVector<MigrationSchemaSummary> schemas;
    qint64 totalEstimatedBytes = 0;
    qint64 totalEstimatedRows = 0;
    QVector<SourceTablePortrait> topLargestTables;
    QVector<SourceTablePortrait> lobTables;
    QVector<SourceTablePortrait> partitionedTables;
    QVector<SourceTablePortrait> noPrimaryKeyTables;
    QVector<SourceTablePortrait> triggeredTables;
    QVector<CircularDependencyCycle> circularFkTables;
    QVector<CompatibilityRiskItem> compatibilityRisks;
    QStringList warnings;
};

struct TargetDatabasePortrait {
    DatabaseKind databaseKind = DatabaseKind::Unknown;
    QString version;
    QString schemaName;
    bool exists = false;
    int existingObjectCount = 0;
    QStringList existingObjects;
    QString charset;
    QString collation;
    qint64 availableBytes = -1;
    qint64 tablespaceCapacityBytes = -1;
    double indexOverheadFactor = 1.3;
    qint64 sourceEstimatedBytes = 0;
    qint64 estimatedRequiredBytes = 0;
    QString spaceStatus; // "充足" / "警告" / "不足"
    QString detail;
};

struct MigrationStrategy {
    QStringList targetInitRecommendations;
    QStringList recommendedOrder;
    QVector<CompatibilityRiskItem> incompatibleObjects;
    int totalObjects = 0;
    qint64 totalEstimatedBytes = 0;
    int estimatedMinSeconds = 0;
    int estimatedMaxSeconds = 0;
};

enum class PreCheckSeverity { Pass, Warning, Blocker };

struct PreCheckItem {
    QString id;
    QString category;
    QString title;
    QString summary;
    QString detail;
    PreCheckSeverity severity = PreCheckSeverity::Pass;
    bool canForceOverride = false;
    bool userOverridden = false;
};

/** Discovers available source or target schemas/databases with object and byte estimates. */
QVector<MigrationSchemaSummary> discoverMigrationSchemas(const ConnectionProfile &profile,
                                                         const Cancellation &cancel = cancellation());

/** Checks whether targetSchema exists on target and returns its existing object count and creation SQL. */
TargetSchemaInspection inspectTargetSchema(const ConnectionProfile &target, const QString &schema,
                                           const Cancellation &cancel = cancellation());

/** Executes target schema/database creation when missing. Returns empty error on success. */
QString ensureTargetSchemaExists(const ConnectionProfile &target, const QString &schema,
                                 const Cancellation &cancel = cancellation());

/** Collects comprehensive source portrait across selected schemas and flags target-dialect compatibility risks. */
SourceDatabasePortrait collectSourcePortrait(const ConnectionProfile &source, const QStringList &schemas,
                                             DatabaseKind targetKind,
                                             const Cancellation &cancel = cancellation());

/** Detects circular foreign-key dependency cycles across table definitions. */
QVector<CircularDependencyCycle> detectCircularForeignKeys(const QVector<TableDefinition> &tables);

/** Collects target schema/storage/charset portrait and evaluates capacity with indexOverheadFactor. */
TargetDatabasePortrait collectTargetPortrait(const ConnectionProfile &target, const QString &targetSchema,
                                             const SourceDatabasePortrait *sourcePortrait = nullptr,
                                             double indexOverheadFactor = 1.3,
                                             const Cancellation &cancel = cancellation());

/** Builds target initialization hints, dependency-aware migration order, risk actions, and duration estimates. */
MigrationStrategy generateMigrationStrategy(const SourceDatabasePortrait &portrait, DatabaseKind targetKind);

/** Runs pre-migration verification checks including connection, permissions, charset, capacity, version, tablespace, name conflicts, circular FKs, keyless tables, and case collisions. */
QVector<PreCheckItem> runMigrationPreChecks(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                            const ConnectionProfile &target, const QString &targetSchema,
                                            const SourceDatabasePortrait *portrait = nullptr,
                                            bool autoCreateTargetSchema = true,
                                            const Cancellation &cancel = cancellation(),
                                            double indexOverheadFactor = 1.3,
                                            bool caseSensitive = false);

/** Renders the source portrait, strategy, and pre-check results into printable HTML for PDF export. */
QString renderAssessmentReportHtml(const SourceDatabasePortrait &portrait, const MigrationStrategy &strategy,
                                   const QVector<PreCheckItem> &preChecks, const QString &sourceName,
                                   const QString &targetName);

/** Checks whether an identifier conflicts with target SQL reserved keywords. */
bool isTargetSqlReservedWord(const QString &identifier, DatabaseKind targetKind);

/** Formats a byte count cleanly for UI and reports. */
QString formatMigrationBytes(qint64 bytes);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MigrationObjectKind)
Q_DECLARE_METATYPE(quesail::MigrationSchemaSummary)
Q_DECLARE_METATYPE(quesail::TargetSchemaInspection)
Q_DECLARE_METATYPE(quesail::SourceTablePortrait)
Q_DECLARE_METATYPE(quesail::CompatibilityRiskItem)
Q_DECLARE_METATYPE(quesail::CircularDependencyCycle)
Q_DECLARE_METATYPE(quesail::SourceDatabasePortrait)
Q_DECLARE_METATYPE(quesail::TargetDatabasePortrait)
Q_DECLARE_METATYPE(quesail::MigrationStrategy)
Q_DECLARE_METATYPE(quesail::PreCheckSeverity)
Q_DECLARE_METATYPE(quesail::PreCheckItem)
