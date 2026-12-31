// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include "node_action_policy.hpp"
#include <QString>
#include <QVector>

namespace quesail {

struct SqlConnectionCapabilities {
    bool canNewDatabase = false;
    bool canNewSchema = false;
    bool canConsole = false;
    bool canRunSqlFile = false;
    bool canSearchDatabase = false;
    bool canServerAccounts = false;
    bool canServerDashboard = false;
    bool canBatchCompile = false;
    bool canSyncMetadata = false;
};

struct SqlNamespaceCapabilities {
    bool isSqlTabular = false;
    bool canOpenClose = false;
    bool canEditDatabase = false;
    bool canSetTablespace = false;
    bool canNewDatabase = false;
    bool canNewSchema = false;
    bool canDropNamespace = false;
    bool canDropCascade = false;
    bool canNamespaceProperties = false;
    bool canNewTable = false;
    bool canNewSourceList = false;
    bool canDatabaseConsole = false;
    bool canDumpDatabaseSql = false;
    bool canDbaTools = false;
    bool canDatabaseDictionary = false;
    bool canTableModel = false;
    bool canSearchDatabase = false;
};

struct SqlViewCapabilities {
    bool isSqlTabular = false;
    bool canCreate = false;
    bool canEdit = false;
    bool canDrop = false;
    bool canDropCascade = false;
    bool canRename = false;
    bool canCompile = false;
    bool canGenerateSql = false;
    bool canObjectProperties = false;
};

struct SqlTableChildCapabilities {
    bool canCreate = false;
    bool canEdit = false;
    bool canDelete = false;
    bool canToggleState = false;
    bool canDefinition = false;
    bool canObjectProperties = false;
    bool canRefreshIndexStats = false;
    bool canRename = false;
    bool canCompile = false;
};

struct SqlNavigationCapabilities {
    bool isSqlTabular = false;
    bool isBareManualJdbc = false;
    bool canCreateTable = false;
    bool canAlterTable = false;
    bool canRenameTable = false;
    bool canDropTable = false;
    bool canDropCascade = false;
    bool canDeleteRows = false;
    bool canTruncateTable = false;
    bool canCopyTable = false;
    bool canImportTable = false;
    bool canExportTable = false;
    bool canDumpTable = false;
    bool canGenerateSql = false;
    bool canGenerateData = false;
    bool canDictionary = false;
    bool canMaintainTable = false;
    bool canTablePermissions = false;
    bool canTableModel = false;
    bool canTableBI = false;
    bool canPasteTable = false;
    bool canShareTable = false;
    bool canObjectProperties = false;
    bool canDatabaseDictionary = false;
};

bool isSqlTabularNavigationDriver(DatabaseKind driver);
bool isBareManualJdbcDriver(DatabaseKind driver);

SqlConnectionCapabilities sqlConnectionCapabilities(DatabaseKind driver);
QVector<NodeAction> buildConnectionActions(DatabaseKind driver, bool opened);

SqlNamespaceCapabilities sqlNamespaceCapabilities(DatabaseKind driver, const QString &kind);
QVector<NodeAction> buildSqlNamespaceActions(
    DatabaseKind driver,
    const QString &kind,
    bool opened,
    const QVector<NodeAction> &extraCreateActions = {});

SqlNavigationCapabilities sqlNavigationCapabilities(DatabaseKind driver);
QVector<NodeAction> buildSqlTableActions(
    DatabaseKind driver,
    const QVector<NodeAction> &extraStructureActions = {});
QVector<NodeAction> buildSqlTablesFolderActions(
    DatabaseKind driver,
    const QString &kind = QStringLiteral("tables"),
    const QVector<NodeAction> &extraCreateActions = {});

SqlViewCapabilities sqlViewCapabilities(DatabaseKind driver, const QString &kind);
QVector<NodeAction> buildSqlViewsFolderActions(
    DatabaseKind driver,
    const QString &kind,
    const QVector<NodeAction> &extraCreateActions = {});
QVector<NodeAction> buildSqlViewActions(
    DatabaseKind driver,
    const QString &kind,
    const QVector<NodeAction> &extraActions = {});

SqlTableChildCapabilities sqlTableChildCapabilities(DatabaseKind driver, const QString &kind);
QVector<NodeAction> buildSqlTableChildFolderActions(
    DatabaseKind driver,
    const QString &kind,
    const QVector<NodeAction> &extraActions = {});
QVector<NodeAction> buildSqlTableChildActions(
    DatabaseKind driver,
    const QString &kind,
    const QVector<NodeAction> &extraActions = {});

void enrichSqlNamespaceActions(QVector<NodeAction> &actions,
                               DatabaseKind driver,
                               const QString &kind);

} // namespace quesail
