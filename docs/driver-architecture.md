# Quesail 驱动架构与全量连接驱动参考手册

本文档基于 Quesail 当前代码库整理，完整说明数据库与非数据库连接的总体驱动架构、跨进程隔离与运行时机制、六大驱动技术路线的优缺点对比，以及全部 148 种连接类型所采用的驱动、固定版本与优缺点。

> 相关源码与配置参考：
> - 类型与方言定义：`include/quesail/database_types.hpp`、`src/core/database_types.cpp`
> - 连接调度与 `Database` 接口：`include/quesail/database.hpp`、`src/core/database.cpp`
> - 托管包与 SHA-256 目录：`include/quesail/driver_packages.hpp`、`src/core/driver_packages.cpp`
> - JDBC 桥接：`src/drivers/jdbc_bridge.cpp`、`src/drivers/jdbc_products.cpp`、`src/drivers/jdbc/Bridge.java`、`cmake/QuesailJdbc.cmake`
> - 进程外 Worker 与隔离接口：`src/drivers/worker_transport.cpp`、`include/quesail/driver_isolation.hpp`、`src/core/driver_isolation.cpp`

---

## 一、总体驱动架构设计

### 1.1 核心架构约束

1. **GUI 线程零阻塞 I/O**：所有数据库连接、SQL/命令执行与网络探测均在后台工作线程完成。桌面端通过 `apps/desktop/database_job.hpp`（基于 `apps/desktop/background_job.hpp` 的 `createGuardedThread` + `QPointer` 生命周期守卫）调度，确保连接会话不跨越到主线程。
2. **有界内存缓存（`Collector`）**：原生与协议驱动统一通过 `Collector` 收集结果，限制单次结果集最多 `maxRows <= 100000` 行、单单元格最多 `maxCellBytes <= 1 MiB`（`1048576`），并在总字节数达到 `limits.maxBytes` 时停止拉取并标记 `truncated`；文本截断时使用 UTF-8 安全边界回退（`snapUtf8TruncateLength`）。
3. **凭据零明文持久化**：凭据通过 `resolveCredentials` 从系统密钥库或本地加密存储按需解析；`validateManualJdbc` 显式拒绝在 JDBC URL 中内嵌用户名、密码或令牌。
4. **会话并发租约与隧道装饰器**：
   - `SessionLease` / `LeasedDatabase` 按连接维度限制 `maxSessions`，防止多标签与元数据后台任务耗尽目标库连接数，并按逆序先关库再释放租约。
   - **HTTP 隧道**（`src/core/http_tunnel.cpp`）封装 `quesail-1` JSON 协议（单请求上限 `4 MiB`，单响应上限 `48 MiB`）。
   - **SSH 隧道**（`src/core/ssh_tunnel.cpp`）通过 `libssh2` 建立本地回环转发并将 `transportHost`/`transportPort` 改写为 `127.0.0.1:<port>`，再由 `TunnelDatabase` 管理隧道寿命；SQLite + SSH 走专用远端通道 `openSshSqliteWorker`。
5. **原生高风险驱动隔离接缝（`driver_isolation`）**：`src/core/driver_isolation.cpp` 将原生驱动按崩溃风险分为 `HighNativeLibrary`（Oracle OCI、SQL Server ODBC、DuckDB、ClickHouse C++、Firebird、IoTDB、Cassandra、Ignite3、Kafka、ZooKeeper、MongoDB、Redis 等）、`Moderate`（MySQL/PostgreSQL 系）和 `Low`。当前提供 `NativeDriverIsolationHost` 抽象接缝，默认宿主 `in-process` 在进程内执行，预留未来向进程外平滑迁移而不改动调用方。

### 1.2 连接调度链路图

```mermaid
flowchart TD
    UI["桌面端 / CLI / MCP 调用方"] --> Worker["后台工作线程 (runDatabaseJob / createGuardedThread)"]
    Worker --> Connect["connectDatabase / connectDebugDatabase"]
    Connect --> NonDB{"isNonDatabaseConnection?"}
    NonDB -- "SSH / 对象存储 / 串口 / TCP / Telnet / K8s / LDAP" --> Workspace["对应专用工作区驱动层 (非 Database 会话)"]
    NonDB -- "数据库 / 服务连接" --> Cred["resolveCredentials & validateConnectionOptions"]
    Cred --> Lease["SessionLease 并发会话租约限制"]
    Lease --> Tunnel{"开启传输隧道?"}
    Tunnel -- "HTTP 隧道" --> HttpTun["HttpDatabase (quesail-1 JSON)"]
    Tunnel -- "SQLite + SSH" --> SqliteSsh["SshSqliteDatabase (quesail-sqlite-worker)"]
    Tunnel -- "SSH 端口转发 / 直连" --> Dispatch["connectDirect (按 DatabaseKind + 可选模式分发)"]
    Dispatch --> Tier1["Tier 1: 内置原生 C/C++ (SQLite / libpq / libmysqlclient / hiredis / ODBC / ODPI-C / OB Connector-C)"]
    Dispatch --> Tier2["Tier 2: 内置零依赖协议 (HTTP REST / WebSocket / STOMP / MQTT / RocketMQ / NATS)"]
    Dispatch --> Tier3["Tier 3: 独立 Worker 进程 (NDJSON stdio: Go / C++ Workers)"]
    Dispatch --> Tier4["Tier 4/5: JDBC Bridge (共享 JVM Socket 或 隔离 JVM stdio + QDataStream 5.15 二进制帧)"]
    Tier1 & Tier2 & Tier3 & Tier4 --> Bounded["Collector 有界结果缓存与 UTF-8 安全截断"]
```

### 1.3 五层驱动分级模型（`DriverTier` & `DriverComponentKind`）

代码通过 `DriverTier`（`include/quesail/driver_packages.hpp`）与 `DriverComponentKind` 对每种连接进行能力与就绪度建模：

| `DriverTier` 枚举值 | 中文标签 | `DriverComponentKind` | 典型载体与安装路径 | 分发方式 |
| :--- | :--- | :--- | :--- | :--- |
| `BuiltinNative` | 内置原生 | `None` / `NativeSharedLibrary` | 静态或动态链接 C/C++ 库（SQLite、libpq、libmysqlclient、hiredis 等） | 随主程序安装 / 托管 Redis 动态库按需下载 |
| `BuiltinProtocol` | 内置协议 | `None` | 纯 C++/Qt 网络层直连（HTTP(S)、WebSocket、STOMP、TCP/TLS） | 零外部依赖，开箱即用 |
| `WorkerComponent` | 独立组件 | `WorkerExecutable` | Go / C++ 独立可执行程序（`quesail-*-worker`） | 内嵌 `Helpers` 或从 GitHub Releases 下载并校验 SHA-256 |
| `ManagedJdbc` | 托管 JDBC | `JdbcJar` | 固定版本与 SHA-256 的官方 Maven / 厂商 JAR + JRE 17+/25 | 客户端一键下载、OSS 离线包或内网镜像拉取 |
| `VendorJdbc` | 厂商 JDBC | `JdbcJar` | 厂商自行下载导入（`vendor-jdbc/<kind>/`）或连接高级设置指定路径 | 用户手动导入 `.jar`（上限 `256 MiB` + PKZip 魔数校验） |

---

## 二、核心跨进程桥接、运行时与动态加载机制

### 2.1 JDBC Bridge 架构（`jdbc_bridge` + `Bridge.java`）

- **通信协议**：采用自定义大端二进制帧协议（与 `QDataStream::Qt_5_15` 对齐），单帧上限 `64 MiB`，单结果集最大列数 `4096`。共定义 22 个 `Operation` 操作码，涵盖 `Open`/`Close`/`Query`/`Page`/`RoutineCall`/`AutoCommit`/`Commit`/`Rollback`/`SetSchema`/`Serializable`/`QueryWarnings`/`Tables`/`Metadata`（31 种 `JdbcMetadata`）、`DamengPlanText`、`IrisSource`、`Db2SchemaDdl`/`Db2DropSchema`/`Db2TableDdl`、`YashanDebug`、`MemoryInfo` 与 `TriggerGc`。
- **类加载与依赖隔离**：`Bridge.java` 按 `DriverKey(Path jar, String className)` 缓存独立 `URLClassLoader`（最多缓存 `64` 个驱动）。针对 Derby 网络客户端，自动装载同目录下的 `derby.jar`、`derbyshared.jar`、`derbytools.jar`；针对 InterSystems Caché，自动装载同目录伴随包 `cache-db-2.0.0.jar`；针对 H2 自动设置 `h2.bindAddress=127.0.0.1`。
- **共享 JVM vs 独立隔离进程（`isolatedProcess`）**：
  - **共享常驻 JVM**：通过 `127.0.0.1` 回环端口 + 随机会话令牌通信，内部维护 `workers`（8~64 线程）与 `cancellations`（2~64 线程）线程池，减少 JVM 冷启动开销。
  - **独立隔离进程**（stdio 管道独占 JVM）：当连接启用 `isolatedProcess = true`、配置自定义 JVM 参数、启用 HTTP/SOCKS5 代理、使用 Kerberos/GSSAPI 认证或启动调试会话时强制启用。已标记默认隔离的驱动包括：达梦 `Dameng`、Trino/Presto、Spanner、IRIS/Caché、Neo4j、Hive/Spark、Ignite 2、Access 以及全部 `isManualJdbc` 连接（含崖山、MogDB、GBase 8a/8s、Snowflake、Databricks 等）。
- **Java 运行时策略（`QuesailJdbc.cmake` + `driver_packages.cpp`）**：
  - 常规桌面端构建通过 `jlink` 裁剪 **OpenJDK 25**（打包 13 个必要模块：`java.sql.rowset`, `java.naming`, `java.management`, `jdk.management`, `java.desktop`, `java.compiler`, `jdk.compiler`, `java.security.jgss`, `java.rmi`, `jdk.net`, `jdk.crypto.ec`, `jdk.charsets`, `jdk.unsupported`）；Windows 7 兼容构建（`QUESAIL_WIN7`）使用 **OpenJDK 17**。
  - 运行时最低支持 Java 17+，支持「托管 JRE」、「系统 JDK（`JAVA_HOME` / `PATH` / macOS JVMs）」与「自定义路径」三种来源，默认 JVM 堆上限 `384 MiB`（可配 `16 ~ 1048576 MiB`），严格校验并禁止通过自定义参数覆盖 `-cp`/`-jar`/`-Xms`/`-Xmx`。

### 2.2 独立 Worker 进程架构（`WorkerProcessSession` & 专项工具）

