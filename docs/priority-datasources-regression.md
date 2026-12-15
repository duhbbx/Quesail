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
