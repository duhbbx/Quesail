// Package drivers manages database driver catalogs, Java/JDBC bridge runtime checks,
// and persistent storage of managed or vendor-supplied JDBC JAR files.
package drivers

import (
	"bytes"
	"context"
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"
)

const (
	MaxJarBytes        int64 = 256 * 1024 * 1024
	defaultMavenBase         = "https://repo1.maven.org/maven2/"
	bridgeJarFilename        = "quesail-jdbc-bridge.jar"
)

// RuntimeInfo reports the execution environment capabilities of the server/worker.
type RuntimeInfo struct {
	JavaAvailable       bool   `json:"javaAvailable"`
	JavaPath            string `json:"javaPath,omitempty"`
	JavaVersion         string `json:"javaVersion,omitempty"`
	JdbcBridgeAvailable bool   `json:"jdbcBridgeAvailable"`
	JdbcBridgePath      string `json:"jdbcBridgePath,omitempty"`
	DriversDir          string `json:"driversDir"`
	TotalBytes          int64  `json:"totalBytes"`
}

// DriverCatalogItem describes one supported database driver and its local readiness.
type DriverCatalogItem struct {
	DriverKey     string `json:"driverKey"`
	DisplayName   string `json:"displayName"`
	DisplayNameEn string `json:"displayNameEn"`
	Tier          string `json:"tier"`      // builtin_native | builtin_protocol | managed_jdbc | vendor_jdbc
	Interface     string `json:"interface"` // Native | Protocol | JDBC
	Status        string `json:"status"`    // ready | missing_jar | missing_runtime
	Installed     bool   `json:"installed"`
	JarName       string `json:"jarName,omitempty"`
	JarPath       string `json:"jarPath,omitempty"`
	JarSizeBytes  int64  `json:"jarSizeBytes,omitempty"`
	UpdatedMs     int64  `json:"updatedMs,omitempty"`
	Downloadable  bool   `json:"downloadable"`
	MavenArtifact string `json:"mavenArtifact,omitempty"`
	MavenURL      string `json:"mavenUrl,omitempty"`
	DriverVersion string `json:"driverVersion,omitempty"`
	Notes         string `json:"notes,omitempty"`
}

// AssetDriverInfo summarizes driver availability and version for an asset card/table row.
type AssetDriverInfo struct {
	DriverKey     string `json:"driverKey"`
	DisplayName   string `json:"displayName"`
	Interface     string `json:"interface"`     // Native | Protocol | JDBC | SSH
	HasDriver     bool   `json:"hasDriver"`
	Status        string `json:"status"`        // ready | missing_jar | missing_runtime | unsupported
	DriverVersion string `json:"driverVersion"`
	JarName       string `json:"jarName,omitempty"`
	Message       string `json:"message,omitempty"`
}

type driverDef struct {
	key           string
	displayName   string
	displayNameEn string
	tier          string
	iface         string
	workerBinary  string
	mavenRelPath  string
	directURL     string
	sha256Hex     string
	mavenArtifact string
	notes         string
	optionalJdbc  bool
}

