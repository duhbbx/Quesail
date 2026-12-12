# Quesail 0.59.40

Upgraded V2.0 + V3.0 Task-Centric Heterogeneous Database Migration Workbench delivering end-to-end preflight assessment, ordered S1–S8 task orchestration, resilient multi-threaded data transfer, interactive DDL diffing, AI-assisted routine repair, post-migration verification, and multi-format reporting:

- **Task-Centric Lifecycle, S1–S8 Step Chain & Archiving**: Persists credential-free migration tasks with ordered `S1`–`S8` execution steps (`S1` Source Portrait, `S2` Target Portrait, `S3` Pre-Check, `S4` Object Definitions, `S5` Data Migration, `S6` Post-Constraints, `S7` Post-Verify, `S8` Summary Report), task switching, archiving, and structured log filtering by step, severity, and object.
- **Source & Target Portraits with 9-Dimension Pre-Checks**: Collects source portraits (engine version, charset, top tables, LOB/partitioned/keyless/triggered tables, circular FKs) alongside target capacity portraits using configurable 1.3x index/storage overhead estimation, and runs 9 preflight checks (connection, permissions, charset, capacity, version, tablespace, name conflicts, circular FKs, and keyless tables) with searchable non-editable schema selectors and target schema auto-creation.
- **Circular-FK Resolution via Split DDL (`S4-a`..`S4-e` / `S6`)**: Splits table DDL into base structure (`S4-a`), primary keys (`S4-b`), and deferred unique/normal indexes, check/unique constraints, and foreign keys (`S6`) with optional trigger disabling during load so circular foreign-key graphs migrate without dependency deadlocks.
- **Configurable Column-Length Expansion & Over-Limit Promotion**: Supports global multipliers (`1.5x`, `2.0x`, `3.0x`), `CHAR` to `VARCHAR` widening, per-column length overrides, and automatic promotion of over-limit columns to target large text types (`LONGTEXT`, `NVARCHAR(MAX)`, `CLOB`, `TEXT`).
- **Dual-Pane `SqlEditor` DDL Diff, Online Edit & SQL Preview**: Compares source and converted target DDL side-by-side in dual `SqlEditor` panes with LCS diff highlights, inline DDL editing, column-mapping inspection, and live `SELECT`/`INSERT`/`UPSERT` SQL preview across full-object selection and conflict policies.
- **Multi-Threaded S5 Workers, Slicing, Checkpoints & Single-Table Re-Migration**: Executes S5 table loads across configurable worker threads (`workerThreads`) with recordset slicing, rate throttling, durable pause/resume checkpoints, and single-table `DELETE`/`TRUNCATE` re-migration without affecting other tables.
- **Pending Error Queue, AI Routine Rewrite & Iterative Compile Repair**: Captures structured step/phase errors for inline editing, failed-SQL export, and batch retry, and pairs cross-dialect AI routine conversion with iterative target compile-error repair.
- **Post-Migration Verification, Webhook Notifications & PDF/CSV Reports**: Verifies object counts, per-table row counts, routine compilation status, sampled row diffs, and target foreign-key integrity (`foreignKeyChecks`), dispatches credential-free webhook notifications on complete/failure/pause, and exports assessment and summary reports to A4 PDF and CSV.

### SQL dialects

- PostgreSQL recognizes standalone `ANALYZE`, `ANALYSE`, and `CHECKPOINT`. Statistics targets and versioned options are retained in the intermediate model. `ALTER TABLE … ADD CONSTRAINT … NOT VALID` preserves deferred validation for check and foreign-key constraints.
- MySQL 8.0.19 and later can parse generic `ALTER CONSTRAINT` enforcement and `DROP CONSTRAINT` alongside the existing check-specific forms.
- Oracle and Dameng DM8 accept table-wide trigger enablement and disablement, and named constraint renaming. SQL Server accepts named trigger lists and `ALL` in its table alteration form.

## 简体中文

全面升级异构数据库迁移工作台 V2.0 + V3.0，构建以任务生命周期为核心，贯通 S1–S8 有序步骤链、并发数据迁移、交互式 DDL 对比、AI 过程代码修复、迁移后核验与报告导出的端到端迁移工作流：

- **任务全生命周期管理、S1–S8 步骤链与归档**：持久化无凭据迁移任务记录与 `S1`–`S8` 有序步骤链（`S1` 源库画像、`S2` 目标库画像、`S3` 迁前预检、`S4` 对象定义、`S5` 数据迁移、`S6` 索引与约束重建、`S7` 结果核验、`S8` 总结报告），支持任务切换、归档以及按步骤、级别与对象过滤结构化日志。
- **源/目标库画像、1.3x 空间估算与 9 项迁前预检**：自动生成源库画像（引擎版本、字符集、大表/LOB/分区/无主键/触发器表及外键循环依赖）与基于 1.3 倍索引冗余系数的目标容量画像；执行 9 维度迁前预检（连通性、权限、字符集、容量、版本、表空间、重名冲突、外键循环依赖、无主键表），并提供可搜索不可编辑 Schema 下拉与自动建库。
- **基于拆分 DDL（`S4-a`..`S4-e` / `S6`）的外键循环解耦**：将建表语句拆分为基础表结构（`S4-a`）、主键约束（`S4-b`）与延后重建的唯一/普通索引、约束及外键（`S6`），并支持数据导入期间自动禁用目标表触发器，彻底解决表间循环外键导致的创建死锁。
- **可配置字段长度放大与超限自动升级**：支持 `1.5x`、`2.0x`、`3.0x` 字符长度倍率放大、`CHAR` 转 `VARCHAR`、单列显式长度覆盖，以及超限字段自动升级为目标方言大文本类型（`LONGTEXT`、`NVARCHAR(MAX)`、`CLOB`、`TEXT`）。
- **双栏 `SqlEditor` DDL 差异对比、在线编辑与 SQL 预览**：在双栏 `SqlEditor` 中并排展示源库与目标库 DDL 及逐行 LCS 差异高亮，支持在线修改 DDL、字段映射审阅及跨冲突策略的 `SELECT`/`INSERT`/`UPSERT` SQL 实时预览。
- **S5 多线程并发迁移、分片、断点续传与单表清空重迁**：支持可配置工作线程数（`workerThreads`）并发迁移表数据，结合记录集分片、速率限流、持久化暂停/恢复检查点以及单表 `DELETE`/`TRUNCATE` 独立重迁（不影响其余已完成表）。
- **待处理错误队列、AI 过程对象转换与编译错误迭代修复**：按步骤与错误分类归集失败对象，支持内联修改、导出失败 SQL 与批量重试，并提供融合调用上下文和目标编译报错驱动的多轮 AI 例程自动修复。
- **迁移后一致性校验、Webhook 通知与 PDF / CSV 报告**：自动核验对象数量、逐表行数、过程对象编译状态、主键抽样数据比对及目标外键完整性（`foreignKeyChecks`），支持任务完成/失败/暂停时发送无凭据 Webhook 通知，并导出原生 A4 PDF 与 CSV 报告。

### SQL 方言

- PostgreSQL 支持独立的 `ANALYZE`、`ANALYSE` 和 `CHECKPOINT`，IR 保留统计对象、列清单及版本化选项。添加检查约束和外键时支持 `NOT VALID`。
- MySQL 从 8.0.19 起支持按名称修改和删除约束，IR 保留通用约束语法。
- Oracle 和达梦 DM8 支持启用或禁用整张表的触发器，也支持重命名表约束。SQL Server 的 `ALTER TABLE` 支持按名称或使用 `ALL` 批量启停触发器。
