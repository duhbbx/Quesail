# Top-20 主流数据库实库回归矩阵

本文档说明 Quesail **Top-20 主流数据库自动化实库回归矩阵** 的组成、环境变量约定、本地 Docker 启动方式、国产/商业库自托管 Runner 配置以及 CI 评分卡解读方法。

## 1. 文件清单

- 测试主体：`tests/top20_live_regression_test.cpp`（QtTest 无头目标 `quesail-top20-live-regression-tests`）
- 扩展实库验证：`tests/extended_live_regression_test.cpp`（QtTest 无头目标 `quesail-extended-live-regression-tests`）
- 容器编排：`deploy/docker/docker-compose.top20-live.yml`（Docker Compose v2 `profiles`: `core` / `extended` / `olap` / `mq` / `all`）
- 执行脚本：`scripts/run-top20-live-regression.py`（拉起服务、等待 TCP 就绪、运行测试并生成 JSON / Markdown 评分卡）
- CI 工作流：`.github/workflows/live-top20-regression.yml`（支持手动 `workflow_dispatch` 与每周定时回归 `0 4 * * 0`）

## 2. Top-20 引擎矩阵

| # | 引擎 | KindKey | 分层 (Tier) | 类别 | 环境变量前缀 | 默认端口 | Compose 端口 |
|---:|---|---|---|---|---|---:|---:|
| 1 | SQLite | `sqlite` | `embedded` | 嵌入式 SQL | `QUESAIL_LIVE_SQLITE` | - | - |
| 2 | DuckDB | `duckdb` | `embedded` | 嵌入式 SQL | `QUESAIL_LIVE_DUCKDB` | - | - |
| 3 | MySQL | `mysql` | `core` | 关系型 SQL | `QUESAIL_LIVE_MYSQL` | 3306 | 33106 |
| 4 | PostgreSQL | `postgres` | `core` | 关系型 SQL | `QUESAIL_LIVE_PG` | 5432 | 54432 |
| 5 | Oracle | `oracle` | `external` | 关系型 SQL | `QUESAIL_LIVE_ORACLE` | 1521 | - |
| 6 | SQLServer | `sqlserver` | `extended` | 关系型 SQL | `QUESAIL_LIVE_SQLSERVER`（兼容 `QUESAIL_LIVE_MSSQL`） | 1433 | 14433 |
| 7 | Dameng (达梦 DM8) | `dameng` | `external` | 关系型 SQL | `QUESAIL_LIVE_DAMENG` | 5236 | - |
| 8 | Kingbase (金仓) | `kingbase` | `external` | 关系型 SQL | `QUESAIL_LIVE_KINGBASE` | 54321 | - |
| 9 | OceanBase | `oceanbase` | `external` | 关系型 SQL | `QUESAIL_LIVE_OB`（兼容 `QUESAIL_LIVE_OCEANBASE`） | 2881 | - |
| 10 | ClickHouse | `clickhouse` | `core` | OLAP SQL | `QUESAIL_LIVE_CLICKHOUSE` | 9000 | 19000 / 18123 |
| 11 | Doris | `doris` | `olap` | OLAP SQL | `QUESAIL_LIVE_DORIS` | 9030 | 39030 |
| 12 | Redis | `redis` | `core` | NoSQL KV | `QUESAIL_LIVE_REDIS` | 6379 | 16379 |
| 13 | MongoDb | `mongodb` | `core` | NoSQL 文档 | `QUESAIL_LIVE_MONGO` | 27017 | 27117 |
| 14 | Elasticsearch | `elasticsearch` | `extended` | NoSQL 搜索 | `QUESAIL_LIVE_ES` | 9200 | 19200 |
| 15 | MariaDB | `mariadb` | `core` | 关系型 SQL | `QUESAIL_LIVE_MARIADB` | 3306 | 33107 |
| 16 | TiDB | `tidb` | `olap` | 关系型 SQL | `QUESAIL_LIVE_TIDB` | 4000 | 34000 |
| 17 | StarRocks | `starrocks` | `olap` | OLAP SQL | `QUESAIL_LIVE_STARROCKS` | 9030 | - |
| 18 | OpenGauss | `opengauss` | `olap` | 关系型 SQL | `QUESAIL_LIVE_OPENGAUSS` | 5432 | 55432 |
| 19 | Cassandra | `cassandra` | `extended` | NoSQL 宽列 | `QUESAIL_LIVE_CASSANDRA` | 9042 | 19042 |
| 20 | Neo4j | `neo4j` | `extended` | NoSQL 图 | `QUESAIL_LIVE_NEO4J` | 7687 | 17687 |

> 提示：SQLite 使用 `QTemporaryDir` 中的临时库，**每次必跑且永不跳过**；DuckDB 若当前构建包含驱动且能正常打开临时文件则会执行，否则输出诊断并 `QSKIP`。