- **通用 Worker 传输层**（`src/drivers/worker_transport.cpp`）：
  - 基于 `QProcess` 启动独立子进程，采用单行 Compact JSON（NDJSON）通过标准输入输出双向交互：请求上限 `8 MiB`，单条响应上限 `24 MiB`，stderr 尾部保留 `4096` 字节用于错误诊断。
  - 提供强类型单元格编解码（`integer` / `uinteger` / `real` 含 `NaN`/`+Inf`/`-Inf` / `bytes` Base64）、取消原子标记轮询（`40 ms` 间隔）与超时强杀（`process_.kill()`）。
- **编译期原生 vs 运行时独立组件双轨设计**：
  - MongoDB/DocumentDB、Cassandra/ScyllaDB、Kafka、ZooKeeper、DuckDB 支持通过 CMake 变量传入原生 C/C++ SDK 直连编译；默认通用桌面发行版不强制依赖这些重型 C/C++ 库，而是自动回退为 Go / C++ 独立 Worker（`apps/tools/*_worker`）。
- **专项辅助进程**：
  - `quesail-sqlite-worker`（`apps/tools/sqlite_worker.cpp`）：用于远端 SSH 主机上的 SQLite 文件访问与取消控制，要求 SQLite `>= 3.37`。
  - `quesail-servicebus-worker`（`apps/tools/servicebus_worker`）：Go 1.23 + Azure SDK AMQP 客户端，辅助 Azure Service Bus 的消息收发数据面。

### 2.3 动态加载与 ABI 冲突规避

- **托管 Redis 动态库（`QUESAIL_BUNDLE_HIREDIS`）**：使用官方 `hiredis v1.3.0` 编译独立共享库 `libquesail-hiredis.{dylib,so,dll}`，运行时通过 `QLibrary::resolve` 仅按需解析 RESP 解析器符号（`redisReaderCreate`/`Feed`/`GetReply`/`freeReplyObject`），网络层复用 Qt `QTcpSocket`/`QSslSocket` 实现统一代理、TLS 与取消控制。
- **OceanBase Connector/C 符号隔离**：OceanBase Connector/C 与 MySQL 官方 `libmysqlclient` 导出完全同名的 C 函数签名但底层结构体 ABI 不同，因此在 `src/drivers/oceanbase_oracle.cpp` 中通过独立 `QLibrary` 手动解析 39 个 `mysql_*` / `stmt_*` 符号，杜绝静态/动态链接时的符号串扰。
- **TDengine 动态可选驱动**：默认内置 Zero-dep HTTP REST 端口 `6041`，也支持在配置中指定本地 `taosws`/`libtaos` 切换原生 WebSocket SDK。

---

## 三、六大驱动技术路线横向优缺点对比

| 技术路线 | 延迟与吞吐 | 内存占用 | 安装包体积与依赖 | 崩溃隔离性 | 协议与生态覆盖 | 主要优缺点总结 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **1. 内置原生 C/C++ 库**（直连 `sqlite3`/`libpq`/`libmysqlclient`） | **极低延迟、最高吞吐** | **极低**（无额外进程） | **小~中**（直接链接系统或随包库） | **中~高风险**（驱动 Bug 或 C++ 异常可能影响主进程；通过 `driver_isolation` 分级监控） | 极佳（覆盖 SQLite、MySQL/PG 及其 30+ 衍生生态） | **优**：启动零开销、类型与取消原语原生。<br>**缺**：第三方闭源 C SDK（如 Oracle/Firebird）易出现 ABI 冲突与内存越界风险。 |
| **2. 内置原生动态加载（`QLibrary`）**（托管 `hiredis`、OB Connector/C） | **极低延迟** | **按需加载** | **极小**（运行时组件可拆包按需下载） | **进程内风险** | 高（兼顾轻量发行与原生协议解析） | **优**：规避同名符号 ABI 冲突，未连接时不占内存与分发体积。<br>**缺**：依赖目标平台共享库 ABI 与分发路径查找。 |
| **3. 内置零依赖协议（Pure Qt/C++）**（HTTP REST/MQTT/RocketMQ/NATS/WS/S3） | **低**（HTTP 请求略高、TCP 长连接极低） | **最低** | **最小**（零第三方驱动包与 JRE） | **最高**（全托管 C++ + Qt 网络栈，无未知 C 库指针越界） | 极广（云原生、时序、搜索、向量、MQ、对象存储共 40+） | **优**：跨平台免安装、无许可纠纷、Win7/ARM/Linux 通用。<br>**缺**：复杂二进制协议（如 RocketMQ/MQTT/NATS）需自行维护边界与心跳。 |
| **4. 独立 Worker 子进程**（Go / C++ + NDJSON stdio） | **较低**（毫秒级进程启动与 JSON 编解码） | **中**（单会话 20~60 MiB） | **中**（单个 Go 静态二进制 ~10–30 MiB，**零 JRE**） | **完全隔离**（驱动崩溃、OOM 或超时仅销毁子进程，主窗口零受影响） | 优（Go 官方 SDK 更新快、交叉编译极其友好：Mongo/CQL/Kafka/ZK/Nebula） | **优**：无需 JRE 即可隔离高风险/重依赖 SDK，超时可直接 `kill`。<br>**缺**：大结果集存在 JSON 序列化开销；需按 OS/CPU 架构分别打包二进制。 |
| **5. 托管 / 厂商 JDBC Bridge**（JVM + 二进制帧协议） | **中**（首次启动 JVM 约 0.5–1.5s，后续复用快） | **较高**（单 JVM 默认 `-Xmx384m`） | **大**（OpenJDK 25 `jlink` 运行时 + 10–120 MiB JAR） | **高**（共享 JVM 隔离或独占 `isolatedProcess` 隔离） | **最广**（直接利用成熟企业与国产信创数据库官方 Type 4 JDBC） | **优**：协议成熟度最高（事务、存储过程调试、Kerberos、专有类型最全）；免装原生客户端。<br>**缺**：JVM 启动与内存较重；部分闭源国产/商业驱动需合规离线自取。 |
| **6. 系统驱动 / 外部 CLI**（ODBC / OCI Instant Client / `kubectl` / `ldapsearch`） | **极低（ODBC/OCI） / 中（CLI）** | **低** | **主包零负担，环境依赖重** | **低（进程内 DLL）/ 高（CLI 子进程）** | 受限于用户本机环境配置 | **优**：支持企业合规标准组件（Windows 集成认证、Oracle Wallet、已有 kubeconfig）。<br>**缺**：需用户额外安装系统驱动或 CLI 工具（如 unixODBC、Instant Client、kubectl）。 |

---

## 四、全量 148 种连接类型驱动明细

以下列出 Quesail 全部 `148` 种非 `Unknown` 的 `DatabaseKind` 连接类型，按驱动实现机理分为 **10 大类**。

### 4.1 关系型 — 内置原生 SQLite / MySQL / PostgreSQL 家族（共 36 种）

#### A. SQLite（1 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 驱动分级 | 实际驱动 / 协议 | 固定 / 基线版本 | 双模 / 扩展机制 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **SQLite** (`SQLite`) | 本地文件 | `BuiltinNative` | 官方 C API `sqlite3`；开启 SSH 时通过 `quesail-sqlite-worker` 远端执行 | CI 固定 amalgamation `3.51.0` (`3510000`)；远端 Worker 要求 SQLite `>= 3.37` | 启用 `SQLITE_OMIT_LOAD_EXTENSION=1` 与 `SQLITE_THREADSAFE=1`；支持只读 `Authorizer` 与 `\\wsl$` 路径转换 | 零配置开箱即用；支持毫秒级取消（`sqlite3_progress_handler`）与极严格只读防注入授权 | 禁用动态扩展加载（安全考虑）；SSH 模式需远端主机存在可执行 `quesail-sqlite-worker` |

#### B. MySQL 线协议家族（共 17 种，均基于原生 `libmysqlclient` / 兼容 `libmariadb`）

共同机制：使用 `MySqlDatabase`（官方 `libmysqlclient` C API，Linux 部分发行版自动适配 `libmariadb`），支持 `OpenSSL` TLS（含 SNI 与会话复用探测）、非阻塞结果探测、客户端注册插件认证及统一字符集初始化（`SET NAMES`）。

| 连接类型 (`DatabaseKind`) | 默认端口 | 驱动分级 | 底层协议与适配说明 | 支持版本枚举（UI/编译器） | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **MySQL** (`MySQL`) | 3306 | `BuiltinNative` | 官方 `libmysqlclient` 原生协议 | MySQL 5.7 / 8.0 / 8.4 / 9.x | 原生最高吞吐、事务状态精确感知、无外部依赖 | C 库直连同一进程；旧版服务端认证插件需客户端支持 |
| **MariaDB** (`MariaDB`) | 3306 | `BuiltinNative` | `libmysqlclient` 原生协议 + MariaDB 系统表/Oracle 模式/序列/RETURNING 方言适配 | MariaDB 10.6 / 10.11 / 11.4 / 11.8 / 12.x / 13.x | 原生高速直连；兼容序列与系统版本表元数据 | MariaDB 部分特有一致性/系统表与 MySQL 8.x 存在差异，需通过方言隔离处理 |
| **OceanBase（MySQL 模式）** (`OceanBase`) | 2881 | `BuiltinNative` | 官方 `libmysqlclient`（OceanBase 文档认可） | OceanBase 3.x / 4.x / 5.x | 免装 OceanBase 专有驱动即可高速直连 | 仅适用于 MySQL 租户模式；Oracle 租户需选 `OceanBaseOracle` |
| **TiDB** (`TiDB`) | 4000 | `BuiltinNative` | `libmysqlclient` 原生协议 + 放置策略/资源组元数据识别 | TiDB 6.x / 7.x / 8.x / 9.x | 免额外驱动；精准适配 TiDB 序列、放置规则等分布式特性 | TiDB 标准版不支持触发器、存储过程、事件与表空间 |
| **PolarDB MySQL** (`PolarDbMySql`) | 3306 | `BuiltinNative` | `libmysqlclient` 原生协议（兼容 8.0/5.7 内核） | PolarDB MySQL 5.7 / 8.0 | 原生兼容，支持集群节点识别 | 依赖标准 MySQL 线协议暴露范围 |
| **PolarDB-X / DRDS** (`PolarDbX`) | 8527 | `BuiltinNative` | `libmysqlclient` + `nativeWireProfiles` 分布式分片配置 | 随 MySQL 协议基线 | 零额外驱动直连 CN 节点 | 需注意部分分布式 DDL/分片语法提示依赖 SQL 编译器扩展 |
| **PolarDB-X 标准版** (`PolarDbXStandard`) | 3306 | `BuiltinNative` | `libmysqlclient`（X-Paxos 三节点标准版） | 随 MySQL 8.0 基线 | 与原生 MySQL 8.0 体验几乎一致 | 同标准 MySQL C API 边界 |
| **GreatSQL** (`GreatSql`) | 3306 | `BuiltinNative` | `libmysqlclient`（MGR、物化视图与序列适配） | 随 MySQL 8.0 基线 | 支持 GreatSQL 特有的序列与物化视图目录 | 依赖服务端保持 MySQL 8.0 协议兼容 |
| **Dolt** (`Dolt`) | 3306 | `BuiltinNative` | `libmysqlclient`（Git 化版本控制分支/提交适配） | 随 MySQL 协议基线 | 零额外依赖即可执行 Dolt 系统表与分支查询 | 特定分支切换需借助 SQL 会话命令 |
| **SingleStore** (`SingleStore`) | 3306 | `BuiltinNative` | `libmysqlclient` 原生协议 | 随 MySQL 协议基线 | 高并发列存/行存统一查询直连 | 高级分布式控制依赖专用系统视图 |
| **金篆 GoldenDB** (`GoldenDb`) | 3306 | `BuiltinNative` | `libmysqlclient` 原生协议 | 随 MySQL 协议基线 | 国产金融分布式库免装 JDBC 即可直连 | 分片与事务路由依赖 CN/Proxy 兼容性 |
| **腾讯云 TDSQL MySQL** (`TdSql`) | 3306 | `BuiltinNative` | `libmysqlclient` 原生协议 | 随 MySQL 协议基线 | 高性能直连腾讯云分布式实例 | 分布式网关透传限制由服务端决定 |
| **Apache Doris** (`Doris`) | 9030 | `BuiltinNative` | `libmysqlclient` + Doris 扩展目录支持（OLAP） | Doris 2.x / 3.x / 4.x | 复用高效 C API 连接 FE 查询节点；支持丰富 OLAP 物化视图等对象 | 大规模 Stream Load 等非 SQL 导入需走 HTTP API |
| **StarRocks** (`StarRocks`) | 9030 | `BuiltinNative` | `libmysqlclient` + StarRocks 扩展目录支持（OLAP） | StarRocks 3.x / 4.x | 连接稳定快速，完整适配异步物化视图与目录 | 同 Doris，高吞吐导入依赖 HTTP/Broker 路径 |
| **SelectDB** (`SelectDb`) | 9030 | `BuiltinNative` | `libmysqlclient`（复用 Doris OLAP 方言与目录） | 随 Doris 协议基线 | 免额外配置快速接入云端 SelectDB 仓库 | 同 Doris |
| **Manticore Search** (`ManticoreSearch`) | 9306 | `BuiltinNative` | `libmysqlclient`（MySQL 协议搜索引擎端点） | 随 MySQL 协议基线 | 直接用 SQL 体验管理全文索引与 `SHOW TABLES` | 仅支持 Manticore SphinxQL 子集能力 |
| **自定义 MySQL** (`CustomMySql`) | 3306 | `BuiltinNative` | `libmysqlclient` 通用兼容通道 | 自定义 | 可覆盖任意自研或第三方 MySQL 协议兼容分支 | 特有系统表需手工查询 |

