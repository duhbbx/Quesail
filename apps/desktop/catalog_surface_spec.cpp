// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "catalog_surface_spec.hpp"

#include "query_surface_spec.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/native_wire_profiles.hpp"

#include <QStringList>

namespace quesail {

ScopeNamespaceSpec scopeNamespaceSpec(const ConnectionProfile &profile) {
    using K = DatabaseKind;
    const K d = profile.driver;
    ScopeNamespaceSpec spec;
    spec.databaseLabel = (d == K::DatabricksSql)
        ? QStringLiteral("Catalog")
        : ((d == K::Nacos) ? QStringLiteral("命名空间") : QStringLiteral("数据库"));
    spec.schemaLabel = (d == K::Inceptor)
        ? QStringLiteral("数据库")
        : QStringLiteral("Schema");

    if (isFileDatabase(d) && d != K::DuckDb) {
        spec.defaultSchema = (d == K::SQLite) ? QStringLiteral("main") : QString{};
        return spec;
    }
    if (d == K::Firebird || d == K::Access)
        return spec;

    const bool sparkCatalog = usesSparkObjectDialect(d);
    const bool postgresDbCatalogJdbc = usesPostgresDatabaseCatalogJdbc(d);
    const bool explicitTwoLevelAnalytics =
        d == K::Redshift || d == K::Vertica || d == K::Synapse ||
        d == K::FabricWarehouse || d == K::Netezza || d == K::Hologres;
    const bool explicitRootSchema =
        d == K::DuckDb || d == K::Oracle || d == K::OceanBaseOracle ||
        d == K::Dameng || d == K::YashanDb || d == K::MogDb || d == K::IvorySql;
    const bool rootSchemaJdbc =
        d != K::Kylin && !sparkCatalog && !explicitTwoLevelAnalytics &&
        (usesSchemaAtConnection(d) || isManualJdbc(d)) &&
        !hasGaussDatabaseNode(d) && d != K::Snowflake &&
        d != K::DatabricksSql && !postgresDbCatalogJdbc && !isInterSystems(d);
    if (explicitRootSchema || rootSchemaJdbc) {
        spec.hasSchema = true;
        spec.schemaAtRoot = true;
        spec.defaultSchema = (d == K::DuckDb) ? QStringLiteral("main") : profile.user.trimmed();
        return spec;
    }

    if (isMySqlFamily(d) || isAnalyticalMySql(d) || d == K::GreatSql ||
        d == K::GoldenDb || d == K::TdSql || d == K::PolarDbMySql ||
        d == K::PolarDbX || d == K::Impala) {
        spec.hasDatabase = true;
        return spec;
    }

    if (usesNativePostgres(d) || postgresDbCatalogJdbc || usesGaussCatalog(d) ||
        hasGaussDatabaseNode(d) || explicitTwoLevelAnalytics || d == K::SQLServer ||
        d == K::Db2 || d == K::Snowflake || d == K::DatabricksSql || isTrinoFamily(d) ||
        isInterSystems(d) || sparkCatalog || d == K::CockroachDb ||
        d == K::YugabyteDb || d == K::TimescaleDb || isSpanner(d) ||
        d == K::KwDb || d == K::Kylin || isGenericJdbc(d)) {
        spec.hasDatabase = true;
        spec.hasSchema = !profile.http.enabled;
        if (d == K::SQLServer)
            spec.defaultSchema = QStringLiteral("dbo");
        else if (d == K::Db2)
            spec.defaultSchema = profile.user.trimmed();
        else if (usesNativePostgres(d) || postgresDbCatalogJdbc || usesGaussCatalog(d) ||
                 hasGaussDatabaseNode(d) || d == K::CockroachDb ||
                 d == K::YugabyteDb || d == K::TimescaleDb)
            spec.defaultSchema = QStringLiteral("public");
        return spec;
    }

    const bool atConn = usesSchemaAtConnection(d);
    spec.hasDatabase = !atConn;
    spec.hasSchema = atConn;
    spec.schemaAtRoot = atConn;
    return spec;
}

bool queryTransactionsSupported(const ConnectionProfile &p) {
    return !p.http.enabled &&
           (!nativeWireProfile(p.driver) ||
            isAnalyticalMySql(p.driver) ||
            isMySqlFamily(p.driver) ||
            usesPostgresCatalogDdl(p.driver)) &&
           (!isManualJdbc(p.driver) ||
            usesSchemaOnlyJdbc(p.driver) ||
            p.driver == DatabaseKind::SunDb ||
            p.driver == DatabaseKind::Oscar ||
            p.driver == DatabaseKind::XuguDb ||
            p.driver == DatabaseKind::Redshift ||
            p.driver == DatabaseKind::Dremio ||
            isH2Family(p.driver) ||
            p.driver == DatabaseKind::HsqlDb ||
            p.driver == DatabaseKind::Derby ||
            hasAnalyticalJdbcWorkbench(p.driver)) &&
           !isCommandDatabase(p.driver) &&
           !usesRemoteSqliteDialect(p.driver) &&
           p.driver != DatabaseKind::ClickHouse &&
           p.driver != DatabaseKind::Databend &&
           p.driver != DatabaseKind::CnosDb &&
           p.driver != DatabaseKind::Access &&
           p.driver != DatabaseKind::Tdengine &&
           p.driver != DatabaseKind::Ignite2 &&
           p.driver != DatabaseKind::Ignite3 &&
           !isHiveThrift(p.driver) &&
           p.driver != DatabaseKind::BigQuery &&
           !isCqlFamily(p.driver) &&
           p.driver != DatabaseKind::IoTDb;
}

QString defaultPrimaryDatabaseForConnection(const ConnectionProfile &p) {
    if (p.driver == DatabaseKind::SparkSql ||
        configuredKyuubiEngine(p) == QLatin1String("SPARK_SQL")) {
        return QStringLiteral("spark_catalog");
    }
    if (p.driver == DatabaseKind::Kylin)
        return metadataDatabase(p, {});
    if (p.driver == DatabaseKind::Kyuubi)
        return {};
    return p.database;
}

QueryScopeSpec queryScopeSpec(const ConnectionProfile &p, bool isQueryTab) {
    QueryScopeSpec spec;
    const auto d = p.driver;
    const bool spark = canUseSparkObjectDialect(p);
    spec.schemaOnly = usesSchemaOnlyJdbc(d) || d == DatabaseKind::SunDb || d == DatabaseKind::Oscar;
    const bool nacos = d == DatabaseKind::Nacos;
    const bool apollo = d == DatabaseKind::Apollo;
    const bool consul = d == DatabaseKind::Consul;
    const bool remoteSqlite = usesRemoteSqliteDialect(d);
    const bool analyticalNoDbScope = hasAnalyticalJdbcWorkbench(d) && !analyticalJdbcDatabaseScope(d);

    spec.schemaOnDatabase = isStreamingSql(d) ||
                            isInterSystems(d) ||
                            d == DatabaseKind::XuguDb ||
                            d == DatabaseKind::Redshift ||
                            d == DatabaseKind::Snowflake ||
                            d == DatabaseKind::DatabricksSql ||
                            usesTranswarpWarehouse(d) ||
                            isGenericJdbc(d) ||
                            usesNativePostgres(d) ||
                            usesPostgresDatabaseCatalogJdbc(d) ||
                            analyticalNoDbScope ||
                            spark;
    spec.usesSchemaCatalogAtConnection =
        (usesSchemaAtConnection(d) && !spark) || d == DatabaseKind::DuckDb;

    spec.clearSchema = p.http.enabled ||
                       isSpanner(d) ||
                       (!spec.schemaOnDatabase &&
                        !usesSchemaAtConnection(d) &&
                        !isTrinoFamily(d) &&
                        d != DatabaseKind::DuckDb);

    spec.primarySelectable = isQueryTab &&
                             !consul &&
                             !remoteSqlite &&
                             (spark ||
                              d == DatabaseKind::Impala ||
                              d == DatabaseKind::Kylin ||
                              d == DatabaseKind::Snowflake ||
                              d == DatabaseKind::DatabricksSql ||
                              analyticalJdbcDatabaseScope(d) ||
                              !isManualJdbc(d)) &&
                             !isFileDatabase(d) &&
                             !isRedisFamily(d) &&
                             d != DatabaseKind::RabbitMq &&
                             d != DatabaseKind::Kafka &&
                             d != DatabaseKind::RocketMq &&
                             d != DatabaseKind::ZooKeeper &&
                             !isEtcd(d) &&
                             (spark || !usesSchemaAtConnection(d));

    spec.secondarySelectable = isQueryTab &&
                               !p.http.enabled &&
                               d != DatabaseKind::Cache &&
                               !isSpanner(d) &&
                               (spec.schemaOnDatabase ||
                                usesSchemaAtConnection(d) ||
                                analyticalNoDbScope ||
                                isTrinoFamily(d) ||
                                d == DatabaseKind::DuckDb);

    const bool txSupported = queryTransactionsSupported(p);
    const auto surface = querySurfaceSpec(d, p.http.enabled, txSupported, hasQuerySurfaceCompiler(d));
    spec.primaryVisible = !spec.schemaOnly &&
                          !consul &&
                          !remoteSqlite &&
                          (spec.primarySelectable || !surface.hidePrimaryScopeWhenUnselectable);

    if (d == DatabaseKind::SparkSql || configuredKyuubiEngine(p) == QLatin1String("SPARK_SQL"))
        spec.defaultPrimaryDatabase = QStringLiteral("spark_catalog");
    else if (d == DatabaseKind::Kylin)
        spec.defaultPrimaryDatabase = metadataDatabase(p, {});

    if (nacos)
        spec.primaryHelpKey = QStringLiteral("命名空间；可展开列表或输入 ID。");
    else if (apollo)
        spec.primaryHelpKey = QStringLiteral("Apollo 应用 AppId；可展开列表或输入名称。");
    else if (spark)
        spec.primaryHelpKey = QStringLiteral("Spark Catalog，可展开读取或输入已配置的名称。");
    else if (d == DatabaseKind::NebulaGraph)
        spec.primaryHelpKey = QStringLiteral("图空间；可输入名称或从左侧目录新建查询");
    else if (isInterSystems(d))
        spec.primaryHelpKey = QStringLiteral("切换 Namespace 后使用独立 SQL 会话");
    else if (usesSchemaOnlyJdbc(d))
        spec.primaryHelpKey = QStringLiteral("当前连接按 Schema 组织对象");
    else if (usesOracleSql(d))
        spec.primaryHelpKey = QStringLiteral("Oracle 服务 / SID / TNS 由连接决定，请切换连接来改变服务");
    else if (d == DatabaseKind::SQLite)
        spec.primaryHelpKey = p.database;
    else
        spec.primaryHelpKey = QStringLiteral("数据库；展开列表读取可访问数据库，也可以输入名称。切换会重建本标签会话。");

    if (d == DatabaseKind::Cache)
        spec.secondaryHelpKey = QStringLiteral("Caché 查询请使用 Schema 限定名称");
    else if (isSpanner(d))
        spec.secondaryHelpKey = QStringLiteral("Spanner 查询按连接的方言执行，访问其他 Schema 时使用限定名称");
    else if (p.http.enabled)
        spec.secondaryHelpKey = QStringLiteral("HTTP 不保留会话，请在 SQL 中使用 Schema 限定名称");
    else if (isMySqlFamily(d))
        spec.secondaryHelpKey = QStringLiteral("MySQL / MariaDB 的 Schema 与数据库相同，使用左侧数据库列表切换");
    else if (isCqlFamily(d))
        spec.secondaryHelpKey = surface.secondaryScopeTooltip;
    else if (spec.secondarySelectable)
        spec.secondaryHelpKey = QStringLiteral("默认 Schema；展开读取列表，也可以输入名称。切换会重建本标签会话，并核对未提交事务。");
    else
        spec.secondaryHelpKey = QStringLiteral("此引擎的默认 Schema 不能独立切换，请使用限定名称");

    spec.secondaryFallbackLabel = d == DatabaseKind::SQLite
        ? QStringLiteral("main")
        : QStringLiteral("默认 Schema");
    return spec;
}

QString queryCatalogRequestNodeKind(const ConnectionProfile &p, bool schemas) {
    if (!schemas && p.driver == DatabaseKind::Nacos)
        return QStringLiteral("nacosNamespaces");
    if (!schemas && p.driver == DatabaseKind::Apollo)
        return QStringLiteral("apolloApps");
    if (schemas &&
        (usesSparkObjectDialect(p.driver) || !usesSchemaAtConnection(p.driver)) &&
        p.driver != DatabaseKind::DuckDb) {
        return QStringLiteral("database");
    }
    return QStringLiteral("connection");
}

QString queryCatalogLoadingStatusKey(DatabaseKind driver, bool schemas) {
    if (schemas)
        return QStringLiteral("正在读取 Schema 列表…");
    if (driver == DatabaseKind::Nacos)
        return QStringLiteral("正在读取命名空间…");
    if (driver == DatabaseKind::Apollo)
        return QStringLiteral("正在读取应用列表…");
    return QStringLiteral("正在读取数据库列表…");
}

bool opensQueryOnNamespaceExpand(DatabaseKind driver) {
    return !isInfraService(driver) &&
           !isObjectStorage(driver) &&
           !isCommProtocol(driver) &&
           !isRedisFamily(driver);
}

QString queryTabNamespaceName(const ConnectionProfile &p,
                              const QString &database,
                              const QString &schema) {
    if (usesSchemaOnlyJdbc(p.driver) || p.driver == DatabaseKind::SunDb || p.driver == DatabaseKind::Oscar)
        return schema;
    if (!database.isEmpty() && !schema.isEmpty())
        return database + QLatin1Char('.') + schema;
    return !schema.isEmpty() ? schema : database;
}

CatalogActivationAction resolveCatalogActivation(const CatalogNode &node,
                                                 DatabaseKind driver,
                                                 bool triggerSourceDesignSupported) {
    const QString &k = node.kind;
    if (k == QLatin1String("connection")) {
        if (driver != DatabaseKind::Unknown) {
            if (isCommProtocol(driver))
                return CatalogActivationAction::OpenInfraNode;
            if (driver == DatabaseKind::Ssh)
                return CatalogActivationAction::ExpandAndOpenSsh;
            if (isObjectStorage(driver) || isInfraService(driver))
                return CatalogActivationAction::ExpandAndOpenInfraNode;
        }
        if (!node.expandable)
            return CatalogActivationAction::OpenConnection;
        return CatalogActivationAction::ToggleExpandAndOpenObjects;
    }
    if (k == QLatin1String("k8s_namespace"))
        return CatalogActivationAction::ToggleExpandAndOpenInfraNode;

    static const QStringList kInfraLeafKinds = {
        QStringLiteral("ssh_terminal"), QStringLiteral("ssh_sftp"),
        QStringLiteral("ssh_forwards"), QStringLiteral("ssh_processes"),
        QStringLiteral("ssh_monitor"), QStringLiteral("ssh_systemd"),
        QStringLiteral("ssh_nginx"), QStringLiteral("ssh_docker"),
        QStringLiteral("ssh_frp"), QStringLiteral("ssh_dns"),
        QStringLiteral("ssh_firewall"), QStringLiteral("ssh_python"),
        QStringLiteral("ssh_updates"), QStringLiteral("ssh_file_search"),
        QStringLiteral("storage_bucket"), QStringLiteral("k8s_resource_kind"),
        QStringLiteral("ldap_entry"),
    };
    if (kInfraLeafKinds.contains(k))
        return CatalogActivationAction::OpenInfraNode;

    if (k == QLatin1String("redisKeys") || k == QLatin1String("redisQuery"))
        return CatalogActivationAction::OpenObjects;
    if (k == QLatin1String("redisDatabase"))
        return CatalogActivationAction::ExpandAndOpenObjects;
    if (k == QLatin1String("serverAccounts"))
        return CatalogActivationAction::OpenServerAccounts;
    if (k == QLatin1String("scheduledJobs"))
        return CatalogActivationAction::OpenScheduledJobs;
    if (k == QLatin1String("tablespaces") || k == QLatin1String("filegroups") ||
        k == QLatin1String("tablespace") || k == QLatin1String("filegroup"))
        return CatalogActivationAction::OpenTablespaces;
    if (k == QLatin1String("event"))
        return CatalogActivationAction::OpenEvent;
    if (k == QLatin1String("foreignTable") || k == QLatin1String("dynamicTable"))
        return CatalogActivationAction::PreviewNode;
    if (k == QLatin1String("querySnippet"))
        return CatalogActivationAction::OpenSnippet;
    if (k == QLatin1String("queryLibraryFile"))
        return CatalogActivationAction::OpenQueryLibraryFile;
    if (k == QLatin1String("querySnippets") || k == QLatin1String("queryLibrary") ||
        k == QLatin1String("snippetGroup")) {
        return CatalogActivationAction::OpenQueryLibrary;
    }

    static const QStringList kPreviewKinds = {
        QStringLiteral("rabbitOverview"), QStringLiteral("rabbitQueue"),
        QStringLiteral("rabbitExchange"), QStringLiteral("rabbitBindings"),
        QStringLiteral("rabbitConsumers"), QStringLiteral("etcdStatus"),
        QStringLiteral("etcdKey"), QStringLiteral("consulKey"),
        QStringLiteral("consulToken"), QStringLiteral("consulRole"),
        QStringLiteral("consulPolicy"), QStringLiteral("nacosConfig"),
        QStringLiteral("zooStatus"), QStringLiteral("kafkaBrokers"),
        QStringLiteral("kafkaGroup"), QStringLiteral("kafkaPartition"),
        QStringLiteral("pulsarPartition"), QStringLiteral("pulsarSubscription"),
        QStringLiteral("rocketBrokers"), QStringLiteral("rocketQueues"),
        QStringLiteral("rocketOffsets"), QStringLiteral("rocketQueue"),
        QStringLiteral("rocketGroup"), QStringLiteral("searchIndex"),
        QStringLiteral("searchAlias"), QStringLiteral("searchTemplate"),
        QStringLiteral("httpServiceInfo"), QStringLiteral("nativeWireInfo"),
        QStringLiteral("couchbaseCollection"), QStringLiteral("firestoreCollection"),
        QStringLiteral("cosmosContainer"), QStringLiteral("ravenCollection"),
        QStringLiteral("couchdbDatabase"), QStringLiteral("hbaseTable"),
        QStringLiteral("dynamoTable"), QStringLiteral("natsConsumer"),
        QStringLiteral("natsInfo"), QStringLiteral("artemisQueue"),
        QStringLiteral("artemisAddress"), QStringLiteral("sqsQueue"),
        QStringLiteral("serviceBusQueue"), QStringLiteral("pubSubTopic"),
        QStringLiteral("pubSubSubscription"), QStringLiteral("mqttTopic"),
        QStringLiteral("salesforceField"), QStringLiteral("salesforceObject"),
        QStringLiteral("timescaleAggregate"), QStringLiteral("timescaleChunk"),
        QStringLiteral("streamTable"), QStringLiteral("streamView"),
        QStringLiteral("streamSource"), QStringLiteral("streamSink"),
        QStringLiteral("messageResource"), QStringLiteral("serviceBusSubscription"),
        QStringLiteral("vectorCollection"), QStringLiteral("vectorPartition"),
        QStringLiteral("vectorIndex"), QStringLiteral("vectorField"),
        QStringLiteral("vectorAlias"), QStringLiteral("vectorTenant"),
        QStringLiteral("vectorPropertyIndex"),
        QStringLiteral("partition"), QStringLiteral("subpartition"),
        QStringLiteral("partitionFunction"), QStringLiteral("partitionScheme"),
        QStringLiteral("externalCatalogTable"), QStringLiteral("hivePartition"),
        QStringLiteral("impalaPartition"), QStringLiteral("iotdbDevice"),
        QStringLiteral("cnosStream"), QStringLiteral("tdStream"),
        QStringLiteral("neoLabel"), QStringLiteral("neoType"),
        QStringLiteral("nebulaTag"), QStringLiteral("nebulaEdge"),
        QStringLiteral("apolloItem"), QStringLiteral("zooNode"),
        QStringLiteral("cassandraTable"), QStringLiteral("kylinLogicalView"),
        QStringLiteral("kylinInternalTable"),
    };
    if (k == QLatin1String("table") || isSourceRelation(k) ||
        k == QLatin1String("redisKey") || k == QLatin1String("mongoCollection") ||
        kPreviewKinds.contains(k)) {
        return CatalogActivationAction::PreviewNode;
    }

    if (k == QLatin1String("trigger") && triggerSourceDesignSupported)
        return CatalogActivationAction::OpenSource;

    static const QStringList kTableChildKinds = {
        QStringLiteral("column"), QStringLiteral("index"),
        QStringLiteral("constraint"), QStringLiteral("foreignKey"),
        QStringLiteral("check"), QStringLiteral("trigger"),
        QStringLiteral("primaryKey"),
    };
    if (kTableChildKinds.contains(k))
        return CatalogActivationAction::OpenTableChild;

    if (k == QLatin1String("sequence") || k == QLatin1String("tablespace"))
        return CatalogActivationAction::PreviewNode;
    if (k == QLatin1String("function") || k == QLatin1String("procedure") ||
        k == QLatin1String("packageSpec") || k == QLatin1String("packageBody")) {
        return CatalogActivationAction::OpenSource;
    }
    if (node.expandable)
        return CatalogActivationAction::ToggleExpandAndOpenObjects;
    return CatalogActivationAction::None;
}

} // namespace quesail
