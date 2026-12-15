# 重点数据源深度回归闭环清单

遵循 [`docs/engineering-improvement-roadmap.md`](engineering-improvement-roadmap.md) Phase 5B，在保留 102+ 入口基础上，针对高频核心数据库与专用 NoSQL/消息队列收敛 5 维深度边界回归：

1. **异常中断与会话恢复**：运行中触发 `Cancellation`，确认快速退出且不污染后续同一会话的 `SELECT 1` 执行。
2. **大结果集有界截断**：验证 `QueryLimits::maxRows` 严格截断并准确标记 `QueryResult::truncated = true`。
3. **LOB / 超大单元格有界保护**：验证超长 `TEXT`/`BLOB`/`CLOB`/JSON 文档遵守 `maxCellBytes`，标记 `cellTruncated = true`，且多字节 UTF-8 不出现断裂替身字符（`U+FFFD`）。
4. **特殊类型与精确编码**：覆盖 64 位整数边界（`±9007199254740993`）、`NULL` 与空串 `""` 区分、CJK/Emoji Unicode 与二进制字节往返。
5. **只读与权限边界**：只读连接拦截写操作；HTTP 401/403 鉴权失败返回清晰错误；高危无过滤 `DELETE`/`DROP` 触发 `QuerySafety` 拦截。

> [!IMPORTANT]
> **安全约定（零自动连库 / 零硬编码密码）**
> 测试套 [`tests/priority_datasources_regression_test.cpp`](../tests/priority_datasources_regression_test.cpp) 严禁自动连接本机或 Docker 中的用户数据库，也不在源码或脚本中存放任何真实口令。离线/环回边界默认必跑；真实容器/实例槽位仅在显式配置 `QUESAIL_LIVE_<DRIVER>_PORT` 等环境变量后触发，未配置时安全 `QSKIP`。

## 11 类重点数据源矩阵

| 数据源 | 离线 / 环回确定性用例 | 真实实例可选槽位 | 环境变量开关（必填） | 既有专项套件 |
| --- | --- | --- | --- | --- |
| **PostgreSQL** | `priorityDialectSafetyAndEditBoundaries` | `livePostgreSqlBoundaries` | `QUESAIL_LIVE_PG_PORT` (+ `_USER`/`_PASSWORD`/`_DB`) | `quesail-postgres` |
| **MySQL** | `priorityDialectSafetyAndEditBoundaries` | `liveMySqlBoundaries` | `QUESAIL_LIVE_MYSQL_PORT` | `quesail-mysql-schema` |
| **Oracle** | `priorityDialectSafetyAndEditBoundaries` | `liveOracleBoundaries` | `QUESAIL_LIVE_ORACLE_PORT` | `quesail-oracle` |
| **SQL Server** | `priorityDialectSafetyAndEditBoundaries` | `liveSqlServerBoundaries` | `QUESAIL_LIVE_MSSQL_PORT` | `quesail-native-drivers` |
| **达梦 DM8** | `priorityDialectSafetyAndEditBoundaries` | `liveDamengBoundaries` | `QUESAIL_LIVE_DAMENG_PORT` | `quesail-native-drivers` |
| **人大金仓 KingbaseES** | `priorityDialectSafetyAndEditBoundaries` | `liveKingbaseBoundaries` | `QUESAIL_LIVE_KINGBASE_PORT` | `quesail-schema-compare` / `quesail-routines` |
| **OceanBase** | `priorityDialectSafetyAndEditBoundaries` | `liveOceanBaseBoundaries` | `QUESAIL_LIVE_OCEANBASE_PORT` (`_MODE=mysql\|oracle`) | `quesail-agent` / `quesail-routines` |
| **ClickHouse** | `clickHouseBoundariesAndSafeCatalogSettings` | `liveClickHouseBoundaries` | `QUESAIL_LIVE_CLICKHOUSE_PORT` | `quesail-priority-datasources` |
| **Redis** | `priorityDialectSafetyAndEditBoundaries` | `liveRedisBoundaries` | `QUESAIL_LIVE_REDIS_PORT` | `quesail-native-drivers` |
| **Elasticsearch** | `elasticsearchHttpLoopbackBoundaryRegression` | `liveElasticsearchBoundaries` | `QUESAIL_LIVE_ES_PORT` | `quesail-priority-datasources` |
| **Kafka** | `priorityDialectSafetyAndEditBoundaries` | `liveKafkaBoundaries` | `QUESAIL_LIVE_KAFKA_PORT` | `quesail-native-drivers` |

> 注：本地嵌入式/分析型基线还通过 `sqliteAndDuckDbBoundedResultsLobCancellation`（使用临时目录销毁式夹具）持续验证。

## 执行方式

```bash
# 查看 11 类数据源矩阵与当前环境变量就绪状态
python3 scripts/run-priority-live-regression.py --inventory

# 在 CTest / CI 中运行离线与环回确定性回归（以及已启用环境变量的真实实例槽位）
QT_QPA_PLATFORM=offscreen ctest --test-dir build --output-on-failure -R "^quesail-priority-datasources$"

# 只跑全量（离线 + 显式配置了 QUESAIL_LIVE_* 的真实容器实例）
python3 scripts/run-priority-live-regression.py --run --live --build-dir build
```