## 3. 环境变量约定

每个网络引擎使用统一后缀：

- `<PREFIX>_HOST`：主机地址（默认 `127.0.0.1`）
- `<PREFIX>_PORT`：端口号（**必填且为 `1..65535`**，缺失或非法会安全 `QSKIP`）
- `<PREFIX>_USER`：用户名
- `<PREFIX>_PASSWORD`：密码（严禁写入仓库、日志、测试报告或 profile）
- `<PREFIX>_DB`：默认数据库名
- `<PREFIX>_SCHEMA`：默认 Schema（如 Oracle/达梦/PG）
- `<PREFIX>_JAR`：JDBC 驱动 JAR 路径（如达梦、金仓、openGauss、Neo4j）
- `<PREFIX>_TLS`：设为 `1` 时启用 TLS
- `QUESAIL_LIVE_OB_MODE`：设为 `oracle` 可将 OceanBase 切换至 Oracle 兼容模式（`DatabaseKind::OceanBaseOracle`）
- `QUESAIL_LIVE_SKIP_ENGINES`：逗号分隔的跳过列表（支持引擎名或 `kindKey`，对 SQLite 无效）
- `QUESAIL_TOP20_REPORT_JSON`：JSON 评分卡输出路径（支持按 `kindKey` 增量更新）

## 4. 验证覆盖内容

### 关系型 / OLAP SQL 引擎（15 个）
1. `connectionTestProbe(kind)` 连通性探测
2. `serverVersion()` 非空校验
3. 创建隔离临时表并通过 `QScopeGuard` 确保退出时 `DROP TABLE`
4. `INSERT`（含 `NULL` 与空串）/ `SELECT` / `UPDATE` / `DELETE` 往返校验（ClickHouse 使用 MergeTree 适配套餐）
5. 事务 `Begin` / `Rollback` / `Commit` 校验（仅在支持标准 ACID 事务的引擎上执行）
6. 客户端 `computeDatasetProfile()` + 服务端 `buildServerProfilePlan()` / `mergeServerProfileBatchResult()` 精确画像往返校验
7. 预置取消标记 `Cancellation` 响应检查

### NoSQL 引擎（5 个）
- **Redis**：`PING`、`serverVersion`、`SET` / `GET` / `DEL` 清理闭环
- **MongoDB**：`{"ping":1}`、`insert` / `find` / `delete` + `drop` 清理闭环
- **Elasticsearch**：`info`、`createIndex` / `indices` 获取 UUID / `indexDocument` / `getDocument` / `deleteDocument` + `deleteIndex` 清理闭环
- **Cassandra**：`system.local` 探测、临时 keyspace/table 创建、`INSERT` / `SELECT` / `DELETE` + `DROP KEYSPACE` 清理闭环
- **Neo4j**：`RETURN 1` 探测、Cypher `CREATE` / `MATCH` / `DELETE` + `DETACH DELETE` 清理闭环

## 5. 本地 Docker 运行命令

```bash
# 查看 Top-20 引擎清单与端口分配
python3 scripts/run-top20-live-regression.py --list-engines

# 仅跑离线契约 + 本地嵌入式引擎（SQLite / DuckDB）
python3 scripts/run-top20-live-regression.py --build-dir build --tier embedded --ci-gate

# 自动拉起 core 层容器并跑完后清理
python3 scripts/run-top20-live-regression.py \
  --build-dir build \
  --tier core \
  --compose-up \
  --compose-down \
  --wait-seconds 90 \
  --report-json build/top20-live-report.json \
  --report-md build/top20-live-report.md \
  --ci-gate

# 指定连接环境变量文件并选择单个/多个引擎
python3 scripts/run-top20-live-regression.py \
  --build-dir build \
  --engines mysql,postgres,redis \
  --env-file /path/to/local-live.env

# 同步执行仓库既有 ctest -L live-db 回归集
python3 scripts/run-top20-live-regression.py \
  --build-dir build \
  --tier core \
  --compose-up \
  --compose-down \
  --include-existing-live-ctest
```

> 安全说明：`docker-compose.top20-live.yml` 中所有 `${VAR:-...}` 默认口令仅为仅绑定 `127.0.0.1` 的临时测试值，切勿用于任何生产或公网环境。

## 6. 国产 / 商业库自托管 Runner 配置

Oracle、达梦 DM8、金仓 KingbaseES、OceanBase、StarRocks 以及独立部署的 Doris / openGauss 推荐通过受控内网实例或 GitHub Self-Hosted Runner 接入：