#### C. PostgreSQL 线协议家族（共 18 种，均基于官方 `libpq`）

共同机制：使用 `PostgresDatabase`（官方 `libpq` C API），支持 `PGconn`/`PGresult` 类型 OID 解析、异步可中断取消（`PQgetCancel`/`PQcancel`）、Kerberos/GSSAPI、SCRAM-SHA-256、TLS 证书与 SNI 地址解析缓存，以及连接编码自动规范化。

| 连接类型 (`DatabaseKind`) | 默认端口 | 驱动分级 | 底层协议与适配说明 | 支持版本枚举（UI/编译器） | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **PostgreSQL** (`PostgreSQL`) | 5432 | `BuiltinNative` | 官方 `libpq` C API | PG 12 ~ PG 19 | 类型丰富度高（OID 精确映射数组/JSONB/UUID）、支持可中断取消、GSSAPI 与标准事务状态 | 扩展自定义复合类型未内建名时回退显示 `OID <id>` |
| **PolarDB PostgreSQL** (`PolarDbPostgres`) | 5432 | `BuiltinNative` | 官方 `libpq` + Oracle 兼容包/对象目录识别 | PolarPG 11 / 14 / 15 / 16 / 17 | 免装专有驱动，兼容 Oracle 包语法识别 | 部分专有扩展视图受服务端账号权限约束 |
| **CockroachDB** (`CockroachDb`) | 26257 | `BuiltinNative` | 官方 `libpq` + 分布式 PG 扩展目录 | Cockroach 24.x / 25.x / 26.x | 零依赖接入分布式 SQL、兼容事务与 PG wire | `pg_catalog` 存在分布式差异，需专用目录适配器兼容 |
| **YugabyteDB YSQL** (`YugabyteDb`) | 5433 | `BuiltinNative` | 官方 `libpq` + 分布式 PG 扩展目录 | Yugabyte 2.x / 2024+ | 原生连接 YSQL 层，体验贴近原生 PG | YCQL（Cassandra 接口）需另选 CQL 驱动，此处仅覆盖 YSQL |
| **TimescaleDB** (`TimescaleDb`) | 5432 | `BuiltinNative` | 官方 `libpq`（`usesUpstreamPostgres` + 超表/连续聚合设计） | 随 PG 基线 | 原生直连并支持超表/连续聚合作业管理 | 需服务端已安装 `timescaledb` 扩展 |
| **IvorySQL** (`IvorySql`) | 1521 | `BuiltinNative` | 官方 `libpq`（支持 PG/Oracle 双模式内核） | 随 PG 基线 | 原生直连无需 JDBC；默认端口匹配 Oracle 兼容模式 | Oracle 模式下的部分专有语法依赖服务端版本 |
| **瀚高 HighGo** (`HighGo`) | 5866 | `BuiltinNative` | 官方 `libpq`（Oracle 兼容扩展与系统模式过滤） | 随 PG 基线 | 免驱动直连国产瀚高安全版/企业版 | 个别定制版认证协议或加密端口需验证服务端是否开启标准 libpq 兼容 |
| **海量 Vastbase** (`Vastbase`) | 5432 | `BuiltinNative` | 官方 `libpq` + `usesGaussWireCatalog` 高斯线协议目录适配 | 随 PG 基线 | 基于 openGauss 内核但可直接用 `libpq` 连接并识别 PG_PROC/目录 | 若服务端仅开启 SHA256 定制认证而不兼容 libpq，需放行标准握手 |
| **南大通用 GBase 8c** (`GBase8c`) | 5432 | `BuiltinNative` | 官方 `libpq` + `usesGaussWireCatalog` 多模分布式目录 | 随 PG 基线 | 零 JRE 接入多模分布式库 | 同 Vastbase，依赖服务端保持 libpq 握手兼容 |
| **云和恩墨 MogDB** (`MogDb`) | 5432 | —（归属 JDBC 组见 4.3） | 注：在 `nativeWireProfiles` 与 `manualJdbcProfiles` 中存在双路径映射，默认进入 `usesJdbcDriver` 时走 `opengauss-jdbc` | — | — | 见 4.3 MogDB 条目 |
| **OpenTenBase** (`OpenTenBase`) | 11000 | `BuiltinNative` | 官方 `libpq` + `usesPostgresCoordinator` 协调节点目录 | 随 PG 基线 | 直接连接 CN 协调节点，支持分布式分片元数据 | 仅连接 CN，不可绕过 CN 直连 DN 做全库设计 |
| **Apache Cloudberry** (`Cloudberry`) | 5432 | `BuiltinNative` | 官方 `libpq` + `usesPostgresCoordinator` MPP 目录 | 随 PG/Greenplum 基线 | 高效执行 MPP 大查询并获取分布式分布键 | 同 GP 系特性，并发事务粒度受协调器限制 |
| **阿里云 Hologres** (`Hologres`) | 80 | `BuiltinNative` | 官方 `libpq`（阿里云兼容端点） | 随 PG 基线 | 免额外组件直接对 Hologres 实时数仓做交互分析 | 端口常为 80，需配合阿里云账号凭证与实例白名单 |
| **DoltgreSQL** (`Doltgres`) | 5432 | `BuiltinNative` | 官方 `libpq` + 版本控制分支适配 | 随 PG 基线 | 零配置接入 Dolt 的 PG 版本化实验分支库 | 生态尚在演进，部分高级 PG 目录暂不完整 |
| **QuestDB** (`QuestDb`) | 8812 | `BuiltinNative` | 官方 `libpq`（PGWire 接口）+ QuestDB 时序表适配 | 随 PG 基线 | 直接利用 libpq 写入与分析时序数据 | QuestDB PGWire 仅支持其 SQL 子集，部分 DDL/事务语义受限 |
| **KWDB** (`KwDb`) | 26257 | `BuiltinNative` | 官方 `libpq` + 时序与关系多模目录 | 随 PG 基线 | 浪潮 KaiwuDB 免安装额外驱动即可连接 | 时序库特殊函数与部分系统表仍在持续补齐 |
| **RisingWave** (`RisingWave`) | 4566 | `BuiltinNative` | 官方 `libpq`（流数据库物化视图/Source/Sink 支持） | 随 PG 基线 | 零 JRE 查看流计算拓扑、Source/Sink 与物化视图 | 流式引擎不支持传统 OLTP 行级并发更新事务 |
| **Materialize** (`Materialize`) | 6875 | `BuiltinNative` | 官方 `libpq`（流式增量物化视图支持） | 随 PG 基线 | 兼容 PG 工具链且支持只读模式约束 | 同上，不支持传统 OLTP 修改型 DDL/表设计 |
| **自定义 PostgreSQL** (`CustomPostgres`) | 5432 | `BuiltinNative` | 官方 `libpq` 通用兼容通道 | 自定义 | 支持任何自定义或冷门 PG 分支 | 特有系统扩展对象需手动查询 |

> **小计**：SQLite (1) + MySQL 家族 (17) + PostgreSQL 家族 (18, 含标注双栖说明的 MogDB 另计入 4.3 实际运行路径) -> 若扣除上面列表中仅为对照说明的 MogDB，此处 18 个分别为：`PostgreSQL, PolarDbPostgres, CockroachDb, YugabyteDb, TimescaleDb, IvorySql, HighGo, Vastbase, GBase8c, OpenTenBase, Cloudberry, Hologres, Doltgres, QuestDb, KwDb, RisingWave, Materialize, CustomPostgres` 共 **18 种**（与 1 + 17 相加严格等于 **36 种**）。

---

### 4.2 双模式驱动：可选原生 C/C++/ODBC + 托管 JDBC 切换（共 6 种）

这类连接在无原生 SDK/系统驱动或桌面通用构建下可**一键切换/自动回退**至托管 JDBC，兼顾开箱即用与极限原生能力。

