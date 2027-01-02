// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/node_action_policy.hpp"
#include <QHash>
#include <QSet>

namespace quesail {
namespace {
constexpr quint32 R(NodeRole role) { return static_cast<quint32>(role); }
constexpr quint32 kConn = R(NodeRole::Connection);
constexpr quint32 kGroup = R(NodeRole::Group);
constexpr quint32 kNs = R(NodeRole::Namespace);
constexpr quint32 kFolder = R(NodeRole::Folder);
constexpr quint32 kRel = R(NodeRole::Relation);
constexpr quint32 kRoutine = R(NodeRole::Routine);
constexpr quint32 kChild = R(NodeRole::TableChild);
constexpr quint32 kSecondary = R(NodeRole::SecondaryObject);
constexpr quint32 kQuery = R(NodeRole::QueryUtility);
constexpr quint32 kKv = R(NodeRole::KeyValueOrMessage);
constexpr quint32 kUnknown = R(NodeRole::Unknown);
constexpr quint32 kAll = R(NodeRole::All);
constexpr quint32 kNonGroup = kAll & ~kGroup;
constexpr quint32 kObject = kRel | kRoutine | kChild | kSecondary | kKv | kUnknown;
} // namespace

NodeRole classifyNodeKindRole(const QString &kind) {
    if (kind == QLatin1String("connection") || kind == QLatin1String("root")) return NodeRole::Connection;
    if (kind == QLatin1String("group")) return NodeRole::Group;

    static const QHash<QString, NodeRole> kRoles{
        // Namespace
        {QStringLiteral("database"), NodeRole::Namespace},
        {QStringLiteral("schema"), NodeRole::Namespace},
        {QStringLiteral("redisDatabase"), NodeRole::Namespace},
        {QStringLiteral("rabbitVhost"), NodeRole::Namespace},
        {QStringLiteral("externalCatalog"), NodeRole::Namespace},
        {QStringLiteral("externalCatalogDb"), NodeRole::Namespace},
        {QStringLiteral("catalog"), NodeRole::Namespace},
        {QStringLiteral("keyspace"), NodeRole::Namespace},
        // Folder
        {QStringLiteral("tables"), NodeRole::Folder},
        {QStringLiteral("tableGroup"), NodeRole::Folder},
        {QStringLiteral("views"), NodeRole::Folder},
        {QStringLiteral("materializedViews"), NodeRole::Folder},
        {QStringLiteral("columns"), NodeRole::Folder},
        {QStringLiteral("indexes"), NodeRole::Folder},
        {QStringLiteral("constraints"), NodeRole::Folder},
        {QStringLiteral("primaryKeys"), NodeRole::Folder},
        {QStringLiteral("foreignKeys"), NodeRole::Folder},
        {QStringLiteral("checks"), NodeRole::Folder},
        {QStringLiteral("triggers"), NodeRole::Folder},
        {QStringLiteral("functions"), NodeRole::Folder},
        {QStringLiteral("procedures"), NodeRole::Folder},
        {QStringLiteral("packages"), NodeRole::Folder},
        {QStringLiteral("sequences"), NodeRole::Folder},
        {QStringLiteral("events"), NodeRole::Folder},
        {QStringLiteral("scheduledJobs"), NodeRole::Folder},
        {QStringLiteral("types"), NodeRole::Folder},
        {QStringLiteral("domains"), NodeRole::Folder},
        {QStringLiteral("collations"), NodeRole::Folder},
        {QStringLiteral("characterSets"), NodeRole::Folder},
        {QStringLiteral("exceptions"), NodeRole::Folder},
        {QStringLiteral("partitions"), NodeRole::Folder},
        {QStringLiteral("tablespaces"), NodeRole::Folder},
        {QStringLiteral("filegroups"), NodeRole::Folder},
        {QStringLiteral("mongoCollections"), NodeRole::Folder},
        {QStringLiteral("kafkaTopics"), NodeRole::Folder},
        {QStringLiteral("kafkaGroups"), NodeRole::Folder},
        {QStringLiteral("kafkaBrokers"), NodeRole::Folder},
        {QStringLiteral("etcdKeys"), NodeRole::Folder},
        {QStringLiteral("etcdDirectory"), NodeRole::Folder},
        {QStringLiteral("rabbitVhosts"), NodeRole::Folder},
        {QStringLiteral("rabbitQueues"), NodeRole::Folder},
        {QStringLiteral("rabbitExchanges"), NodeRole::Folder},
        {QStringLiteral("hivePartitions"), NodeRole::Folder},
        {QStringLiteral("impalaPartitions"), NodeRole::Folder},
        {QStringLiteral("tdStables"), NodeRole::Folder},
        {QStringLiteral("tdChildren"), NodeRole::Folder},
        {QStringLiteral("tdStreams"), NodeRole::Folder},
        {QStringLiteral("iotdbDevices"), NodeRole::Folder},
        {QStringLiteral("iotdbTableDevices"), NodeRole::Folder},
        {QStringLiteral("iotdbMeasurements"), NodeRole::Folder},
        {QStringLiteral("cnosStreams"), NodeRole::Folder},
        {QStringLiteral("parameters"), NodeRole::Folder},
        {QStringLiteral("variables"), NodeRole::Folder},
        {QStringLiteral("placementPolicies"), NodeRole::Folder},
        {QStringLiteral("resourceGroups"), NodeRole::Folder},
        {QStringLiteral("synonyms"), NodeRole::Folder},
        {QStringLiteral("databaseLinks"), NodeRole::Folder},
        {QStringLiteral("snippets"), NodeRole::Folder},
        {QStringLiteral("snippetGroup"), NodeRole::Folder},
        {QStringLiteral("externalCatalogs"), NodeRole::Folder},
        {QStringLiteral("archivedSnippets"), NodeRole::Folder},
        // Relation
        {QStringLiteral("table"), NodeRole::Relation},
        {QStringLiteral("view"), NodeRole::Relation},
        {QStringLiteral("materializedView"), NodeRole::Relation},
        {QStringLiteral("foreignTable"), NodeRole::Relation},
        {QStringLiteral("dynamicTable"), NodeRole::Relation},
        {QStringLiteral("externalTable"), NodeRole::Relation},
        {QStringLiteral("external"), NodeRole::Relation},
        {QStringLiteral("externalCatalogTable"), NodeRole::Relation},
        {QStringLiteral("mongoCollection"), NodeRole::Relation},
        {QStringLiteral("cassandraTable"), NodeRole::Relation},
        {QStringLiteral("cnosStream"), NodeRole::Relation},
        {QStringLiteral("tdStable"), NodeRole::Relation},
        {QStringLiteral("tdChild"), NodeRole::Relation},
        {QStringLiteral("tdStream"), NodeRole::Relation},
        {QStringLiteral("iotdbDevice"), NodeRole::Relation},
        {QStringLiteral("streamSource"), NodeRole::Relation},
        {QStringLiteral("streamSink"), NodeRole::Relation},
        {QStringLiteral("hivePartition"), NodeRole::Relation},
        {QStringLiteral("impalaPartition"), NodeRole::Relation},
        {QStringLiteral("searchIndex"), NodeRole::Relation},
        {QStringLiteral("vectorCollection"), NodeRole::Relation},
        {QStringLiteral("graphLabel"), NodeRole::Relation},
        {QStringLiteral("graphEdge"), NodeRole::Relation},
        // Routine
        {QStringLiteral("function"), NodeRole::Routine},
        {QStringLiteral("procedure"), NodeRole::Routine},
        {QStringLiteral("package"), NodeRole::Routine},
        {QStringLiteral("packageSpec"), NodeRole::Routine},
        {QStringLiteral("packageBody"), NodeRole::Routine},
        {QStringLiteral("aggregate"), NodeRole::Routine},
        {QStringLiteral("macro"), NodeRole::Routine},
        // TableChild
        {QStringLiteral("column"), NodeRole::TableChild},
        {QStringLiteral("index"), NodeRole::TableChild},
        {QStringLiteral("constraint"), NodeRole::TableChild},
        {QStringLiteral("primaryKey"), NodeRole::TableChild},
        {QStringLiteral("foreignKey"), NodeRole::TableChild},
        {QStringLiteral("check"), NodeRole::TableChild},
        {QStringLiteral("trigger"), NodeRole::TableChild},
        {QStringLiteral("partition"), NodeRole::Relation},
        {QStringLiteral("subpartition"), NodeRole::Relation},
        // SecondaryObject
        {QStringLiteral("sequence"), NodeRole::SecondaryObject},
        {QStringLiteral("event"), NodeRole::SecondaryObject},
        {QStringLiteral("type"), NodeRole::SecondaryObject},
        {QStringLiteral("domain"), NodeRole::SecondaryObject},
        {QStringLiteral("collation"), NodeRole::SecondaryObject},
        {QStringLiteral("characterSet"), NodeRole::SecondaryObject},
        {QStringLiteral("exception"), NodeRole::SecondaryObject},
        {QStringLiteral("synonym"), NodeRole::SecondaryObject},
        {QStringLiteral("databaseLink"), NodeRole::SecondaryObject},
        {QStringLiteral("tablespace"), NodeRole::SecondaryObject},
        {QStringLiteral("filegroup"), NodeRole::SecondaryObject},
        {QStringLiteral("placementPolicy"), NodeRole::SecondaryObject},
        {QStringLiteral("resourceGroup"), NodeRole::SecondaryObject},
        {QStringLiteral("parameter"), NodeRole::SecondaryObject},
        {QStringLiteral("variable"), NodeRole::SecondaryObject},
        {QStringLiteral("user"), NodeRole::SecondaryObject},
        {QStringLiteral("role"), NodeRole::SecondaryObject},
        // QueryUtility
        {QStringLiteral("query"), NodeRole::QueryUtility},
        {QStringLiteral("redisQuery"), NodeRole::QueryUtility},
        {QStringLiteral("redisKeys"), NodeRole::QueryUtility},
        {QStringLiteral("snippet"), NodeRole::QueryUtility},
        {QStringLiteral("queryLibrary"), NodeRole::QueryUtility},
        // KeyValueOrMessage
        {QStringLiteral("redisKey"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("etcdKey"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("etcdStatus"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("rabbitQueue"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("rabbitExchange"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("rabbitOverview"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("rabbitBindings"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("rabbitConsumers"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("kafkaTopic"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("kafkaGroup"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("kafkaBroker"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("zkNode"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("consulKey"), NodeRole::KeyValueOrMessage},
        {QStringLiteral("nacosConfig"), NodeRole::KeyValueOrMessage},
    };
    return kRoles.value(kind, NodeRole::Unknown);
}

quint32 nodeActionAllowedRoles(NodeAction action) {
    using A = NodeAction;
    switch (action) {
    // Universal
    case A::Separator:
    case A::Refresh:
    case A::CopyName:
        return kAll;
    case A::Definition:
    case A::ObjectProperties:
    case A::GenerateSql:
    case A::RenameObject:
    case A::ViewDependencies:
    case A::ViewDependents:
        return kNonGroup;

    // Connection-only
    case A::NewConnection:
    case A::NewGroup:
        return kConn | kGroup;
    case A::ViewConnection:
    case A::DuplicateConnection:
    case A::ServerAccounts:
    case A::ServerDashboard:
    case A::Connect:
    case A::Disconnect:
    case A::DisconnectAll:
    case A::EditConnection:
    case A::ToggleAutoConnect:
    case A::RenameConnection:
    case A::MoveConnection:
    case A::DeleteConnection:
    case A::ImportConnections:
    case A::ExportConnection:
    case A::FlushRedisAllDatabases:
    case A::OpenQueryLibrary:
        return kConn;

    case A::OpenScheduledJobs:
        return kConn | kFolder;

    // Group-only
    case A::RenameGroup:
    case A::DeleteGroup:
    case A::DisconnectGroup:
        return kGroup;

    // Query & Console
    case A::NewQuery:
        return kConn | kNs | kRel | kRoutine | kQuery | kUnknown;
    case A::CopyConnectionInfo:
        return kConn | kNs;
    case A::DbaTools:
        return kConn | kNs;

    // Namespace lifecycle
    case A::OpenDatabase:
    case A::CloseDatabase:
    case A::NewDatabase:
    case A::NewSchema:
    case A::DropNamespace:
    case A::RenameNamespace:
    case A::NamespaceProperties:
    case A::EditDatabase:
    case A::CopyDatabase:
    case A::DatabaseConsole:
    case A::RunDatabaseSqlFile:
    case A::DatabaseDictionary:
    case A::SetDatabaseTablespace:
        return kConn | kNs;
    case A::DumpDatabaseSql:
    case A::SearchDatabase:
        return kConn | kNs | kFolder;

    // Table / Folder creation & bulk ops
    case A::NewTable:
    case A::TableModel:
    case A::ImportTable:
    case A::ExportTable:
    case A::GenerateTableData:
    case A::Dictionary:
        return kConn | kNs | kFolder | kRel | kUnknown;
    case A::ManageTableGroup:
        return kFolder | kRel | kUnknown;
    case A::PasteTable:
        return kNs | kFolder | kRel | kUnknown;
    case A::RenameTableGroup:
    case A::DeleteTableGroup:
        return kFolder;
    case A::ClearAllTables:
    case A::DropAllTables:
        return kConn | kNs | kFolder | kRel | kUnknown;

    // Relation-level
    case A::Preview:
        return kRel | kFolder | kKv | kUnknown;
    case A::FastOpen:
    case A::TableViews:
    case A::AlterTable:
    case A::RenameTable:
    case A::DropTable:
    case A::DeleteRows:
    case A::TruncateTable:
    case A::CopyTable:
    case A::DumpTable:
    case A::MaintainTable:
    case A::CopyTableReference:
    case A::TablePermissions:
    case A::TableBI:
    case A::ShareTable:
    case A::ToggleFavoriteTable:
    case A::ManagePartitions:
        return kRel | kFolder | kUnknown;
    case A::MoveDb2Table:
    case A::InnoDbTablespaceTransport:
    case A::EditCqlTableOptions:
    case A::AddCqlColumn:
    case A::DropCqlColumn:
    case A::RenameCqlKeyColumn:
    case A::EditMaterializedViewSettings:
    case A::RefreshMaterializedView:
    case A::NewCqlIndex:
    case A::NewCqlView:
        return kFolder | kRel | kUnknown;
    case A::DropCqlIndex:
        return kChild | kUnknown;
    case A::EditCqlView:
    case A::RefreshDb2Mqt:
    case A::EditDb2Mqt:
    case A::DropDb2Mqt:
    case A::BuildSqlServerIndexedView:
        return kRel | kUnknown;
    case A::NewCqlTable:
    case A::NewSqlServerIndexedView:
    case A::NewDb2Mqt:
        return kConn | kNs | kFolder | kRel | kUnknown;

    // Table child
    case A::NewTableChild:
        return kFolder | kChild | kUnknown;
    case A::EditTableChild:
    case A::DeleteTableChild:
    case A::EnableTableChild:
    case A::DisableTableChild:
    case A::RefreshIndexStatistics:
    case A::EnableTrigger:
    case A::DisableTrigger:
    case A::TriggerFunction:
        return kChild | kUnknown;

    // Routine / Source design
    case A::NewSource:
    case A::NewSourceList:
        return kConn | kNs | kFolder | kRel | kRoutine | kChild | kSecondary | kUnknown;
    case A::EditSource:
    case A::DropSource:
    case A::DropCascade:
        return kNs | kRel | kRoutine | kChild | kSecondary | kUnknown;
    case A::CompileObject:
        return kRel | kRoutine | kChild | kSecondary | kUnknown;
    case A::BatchCompileInvalid:
        return kConn | kNs | kFolder | kUnknown;
    case A::CallSource:
    case A::DebugSource:
    case A::NewPackageBody:
        return kRoutine | kUnknown;
    case A::EditPackageSplit:
        return kFolder | kRoutine | kUnknown;

    // Sequence & Tablespace
    case A::NewSequence:
        return kConn | kNs | kFolder | kSecondary | kUnknown;
    case A::EditSequence:
        return kSecondary | kUnknown;
    case A::NewTablespace:
        return kConn | kNs | kFolder;
    case A::ManageTablespace:
        return kConn | kNs | kFolder | kRel | kChild | kSecondary;

    // Mongo / Redis / Specialized Workbenches
    case A::MongoCreateCollection:
        return kConn | kNs | kFolder | kRel | kUnknown;
    case A::MongoInsertDocument:
    case A::MongoCreateIndex:
    case A::MongoDropCollection:
        return kRel | kUnknown;
    case A::MongoEditIndex:
    case A::MongoDropIndex:
        return kChild | kUnknown;
    case A::BrowseRedisKeys:
        return kConn | kNs | kFolder | kQuery | kUnknown;
    case A::FlushRedisDatabase:
        return kNs | kUnknown;
    case A::OpenMongoWorkbench:
    case A::OpenSearchWorkbench:
    case A::OpenMqWorkbench:
    case A::OpenGraphWorkbench:
    case A::OpenOlapTsWorkbench:
    case A::OpenKvBrowser:
    case A::ManticoreManageObject:
    case A::DynamoManageTable:
    case A::ManageSearchIndex:
    case A::ManageHttpDocuments:
    case A::DesignGraphObject:
    case A::VectorCommands:
    case A::EtcdKeyCommands:
    case A::ZooKeeperCommands:
    case A::ConsulAclCommands:
    case A::NacosCommands:
    case A::KafkaCommands:
    case A::PulsarCommands:
    case A::RocketMqCommands:
    case A::RabbitMqCommands:
    case A::NatsCommands:
    case A::ArtemisCommands:
    case A::SqsCommands:
    case A::ServiceBusCommands:
    case A::PubSubCommands:
    case A::MqttCommands:
    case A::SalesforceQuery:
        return kConn | kNs | kFolder | kObject;

    // Snippets
    case A::NewSnippet:
    case A::NewSnippetGroup:
    case A::RenameSnippetGroup:
    case A::RemoveSnippetGroup:
    case A::EditSnippet:
    case A::OpenSnippet:
    case A::ReferenceSnippet:
    case A::ArchiveSnippet:
    case A::ArchivedSnippets:
    case A::ExportSnippet:
        return kFolder | kQuery | kUnknown;
    }
    return R(NodeRole::None);
}

QString nodeActionName(NodeAction action) {
    using A = NodeAction;
    switch (action) {
    case A::GenerateSql: return QStringLiteral("GenerateSql");
    case A::Separator: return QStringLiteral("Separator");
    case A::NewConnection: return QStringLiteral("NewConnection");
    case A::ViewConnection: return QStringLiteral("ViewConnection");
    case A::DuplicateConnection: return QStringLiteral("DuplicateConnection");
    case A::NewGroup: return QStringLiteral("NewGroup");
    case A::ServerAccounts: return QStringLiteral("ServerAccounts");
    case A::ServerDashboard: return QStringLiteral("ServerDashboard");
    case A::DbaTools: return QStringLiteral("DbaTools");
    case A::OpenScheduledJobs: return QStringLiteral("OpenScheduledJobs");
    case A::Connect: return QStringLiteral("Connect");
    case A::Disconnect: return QStringLiteral("Disconnect");
    case A::DisconnectGroup: return QStringLiteral("DisconnectGroup");
    case A::DisconnectAll: return QStringLiteral("DisconnectAll");
    case A::EditConnection: return QStringLiteral("EditConnection");
    case A::ToggleAutoConnect: return QStringLiteral("ToggleAutoConnect");
    case A::RenameConnection: return QStringLiteral("RenameConnection");
    case A::MoveConnection: return QStringLiteral("MoveConnection");
    case A::DeleteConnection: return QStringLiteral("DeleteConnection");
    case A::RenameGroup: return QStringLiteral("RenameGroup");
    case A::DeleteGroup: return QStringLiteral("DeleteGroup");
    case A::OpenDatabase: return QStringLiteral("OpenDatabase");
    case A::CloseDatabase: return QStringLiteral("CloseDatabase");
    case A::NewDatabase: return QStringLiteral("NewDatabase");
    case A::NewSchema: return QStringLiteral("NewSchema");
    case A::DropNamespace: return QStringLiteral("DropNamespace");
    case A::RenameNamespace: return QStringLiteral("RenameNamespace");
    case A::NamespaceProperties: return QStringLiteral("NamespaceProperties");
    case A::EditDatabase: return QStringLiteral("EditDatabase");
    case A::DatabaseConsole: return QStringLiteral("DatabaseConsole");
    case A::RunDatabaseSqlFile: return QStringLiteral("RunDatabaseSqlFile");
    case A::DumpDatabaseSql: return QStringLiteral("DumpDatabaseSql");
    case A::CopyDatabase: return QStringLiteral("CopyDatabase");
    case A::DatabaseDictionary: return QStringLiteral("DatabaseDictionary");
    case A::SearchDatabase: return QStringLiteral("SearchDatabase");
    case A::NewQuery: return QStringLiteral("NewQuery");
    case A::NewTable: return QStringLiteral("NewTable");
    case A::AlterTable: return QStringLiteral("AlterTable");
    case A::Refresh: return QStringLiteral("Refresh");
    case A::RefreshIndexStatistics: return QStringLiteral("RefreshIndexStatistics");
    case A::CopyName: return QStringLiteral("CopyName");
    case A::Preview: return QStringLiteral("Preview");
    case A::Definition: return QStringLiteral("Definition");
    case A::FastOpen: return QStringLiteral("FastOpen");
    case A::RenameTable: return QStringLiteral("RenameTable");
    case A::DropTable: return QStringLiteral("DropTable");
    case A::DeleteRows: return QStringLiteral("DeleteRows");
    case A::TruncateTable: return QStringLiteral("TruncateTable");
    case A::CopyTable: return QStringLiteral("CopyTable");
    case A::ImportTable: return QStringLiteral("ImportTable");
    case A::ExportTable: return QStringLiteral("ExportTable");
    case A::DumpTable: return QStringLiteral("DumpTable");
    case A::Dictionary: return QStringLiteral("Dictionary");
    case A::MaintainTable: return QStringLiteral("MaintainTable");
    case A::CopyTableReference: return QStringLiteral("CopyTableReference");
    case A::PasteTable: return QStringLiteral("PasteTable");
    case A::TablePermissions: return QStringLiteral("TablePermissions");
    case A::GenerateTableData: return QStringLiteral("GenerateTableData");
    case A::TableModel: return QStringLiteral("TableModel");
    case A::TableBI: return QStringLiteral("TableBI");
    case A::ShareTable: return QStringLiteral("ShareTable");
    case A::ManageTableGroup: return QStringLiteral("ManageTableGroup");
    case A::ToggleFavoriteTable: return QStringLiteral("ToggleFavoriteTable");
    case A::TableViews: return QStringLiteral("TableViews");
    case A::RenameTableGroup: return QStringLiteral("RenameTableGroup");
    case A::DeleteTableGroup: return QStringLiteral("DeleteTableGroup");
    case A::NewTableChild: return QStringLiteral("NewTableChild");
    case A::EditTableChild: return QStringLiteral("EditTableChild");
    case A::DeleteTableChild: return QStringLiteral("DeleteTableChild");
    case A::EnableTableChild: return QStringLiteral("EnableTableChild");
    case A::DisableTableChild: return QStringLiteral("DisableTableChild");
    case A::NewSource: return QStringLiteral("NewSource");
    case A::NewPackageBody: return QStringLiteral("NewPackageBody");
    case A::EditPackageSplit: return QStringLiteral("EditPackageSplit");
    case A::NewSourceList: return QStringLiteral("NewSourceList");
    case A::EditSource: return QStringLiteral("EditSource");
    case A::DropSource: return QStringLiteral("DropSource");
    case A::DropCascade: return QStringLiteral("DropCascade");
    case A::CompileObject: return QStringLiteral("CompileObject");
    case A::BatchCompileInvalid: return QStringLiteral("BatchCompileInvalid");
    case A::RenameObject: return QStringLiteral("RenameObject");
    case A::ObjectProperties: return QStringLiteral("ObjectProperties");
    case A::DebugSource: return QStringLiteral("DebugSource");
    case A::CallSource: return QStringLiteral("CallSource");
    case A::MongoCreateCollection: return QStringLiteral("MongoCreateCollection");
    case A::MongoInsertDocument: return QStringLiteral("MongoInsertDocument");
    case A::MongoCreateIndex: return QStringLiteral("MongoCreateIndex");
    case A::MongoEditIndex: return QStringLiteral("MongoEditIndex");
    case A::MongoDropIndex: return QStringLiteral("MongoDropIndex");
    case A::MongoDropCollection: return QStringLiteral("MongoDropCollection");
    case A::ImportConnections: return QStringLiteral("ImportConnections");
    case A::ExportConnection: return QStringLiteral("ExportConnection");
    case A::CopyConnectionInfo: return QStringLiteral("CopyConnectionInfo");
    case A::EnableTrigger: return QStringLiteral("EnableTrigger");
    case A::DisableTrigger: return QStringLiteral("DisableTrigger");
    case A::TriggerFunction: return QStringLiteral("TriggerFunction");
    case A::OpenQueryLibrary: return QStringLiteral("OpenQueryLibrary");
    case A::NewSnippet: return QStringLiteral("NewSnippet");
    case A::NewSnippetGroup: return QStringLiteral("NewSnippetGroup");
    case A::RenameSnippetGroup: return QStringLiteral("RenameSnippetGroup");
    case A::RemoveSnippetGroup: return QStringLiteral("RemoveSnippetGroup");
    case A::EditSnippet: return QStringLiteral("EditSnippet");
    case A::OpenSnippet: return QStringLiteral("OpenSnippet");
    case A::ReferenceSnippet: return QStringLiteral("ReferenceSnippet");
    case A::ArchiveSnippet: return QStringLiteral("ArchiveSnippet");
    case A::ArchivedSnippets: return QStringLiteral("ArchivedSnippets");
    case A::ExportSnippet: return QStringLiteral("ExportSnippet");
    case A::ClearAllTables: return QStringLiteral("ClearAllTables");
    case A::DropAllTables: return QStringLiteral("DropAllTables");
    case A::BrowseRedisKeys: return QStringLiteral("BrowseRedisKeys");
    case A::FlushRedisDatabase: return QStringLiteral("FlushRedisDatabase");
    case A::FlushRedisAllDatabases: return QStringLiteral("FlushRedisAllDatabases");
    case A::NewSequence: return QStringLiteral("NewSequence");
    case A::EditSequence: return QStringLiteral("EditSequence");
    case A::RefreshMaterializedView: return QStringLiteral("RefreshMaterializedView");
    case A::NewTablespace: return QStringLiteral("NewTablespace");
    case A::ManageTablespace: return QStringLiteral("ManageTablespace");
    case A::ManagePartitions: return QStringLiteral("ManagePartitions");
    case A::EditMaterializedViewSettings: return QStringLiteral("EditMaterializedViewSettings");
    case A::NewCqlIndex: return QStringLiteral("NewCqlIndex");
    case A::DropCqlIndex: return QStringLiteral("DropCqlIndex");
    case A::SetDatabaseTablespace: return QStringLiteral("SetDatabaseTablespace");
    case A::NewCqlView: return QStringLiteral("NewCqlView");
    case A::EditCqlView: return QStringLiteral("EditCqlView");
    case A::MoveDb2Table: return QStringLiteral("MoveDb2Table");
    case A::NewSqlServerIndexedView: return QStringLiteral("NewSqlServerIndexedView");
    case A::BuildSqlServerIndexedView: return QStringLiteral("BuildSqlServerIndexedView");
    case A::NewDb2Mqt: return QStringLiteral("NewDb2Mqt");
    case A::EditDb2Mqt: return QStringLiteral("EditDb2Mqt");
    case A::RefreshDb2Mqt: return QStringLiteral("RefreshDb2Mqt");
    case A::DropDb2Mqt: return QStringLiteral("DropDb2Mqt");
    case A::NewCqlTable: return QStringLiteral("NewCqlTable");
    case A::EditCqlTableOptions: return QStringLiteral("EditCqlTableOptions");
    case A::AddCqlColumn: return QStringLiteral("AddCqlColumn");
    case A::DropCqlColumn: return QStringLiteral("DropCqlColumn");
    case A::RenameCqlKeyColumn: return QStringLiteral("RenameCqlKeyColumn");
    case A::InnoDbTablespaceTransport: return QStringLiteral("InnoDbTablespaceTransport");
    case A::ManageSearchIndex: return QStringLiteral("ManageSearchIndex");
    case A::OpenSearchWorkbench: return QStringLiteral("OpenSearchWorkbench");
    case A::OpenMongoWorkbench: return QStringLiteral("OpenMongoWorkbench");
    case A::OpenMqWorkbench: return QStringLiteral("OpenMqWorkbench");
    case A::OpenGraphWorkbench: return QStringLiteral("OpenGraphWorkbench");
    case A::OpenOlapTsWorkbench: return QStringLiteral("OpenOlapTsWorkbench");
    case A::OpenKvBrowser: return QStringLiteral("OpenKvBrowser");
    case A::ManticoreManageObject: return QStringLiteral("ManticoreManageObject");
    case A::DynamoManageTable: return QStringLiteral("DynamoManageTable");
    case A::ManageHttpDocuments: return QStringLiteral("ManageHttpDocuments");
    case A::DesignGraphObject: return QStringLiteral("DesignGraphObject");
    case A::VectorCommands: return QStringLiteral("VectorCommands");
    case A::EtcdKeyCommands: return QStringLiteral("EtcdKeyCommands");
    case A::ZooKeeperCommands: return QStringLiteral("ZooKeeperCommands");
    case A::ConsulAclCommands: return QStringLiteral("ConsulAclCommands");
    case A::NacosCommands: return QStringLiteral("NacosCommands");
    case A::KafkaCommands: return QStringLiteral("KafkaCommands");
    case A::PulsarCommands: return QStringLiteral("PulsarCommands");
    case A::RocketMqCommands: return QStringLiteral("RocketMqCommands");
    case A::RabbitMqCommands: return QStringLiteral("RabbitMqCommands");
    case A::NatsCommands: return QStringLiteral("NatsCommands");
    case A::ArtemisCommands: return QStringLiteral("ArtemisCommands");
    case A::SqsCommands: return QStringLiteral("SqsCommands");
    case A::ServiceBusCommands: return QStringLiteral("ServiceBusCommands");
    case A::PubSubCommands: return QStringLiteral("PubSubCommands");
    case A::MqttCommands: return QStringLiteral("MqttCommands");
    case A::SalesforceQuery: return QStringLiteral("SalesforceQuery");
    case A::ViewDependencies: return QStringLiteral("ViewDependencies");
    case A::ViewDependents: return QStringLiteral("ViewDependents");
    }
    return QStringLiteral("Unknown");
}

bool isNodeActionAllowedOnKind(NodeAction action, const QString &kind, DatabaseKind driver) {
    const NodeRole role = (driver == DatabaseKind::PolarDbX && kind == QLatin1String("tableGroup"))
        ? NodeRole::SecondaryObject
        : classifyNodeKindRole(kind);
    return (nodeActionAllowedRoles(action) & nodeRoleMask(role)) != 0;
}

QVector<NodeAction> findNodeActionPolicyViolations(const QVector<NodeAction> &actions,
                                                   const QString &kind,
                                                   DatabaseKind driver) {
    QVector<NodeAction> violations;
    for (const auto action : actions) {
        if (!isNodeActionAllowedOnKind(action, kind, driver) && !violations.contains(action))
            violations << action;
    }
    return violations;
}

QVector<NodeAction> sanitizeNodeActions(const QVector<NodeAction> &actions,
                                        const QString &kind,
                                        DatabaseKind driver) {
    QVector<NodeAction> out;
    out.reserve(actions.size());
    QSet<int> seen;
    for (const auto action : actions) {
        if (action == NodeAction::Separator) {
            if (!out.isEmpty() && out.last() != NodeAction::Separator) out << action;
            continue;
        }
        if (!isNodeActionAllowedOnKind(action, kind, driver)) continue;
        const int id = static_cast<int>(action);
        if (seen.contains(id)) continue;
        seen.insert(id);
        out << action;
    }
    while (!out.isEmpty() && out.last() == NodeAction::Separator) out.removeLast();
    return out;
}

} // namespace quesail
