// Package drivers manages database driver catalogs, Java/JDBC bridge runtime checks,
// and persistent storage of managed or vendor-supplied JDBC JAR files.
package drivers

import (
	"bytes"
	"context"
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
	Notes         string `json:"notes,omitempty"`
}

type driverDef struct {
	key           string
	displayName   string
	displayNameEn string
	tier          string
	iface         string
	mavenRelPath  string
	mavenArtifact string
	notes         string
	optionalJdbc  bool
}

var driverDefs = []driverDef{
	// Built-in native & protocol drivers
	{key: "postgresql", displayName: "PostgreSQL", displayNameEn: "PostgreSQL", tier: "builtin_native", iface: "Native", notes: "内置 libpq 原生驱动，无需额外组件"},
	{key: "mysql", displayName: "MySQL", displayNameEn: "MySQL", tier: "builtin_native", iface: "Native", notes: "内置 MySQL / MariaDB 原生协议驱动"},
	{key: "mariadb", displayName: "MariaDB", displayNameEn: "MariaDB", tier: "builtin_native", iface: "Native", notes: "内置 MariaDB 原生驱动"},
	{key: "sqlite", displayName: "SQLite", displayNameEn: "SQLite", tier: "builtin_native", iface: "Native", notes: "内置 SQLite3 引擎"},
	{key: "oracle", displayName: "Oracle", displayNameEn: "Oracle", tier: "builtin_protocol", iface: "Protocol", mavenRelPath: "com/oracle/database/jdbc/ojdbc11/23.6.0.24.10/ojdbc11-23.6.0.24.10.jar", mavenArtifact: "com.oracle.database.jdbc:ojdbc11:23.6.0.24.10", notes: "内置 Oracle 协议栈；也可按需配置 ojdbc11 JDBC 驱动", optionalJdbc: true},
	{key: "sqlserver", displayName: "SQL Server", displayNameEn: "SQL Server", tier: "builtin_protocol", iface: "Protocol", mavenRelPath: "com/microsoft/sqlserver/mssql-jdbc/12.8.1.jre11/mssql-jdbc-12.8.1.jre11.jar", mavenArtifact: "com.microsoft.sqlserver:mssql-jdbc:12.8.1.jre11", notes: "内置 TDS 协议 / ODBC；也可下载或上传 mssql-jdbc 作为备选桥接", optionalJdbc: true},
	{key: "clickhouse", displayName: "ClickHouse", displayNameEn: "ClickHouse", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP / Native 协议驱动"},
	{key: "redis", displayName: "Redis", displayNameEn: "Redis", tier: "builtin_protocol", iface: "Protocol", notes: "内置 RESP 协议支持"},
	{key: "mongodb", displayName: "MongoDB", displayNameEn: "MongoDB", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MongoDB Worker / 协议驱动"},
	{key: "elasticsearch", displayName: "Elasticsearch", displayNameEn: "Elasticsearch", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP JSON REST 协议"},
	{key: "duckdb", displayName: "DuckDB", displayNameEn: "DuckDB", tier: "builtin_native", iface: "Native", notes: "内置分析型本地/文件引擎"},
	{key: "tidb", displayName: "TiDB", displayNameEn: "TiDB", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 兼容协议"},
	{key: "doris", displayName: "Apache Doris", displayNameEn: "Apache Doris", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 兼容协议"},
	{key: "starrocks", displayName: "StarRocks", displayNameEn: "StarRocks", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 兼容协议"},
	{key: "oceanbase", displayName: "OceanBase (MySQL)", displayNameEn: "OceanBase (MySQL)", tier: "builtin_protocol", iface: "Protocol", notes: "内置 MySQL 租户协议"},
	{key: "tdengine", displayName: "TDengine", displayNameEn: "TDengine", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP REST 协议"},
	{key: "influxdb", displayName: "InfluxDB", displayNameEn: "InfluxDB", tier: "builtin_protocol", iface: "Protocol", notes: "内置 InfluxDB HTTP API"},
	{key: "cassandra", displayName: "Apache Cassandra", displayNameEn: "Apache Cassandra", tier: "builtin_protocol", iface: "Protocol", notes: "内置 Cassandra Worker"},
	{key: "kafka", displayName: "Apache Kafka", displayNameEn: "Apache Kafka", tier: "builtin_protocol", iface: "Protocol", notes: "内置 Kafka 客户端"},
	{key: "zookeeper", displayName: "ZooKeeper", displayNameEn: "ZooKeeper", tier: "builtin_protocol", iface: "Protocol", notes: "内置 ZooKeeper 客户端"},
	{key: "rabbitmq", displayName: "RabbitMQ", displayNameEn: "RabbitMQ", tier: "builtin_protocol", iface: "Protocol", notes: "内置 Management HTTP / STOMP"},
	{key: "nats", displayName: "NATS", displayNameEn: "NATS", tier: "builtin_protocol", iface: "Protocol", notes: "内置 NATS JetStream 客户端"},
	{key: "etcd", displayName: "etcd", displayNameEn: "etcd", tier: "builtin_protocol", iface: "Protocol", notes: "内置 etcd HTTP/gRPC gateway"},
	{key: "nacos", displayName: "Nacos", displayNameEn: "Nacos", tier: "builtin_protocol", iface: "Protocol", notes: "内置 OpenAPI 客户端"},
	{key: "consul", displayName: "Consul", displayNameEn: "Consul", tier: "builtin_protocol", iface: "Protocol", notes: "内置 HTTP API 客户端"},

	// Vendor & Managed JDBC drivers
	{key: "dameng", displayName: "达梦 DM8", displayNameEn: "Dameng DM8", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传达梦官方 JDBC 驱动 JAR（如 DmJdbcDriver18.jar）"},
	{key: "kingbase", displayName: "人大金仓 KingbaseES", displayNameEn: "KingbaseES", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传金仓官方 JDBC 驱动 JAR（如 kingbase8-*.jar）"},
	{key: "gaussdb", displayName: "华为 GaussDB", displayNameEn: "Huawei GaussDB", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传华为 GaussDB 官方 JDBC 驱动 JAR"},
	{key: "yashandb", displayName: "崖山 YashanDB", displayNameEn: "YashanDB", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传崖山数据库官方 JDBC 驱动 JAR"},
	{key: "gbase8s", displayName: "南大通用 GBase 8s", displayNameEn: "GBase 8s", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 GBase 8s 官方 JDBC 驱动 JAR"},
	{key: "gbase8a", displayName: "南大通用 GBase 8a", displayNameEn: "GBase 8a", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 GBase 8a 官方 JDBC 驱动 JAR"},
	{key: "xugudb", displayName: "虚谷数据库 XuguDB", displayNameEn: "XuguDB", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传虚谷数据库官方 JDBC 驱动 JAR"},
	{key: "oscar", displayName: "神通 OSCAR", displayNameEn: "ShenTong OSCAR", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传神通数据库官方 JDBC 驱动 JAR"},
	{key: "opengauss", displayName: "openGauss", displayNameEn: "openGauss", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/opengauss/opengauss-jdbc/6.0.0/opengauss-jdbc-6.0.0.jar", mavenArtifact: "org.opengauss:opengauss-jdbc:6.0.0", notes: "支持 Maven 中央仓库在线下载或手动上传 JAR"},
	{key: "db2", displayName: "IBM Db2", displayNameEn: "IBM Db2", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/ibm/db2/jcc/11.5.9.0/jcc-11.5.9.0.jar", mavenArtifact: "com.ibm.db2:jcc:11.5.9.0", notes: "支持 Maven 中央仓库在线下载或手动上传 jcc-*.jar"},
	{key: "oceanbase-oracle", displayName: "OceanBase (Oracle 模式)", displayNameEn: "OceanBase (Oracle Mode)", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/oceanbase/oceanbase-client/2.4.12/oceanbase-client-2.4.12.jar", mavenArtifact: "com.oceanbase:oceanbase-client:2.4.12", notes: "支持在线下载 oceanbase-client 或手动上传 JAR"},
	{key: "h2", displayName: "H2 Database", displayNameEn: "H2 Database", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/h2database/h2/2.3.232/h2-2.3.232.jar", mavenArtifact: "com.h2database:h2:2.3.232", notes: "支持在线下载或手动上传 H2 JDBC JAR"},
	{key: "trino", displayName: "Trino", displayNameEn: "Trino", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "io/trino/trino-jdbc/468/trino-jdbc-468.jar", mavenArtifact: "io.trino:trino-jdbc:468", notes: "支持在线下载或手动上传 Trino JDBC JAR"},
	{key: "prestosql", displayName: "PrestoSQL", displayNameEn: "PrestoSQL", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/facebook/presto/presto-jdbc/0.290/presto-jdbc-0.290.jar", mavenArtifact: "com.facebook.presto:presto-jdbc:0.290", notes: "支持在线下载或手动上传 Presto JDBC JAR"},
	{key: "hive", displayName: "Apache Hive", displayNameEn: "Apache Hive", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传匹配集群版本的 Hive JDBC uber/standalone JAR"},
	{key: "neo4j", displayName: "Neo4j", displayNameEn: "Neo4j", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/neo4j/neo4j-jdbc-full-bundle/6.4.0/neo4j-jdbc-full-bundle-6.4.0.jar", mavenArtifact: "org.neo4j:neo4j-jdbc-full-bundle:6.4.0", notes: "支持在线下载 Neo4j JDBC 全量包"},
	{key: "snowflake", displayName: "Snowflake", displayNameEn: "Snowflake", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "net/snowflake/snowflake-jdbc/3.20.0/snowflake-jdbc-3.20.0.jar", mavenArtifact: "net.snowflake:snowflake-jdbc:3.20.0", notes: "支持在线下载 Snowflake JDBC JAR"},
	{key: "sap-hana", displayName: "SAP HANA", displayNameEn: "SAP HANA", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "com/sap/cloud/db/jdbc/ngdbc/2.23.13/ngdbc-2.23.13.jar", mavenArtifact: "com.sap.cloud.db.jdbc:ngdbc:2.23.13", notes: "支持在线下载 ngdbc 或手动上传"},
	{key: "firebird", displayName: "Firebird (JDBC)", displayNameEn: "Firebird (JDBC)", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/firebirdsql/jdbc/jaybird/5.0.6.java11/jaybird-5.0.6.java11.jar", mavenArtifact: "org.firebirdsql.jdbc:jaybird:5.0.6.java11", notes: "支持在线下载 Jaybird JDBC JAR"},
	{key: "derby", displayName: "Apache Derby", displayNameEn: "Apache Derby", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/apache/derby/derbyclient/10.17.1.0/derbyclient-10.17.1.0.jar", mavenArtifact: "org.apache.derby:derbyclient:10.17.1.0", notes: "支持在线下载 Derby Client JAR"},
	{key: "hsqldb", displayName: "HSQLDB / HyperSQL", displayNameEn: "HSQLDB", tier: "managed_jdbc", iface: "JDBC", mavenRelPath: "org/hsqldb/hsqldb/2.7.4/hsqldb-2.7.4.jar", mavenArtifact: "org.hsqldb:hsqldb:2.7.4", notes: "支持在线下载 HSQLDB JAR"},
	{key: "iris", displayName: "InterSystems IRIS", displayNameEn: "InterSystems IRIS", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 InterSystems IRIS 官方 JDBC JAR"},
	{key: "teradata", displayName: "Teradata", displayNameEn: "Teradata", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 Teradata 官方 terajdbc4 JAR"},
	{key: "informix", displayName: "IBM Informix", displayNameEn: "IBM Informix", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 Informix 官方 JDBC JAR"},
	{key: "databricks-sql", displayName: "Databricks SQL", displayNameEn: "Databricks SQL", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 Databricks JDBC 驱动 JAR"},
	{key: "redshift", displayName: "Amazon Redshift", displayNameEn: "Amazon Redshift", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 AWS Redshift JDBC 驱动 JAR"},
	{key: "access", displayName: "Microsoft Access", displayNameEn: "Microsoft Access", tier: "vendor_jdbc", iface: "JDBC", notes: "请上传 UCanAccess JDBC 驱动 JAR"},
}

var safeDriverKeyRe = regexp.MustCompile(`^[a-z0-9][a-z0-9_-]{0,63}$`)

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

func buildDriverItem(def driverDef, dir string, rt RuntimeInfo) DriverCatalogItem {
	item := DriverCatalogItem{
		DriverKey:     def.key,
		DisplayName:   def.displayName,
		DisplayNameEn: def.displayNameEn,
		Tier:          def.tier,
		Interface:     def.iface,
		Downloadable:  def.mavenRelPath != "",
		MavenArtifact: def.mavenArtifact,
		Notes:         def.notes,
	}
	if def.mavenRelPath != "" {
		item.MavenURL = defaultMavenBase + def.mavenRelPath
	}

	jarPath, jarName, jarSize, updatedMs := ResolveInstalledJar(dir, def.key)
	if jarPath != "" {
		item.Installed = true
		item.JarPath = jarPath
		item.JarName = jarName
		item.JarSizeBytes = jarSize
		item.UpdatedMs = updatedMs
	}

	if def.iface != "JDBC" {
		item.Status = "ready"
		return item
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
	copied, err := io.Copy(tmp, limited)
	if err != nil {
		cleanupTmp()
		return DriverCatalogItem{}, fmt.Errorf("保存驱动文件失败: %w", err)
	}
	totalWritten := int64(2) + copied
	if totalWritten > maxBytes {
		cleanupTmp()
		return DriverCatalogItem{}, fmt.Errorf("驱动 JAR 文件大小超过上限（%d MiB）", maxBytes/(1024*1024))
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

	rt := InspectRuntime(dir)
	return buildDriverItem(def, dir, rt), nil
}

// DownloadMavenJar downloads a managed JDBC driver JAR from Maven Central (or validated mirror) into driversDir.
func DownloadMavenJar(ctx context.Context, driversDir, driverKey, mirrorBaseURL string) (DriverCatalogItem, error) {
	def, err := validateJdbcKey(driverKey)
	if err != nil {
		return DriverCatalogItem{}, err
	}
	if def.mavenRelPath == "" {
		return DriverCatalogItem{}, fmt.Errorf("%s 为厂商闭源驱动，不支持从公开仓库下载，请手动上传官方 JAR", def.displayName)
	}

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

	fullURL := baseURL + def.mavenRelPath
	dlCtx, cancel := context.WithTimeout(ctx, 120*time.Second)
	defer cancel()

	req, err := http.NewRequestWithContext(dlCtx, http.MethodGet, fullURL, nil)
	if err != nil {
		return DriverCatalogItem{}, fmt.Errorf("构造下载请求失败: %w", err)
	}
	client := &http.Client{Timeout: 120 * time.Second}
	resp, err := client.Do(req)
	if err != nil {
		return DriverCatalogItem{}, fmt.Errorf("下载驱动失败: %w", err)
	}
	defer resp.Body.Close()

	if resp.StatusCode != http.StatusOK {
		return DriverCatalogItem{}, fmt.Errorf("Maven 仓库返回 HTTP %d", resp.StatusCode)
	}
	filename := filepath.Base(def.mavenRelPath)
	return InstallJarBytes(driversDir, def.key, filename, resp.Body, MaxJarBytes)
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