| 连接类型 (`DatabaseKind`) | 默认端口 | 优先 / 可选原生驱动 | 托管 JDBC 驱动 & 固定版本 | 驱动类名 / 许可 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Oracle** (`Oracle`) | 1521 | **ODPI-C 6.0.0**（源码 commit `c0bb1328...`，运行时动态加载用户本机 Oracle Instant Client OCI） | **ojdbc11** `23.26.4.0.0` (`ojdbc11-23.26.4.0.0.jar`) | `oracle.jdbc.OracleDriver`（Oracle Free Use Terms；默认支持 Thin 免客户端模式） | JDBC Thin 模式免装数百 MB 的 Instant Client，支持 Wallet 与 Proxy；OCI 模式延迟更低 | Oracle `setReadOnly` 事务在会后切事务不自动延续，需依赖数据库只读账号；`ojdbc11` 属专有许可，开源发行包不附带需一键或离线下载 |
| **SQL Server** (`SQLServer`) | 1433 | **Microsoft ODBC Driver 18 / 17**（通过 `unixODBC` / Windows ODBC 连接，`sqlserver.cpp`） | **mssql-jdbc** `13.6.3.jre11` (`mssql-jdbc-13.6.3.jre11.jar`) | `com.microsoft.sqlserver.jdbc.SQLServerDriver`（**MIT 开源协议**） | ODBC/JDBC 智能检测互补；支持 SQL 密码、Windows 集成认证及 Azure Entra Password/Interactive/Default | macOS/Linux 若未装微软 ODBC 驱动则自动切到免客户端 JDBC；ODBC 模式目前要求用服务端只读账号保证只读 |
| **OceanBase（Oracle 模式）** (`OceanBaseOracle`) | 2881 | **OceanBase Connector/C**（通过 `QLibrary` 显式符号解析隔离，构建期由 `QUESAIL_OCEANBASE_CLIENT_ROOT` 引入） | **oceanbase-client** `2.4.19` (`oceanbase-client-2.4.19.jar`) | `com.oceanbase.jdbc.Driver`（Maven 官方包） | 有 Connector/C 时支持原生 `OB_RAW`/`ORA_BLOB` 高效读取；无原生库自动无缝降级 JDBC | 原生库与 `libmysqlclient` 符号同名但 ABI 不兼容，必须依赖 `QLibrary` 严格隔离加载 |
| **Firebird** (`Firebird`) | 3050 | **Firebird 5 `fbclient`**（构建期传入 `QUESAIL_FIREBIRD_ROOT`） | **Jaybird** `6.0.7` (`jaybird-6.0.7.jar`) | `org.firebirdsql.jdbc.FBDriver`（Maven 官方包） | 通用构建通过 Jaybird JDBC 无需系统装 Firebird 客户端即可连 3.x–5.x；原生构建可用 `fbclient` | macOS 原生需特殊重打包 `libSrp.dylib` 插件；默认发行走 JDBC 需 JRE 17+ |
| **Apache Ignite 3** (`Ignite3`) | 10800 | **Ignite 3 C++ SDK**（构建期传入 `QUESAIL_IGNITE3_ROOT`） | **ignite-jdbc** `3.1.0` (`ignite-jdbc-3.1.0-all.jar`) | `org.apache.ignite.jdbc.IgniteJdbcDriver` | 托管 JDBC 3.1.0-all 为单一 fat-jar，适配 Ignite 3 分布式表/模式查询 | 原生 C++ 客户端编译门槛高，桌面标准发行走 JDBC |
| **Apache IoTDB** (`IoTDb`) | 6667 | **IoTDB C++ Session SDK**（构建期传入 `QUESAIL_IOTDB_ROOT`） | **iotdb-jdbc** `2.0.12` (`iotdb-jdbc-2.0.12-jar-with-dependencies.jar`) | `org.apache.iotdb.jdbc.IoTDBDriver` | 支持树模型（Tree）与表模型（Table `sql_dialect=table`）双切换与 SSL | 依赖包体积接近 `48 MiB` 上限；标准桌面版默认走 JDBC |

---

### 4.3 托管 JDBC 驱动（`ManagedJdbc`，Maven / 官方源 SHA-256 锁定，共 36 种）

> 注：本节为除 4.2 的 6 种双模之外的 **36 种纯托管 JDBC 连接**，其 JAR 下载地址与 SHA-256 全部硬编码在 `src/core/driver_packages.cpp`，可在软件内「工具 → 驱动与运行时」自动校验下载或通过离线包导入。

#### A. 国产 / 信创数据库（8 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 固定 JAR 与版本 | 驱动类名 | 运行隔离模式 | 许可分组 | 优点与适配亮点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **达梦 DM8** (`Dameng`) | 5236 | `DmJdbcDriver18-8.1.3.140.jar` (`8.1.3.140`) | `dm.jdbc.driver.DmDriver` | **强制隔离 JVM** | 专有（Vendor） | 完整支持达梦执行计划（`DamengPlanText`）、TLS 密钥库验证（`DamengTls`）、只读模式、包体/物化视图/表空间设计 | 取消超时可能需要强杀独立 JVM 辅助进程，因此必须独占进程，占额外内存 |
| **金仓 KingbaseES** (`Kingbase`) | 54321 | `kingbase8-9.0.1.jar` (`9.0.1`) | `com.kingbase8.Driver` | 共享 JVM（可切隔离） | 专有（Vendor） | 原生适配 PG/Oracle 兼容易用性、自定义表设计与包/例程元数据 | 专有许可不进开源默认打包，需国内一键拉取或内网离线安装 |
| **华为 GaussDB** (`GaussDb`) | 8000 | `gaussdbjdbc-506.0.0.b058.jar` (`506.0.0.b058`) | `com.huawei.gaussdb.jdbc.Driver`（兼容自动切换 `opengaussjdbc` 类名 `com.huawei.opengauss.jdbc.Driver`） | 共享 JVM（可切隔离） | 专有（Vendor） | 同时兼容新版华为云 `gaussdbjdbc` 与传统 `opengaussjdbc` 类名及 URL 前缀 | 部分企业私网实例使用定制端口或 TLS CA，需配置额外属性 |
| **openGauss** (`OpenGauss`) | 5432 | `opengauss-jdbc-7.0.0-og.jar` (`7.0.0-og`) | `org.opengauss.Driver` | 共享 JVM | **MulanPSL-2.0（开源）** | 可直接打入开源离线包，官方支持完善且 SHA256/SM3 认证全面 | 需 JRE 17+ 运行环境 |
| **云和恩墨 MogDB** (`MogDb`) | 5432 | 复用 `opengauss-jdbc-7.0.0-og.jar` (`7.0.0-og`) | `org.opengauss.Driver` | **强制隔离 JVM** | MulanPSL-2.0 | 与 openGauss 共用驱动包零重复下载，支持表设计 | 走手工 JDBC URL 校验（`mogDbJdbcAddress`），需按规定格式提供单主机与数据库名 |
| **崖山 YashanDB** (`YashanDb`) | 1688 | `yashandb-jdbc-1.10.19.jar` (`1.10.19`) | `com.yashandb.jdbc.Driver` | **强制隔离 JVM** | 官方 Maven/厂商 | 深度适配 Oracle 兼容语法、支持专用调试通道（`YashanDebug`）与连接级 Schema | 以 Schema 为核心浏览层级，未显式创建用户 Schema 时需关注默认用户 |
| **南大通用 GBase 8s** (`GBase8s`) | 9088 | `jdbc-3.6.5.218_nobson.jar` (`3.6.5.218_nobson`) | `com.gbasedbt.jdbc.Driver` | **强制隔离 JVM** | 官方 Maven/厂商 | 兼容 Informix 式 `INFORMIXSERVER` / `GBASEDBTSERVER` 连接串与事务 | 必须填写正确服务端实例名参数 |
| **虚谷 XuguDB** (`XuguDb`) | 5138 | `xugu-jdbc-12.3.9.jar` (`12.3.9`) | `com.xugu.cloudjdbc.Driver` | **强制隔离 JVM** | 官方 Maven/厂商 | 国产自研分布式关系库开箱直连，支持事务与元数据目录 | 驱动协议专有，依赖 JDBC 桥接 |

#### B. 企业级商业关系库与云数仓（10 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 固定 JAR 与版本 | 驱动类名 | 运行隔离模式 | 许可 / 限额 | 优点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **IBM Db2** (`Db2`) | 50000 | `jcc-12.1.3.0.jar` (`12.1.3.0`) | `com.ibm.db2.jcc.DB2Driver` | 共享 JVM | 专有（IBM License） | 支持专属 DDL 提取操作（`Db2SchemaDdl`/`Db2TableDdl`）与 MQT 管理；数据库名严禁特殊编码字符 |
| **IBM Informix** (`Informix`) | 9088 | `jdbc-15.0.1.4.jar` (`15.0.1.4`) | `com.informix.jdbc.IfxDriver` | **强制隔离 JVM** | — | 需带 `:INFORMIXSERVER=<instance>` 连接串，完整支持事务 |
| **SAP HANA** (`SapHana`) | 30015 | `ngdbc-2.31.8.jar` (`2.31.8`) | `com.sap.db.jdbc.Driver` | **强制隔离 JVM** | — | 官方 `ngdbc` 支持 `encrypt=true` 与 HANA 专属 Schema/存储过程调用 |
| **Teradata** (`Teradata`) | 1025 | `terajdbc-20.00.00.65.jar` (`20.00.00.65`) | `com.teradata.jdbc.TeraDriver` | **强制隔离 JVM** | — | 连接成功后自动执行 `DATABASE <db>` 切换会话上下文，支持事务 |
| **Vertica** (`Vertica`) | 5433 | `vertica-jdbc-25.3.0-0.jar` (`25.3.0-0`) | `com.vertica.jdbc.Driver` | **强制隔离 JVM** | — | 兼容列存投影、事务与存储过程例程检查 |
| **Exasol** (`Exasol`) | 8563 | `exasol-jdbc-26.2.11.jar` (`26.2.11`) | `com.exasol.jdbc.EXADriver` | **强制隔离 JVM** | — | 内置指纹/TLS 驱动支持与高性能分析查询 |
| **Snowflake** (`Snowflake`) | 443 | `snowflake-jdbc-4.4.2.jar` (`4.4.2`) | `net.snowflake.client.jdbc.SnowflakeDriver` | **强制隔离 JVM** | 上限 `128 MiB` | 支持 External Browser SSO、KeyPair 认证及 HTTP 代理透传；自动执行 `USE DATABASE` |
| **Amazon Redshift** (`Redshift`) | 5439 | `redshift-jdbc42-2.3.0.jar` (`2.3.0`) | `com.amazon.redshift.jdbc.Driver` | **强制隔离 JVM** | — | 针对 Redshift `sslmode=verify-full` 与 IAM 特性优化 |
| **Databricks SQL** (`DatabricksSql`) | 443 | `databricks-jdbc-3.4.6.jar` (`3.4.6`) | `com.databricks.client.jdbc.Driver` | **强制隔离 JVM** | 上限 `64 MiB` | Token 自动映射 `UID`/`PWD`，连接时自动执行 `USE CATALOG` 与一致性校验；仅 HTTPS SQL Warehouse 有效 |
| **InterSystems IRIS** (`Iris`) | 1972 | `intersystems-jdbc-3.11.0.jar` (`3.11.0`) | `com.intersystems.jdbc.IRISDriver` | **强制隔离 JVM** | 专有（InterSystems） | 支持 `IrisSources` 读写/编译类方法与触发器，校验服务端产品名精确匹配 `"InterSystems IRIS"` |

