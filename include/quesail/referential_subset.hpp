// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
#include "table_design.hpp"

#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVector>
#include <functional>
#include <optional>

namespace quesail {

class Database;

enum class SubsetDirection {
    Seed,
    Parent,
    Child
};

enum class SubsetMaskStrategy {
    None,
    DeterministicPhone,
    DeterministicIdCard,
    DeterministicEmail,
    DeterministicBankCard,
    DeterministicName,
    DeterministicSecret,
    HashToken
};

struct SubsetColumnMaskRule {
    QString schema;
    QString table;
    QString column;
    SubsetMaskStrategy strategy = SubsetMaskStrategy::None;
};

struct SubsetTablePlanEntry {
    QString schema;
    QString table;
    SubsetDirection direction = SubsetDirection::Seed;
    int hopDepth = 0;
    QStringList parentRefs;
    QStringList childRefs;
    int estimatedOrder = 0;
    bool enabled = true;
};

struct SubsetPlan {
    QVector<SubsetTablePlanEntry> orderedEntries;
    QStringList cyclicTables;
    QStringList warnings;
    QVector<SubsetColumnMaskRule> autoDetectedMasks;
};

struct SubsetExtractionConfig {
    QString seedSchema;
    QString seedTable;
    QString seedWhere;
    int maxSeedRows = 1000;
    int maxRowsPerTable = 5000;
    int maxDepth = 4;
    bool pullParents = true;
    bool pullChildren = true;
    QString deterministicSalt;
    QVector<SubsetColumnMaskRule> maskRules;
    QStringList disabledTables;
    QString targetSqlitePath;
    QString exportSqlPath;
    std::optional<ConnectionProfile> targetProfile;
};

struct SubsetTableStat {
    QString schema;
    QString table;
    SubsetDirection direction = SubsetDirection::Seed;
    qint64 extractedRows = 0;
    qint64 maskedCells = 0;
};

struct SubsetExecutionReport {
    QVector<SubsetTableStat> tableStats;
    qint64 totalRowsExtracted = 0;
    qint64 maskedCells = 0;
    bool fkCheckPassed = true;
    QStringList fkViolations;
    QString exportedSql;
    qint64 elapsedMs = 0;
    QStringList warnings;
    QString error;
    bool cancelled = false;
};

QString subsetDirectionLabel(SubsetDirection direction);
QString subsetMaskStrategyKey(SubsetMaskStrategy strategy);
SubsetMaskStrategy subsetMaskStrategyFromKey(const QString &key);
QString subsetMaskStrategyLabel(SubsetMaskStrategy strategy);
QVector<SubsetMaskStrategy> allSubsetMaskStrategies();

QVariant deterministicMaskValue(const QVariant &value,
                                SubsetMaskStrategy strategy,
                                const QString &salt);

QVector<SubsetColumnMaskRule> detectDefaultSubsetMaskRules(
    const QVector<TableDefinition> &tables);

SubsetPlan planReferentialSubset(const QVector<TableDefinition> &tables,
                                 const SubsetExtractionConfig &config);

SubsetExecutionReport runReferentialSubset(
    Database &sourceDb,
    const ConnectionProfile &sourceProfile,
    const QVector<TableDefinition> &tables,
    const SubsetExtractionConfig &config,
    const Cancellation &cancel,
    std::function<void(int, int, const QString &)> progress = {});

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SubsetDirection)
Q_DECLARE_METATYPE(quesail::SubsetMaskStrategy)
Q_DECLARE_METATYPE(quesail::SubsetColumnMaskRule)
Q_DECLARE_METATYPE(quesail::SubsetTablePlanEntry)
Q_DECLARE_METATYPE(quesail::SubsetPlan)
Q_DECLARE_METATYPE(quesail::SubsetExtractionConfig)
Q_DECLARE_METATYPE(quesail::SubsetTableStat)
Q_DECLARE_METATYPE(quesail::SubsetExecutionReport)
