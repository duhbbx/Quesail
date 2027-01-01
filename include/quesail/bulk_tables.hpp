// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "background_tasks.hpp"

namespace quesail {
enum class BulkTableAction { DeleteRows, Truncate, Drop };
enum class ForeignKeyDeleteRule : quint8 {
    NoAction = 0,
    Restrict = 1,
    Cascade = 2,
    SetNull = 3,
    SetDefault = 4
};
enum class BulkConstraintToggleSyntax : quint8 {
    None,
    OraclePrefix,
    DamengSuffix,
    SqlServerNocheck,
    H2ReferentialIntegrity
};
enum class BulkTruncateFkStrategy : quint8 {
    None,
    MultiTableAtomic,
    SessionDisableFk,
    ExternalConstraintToggle,
    BlockRecommendDelete
};
enum class BulkCycleDeleteStrategy : quint8 {
    None,
    DeferInTx,
    SessionDisableFk,
    PgDeferOrTempDrop,
    SqlServerNocheckInTx,
    ExternalConstraintToggle,
    H2ReferentialIntegrity,
    BlockManualBreak
};
struct TableClearPolicy {
    BulkConstraintToggleSyntax constraintSyntax = BulkConstraintToggleSyntax::None;
    BulkTruncateFkStrategy truncateFkStrategy = BulkTruncateFkStrategy::None;
    BulkCycleDeleteStrategy cycleDeleteStrategy = BulkCycleDeleteStrategy::None;
    bool selfRefNeedsCycleHandling = false;
    bool supportsMultiTableTruncate = false;
    bool supportsSessionFkToggle = false;
    bool deleteTransactional = true;
    bool truncateTransactional = false;
    bool supportsDeferConstraints = false;
};
struct BulkReference {
    CatalogNode child, parent;
    QString name, definition;
    bool deferrable = false, enabled = true, validated = true;
    ForeignKeyDeleteRule deleteRule = ForeignKeyDeleteRule::NoAction;
    int childHasRows = -1; // -1 = unknown, 0 = empty, 1 = non-empty
};
struct BulkTableInventory {
    QVector<CatalogNode> tables;
    QVector<BulkReference> references;
    QStringList blockers;
    QVector<BulkReference> allReferences;
    QVector<CatalogNode> allTables;
    bool includeReferencingChildren = false;
};
struct BulkTablePlan {
    BulkTableAction action = BulkTableAction::DeleteRows;
    QStringList statements, notes, blockers;
    QString transaction;
    QStringList beforeTransaction, restore;
    QVector<QStringList> affected, dependencyProof;
    QVector<QPair<QString,QString>> temporaryConstraints, sessionExternalConstraints;
    QStringList tables;
    bool includeReferencingChildren = false;
    QVector<CatalogNode> externalBlockingChildren;
    QStringList externalCascadeWarnings;
    QStringList selfReferenceWarnings;
    bool recommendDeleteOverTruncate = false;
};
struct BulkTableResult {
    QStringList completed, constraintChanges;
    QString error;
    bool cancelled = false, rolledBack = false, uncertain = false;
};

class Database;

bool supportsBulkTables(DatabaseKind, const QString& kind);
bool supportsBulkTruncate(DatabaseKind);
TableClearPolicy tableClearPolicy(DatabaseKind kind);
ForeignKeyDeleteRule parseForeignKeyDeleteRule(const QString& raw);
QString foreignKeyDeleteRuleLabel(ForeignKeyDeleteRule rule);
QPair<QString, QString> formatConstraintToggleSql(DatabaseKind kind,
                                                  const QString& qualifiedTable,
                                                  const QString& quotedConstraintName,
                                                  bool validated);
BulkTableInventory expandBulkTableInventoryWithReferencingChildren(const BulkTableInventory& in,
                                                                   DatabaseKind kind);
BulkTableInventory inspectBulkTables(const ConnectionProfile&, const CatalogNode&, const Cancellation&,
                                     bool includeReferencingChildren = false);
BulkTablePlan planBulkTables(const ConnectionProfile&, const BulkTableInventory&, BulkTableAction);
BulkTableResult executeBulkTablePlan(const ConnectionProfile&, const CatalogNode&, const BulkTablePlan&, const TaskContext&);
BulkTableResult executeBulkTablePlanWithDatabase(Database& db, const ConnectionProfile&, const CatalogNode&,
                                                 const BulkTablePlan&, const TaskContext&);
}
Q_DECLARE_METATYPE(quesail::BulkTableResult)