#### C. 大数据、查询引擎、云数据库与图引擎（13 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 固定 JAR 与版本 | 驱动类名 | 运行隔离模式 | 许可 / 限额 | 优点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Trino** (`Trino`) | 8080 | `trino-jdbc-484.jar` (`484`，向后兼容旧缓存 `trino-jdbc-480.jar`) | `io.trino.jdbc.TrinoDriver` | **强制隔离 JVM** | **Apache-2.0** | 原生支持 Catalog/Schema 三级目录、TLS `FULL` 校验与 `source=Quesail` 标识 |
| **PrestoSQL** (`PrestoSql`) | 8080 | `presto-jdbc-350.jar` (`350`) | `io.prestosql.jdbc.PrestoDriver` | **强制隔离 JVM** | **Apache-2.0** | 保留历史 Presto 350 生态接口兼容性 |
| **Apache Hive** (`Hive`) | 10000 | `hive-jdbc-4.0.1-standalone.jar` (`4.0.1`) | `org.apache.hive.jdbc.HiveDriver` | **强制隔离 JVM** | **Apache-2.0**，上限 `64 MiB` | 支持 HTTP transport (`httpPath`) 与 Kerberos Principal/Keytab/Krb5 配置；取消设 `8000ms` 宽限期 |
| **Apache Spark SQL** (`SparkSql`) | 10000 | 共用 `hive-jdbc-4.0.1-standalone.jar` (`4.0.1`) | `org.apache.hive.jdbc.HiveDriver` | **强制隔离 JVM** | **Apache-2.0**，上限 `64 MiB` | 校验服务端产品 `"Spark SQL"`，支持 Spark Thrift Server |
| **Apache Kyuubi** (`Kyuubi`) | 10009 | `kyuubi-hive-jdbc-shaded-1.13.0.jar` (`1.13.0`) | `org.apache.kyuubi.jdbc.KyuubiHiveDriver` | **强制隔离 JVM** | 上限 `48 MiB` | 根据 URL 参数 `kyuubi.engine.type` 动态切换后端方言（Spark/Flink/Hive/Trino/JDBC），支持 Spark Catalog 会话探测 |
| **Apache Impala** (`Impala`) | 21050 | `ImpalaJDBC42-2.6.26.1031.jar` (`2.6.26.1031`) | `com.cloudera.impala.jdbc.Driver` | **强制隔离 JVM** | Cloudera 官方源 | 独立配置 Cloudera 仓库下载链接并 SHA-256 校验，连接后自动执行 `USE <db>` |
| **Dremio** (`Dremio`) | 32010 | `flight-sql-jdbc-driver-20.0.0.jar` (`20.0.0`) | `org.apache.arrow.driver.jdbc.ArrowFlightJdbcDriver` | **强制隔离 JVM** | 上限 `64 MiB` | 基于 Arrow Flight SQL 高速列式传输；OpenJDK 25 下 Arrow 内存反射需依赖运行时参数正常 |
| **Apache Phoenix** (`Phoenix`) | 8765 | `phoenix-queryserver-client-6.0.0.jar` (`6.0.0`) | `org.apache.phoenix.queryserver.client.Driver` | **强制隔离 JVM** | — | 基于 Query Server Protobuf Thin Client，无需本地完整 Hadoop/HBase 类路径 |
| **Apache Kylin** (`Kylin`) | 7070 | `kylin-jdbc-5.0.5.jar` (`5.0.5`) | `org.apache.kylin.jdbc.Driver` | **强制隔离 JVM** | — | 直接对接 Kylin OLAP 项目与多维模型查询 |
| **Google Cloud Spanner (GoogleSQL)** (`Spanner`) | 443 | `google-cloud-spanner-jdbc-2.50.0-single-jar-with-dependencies.jar` (`2.50.0`) | `com.google.cloud.spanner.jdbc.JdbcDriver` | **强制隔离 JVM** | **Apache-2.0**，上限 `96 MiB` | 单 JAR 带全量依赖、应用默认凭据 (ADC) 认证与 Spanner DDL 元数据 |
| **Google Cloud Spanner (PostgreSQL)** (`SpannerPostgres`) | 443 | 共用 `google-cloud-spanner-jdbc-2.50.0...jar` (`2.50.0`) | `com.google.cloud.spanner.jdbc.JdbcDriver` | **强制隔离 JVM** | **Apache-2.0**，上限 `96 MiB` | 与 GoogleSQL 共用驱动包并在建连校验阶段识别 PG 接口方言 |
| **Apache Ignite 2** (`Ignite2`) | 10800 | `ignite-core-2.17.0.jar` (`2.17.0`) | `org.apache.ignite.IgniteJdbcThinDriver` | **强制隔离 JVM** | **Apache-2.0** | Thin Client 模式仅 `ignite-core` 单包即可连 2.x 集群，无需重量级节点加入 |
| **Neo4j** (`Neo4j`) | 7687 | `neo4j-jdbc-full-bundle-6.9.1.jar` (`6.9.1`) | `org.neo4j.jdbc.Neo4jDriver` | **强制隔离 JVM** | **Apache-2.0** | Bolt / Bolt+S 原生图查询（关闭 SQL 转换直接跑 Cypher）+ `Neo4jGraph` 图结构浏览与只读校验 |

#### D. 嵌入式 / 桌面关系库（5 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 固定 JAR 与版本 | 驱动类名 | 运行隔离模式 | 许可分组 | 优点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **H2** (`H2`) | 9092 / 文件 | `h2-2.3.232.jar` (`2.3.232`) | `org.h2.Driver` | 共享 JVM | **MPL-2.0 / EPL-1.0** | 支持 TCP 服务与 `AUTO_SERVER=TRUE` 本地 `.mv.db` 文件；`Bridge` 绑定 `127.0.0.1` |
| **H2 2.1 Legacy** (`H2Legacy`) | 9092 | `h2-2.1.214.jar` (`2.1.214`) | `org.h2.Driver` | **强制隔离 JVM** | Maven 官方 | 专门保留 2.1.214 以读取未升级格式的老版本 H2 库文件；自动从 URL 的 `;MODE=...` 推断兼容方言 |
| **HSQLDB / HyperSQL** (`HsqlDb`) | 9001 | `hsqldb-2.7.4.jar` (`2.7.4`) | `org.hsqldb.jdbc.JDBCDriver` | **强制隔离 JVM** | Maven 官方 | 支持完整事务与目录管理 |
| **Apache Derby** (`Derby`) | 1527 | `derbyclient-10.14.2.0.jar` (`10.14.2.0`) | `org.apache.derby.jdbc.ClientDriver` | **强制隔离 JVM** | Maven 官方 | 默认追加 `retrieveMessageText=false` 避免跨版本服务端消息反序列化失败；自动关联同目录 `derby*.jar` |
| **Microsoft Access** (`Access`) | 本地文件 | `ucanaccess-5.2.0-uber.jar` (`5.2.0`) | `net.ucanaccess.jdbc.UcanaccessDriver` | **强制隔离 JVM** | **Apache-2.0** | 纯 Java 跨平台读写 `.mdb` / `.accdb`（不限 Windows！macOS/Linux 可直接打开），关闭远端链接防注入并校验只读/可写模式 |

---

### 4.4 厂商自选 JDBC 驱动（`VendorJdbc`，共 9 种）

此类连接因驱动未托管于 Maven Central 或用户需按集群版本号严格对齐，采用「用户手动导入厂商 JAR 到 `vendor-jdbc/<kind>/` 或连接属性自定义选择」机制（底层均走 **JDBC Bridge**，默认多数使用隔离 JVM）：

| 连接类型 (`DatabaseKind`) | 默认端口 | 预置/推荐驱动类名 | 默认 URL 模板 / 特色处理 | 优缺点说明 |
| :--- | :--- | :--- | :--- | :--- |
| **优炫 UXDB** (`UxDb`) | 5432 | `com.uxsino.uxdb.Driver` | `jdbc:uxdb://host:port/db`，自动设置 `preferQueryMode=simple` | **优**：规避 UXDB 扩展查询解析器按分号切分 PL/SQL 包体的问题。<br>**缺**：需向优炫厂商获取官方 JDBC JAR 导入。 |
| **InterSystems Caché** (`Cache`) | 1972 | `com.intersys.jdbc.CacheDriver` | `jdbc:Cache://host:port/ns`，隔离进程 + 产品名验证 `"Caché"` + 自动加载 `cache-db-2.0.0.jar` + 支持连接级 `cacheJava` | **优**：可独立指定低版本兼容 JVM 适配历史 Caché 2018 实例，支持 `IrisSources` 调试与源码管理。<br>**缺**：需自行提供 `cachejdbc.jar` 及对应版本 JDK/JRE。 |
| **南大通用 GBase 8a** (`GBase8a`) | 5258 | `com.gbase.jdbc.Driver` | `jdbc:gbase://host:5258/database`，自动重写 URL 切库并执行 `SELECT DATABASE()` 校验 | **优**：切库校验严谨，避免错库操作。<br>**缺**：仅提供标准 JDBC 接口，需从厂商获取驱动包。 |
| **科蓝 SUNDB** (`SunDb`) | 22581 | `csii.sundb.jdbc.SundbDriver` | `jdbc:sundb://host:22581/database`，支持事务与连接级 Schema | **优**：原生支持分布式国产生态特性。<br>**缺**：需厂商授权驱动包。 |
| **神通 OSCAR** (`Oscar`) | 2003 | `com.oscar.Driver` | `jdbc:oscar://host:2003/OSRDB`，支持事务与连接级 Schema | **优**：兼容标准神通对象模型与事务。<br>**缺**：需厂商授权驱动包。 |
| **星环 Inceptor** (`Inceptor`) | 端口/URL 手填 | 用户指定 | 走手工 JDBC + `usesTranswarpWarehouse`（建连自动 `USE <db>`） | **优**：适配星环 Hadoop 发行版认证与 SQL 方言。<br>**缺**：强依赖集群配套客户端 JAR 与安全配置。 |
| **星环 ArgoDB** (`ArgoDb`) | 端口/URL 手填 | 用户指定 | 走手工 JDBC + `usesTranswarpWarehouse`（建连自动 `USE <db>`） | **优**：支持星环分布式分析引擎方言。<br>**缺**：需配合集群驱动与认证包导入。 |
| **自定义 JDBC** (`CustomJdbc`) | 按 URL | 用户指定 | 根据 JDBC URL 子协议自动推断 SQL 编译器方言（pg/mysql/sqlserver/oracle/db2/h2/hsqldb/derby/firebirdsql） | **优**：兜底接入任何带标准 Type 4 JDBC 驱动的数据源，独立隔离 JVM 不污染全局。<br>**缺**：通用 `JdbcMetadata` 覆盖有限，不含高度定制的对象设计器。 |
| **JDBCX** (`JdbcX`) | 按 URL | 用户指定 | 同 `CustomJdbc` 通用接入与方言嗅探 | **优**：专为兼容桥接类协议驱动扩展准备。<br>**缺**：依赖用户提供对应驱动包与完整 URL。 |

