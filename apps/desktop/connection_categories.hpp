#pragma once

#include "quesail/database_types.hpp"
#include <utility>

namespace quesail::ui {

enum class ConnectionCategory {
    All,
    Favorites,
    Relational,
    Analytics,
    Domestic,
    Lightweight,
    Document,
    Graph,
    TimeSeries,
    Messaging,
    Configuration,
    ObjectStorage,
    Infrastructure,
    Remote,
    Custom
};

inline constexpr std::pair<ConnectionCategory, const char *> connectionCategories[]{
    {ConnectionCategory::All, "全部"},
    {ConnectionCategory::Relational, "关系型数据库"},
    {ConnectionCategory::Analytics, "数仓与分析"},
    {ConnectionCategory::Domestic, "国产数据库"},
    {ConnectionCategory::Lightweight, "轻量数据库"},
    {ConnectionCategory::Document, "文档、缓存与检索"},
    {ConnectionCategory::Graph, "图与向量"},
    {ConnectionCategory::TimeSeries, "时序数据库"},
    {ConnectionCategory::Messaging, "消息队列"},
    {ConnectionCategory::Configuration, "注册与配置"},
    {ConnectionCategory::ObjectStorage, "对象存储"},
    {ConnectionCategory::Infrastructure, "基础设施"},
    {ConnectionCategory::Remote, "远程与通信"},
    {ConnectionCategory::Custom, "自定义连接"}};

inline ConnectionCategory connectionCategory(DatabaseKind kind) {
    using K = DatabaseKind;
    using C = ConnectionCategory;
    switch (kind) {
    case K::Ssh:
    case K::Telnet:
    case K::SerialPort:
    case K::TcpSocket:
    case K::HttpApi:
    case K::WebSocket:
    case K::Grpc:
    case K::Rdp:
    case K::Vnc:
        return C::Remote;
    case K::AliyunOss:
    case K::TencentCos:
    case K::AmazonS3:
    case K::QiniuKodo:
    case K::MinIo:
    case K::RustFs:
    case K::CephRgw:
    case K::HuaweiObs:
    case K::CloudflareR2:
    case K::CustomS3:
    case K::WebDav:
    case K::AzureBlob:
    case K::GoogleCloudStorage:
    case K::WebHdfs:
    case K::Ftp:
    case K::Smb:
    case K::Sftp:
    case K::BackblazeB2:
    case K::Wasabi:
    case K::BaiduBos:
    case K::JdOss:
        return C::ObjectStorage;
    case K::Kubernetes:
    case K::Ldap:
    case K::Docker:
    case K::DockerRegistry:
    case K::Airflow:
    case K::DolphinScheduler:
    case K::Temporal:
    case K::Supabase:
    case K::Neon:
    case K::ArgoCd:
    case K::Apisix:
    case K::Kong:
    case K::XxlJob:
    case K::Jenkins:
        return C::Infrastructure;
    case K::RisingWave:
    case K::Materialize:
    case K::Cloudberry:
    case K::ClickHouse:
    case K::Databend:
    case K::DatabricksSql:
    case K::SapHana:
    case K::Teradata:
    case K::Vertica:
    case K::Exasol:
    case K::Doris:
    case K::SelectDb:
    case K::StarRocks:
    case K::Redshift:
    case K::Snowflake:
    case K::Trino:
    case K::PrestoSql:
    case K::Hive:
    case K::Kyuubi:
    case K::Impala:
    case K::SparkSql:
    case K::Dremio:
    case K::BigQuery:
    case K::Kylin:
    case K::SingleStore:
    case K::Ignite2:
    case K::Ignite3:
    case K::Salesforce:
    case K::Phoenix:
    case K::Athena:
    case K::Synapse:
    case K::FabricWarehouse:
    case K::Druid:
    case K::Pinot:
    case K::SapAse:
    case K::SapIq:
    case K::TimesTen:
    case K::Netezza:
    case K::CrateDb:
    case K::MonetDb:
    case K::Firebolt:
    case K::FlinkSql:
    case K::KsqlDb:
    case K::IcebergRest:
    case K::Nessie:
    case K::UnityCatalog:
        return C::Analytics;
    case K::OpenTenBase:
    case K::TiDB:
    case K::OceanBase:
    case K::OceanBaseOracle:
    case K::GoldenDb:
    case K::TdSql:
    case K::PolarDbMySql:
    case K::PolarDbPostgres:
    case K::GreatSql:
    case K::GBase8a:
    case K::GBase8s:
    case K::GBase8c:
    case K::IvorySql:
    case K::MogDb:
    case K::OpenGauss:
    case K::GaussDb:
    case K::KwDb:
    case K::Kingbase:
    case K::HighGo:
    case K::UxDb:
    case K::YashanDb:
    case K::Vastbase:
    case K::Dameng:
    case K::Inceptor:
    case K::ArgoDb:
    case K::Hologres:
    case K::SunDb:
    case K::Oscar:
    case K::XuguDb:
    case K::MaxCompute:
    case K::ByteHouse:
        return C::Domestic;
    case K::SQLite:
    case K::Rqlite:
    case K::Turso:
    case K::CloudflareD1:
    case K::DuckDb:
    case K::DataFiles:
    case K::Access:
    case K::H2:
    case K::H2Legacy:
    case K::RocksDb:
    case K::LevelDb:
    case K::BoltDb:
    case K::BadgerDb:
    case K::Lmdb:
        return C::Lightweight;
    case K::Redis:
    case K::Valkey:
    case K::AliyunTair:
    case K::Dragonfly:
    case K::Garnet:
    case K::Kvrocks:
    case K::Memcached:
    case K::DocumentDb:
    case K::MongoDb:
    case K::DynamoDb:
    case K::Elasticsearch:
    case K::Easysearch:
    case K::OpenSearch:
    case K::Solr:
    case K::Couchbase:
    case K::Firestore:
    case K::CosmosDb:
    case K::RavenDb:
    case K::CouchDb:
    case K::Meilisearch:
    case K::HBase:
    case K::ManticoreSearch:
    case K::ScyllaDb:
    case K::Cassandra:
    case K::SurrealDb:
    case K::ArangoDb:
    case K::Typesense:
    case K::FeishuBitable:
    case K::NotionDb:
    case K::Airtable:
    case K::GoogleSheets:
    case K::PocketBase:
    case K::Vespa:
        return C::Document;
    case K::Qdrant:
    case K::Milvus:
    case K::Weaviate:
    case K::ChromaDb:
    case K::Neo4j:
    case K::NebulaGraph:
    case K::Pinecone:
    case K::HugeGraph:
    case K::LanceDb:
    case K::FalkorDb:
    case K::Memgraph:
    case K::Dgraph:
        return C::Graph;
    case K::TimescaleDb:
    case K::QuestDb:
    case K::Tdengine:
    case K::CnosDb:
    case K::IoTDb:
    case K::InfluxDb:
    case K::InfluxDb3:
    case K::VictoriaMetrics:
    case K::Prometheus:
    case K::GrafanaLoki:
    case K::VictoriaLogs:
    case K::Jaeger:
    case K::GrafanaTempo:
    case K::TiKvPd:
    case K::DolphinDb:
    case K::GreptimeDb:
    case K::Alertmanager:
    case K::Grafana:
    case K::Sentry:
    case K::Pyroscope:
        return C::TimeSeries;
    case K::Pulsar:
    case K::Kafka:
    case K::RocketMq:
    case K::RabbitMq:
    case K::Mqtt:
    case K::Nats:
    case K::Artemis:
    case K::Sqs:
    case K::ServiceBus:
    case K::PubSub:
    case K::SchemaRegistry:
    case K::Emqx:
        return C::Messaging;
    case K::Etcd:
    case K::EtcdV2:
    case K::ZooKeeper:
    case K::Nacos:
    case K::Consul:
    case K::Apollo:
    case K::HashiCorpVault:
    case K::Keycloak:
        return C::Configuration;
    case K::CustomJdbc:
    case K::JdbcX:
    case K::CustomMySql:
    case K::CustomPostgres:
        return C::Custom;
    default:
        return C::Relational;
    }
}

} // namespace quesail::ui