## 实测容器回归记录（Phase 5B Live Pass）

> [!NOTE]
> 所有真实容器验证均使用临时一次性容器（`127.0.0.1` 随机回环端口 + 运行时随机凭据），测试结束后通过 `try...finally` 立即销毁，不连接任何本机已有容器或用户库。

### 已实测通过的 6 类容器引擎

| 数据源 | 一次性容器镜像 / 驱动路径 | 本轮实测验证点 | 状态 |
| --- | --- | --- | --- |
| **PostgreSQL** | `postgres:18` (`libpq`) | 行数截断、文本/BYTEA 单元格截断、多字节 UTF-8 截断无 `U+FFFD`、64 位整数/NULL/中文、只读事务拦截、错误口令拒连、运行中 `pg_sleep` 取消后同会话 `SELECT 1` 恢复 | 通过 |
| **MySQL** | `mysql:8.4.11` (`libmysqlclient`) | 行数截断、TEXT/BLOB 单元格截断、多字节 UTF-8 截断无 `U+FFFD`、64 位整数/NULL/中文、只读会话拦截、错误口令拒连、中断后重连恢复 `SELECT 1` | 通过 |
| **SQL Server** | `mcr.microsoft.com/mssql/server:2022-latest` (`ODBC Driver 18`) | 行数截断、`NVARCHAR(MAX)`/`VARBINARY(MAX)` 单元格截断、64 位整数/NULL/中文、客户端 `readOnly` 拒连约定（要求服务端只读账号）、错误口令拒连、`WAITFOR DELAY` 取消与同会话 `SELECT 1` 恢复 | 通过 |
| **ClickHouse** | `clickhouse/clickhouse-server:25.8` (`clickhouse-cpp`，需 `-DQUESAIL_WITH_CLICKHOUSE=ON`) | 行数截断、ASCII/多字节 UTF-8 截断无 `U+FFFD`、64 位整数/Emoji/NULL、客户端 `readOnly` 拒连约定、服务端 `readonly=1` 只读账号拦截 DDL、错误口令拒连 | 通过 |
| **Redis** | `redis:7-alpine` (`hiredis`) | 长字符串与多字节 UTF-8 `maxCellBytes` 截断保持字符串类型且无 `U+FFFD`、只读连接拦截 `DEL`、错误口令拒连 | 通过 |
| **Elasticsearch** | `elasticsearch:8.11.3`（HTTP + Basic Auth） | `info` / `indices` / `createIndex` / `mapping` / `search` / `deleteIndex` 全链路、只读连接拦截写索引、错误口令 HTTP 401 拒连 | 通过 |

### 本轮未实测 / 延后的 5 类引擎（诚实标注原因）

| 数据源 | 离线/环回覆盖 | 延后原因 |
| --- | --- | --- |
| **Oracle** | `priorityDialectSafetyAndEditBoundaries` | 本机未安装 Oracle Instant Client (`libclntsh`) 或外部 JDBC Thin JAR，依赖环境前置准备 |
| **达梦 DM8** | `priorityDialectSafetyAndEditBoundaries` | 依赖外部厂商 JDBC JAR 与专用容器启动环境 |
| **人大金仓 KingbaseES** | `priorityDialectSafetyAndEditBoundaries` | 依赖外部厂商 JDBC JAR 与未预缓存的镜像 |
| **OceanBase** | `priorityDialectSafetyAndEditBoundaries` | 单体容器冷启动耗时长且内存占用高（>90s），本轮延后以避免影响宿主资源 |
| **Kafka** | `priorityDialectSafetyAndEditBoundaries` | 本轮构建未配置 `QUESAIL_RDKAFKA_ROOT`（未编入 `librdkafka`） |

### 本轮实测暴露并修复的问题

1. **PostgreSQL 取消查询后同会话恢复失败**：`PostgresDatabase::executeBound` 在 `cancel->load()` 触发 `PQcancel` 后未排空残留的 `PGresult`，导致同一会话后续 `SELECT 1` 报 `another command is already in progress`；已在取消分支加入有界 `PQgetResult` 排空循环，使会话恢复至 `PQTRANS_IDLE`。
2. **多字节 UTF-8 截断边界断裂（`U+FFFD`）**：在 `ClientCodec` 新增 `isUtf8()` 与公共 `snapUtf8TruncateLength`，统一修复 `Collector::text`（SQLite/PG/MySQL 等）、`ClickHouse` 和 `Redis` 在 `maxCellBytes` 切中多字节 UTF-8 字符时出现 `U+FFFD` 或退化为二进制的问题，并在 `HttpServices` / `SqlServerDatabase` 补齐 UTF-16 高代理对边界保护。
3. **跨引擎只读与截断契约对齐**：修正 `tests/priority_datasources_regression_test.cpp` 中把带 `… [已截断]` 后缀的文本列按 64 字节裸二进制断言的误判，补充对 ClickHouse / SQL Server 显式拒接客户端 `readOnly`（要求服务端授权只读账号）与 MySQL 断链中断后的重连恢复校验，并修正 SQL Server 取消测试语句为单语句 `WAITFOR DELAY '00:00:05'`。