---

### 4.5 独立进程外 Worker 组件驱动（`WorkerComponent`，共 8 种）

此类驱动优先走独立的轻量 Go / C++ 子进程（`WorkerProcessSession` + NDJSON stdio，**零 JRE 依赖**）；若编译时显式传入对应 C/C++ SDK 路径（如 `QUESAIL_MONGOC_ROOT` 等）也可切换为进程内原生直连。

| 连接类型 (`DatabaseKind`) | 默认端口 | 默认独立 Worker 组件及版本 | 编译期可选原生 SDK 及基线版本 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **MongoDB** (`MongoDb`) | 27017 | `quesail-mongo-worker`（**Go 1.23.0** + `go.mongodb.org/mongo-driver/v2 v2.2.2`） | `mongoc >= 2.0`（`QUESAIL_MONGOC_ROOT`，`mongodb.cpp`） | 崩溃完全隔离；支持工作台（索引、聚合、Profiler、验证规则、Explain）与文档浏览 | JSON IPC 传输大量超大 BSON/Binary 文档有轻微编解码开销 |
| **Amazon DocumentDB** (`DocumentDb`) | 27017 | 共用 `quesail-mongo-worker`（MongoDB 兼容协议） | 共用 `mongoc >= 2.0` | 复用官方 Go Mongo 驱动，良好支持 TLS 接入 AWS DocumentDB | 兼容度受 DocumentDB 服务端协议能力集限制 |
| **Apache Cassandra** (`Cassandra`) | 9042 | `quesail-cassandra-worker`（**Go 1.23.0** + `github.com/gocql/gocql v1.7.0`） | `cassandra-cpp-driver`（`QUESAIL_CASSANDRA_ROOT`，`cassandra.cpp`） | 支持 CQL `readCqlPage` 分页令牌、多数据中心与键值空间管理 | `gocql` 对新版本部分实验特性需跟随上游更新 |
| **ScyllaDB** (`ScyllaDb`) | 9042 | 共用 `quesail-cassandra-worker`（`gocql v1.7.0` CQL 原生协议） | 共用 `cassandra-cpp-driver` | 无需额外组件即可高效分页浏览 ScyllaDB 宽表 | 当前复用标准 `gocql` 而非 Scylla shard-aware 特化分支 |
| **Apache Kafka** (`Kafka`) | 9092 | `quesail-kafka-worker`（**Go 1.23.8** + `twmb/franz-go v1.19.5` + `kadm v1.16.0`） | `librdkafka >= 2.8`（`QUESAIL_RDKAFKA_ROOT`，`kafka.cpp`） | 零 JRE / 零 `librdkafka` 编译门槛；支持 SASL/SCRAM、TLS、Topic/消费组管理与 Offset 查看 | 非常偏门的旧版本 Kafka broker (< 0.10) 协议兼容性不如新集群完整 |
| **Apache ZooKeeper** (`ZooKeeper`) | 2181 | `quesail-zookeeper-worker`（**Go 1.23.0** + `go-zookeeper/zk v1.0.4`） | `libzookeeper_mt`（`QUESAIL_ZOOKEEPER_ROOT`，`zookeeper.cpp`） | 节点树与 ACL 检查隔离在 Go 子进程，避免 C 客户端内存泄漏影响主进程 | 纯 Go 库不内置完整 SASL Kerberos（复杂企业认证环境下受限） |
| **DuckDB** (`DuckDb`) | 本地文件 | `quesail-duckdb-worker`（C++ + 官方 `libduckdb` C API） | 编译直连 `libduckdb`（`QUESAIL_DUCKDB_ROOT`，`duckdb.cpp`） | 独立进程运行分析型大查询避免 DuckDB 内存暴涨或崩溃波及 UI；支持版本存储格式不兼容诊断提示 | DuckDB 存储格式迭代快，旧驱动读取新版文件时需导出 Parquet 或升级 Worker；Win7 不支持 |
| **NebulaGraph** (`NebulaGraph`) | 9669 | `quesail-nebula-worker`（**Go 1.21** + `vesoft-inc/nebula-go/v3 v3.8.0` + `fbthrift`） | 无（纯 Go Worker，`nebula.cpp`） | nGQL 执行、图空间拓扑浏览与连接稳定性好，跨平台编译一致 | 固定基于 NebulaGraph 3.x Thrift 协议（v3.8），不兼容 2.x 早期老版本 |

---

### 4.6 缓存 / 键值 / 配置中心（共 6 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 驱动分级 | 实际驱动 / 协议及版本 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Redis** (`Redis`) | 6379 | `BuiltinNative`（支持托管动态库） | 官方 `hiredis` RESP 解析器（托管发行锁定 `v1.3.0` + `QLibrary` 按需加载；本机系统构建示例为 Homebrew `1.5.1`）+ Qt `QTcpSocket`/`QSslSocket` 传输层 | 原生 RESP 解析极快；支持 Standalone/Sentinel/Cluster 拓扑、SSH 隧道及流式 SCAN、大 Key、慢日志、Pub/Sub、Redis 工具集 | Win7  legacy 构建跳过托管 Redis；Windows 7 不可使用独立打包组件 |
| **Valkey** (`Valkey`) | 6379 | `BuiltinNative`（支持托管动态库） | 共用官方 `hiredis` + Qt Socket（完全兼容 RESP2/RESP3） | 与 Redis 共用驱动与工作台，零额外学习成本 | 若 Valkey 未来引入超越 RESP 的独占扩展命令需单独跟进 |
| **etcd (v3)** (`Etcd`) | 2379 | `BuiltinProtocol` | 内置纯 C++ HTTP(S) REST（v3 gRPC-Gateway `/v3/...`，`etcd.cpp`） | 零 gRPC C++ 重依赖，单包即可管理键值、租约与 RBAC 角色 | 依赖服务端开启 HTTP gRPC-Gateway（标准端口默认开启）；Base64 传输超 `8 MiB` 事件有上限截断 |
| **etcd (v2 API)** (`EtcdV2`) | 2379 | `BuiltinProtocol` | 内置纯 C++ HTTP(S) REST（v2 `/v2/keys/...`，`etcd.cpp`） | 兼容历史旧版 etcd 2 集群目录与键管理 | 仅适用于遗留 v2 接口或已开启 v2 兼容开关的集群 |
| **Consul** (`Consul`) | 8500 | `BuiltinProtocol` | 内置纯 C++ HTTP(S) REST + ACL Token（`http_services.cpp`） | 无需安装 Consul CLI，直接管理 KV 树、服务健康及 ACL | 仅操作 HTTP API 暴露面，不覆盖底层 Serf Gossip 协议 |
| **Nacos** (`Nacos`) | 8848 | `BuiltinProtocol` | 内置纯 C++ HTTP(S) OpenAPI + 自动刷新 `nacosAccessToken`（`http_services.cpp`） | 直接按命名空间管理配置中心（YAML/Properties/JSON）与服务实例列表 | 强依赖 Nacos 服务端 OpenAPI 版本兼容性，2.x/3.x 需留意鉴权端点匹配 |

---

### 4.7 列存 / OLAP / 时序数据库 — 内置协议与原生可选（共 8 种）

| 连接类型 (`DatabaseKind`) | 默认端口 | 驱动分级 | 实际驱动 / 协议及版本 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **ClickHouse** (`ClickHouse`) | 8123（HTTP）/ 9000（TCP） | `BuiltinProtocol`（默认） / `BuiltinNative`（可选） | **默认**：内置 HTTP(S) JSON 协议（`clickhouse_http.cpp`，端口 8123/8443）；<br>**可选编译**：`QUESAIL_WITH_CLICKHOUSE=ON` 引入官方 `clickhouse-cpp v2.6.2`（端口 9000） | HTTP 模式零额外依赖、跨平台通用、自动识别误填 9000 端口的友好提示；原生 TCP 性能极致 | HTTP 模式下极大数据导出受 HTTP 超时/JSON 序列化约束；若启用 HTTP 模式连接 9000 端口会报协议不匹配 |
| **TDengine** (`Tdengine`) | 6041 | `BuiltinProtocol`（默认） / 可选本地原生库 | **默认**：内置 REST HTTP(S) 协议（`tdengine_http.cpp`，`6041`）；<br>**可选**：配置本地 `libtaos` / `taosws` WebSocket SDK（`QUESAIL_TDENGINE_ROOT` + `tdWsLibrary`） | REST 模式免客户端即插即用，覆盖超级表/子表模型；可选原生库满足高并发需求 | 默认仅启用 REST API；使用原生连接前需用户本机预装对应平台 `libtaos` |
| **Databend** (`Databend`) | 8000 | `BuiltinProtocol` | 内置纯 C++ Databend HTTP Query API（`/v1/query/...` 分页/终止，最多 `4096` 页，`databend.cpp`） | 原生支持分页拉取、查询异步取消（`/kill`）与 Warehouse 表结构管理 | 仅面向 HTTP Query API（8000），不支持 MySQL handler 专有命令 |
| **CnosDB** (`CnosDb`) | 8902 | `BuiltinProtocol` | 内置纯 C++ HTTP SQL API（`cnosdb.cpp`，采用 Arrow CSV 返回格式精确解析时间与大整数） | 无精度丢失（整数与纳秒时间戳完整文本保真），零外部依赖 | 依赖 8902 HTTP SQL API 可用 |
| **Google BigQuery** (`BigQuery`) | 443 | `BuiltinProtocol` | 内置纯 C++ BigQuery Jobs REST API + Cloud OAuth（`bigquery.cpp`） | 免装百兆 Simba BigQuery JDBC 驱动与 JRE，原生支持云认证、标准 SQL 与项目/数据集级浏览 | 依赖外网访问 Google Cloud REST 接口及合法 OAuth ADC 凭证 |
| **InfluxDB (v1/v2)** (`InfluxDb`) | 8086 | `BuiltinProtocol` | 内置纯 C++时序 HTTP(S)（`timeseries_http.cpp`，支持 Token/Influx 认证与 Flux/InfluxQL） | 无需第三方库即可管理 Bucket/DB 并执行工作台时序查询 | 写入高吞吐场景不建议手工大数据导入 |
| **InfluxDB 3.x** (`InfluxDb3`) | 8181 | `BuiltinProtocol` | 内置纯 C++ HTTP(S) SQL Query API + Bearer Token（`timeseries_http.cpp`） | 直接面向 InfluxDB 3 SQL 引擎做时序检索 | 适配 v3 HTTP Query API（8181），与 2.x Flux 接口互不混用 |
| **VictoriaMetrics** (`VictoriaMetrics`) | 8428 | `BuiltinProtocol` | 内置纯 C++ HTTP(S) PromQL/MetricsQL 查询 API（`timeseries_http.cpp`，支持租户 ID） | 轻量秒级指标/标签检索与时序工作台可视化 | 主要面向查询与监控诊断，非配置修改器 |