1. 在隔离测试网段部署目标实例，创建**最小权限测试账号**（仅允许在专用测试 schema 创建/删除临时表）。
2. 将 JDBC 驱动 JAR（如 `DmJdbcDriver18.jar`、`kingbase8.jar`、`opengauss-jdbc.jar`）放到 runner 只读目录并记录路径。
3. 在 GitHub Repository / Environment Secrets 中配置对应的 `QUESAIL_LIVE_<PREFIX>_{HOST,PORT,USER,PASSWORD,DB,SCHEMA,JAR}` 变量，**不要**把凭证写入仓库或 workflow 明文。
4. 通过 `Actions -> Top-20 Live-DB Regression Matrix -> Run workflow` 触发指定 `tier` 或 `engines` 子集；未配置凭证的外部引擎会自动 `SKIP` 并记录原因，不会污染基础 CI。

## 7. CI 评分卡解读

工作流运行结束后会在 **Step Summary** 中输出 Markdown 评分卡，同时上传 `top20-live-report.json` 与 `top20-live-report.md` artifact：

- **PASS**：连通性探测、版本读取、CRUD 闭环、SQL 画像往返与取消令牌检查均通过。
- **SKIP**：未设置 `<PREFIX>_PORT`、被 `QUESAIL_LIVE_SKIP_ENGINES` 排除，或当前构建未编译对应驱动（如 DuckDB/JDBC 驱动未启用）。
- **FAIL**：已连接但在探测、DDL/DML、事务、画像或清理阶段发生断言失败/异常。
- **`--ci-gate` 规则**：只要存在任意 `FAIL`，或被显式要求运行的引擎（`--engines` 列表、`embedded` 下的 SQLite、`--compose-up` 拉起的所有 Compose 服务）不是 `PASS`，脚本将返回非零退出码阻断流水线。

## 8. 扩展实库验证钩子（`extended_live_regression_test.cpp`）

除 Top-20 基础 CRUD/画像矩阵外，`tests/extended_live_regression_test.cpp` 覆盖以下高价值扩展场景（未配置对应 `QUESAIL_LIVE_*_PORT` 时自动 `QSKIP`，绝不自动连接用户数据库，且绝不记录明文密码）：

| 场景 | 环境变量前缀 | Compose Profile / 端口 | 验证内容 |
|---|---|---|---|
| **GaussDB（含 M 兼容模式与多版本 JAR）** | `QUESAIL_LIVE_GAUSSDB` | 外部自托管（默认 `8000`） | `SELECT version()`、`SHOW sql_compatibility;`（接受 `A` / `B` / `C` / `PG` / `M`）、`QUESAIL_LIVE_GAUSSDB_JAR` 多变体驱动路径校验及 SM3 认证诊断契约 |
| **ClickHouse ALTER 生命周期** | `QUESAIL_LIVE_CLICKHOUSE` | `core`（`19000` / `18123`） | 临时 `MergeTree` 表 `CREATE` → `ALTER ADD/MODIFY/COMMENT COLUMN` → `MODIFY TTL` → 元数据回读 → `DROP` |
| **Doris / StarRocks ALTER 生命周期** | `QUESAIL_LIVE_DORIS` / `QUESAIL_LIVE_STARROCKS` | `olap`（Doris `39030`；StarRocks 外置 `9030`） | 临时表 `CREATE` → `ALTER ADD/MODIFY COLUMN` 及注释修改 → `SHOW FULL COLUMNS` 回读 → `DROP` |
| **Kafka（KRaft）深层操作** | `QUESAIL_LIVE_KAFKA` | `mq`（`19092`） | 集群 `status` 与 `topics` 列表探测，以及命令构造器契约（含 `resetOffset` 规范） |
| **RabbitMQ 深层操作** | `QUESAIL_LIVE_RABBITMQ` | `mq`（HTTP Management `15672` / AMQP `25672`） | 管理 API `overview` 与 `vhosts` 探测，以及拓扑查询 / `replayDlq` 命令构造契约 |
| **RocketMQ 深层操作** | `QUESAIL_LIVE_ROCKETMQ` | 外部自托管（默认 `9876`） | DLQ 查询/重放（`replayDlq`）、消息轨迹与 `resetOffsetByTime` 命令构造契约 |
| **SQLite SSH Python3 回退验证** | `QUESAIL_LIVE_SQLITE_SSH` | 本地 `python3`（无网络依赖） | 临时 SQLite 文件通过 `python3 -c` 执行 `sqlite3` SQL/JSON 往返验证，并校验 `normalizeRemoteSqlitePathOverSsh()` 路径规范化 |

运行示例：

```bash
# 查看扩展钩子清单
python3 scripts/run-top20-live-regression.py --list-extended-hooks

# 拉起 Kafka (KRaft) + RabbitMQ 并运行扩展实库测试
python3 scripts/run-top20-live-regression.py \
  --build-dir build \
  --tier mq \
  --compose-up \
  --compose-down \
  --include-extended-live

# 在已有核心/OLAP 服务上追加执行扩展实库验证
python3 scripts/run-top20-live-regression.py \
  --build-dir build \
  --tier olap \
  --compose-up \
  --compose-down \
  --include-extended-live
```
