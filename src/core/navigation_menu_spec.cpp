// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/navigation_menu_spec.hpp"

#include "jdbc_catalog.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/database_export_tools.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/document_data_generation.hpp"
#include "quesail/er_model.hpp"
#include "quesail/graph_workbench.hpp"
#include "quesail/informix.hpp"
#include "quesail/mq_workbench.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/object_management.hpp"
#include "quesail/olap_ts_workbench.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/server_dashboard.hpp"
#include "quesail/source_design.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/tablespaces.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/view_design.hpp"

namespace quesail {

namespace {

bool isStandardRdbmsNamespaceDriver(DatabaseKind d) {
    return !isCqlFamily(d) &&
           d != DatabaseKind::Phoenix &&
           d != DatabaseKind::Dremio &&
           !hasAnalyticalJdbcWorkbench(d) &&
           !hasOlapWorkbench(d) &&
           d != DatabaseKind::Databend &&
           !isTrinoFamily(d) &&
           d != DatabaseKind::Ignite2 &&
           d != DatabaseKind::Ignite3 &&
           !isStreamingSql(d) &&
           d != DatabaseKind::Kylin &&
           d != DatabaseKind::SapHana &&
           !usesInformixObjectCatalog(d) &&
           !usesVerifiedJdbcBaseTables(d) &&
           !isBareManualJdbcDriver(d) &&
           !isGenericJdbc(d) &&
           !usesRemoteSqliteDialect(d) &&
           d != DatabaseKind::BigQuery &&
           !isSpanner(d) &&
           !isInterSystems(d) &&
           !(usesJdbcCatalog(d) && !hasGaussDatabaseNode(d) && !usesPostgresDatabaseCatalogJdbc(d)) &&
           !(usesExtendedCatalog(d) && !isDistributedPostgres(d)) &&
           d != DatabaseKind::KwDb &&
           d != DatabaseKind::CnosDb &&
           d != DatabaseKind::IoTDb &&
           d != DatabaseKind::Tdengine;
}

bool isReadOnlyTableChildDriver(DatabaseKind d) {
    return isGenericJdbc(d) ||
           isBareManualJdbcDriver(d) ||
           usesRemoteSqliteDialect(d) ||
           usesInformixObjectCatalog(d) ||
           usesVerifiedJdbcBaseTables(d) ||
           d == DatabaseKind::Kylin ||
           d == DatabaseKind::Access ||
           d == DatabaseKind::Ignite2 ||
           d == DatabaseKind::Ignite3 ||
           isTrinoFamily(d) ||
           d == DatabaseKind::CnosDb ||
           d == DatabaseKind::IoTDb ||
           d == DatabaseKind::RisingWave ||
           d == DatabaseKind::ManticoreSearch ||
           isCqlFamily(d) ||
           d == DatabaseKind::Materialize;
}

void pushSeparator(QVector<NodeAction> &actions) {
    if (!actions.isEmpty() && actions.last() != NodeAction::Separator)
        actions << NodeAction::Separator;
}

} // namespace

bool isSqlTabularNavigationDriver(DatabaseKind driver) {
    return driver != DatabaseKind::Unknown &&
           !isNonDatabaseConnection(driver) &&
           !isCommandDatabase(driver) &&
           !isSearchService(driver) &&
           !supportsVectorService(driver) &&
           !isHttpMessageBrowser(driver) &&
           !isGraphDatabase(driver);
}

bool isBareManualJdbcDriver(DatabaseKind driver) {
    if (!isManualJdbc(driver))
        return false;
    if (isGenericJdbc(driver) ||
        usesSchemaOnlyJdbc(driver) ||
        usesTranswarpWarehouse(driver) ||
        hasAnalyticalJdbcWorkbench(driver) ||
        usesInformixObjectCatalog(driver) ||
        usesVerifiedJdbcBaseTables(driver) ||
        isH2Family(driver)) {
        return false;
    }
    return driver != DatabaseKind::MogDb &&
           driver != DatabaseKind::HsqlDb &&
           driver != DatabaseKind::Derby &&
           driver != DatabaseKind::DatabricksSql &&
           driver != DatabaseKind::SapHana &&
           driver != DatabaseKind::Snowflake &&
           driver != DatabaseKind::Kylin &&
           driver != DatabaseKind::Impala &&
           driver != DatabaseKind::Dremio &&
           driver != DatabaseKind::Phoenix;
}

SqlConnectionCapabilities sqlConnectionCapabilities(DatabaseKind d) {
    SqlConnectionCapabilities c;
    if (d == DatabaseKind::Unknown)
        return c;

    c.canNewDatabase = supportsNamespace(d, NamespaceKind::Database);
    c.canNewSchema = usesOracleSql(d) || d == DatabaseKind::Hive || usesTranswarpWarehouse(d) ||
                     d == DatabaseKind::DuckDb || d == DatabaseKind::Iris ||
                     supportsRestrictedSchemaDdl(d) || isCqlFamily(d) ||
                     d == DatabaseKind::BigQuery || isSpanner(d) ||
                     d == DatabaseKind::SapHana || d == DatabaseKind::Ignite3 ||
                     d == DatabaseKind::Phoenix || d == DatabaseKind::Vertica ||
                     d == DatabaseKind::Exasol;
    c.canConsole = d == DatabaseKind::ManticoreSearch || d == DatabaseKind::Access ||
                   d == DatabaseKind::QuestDb || d == DatabaseKind::KwDb ||
                   d == DatabaseKind::Tdengine || d == DatabaseKind::IoTDb ||
                   d == DatabaseKind::CnosDb || d == DatabaseKind::BigQuery ||
                   isSpanner(d) || d == DatabaseKind::SapHana ||
                   d == DatabaseKind::Ignite3 || d == DatabaseKind::Ignite2 ||
                   isStreamingSql(d) || isInterSystems(d);
    c.canRunSqlFile = c.canConsole && d != DatabaseKind::Ignite3 && d != DatabaseKind::Ignite2;

    const bool isKvConfig = isEtcd(d) || d == DatabaseKind::ZooKeeper ||
                            d == DatabaseKind::Consul || d == DatabaseKind::Nacos ||
                            d == DatabaseKind::Apollo;
    if (supportsVectorService(d) || isKvConfig || d == DatabaseKind::Ignite2 ||
        d == DatabaseKind::Ignite3 || isStreamingSql(d)) {
        c.canSearchDatabase = true;
    } else if (d == DatabaseKind::RabbitMq || d == DatabaseKind::Kafka ||
               d == DatabaseKind::RocketMq || d == DatabaseKind::Mqtt ||
               d == DatabaseKind::Nats || isGraphDatabase(d) ||
               isHttpMetadataService(d) || isTrinoFamily(d) ||
               d == DatabaseKind::Databend || d == DatabaseKind::Tdengine ||
               (isHiveThrift(d) && d != DatabaseKind::Hive && d != DatabaseKind::SparkSql) ||
               (isManualJdbc(d) && !usesSparkObjectDialect(d) &&
                d != DatabaseKind::Impala && d != DatabaseKind::Kylin &&
                d != DatabaseKind::SapHana && !usesTranswarpWarehouse(d) &&
                !usesSchemaOnlyJdbc(d) && d != DatabaseKind::MogDb &&
                d != DatabaseKind::Snowflake && d != DatabaseKind::DatabricksSql)) {
        c.canSearchDatabase = false;
    } else {
        c.canSearchDatabase = true;
    }

    c.canServerAccounts = accountEngine(d) != AccountEngine::None;
    c.canServerDashboard = supportsServerDashboard(d);
    c.canBatchCompile = supportsBatchCompile(d);
    c.canSyncMetadata = !isCommandDatabase(d);
    return c;
}

QVector<NodeAction> buildConnectionActions(DatabaseKind d, bool opened) {
    using A = NodeAction;
    if (d == DatabaseKind::Ssh) {
        QVector<A> actions{A::Connect};
        if (opened) actions << A::Disconnect;
        return actions << A::Separator << A::ViewConnection << A::EditConnection
                       << A::DeleteConnection << A::DuplicateConnection
                       << A::RenameConnection << A::ExportConnection
                       << A::CopyConnectionInfo << A::MoveConnection
                       << A::Separator << A::Refresh;
    }
    if (isObjectStorage(d) || isCommProtocol(d) || isInfraService(d)) {
        QVector<A> actions{A::Connect, A::Separator, A::ViewConnection, A::EditConnection,
                           A::DeleteConnection, A::DuplicateConnection, A::RenameConnection,
                           A::ExportConnection, A::CopyConnectionInfo, A::MoveConnection};
        if (!isCommProtocol(d))
            actions << A::Separator << A::Refresh;
        return actions;
    }

    const auto c = sqlConnectionCapabilities(d);
    QVector<A> a{A::ViewConnection, A::EditConnection, A::NewConnection, A::DeleteConnection,
                 A::DuplicateConnection, A::RenameConnection, A::ExportConnection,
                 A::CopyConnectionInfo, A::Separator};
    if (c.canNewDatabase) a << A::NewDatabase;
    if (c.canNewSchema) a << A::NewSchema;
    a << A::NewQuery;
    if (supportsVectorService(d)) a << A::VectorCommands;
    if (c.canConsole) a << A::DatabaseConsole;
    if (c.canRunSqlFile) a << A::RunDatabaseSqlFile;
    if (d == DatabaseKind::NebulaGraph) a << A::DesignGraphObject;
    if (isRedisFamily(d)) a << A::BrowseRedisKeys << A::FlushRedisAllDatabases;
    if (isSearchService(d)) a << A::OpenSearchWorkbench;
    if (isMongoFamily(d)) a << A::OpenMongoWorkbench;
    if (supportsMqWorkbench(d)) a << A::OpenMqWorkbench;
    if (supportsGraphWorkbench(d)) a << A::OpenGraphWorkbench;
    if (supportsOlapTsWorkbench(d)) a << A::OpenOlapTsWorkbench;
    if (isEtcd(d) || d == DatabaseKind::ZooKeeper || d == DatabaseKind::Consul ||
        d == DatabaseKind::Nacos || d == DatabaseKind::Apollo) {
        a << A::OpenKvBrowser;
    }
    if (c.canServerAccounts) a << A::ServerAccounts;
    if (c.canServerDashboard) a << A::ServerDashboard;
    a << A::DbaTools;
    if (c.canBatchCompile) a << A::BatchCompileInvalid;
    if (c.canSearchDatabase) a << A::SearchDatabase;
    if (c.canSyncMetadata) a << A::SyncMetadata;
    if (opened) a << A::Separator << A::Disconnect;
    return a << A::Separator << A::MoveConnection << A::Separator << A::Refresh;
}

SqlNamespaceCapabilities sqlNamespaceCapabilities(DatabaseKind d, const QString &kind) {
    SqlNamespaceCapabilities c;
    const bool isDb = (kind == QLatin1String("database"));
    const bool isSchema = (kind == QLatin1String("schema"));
    if ((!isDb && !isSchema) || !isSqlTabularNavigationDriver(d))
        return c;

    const bool bare = isBareManualJdbcDriver(d);
    const bool generic = isGenericJdbc(d);
    const bool remoteSqlite = usesRemoteSqliteDialect(d);
    const bool restrictedNs = generic || bare || remoteSqlite || usesInformixObjectCatalog(d);
    const auto tableCaps = sqlNavigationCapabilities(d);

    c.isSqlTabular = true;
    c.canOpenClose = d != DatabaseKind::Dremio && !restrictedNs && !usesVerifiedJdbcBaseTables(d);
    c.canEditDatabase = (isDb && supportsDatabaseEdit(d) && d != DatabaseKind::DatabricksSql) ||
                        (isSchema && (d == DatabaseKind::DatabricksSql || isCqlFamily(d)));
    c.canSetTablespace = isDb && supportsDatabaseTablespaceMove(d);
    c.canNamespaceProperties = supportsObjectProperties(d, kind);

    if (isDb) {
        c.canNewDatabase = supportsNamespace(d, NamespaceKind::Database) && !restrictedNs &&
                           d != DatabaseKind::Kylin && !isTrinoFamily(d) &&
                           d != DatabaseKind::RisingWave &&
                           !(hasAnalyticalJdbcWorkbench(d) && d != DatabaseKind::GBase8a &&
                             d != DatabaseKind::Teradata);
        c.canNewSchema = supportsNamespace(d, NamespaceKind::Schema) && !restrictedNs &&
                         d != DatabaseKind::Kylin &&
                         (!isInterSystems(d) || d == DatabaseKind::Iris);
        c.canDropNamespace = supportsNamespaceDrop(d, NamespaceKind::Database) &&
                             !restrictedNs && d != DatabaseKind::Kylin && !isTrinoFamily(d) &&
                             d != DatabaseKind::SQLServer &&
                             !(hasAnalyticalJdbcWorkbench(d) && d != DatabaseKind::GBase8a &&
                               d != DatabaseKind::Teradata) &&
                             (!usesTypedPgwireValues(d) || d == DatabaseKind::HighGo ||
                              d == DatabaseKind::Doltgres || d == DatabaseKind::CustomPostgres ||
                              usesGaussWireCatalog(d) || usesPostgresCoordinator(d) ||
                              d == DatabaseKind::RisingWave);
    } else {
        c.canNewDatabase = isStandardRdbmsNamespaceDriver(d) &&
                           supportsNamespace(d, NamespaceKind::Database);
        c.canNewSchema = (supportsNamespace(d, NamespaceKind::Schema) ||
                          supportsRestrictedSchemaDdl(d) || isCqlFamily(d) ||
                          d == DatabaseKind::Phoenix || d == DatabaseKind::Ignite3 ||
                          d == DatabaseKind::BigQuery || isSpanner(d) ||
                          d == DatabaseKind::SapHana || d == DatabaseKind::Iris ||
                          isStreamingSql(d) || isTrinoFamily(d)) &&
                         !restrictedNs && !usesVerifiedJdbcBaseTables(d) &&
                         !hasAnalyticalJdbcWorkbench(d) &&
                         d != DatabaseKind::Ignite2 && d != DatabaseKind::Dremio &&
                         d != DatabaseKind::Cache && d != DatabaseKind::Kylin;
        c.canDropNamespace = (supportsNamespaceDrop(d, NamespaceKind::Schema) ||
                              supportsRestrictedSchemaDdl(d) || isCqlFamily(d) ||
                              d == DatabaseKind::Phoenix || d == DatabaseKind::Ignite3 ||
                              d == DatabaseKind::BigQuery || isSpanner(d) ||
                              d == DatabaseKind::SapHana || d == DatabaseKind::Iris ||
                              isStreamingSql(d) || isTrinoFamily(d) ||
                              hasAnalyticalJdbcWorkbench(d)) &&
                             !restrictedNs && !usesVerifiedJdbcBaseTables(d) &&
                             d != DatabaseKind::Ignite2 && d != DatabaseKind::Dremio &&
                             d != DatabaseKind::Cache && d != DatabaseKind::Kylin;
    }

    c.canDropCascade = supportsObjectCascade(d, kind);

    const bool tableScopeAllowed = isSchema
        ? true
        : (d == DatabaseKind::SQLite || d == DatabaseKind::Impala || isMySqlFamily(d) ||
           hasOlapWorkbench(d) || d == DatabaseKind::Databend || d == DatabaseKind::Firebird ||
           d == DatabaseKind::ClickHouse || hasAnalyticalJdbcWorkbench(d) ||
           d == DatabaseKind::KwDb || d == DatabaseKind::CnosDb ||
           d == DatabaseKind::IoTDb || d == DatabaseKind::Tdengine);
    c.canNewTable = tableCaps.canCreateTable && tableScopeAllowed;

    const bool hasAnySource = supportsSourceDesign(d, QStringLiteral("view")) ||
                              supportsSourceDesign(d, QStringLiteral("function")) ||
                              supportsSourceDesign(d, QStringLiteral("procedure")) ||
                              supportsSourceDesign(d, QStringLiteral("trigger"));
    c.canNewSourceList = c.canNewTable && hasAnySource;

    const bool restrictedJdbcConsole = usesJdbcCatalog(d) && !hasGaussDatabaseNode(d) &&
                                       !usesPostgresDatabaseCatalogJdbc(d) &&
                                       d != DatabaseKind::Db2 && !isH2Family(d) &&
                                       d != DatabaseKind::HsqlDb && d != DatabaseKind::Derby &&
                                       d != DatabaseKind::Ignite2 && !isInterSystems(d) &&
                                       !isSpanner(d);
    const bool restrictedExtConsole = usesExtendedCatalog(d) && !isDistributedPostgres(d) &&
                                      d != DatabaseKind::ClickHouse && d != DatabaseKind::DuckDb &&
                                      !hasOlapWorkbench(d);
    c.canDatabaseConsole = !restrictedNs && !usesVerifiedJdbcBaseTables(d) && !isCqlFamily(d) &&
                           !restrictedJdbcConsole && !restrictedExtConsole;
    c.canDumpDatabaseSql = supportsDatabaseSqlDump(d, isSchema);
    c.canDbaTools = true;
    c.canDatabaseDictionary = true;
    c.canTableModel = er::supportsReverse(d);
    c.canSearchDatabase = true;
    return c;
}

QVector<NodeAction> buildSqlNamespaceActions(DatabaseKind d,
                                             const QString &kind,
                                             bool opened,
                                             const QVector<NodeAction> &extraCreateActions) {
    using A = NodeAction;
    const auto c = sqlNamespaceCapabilities(d, kind);
    QVector<A> actions;
    if (!c.isSqlTabular)
        return actions;
    actions.reserve(24);

    // Section 1: Lifecycle
    if (c.canOpenClose) actions << (opened ? A::CloseDatabase : A::OpenDatabase);
    if (c.canEditDatabase) actions << A::EditDatabase;
    if (c.canSetTablespace) actions << A::SetDatabaseTablespace;
    if (c.canNewDatabase) actions << A::NewDatabase;
    if (c.canNewSchema) actions << A::NewSchema;
    if (c.canDropNamespace) actions << A::DropNamespace;
    if (c.canDropCascade) actions << A::DropCascade;
    if (c.canNamespaceProperties) actions << A::NamespaceProperties;
    pushSeparator(actions);

    // Section 2: Authoring
    actions << A::NewQuery;
    if (c.canNewTable) actions << A::NewTable;
    for (const auto extra : extraCreateActions)
        actions << extra;
    if (d == DatabaseKind::Oscar && kind == QLatin1String("schema"))
        actions << A::ImportTable << A::ExportTable;
    if (c.canNewSourceList) actions << A::NewSourceList;
    pushSeparator(actions);

    // Section 3: Tools
    if (c.canDatabaseConsole) actions << A::DatabaseConsole;
    if (c.canDumpDatabaseSql) actions << A::DumpDatabaseSql;
    if (c.canDbaTools) actions << A::DbaTools;
    if (c.canDatabaseDictionary) actions << A::DatabaseDictionary;
    if (c.canTableModel) actions << A::TableModel;
    if (c.canSearchDatabase) actions << A::SearchDatabase;
    pushSeparator(actions);

    // Section 4: Refresh & Inspect
    actions << A::Refresh << A::CopyName;
    return actions;
}

SqlNavigationCapabilities sqlNavigationCapabilities(DatabaseKind driver) {
    SqlNavigationCapabilities c;
    if (!isSqlTabularNavigationDriver(driver))
        return c;

    c.isSqlTabular = true;
    c.isBareManualJdbc = isBareManualJdbcDriver(driver);

    const bool generic = isGenericJdbc(driver);
    const bool cql = isCqlFamily(driver);
    const bool remoteSqlite = usesRemoteSqliteDialect(driver);

    if (generic || cql || remoteSqlite || driver == DatabaseKind::Kylin || c.isBareManualJdbc) {
        c.canCreateTable = false;
        c.canAlterTable = false;
    } else if (usesExtendedCatalog(driver) && !isDistributedPostgres(driver)) {
        const bool designer = hasExtendedTableDesigner(driver) || hasOlapNativeTableDesigner(driver);
        c.canCreateTable = designer;
        c.canAlterTable = designer;
    } else if (driver == DatabaseKind::SunDb ||
               driver == DatabaseKind::XuguDb ||
               driver == DatabaseKind::Redshift ||
               usesInformixObjectCatalog(driver)) {
        c.canCreateTable = false;
        c.canAlterTable = true;
    } else {
        c.canCreateTable = true;
        c.canAlterTable = true;
    }

    c.canRenameTable = supportsTableAction(driver, TableAction::Rename);
    c.canDropTable = !cql && supportsTableAction(driver, TableAction::Drop);
    c.canDropCascade = c.canDropTable && supportsObjectCascade(driver, QStringLiteral("table"));
    // Generic JDBC only exposes write actions (ImportTable/DeleteRows) in scopedNodeActions
    // when genericJdbcCanWrite is true and the node is not a system catalog node.
    c.canDeleteRows = !generic && supportsTableAction(driver, TableAction::DeleteRows);
    c.canTruncateTable = supportsTableAction(driver, TableAction::Truncate);
    c.canCopyTable = supportsTableAction(driver, TableAction::CopyData);
    c.canImportTable = !generic && supportsTableAction(driver, TableAction::ImportCsv);
    c.canExportTable = supportsTableAction(driver, TableAction::ExportCsv);
    c.canDumpTable = supportsTableAction(driver, TableAction::ExportSql);
    c.canGenerateSql = !generic;
    c.canGenerateData = supportsUnifiedDataGeneration(driver) ||
                        supportsTableAction(driver, TableAction::GenerateData);
    c.canDictionary = supportsTableAction(driver, TableAction::Dictionary);
    c.canMaintainTable = supportsTableAction(driver, TableAction::Analyze) ||
                         supportsTableAction(driver, TableAction::Check) ||
                         supportsTableAction(driver, TableAction::Optimize) ||
                         supportsTableAction(driver, TableAction::Repair) ||
                         supportsTableAction(driver, TableAction::CountRows);
    c.canTablePermissions = supportsTableAction(driver, TableAction::GrantPrivileges);
    c.canTableModel = er::supportsReverse(driver);
    c.canTableBI = supportsTableAction(driver, TableAction::BuildBI);
    c.canPasteTable = c.canCopyTable;
    c.canShareTable = c.canDictionary;
    c.canObjectProperties = supportsObjectProperties(driver, QStringLiteral("table"));
    c.canDatabaseDictionary = true;
    return c;
}

QVector<NodeAction> buildSqlTableActions(DatabaseKind driver,
                                         const QVector<NodeAction> &extraStructureActions) {
    using A = NodeAction;
    const auto c = sqlNavigationCapabilities(driver);
    QVector<A> actions;
    actions.reserve(32);

    // Section 1: Open & Query
    actions << A::Preview << A::FastOpen << A::TableViews << A::NewQuery << A::Separator;

    // Section 2: Structure & Write
    if (c.canAlterTable) actions << A::AlterTable;
    if (c.canCreateTable) actions << A::NewTable;
    for (const auto extra : extraStructureActions)
        actions << extra;
    if (c.canDropTable) actions << A::DropTable;
    if (c.canDropCascade) actions << A::DropCascade;
    if (c.canDeleteRows) actions << A::DeleteRows;
    if (c.canTruncateTable) actions << A::TruncateTable;
    if (c.canCopyTable) actions << A::CopyTable;
    actions << A::Separator;

    // Section 3: Data & Analysis Tools
    if (c.canTablePermissions) actions << A::TablePermissions;
    if (c.canImportTable) actions << A::ImportTable;
    if (c.canExportTable) actions << A::ExportTable;
    if (c.canGenerateData) actions << A::GenerateTableData;
    if (c.canDictionary) actions << A::Dictionary;
    if (c.canDumpTable) actions << A::DumpTable;
    if (c.canGenerateSql) actions << A::GenerateSql;
    if (c.canMaintainTable) actions << A::MaintainTable;
    if (c.canTableModel) actions << A::TableModel;
    if (c.canTableBI) actions << A::TableBI;
    actions << A::Separator;

    // Section 4: Organize & Clipboard
    actions << A::ManageTableGroup << A::ToggleFavoriteTable << A::CopyTableReference;
    if (c.canPasteTable) actions << A::PasteTable;
    if (c.canShareTable) actions << A::ShareTable;
    if (c.canRenameTable) actions << A::RenameTable;
    actions << A::Separator;

    // Section 5: Inspect & Refresh
    actions << A::Refresh << A::Definition;
    if (c.canObjectProperties) actions << A::ObjectProperties;
    actions << A::CopyName;
    return actions;
}

QVector<NodeAction> buildSqlTablesFolderActions(DatabaseKind driver,
                                                const QString &kind,
                                                const QVector<NodeAction> &extraCreateActions) {
    using A = NodeAction;
    const auto c = sqlNavigationCapabilities(driver);
    QVector<A> actions;
    actions.reserve(16);

    // Section 1: Create
    if (c.canCreateTable) actions << A::NewTable;
    for (const auto extra : extraCreateActions)
        actions << extra;
    actions << A::Separator;

    // Section 2: Data & Tools
    if (c.canImportTable) actions << A::ImportTable;
    if (c.canExportTable) actions << A::ExportTable;
    if (c.canGenerateData) actions << A::GenerateTableData;
    if (c.canDictionary) actions << A::Dictionary;
    if (c.canTableModel) actions << A::TableModel;
    actions << A::Separator;

    // Section 3: Organize & Refresh
    actions << A::ManageTableGroup;
    if (kind == QLatin1String("tableGroup"))
        actions << A::RenameTableGroup << A::DeleteTableGroup;
    if (c.canPasteTable) actions << A::PasteTable;
    actions << A::Refresh << A::CopyName;
    return actions;
}

SqlViewCapabilities sqlViewCapabilities(DatabaseKind d, const QString &kind) {
    SqlViewCapabilities c;
    if (!isSqlTabularNavigationDriver(d))
        return c;

    const bool isMv = (kind == QLatin1String("materializedView") ||
                       kind == QLatin1String("materializedViews"));
    const QString objKind = isMv ? QStringLiteral("materializedView") : QStringLiteral("view");
    const bool generic = isGenericJdbc(d);
    const bool sourceDesign = !generic && supportsSourceDesign(d, objKind);

    c.isSqlTabular = true;
    c.canCreate = sourceDesign || (!isMv && d == DatabaseKind::Phoenix);
    if (isMv) {
        c.canEdit = !generic && (supportsMaterializedViewRevision(d) ||
                                 d == DatabaseKind::Trino || d == DatabaseKind::QuestDb ||
                                 d == DatabaseKind::GBase8s || d == DatabaseKind::ClickHouse ||
                                 d == DatabaseKind::Databend || d == DatabaseKind::MySQL ||
                                 d == DatabaseKind::BigQuery || d == DatabaseKind::Snowflake ||
                                 d == DatabaseKind::DatabricksSql || d == DatabaseKind::Oscar ||
                                 usesNativePostgres(d) || hasGaussDatabaseNode(d) ||
                                 usesPostgresDatabaseCatalogJdbc(d) || isStreamingSql(d));
        c.canDrop = sourceDesign;
    } else {
        c.canEdit = sourceDesign || d == DatabaseKind::Phoenix;
        c.canDrop = sourceDesign || d == DatabaseKind::Phoenix || isCqlFamily(d);
    }
    c.canDropCascade = c.canDrop && supportsObjectCascade(d, objKind);
    c.canRename = sourceDesign && supportsObjectRename(d, objKind);
    c.canCompile = supportsObjectCompile(d, objKind);
    c.canGenerateSql = !generic;
    c.canObjectProperties = supportsObjectProperties(d, objKind);
    return c;
}

QVector<NodeAction> buildSqlViewsFolderActions(DatabaseKind d,
                                               const QString &kind,
                                               const QVector<NodeAction> &extraCreateActions) {
    using A = NodeAction;
    const auto c = sqlViewCapabilities(d, kind);
    QVector<A> actions;
    if (c.canCreate && !isCqlFamily(d))
        actions << A::NewSource;
    for (const auto extra : extraCreateActions)
        actions << extra;
    pushSeparator(actions);
    actions << A::Refresh << A::CopyName;
    return actions;
}

QVector<NodeAction> buildSqlViewActions(DatabaseKind d,
                                        const QString &kind,
                                        const QVector<NodeAction> &extraActions) {
    using A = NodeAction;
    const bool isMv = (kind == QLatin1String("materializedView"));
    const auto c = sqlViewCapabilities(d, kind);
    QVector<A> actions;
    actions.reserve(20);

    // Section 1: Open & Query
    actions << A::Preview;
    if (isCqlFamily(d)) actions << A::TableViews;
    actions << A::NewQuery;
    if (c.canGenerateSql) actions << A::GenerateSql;
    pushSeparator(actions);

    // Section 2: Authoring
    if (isCqlFamily(d)) {
        actions << A::EditCqlView << A::DropSource;
    } else {
        if (c.canEdit) actions << A::EditSource;
        if (isMv && supportsMaterializedViewRefresh(d)) actions << A::RefreshMaterializedView;
        if (c.canRename) actions << A::RenameObject;
        if (isMv && !materializedViewSettings(d).isEmpty()) actions << A::EditMaterializedViewSettings;
        if (c.canCompile) actions << A::CompileObject;
        if (c.canCreate && !isGenericJdbc(d)) actions << A::NewSource;
        if (c.canDrop) actions << A::DropSource;
        if (c.canDropCascade) actions << A::DropCascade;
    }
    if (!isMv && d == DatabaseKind::Kylin)
        actions << A::ExportTable << A::Dictionary << A::TableModel;
    for (const auto extra : extraActions)
        actions << extra;
    pushSeparator(actions);

    // Section 3: Inspect & Refresh
    actions << A::Definition;
    if (c.canObjectProperties) actions << A::ObjectProperties;
    actions << A::Refresh << A::CopyName;
    return actions;
}

SqlTableChildCapabilities sqlTableChildCapabilities(DatabaseKind d, const QString &kind) {
    SqlTableChildCapabilities c;
    const bool isFolder = (kind == QLatin1String("columns") || kind == QLatin1String("indexes") ||
                           kind == QLatin1String("primaryKeys") || kind == QLatin1String("foreignKeys") ||
                           kind == QLatin1String("checks") || kind == QLatin1String("constraints"));
    const QString objKind =
        kind == QLatin1String("columns") ? QStringLiteral("column")
        : kind == QLatin1String("indexes") ? QStringLiteral("index")
        : kind == QLatin1String("primaryKeys") ? QStringLiteral("primaryKey")
        : kind == QLatin1String("foreignKeys") ? QStringLiteral("foreignKey")
        : kind == QLatin1String("checks") ? QStringLiteral("check")
        : kind == QLatin1String("constraints") ? QStringLiteral("constraint")
        : kind;

    c.canObjectProperties = !isFolder && supportsObjectProperties(d, objKind);
    c.canDefinition = !isFolder && (objKind == QLatin1String("constraint") ||
                                    objKind == QLatin1String("index") ||
                                    d == DatabaseKind::Phoenix ||
                                    d == DatabaseKind::Dremio ||
                                    hasAnalyticalJdbcWorkbench(d) ||
                                    hasOlapWorkbench(d) ||
                                    d == DatabaseKind::Databend ||
                                    (d == DatabaseKind::ClickHouse && objKind == QLatin1String("primaryKey")) ||
                                    (d == DatabaseKind::Materialize && objKind == QLatin1String("index")));
    if (objKind == QLatin1String("constraint"))
        return c;

    if (d == DatabaseKind::Tdengine) {
        if (objKind == QLatin1String("index")) {
            c.canCreate = true;
            c.canDelete = !isFolder;
        }
        return c;
    }

    if (isReadOnlyTableChildDriver(d)) {
        if (d == DatabaseKind::Materialize && objKind == QLatin1String("index") && !isFolder)
            c.canRename = true;
        return c;
    }

    if (d == DatabaseKind::Phoenix) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("index")) {
            c.canCreate = isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (d == DatabaseKind::Dremio) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("primaryKey")) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (d == DatabaseKind::ClickHouse) {
        const bool indexEdit = objKind == QLatin1String("index") && hasExtendedTableDesigner(d);
        if (objKind == QLatin1String("column") || objKind == QLatin1String("check") || indexEdit) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (isSpanner(d)) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("index") ||
            objKind == QLatin1String("foreignKey") || objKind == QLatin1String("check")) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (hasAnalyticalJdbcWorkbench(d)) {
        const bool idx = (d == DatabaseKind::GBase8a || d == DatabaseKind::Teradata);
        if (objKind == QLatin1String("column") || objKind == QLatin1String("foreignKey") ||
            objKind == QLatin1String("check") || (objKind == QLatin1String("index") && idx)) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (hasOlapWorkbench(d)) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("index") ||
            (objKind == QLatin1String("foreignKey") && isAnalyticalMySql(d))) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (d == DatabaseKind::Databend || d == DatabaseKind::QuestDb) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("index")) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (d == DatabaseKind::BigQuery) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("foreignKey") ||
            objKind == QLatin1String("index") || objKind == QLatin1String("primaryKey")) {
            c.canCreate = isFolder ? (objKind != QLatin1String("primaryKey")) : false;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (isInterSystems(d)) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("index") ||
            objKind == QLatin1String("foreignKey") || objKind == QLatin1String("primaryKey")) {
            c.canCreate = true;
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }
    if (d == DatabaseKind::SapHana) {
        if (objKind == QLatin1String("column") || objKind == QLatin1String("index") ||
            objKind == QLatin1String("foreignKey") || objKind == QLatin1String("check") ||
            objKind == QLatin1String("primaryKey")) {
            c.canCreate = objKind != QLatin1String("primaryKey");
            c.canEdit = !isFolder;
            c.canDelete = !isFolder;
        }
        return c;
    }

    if (d == DatabaseKind::DatabricksSql && objKind == QLatin1String("index"))
        return c;
    if (d == DatabaseKind::Impala && (objKind == QLatin1String("index") || objKind == QLatin1String("primaryKey")))
        return c;

    // Standard RDBMS, DuckDb, Firebird, Db2, H2, HsqlDb, Derby
    if (objKind == QLatin1String("primaryKey")) {
        c.canCreate = isFolder && d == DatabaseKind::Firebird;
        c.canEdit = !isFolder;
        c.canDelete = !isFolder;
        return c;
    }
    c.canCreate = true;
    c.canEdit = !isFolder;
    c.canDelete = !isFolder;
    c.canRefreshIndexStats = !isFolder && d == DatabaseKind::Firebird &&
                             objKind == QLatin1String("index");
    c.canToggleState = !isFolder &&
                       (objKind == QLatin1String("foreignKey") ||
                        objKind == QLatin1String("check")) &&
                       (usesSchemaOnlyJdbc(d) || usesOracleSql(d) || d == DatabaseKind::SQLServer);
    c.canCompile = !isFolder && supportsObjectCompile(d, objKind);
    return c;
}