---

### 4.8 消息队列 — 内置协议 / 混合传输（共 9 种）

> 注：Kafka 已归入 4.5 独立 Worker（Go `franz-go` / 可选 `librdkafka`）；以下为其余 9 种消息队列实现。

| 连接类型 (`DatabaseKind`) | 默认端口 | 驱动分级 | 实际驱动 / 协议实现 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **RabbitMQ** (`RabbitMq`) | 15672 | `BuiltinProtocol` | 管理面：Management HTTP API (`rabbitmq.cpp`)；数据面：内置纯 C++ STOMP / WebSocket (`rabbitmq_stomp.cpp` + `Qt6::WebSockets`) | 零依赖查看 vhost/Exchange/Queue 拓扑，并通过 STOMP 完成消息收发浏览 | 收发测试消息需 RabbitMQ 服务端开启 STOMP 或 Web-STOMP 插件 |
| **Apache RocketMQ** (`RocketMq`) | 9876 | `BuiltinProtocol` | 内置纯 C++ NameServer / Broker Remoting 二进制 TCP 协议（`rocketmq.cpp`） | 免 Java 客户端即可直接解析 RocketMQ 私有二进制协议、查 Topic/队列/消费位点 | 若集群使用开启复杂自定义 ACL 签名或 Proxy 5.x gRPC-only 端口（非 9876），需确认 NameServer 连通性 |
| **MQTT** (`Mqtt`) | 1883 | `BuiltinProtocol` | 内置纯 C++ MQTT 3.1.1 TCP / TLS 线协议（`mqtt.cpp`） | 轻量化直接订阅主题、查看实时报文与发送发布测试 | 基于 MQTT 3.1.1 实现，暂未覆盖 MQTT 5.0 独有属性字段 |
| **NATS JetStream** (`Nats`) | 4222 | `BuiltinProtocol`（默认） / 可选 `BuiltinNative` | **默认**：内置纯 C++ `QSslSocket` NATS/JetStream 线协议（`nats_wire.cpp`，上限 8 MiB payload）；<br>**可选编译**：`QUESAIL_NATS_ROOT` 链接官方 `cnats >= 3.15` | 开箱支持 JetStream Stream/Consumer 管理、KV/Object 浏览与消息发布/消费，免 C 库编译 | JetStream 高级状态同步依托标准 NATS 控制主题（`$JS.API...`） |
| **Apache Pulsar** (`Pulsar`) | 8080 | `BuiltinProtocol` | 管理面：Admin REST API（8080，`http_services.cpp`）；数据面：WebSocket (`pulsar_websocket.cpp`) | 不需复杂 C++/Java Pulsar Client 即可管理租户/命名空间并实时收发消息 | 消息浏览需 Broker 或 Proxy 启用 WebSocket 服务 |
| **ActiveMQ Artemis** (`Artemis`) | 8161 | `BuiltinProtocol` | 管理面：Jolokia Management HTTP API (`http_services.cpp`)；数据面：STOMP (`artemis_stomp.cpp`) | 直接浏览地址/队列与消息预览，零 Java 客户端依赖 | 需开启 8161 管理端口及 STOMP Acceptor |
| **Amazon SQS** (`Sqs`) | 443 | `BuiltinProtocol` | 内置纯 C++ AWS REST + SigV4 签名（`dynamo_sigv4.hpp` + `sqs_commands`） | 自研轻量化 SigV4 请求签名，无需引入庞大的 AWS C++ SDK | 需准确配置 AWS 区域与 AK/SK（或临时 Session Token） |
| **Azure Service Bus** (`ServiceBus`) | 443 | `BuiltinProtocol` + 辅助 Go Worker | 管理面：Azure REST API + Bearer Token；数据面：按需调用独立 Go Worker `quesail-servicebus-worker`（**Go 1.23** + `azservicebus v1.10.0` + `go-amqp v1.4.0`） | 兼顾 REST 管理队列/Topic 与官方 AMQP 协议 Peek/Receive/Send 消息体 | 完整消息收发依赖编译/附带的 `quesail-servicebus-worker` |
| **Google Cloud Pub/Sub** (`PubSub`) | 443 | `BuiltinProtocol` | 内置纯 C++ GCP Pub/Sub REST API + OAuth Bearer Token（`pubsub_commands`） | 零外部依赖，直接管理 Topic/Subscription、Pull/Publish 消息 | 需配置 Google Cloud 项目 ID 与有效 OAuth 访问令牌 |

---

### 4.9 搜索 / 向量 / 文档 / 远端 SQLite / 云 NoSQL（内置 HTTP(S) JSON，共 20 种）

> 说明：本组全部 **20 种** 均由 `src/drivers/http_services.cpp` + `http_json.cpp` 纯 C++/Qt `HttpJsonTransport` 统一驱动，分级全部为 `BuiltinProtocol`，**零外部组件与 JRE 依赖**，具备 TLS 验证与代理支持。

| 细分领域 | 连接类型 (`DatabaseKind`) | 默认端口 | 底层协议 / 认证机制 | 专有能力与优缺点 |
| :--- | :--- | :--- | :--- | :--- |
| **全文搜索（5）** | **Elasticsearch** (`Elasticsearch`)<br>**OpenSearch** (`OpenSearch`)<br>**Easysearch** (`Easysearch`) | 9200 | HTTP(S) REST (`Basic` 或 `ApiKey`) | **优**：配专属搜索工作台（REST 控制台、JSON 高亮与补全、索引/别名/模板/文档 CRUD）；免 JDBC。<br>**缺**：集群重平衡或超大规模分片导出仍建议使用专用 CLI/快照工具 |
| | **Apache Solr** (`Solr`) | 8983 | HTTP(S) REST (`Basic`，自动探测 Cloud/Standalone 模式) | **优**：自动区分 SolrCloud 与单机 Core，支持 Schema/Select 浏览。<br>**缺**：低版本老旧管理端点风格需标准 REST API |
| | **Meilisearch** (`Meilisearch`) | 7700 | HTTP(S) REST (`Bearer` Master/API Key，`meilisearch.cpp`) | **优**：识别主键设置、文档与实时搜索调试。<br>**缺**：批量导入受 HTTP 请求体大小约束 |
| **向量数据库（4）** | **Qdrant** (`Qdrant`) | 6333 | HTTP(S) REST (`ApiKey`) | **优**：支持集合、Payload 过滤与向量相似度检索。<br>**缺**：未走 6334 gRPC 二进制协议，超大千万级高维批量传输略慢于 gRPC |
| | **Weaviate** (`Weaviate`) | 8080 | HTTP(S) REST (`Bearer`) | **优**：支持 Class/Schema 浏览与 GraphQL 向量检索。<br>**缺**：强依赖 REST + GraphQL 端口可用 |
| | **ChromaDB** (`ChromaDb`) | 8000 | HTTP(S) REST (`ChromaToken`，支持租户/数据库路径) | **优**：免 Python SDK 直接查阅 Collection 与 Embedding 文档。<br>**缺**：本地持久化目录 (`PersistentClient`) 需先起 HTTP 服务端 |
| | **Milvus** (`Milvus`) | 19530 | HTTP(S) RESTful v2 API (`Bearer`，支持 Database 指定) | **优**：原生 RESTful v2 接入 Zilliz Cloud 与 Milvus 2.4+，无 grpc/proto 编译负担。<br>**缺**：老版本 Milvus (< 2.3 未提供完整 RESTful v2) 需升级 |
| **文档 / 云 NoSQL / 宽列（7）** | **Apache CouchDB** (`CouchDb`) | 5984 | HTTP(S) REST (`Basic`) | **优**：支持 `_all_dbs`、设计文档与 Mango 查询。<br>**缺**：大附件流式下载限内存上限 |
| | **Couchbase** (`Couchbase`) | 8093 | N1QL / Query REST API (`Basic`) | **优**：免 C++ `libcouchbase` 即可执行 N1QL 与 Bucket 管理。<br>**缺**：需开启 Query 服务端口 8093 |
| | **RavenDB** (`RavenDb`) | 8080 | HTTP(S) REST (`Basic` + 客户端证书 TLS) | **优**：支持 RQL 查询与多数据库浏览。<br>**缺**：安全集群通常要求双向 TLS 客户端证书配对 |
| | **Azure Cosmos DB for NoSQL** (`CosmosDb`) | 443 | Azure REST API + `Bearer` 密钥签名 | **优**：零外部 SDK 浏览容器与 SQL API 查询。<br>**缺**：仅面向 NoSQL API（MongoDB API 选 `MongoDb`，Cassandra API 选 `Cassandra`） |
| | **Google Cloud Firestore** (`Firestore`) | 443 | Firebase/GCP REST API + OAuth `Bearer` | **优**：免配 Node/Java SDK 查看集合树与文档 JSON。<br>**缺**：需准确填写 Project ID / Database ID 及有效 OAuth 凭据 |
| | **Amazon DynamoDB** (`DynamoDb`) | 443 | AWS JSON REST API + 自研 SigV4 签名（`dynamo_sigv4.hpp`） | **优**：支持 PartiQL / 扫描浏览表与 GSIs，免 AWS SDK。<br>**缺**：不支持本地仅单行无索引的全表无限并发扫描 |
| | **Apache HBase** (`HBase`) | 8080 | HBase Stargate REST API (`Basic`) | **优**：免庞大 Hadoop Kerberos ZooKeeper 类路径直连 HBase。<br>**缺**：强依赖集群部署并运行 HBase REST Server（8080） |
| **远端 SQLite HTTP（3）** | **rqlite** (`Rqlite`)<br>**Turso** (`Turso`)<br>**Cloudflare D1** (`CloudflareD1`) | 4001 / 443 | HTTP(S) JSON API（`rqlite.cpp` / `turso.cpp` / `cloudflare_d1.cpp`，Basic/Bearer） | **优**：免装客户端即用 SQLite 兼容方言管理云端边缘 SQLite 集群，支持自动语法高亮。<br>**缺**：受限于 HTTP 接口（D1 需提供 Account ID 与 Database ID，且单请求体受 Cloudflare API 限制） |
| **SaaS / CRM（1）** | **Salesforce** (`Salesforce`) | 443 | Salesforce REST API + OAuth `Bearer` | **优**：可直接运行 SOQL 查询 SObject 对象与字段元数据。<br>**缺**：受组织 API 调用配额与 OAuth 实例域名控制 |

