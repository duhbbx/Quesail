# Quesail 0.59.66

## 新增与增强功能

- **MongoDB 结果全页 JSON 视图**：查询结果工具栏新增「表格视图 / 文档视图 / JSON 视图」切换条，支持 Relaxed（缩进/紧凑）、Canonical（严格扩展 JSON）、Mongo Shell 风格与 NDJSON 格式切换、一键复制当前页 JSON，以及大结果安全截断提示。
- **执行计划语句类型扩展**：`supportsExplainStatement` 与计划读取逻辑扩展支持更多可执行计划语句（PostgreSQL/openGauss 的 `TABLE` / `VALUES` / `CREATE TABLE` / `CREATE MATERIALIZED` / `EXECUTE`，CockroachDB/Phoenix 的 `UPSERT`，DuckDB/Oracle/Trino 的 `CREATE TABLE` / `CREATE MATERIALIZED` 等）。
- **StarRocks / Doris / Trino 跨 Catalog 自动补全**：`extractQualifiedCompletionPrefix` 与编辑器补全管线支持多段限定前缀（如 `catalog.` 与 `catalog.db.`），补全目标 Catalog 下的数据库与表/视图对象。
- **Kafka Topic 创建工作流**：新增 `create_topic` 命令解析（支持分区数、副本因子、Topic 参数校验与二次确认）、基于 `librdkafka` 的 `CreateTopics` 管理执行以及导航树「新建 Topic」交互弹窗。
- **数据库/Schema 同构拷贝流程**：数据库与 Schema 右键菜单新增「拷贝数据库」操作，经由 `validateDatabaseCopyPlan` 参数校验后预填数据传输向导的源/目标选择并启动拷贝配置。
- **Oracle 快速与定时 `expdp` 备份**：补充 `buildOracleExpdpArguments` 参数构造（支持 `COMPRESSION=ALL`、`PARALLEL`、`FLASHBACK_TIME` 及参数安全校验，绝不将密码写入命令行参数），并在快速备份与快捷自动化中接入 Oracle 支持。

## 缺陷修复与回归测试

- **Oracle 11g 层级查询 `ROWNUM` 包装绕过**：识别包含 `CONNECT BY` / `START WITH` 的 Oracle/达梦/崖山层次查询语句，在预览限制与工具包装中绕过外层 `ROWNUM` 嵌套以避免 `ORA-00976` / 层次语法报错。
- **Redis Key 搜索完整性修复**：带模式或内容过滤条件扫描时提高单次 `SCAN COUNT` 提示（500 vs 64）与最大空页预算（32 vs 4），驱动层支持多轮自动续扫并在命中非空页时重置空页计数。
- **Oracle `CLOB` 分块读取与大文本 SQL 导出**：新增 `readBoundedClobChunks` 统一分块读取大文本 `CLOB` 并控制上限；Oracle/崖山 `INSERT SQL` 导出遇到超过 3500 字节文本时按 UTF-8 与代理对边界自动拆分为 `TO_CLOB('...') || TO_CLOB('...')` 拼接。
- **HighGo / PostgreSQL 部分索引 `WHERE` 谓词保留**：索引定义解析跳过 `INCLUDE (...)`、`WITH (...)` 与 `TABLESPACE ...` 子句以准确提取部分索引 `WHERE` 条件，并在系统目录查询中通过 `pg_get_expr(i.indpred, i.indrelid)` 提供兜底谓词。
- **ClickHouse `Float32` 精确过滤**：网格编辑参数绑定与快捷过滤针对 `Float32` / `Nullable(Float32)` 显式生成 `toFloat32(...)` / `CAST(toFloat32OrNull(...), ...)`，消除 64 位浮点转换精度偏差。
- **Greenplum / Cloudberry / HighGo `search_path` 顺序修复**：通过 `postgresSchemaSearchPathSql` 统一生成仅包含目标 Schema 的 `SET search_path TO "<schema>"`（不再在用户 Schema 后强制追加 `pg_catalog`），避免局部物化视图与源码查询覆盖用户表命名空间。
- **自动化回归测试**：在 `workbench_regression_test` 新增 `testSprintPFeatures` 与 `testSprintPBugFixesAndRegressions`，覆盖上述全部新增能力与修复场景。
