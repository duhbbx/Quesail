// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "navigation_menu_spec.hpp"
#include "node_action_policy.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/package_design.hpp"
#include "trigger_design.hpp"
#include "source_design.hpp"
#pragma once
#include "catalog.hpp"
#include "namespace_design.hpp"
#include "document_commands.hpp"
#include "bulk_tables.hpp"
#include "database_tools.hpp"
#include "server_dashboard.hpp"
#include "view_design.hpp"
#include "routine_design.hpp"
#include "sequence_design.hpp"
#include "object_management.hpp"
#include "object_dependencies.hpp"
#include "extended_objects.hpp"
#include "mysql_event_design.hpp"
#include "tablespaces.hpp"
#include "http_documents.hpp"
#include "vector_service.hpp"
#include "innodb_tablespace_transport.hpp"
#include "debugger.hpp"
#include "server_accounts.hpp"
#include "sql_file_task.hpp"
#include "sqlserver_indexed_views.hpp"
#include "cql_table_design.hpp"
#include "search_index.hpp"
#include "manticore.hpp"
#include "access.hpp"
#include "db2_materialized_query.hpp"
#include "table_design.hpp"
#include <QUuid>
namespace quesail {
inline QVector<NodeAction> baseNodeActions(const QString& kind,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) {
    using A=NodeAction;
    const auto details = [&](QVector<A> actions) {
        if (supportsObjectProperties(driver, kind)) actions << A::ObjectProperties;
        return actions;
    };
    if (isGenericJdbc(driver)) {
        if (kind=="function" || kind=="procedure") return {A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (kind=="parameters") return {A::Refresh,A::CopyName};
    }
    if (driver == DatabaseKind::MariaDB) {
        if (kind == "tablespaces") return {A::Refresh, A::CopyName};
        if (kind == "tablespace") return {A::ObjectProperties, A::CopyName};
    }
    if (kind == "serverAccounts") return {A::ServerAccounts};
    if (kind == "scheduledJobs") return {A::OpenScheduledJobs};
    if (kind == "events" && supportsMysqlEvents(driver)) return {A::NewSource, A::Separator, A::Refresh, A::CopyName};
    if (kind == "event" && supportsMysqlEvents(driver)) return {A::EditSource, A::NewSource, A::DropSource, A::Separator, A::Definition, A::ObjectProperties, A::Refresh, A::CopyName};
    if (driver == DatabaseKind::SQLServer && kind == "filegroups") return {A::NewTablespace, A::ManageTablespace, A::Separator, A::Refresh, A::CopyName};
    if (driver == DatabaseKind::SQLServer && kind == "filegroup") return {A::ObjectProperties, A::ManageTablespace, A::Separator, A::Refresh, A::CopyName};
    if (kind == "partitions" || kind == "subpartitions" || kind == "partitionFunctions" || kind == "partitionSchemes") return {A::ManagePartitions, A::Separator, A::Refresh, A::CopyName};
    if (kind == "partition" || kind == "subpartition") return {A::Preview, A::ManagePartitions, A::Separator, A::Definition, A::Refresh, A::CopyName};
    if (kind == "partitionFunction" || kind == "partitionScheme") return {A::ManagePartitions, A::Definition, A::Refresh, A::CopyName};
    if (kind == "characterSets") return {A::Refresh, A::CopyName};
    if (kind == "characterSet") return {A::Definition, A::ObjectProperties, A::Refresh, A::CopyName};
    if (isExtendedObjectFolderKind(kind)) return {A::NewSource, A::Separator, A::Refresh, A::CopyName};
    if (isExtendedObjectKind(kind) && (kind != "tableGroup" || driver == DatabaseKind::PolarDbX)) {
        QVector<A> actions;
        if (kind == "foreignTable" || kind == "dynamicTable") actions << A::Preview << A::NewQuery;
        if (supportsExtendedObjectEdit(driver, kind)) actions << A::EditSource;
        actions << A::NewSource << A::DropSource;
        if (supportsExtendedObjectCascade(driver, kind)) actions << A::DropCascade;
        if (supportsExtendedObjectToggle(driver, kind)) actions << A::Separator << A::EnableTrigger << A::DisableTrigger;
        return actions << A::Separator << A::Definition << A::ObjectProperties << A::Refresh << A::CopyName;
    }
    if (tablespaceFamily(driver) != TablespaceFamily::Unsupported) {
        if (driver == DatabaseKind::ClickHouse) {
            if (kind == "tablespaces") return {A::ManageTablespace, A::Separator, A::Refresh, A::CopyName};
            if (kind == "tablespace") return {A::ObjectProperties, A::ManageTablespace, A::Separator, A::Refresh, A::CopyName};
        }
        if (kind == "tablespaces") {
            if (driver == DatabaseKind::OceanBase) return {A::NewTablespace, A::ManageTablespace, A::Separator, A::Refresh, A::CopyName};
            return {A::NewTablespace, A::Separator, A::Refresh, A::CopyName};
        }
        if (kind == "tablespace") return {A::ObjectProperties, A::ManageTablespace, A::Separator, A::CopyName};
    }
    if(supportsPackages(driver)) {
        if(kind=="packages")return {A::NewSource,A::EditPackageSplit,A::Separator,A::Refresh,A::CopyName};
        if(isPackageObject(kind)) {
            QVector<A> actions{A::EditSource, A::EditPackageSplit};
            if(kind=="package")actions<<A::NewPackageBody<<A::NewSource;
            if(supportsObjectCompile(driver,kind))actions<<A::CompileObject;
            if(kind!="packageBody" || supportsPackageBodyDrop(driver))actions<<A::DropSource;
            return actions<<A::Separator<<A::GenerateSql<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
        }
    }
    if (supportsSequences(driver) && kind == "sequences")
        return {A::NewSequence,A::NewSource,A::Separator,A::Refresh,A::CopyName};
    if (supportsSequences(driver) && kind == "sequence") {
        QVector<A> actions{A::EditSequence};
        if (supportsSequenceAlter(driver)) actions << A::EditSource;
        actions << A::NewSequence << A::NewSource << A::DropSource;
        if (supportsSequenceCascade(driver)) actions << A::DropCascade;
        if (supportsObjectRename(driver, kind)) actions << A::RenameObject;
        return actions << A::Separator << A::GenerateSql << A::Definition << A::ObjectProperties << A::Refresh << A::CopyName;
    }
    if (kind == "queryLibrary" || kind == "queryLibraryFile") return {A::OpenQueryLibrary};
    if(isMySqlFamily(driver)) {
        if(kind=="querySnippets") return {A::OpenQueryLibrary,A::Separator,A::NewSnippet,A::NewSnippetGroup,A::ArchivedSnippets,A::Refresh};
        if(kind=="snippetGroup") return {A::OpenQueryLibrary,A::Separator,A::NewSnippet,A::NewSnippetGroup,A::RenameSnippetGroup,A::RemoveSnippetGroup,A::ArchivedSnippets,A::Refresh};
        if(kind=="querySnippet") return {A::OpenSnippet,A::ReferenceSnippet,A::EditSnippet,A::ExportSnippet,A::Separator,A::ArchiveSnippet};
    }
    if(kind=="root") return {A::NewConnection,A::NewGroup,A::ImportConnections,A::Separator,A::DisconnectAll};
    if(kind=="group") return {A::NewConnection,A::NewGroup,A::Separator,A::DisconnectGroup,A::RenameGroup,A::DeleteGroup,A::Refresh};
    if (kind=="connection") return buildConnectionActions(driver, opened);
    if (driver==DatabaseKind::ManticoreSearch) {
        if (kind=="tables") return buildSqlTablesFolderActions(driver,kind,{A::ManticoreManageObject});
        if (kind=="table") return buildSqlTableActions(driver,{A::ManticoreManageObject});
        if (kind=="materializedViews") return buildSqlViewsFolderActions(driver,kind,{A::ManticoreManageObject});
        if (kind=="materializedView") return buildSqlViewActions(driver,kind,{A::ManticoreManageObject});
        if (kind=="functions") return {A::ManticoreManageObject,A::Refresh};
        if (kind=="function") return {A::Definition,A::ObjectProperties,A::ManticoreManageObject,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes") return buildSqlTableChildFolderActions(driver,kind,{A::Preview,A::ManticoreManageObject});
        if (kind=="column" || kind=="index") return buildSqlTableChildActions(driver,kind,{A::ManticoreManageObject});
        if (kind=="manticoreAccounts" || kind=="manticoreAccount") return {A::ServerAccounts,A::Preview,A::Refresh};
        if (kind=="nativeWireInfo") return {A::Preview,A::CopyName};
    }
    if ((driver==DatabaseKind::SQLite || driver==DatabaseKind::PrestoSql) && kind=="builtin")
        return {A::ObjectProperties,A::Separator,A::Refresh,A::CopyName};
    if (driver==DatabaseKind::PrestoSql && kind=="prestoBuiltins") return {A::Refresh,A::CopyName};
    if(supportsSourceDesign(driver,"trigger")) {
        if(kind=="triggers")return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
        if(kind=="trigger"){
            QVector<A> a{A::EditSource,A::NewSource,A::DropSource};
            if(supportsObjectRename(driver,kind))a<<A::RenameObject;
            if(supportsTriggerState(driver))a<<A::Separator<<A::EnableTrigger<<A::DisableTrigger;
            if(usesPostgresTriggers(driver))a<<A::TriggerFunction;
            if(supportsObjectCompile(driver,kind))a<<A::CompileObject;
            return a<<A::Separator<<A::GenerateSql<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
        }
    }
    if (driver==DatabaseKind::GBase8a && kind=="trigger")
        return {A::Definition,A::Refresh,A::CopyName};
    if (driver==DatabaseKind::Informix || driver==DatabaseKind::GBase8s) {
        if (kind=="triggers") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="trigger") return {A::EditSource,A::DropSource,A::GenerateSql,A::Definition,A::Refresh,A::CopyName};
    }
    if(kind=="trigger" || kind=="triggers")return {A::Refresh,A::CopyName};
    const auto routineKind = kind=="functions" ? QString("function") :
                             kind=="procedures" ? QString("procedure") : kind;
    if (isRoutineObject(routineKind) && supportsSourceDesign(driver,routineKind)) {
        if (!isRoutineObject(kind)) return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
        QVector<A> actions{A::EditSource,A::CallSource};
        if(debugCapabilities(driver).backend!=DebugBackend::None || supportsAssistedRoutineDebug(driver) ||
            driver==DatabaseKind::CockroachDb || driver==DatabaseKind::SunDb)actions<<A::DebugSource;
        if(supportsObjectCompile(driver,kind))actions<<A::CompileObject;
        actions<<A::NewSource<<A::DropSource;
        if(supportsObjectCascade(driver,kind))actions<<A::DropCascade;
        if(supportsObjectRename(driver,kind))actions<<A::RenameObject;
        return actions<<A::Separator<<A::GenerateSql<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
    }
    if(isRoutineObject(kind) && supportsObjectProperties(driver,kind))
        return {A::ObjectProperties,A::Separator,A::Refresh,A::CopyName};
    if(kind=="functions" || kind=="procedures")return {A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleHypertables")
        return {A::NewTable,A::Separator,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleAggregates")
        return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleChunks")
        return {A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleChunk")
        return {A::Preview,A::NewQuery,A::CopyName};
    if (kind == "k8s_namespace")
        return {A::Preview, A::Separator, A::Refresh, A::CopyName};
    if (QStringList{"ssh_terminal", "ssh_sftp", "ssh_forwards", "ssh_processes", "ssh_monitor",
                    "ssh_systemd", "ssh_nginx", "ssh_docker", "ssh_frp",
                    "ssh_dns", "ssh_firewall", "ssh_python", "ssh_updates", "ssh_file_search",
                    "storage_bucket", "k8s_resource_kind", "ldap_entry"}.contains(kind))
        return {A::Preview, A::CopyName};
    if (isCqlFamily(driver)) {
        if (kind == "schema") return buildSqlNamespaceActions(driver, kind, opened, {A::NewCqlTable});
        if (kind == "tables") return buildSqlTablesFolderActions(driver, kind, {A::NewCqlTable});
        if (kind == "views") return buildSqlViewsFolderActions(driver, kind, {A::NewCqlView});
        if (kind == "table") return buildSqlTableActions(driver, {A::EditCqlTableOptions, A::AddCqlColumn, A::DropCqlColumn, A::RenameCqlKeyColumn, A::NewCqlIndex, A::NewCqlView, A::DropSource});
        if (kind == "view") return buildSqlViewActions(driver, kind);
        if (kind == "indexes") return {A::NewCqlIndex, A::Refresh, A::CopyName};
        if (kind == "index") return {A::ObjectProperties, A::DropCqlIndex, A::Refresh, A::CopyName};
        if (QStringList{"types","functions","aggregates","triggers"}.contains(kind)) return {A::Refresh, A::CopyName};
        if (QStringList{"type","function","aggregate","trigger"}.contains(kind)) return {A::Definition, A::ObjectProperties, A::CopyName};
    }
    if (hasOlapWorkbench(driver)) {
        if (kind=="externalCatalogs") return {A::Refresh,A::CopyName};
        if (kind=="externalCatalog") return {A::Definition,A::Refresh,A::CopyName};
        if (kind=="externalCatalogDb") return {A::NewQuery,A::Refresh,A::CopyName};
        if (kind=="externalCatalogTable") return {A::Preview,A::Definition,A::NewQuery,A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::Access && kind=="accessSavedQuery")
        return {A::Definition,A::ObjectProperties,A::CopyName};
    if (driver==DatabaseKind::Materialize) {
        if (kind=="builtin") return {A::ObjectProperties,A::CopyName};
        if (kind=="builtins") return {A::Refresh,A::CopyName};
        if (kind=="index") return buildSqlTableChildActions(driver,kind,{A::DropSource});
        if (kind=="streamSources" || kind=="streamSinks") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="streamSource") return {A::Preview,A::Definition,A::ObjectProperties,A::DropSource,A::DropCascade,A::Refresh,A::CopyName};
        if (kind=="streamSink") return {A::Definition,A::ObjectProperties,A::DropSource,A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::RisingWave) {
        if (kind=="streamSource") return {A::Definition,A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="streamSink") return {A::Definition,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="streamSources" || kind=="streamSinks") return {A::NewSource,A::Refresh,A::CopyName};
    }
    if (isStreamingSql(driver) && kind.startsWith("stream"))
        return {A::Preview,A::NewQuery,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind.startsWith("timescale"))
        return {A::Preview,A::NewQuery,A::Refresh,A::CopyName};
    if (kind == "nativeWireInfo") return {A::Preview,A::CopyName};
    if (driver==DatabaseKind::Kylin && QStringList{"kylinUser","kylinGroup","kylinAccess","kylinLogicalView","kylinInternalTable"}.contains(kind))
        return {A::ObjectProperties,A::CopyName};
    if (QStringList{"tdStables","tdChildren","hivePartitions","iotdbDevices","iotdbMeasurements"}.contains(kind))
        return {A::Refresh,A::CopyName};
    if (kind=="iotdbDevice") return {A::Preview,A::Definition,A::NewQuery,A::Refresh,A::CopyName};
    if (driver==DatabaseKind::Pulsar) {
        if (kind=="pulsarTopic") return {A::Preview,A::PulsarCommands,A::Refresh,A::CopyName};
        if (kind=="pulsarPartition") return {A::Preview,A::PulsarCommands,A::CopyName};
        if (kind=="pulsarTenant" || kind=="pulsarTopics" || kind=="pulsarTenants" ||
            kind=="pulsarSubscriptions" || kind=="pulsarPartitions") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="pulsarNamespace") return {A::Refresh,A::CopyName};
        if (kind=="pulsarSubscription") return {A::Preview,A::CopyName};
    }
    if (driver==DatabaseKind::Artemis && (kind=="artemisQueue" || kind=="artemisAddress"))
        return {A::Preview,A::ArtemisCommands,A::CopyName};
    if (driver==DatabaseKind::Sqs && kind=="sqsQueue") return {A::Preview,A::SqsCommands,A::CopyName};
    if (driver==DatabaseKind::ServiceBus) {
        if (kind=="serviceBusQueue" || kind=="serviceBusSubscription")
            return {A::Preview,A::ServiceBusCommands,A::CopyName};
        if (kind=="serviceBusTopic") return {A::Preview,A::ServiceBusCommands,A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::PubSub && (kind=="pubSubTopic" || kind=="pubSubSubscription"))
        return {A::Preview,A::PubSubCommands,A::CopyName};
    if (isHttpMessageBrowser(driver)) {
        if (kind == "messageGroup" || kind == "serviceBusTopic") return {A::Preview,A::Refresh,A::CopyName};
        if (kind == "messageResource" || kind == "serviceBusSubscription") return {A::Preview,A::CopyName};
    }
    if (driver == DatabaseKind::Nats) {
        if (kind=="natsStreams") return {A::OpenMqWorkbench,A::Preview,A::Refresh,A::CopyName};
        if (kind=="natsStream") return {A::OpenMqWorkbench,A::Preview,A::NatsCommands,A::Refresh,A::CopyName};
        if (kind=="natsConsumer" || kind=="natsInfo") return {A::OpenMqWorkbench,A::Preview,A::CopyName};
    }
    if (driver==DatabaseKind::DynamoDb) {
        if (kind=="dynamoTables") return {A::Preview,A::DynamoManageTable,A::Refresh};
        if (kind=="dynamoTable") return {A::Preview,A::Definition,A::DynamoManageTable,A::CopyName};
    }
    if (supportsHttpDocumentEditor(driver,kind))
        return {A::Preview,A::ManageHttpDocuments,A::CopyName};
    if (driver==DatabaseKind::CouchDb && kind=="couchdbDatabases") return {A::Preview,A::Refresh};
    if (driver==DatabaseKind::HBase && kind=="hbaseTables") return {A::Preview,A::Refresh};
    if (driver==DatabaseKind::HBase && kind=="hbaseTable") return {A::Preview,A::Definition,A::CopyName};
    if (driver == DatabaseKind::CosmosDb && kind.startsWith("cosmos"))
        return kind == "cosmosContainer" ? QVector<A>{A::Preview,A::CopyName} : QVector<A>{A::Preview,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::RavenDb && kind.startsWith("raven"))
        return kind == "ravenCollection" ? QVector<A>{A::Preview,A::CopyName} : QVector<A>{A::Preview,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::Firestore) {
        if (kind == "firestoreCollections") return {A::Preview,A::Refresh,A::CopyName};
        if (kind == "firestoreCollection") return {A::Preview,A::CopyName};
    }
    if (driver == DatabaseKind::Couchbase && kind.startsWith("couchbase")) {
        if (kind == "couchbaseCollection") return {A::Preview,A::CopyName};
        return {A::Preview,A::Refresh,A::CopyName};
    }
    if (supportsSearchIndexManagement(driver)) {
        const bool workbench = isSearchService(driver);
        if (kind == "searchIndex") {
            if (workbench) return {A::OpenSearchWorkbench,A::Preview,A::Definition,A::GenerateTableData,A::ManageSearchIndex,A::Refresh,A::CopyName};
            return {A::Preview,A::Definition,A::GenerateTableData,A::ManageSearchIndex,A::Refresh,A::CopyName};
        }
        if (kind == "searchAlias") {
            if (workbench) return {A::OpenSearchWorkbench,A::Preview,A::Definition,A::CopyName};
            return {A::Preview,A::Definition,A::CopyName};
        }
        if (kind == "searchIndexes") {
            if (workbench) return {A::OpenSearchWorkbench,A::Preview,A::ManageSearchIndex,A::Refresh};
            return {A::Preview,A::ManageSearchIndex,A::Refresh};
        }
        if (kind == "searchAliases") {
            if (workbench) return {A::OpenSearchWorkbench,A::Preview,A::Refresh};
            return {A::Preview,A::Refresh};
        }
        if (workbench && kind == "httpServiceInfo") return {A::OpenSearchWorkbench,A::Preview,A::CopyName};
        if (workbench && kind == "searchTemplates") return {A::OpenSearchWorkbench,A::Preview,A::Refresh};
        if (workbench && kind == "searchTemplate") return {A::OpenSearchWorkbench,A::Preview,A::Definition,A::CopyName};
    }
    if (supportsVectorService(driver)) {
        if (kind == "vectorDatabases" || kind == "vectorCollections" || kind == "vectorIndexes" ||
            kind == "vectorPartitions" || kind == "vectorAliases" || kind == "vectorTenants" || kind == "vectorPropertyIndexes")
            return {A::Preview,A::VectorCommands,A::Refresh,A::CopyName};
        if (kind == "vectorDatabase")
            return {A::Preview,A::Definition,A::VectorCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind == "vectorCollection" || kind == "vectorPartition" || kind == "vectorIndex" ||
            kind == "vectorAlias" || kind == "vectorTenant" || kind == "vectorPropertyIndex")
            return {A::Preview,A::Definition,A::VectorCommands,A::Refresh,A::CopyName};
        if (kind == "vectorFields") return {A::Preview,A::VectorCommands,A::Refresh};
        if (kind == "vectorField") return {A::Definition,A::VectorCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Nacos) {
        if (kind=="nacosNamespaces" || kind=="nacosNamespace")
            return {A::Preview,A::NacosCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="nacosConfig") return {A::Preview,A::NacosCommands,A::CopyName};
    } if (driver==DatabaseKind::Apollo && (kind=="apolloApps" || kind=="apolloApp" || kind=="apolloEnvCluster" || kind=="apolloNamespace")) return {A::Preview,A::Refresh,A::CopyName}; else if (driver==DatabaseKind::Apollo && kind=="apolloItem") return {A::Preview,A::CopyName};
    if (driver==DatabaseKind::Consul) {
        if (kind=="consulKeys" || kind=="consulPrefix")
            return {A::Preview,A::EtcdKeyCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="consulKey") return {A::Preview,A::EtcdKeyCommands,A::CopyName};
        if (kind=="consulAcl")
            return {A::Preview,A::Refresh};
        if (kind=="consulTokens" || kind=="consulRoles" || kind=="consulPolicies")
            return {A::Preview,A::ConsulAclCommands,A::Refresh};
        if (kind=="consulToken" || kind=="consulRole" || kind=="consulPolicy")
            return {A::Preview,A::ConsulAclCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Mqtt) {
        if (kind=="mqttTopics") return {A::Preview,A::MqttCommands,A::Refresh,A::CopyName};
        if (kind=="mqttTopic" || kind=="httpServiceInfo") return {A::Preview,A::MqttCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Salesforce) {
        if (kind=="salesforceObjects") return {A::Preview,A::Refresh};
        if (kind=="salesforceObject") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="salesforceField") return {A::Preview,A::CopyName};
    }
    if (isHttpMetadataService(driver) && !usesRemoteSqliteDialect(driver))
        return kind == "httpServiceInfo" ? QVector<A>{A::Preview,A::CopyName} : QVector<A>{A::CopyName};
    if(driver==DatabaseKind::NebulaGraph) {
        if(kind=="nebulaSpace") return {A::OpenGraphWorkbench,A::NewQuery,A::Definition,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="nebulaTag" || kind=="nebulaEdge") return {A::OpenGraphWorkbench,A::Preview,A::Definition,A::NewQuery,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="nebulaTags" || kind=="nebulaEdges") return {A::OpenGraphWorkbench,A::DesignGraphObject,A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if(driver==DatabaseKind::Neo4j) {
        if(kind=="database") return {A::OpenGraphWorkbench,opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,
            A::NewQuery,A::DumpDatabaseSql,A::DropNamespace,A::DropCascade,A::Refresh,A::CopyName};
        if(kind=="neoLabel" || kind=="neoType") return {A::OpenGraphWorkbench,A::Preview,A::NewQuery,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="neoLabels" || kind=="neoTypes" || kind=="neoIndexes" || kind=="neoConstraints")
            return {A::OpenGraphWorkbench,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="neoIndex" || kind=="neoConstraint") return {A::Definition,A::DesignGraphObject,A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if(driver==DatabaseKind::ZooKeeper) {
        if(kind=="zooNode") return {A::Preview,A::ZooKeeperCommands,A::SearchDatabase,A::NewQuery,A::Refresh,A::CopyName};
        if(kind=="zooStatus") return {A::Preview,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::RocketMq) {
        if (kind=="rocketQueue") return {A::OpenMqWorkbench,A::Preview,A::RocketMqCommands,A::CopyName};
        if (kind=="rocketTopic") return {A::OpenMqWorkbench,A::Preview,A::RocketMqCommands,A::Refresh,A::CopyName};
        if (QStringList{"rocketTopics","rocketGroups","rocketOffsets"}.contains(kind))
            return {A::OpenMqWorkbench,A::Preview,A::Refresh,A::CopyName};
        if (QStringList{"rocketBrokers","rocketQueues","rocketGroup"}.contains(kind))
            return {A::OpenMqWorkbench,A::Preview,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::Kafka) {
        if (kind=="kafkaTopic") return {A::OpenMqWorkbench,A::Preview,A::KafkaCommands,A::Refresh,A::CopyName};
        if (kind=="kafkaPartition") return {A::OpenMqWorkbench,A::Preview,A::KafkaCommands,A::CopyName};
        if (kind=="kafkaTopics") return {A::OpenMqWorkbench,A::Preview,A::KafkaCommands,A::Refresh,A::CopyName};
        if (kind=="kafkaGroups") return {A::OpenMqWorkbench,A::Preview,A::Refresh,A::CopyName};
        if (kind=="kafkaBrokers" || kind=="kafkaGroup") return {A::OpenMqWorkbench,A::Preview,A::CopyName};
        return {A::CopyName};
    }
    if(isEtcd(driver)) {
        if (kind=="etcdKeys" || kind=="etcdDirectory")
            return {A::Preview,A::EtcdKeyCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="etcdKey" || kind=="etcdStatus") return {A::Preview,A::EtcdKeyCommands,A::CopyName};
        return {};
    }
    if(driver==DatabaseKind::RabbitMq) {
        if(QStringList{"rabbitVhosts","rabbitVhost","rabbitQueues","rabbitExchanges"}.contains(kind))
            return {A::OpenMqWorkbench,A::Preview,A::Refresh,A::CopyName};
        if(kind=="rabbitQueue" || kind=="rabbitExchange") return {A::OpenMqWorkbench,A::Preview,A::RabbitMqCommands,A::CopyName};
        if(QStringList{"rabbitOverview","rabbitBindings","rabbitConsumers"}.contains(kind))
            return {A::OpenMqWorkbench,A::Preview,A::CopyName};
        return {};
    }
    if(isRedisFamily(driver)) {
        if(kind=="redisDatabase")return {A::BrowseRedisKeys,A::NewQuery,A::SearchDatabase,
            A::NamespaceProperties,A::DumpDatabaseSql,A::Separator,A::FlushRedisDatabase,A::Separator,A::CopyName};
        if(kind=="redisQuery")return {A::NewQuery,A::CopyName};
        if(kind=="redisKeys")return {A::BrowseRedisKeys,A::NewQuery,A::Refresh};
        if(kind=="redisKey")return {A::Preview,A::CopyName};
        return {};
    }
    if(isMongoFamily(driver)) {
        if(kind=="database") return {A::OpenMongoWorkbench,opened?A::CloseDatabase:A::OpenDatabase,A::NewQuery,
                                    A::MongoCreateCollection,A::NamespaceProperties,A::DropNamespace,
                                    A::SearchDatabase,A::DumpDatabaseSql,A::Separator,A::Refresh,A::CopyName};
        if(kind=="mongoCollections") return {A::OpenMongoWorkbench,A::MongoCreateCollection,A::Refresh,A::CopyName};
        if(kind=="mongoCollection") return {A::OpenMongoWorkbench,A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Separator,
            A::GenerateTableData,A::MongoInsertDocument,A::MongoCreateIndex,A::MongoDropCollection,A::Separator,A::Refresh,A::CopyName};
        if(kind=="index") return {A::OpenMongoWorkbench,A::Definition,A::ObjectProperties,A::MongoEditIndex,A::MongoDropIndex,A::Separator,A::CopyName};
        return {A::CopyName};
    }
    if (driver == DatabaseKind::Unknown && QStringList{"database", "schema"}.contains(kind))
        return {opened ? A::CloseDatabase : A::OpenDatabase, A::Separator, A::Refresh, A::CopyName};
    if (isSqlTabularNavigationDriver(driver)) {
        if (kind == "database" || kind == "schema") {
            QVector<A> extra;
            if (driver == DatabaseKind::Databend && kind == "database") extra << A::NewSequence;
            return buildSqlNamespaceActions(driver, kind, opened, extra);
        }
        if (kind == "tables" || kind == "tableGroup") return buildSqlTablesFolderActions(driver, kind);
        if (kind == "table") return buildSqlTableActions(driver);
        if (kind == "views" || kind == "materializedViews") return buildSqlViewsFolderActions(driver, kind);
        if (kind == "view" || kind == "materializedView") return buildSqlViewActions(driver, kind);
        if (QStringList{"columns","indexes","primaryKeys","foreignKeys","checks","constraints"}.contains(kind))
            return buildSqlTableChildFolderActions(driver, kind);
        if (QStringList{"column","index","primaryKey","foreignKey","check","constraint"}.contains(kind))
            return buildSqlTableChildActions(driver, kind);
    }
    if (isRoutineObject(kind)) {
        QVector<A> actions;
        if (supportsSourceDesign(driver, kind)) {
            actions << A::EditSource << A::CallSource << A::DebugSource;
            if (supportsObjectCompile(driver, kind)) actions << A::CompileObject;
            actions << A::NewSource << A::DropSource;
            if (supportsObjectCascade(driver, kind)) actions << A::DropCascade;
            actions << A::Separator;
        }
        actions << A::Definition;
        return details(actions << A::Refresh << A::CopyName);
    }
    if (kind == "functions" || kind == "procedures") {
        auto object = kind;
        object.chop(1);
        if (supportsSourceDesign(driver, object)) {
            QVector<A> actions{A::NewSource, A::Separator};
            if (driver == DatabaseKind::Dameng || usesOracleSql(driver))
                actions << A::BatchCompileInvalid;
            return actions << A::Refresh << A::CopyName;
        }
    }
    if (QStringList{"views","columns","indexes","functions","procedures","parameters","variables","placementPolicies","resourceGroups"}.contains(kind))
        return {A::Refresh, A::CopyName};
    if (kind == "constraint") return {A::Definition, A::CopyName};
    if (kind == "placementPolicy" || kind == "resourceGroup") return {A::Definition, A::Refresh, A::CopyName};
    if(kind=="note" || kind.isEmpty()) return {};
    return {A::CopyName};
}
inline bool supportsFolderBatchCompile(DatabaseKind driver, const QString& kind) {
    if (kind == QLatin1String("views"))
        return supportsObjectCompile(driver, QStringLiteral("view"));
    if (kind == QLatin1String("materializedViews"))
        return supportsObjectCompile(driver, QStringLiteral("materializedView"));
    if (kind == QLatin1String("functions"))
        return supportsObjectCompile(driver, QStringLiteral("function"));
    if (kind == QLatin1String("procedures"))
        return supportsObjectCompile(driver, QStringLiteral("procedure"));
    if (kind == QLatin1String("triggers"))
        return supportsObjectCompile(driver, QStringLiteral("trigger"));
    if (kind == QLatin1String("packages"))
        return supportsObjectCompile(driver, QStringLiteral("package"));
    if (kind == QLatin1String("schema"))
        return supportsBatchCompile(driver);
    if (kind == QLatin1String("database"))
        return !usesSchemaAtConnection(driver) &&
               (driver == DatabaseKind::OceanBase || driver == DatabaseKind::Firebird ||
                driver == DatabaseKind::GoldenDb);
    return false;
}
inline QVector<NodeAction> rawNodeActions(const QString& kind,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) {
    using A=NodeAction;
    auto actions=baseNodeActions(kind,opened,driver);
    enrichSqlNamespaceActions(actions,driver,kind);
    const bool sourceScope=kind=="schema" || (kind=="database" &&
        (isMySqlFamily(driver) || routineSqlKind(driver)==DatabaseKind::MySQL || driver==DatabaseKind::SQLite || driver==DatabaseKind::Firebird)) ||
        (kind=="connection" && (driver==DatabaseKind::ClickHouse || driver==DatabaseKind::Firebird));
    if(sourceScope && !actions.contains(A::NewSourceList) &&
       (supportsSourceDesign(driver,"function") || supportsSourceDesign(driver,"procedure") || supportsSourceDesign(driver,"trigger"))) {
        const auto refresh=actions.indexOf(A::Refresh);
        actions.insert(refresh<0?actions.size():refresh,A::NewSourceList);
    }
    if ((kind == "database" || kind == "schema") && !isCommandDatabase(driver) &&
        !isMongoFamily(driver) && !isRedisFamily(driver) && !isGraphDatabase(driver) &&
        driver != DatabaseKind::Unknown) {
        const auto afterDump = actions.indexOf(A::DumpDatabaseSql);
        const auto afterQuery = actions.indexOf(A::NewQuery);
        const int insertPos = afterDump >= 0 ? afterDump + 1 : (afterQuery >= 0 ? afterQuery + 1 : actions.size());
        actions.insert(insertPos, A::CopyDatabase); if (supportsNamespaceRename(driver, kind == "schema" ? NamespaceKind::Schema : NamespaceKind::Database)) actions.insert(insertPos + 1, A::RenameNamespace);
    }
    if ((kind == "connection" || kind == "database" || kind == "schema") && supportsSqlFileTasks(driver)) {
        auto after = actions.indexOf(A::DatabaseConsole);
        if (after < 0) after = actions.indexOf(A::NewQuery);
        actions.insert(after >= 0 ? after + 1 : actions.size(), A::RunDatabaseSqlFile);
    }
    if(supportsSourceDesign(driver,"view") && !actions.contains(A::NewSourceList) &&
       (kind=="schema" || (kind=="database" && (driver==DatabaseKind::SQLite || isMySqlFamily(viewSqlKind(driver)) || isAnalyticalMySql(viewSqlKind(driver)) || driver==DatabaseKind::ClickHouse || driver==DatabaseKind::Databend)))) {
        const auto after=actions.indexOf(A::NewQuery);
        actions.insert(after<0?actions.size():after+1,A::NewSourceList);
    }
    if (supportsBulkTables(driver,kind)) {
        const bool single=kind=="table" || kind=="mongoCollection" || kind=="cassandraTable";
        actions.removeAll(A::TruncateTable);
        if (!single || !actions.contains(A::DeleteRows)) {
            const auto refresh=actions.indexOf(A::Refresh);
            auto index=refresh<0 ? int(actions.size()) : int(refresh);
            if (index && actions[index-1]!=A::Separator) actions.insert(index++, A::Separator);
            actions.insert(index++,A::ClearAllTables);
            if (!single && !isRedisFamily(driver)) actions.insert(index++,A::DropAllTables);
            if (index<actions.size() && actions[index]!=A::Separator) actions.insert(index,A::Separator);
        }
    }
    if (supportsFolderBatchCompile(driver, kind) && !actions.contains(A::BatchCompileInvalid)) { const auto refresh = actions.indexOf(A::Refresh); actions.insert(refresh < 0 ? actions.size() : refresh, A::BatchCompileInvalid); }
    if (kind == "tables" && !actions.contains(A::DumpDatabaseSql) && !isMongoFamily(driver) && !isRedisFamily(driver) && driver != DatabaseKind::Neo4j && (supportsDatabaseSqlDump(driver, true, false) || supportsDatabaseSqlDump(driver, false, false))) {
        const int after = actions.indexOf(A::ExportTable); const int ref = actions.indexOf(A::Refresh); actions.insert(after >= 0 ? after + 1 : (ref >= 0 ? ref : int(actions.size())), A::DumpDatabaseSql);
    }
    return actions;
}
inline QVector<NodeAction> nodeActions(const QString& kind,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) { return sanitizeNodeActions(rawNodeActions(kind,opened,driver),kind,driver); }
inline QVector<NodeAction> scopedNodeActions(const CatalogNode& n,bool opened,DatabaseKind driver){
    using A=NodeAction;
    if (n.kind == "tableGroup" && n.object.isEmpty())
        return buildSqlTablesFolderActions(driver, QStringLiteral("tableGroup"));
    if (isGenericJdbc(driver) && genericJdbcPostgresObject(n)) {
        const bool writable=n.tableProperties.value("jdbcPostgresWritable").toBool();
        if (n.kind=="functions" || n.kind=="procedures" || n.kind=="triggers")
            return writable ? QVector<A>{A::NewSource,A::Separator,A::Refresh,A::CopyName}
                            : QVector<A>{A::Refresh,A::CopyName};
        if (n.kind=="trigger")
            return writable ? QVector<A>{A::EditSource,A::TriggerFunction,A::DropSource,A::Separator,A::Refresh,A::CopyName}
                            : QVector<A>{A::EditSource,A::TriggerFunction,A::Refresh,A::CopyName};
        auto actions=QVector<A>{A::EditSource,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (writable) {
            actions.insert(1,A::CallSource);
            actions.insert(2,A::DebugSource);
            actions.insert(3,A::DropSource);
            actions.insert(4,A::Separator);
        }
        return actions;
    }
    if (isGenericJdbc(driver) && n.kind=="schema" && n.tableProperties.value("jdbcPostgresAccounts").toBool()) {
        auto actions=rawNodeActions(n.kind,opened,driver);
        actions.prepend(A::ServerAccounts);
        return actions;
    }
    if (isGenericJdbc(driver) && (isSourceRelation(n.kind) || n.kind=="views" || n.kind=="materializedViews")) {
        auto actions=rawNodeActions(n.kind,opened,driver);
        if (genericJdbcViewDialect(n)!=DatabaseKind::Unknown) {
            if (n.kind=="views" || n.kind=="materializedViews") actions.prepend(NodeAction::NewSource);
            else {
                const auto at=actions.indexOf(NodeAction::Refresh);
                actions.insert(at,NodeAction::EditSource);
                actions.insert(at+1,NodeAction::DropSource);
            }
        }
        return actions;
    }
    if (isGenericJdbc(driver) && n.kind=="table") {
        auto actions=rawNodeActions(n.kind,opened,driver);
        if (genericJdbcTableDesignDialect(n)!=DatabaseKind::Unknown) {
            const int pos=actions.indexOf(NodeAction::NewQuery);
            actions.insert(pos<0?int(actions.size()):pos,NodeAction::AlterTable);
        }
        if (n.tableProperties.value("genericJdbcCanWrite").toBool() && !isSystemCatalogNode(driver,n)) {
            const int expPos=actions.indexOf(NodeAction::ExportTable);
            actions.insert(expPos<0?int(actions.size()):expPos,NodeAction::ImportTable);
            const int mntPos=actions.indexOf(NodeAction::MaintainTable);
            actions.insert(mntPos<0?int(actions.size()):mntPos,NodeAction::DeleteRows);
        }
        return actions;
    }
    if (driver==DatabaseKind::Salesforce && n.kind=="salesforceObject" &&
        n.tableProperties.value("queryable").toBool())
        return {NodeAction::Preview,NodeAction::SalesforceQuery,NodeAction::Refresh,NodeAction::CopyName};
    if ((driver==DatabaseKind::SunDb || driver==DatabaseKind::Oscar || driver==DatabaseKind::XuguDb || driver==DatabaseKind::Redshift) && isSystemCatalogNode(driver,n)) {
        auto actions=rawNodeActions(n.kind,opened,driver);
        for (const auto action:{NodeAction::AlterTable,NodeAction::NewTable,NodeAction::DropTable,NodeAction::DropCascade,
                NodeAction::RenameTable,NodeAction::CopyTable,NodeAction::PasteTable,NodeAction::DeleteRows,
                NodeAction::ImportTable,NodeAction::GenerateTableData,NodeAction::TablePermissions,
                NodeAction::NewSource,NodeAction::EditSource,NodeAction::DropSource,NodeAction::CompileObject,
                NodeAction::EditMaterializedViewSettings,NodeAction::RefreshMaterializedView,NodeAction::DebugSource})
            actions.removeAll(action);
        return actions;
    }
    if (driver==DatabaseKind::KwDb) {
        using A=NodeAction;
        const auto& kind=n.kind;
        const bool system=isSystemCatalogNode(driver,n);
        const bool series=n.tableProperties.value("kwdbEngine")=="TIME SERIES";
        if (kind=="database" || kind=="schema") {
            auto actions=buildSqlNamespaceActions(driver,kind,opened);
            if (system) {
                for (const auto a:{A::NewTable,A::NewSourceList})
                    actions.removeAll(a);
            } else {
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="tables") {
            auto actions=buildSqlTablesFolderActions(driver,kind);
            if (system) {
                for (const auto a:{A::NewTable,A::ImportTable,A::GenerateTableData,A::PasteTable})
                    actions.removeAll(a);
            } else {
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="table") {
            auto actions=buildSqlTableActions(driver);
            if (system) {
                for (const auto a:{A::AlterTable,A::NewTable,A::RenameTable,A::DropTable,A::DropCascade,
                        A::DeleteRows,A::TruncateTable,A::CopyTable,A::ImportTable,A::DumpTable,
                        A::GenerateSql,A::MaintainTable,A::Dictionary,A::TablePermissions,
                        A::GenerateTableData,A::TableModel,A::PasteTable,A::ShareTable})
                    actions.removeAll(a);
            }
            return actions;
        }
        if (kind=="views" || kind=="materializedViews" || kind=="functions" || kind=="procedures" || kind=="triggers") {
            if (system || (kind=="triggers" && n.object.isEmpty())) return {A::Refresh};
            return {A::NewSource,A::Refresh};
        }
        if (kind=="view" || kind=="materializedView") {
            auto actions=buildSqlViewActions(driver,kind);
            if (system) {
                for (const auto a:{A::EditSource,A::NewSource,A::DropSource,A::DropCascade,A::RenameObject,A::RefreshMaterializedView,A::CompileObject})
                    actions.removeAll(a);
            } else if (kind=="view" && series) {
                actions.removeAll(A::EditSource);
            }
            return actions;
        }
        if (kind=="function" || kind=="procedure")
            return system?QVector<A>{A::Definition,A::CopyName}:QVector<A>{A::Definition,A::EditSource,A::DropSource,A::CallSource,A::Refresh,A::CopyName};
        if (kind=="trigger")
            return system?QVector<A>{A::Definition,A::CopyName}:QVector<A>{A::Definition,A::EditSource,A::RenameObject,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes" || kind=="foreignKeys" || kind=="checks")
            return system || series?QVector<A>{A::Refresh}:QVector<A>{A::NewTableChild,A::Refresh};
        if (kind=="column" || kind=="index" || kind=="foreignKey" || kind=="check")
            return system || series?QVector<A>{A::ObjectProperties,A::CopyName}:
                QVector<A>{A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::CopyName};
    }
    if (driver==DatabaseKind::CnosDb) {
        using A=NodeAction;
        const auto& kind=n.kind;
        const bool system=isSystemCatalogNode(driver,n);
        if (kind=="database") {
            auto actions=buildSqlNamespaceActions(driver,kind,opened);
            if (system) {
                for (const auto a:{A::NewDatabase,A::DropNamespace,A::DropCascade,A::NewTable,A::NewSourceList,A::DumpDatabaseSql})
                    actions.removeAll(a);
            } else {
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="tables") {
            auto actions=buildSqlTablesFolderActions(driver,kind);
            if (system) {
                for (const auto a:{A::NewTable,A::ImportTable,A::GenerateTableData,A::PasteTable})
                    actions.removeAll(a);
            } else {
                const int exp=actions.indexOf(A::ExportTable);
                actions.insert(exp>=0?exp+1:int(actions.size()),A::DumpDatabaseSql);
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="table") {
            auto actions=buildSqlTableActions(driver);
            if (system || n.detail!="TSKV") {
                for (const auto a:{A::AlterTable,A::NewTable,A::DropTable,A::DeleteRows,A::CopyTable,
                        A::ImportTable,A::DumpTable,A::GenerateSql,A::MaintainTable,A::Dictionary,
                        A::GenerateTableData,A::PasteTable,A::ShareTable})
                    actions.removeAll(a);
            }
            return actions;
        }
        if (kind=="cnosStreams") return {A::Refresh,A::CopyName};
        if (kind=="cnosStream") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (kind=="columns") return {A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
    }
    if (driver==DatabaseKind::IoTDb) {
        using A=NodeAction;
        const auto& kind=n.kind;
        const bool table=n.tableProperties.value("iotdbTable").toBool();
        const bool system=isSystemCatalogNode(driver,n);
        if (kind=="database") {
            auto actions=buildSqlNamespaceActions(driver,kind,opened);
            if (system) {
                for (const auto a:{A::NewDatabase,A::DropNamespace,A::DropCascade,A::DumpDatabaseSql,A::NewTable,A::NewSourceList})
                    actions.removeAll(a);
            } else if (!table) {
                actions.removeAll(A::NewTable);
            } else {
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="tables") {
            auto actions=buildSqlTablesFolderActions(driver,kind);
            if (system) {
                for (const auto a:{A::NewTable,A::ImportTable,A::GenerateTableData,A::PasteTable})
                    actions.removeAll(a);
            } else {
                const int exp=actions.indexOf(A::ExportTable);
                actions.insert(exp>=0?exp+1:int(actions.size()),A::DumpDatabaseSql);
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="table" || kind=="iotdbDevice") {
            auto actions=buildSqlTableActions(driver);
            if (system) {
                for (const auto a:{A::AlterTable,A::NewTable,A::RenameTable,A::DropTable,A::DeleteRows,
                        A::CopyTable,A::ImportTable,A::DumpTable,A::Dictionary,A::MaintainTable,
                        A::GenerateTableData,A::GenerateSql,A::PasteTable,A::ShareTable})
                    actions.removeAll(a);
            } else if (!table) {
                for (const auto a:{A::AlterTable,A::NewTable,A::RenameTable,A::DropTable,A::CopyTable,A::PasteTable})
                    actions.removeAll(a);
            }
            return actions;
        }
        if (kind=="view") return buildSqlViewActions(driver,kind);
        if (kind=="function") return {A::Definition,A::CallSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="trigger") {
            const bool active=n.tableProperties.value("iotdbTriggerState").toString().compare("ACTIVE",Qt::CaseInsensitive)==0;
            return {A::Definition,A::EditSource,active?A::DisableTrigger:A::EnableTrigger,A::DropSource,A::Refresh,A::CopyName};
        }
        if (kind=="functions" || kind=="triggers") return {A::NewSource,A::Refresh};
        if (kind=="iotdbDevices" || kind=="iotdbTableDevices") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="iotdbMeasurements" || kind=="columns") return {A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
    }
    if (driver==DatabaseKind::Tdengine) {
        using A=NodeAction;
        const auto& kind=n.kind;
        if (kind=="database") {
            auto actions=buildSqlNamespaceActions(driver,kind,opened);
            if (isSystemCatalogNode(driver,n)) {
                for (const auto a:{A::NewDatabase,A::DropNamespace,A::DropCascade,A::DumpDatabaseSql,A::NewTable,A::NewSourceList})
                    actions.removeAll(a);
            } else {
                const int ref=actions.indexOf(A::Refresh);
                actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
                const int ref2=actions.indexOf(A::Refresh);
                actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            }
            return actions;
        }
        if (kind=="tables") {
            auto actions=buildSqlTablesFolderActions(driver,kind);
            const int exp=actions.indexOf(A::ExportTable);
            actions.insert(exp>=0?exp+1:int(actions.size()),A::DumpDatabaseSql);
            const int ref=actions.indexOf(A::Refresh);
            actions.insert(ref<0?int(actions.size()):ref,A::ClearAllTables);
            const int ref2=actions.indexOf(A::Refresh);
            actions.insert(ref2<0?int(actions.size()):ref2,A::DropAllTables);
            return actions;
        }
        if (kind=="tdStables") return {A::NewTable,A::Refresh};
        if (kind=="tdChildren") return {A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="tdStreams") return {A::Refresh,A::CopyName};
        if (kind=="tdRsmas") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="tdRsma") return {A::Definition,A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="tdStream") return {A::Preview,A::Definition,A::CopyName};
        if (kind=="table") {
            const auto type=n.tableProperties.value("tdengineTableKind").toString();
            auto actions=buildSqlTableActions(driver);
            if (isSystemCatalogNode(driver,n)) {
                for (const auto a:{A::AlterTable,A::NewTable,A::DropTable,A::DeleteRows,A::CopyTable,
                        A::ImportTable,A::DumpTable,A::GenerateSql,A::Dictionary,A::MaintainTable,
                        A::TablePermissions,A::GenerateTableData,A::TableModel,A::PasteTable,A::ShareTable})
                    actions.removeAll(a);
            } else if (type=="SUPER_TABLE") {
                actions.removeAll(A::ImportTable);
                actions.removeAll(A::GenerateTableData);
            } else if (type!="NORMAL_TABLE" && type!="CHILD_TABLE") {
                for (const auto a:{A::AlterTable,A::NewTable,A::DropTable,A::DeleteRows,A::CopyTable,
                        A::ImportTable,A::DumpTable,A::GenerateSql,A::Dictionary,A::MaintainTable,
                        A::TablePermissions,A::GenerateTableData,A::TableModel,A::PasteTable,A::ShareTable})
                    actions.removeAll(a);
            }
            return actions;
        }
        if (kind=="columns") return {A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
        if (kind=="indexes") return {A::NewTableChild,A::Refresh};
        if (kind=="index") return n.tableProperties.value("tdengineSystemIndex").toBool() ?
            QVector<A>{A::ObjectProperties,A::CopyName} : QVector<A>{A::ObjectProperties,A::DeleteTableChild,A::CopyName};
    }
    if (driver==DatabaseKind::Kyuubi && n.kind!="connection") {
        if (n.tableProperties.value("kyuubiSparkCatalog").toBool())
            return scopedNodeActions(n,opened,DatabaseKind::SparkSql);
        return rawNodeActions(n.kind,opened,driver);
    }
    auto actions=rawNodeActions(n.kind,opened,driver);
    if (driver==DatabaseKind::PrestoSql && n.kind=="builtin" && !n.tableProperties.value("invocationSql").toString().isEmpty())
        actions.prepend(NodeAction::CallSource);
    if (driver==DatabaseKind::Teradata && isRoutineObject(n.kind) &&
        n.tableProperties.value("teradataRoutineMetadataOnly").toBool())
        return {NodeAction::ObjectProperties,NodeAction::Separator,NodeAction::Refresh,NodeAction::CopyName};
    if (driver==DatabaseKind::Derby && n.kind=="schema" && n.schema=="APP") actions.removeAll(NodeAction::DropNamespace);
    if ((driver==DatabaseKind::Ignite3 || driver==DatabaseKind::Ignite2) && isSystemCatalogNode(driver,n)) {
        actions.removeAll(NodeAction::DumpDatabaseSql);
        actions.removeAll(NodeAction::DumpTable);
        actions.removeAll(NodeAction::CopyTable);
        actions.removeAll(NodeAction::NewTable);
        actions.removeAll(NodeAction::ClearAllTables);
        actions.removeAll(NodeAction::DropAllTables);
        actions.removeAll(NodeAction::NewSource);
        actions.removeAll(NodeAction::EditSource);
        actions.removeAll(NodeAction::DropSource);
    }
    const bool oceanBaseDatabase = driver == DatabaseKind::OceanBase && n.kind == "database";
    if (!oceanBaseDatabase && (n.kind == "database" || n.kind == "schema") &&
        isSystemCatalogNode(driver, n)) {
        actions.removeAll(NodeAction::DropNamespace); actions.removeAll(NodeAction::RenameNamespace);
        actions.removeAll(NodeAction::DropCascade);
        actions.removeAll(NodeAction::CopyDatabase);
    }
    if (driver==DatabaseKind::Access && n.kind=="table" && !accessLocalTable(n)) {
        for (auto action : {NodeAction::AlterTable,NodeAction::RenameTable,NodeAction::DropTable,
                NodeAction::DeleteRows,NodeAction::CopyTable,NodeAction::ImportTable,NodeAction::DumpTable,
                NodeAction::GenerateTableData,NodeAction::TableModel}) actions.removeAll(action);
    }
    if (driver==DatabaseKind::ManticoreSearch && n.kind=="table" && !manticoreLocalRt(n)) {
        for (auto action : {NodeAction::AlterTable,NodeAction::RenameTable,NodeAction::DeleteRows,NodeAction::TruncateTable,
                NodeAction::CopyTable,NodeAction::ImportTable,NodeAction::GenerateTableData}) actions.removeAll(action);
        if (n.object.startsWith("system.")) actions.removeAll(NodeAction::DropTable);
    }
    if (driver == DatabaseKind::Db2) {
        using A = NodeAction;
        const bool available = supportsDb2Mqt(driver, n);
        if (isSystemCatalogNode(driver, n)) {
            actions.removeAll(A::DumpDatabaseSql);
            if (n.kind == "schema") actions.removeAll(A::DropNamespace);
        }
        if (n.kind == "schema" && !supportsDb2SchemaCascade(n.schema)) actions.removeAll(A::DropCascade);
        if (n.kind == "materializedViews") {
            actions = {A::Refresh, A::CopyName};
            if (available) actions.prepend(A::NewDb2Mqt);
        } else if (n.kind == "materializedView") {
            actions = {A::Preview, A::NewQuery, A::ObjectProperties, A::Definition, A::Refresh, A::CopyName};
            if (available && !n.key.isEmpty()) {
                actions.insert(2, A::EditDb2Mqt);
                actions.insert(3, A::DropDb2Mqt);
                const auto maintenance = n.tableProperties.value("db2Maintenance").toString();
                const auto mode = n.tableProperties.value("db2Refresh").toString();
                if (maintenance == "system" && (mode == "I" || mode == "D")) actions.insert(3, A::RefreshDb2Mqt);
            }
        } else if (available && n.kind == "schema") {
            const auto next = actions.indexOf(A::NewTable);
            actions.insert(next < 0 ? actions.size() : next + 1, A::NewDb2Mqt);
        }
        if ((n.kind == "table" || n.kind == "index") && supportsObjectRename(driver, n)) {
            const auto index = actions.indexOf(A::Refresh);
            actions.insert(index < 0 ? actions.size() : index, A::RenameObject);
        }
    }
    if (supportsSqlServerIndexedViewTarget(driver, n)) {
        using A = NodeAction;
        if (n.kind != "view") {
            const auto source = actions.indexOf(A::NewSource);
            actions.insert(source < 0 ? actions.size() : source + 1, A::NewSqlServerIndexedView);
        } else if (n.tableProperties.value("sqlServerSchemaBound").toBool() &&
                   !n.tableProperties.value("sqlServerIndexed").toBool()) {
            actions.insert(actions.indexOf(A::EditSource) + 1, A::BuildSqlServerIndexedView);
        }
    }
    if (supportsInnoDbTablespaceTransport(driver, n)) {
        const auto edit = actions.indexOf(NodeAction::AlterTable);
        actions.insert(edit < 0 ? actions.size() : edit + 1, NodeAction::InnoDbTablespaceTransport);
    }
    if (supportsDb2TableMove(driver, n)) {
        const auto edit = actions.indexOf(NodeAction::AlterTable);
        actions.insert(edit < 0 ? actions.size() : edit + 1, NodeAction::MoveDb2Table);
    }
    if (driver==DatabaseKind::Doltgres && n.kind=="database" &&
        (n.database.compare("postgres",Qt::CaseInsensitive)==0 || n.database.contains('/')))
        actions.removeAll(NodeAction::DropNamespace);
    if (n.kind == "database" && (n.database == "template0" || n.database == "template1"))
        actions.removeAll(NodeAction::SetDatabaseTablespace);
    if (isCqlFamily(driver)) {
        using CqlAction = CqlTableAction;
        if (!supportsCqlTableAction(driver, n, CqlAction::Create))
            actions.removeAll(NodeAction::NewCqlTable);
        if (!supportsCqlTableAction(driver, n, CqlAction::EditOptions)) {
            actions.removeAll(NodeAction::EditCqlTableOptions);
            actions.removeAll(NodeAction::AddCqlColumn);
            actions.removeAll(NodeAction::DropCqlColumn);
            actions.removeAll(NodeAction::RenameCqlKeyColumn);
        }
        const bool system = isSystemKeyspace(n.schema);
        if (system) {
            actions.removeAll(NodeAction::ImportTable);
            actions.removeAll(NodeAction::ExportTable);
            actions.removeAll(NodeAction::DumpTable);
            actions.removeAll(NodeAction::CopyTable);
            actions.removeAll(NodeAction::GenerateTableData);
            actions.removeAll(NodeAction::TruncateTable);
            actions.removeAll(NodeAction::TablePermissions);
            actions.removeAll(NodeAction::Dictionary);
            actions.removeAll(NodeAction::DumpDatabaseSql); actions.removeAll(NodeAction::CopyDatabase);
            actions.removeAll(NodeAction::NewCqlIndex);
            actions.removeAll(NodeAction::DropCqlIndex);
            actions.removeAll(NodeAction::NewCqlView);
        }
        if (driver == DatabaseKind::ScyllaDb && n.kind == "table" && !system)
            actions.insert(actions.indexOf(NodeAction::Refresh), NodeAction::MaintainTable);
        const bool cdcLog = n.tableProperties.value("scyllaCdcLog").toBool();
        if (cdcLog) {
            for (const auto action : {NodeAction::ImportTable, NodeAction::DumpTable, NodeAction::CopyTable,
                 NodeAction::GenerateTableData, NodeAction::TruncateTable, NodeAction::TablePermissions,
                 NodeAction::NewCqlIndex, NodeAction::DropCqlIndex, NodeAction::GenerateSql})
                actions.removeAll(action);
        }
        if ((n.kind == "table" || n.kind == "view") &&
            (system || cdcLog || n.key.isEmpty() || n.tableProperties.value("indexStorageView").toBool())) {
            actions.removeAll(NodeAction::DropSource);
            actions.removeAll(NodeAction::EditCqlView);
            actions.removeAll(NodeAction::NewCqlView);
        }
    }
    if (isMongoFamily(driver)) {
        const bool system=isSystemMongoDatabase(n.database) || n.object.startsWith("system.");
        if (system) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DumpDatabaseSql);
            actions.removeAll(NodeAction::GenerateTableData);
            actions.removeAll(NodeAction::MongoCreateCollection);
            actions.removeAll(NodeAction::MongoInsertDocument);
            actions.removeAll(NodeAction::MongoCreateIndex);
            actions.removeAll(NodeAction::MongoDropCollection);
        }
        if (system || n.name=="_id_" || n.tableProperties.value("mongoPrimaryIndex").toBool()) {
            actions.removeAll(NodeAction::MongoEditIndex);
            actions.removeAll(NodeAction::MongoDropIndex);
        }
    }
    if (driver==DatabaseKind::DatabricksSql) {
        if (n.kind=="indexes") actions.removeAll(NodeAction::NewTableChild);
        if (n.database=="hive_metastore") actions.removeAll(NodeAction::EditDatabase);
        if (n.kind=="database" && n.database=="hive_metastore") {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.database=="hive_metastore" && n.kind=="functions") actions.removeAll(NodeAction::NewSource);
        if (n.tableProperties.value("hiveRoutine").toBool()) {
            actions.removeAll(NodeAction::EditSource);
            actions.removeAll(NodeAction::NewSource);
        }
    }
    if (driver==DatabaseKind::Snowflake) {
        const bool hybrid=n.tableProperties.value("snowflakeHybrid").toBool();
        if (n.kind=="indexes" && !hybrid) actions.removeAll(NodeAction::NewTableChild);
        if (n.kind=="checks" && hybrid) actions.removeAll(NodeAction::NewTableChild);
        if ((n.kind=="primaryKey" && hybrid) ||
            n.tableProperties.contains("snowflakeProtectedReason")) {
            for (auto action:{NodeAction::EditTableChild,NodeAction::DeleteTableChild,NodeAction::NewTableChild})
                actions.removeAll(action);
        }
    }
    if (driver==DatabaseKind::Neo4j && n.kind=="database" &&
        (n.database=="system" || (n.tableProperties.contains("neoType") &&
                                 n.tableProperties.value("neoType").toString()!="standard"))) {
        actions.removeAll(NodeAction::DropNamespace);
        actions.removeAll(NodeAction::DropCascade);
        actions.removeAll(NodeAction::DumpDatabaseSql);
    }
    if (isSpanner(driver) && n.kind=="schema" && (n.schema.isEmpty() ||
        (driver==DatabaseKind::SpannerPostgres && n.schema=="public")))
        actions.removeAll(NodeAction::DropNamespace);
    if (driver==DatabaseKind::BigQuery && n.kind=="table" && !n.detail.isEmpty() && n.detail!="TABLE") {
        auto externalActions=buildSqlTableActions(driver);
        for (const auto a:{NodeAction::AlterTable,NodeAction::NewTable,NodeAction::RenameTable,NodeAction::DropTable,
                NodeAction::DropCascade,NodeAction::DeleteRows,NodeAction::TruncateTable,NodeAction::CopyTable,
                NodeAction::ImportTable,NodeAction::GenerateTableData,NodeAction::TablePermissions,NodeAction::PasteTable})
            externalActions.removeAll(a);
        return externalActions;
    }
    if (driver==DatabaseKind::Impala) {
        if (n.kind=="database" && n.database.compare("default",Qt::CaseInsensitive)==0) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.kind=="indexes" || n.kind=="primaryKey") {
            actions.removeAll(NodeAction::NewTableChild);
            actions.removeAll(NodeAction::EditTableChild);
            actions.removeAll(NodeAction::DeleteTableChild);
        }
        if (n.kind=="impalaPartitions") return {NodeAction::Refresh,NodeAction::CopyName};
        if (n.kind=="impalaPartition") return {NodeAction::Preview,NodeAction::CopyName};
    }
    if (driver==DatabaseKind::SparkSql) {
        if (n.kind=="database") {
            actions.removeAll(NodeAction::NewTable);
            actions.removeAll(NodeAction::DumpDatabaseSql);
        }
        if (n.kind=="schema" && n.database=="spark_catalog" && n.schema.compare("default",Qt::CaseInsensitive)==0) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.kind=="hivePartitions") return {NodeAction::Refresh,NodeAction::CopyName};
        if (n.kind=="hivePartition") return {NodeAction::Preview,NodeAction::CopyName};
    }
    if (driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver)) {
        if (n.kind=="schema" && n.schema.compare("default",Qt::CaseInsensitive)==0) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.kind=="hivePartitions") return {NodeAction::Refresh,NodeAction::CopyName};
        if (n.kind=="hivePartition") return {NodeAction::Preview,NodeAction::CopyName};
        if (driver==DatabaseKind::ArgoDb && n.kind=="primaryKey" && n.tableProperties.value("argoRowKey").toBool()) {
            actions.removeAll(NodeAction::EditTableChild);
            actions.removeAll(NodeAction::DeleteTableChild);
        }
    }
    if (n.kind == "schema" && protectedSchema(driver, n.schema)) {
        actions.removeAll(NodeAction::EditDatabase); actions.removeAll(NodeAction::DropNamespace); actions.removeAll(NodeAction::RenameNamespace); actions.removeAll(NodeAction::DropCascade);
    }
    if (n.kind == "database" && (n.database == "template0" || n.database == "template1" || n.database == "postgres" || n.database == "master" || n.database == "tempdb" || n.database == "model" || n.database == "msdb" || n.database == "defaultdb" || n.database == "yugabyte" || n.database == "system" || n.database == "mysql" || n.database == "information_schema" || n.database == "performance_schema" || n.database == "sys")) actions.removeAll(NodeAction::RenameNamespace);
    if (n.kind == "schema" && (n.schema.compare("public", Qt::CaseInsensitive) == 0 || n.schema.compare("pg_catalog", Qt::CaseInsensitive) == 0 || n.schema.compare("dbo", Qt::CaseInsensitive) == 0)) actions.removeAll(NodeAction::RenameNamespace);
    if((usesTranswarpWarehouse(driver) || (driver==DatabaseKind::Oscar && n.kind=="procedure")) && n.tableProperties.value("routineOverloads").toInt()>1)actions.removeAll(NodeAction::DropSource);
    if(driver==DatabaseKind::Oscar && n.tableProperties.value("routineOverloads").toInt()>1)actions.removeAll(NodeAction::CompileObject);
    if (driver == DatabaseKind::ClickHouse && isSystemCatalogNode(driver, n))
        actions.removeAll(NodeAction::DumpDatabaseSql);
    if(driver==DatabaseKind::ClickHouse && n.kind=="view" && !n.detail.isEmpty() && n.detail!="View")for(auto a:{NodeAction::EditSource,NodeAction::NewSource,NodeAction::DropSource})actions.removeAll(a);
    if (driver == DatabaseKind::ClickHouse && n.kind == "materializedView") {
        if (!hasClickHouseMaterializedViewIdentity(n)) {
            for (auto a : {NodeAction::EditSource, NodeAction::DropSource, NodeAction::RefreshMaterializedView}) actions.removeAll(a);
        } else if (!n.tableProperties["scheduledRefresh"].toBool()) {
            actions.removeAll(NodeAction::RefreshMaterializedView);
        }
    }
    if (isPackageMember(n)) {
        for (auto action : {NodeAction::NewSource, NodeAction::DropSource, NodeAction::DropCascade, NodeAction::DebugSource})
            actions.removeAll(action);
        if (driver == DatabaseKind::MogDb) actions.removeAll(NodeAction::CompileObject);
    }
    if (n.kind=="database" && (((driver==DatabaseKind::GaussDb || driver==DatabaseKind::Vastbase ||
        usesPostgresCoordinator(driver)) && n.database=="postgres") ||
        (driver==DatabaseKind::HighGo && n.database.compare("highgo",Qt::CaseInsensitive)==0)))
        actions.removeAll(NodeAction::DropNamespace);
    const bool sourceRelationColumn = (n.kind == "column" || n.kind == "columns") && isSourceRelation(n.tableProperties.value("parentKind").toString());
    if (sourceRelationColumn) { for (auto a : {NodeAction::NewTableChild, NodeAction::EditTableChild, NodeAction::DeleteTableChild, NodeAction::EnableTableChild, NodeAction::DisableTableChild, NodeAction::RenameObject}) actions.removeAll(a); while (!actions.isEmpty() && actions.first() == NodeAction::Separator) actions.remove(0); }
    if (!supportsObjectRename(driver, n)) actions.removeAll(NodeAction::RenameObject);
    if (n.kind == "column" && actions.contains(NodeAction::EditTableChild) && !actions.contains(NodeAction::RenameObject))
        actions.insert(actions.indexOf(NodeAction::EditTableChild) + 1, NodeAction::RenameObject);
    if (driver == DatabaseKind::Firebird && isSystemCatalogNode(driver, n)) { if (n.kind == "collation") actions.removeAll(NodeAction::DropSource); if (n.kind == "index") actions.removeAll(NodeAction::RefreshIndexStatistics); }
    if ((usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) || usesNativePostgres(driver) || usesPostgresJdbcBindings(driver)) && n.kind == "index" && !isSystemCatalogNode(driver, n)) { ConnectionProfile profile; profile.driver = driver; if (tablespaceActions(profile, n).contains(TablespaceAction::MoveIndex)) { const auto refresh = actions.indexOf(NodeAction::Refresh); actions.insert(refresh < 0 ? actions.size() : refresh, NodeAction::ManageTablespace); } }
    return actions;
}
inline QVector<NodeAction> rawNodeActions(const CatalogNode& n,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) {
    auto actions=scopedNodeActions(n,opened,driver);
    using A=NodeAction;
    if (!actions.contains(A::GenerateSql) &&
        (supportsCatalogDdl(driver,n,CatalogDdl::Create) || supportsCatalogDdl(driver,n,CatalogDdl::Drop))) {
        const auto refresh=actions.indexOf(A::Refresh);
        actions.insert(refresh<0 ? actions.size() : refresh,A::GenerateSql);
    }
    if (supportsOlapTsWorkbench(driver) && !actions.contains(A::OpenOlapTsWorkbench) &&
        QStringList{"database","schema","tables","table","view","materializedView","tdStables","tdChildren","tdStreams","iotdbDevices","iotdbTableDevices","iotdbDevice","cnosStreams","cnosStream"}.contains(n.kind)) {
        actions.prepend(A::OpenOlapTsWorkbench);
    }
    if (supportsObjectDependencies(driver,n.kind) && supportsObjectProperties(driver,n.kind)) { const auto at = actions.contains(A::ObjectProperties) ? actions.indexOf(A::ObjectProperties) + 1 : actions.contains(A::Refresh) ? actions.indexOf(A::Refresh) : actions.size(); actions.insert(at, A::ViewDependents); actions.insert(at, A::ViewDependencies); }
    if (isSystemCatalogNode(driver, n)) {
        actions.removeAll(A::BatchCompileInvalid);
    } else if (supportsFolderBatchCompile(driver, n.kind) && !actions.contains(A::BatchCompileInvalid)) {
        const auto refresh = actions.indexOf(A::Refresh);
        actions.insert(refresh < 0 ? actions.size() : refresh, A::BatchCompileInvalid);
    }
    if ((n.kind == "database" || n.kind == "schema" || n.kind == "redisDatabase") && !actions.contains(A::CopyConnectionInfo)) { const auto copyAt = actions.indexOf(A::CopyName); actions.insert(copyAt >= 0 ? copyAt + 1 : actions.size(), A::CopyConnectionInfo); } if ((n.kind == "database" || n.kind == "schema") && !isCommandDatabase(driver) && !actions.contains(A::SyncMetadata)) { const auto refAt = actions.indexOf(A::Refresh); actions.insert(refAt >= 0 ? refAt : actions.size(), A::SyncMetadata); }
    return actions;
}
inline QVector<NodeAction> nodeActions(const CatalogNode& n,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) { return sanitizeNodeActions(rawNodeActions(n,opened,driver),n.kind,driver); }
inline bool supportsConnectionLevelNewSchema(DatabaseKind driver) { return baseNodeActions(QStringLiteral("connection"), true, driver).contains(NodeAction::NewSchema); }
}