---

### 4.10 非数据库工作区连接（共 10 种）

此类连接通过 `isNonDatabaseConnection(kind)` 分流，不走 `Database` SQL 执行句柄，而是由各自专用的异步工作区控制面驱动：

| 连接类型 (`DatabaseKind`) | 默认端口 | 实现组件 / 协议与核心代码 | 优点 | 缺点与注意事项 |
| :--- | :--- | :--- | :--- | :--- |
| **SSH** (`Ssh`) | 22 | **原生 `libssh2`** C 库（终端内嵌 `libvterm`、SFTP、X11 转发、端口转发、Nginx/Systemd/FRP/Docker/Python/DNS/防火墙/文件搜索、多节点集群批量终端） | **极丰富的一体化运维能力**，密码与私钥不透传泄漏，支持跳板与 Host Key 信任管理 | 依赖 `QUESAIL_WITH_SSH`（`libssh2`）；极端非标旧版国密/私有 SSH 算法受本地 `libssh2`+`OpenSSL` 版本支持限制 |
| **阿里云 OSS** (`AliyunOss`)<br>**腾讯云 COS** (`TencentCos`)<br>**Amazon S3** (`AmazonS3`)<br>**七牛云 Kodo** (`QiniuKodo`) | 443 | **内置纯 C++ S3 V4 HMAC-SHA256 签名引擎** + Qt HTTPS（`object_storage.cpp`，XML 解析与分片/文件浏览） | 零厂商庞大 SDK，统一实现 Bucket 列举、目录前缀浏览、上传、下载与预签名分享 | 强依赖各云厂商的 S3 兼容 Endpoint 规则与 Virtual-Hosted/Path-Style 路径设置 |
| **Telnet** (`Telnet`) | 23 | 内置纯 C++ **RFC 854 Telnet** TCP 协商与交互报文调试（`comm_tools.cpp`） | 轻量化协议交互与字节十六进制检查 | 明文通信仅建议内网/嵌入式设备调试 |
| **串口通信** (`SerialPort`) | — | 内置原生操作系统串口接口（POSIX `termios`/`poll` 与 Windows 原生句柄，`comm_tools.cpp`，支持 RS-232 / USB-TTL、Hex/Text 与换行结束符控制） | 免装外部串口工具即可完成波特率/校验位控制与收发调试 | 需用户具备本机 `/dev/tty*` 或 COM 端口操作系统读写权限 |
| **TCP 调试** (`TcpSocket`) | 8080 | 内置原生 Qt TCP Client / Server 报文收发工作区（`comm_tools.cpp`） | 同时充当 TCP 客户端调试与本地临时 TCP 服务端监听 | 非连接池模式，主要面向单报文调试验证 |
| **Kubernetes** (`Kubernetes`) | 6443 | 解析 kubeconfig 并调用本机 **`kubectl` CLI** 进程（`k8s_ldap_tools.cpp`：命名空间、Pod 浏览、容器实时日志、`kMaxKubeResources=5000`） | 完美继承云厂商复杂 Auth Plugin（EKS/GKE/ACK/OIDC/Exec 凭证插件），无需在应用内复刻全部鉴权器 | 依赖本机已安装并可执行 `kubectl` |
| **LDAP** (`Ldap`) | 389 | 构造受限安全令牌并调用本机 **`ldapsearch` CLI**（`k8s_ldap_tools.cpp`：LDIF 解析、目录树、属性检索、`kMaxLdifEntries=5000`） | 直接利用系统 Kerberos/OpenLDAP 认证与证书信任链 | 依赖本机存在 `ldapsearch` 命令行工具（Windows 默认未自带时需另外安装 OpenLDAP 客户端或 WSL） |

> **总量核验**：`36 (SQLite/MySQL/PG 原生) + 6 (双模) + 36 (托管 JDBC) + 9 (厂商自选 JDBC) + 8 (独立 Worker) + 6 (缓存/键值/配置) + 8 (OLAP/时序内置协议) + 9 (消息队列内置协议) + 20 (搜索/向量/文档/远端 SQLite HTTP) + 10 (非数据库工作区) = 148 种 DatabaseKind`。

---

## 五、跨平台构建矩阵与离线分发策略

| 构建目标平台 | UI / C++ 基线 | Java 运行时 (JDBC) | 独立 Worker & 托管 Redis | 构建说明与主要受限项 |
| :--- | :--- | :--- | :--- | :--- |
| **macOS (`arm64` / `x86_64`)** | Qt 6 + C++20 | **OpenJDK 25 `jlink`** | 全支持（Go Workers + `quesail-duckdb-worker` + 托管 `libquesail-hiredis.dylib` + `.app/Helpers`） | `.app` Bundle 严格代码签名；外挂 JAR 统一放 `~/Library/Application Support/Quesail/Quesail/components/` 防破坏签名 |
| **Windows 10/11 (`x86_64`)** | Qt 6 + C++20 | **OpenJDK 25 `jlink`** | 全支持（`.exe` Workers + `quesail-hiredis.dll`） | CI 内置 SQLite `3.51.0` amalgamation；支持 Windows Integrated ODBC 认证 |
| **Windows 7 遗留版 (`QUESAIL_WIN7`)** | **Qt 5.15 + C++17**（MinGW） | **OpenJDK 17 `jlink`** | **不支持**（`cmake/QuesailExtendedDrivers.cmake` 与 `QuesailRedis.cmake` 显式跳过；Worker 返回空资产） | 如老旧 Win7/8 缺通用 C 运行库 `ucrtbase.dll`，启动 JDBC 会提示先装 `KB2999226` 或 VC++ 2015–2022 Redistributable |
| **Linux (`x86_64` / `arm64`)** | Qt 6 + C++20 | **OpenJDK 25 `jlink`** | 支持（x86_64 含 Rocky 9 Full-OSS Portable 产物） | 依赖系统 `libpq` / `libmysqlclient` (或 `libmariadb`) / `libssh2` / `unixodbc`；提供 `AppImage`/`tar.gz`/RPM/DEB 构建路径 |

### 离线与内网分发产物结构（`scripts/bundle-offline-drivers.py` & `scripts/package-driver-components.py`）

1. **开源全免装离线包 `Quesail-<ver>-Drivers-Offline-OSS.tar.gz`**：
   包含 `LICENSE_CATALOG` 中全部 **10 个开源协议核心 JDBC JAR**（`h2`, `opengauss`, `trino`, `prestosql`, `access`, `ignite2`, `hive`, `neo4j`, `spanner`, `sqlserver`），可直接随公开 GitHub Release 发布（另提供 `Full-OSS-Portable` 将此 10 个 JAR + 托管 Redis 预置其中，但不直接打入 JRE）。
2. **6 个受许可限制的核心专有驱动**（`oracle`, `db2`, `dameng`, `kingbase`, `gaussdb`, `iris`）：
   不附带在公开 Release 压缩包中；可于客户端「工具 → 驱动与运行时」自动/自选镜像下载，或在联网机运行 `python3 scripts/bundle-offline-drivers.py fetch --include-proprietary --mirror <镜像>` 后用内网离线安装。
3. **23 个扩展托管 Maven/Cloudera JDBC 驱动**（见 `driver_packages.cpp` 的 `OceanBaseOracle`、`YashanDb`、`Snowflake`、`DatabricksSql`、`Dremio`、`H2Legacy`、`Impala` 等）：
   同样在 `driver_packages.cpp` 中锁定固定版本号、精确 URL 与 64 位十六进制 SHA-256 摘要，由客户端驱动管理器统一校验证书与哈希后下载安装。
4. **独立组件归档**：`package-driver-components.py` 自动从构建目录打出的平台压缩包：
   - `Quesail-<ver>-JRE-<platform>.tar.gz`（Win7 为 `.zip`）
   - `Quesail-<ver>-Driver-Redis-<platform>.tar.gz`
   - `Quesail-<ver>-Worker-{Mongo,Cassandra,Kafka,ZooKeeper,DuckDB,Nebula}-<platform>.{tar.gz,zip}`

---

## 六、架构综合评估与演进方向

### 当前核心优势
- **极高的「开箱即用率」与轻量主包体积**：将 40+ HTTP/TCP/WebSocket 服务直接用纯 C++/Qt 实现，PostgreSQL/MySQL 家族共用轻量 C 客户端，使得主程序零外部依赖即可支持约 80+ 种数据源与基础设施连接。
- **零 JRE 分布式/NoSQL 覆盖面广**：通过 Go / C++ 独立 Worker（MongoDB、Cassandra/ScyllaDB、Kafka、ZooKeeper、DuckDB、NebulaGraph、Azure Service Bus），彻底摆脱这些技术栈传统客户端工具需要安装巨大 JVM 或编译笨重 C++ 依赖的问题，并自带进程崩溃隔离。
- **国产信创与商业数仓全链路支持**：通过「托管 JDBC + 共享/隔离双模式 JVM + 厂商导入 + SHA-256 校验」架构，把最复杂的达梦、金仓、高斯、崖山、OceanBase Oracle、Db2、SAP HANA、Teradata、Snowflake 等纳入同一套元数据/执行框架。

### 当前局限与下一步演进建议
1. **`NativeDriverIsolationHost` 的进程外宿主落地**：目前 `driver_isolation.hpp` 已完成风险分级与接缝定义，但默认仍运行在 `in-process`。后续可针对 `HighNativeLibrary` 等级且仍在进程内运行的 Oracle OCI、SQL Server ODBC、ClickHouse C++ 等实现真正的进程外 Broker，彻底消除闭源三方 `.dll`/`.so`/`.dylib` 导致的极端进程崩溃风险。
2. **`bundle-offline-drivers.py` 与 23 个扩展 JDBC 包的脚本对齐**：目前 `bundle-offline-drivers.py` 的 `LICENSE_CATALOG` 校验清单主要覆盖 16 个核心 JDBC；若企业需要一条 CLI 命令离线拉齐包含 `Snowflake`/`Dremio`/`YashanDb` 在内的全 39 个托管 JDBC，可将扩展驱动清单同步纳入该脚本。
3. **K8s / LDAP 对本机 CLI 的弱解耦**：当前依赖本机 `kubectl` 与 `ldapsearch`；未来可在不破坏认证插件生态的前提下补充纯协议探测提示或内置精简 LDAP C 库支持。
4. **共享缓存 / 批量传输效率优化**：独立 Go/C++ Worker 与主进程之间采用 NDJSON，针对超宽表或数万行大结果集可演进为分块二进制帧（或复用类似 JDBC Bridge 的二进制协议），进一步降低 CPU 序列化开销。