var driverDefs = []driverDef{
	// Built-in native & protocol drivers
	{key: "postgresql", displayName: "PostgreSQL", displayNameEn: "PostgreSQL", tier: "builtin_native", iface: "Native", notes: "内置 libpq 原生驱动，无需额外组件"},
	{key: "vastbase", displayName: "海量 Vastbase", displayNameEn: "Vastbase", tier: "builtin_native", iface: "Native", notes: "内置 PG/openGauss 兼容原生协议驱动"},
	{key: "highgo", displayName: "瀚高 HighGo", displayNameEn: "HighGo DB", tier: "builtin_native", iface: "Native", notes: "内置 PG 兼容原生协议驱动"},
	{key: "mysql", displayName: "MySQL", displayNameEn: "MySQL", tier: "builtin_native", iface: "Native", notes: "内置 MySQL / MariaDB 原生协议驱动"},
	{key: "mariadb", displayName: "MariaDB", displayNameEn: "MariaDB", tier: "builtin_native", iface: "Native", notes: "内置 MariaDB 原生驱动"},
	{key: "sqlite", displayName: "SQLite", displayNameEn: "SQLite", tier: "builtin_native", iface: "Native", notes: "内置 SQLite3 引擎"},
	{key: "oracle", displayName: "Oracle", displayNameEn: "Oracle", tier: "builtin_protocol", iface: "Protocol", mavenRelPath: "com/oracle/database/jdbc/ojdbc11/23.26.4.0.0/ojdbc11-23.26.4.0.0.jar", sha256Hex: "df977e9291499cd4ceee7d577462c285987dd2ad0216637c0865eb98956a9e6e", mavenArtifact: "com.oracle.database.jdbc:ojdbc11:23.26.4.0.0", notes: "内置 Oracle 协议栈；也可按需配置 ojdbc11 JDBC 驱动", optionalJdbc: true},
	{key: "sqlserver", displayName: "SQL Server", displayNameEn: "SQL Server", tier: "builtin_protocol", iface: "Protocol", mavenRelPath: "com/microsoft/sqlserver/mssql-jdbc/13.6.3.jre11/mssql-jdbc-13.6.3.jre11.jar", sha256Hex: "68d62bf746aebd53379d85d98dcf52f71c1ea959341f3e649bd15eedd43964a6", mavenArtifact: "com.microsoft.sqlserver:mssql-jdbc:13.6.3.jre11", notes: "内置 TDS 协议 / ODBC；也可下载或上传 mssql-jdbc 作为备选桥接", optionalJdbc: true},
	{key: "clickhouse", displayName: "ClickHouse", displayNameEn: "ClickHouse", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP / Native 协议驱动"},
	{key: "redis", displayName: "Redis", displayNameEn: "Redis", tier: "builtin_protocol", iface: "Protocol", notes: "内置 RESP 协议支持"},
	{key: "mongodb", displayName: "MongoDB", displayNameEn: "MongoDB", tier: "worker_component", iface: "Worker", workerBinary: "quesail-mongo-worker", notes: "MongoDB / DocumentDB 独立驱动组件 (quesail-mongo-worker)"},
	{key: "elasticsearch", displayName: "Elasticsearch", displayNameEn: "Elasticsearch", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP JSON REST 协议"},
	{key: "duckdb", displayName: "DuckDB", displayNameEn: "DuckDB", tier: "worker_component", iface: "Worker", workerBinary: "quesail-duckdb-worker", notes: "DuckDB 独立驱动组件 (quesail-duckdb-worker)"},
	{key: "tidb", displayName: "TiDB", displayNameEn: "TiDB", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 兼容协议"},
	{key: "doris", displayName: "Apache Doris", displayNameEn: "Apache Doris", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 兼容协议"},
	{key: "starrocks", displayName: "StarRocks", displayNameEn: "StarRocks", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 兼容协议"},
	{key: "oceanbase", displayName: "OceanBase (MySQL)", displayNameEn: "OceanBase (MySQL)", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 租户协议"},
	{key: "tdengine", displayName: "TDengine", displayNameEn: "TDengine", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP REST 协议"},
	{key: "influxdb", displayName: "InfluxDB", displayNameEn: "InfluxDB", tier: "builtin_protocol", iface: "Protocol", notes: "内置 InfluxDB HTTP API"},
	{key: "cassandra", displayName: "Apache Cassandra", displayNameEn: "Apache Cassandra", tier: "worker_component", iface: "Worker", workerBinary: "quesail-cassandra-worker", notes: "Cassandra / ScyllaDB 独立驱动组件 (quesail-cassandra-worker)"},
	{key: "kafka", displayName: "Apache Kafka", displayNameEn: "Apache Kafka", tier: "worker_component", iface: "Worker", workerBinary: "quesail-kafka-worker", notes: "Apache Kafka 独立驱动组件 (quesail-kafka-worker)"},
	{key: "zookeeper", displayName: "ZooKeeper", displayNameEn: "ZooKeeper", tier: "worker_component", iface: "Worker", workerBinary: "quesail-zookeeper-worker", notes: "Apache ZooKeeper 独立驱动组件 (quesail-zookeeper-worker)"},
	{key: "nebula", displayName: "NebulaGraph", displayNameEn: "NebulaGraph", tier: "worker_component", iface: "Worker", workerBinary: "quesail-nebula-worker", notes: "NebulaGraph 独立驱动组件 (quesail-nebula-worker)"},
	{key: "rabbitmq", displayName: "RabbitMQ", displayNameEn: "RabbitMQ", tier: "builtin_protocol", iface: "Protocol", notes: "内置 Management HTTP / STOMP"},
	{key: "nats", displayName: "NATS", displayNameEn: "NATS", tier: "builtin_protocol", iface: "Protocol", notes: "内置 NATS JetStream 客户端"},
	{key: "etcd", displayName: "etcd", displayNameEn: "etcd", tier: "builtin_protocol", iface: "Protocol", notes: "内置 etcd HTTP/gRPC gateway"},
	{key: "nacos", displayName: "Nacos", displayNameEn: "Nacos", tier: "builtin_protocol", iface: "Protocol", notes: "内置 OpenAPI 客户端"},
	{key: "consul", displayName: "Consul", displayNameEn: "Consul", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP API 客户端"},

	// Managed & Vendor JDBC drivers (all 39 Maven/Cloudera-hosted drivers synced from core driver_packages.cpp)
	{key: "dameng", displayName: "达梦 DM8", displayNameEn: "Dameng DM8", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/dameng/DmJdbcDriver18/8.1.3.140/DmJdbcDriver18-8.1.3.140.jar", sha256Hex: "9af4ff4d6ed15948507f528a18ab9b7196b3600d9169ad7998c19869031a3c6f", mavenArtifact: "com.dameng:DmJdbcDriver18:8.1.3.140", notes: "支持 Maven 中央仓库在线下载或手动上传官方 DmJdbcDriver18.jar"},
	{key: "kingbase", displayName: "人大金仓 KingbaseES", displayNameEn: "KingbaseES", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "cn/com/kingbase/kingbase8/9.0.1/kingbase8-9.0.1.jar", sha256Hex: "662ad6f0646cc3fb9b552c9fff93e09bf9eb12e4a9f33f0dec18a624cb48104c", mavenArtifact: "cn.com.kingbase:kingbase8:9.0.1", notes: "支持在线下载或手动上传官方 kingbase8-*.jar"},
	{key: "gaussdb", displayName: "华为 GaussDB", displayNameEn: "Huawei GaussDB", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/huaweicloud/gaussdb/gaussdbjdbc/506.0.0.b058/gaussdbjdbc-506.0.0.b058.jar", sha256Hex: "f7cbac0cb554a408bbe683167f9b25e61fc2b21552098ac12e925a205e342765", mavenArtifact: "com.huaweicloud.gaussdb:gaussdbjdbc:506.0.0.b058", notes: "支持在线下载或手动上传华为 GaussDB JDBC JAR"},
	{key: "opengauss", displayName: "openGauss", displayNameEn: "openGauss", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/opengauss/opengauss-jdbc/7.0.0-og/opengauss-jdbc-7.0.0-og.jar", sha256Hex: "976a3eb98a9ca537a667be672d9bd8f6bc6415fcc6f4a782217a5bd7be30dc4f", mavenArtifact: "org.opengauss:opengauss-jdbc:7.0.0-og", notes: "支持 Maven 中央仓库在线下载或手动上传 JAR"},
	{key: "db2", displayName: "IBM Db2", displayNameEn: "IBM Db2", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/ibm/db2/jcc/12.1.3.0/jcc-12.1.3.0.jar", sha256Hex: "6380b30ba7ce3262c775720066dbd2a3abc14dd0212619068e589866894029c7", mavenArtifact: "com.ibm.db2:jcc:12.1.3.0", notes: "支持 Maven 中央仓库在线下载或手动上传 jcc-*.jar"},
	{key: "oceanbase-oracle", displayName: "OceanBase (Oracle 模式)", displayNameEn: "OceanBase (Oracle Mode)", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/oceanbase/oceanbase-client/2.4.19/oceanbase-client-2.4.19.jar", sha256Hex: "d7c1511600b3e82e4c0dc5d426ec43aa39be9501fc6550713cb1c1a964d2ba60", mavenArtifact: "com.oceanbase:oceanbase-client:2.4.19", notes: "支持在线下载 oceanbase-client 或手动上传 JAR"},
	{key: "yashandb", displayName: "崖山 YashanDB", displayNameEn: "YashanDB", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/yashandb/yashandb-jdbc/1.10.19/yashandb-jdbc-1.10.19.jar", sha256Hex: "8858d381801d82930b2f7ea378e50abcc4ee265fe5d35e073c8d08a379c301bc", mavenArtifact: "com.yashandb:yashandb-jdbc:1.10.19", notes: "支持在线下载或手动上传崖山数据库 JDBC JAR"},
	{key: "gbase8s", displayName: "南大通用 GBase 8s", displayNameEn: "GBase 8s", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/gbasedbt/jdbc/3.6.5.218_nobson/jdbc-3.6.5.218_nobson.jar", sha256Hex: "4d3b1dd24c454693d1a13d1dc0d5629b7ade62614ca5398eca3b1c29e890c904", mavenArtifact: "com.gbasedbt:jdbc:3.6.5.218_nobson", notes: "支持在线下载或手动上传 GBase 8s JDBC JAR"},
	{key: "gbase8a", displayName: "南大通用 GBase 8a", displayNameEn: "GBase 8a", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 GBase 8a 官方 JDBC 驱动 JAR"},
	{key: "xugudb", displayName: "虚谷数据库 XuguDB", displayNameEn: "XuguDB", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/xugudb/xugu-jdbc/12.3.9/xugu-jdbc-12.3.9.jar", sha256Hex: "eab7e0ad4ea8c462f76dee11f0c0513dbff04da40005ec582d626ffca7eb3ced", mavenArtifact: "com.xugudb:xugu-jdbc:12.3.9", notes: "支持在线下载或手动上传虚谷数据库 JDBC JAR"},
	{key: "oscar", displayName: "神通 OSCAR", displayNameEn: "ShenTong OSCAR", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传神通数据库官方 JDBC 驱动 JAR"},
	{key: "h2", displayName: "H2 Database", displayNameEn: "H2 Database", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/h2database/h2/2.3.232/h2-2.3.232.jar", sha256Hex: "8dae62d22db8982c3dcb3826edb9c727c5d302063a67eef7d63d82de401f07d3", mavenArtifact: "com.h2database:h2:2.3.232", notes: "支持在线下载或手动上传 H2 JDBC JAR"},
	{key: "h2-legacy", displayName: "H2 2.1 Legacy", displayNameEn: "H2 2.1 Legacy", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/h2database/h2/2.1.214/h2-2.1.214.jar", sha256Hex: "d623cdc0f61d218cf549a8d09f1c391ff91096116b22e2475475fce4fbe72bd0", mavenArtifact: "com.h2database:h2:2.1.214", notes: "支持在线下载 H2 2.1 兼容 JDBC JAR"},
	{key: "trino", displayName: "Trino", displayNameEn: "Trino", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "io/trino/trino-jdbc/484/trino-jdbc-484.jar", sha256Hex: "46476af2968e6f3234e8b22d7e29c26e6d7213ce88ab546a29c4c318c921cd34", mavenArtifact: "io.trino:trino-jdbc:484", notes: "支持在线下载或手动上传 Trino JDBC JAR"},
	{key: "prestosql", displayName: "PrestoSQL", displayNameEn: "PrestoSQL", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "io/prestosql/presto-jdbc/350/presto-jdbc-350.jar", sha256Hex: "664a23e517c120c1d5a9bb88b215612b117415b9f1649bc22c48298eaf3f979b", mavenArtifact: "io.prestosql:presto-jdbc:350", notes: "支持在线下载或手动上传 Presto JDBC JAR"},
	{key: "spanner", displayName: "Google Cloud Spanner", displayNameEn: "Cloud Spanner", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/google/cloud/google-cloud-spanner-jdbc/2.50.0/google-cloud-spanner-jdbc-2.50.0-single-jar-with-dependencies.jar", sha256Hex: "2ac13fcfac356f480c8b6b48131446693926c3c4fee20912f28b21654422a245", mavenArtifact: "com.google.cloud:google-cloud-spanner-jdbc:2.50.0", notes: "支持在线下载 Cloud Spanner 单文件 JDBC JAR"},
	{key: "hive", displayName: "Apache Hive", displayNameEn: "Apache Hive", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/hive/hive-jdbc/4.0.1/hive-jdbc-4.0.1-standalone.jar", sha256Hex: "5d74bb0130aae6a8a2fad9cf5ffa1608974a55f1013464334490f7e06311959e", mavenArtifact: "org.apache.hive:hive-jdbc:4.0.1", notes: "支持在线下载或手动上传 Hive standalone JDBC JAR"},
	{key: "ignite2", displayName: "Apache Ignite 2", displayNameEn: "Apache Ignite 2", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/ignite/ignite-core/2.17.0/ignite-core-2.17.0.jar", sha256Hex: "99eb9daa15208b6aaf39adb11403b5f6a6380ace134a5100b9be349bc81901da", mavenArtifact: "org.apache.ignite:ignite-core:2.17.0", notes: "支持在线下载 Ignite 2 JDBC JAR"},
	{key: "ignite3", displayName: "Apache Ignite 3", displayNameEn: "Apache Ignite 3", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/ignite/ignite-jdbc/3.1.0/ignite-jdbc-3.1.0-all.jar", sha256Hex: "7dc532e7aee33257c13595539e47f04ff776f431a28569d1658fe41cf97737df", mavenArtifact: "org.apache.ignite:ignite-jdbc:3.1.0", notes: "支持在线下载 Ignite 3 JDBC JAR"},
	{key: "iotdb", displayName: "Apache IoTDB", displayNameEn: "Apache IoTDB", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/iotdb/iotdb-jdbc/2.0.12/iotdb-jdbc-2.0.12-jar-with-dependencies.jar", sha256Hex: "0947e82028e48861d416e37ad1dafe9b049d3d6e9f01d91325e3c8fccb734c47", mavenArtifact: "org.apache.iotdb:iotdb-jdbc:2.0.12", notes: "支持在线下载 IoTDB JDBC 依赖全包"},
	{key: "neo4j", displayName: "Neo4j", displayNameEn: "Neo4j", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/neo4j/neo4j-jdbc-full-bundle/6.9.1/neo4j-jdbc-full-bundle-6.9.1.jar", sha256Hex: "ad2ea00288bd1ec40c65674cb8c44cf3e1e5c2975d997272149f10229be4c511", mavenArtifact: "org.neo4j:neo4j-jdbc-full-bundle:6.9.1", notes: "支持在线下载 Neo4j JDBC 全量包"},
	{key: "snowflake", displayName: "Snowflake", displayNameEn: "Snowflake", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "net/snowflake/snowflake-jdbc/4.4.2/snowflake-jdbc-4.4.2.jar", sha256Hex: "8dcc192a7d5452f29c49a21d2f4e347ec3591fb138345ce9a00f15cafb67d2f8", mavenArtifact: "net.snowflake:snowflake-jdbc:4.4.2", notes: "支持在线下载 Snowflake JDBC JAR"},
	{key: "sap-hana", displayName: "SAP HANA", displayNameEn: "SAP HANA", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/sap/cloud/db/jdbc/ngdbc/2.31.8/ngdbc-2.31.8.jar", sha256Hex: "22ef2b215829852f944069764e12071ce789117213ab2e4a73c98e1a9f3de419", mavenArtifact: "com.sap.cloud.db.jdbc:ngdbc:2.31.8", notes: "支持在线下载 ngdbc 或手动上传"},
	{key: "firebird", displayName: "Firebird (JDBC)", displayNameEn: "Firebird (JDBC)", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/firebirdsql/jdbc/jaybird/6.0.7/jaybird-6.0.7.jar", sha256Hex: "c0186747e4d56c6083095b722a6da2ae513735c9e6f53c17e48a42f4c4a12158", mavenArtifact: "org.firebirdsql.jdbc:jaybird:6.0.7", notes: "支持在线下载 Jaybird JDBC JAR"},
	{key: "derby", displayName: "Apache Derby", displayNameEn: "Apache Derby", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/derby/derbyclient/10.14.2.0/derbyclient-10.14.2.0.jar", sha256Hex: "2fdcd2a01cec01315c497e321940b7d39c1e8310d31922b3a0099ccefdd8bfbd", mavenArtifact: "org.apache.derby:derbyclient:10.14.2.0", notes: "支持在线下载 Derby Client JAR"},
	{key: "hsqldb", displayName: "HSQLDB / HyperSQL", displayNameEn: "HSQLDB", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/hsqldb/hsqldb/2.7.4/hsqldb-2.7.4.jar", sha256Hex: "5fab2bb4384ac06b762638c8fa2740c944b8d080e4796c0c6c2af8b90dd4e5ad", mavenArtifact: "org.hsqldb:hsqldb:2.7.4", notes: "支持在线下载 HSQLDB JAR"},
	{key: "iris", displayName: "InterSystems IRIS", displayNameEn: "InterSystems IRIS", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/intersystems/intersystems-jdbc/3.11.0/intersystems-jdbc-3.11.0.jar", sha256Hex: "08469804eadbfe62f8139b42cd81af814180300f006d5132dd1ab11c8f9d80ce", mavenArtifact: "com.intersystems:intersystems-jdbc:3.11.0", notes: "支持在线下载或手动上传 InterSystems IRIS JDBC JAR"},
	{key: "teradata", displayName: "Teradata", displayNameEn: "Teradata", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/teradata/jdbc/terajdbc/20.00.00.65/terajdbc-20.00.00.65.jar", sha256Hex: "6621b83b46497a47b41ac3acb4cff07703cffae176e87ddf6274b52ce1798bf2", mavenArtifact: "com.teradata.jdbc:terajdbc:20.00.00.65", notes: "支持在线下载或手动上传 Teradata terajdbc JAR"},
	{key: "vertica", displayName: "Vertica", displayNameEn: "Vertica", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/vertica/jdbc/vertica-jdbc/25.3.0-0/vertica-jdbc-25.3.0-0.jar", sha256Hex: "f43c4ed61a9639d95214e00c888fd21c4ea283d60ca2ce06c6855a774ff5e583", mavenArtifact: "com.vertica.jdbc:vertica-jdbc:25.3.0-0", notes: "支持在线下载或手动上传 Vertica JDBC JAR"},
	{key: "exasol", displayName: "Exasol", displayNameEn: "Exasol", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/exasol/exasol-jdbc/26.2.11/exasol-jdbc-26.2.11.jar", sha256Hex: "b56c690c01c190c79b4062452db69de250c28dd087477a619f79b2350c65e0af", mavenArtifact: "com.exasol:exasol-jdbc:26.2.11", notes: "支持在线下载或手动上传 Exasol JDBC JAR"},
	{key: "informix", displayName: "IBM Informix", displayNameEn: "IBM Informix", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/ibm/informix/jdbc/15.0.1.4/jdbc-15.0.1.4.jar", sha256Hex: "152fe3380e414261266d7bde6bacae348c94b6db0cf16f969d1094368449cec7", mavenArtifact: "com.ibm.informix:jdbc:15.0.1.4", notes: "支持在线下载或手动上传 Informix JDBC JAR"},
	{key: "databricks-sql", displayName: "Databricks SQL", displayNameEn: "Databricks SQL", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/databricks/databricks-jdbc/3.4.6/databricks-jdbc-3.4.6.jar", sha256Hex: "e9a4c0735804d7d5440232198659ddd7a177f898634d128d9cbdac694a9f8de7", mavenArtifact: "com.databricks:databricks-jdbc:3.4.6", notes: "支持在线下载或手动上传 Databricks JDBC JAR"},
	{key: "redshift", displayName: "Amazon Redshift", displayNameEn: "Amazon Redshift", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/amazon/redshift/redshift-jdbc42/2.3.0/redshift-jdbc42-2.3.0.jar", sha256Hex: "133009e292b583654c45e37bce15947d4e17a60a5804f730cb8abd22320b4295", mavenArtifact: "com.amazon.redshift:redshift-jdbc42:2.3.0", notes: "支持在线下载或手动上传 AWS Redshift JDBC JAR"},
	{key: "kyuubi", displayName: "Apache Kyuubi", displayNameEn: "Apache Kyuubi", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/kyuubi/kyuubi-hive-jdbc-shaded/1.13.0/kyuubi-hive-jdbc-shaded-1.13.0.jar", sha256Hex: "9a41fcb10709381e811b186802ea317f2b7e2f1ebf4ff2d4e26a7ca9b5239021", mavenArtifact: "org.apache.kyuubi:kyuubi-hive-jdbc-shaded:1.13.0", notes: "支持在线下载 Kyuubi Hive JDBC Shaded JAR"},
	{key: "dremio", displayName: "Dremio", displayNameEn: "Dremio", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/arrow/flight-sql-jdbc-driver/20.0.0/flight-sql-jdbc-driver-20.0.0.jar", sha256Hex: "dcab7a551324d02bda3ebf2e4e5e29ec62f40d12eb561b8991e144a6bcc7a2a9", mavenArtifact: "org.apache.arrow:flight-sql-jdbc-driver:20.0.0", notes: "支持在线下载 Arrow Flight SQL JDBC JAR"},
	{key: "phoenix", displayName: "Apache Phoenix", displayNameEn: "Apache Phoenix", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/phoenix/phoenix-queryserver-client/6.0.0/phoenix-queryserver-client-6.0.0.jar", sha256Hex: "94e634ded958525f1dee090999c77ab1d0e7e022ea2767b0c73416cc67c8ebcf", mavenArtifact: "org.apache.phoenix:phoenix-queryserver-client:6.0.0", notes: "支持在线下载 Phoenix QueryServer Client JAR"},
	{key: "kylin", displayName: "Apache Kylin", displayNameEn: "Apache Kylin", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/kylin/kylin-jdbc/5.0.5/kylin-jdbc-5.0.5.jar", sha256Hex: "e4ec598dac5a05b46c0f9f7032068bde6a55fec46a6ed3a35a21880ef14b3c87", mavenArtifact: "org.apache.kylin:kylin-jdbc:5.0.5", notes: "支持在线下载 Kylin JDBC JAR"},
	{key: "impala", displayName: "Apache Impala", displayNameEn: "Apache Impala", tier: "managed_jdbc", iface: "JDBC", directURL: "https://repository.cloudera.com/repository/cloudera-repos/Impala/ImpalaJDBC42/2.6.26.1031/ImpalaJDBC42-2.6.26.1031.jar", sha256Hex: "22d4f3a39d11e8a75ce335b76c44383c8c66c11bc0bfb0b87f5c3012382b790c", mavenArtifact: "Cloudera ImpalaJDBC42 2.6.26.1031", notes: "支持从 Cloudera 官方仓库在线下载或手动上传 JAR"},
	{key: "access", displayName: "Microsoft Access", displayNameEn: "Microsoft Access", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "io/github/spannm/ucanaccess/5.2.0/ucanaccess-5.2.0-uber.jar", sha256Hex: "3512cd32fa8b5cd96a37f2bedf1e240a79be26104422476b0f1b915a5dfc8b02", mavenArtifact: "io.github.spannm:ucanaccess:5.2.0", notes: "支持在线下载 UCanAccess Uber JDBC JAR"},
}

var (
	safeDriverKeyRe = regexp.MustCompile(`^[a-z0-9][a-z0-9_-]{0,63}$`)
	jarVersionRe    = regexp.MustCompile(`[-_](\d+(?:\.\d+)+(?:[-_.][a-zA-Z0-9]+)*)\.jar$`)

	runtimeCacheMu   sync.Mutex
	runtimeCacheDir  string
	runtimeCacheVal  RuntimeInfo
	runtimeCacheAt   time.Time
)

func invalidateRuntimeCache() {
	runtimeCacheMu.Lock()
	runtimeCacheAt = time.Time{}
	runtimeCacheMu.Unlock()
}

func getCachedRuntime(dir string) RuntimeInfo {
	runtimeCacheMu.Lock()
	if runtimeCacheDir == dir && !runtimeCacheAt.IsZero() && time.Since(runtimeCacheAt) < 30*time.Second {
		cached := runtimeCacheVal
		runtimeCacheMu.Unlock()
		return cached
	}
	runtimeCacheMu.Unlock()

	rt := InspectRuntime(dir)

	runtimeCacheMu.Lock()
	runtimeCacheDir = dir
	runtimeCacheVal = rt
	runtimeCacheAt = time.Now()
	runtimeCacheMu.Unlock()
	return rt
}

func extractVersionFromJarOrArtifact(jarName, mavenArtifact string) string {
	if jarName != "" {
		if m := jarVersionRe.FindStringSubmatch(jarName); len(m) == 2 && m[1] != "" {
			return m[1]
		}
	}
	if mavenArtifact != "" {
		if parts := strings.Split(mavenArtifact, ":"); len(parts) >= 3 && strings.TrimSpace(parts[2]) != "" {
			return strings.TrimSpace(parts[2])
		}
		fields := strings.Fields(mavenArtifact)
		if len(fields) > 0 {
			last := fields[len(fields)-1]
			if len(last) > 0 && last[0] >= '0' && last[0] <= '9' {
				return last
			}
		}
	}
	return ""
}

// NormalizeDriverKey canonicalizes common driver key aliases to match C++ databaseKindKey.
func NormalizeDriverKey(key string) string {
	k := strings.ToLower(strings.TrimSpace(key))
	switch k {
	case "pg", "postgres", "postgresql":
		return "postgresql"
	case "mssql", "sql_server":
		return "sqlserver"
	case "mongo":
		return "mongodb"
	case "dm", "dm8":
		return "dameng"
	case "kingbasees":
		return "kingbase"
	case "oceanbase_oracle":
		return "oceanbase-oracle"
	case "saphana", "sap_hana", "hana":
		return "sap-hana"
	case "databricks":
		return "databricks-sql"
	case "sqlite3":
		return "sqlite"
	case "nebulagraph", "nebula-graph":
		return "nebula"
	default:
		return k
	}
}

func findDriverDef(driverKey string) (driverDef, bool) {
	norm := NormalizeDriverKey(driverKey)
	for _, d := range driverDefs {
		if d.key == norm {
			return d, true
		}
	}
	return driverDef{}, false
}

// EffectiveDriversDir returns dir when non-empty, or falls back to QUESAIL_DRIVERS_DIR / "./data/drivers".
func EffectiveDriversDir(dir string) string {
	d := strings.TrimSpace(dir)
	if d == "" {
		d = strings.TrimSpace(os.Getenv("QUESAIL_DRIVERS_DIR"))
	}
	if d == "" {
		d = "./data/drivers"
	}
	return d
}

// InspectRuntime checks availability of Java 17+ runtime, quesail-jdbc-bridge.jar, and total driver storage usage.
func InspectRuntime(driversDir string) RuntimeInfo {
	dir := EffectiveDriversDir(driversDir)
	info := RuntimeInfo{DriversDir: dir}

	if javaPath, javaVer := findJavaExecutable(); javaPath != "" {
		info.JavaAvailable = true
		info.JavaPath = javaPath
		info.JavaVersion = javaVer
	}
	if bridgePath := findJdbcBridgeJar(); bridgePath != "" {
		info.JdbcBridgeAvailable = true
		info.JdbcBridgePath = bridgePath
	}
	info.TotalBytes = dirSizeBytes(dir)
	return info
}

func findJavaExecutable() (string, string) {
	var candidates []string
	if envJava := strings.TrimSpace(os.Getenv("QUESAIL_JAVA")); envJava != "" {
		candidates = append(candidates, envJava)
	}
	if javaHome := strings.TrimSpace(os.Getenv("JAVA_HOME")); javaHome != "" {
		candidates = append(candidates, filepath.Join(javaHome, "bin", "java"))
	}
	candidates = append(candidates, "/opt/java/openjdk/bin/java", "/usr/bin/java")
	if lp, err := exec.LookPath("java"); err == nil && lp != "" {
		candidates = append(candidates, lp)
	}

	seen := map[string]bool{}
	for _, cand := range candidates {
		if cand == "" || seen[cand] {
			continue
		}
		seen[cand] = true
		st, err := os.Stat(cand)
		if err != nil || st.IsDir() || (st.Mode()&0o111) == 0 {
			continue
		}
		ver := probeJavaVersion(cand)
		if ver != "" {
			return cand, ver
		}
	}
	return "", ""
}

func probeJavaVersion(javaPath string) string {
	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	out, err := exec.CommandContext(ctx, javaPath, "-version").CombinedOutput()
	if err != nil && len(out) == 0 {
		return ""
	}
	text := string(out)
	for _, line := range strings.Split(text, "\n") {
		line = strings.TrimSpace(line)
		if idx := strings.Index(line, `version "`); idx >= 0 {
			rest := line[idx+len(`version "`):]
			if end := strings.IndexByte(rest, '"'); end > 0 {
				return rest[:end]
			}
		}
	}
	return strings.TrimSpace(strings.Split(text, "\n")[0])
}

func findJdbcBridgeJar() string {
	var candidates []string
	if envBridge := strings.TrimSpace(os.Getenv("QUESAIL_JDBC_BRIDGE_JAR")); envBridge != "" {
		candidates = append(candidates, envBridge)
	}
	candidates = append(candidates, "/usr/local/lib/quesail/jdbc/"+bridgeJarFilename)
	if exePath, err := os.Executable(); err == nil {
		exeDir := filepath.Dir(exePath)
		candidates = append(candidates,
			filepath.Join(exeDir, "..", "lib", "quesail", "jdbc", bridgeJarFilename),
			filepath.Join(exeDir, "jdbc", bridgeJarFilename),
			filepath.Join(exeDir, "..", "Resources", "jdbc", bridgeJarFilename),
		)
	}
	for _, cand := range candidates {
		if cand == "" {
			continue
		}
		if st, err := os.Stat(cand); err == nil && !st.IsDir() && st.Size() > 0 {
			abs, err := filepath.Abs(cand)
			if err == nil {
				return abs
			}
			return cand
		}
	}
	return ""
}

func dirSizeBytes(root string) int64 {
	var total int64
	_ = filepath.Walk(root, func(_ string, info os.FileInfo, err error) error {
		if err != nil || info == nil || info.IsDir() {
			return nil
		}
		total += info.Size()
		return nil
	})
	return total
}

// ResolveInstalledJar looks up the first readable *.jar installed for driverKey under driversDir.
func ResolveInstalledJar(driversDir, driverKey string) (jarPath, jarName string, size int64, modMs int64) {
	dir := EffectiveDriversDir(driversDir)
	norm := NormalizeDriverKey(driverKey)
	if !safeDriverKeyRe.MatchString(norm) {
		return "", "", 0, 0
	}
	searchDirs := []string{
		filepath.Join(dir, "vendor-jdbc", norm),
		filepath.Join(dir, norm),
	}
	if norm == "postgresql" {
		searchDirs = append(searchDirs,
			filepath.Join(dir, "vendor-jdbc", "postgres"),
			filepath.Join(dir, "postgres"),
		)
	}
	for _, d := range searchDirs {
		entries, err := os.ReadDir(d)
		if err != nil {
			continue
		}
		for _, e := range entries {
			if e.IsDir() || !strings.HasSuffix(strings.ToLower(e.Name()), ".jar") {
				continue
			}
			p := filepath.Join(d, e.Name())
			info, err := os.Stat(p)
			if err != nil || info.IsDir() || info.Size() <= 0 {
				continue
			}
			abs, err := filepath.Abs(p)
			if err != nil {
				abs = p
			}
			return abs, e.Name(), info.Size(), info.ModTime().UnixMilli()
		}
	}
	return "", "", 0, 0
}

func findWorkerBinary(binaryName, driversDir string) (absPath string, size int64, modMs int64) {
	if binaryName == "" {
		return "", 0, 0
	}
	var candidates []string
	if exePath, err := os.Executable(); err == nil {
		candidates = append(candidates, filepath.Join(filepath.Dir(exePath), binaryName))
	}
	candidates = append(candidates,
		filepath.Join("/usr/local/bin", binaryName),
		filepath.Join(driversDir, "workers", binaryName),
	)
	if lp, err := exec.LookPath(binaryName); err == nil && lp != "" {
		candidates = append(candidates, lp)
	}
	seen := make(map[string]bool, len(candidates))
	for _, cand := range candidates {
		if cand == "" || seen[cand] {
			continue
		}
		seen[cand] = true
		st, err := os.Stat(cand)
		if err != nil || st.IsDir() || (st.Mode()&0o111) == 0 || st.Size() <= 0 {
			continue
		}
		abs, err := filepath.Abs(cand)
		if err != nil {
			abs = cand
		}
		return abs, st.Size(), st.ModTime().UnixMilli()
	}
	return "", 0, 0
}

func buildDriverItem(def driverDef, dir string, rt RuntimeInfo) DriverCatalogItem {
	item := DriverCatalogItem{
		DriverKey:     def.key,
		DisplayName:   def.displayName,
		DisplayNameEn: def.displayNameEn,
		Tier:          def.tier,
		Interface:     def.iface,
		Downloadable:  def.mavenRelPath != "" || def.directURL != "",
		MavenArtifact: def.mavenArtifact,
		Notes:         def.notes,
	}
	if def.directURL != "" {
		item.MavenURL = def.directURL
	} else if def.mavenRelPath != "" {
		item.MavenURL = defaultMavenBase + def.mavenRelPath
	}

	if def.workerBinary != "" {
		if binPath, binSize, updatedMs := findWorkerBinary(def.workerBinary, dir); binPath != "" {
			item.Installed = true
			item.Status = "ready"
			item.JarName = def.workerBinary
			item.JarPath = binPath
			item.JarSizeBytes = binSize
			item.UpdatedMs = updatedMs
			item.DriverVersion = "独立 Worker"
		} else {
			item.Installed = false
			item.Status = "missing_worker"
			item.DriverVersion = ""
			item.Notes = fmt.Sprintf("未检测到独立驱动组件 %s（需内置于 /usr/local/bin 或与 quesail-worker 同目录）", def.workerBinary)
		}
		return item
	}

	jarPath, jarName, jarSize, updatedMs := ResolveInstalledJar(dir, def.key)
	if jarPath != "" {
		item.Installed = true
		item.JarPath = jarPath
		item.JarName = jarName
		item.JarSizeBytes = jarSize
		item.UpdatedMs = updatedMs
	}

	jarVer := extractVersionFromJarOrArtifact(jarName, def.mavenArtifact)
	switch def.iface {
	case "Native":
		item.DriverVersion = "内置原生驱动"
		item.Status = "ready"
		return item
	case "Protocol":
		if item.Installed && jarVer != "" {
			item.DriverVersion = "内置协议 / JDBC " + jarVer
		} else {
			item.DriverVersion = "内置协议驱动"
		}
		item.Status = "ready"
		return item
	default:
		if item.Installed {
			if jarVer != "" {
				item.DriverVersion = jarVer
			} else {
				item.DriverVersion = jarName
			}
		} else {
			item.DriverVersion = ""
		}
	}

	if !rt.JavaAvailable || !rt.JdbcBridgeAvailable {
		item.Status = "missing_runtime"
		return item
	}
	if item.Installed {
		item.Status = "ready"
	} else {
		item.Status = "missing_jar"
	}
	return item
}

// InspectDriverForAsset returns driver readiness and version info for a single asset.
func InspectDriverForAsset(driversDir, assetKind, driverKey string) AssetDriverInfo {
	return BuildAssetDriverMap(driversDir)(assetKind, driverKey)
}

// BuildAssetDriverMap returns a fast lookup closure sharing a single cached runtime/catalog scan.
func BuildAssetDriverMap(driversDir string) func(assetKind, driverKey string) AssetDriverInfo {
	dir := EffectiveDriversDir(driversDir)
	rt := getCachedRuntime(dir)
	byKey := make(map[string]DriverCatalogItem, len(driverDefs))
	for _, def := range driverDefs {
		byKey[def.key] = buildDriverItem(def, dir, rt)
	}

	return func(assetKind, driverKey string) AssetDriverInfo {
		kind := strings.ToLower(strings.TrimSpace(assetKind))
		norm := NormalizeDriverKey(driverKey)
		if kind == "ssh" || norm == "ssh" {
			return AssetDriverInfo{
				DriverKey:     "ssh",
				DisplayName:   "SSH / SFTP",
				Interface:     "SSH",
				HasDriver:     true,
				Status:        "ready",
				DriverVersion: "内置 SSH2",
				Message:       "内置 SSH2 / SFTP 协议栈已就绪",
			}
		}
		if item, ok := byKey[norm]; ok {
			hasDriver := item.Status == "ready"
			msg := item.Notes
			ver := item.DriverVersion
			switch item.Status {
			case "ready":
				if item.Interface == "Worker" && item.JarName != "" {
					msg = fmt.Sprintf("独立驱动组件已就绪 (%s)", item.JarName)
				} else if item.JarName != "" {
					msg = fmt.Sprintf("驱动已就绪 (%s)", item.JarName)
				} else {
					msg = "内置驱动已就绪"
				}
			case "missing_worker":
				msg = item.Notes
				ver = "未安装"
			case "missing_runtime":
				if !rt.JavaAvailable {
					msg = "缺少 Java 17+ 运行时环境"
				} else {
					msg = "缺少 quesail-jdbc-bridge.jar 桥接组件"
				}
				if ver == "" {
					ver = "未就绪"
				}
			case "missing_jar":
				rec := extractVersionFromJarOrArtifact("", item.MavenArtifact)
				if rec != "" {
					msg = fmt.Sprintf("未安装 JDBC JAR（建议版本 %s）", rec)
				} else {
					msg = "未上传厂商 JDBC JAR"
				}
				ver = "未安装"
			}
			return AssetDriverInfo{
				DriverKey:     norm,
				DisplayName:   item.DisplayName,
				Interface:     item.Interface,
				HasDriver:     hasDriver,
				Status:        item.Status,
				DriverVersion: ver,
				JarName:       item.JarName,
				Message:       msg,
			}
		}
		return AssetDriverInfo{
			DriverKey:     norm,
			DisplayName:   driverKey,
			Interface:     "Unknown",
			HasDriver:     false,
			Status:        "unsupported",
			DriverVersion: "未知",
			Message:       "未在内置驱动目录中匹配该驱动类型",
		}
	}
}

// ListDrivers inspects the runtime and returns the full driver catalog with installation status.
func ListDrivers(driversDir string) (RuntimeInfo, []DriverCatalogItem) {
	dir := EffectiveDriversDir(driversDir)
	rt := InspectRuntime(dir)
	items := make([]DriverCatalogItem, 0, len(driverDefs))
	for _, def := range driverDefs {
		items = append(items, buildDriverItem(def, dir, rt))
	}
	return rt, items
}

func validateJdbcKey(driverKey string) (driverDef, error) {
	def, ok := findDriverDef(driverKey)
	if !ok {
		return driverDef{}, fmt.Errorf("未知驱动类型: %s", driverKey)
	}
	if def.iface != "JDBC" && !def.optionalJdbc {
		return driverDef{}, fmt.Errorf("驱动 %s (%s) 为内置原生/协议驱动，无需上传 JAR", def.displayName, def.key)
	}
	return def, nil
}

// InstallJarBytes validates and atomically stores an uploaded or downloaded JDBC JAR file.
func InstallJarBytes(driversDir, driverKey, origFileName string, r io.Reader, maxBytes int64) (DriverCatalogItem, error) {
	return installJarWithSHA(driversDir, driverKey, origFileName, "", r, maxBytes)
}

func installJarWithSHA(driversDir, driverKey, origFileName, expectedSHA256 string, r io.Reader, maxBytes int64) (DriverCatalogItem, error) {
	def, err := validateJdbcKey(driverKey)
	if err != nil {
		return DriverCatalogItem{}, err
	}
	if maxBytes <= 0 || maxBytes > MaxJarBytes {
		maxBytes = MaxJarBytes
	}

	base := filepath.Base(strings.ReplaceAll(strings.TrimSpace(origFileName), "\\", "/"))
	if base == "" || base == "." || base == ".." || strings.ContainsAny(base, `/\`) {
		return DriverCatalogItem{}, errors.New("驱动文件名无效")
	}
	if !strings.HasSuffix(strings.ToLower(base), ".jar") {
		return DriverCatalogItem{}, errors.New("请选择扩展名为 .jar 的驱动文件")
	}

	limited := io.LimitReader(r, maxBytes+1)
	header := make([]byte, 2)
	n, err := io.ReadFull(limited, header)
	if err != nil || n < 2 {
		return DriverCatalogItem{}, errors.New("无法读取 JAR 文件内容或文件为空")
	}
	if !bytes.Equal(header, []byte("PK")) {
		return DriverCatalogItem{}, errors.New("所选文件不是有效的 JAR/ZIP 压缩包")
	}

	dir := EffectiveDriversDir(driversDir)
	targetDir := filepath.Join(dir, "vendor-jdbc", def.key)
	if err := os.MkdirAll(targetDir, 0o755); err != nil {
		return DriverCatalogItem{}, fmt.Errorf("创建驱动目录失败: %w", err)
	}

	tmp, err := os.CreateTemp(targetDir, ".upload-*.jar.tmp")
	if err != nil {
		return DriverCatalogItem{}, fmt.Errorf("创建临时文件失败: %w", err)
	}
	tmpPath := tmp.Name()
	cleanupTmp := func() {
		_ = tmp.Close()
		_ = os.Remove(tmpPath)
	}

	if _, err := tmp.Write(header); err != nil {
		cleanupTmp()
		return DriverCatalogItem{}, fmt.Errorf("写入驱动文件失败: %w", err)
	}
	hasher := sha256.New()
	_, _ = hasher.Write(header)
	copied, err := io.Copy(tmp, io.TeeReader(limited, hasher))
	if err != nil {
		cleanupTmp()
		return DriverCatalogItem{}, fmt.Errorf("保存驱动文件失败: %w", err)
	}
	totalWritten := int64(2) + copied
	if totalWritten > maxBytes {
		cleanupTmp()
		return DriverCatalogItem{}, fmt.Errorf("驱动 JAR 文件大小超过上限（%d MiB）", maxBytes/(1024*1024))
	}
	if expectedSHA256 != "" {
		gotHex := hex.EncodeToString(hasher.Sum(nil))
		if !strings.EqualFold(gotHex, strings.TrimSpace(expectedSHA256)) {
			cleanupTmp()
			return DriverCatalogItem{}, fmt.Errorf("驱动 JAR SHA256 校验失败: 期望 %s，实际 %s", expectedSHA256, gotHex)
		}
	}
	if err := tmp.Chmod(0o644); err != nil {
		cleanupTmp()
		return DriverCatalogItem{}, fmt.Errorf("设置文件权限失败: %w", err)
	}
	if err := tmp.Close(); err != nil {
		_ = os.Remove(tmpPath)
		return DriverCatalogItem{}, fmt.Errorf("关闭临时文件失败: %w", err)
	}

	finalPath := filepath.Join(targetDir, base)
	if err := os.Rename(tmpPath, finalPath); err != nil {
		_ = os.Remove(tmpPath)
		return DriverCatalogItem{}, fmt.Errorf("落盘驱动文件失败: %w", err)
	}

	// Remove older JAR files in the same vendor-jdbc/<driver> directory.
	if entries, err := os.ReadDir(targetDir); err == nil {
		for _, e := range entries {
			if e.IsDir() || e.Name() == base || !strings.HasSuffix(strings.ToLower(e.Name()), ".jar") {
				continue
			}
			_ = os.Remove(filepath.Join(targetDir, e.Name()))
		}
	}

	invalidateRuntimeCache()
	rt := InspectRuntime(dir)
	return buildDriverItem(def, dir, rt), nil
}

// DownloadMavenJar downloads a managed JDBC driver JAR from Maven Central (or validated mirror) into driversDir.
func DownloadMavenJar(ctx context.Context, driversDir, driverKey, mirrorBaseURL string) (DriverCatalogItem, error) {
	def, err := validateJdbcKey(driverKey)
	if err != nil {
		return DriverCatalogItem{}, err
	}
	if def.mavenRelPath == "" && def.directURL == "" {
		return DriverCatalogItem{}, fmt.Errorf("%s 为厂商闭源驱动，不支持从公开仓库下载，请手动上传官方 JAR", def.displayName)
	}

	var fullURL string
	if def.directURL != "" {
		fullURL = def.directURL
	} else {
		baseURL := defaultMavenBase
		if m := strings.TrimSpace(mirrorBaseURL); m != "" {
			parsed, err := url.Parse(m)
			if err != nil || (parsed.Scheme != "http" && parsed.Scheme != "https") || parsed.Host == "" || parsed.User != nil {
				return DriverCatalogItem{}, errors.New("Maven 镜像地址必须为有效的 http/https URL，且不能包含账号凭据")
			}
			if !strings.HasSuffix(m, "/") {
				m += "/"
			}
			baseURL = m
		}
		fullURL = baseURL + def.mavenRelPath
	}

	dlCtx, cancel := context.WithTimeout(ctx, 180*time.Second)
	defer cancel()

	req, err := http.NewRequestWithContext(dlCtx, http.MethodGet, fullURL, nil)
	if err != nil {
		return DriverCatalogItem{}, fmt.Errorf("构造下载请求失败: %w", err)
	}
	client := &http.Client{Timeout: 180 * time.Second}
	resp, err := client.Do(req)
	if err != nil {
		return DriverCatalogItem{}, fmt.Errorf("下载驱动失败: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		return DriverCatalogItem{}, fmt.Errorf("驱动仓库返回 HTTP %d", resp.StatusCode)
	}
	filename := filepath.Base(fullURL)
	return installJarWithSHA(driversDir, def.key, filename, def.sha256Hex, resp.Body, MaxJarBytes)
}

// DeleteJar removes any uploaded/downloaded JARs for driverKey.
func DeleteJar(driversDir, driverKey string) (DriverCatalogItem, error) {
	def, err := validateJdbcKey(driverKey)
	if err != nil {
		return DriverCatalogItem{}, err
	}
	dir := EffectiveDriversDir(driversDir)
	for _, sub := range []string{filepath.Join(dir, "vendor-jdbc", def.key), filepath.Join(dir, def.key)} {
		entries, err := os.ReadDir(sub)
		if err != nil {
			continue
		}
		for _, e := range entries {
			if !e.IsDir() && strings.HasSuffix(strings.ToLower(e.Name()), ".jar") {
				_ = os.Remove(filepath.Join(sub, e.Name()))
			}
		}
	}
	invalidateRuntimeCache()
	rt := InspectRuntime(dir)
	return buildDriverItem(def, dir, rt), nil
}

// ApplyInstalledJarOption returns a copy of opts with jdbcDriverJar resolved from
// driversDir whenever unset or pointing to a path absent on the current host.
func ApplyInstalledJarOption(driversDir, driverKey string, opts map[string]string) map[string]string {
	var out map[string]string
	if len(opts) > 0 {
		out = make(map[string]string, len(opts)+1)
		for k, v := range opts {
			out[k] = v
		}
	}
	existing := ""
	if out != nil {
		existing = strings.TrimSpace(out["jdbcDriverJar"])
	}
	if existing != "" {
		if st, err := os.Stat(existing); err == nil && !st.IsDir() {
			return out
		}
	}
	jarPath, _, _, _ := ResolveInstalledJar(driversDir, driverKey)
	if jarPath != "" {
		if out == nil {
			out = make(map[string]string, 1)
		}
		out["jdbcDriverJar"] = jarPath
	}
	return out
}