QVector<NodeAction> buildSqlTableChildFolderActions(DatabaseKind d,
                                                    const QString &kind,
                                                    const QVector<NodeAction> &extraActions) {
    using A = NodeAction;
    const auto c = sqlTableChildCapabilities(d, kind);
    QVector<A> actions;
    if (c.canCreate) actions << A::NewTableChild;
    for (const auto extra : extraActions)
        actions << extra;
    pushSeparator(actions);
    actions << A::Refresh << A::CopyName;
    return actions;
}

QVector<NodeAction> buildSqlTableChildActions(DatabaseKind d,
                                              const QString &kind,
                                              const QVector<NodeAction> &extraActions) {
    using A = NodeAction;
    const auto c = sqlTableChildCapabilities(d, kind);
    QVector<A> actions;
    if (c.canEdit) actions << A::EditTableChild;
    if (c.canCreate && kind != QLatin1String("primaryKey")) actions << A::NewTableChild;
    if (c.canDelete) actions << A::DeleteTableChild;
    if (c.canRename) actions << A::RenameObject;
    if (c.canToggleState) {
        pushSeparator(actions);
        actions << A::EnableTableChild << A::DisableTableChild;
    }
    if (c.canRefreshIndexStats) actions << A::RefreshIndexStatistics;
    if (c.canCompile) actions << A::CompileObject;
    for (const auto extra : extraActions)
        actions << extra;
    pushSeparator(actions);
    if (c.canDefinition) actions << A::Definition;
    if (c.canObjectProperties) actions << A::ObjectProperties;
    actions << A::Refresh << A::CopyName;
    return actions;
}

void enrichSqlNamespaceActions(QVector<NodeAction> &actions,
                               DatabaseKind driver,
                               const QString &kind) {
    using A = NodeAction;
    if ((kind != QLatin1String("database") && kind != QLatin1String("schema")) ||
        !isSqlTabularNavigationDriver(driver)) {
        return;
    }
    const auto c = sqlNavigationCapabilities(driver);
    auto insertBeforeRefresh = [&](A action) {
        if (actions.contains(action))
            return;
        const int ref = actions.indexOf(A::Refresh);
        actions.insert(ref < 0 ? int(actions.size()) : ref, action);
    };
    insertBeforeRefresh(A::DbaTools);
    if (c.canDatabaseDictionary)
        insertBeforeRefresh(A::DatabaseDictionary);
    if (c.canTableModel)
        insertBeforeRefresh(A::TableModel);
    if (!actions.contains(A::CopyName))
        actions << A::CopyName;
}

} // namespace quesail
