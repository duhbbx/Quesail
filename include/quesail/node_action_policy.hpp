// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "database_types.hpp"
#include <QString>
#include <QVector>
#include <QtGlobal>

namespace quesail {

enum class NodeAction {
    GenerateSql, Separator, NewConnection, ViewConnection, DuplicateConnection, NewGroup,
    ServerAccounts, ServerDashboard, DbaTools, OpenScheduledJobs, Connect, Disconnect,
    DisconnectGroup, DisconnectAll, EditConnection, ToggleAutoConnect, RenameConnection, MoveConnection,
    DeleteConnection, RenameGroup, DeleteGroup, OpenDatabase, CloseDatabase, NewDatabase,
    NewSchema, DropNamespace, RenameNamespace, NamespaceProperties, EditDatabase,
    DatabaseConsole, RunDatabaseSqlFile, DumpDatabaseSql, CopyDatabase, DatabaseDictionary,
    SearchDatabase, NewQuery, NewTable, AlterTable, Refresh, RefreshIndexStatistics,
    CopyName, Preview, Definition, FastOpen, RenameTable, DropTable, DeleteRows,
    TruncateTable, CopyTable, ImportTable, ExportTable, DumpTable, Dictionary,
    MaintainTable, CopyTableReference, PasteTable, TablePermissions, GenerateTableData,
    TableModel, TableBI, ShareTable, ManageTableGroup, ToggleFavoriteTable, TableViews,
    RenameTableGroup, DeleteTableGroup, NewTableChild, EditTableChild, DeleteTableChild,
    EnableTableChild, DisableTableChild, NewSource, NewPackageBody, EditPackageSplit,
    NewSourceList, EditSource, DropSource, DropCascade, CompileObject, BatchCompileInvalid,
    RenameObject, ObjectProperties, DebugSource, CallSource, MongoCreateCollection,
    MongoInsertDocument, MongoCreateIndex, MongoEditIndex, MongoDropIndex,
    MongoDropCollection, ImportConnections, ExportConnection, CopyConnectionInfo,
    EnableTrigger, DisableTrigger, TriggerFunction, OpenQueryLibrary, NewSnippet,
    NewSnippetGroup, RenameSnippetGroup, RemoveSnippetGroup, EditSnippet, OpenSnippet,
    ReferenceSnippet, ArchiveSnippet, ArchivedSnippets, ExportSnippet, ClearAllTables,
    DropAllTables, BrowseRedisKeys, FlushRedisDatabase, FlushRedisAllDatabases,
    NewSequence, EditSequence, RefreshMaterializedView, NewTablespace, ManageTablespace,
    ManagePartitions, EditMaterializedViewSettings, NewCqlIndex, DropCqlIndex,
    SetDatabaseTablespace, NewCqlView, EditCqlView, MoveDb2Table, NewSqlServerIndexedView,
    BuildSqlServerIndexedView, NewDb2Mqt, EditDb2Mqt, RefreshDb2Mqt, DropDb2Mqt,
    NewCqlTable, EditCqlTableOptions, AddCqlColumn, DropCqlColumn, RenameCqlKeyColumn,
    InnoDbTablespaceTransport, ManageSearchIndex, OpenSearchWorkbench, OpenMongoWorkbench,
    OpenMqWorkbench, OpenGraphWorkbench, OpenOlapTsWorkbench, OpenKvBrowser,
    ManticoreManageObject, DynamoManageTable, ManageHttpDocuments, DesignGraphObject,
    VectorCommands, EtcdKeyCommands, ZooKeeperCommands, ConsulAclCommands, NacosCommands,
    KafkaCommands, PulsarCommands, RocketMqCommands, RabbitMqCommands, NatsCommands,
    ArtemisCommands, SqsCommands, ServiceBusCommands, PubSubCommands, MqttCommands,
    SalesforceQuery, ViewDependencies, ViewDependents
};

enum class NodeRole : quint32 {
    None = 0,
    Connection = 1u << 0,
    Group = 1u << 1,
    Namespace = 1u << 2,
    Folder = 1u << 3,
    Relation = 1u << 4,
    Routine = 1u << 5,
    TableChild = 1u << 6,
    SecondaryObject = 1u << 7,
    QueryUtility = 1u << 8,
    KeyValueOrMessage = 1u << 9,
    Unknown = 1u << 10,
    All = 0x7FFu
};

constexpr quint32 nodeRoleMask(NodeRole role) { return static_cast<quint32>(role); }

NodeRole classifyNodeKindRole(const QString &kind);
quint32 nodeActionAllowedRoles(NodeAction action);
QString nodeActionName(NodeAction action);
bool isNodeActionAllowedOnKind(NodeAction action, const QString &kind,
                               DatabaseKind driver = DatabaseKind::Unknown);
QVector<NodeAction> findNodeActionPolicyViolations(const QVector<NodeAction> &actions,
                                                   const QString &kind,
                                                   DatabaseKind driver = DatabaseKind::Unknown);
QVector<NodeAction> sanitizeNodeActions(const QVector<NodeAction> &actions,
                                        const QString &kind,
                                        DatabaseKind driver = DatabaseKind::Unknown);

} // namespace quesail
