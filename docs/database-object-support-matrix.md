# 数据库对象支持与代码核查矩阵

本文档逐一盘点 MySQL 系（11 款）、SQL Server（1 款）、PostgreSQL 系（18 款）**合计 30 款关系型数据库**（另附 Oracle / OceanBase / 达梦 / 崖山对照参考）各自真实支持的核心对象种类与数量，并记录 Quesail 在 **`0.59.37` 完成 P0 + P1 + P2 全量补齐后**的代码核查状态。

---

## 文档说明、核查方法与图例

### 1. 代码核查入口

- **目录树与对象加载**：`src/core/catalog.cpp`、`src/core/extended_objects.cpp`、`src/core/jdbc_catalog.cpp`、`apps/desktop/navigation_pane.cpp`
- **右键菜单与交互入口**：`include/quesail/node_actions.hpp`、`include/quesail/extended_objects.hpp`、`apps/desktop/navigation_actions.cpp`、`apps/desktop/quick_entries.cpp`
- **通用对象管理（属性、重命名、编译、级联删除、批量 SQL）**：`src/core/object_management.cpp`
- **对象依赖关系与有向依赖图**：`src/core/object_dependencies.cpp`
- **表设计与表内子对象（字段/索引/外键/检查约束）**：`include/quesail/table_design.hpp`、`src/core/table_design.cpp`
- **视图、物化视图、例程与触发器源码设计**：`src/core/source_design.cpp`、`src/core/view_design.cpp`、`src/core/routine_design.cpp`、`src/core/trigger_design.cpp`
- **序列与程序包**：`src/core/sequence_design.cpp`、`src/core/package_design.cpp`
- **表空间、事件、定时作业与账号权限**：`src/core/tablespaces.cpp`、`src/core/mysql_event_design.cpp`、`apps/desktop/mysql_event_dialog.cpp`、`src/core/scheduled_jobs.cpp`、`src/core/scheduled_jobs_vendor.cpp`、`src/core/server_accounts.cpp`
- **库下对象搜索**：`apps/desktop/database_tools.cpp`、`src/core/database_search_metadata.cpp`

### 2. 图例说明

- `原生支持` / `受限 / 分版本` / `不支持`：真实数据库内核实际支持情况。
- `✅ 已完整支持`：左侧导航树目录 + 对象列表/详情/定义 + 创建模板/管理器/删除（含级联与启停开关）均已在代码打通。
- `🟡 独立入口 / 部分支持`：已有功能但属特定限制或只读属性（如 MariaDB 表空间）。
- `➖ 不适用`：真实数据库本身不支持（或分布式分片架构明确禁用），Quesail 已正确屏蔽。

---

## 一、MySQL 家族（11 款数据库）

MySQL 家族以“Database 即 Schema”的单层命名空间为主。核查覆盖 `Database`、`Table`、`表子对象(字段/索引/FK/Check)`、`View`、`Materialized View`、`Function`、`Procedure`、`Trigger`、`Sequence`、`Package`、`Synonym`、`Event`、`Tablespace`、`Users/Roles` 及引擎特有对象：

| 数据库 (`DatabaseKind`) | 底层引擎说明 | DB / Table / 子对象 | View | Materialized View | Function | Procedure | Trigger | Sequence | Package | Synonym | Event | Tablespace | Users / Roles | 引擎特有对象 | 真实 / Quesail (`0.59.37`) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **MySQL** (`MySQL`) | 原生 MySQL（8.0+ / HeatWave） | 原生 `✅` | 原生 `✅` | 分版本(HeatWave) `✅` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 原生 `✅` | 原生 `✅` | InnoDB 表空间传输 `✅` | 11 / 11 `✅` |
| **自定义 MySQL** (`CustomMySql`) | 用户自选 MySQL 兼容实例 | 原生 `✅` | 原生 `✅` | 分版本(HeatWave) `✅` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 原生 `✅` | 原生 `✅` | — | 11 / 11 `✅` |
| **MariaDB** (`MariaDB`) | MySQL 独立分支（含 Oracle `sql_mode`） | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 原生(10.3+) `✅` | 受限(Oracle模式) `✅` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 只读元数据 `🟡` | 原生 `✅` | 系统版本表 / 虚拟列 `✅` | 12 / 11+1🟡 |
| **TiDB** (`TiDB`) | 分布式 HTAP 引擎（兼容 MySQL 协议） | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` | 放置策略、资源组 `✅` (`extended_objects.cpp`) | 8 / 8 `✅` |
| **PolarDB MySQL** (`PolarDbMySql`) | 阿里云 PolarDB（MySQL 存储计算分离） | 原生 `✅` | 原生 `✅` | 分版本 `✅` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 原生 `✅` | 原生 `✅` | 列存 IMCI 只读/异步物化视图任务 `✅` | 11 / 11 `✅` |
| **PolarDB-X** (`PolarDbX`) | PolarDB-X 2.0 分布式（CN+DN） | 原生 `✅` | 原生 `✅` | 分布式物化目录/列存 `✅` | 受限 `🟡` | 受限 `🟡` | 不支持 `➖` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` | TableGroup / TTL 定时任务 `✅` | 10 / 8+2🟡 |
| **PolarDB-X 标准版** (`PolarDbXStandard`) | PolarDB-X Centralized / X-Engine 集中式 | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 分版本(8.0+) `🟡` (禁 `ALTER`) | 不支持 `➖` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 原生 `✅` | 原生 `✅` | X-Engine 存储参数 `🟡` | 11 / 9+2🟡 |
| **GreatSQL** (`GreatSql`) | 万里开源 MySQL 分支（MGR/Oracle 兼容） | 原生 `✅` | 原生 `✅` | 分版本(8.0.32+) `✅` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 分版本 `✅` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 原生 `✅` | 原生 `✅` | 并行查询/Oracle 序列 `✅` | 12 / 12 `✅` |
| **Dolt** (`Dolt`) | Git 版本控制 + MySQL 协议 | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 原生 `✅` (`routine_design.cpp` 已放开) | 原生 `✅` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 原生 `✅` (`events` 树+管理器) | 不支持 `➖` | 原生 `✅` | 分支 / 标签 / 远程库 `✅` (`doltBranches`/`Tags`/`Remotes`) | 10 / 10 `✅` |
| **腾讯云 TDSQL MySQL** (`TdSql`) | 腾讯云分布式 MySQL（Proxy + 存储节点） | 原生 `✅` (分布式禁外键) | 原生 `✅` | 不支持 `➖` | 分布式禁用 `➖` | 分布式禁用 `➖` | 分布式禁用 `➖` | 原生 `✅` | 不支持 `➖` | 不支持 `➖` | 分布式受限 `➖` | 平台托管 `➖` | 原生 `✅` | 分片表 / 广播表标识 `🟡` | 7 / 6+1🟡 |
| **金篆 GoldenDB** (`GoldenDb`) | 中兴分布式核心数据库（MySQL + Oracle 兼容） | 原生 `✅` | 原生 `✅` | 分版本 `✅` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 原生 `✅` | 受限 `✅` | 原生 `✅` (`synonyms`) | 原生 `✅` (`mysql_event_design.cpp` + 树) | 分版本 `✅` | 原生 `✅` | 分布式表 / Oracle 模式对象 `✅` | 14 / 14 `✅` |

---

## 二、SQL Server（1 款数据库）

SQL Server 使用 `Database → Schema → Object` 两层命名空间，**18 类真实数据库/实例对象已全部接入导航树与对象管理**：

| 对象类别 | SQL Server 目录表 | Quesail 代码位置 (`0.59.37`) | 状态 | 说明 |
| --- | --- | --- | --- | --- |
| **Database / Schema** | `sys.databases` / `sys.schemas` | `catalog.cpp`、`database_tools.cpp` | `✅ 已完整支持` | 含 `guest` / `db_*` 系统过滤、`dbo` 保留 |
| **Table / Column / Index / FK / Check** | `sys.tables` / `columns` / `indexes` 等 | `table_design.cpp` | `✅ 已完整支持` | 含表设计器、直接内联编辑、字段重命名聚焦 |
| **View / Indexed View（索引视图）** | `sys.views` | `view_design.cpp`、`sqlserver_indexed_view_dialog.cpp` | `✅ 已完整支持` | 支持 `SCHEMABINDING` 索引视图设计器 |
| **Function / Stored Procedure** | `sys.objects` | `routine_design.cpp` | `✅ 已完整支持` | 含参数读取、定义编辑与调用 |
| **DML Trigger** | `sys.triggers (parent_class=1)` | `trigger_design.cpp` | `✅ 已完整支持` | 支持表与视图上的 DML 触发器及 `First`/`Last` |
| **Sequence（2012+）** | `sys.sequences` | `sequence_design.cpp` | `✅ 已完整支持` | 自动兼容屏蔽 SQL Server 2008 |
| **Logins / Users / Roles** | 实例登录 / 库用户与角色 | `server_accounts.cpp` | `✅ 已完整支持` | 实例级 + 库级权限双层管理 |
| **SQL Server Agent Jobs（计划任务）** | `msdb` | `catalog.cpp` + `extended_objects.cpp` + `scheduled_jobs.cpp` | `✅ 已完整支持` | 导航树挂载“计划任务”直达管理工作区 |
| **Synonym（同义词）** | `sys.synonyms` | `extended_objects.cpp` | `✅ 已完整支持` | 目录浏览、定义/属性查看、模板与 `DROP SYNONYM` |
| **User-Defined Types / Table Types** | `sys.types` / `sys.table_types` | `extended_objects.cpp` | `✅ 已完整支持` | 目录浏览、定义/属性查看、`CREATE/DROP TYPE` |
| **Filegroups（文件组）** | `sys.filegroups` / `sys.database_files` | `extended_objects.cpp` | `✅ 已完整支持` | 目录浏览、文件明细查看、`ADD/REMOVE FILEGROUP` |
| **Database DDL Triggers** | `sys.triggers (parent_class=0)` | `extended_objects.cpp` | `✅ 已完整支持` | 浏览、定义、启用/禁用（`ENABLE/DISABLE TRIGGER ... ON DATABASE`）与删除 |
| **Partition Functions / Schemes** | `sys.partition_functions` / `partition_schemes` | `extended_objects.cpp` | `✅ 已完整支持` | 目录浏览、边界值/属性查看、`CREATE/DROP` |
| **Full-Text Catalogs（全文目录）** | `sys.fulltext_catalogs` | `extended_objects.cpp` | `✅ 已完整支持` | 目录浏览、属性查看、`CREATE/DROP FULLTEXT CATALOG` |

---

## 三、PostgreSQL 家族（18 款数据库）

PostgreSQL 家族全系 18 款引擎已在 `0.59.37` 完成 P0 修复与 P1/P2 全对象目录挂载（所有 `pg_catalog` 查询均按 `Kingbase -> sys_catalog`、`UxDb -> ux_catalog` 自动映射）：

| 数据库 (`DatabaseKind`) | 基础 11 项 (DB~Roles) | Package | Synonym | Type / Enum | Domain | Extension | Foreign Table | Pub / Sub | Event Trigger / Rule / Collation | Jobs & 引擎特有对象 | 真实 / Quesail (`0.59.37`) |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| **PostgreSQL** (`PostgreSQL`) | 11 项全支持 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `pg_cron` 树节点+管理器 `✅` | 18 / 18 `✅` |
| **自定义 PostgreSQL** (`CustomPostgres`) | 11 项全支持 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `pg_cron` (`scheduled_jobs.cpp` 已放开) `✅` | 18 / 18 `✅` |
| **TimescaleDB** (`TimescaleDb`) | 11 项全支持 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | 超表/连续聚合/分块 + `timescaleJobs` + `pg_cron` `✅` | 19 / 19 `✅` |
| **CockroachDB** (`CockroachDb`) | 表空间不支持(Zone Config替代 `➖`)；10 项 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | `✅` | 不支持 `➖` | `✅` | 受限 `✅` | `crdbSchedules` + `zoneConfigs` `✅` | 15 / 15 `✅` |
| **YugabyteDB YSQL** (`YugabyteDb`) | 11 项全支持 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `pg_cron` 树节点+管理器 `✅` | 18 / 18 `✅` |
| **PolarDB PostgreSQL** (`PolarDbPostgres`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `pg_cron` + 增量物化视图 `✅` | 20 / 20 `✅` |
| **IvorySQL** (`IvorySql`) | 11 项全支持 `✅` (**`sequence_design.cpp` 已修复**) | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `pg_cron` 树节点+管理器 `✅` | 20 / 20 `✅` |
| **DoltgreSQL** (`Doltgres`) | MV 不支持 `➖`；触发器禁用态 `🟡`；序列禁重命名 `🟡`；其余 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | 不支持 `➖` | 不支持 `➖` | 不支持 `➖` | 部分 `✅` | 分支 / 标签 / 远程库 `✅` (`doltBranches`/`Tags`/`Remotes`) | 12 / 10+2🟡 |
| **openGauss** (`OpenGauss`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | B 模式 `events` + `pg_job`/`pkg_service` 作业 `✅` | 20 / 20 `✅` |
| **MogDB** (`MogDb`) | 11 项全支持 `✅` (**`sequence_design.cpp` 已修复**) | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | B 模式 `events` + `pg_job`/`pkg_service` 作业 `✅` | 20 / 20 `✅` |
| **华为 GaussDB** (`GaussDb`) | 序列禁重命名 `🟡`；其余 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | B 模式 `events` + `pg_job`/`pkg_service` 作业 `✅` | 20 / 19+1🟡 |
| **海量 Vastbase** (`Vastbase`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | B 模式 `events` + `pg_job`/`pkg_service` 作业 `✅` | 20 / 20 `✅` |
| **南大通用 GBase 8c** (`GBase8c`) | 序列禁重命名 `🟡`；其余 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | B 模式 `events` + `pg_job`/`pkg_service` 作业 `✅` | 20 / 19+1🟡 |
| **金仓 KingbaseES** (`Kingbase`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `KingbaseES Scheduler` 树+管理器 `✅` | 20 / 20 `✅` |
| **优炫 UXDB** (`UxDb`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | 完整扩展对象目录 `✅` | 20 / 20 `✅` |
| **瀚高 HighGo** (`HighGo`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | `pg_cron` 树节点+管理器 `✅` | 20 / 20 `✅` |
| **OpenTenBase** (`OpenTenBase`) | 11 项全支持 `✅` | `✅` | `✅` (`synonyms`) | `✅` | `✅` | `✅` | `✅` | `✅` | `✅` | 分布式分片表 + 全套 PG 扩展对象 `✅` | 20 / 20 `✅` |
| **Apache Cloudberry** (`Cloudberry`) | 11 项全支持 `✅` | 不支持 `➖` | 不支持 `➖` | `✅` | `✅` | `✅` | `✅` (PXF/FDW) | `✅` | `✅` | `dynamicTables` + `resourceGroups` + `pg_cron` `✅` | 19 / 19 `✅` |

---

## 附表：已有非 MySQL/PG 高覆盖参考引擎

| 数据库 | 表/视图/例程/触发器/序列 | 物化视图 | 包 (Package) | 表空间 (Tablespace) | 定时任务与同义词 (`0.59.37`) |
| --- | --- | --- | --- | --- | --- |
| **Oracle** (`Oracle`) | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | Scheduled Jobs 树+管理器 `✅`；`synonyms` 同义词目录 `✅` |
| **OceanBase Oracle** (`OceanBaseOracle`) | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | OceanBase Scheduler 树+管理器 `✅`；`synonyms` 目录 `✅` |
| **达梦 DM8** (`Dameng`) | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | 达梦作业树+管理器 `✅`；`synonyms` 目录 `✅` |
| **崖山 YashanDB** (`YashanDb`) | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | 全支持 `✅` | `synonyms` 目录 `✅` |

---

## 四、P0 / P1 / P2 实施完成状态（`0.59.37` 已全部落地）

- **P0（已完成）**：`sequence_design.cpp` 补齐 `MogDb` / `IvorySql` 序列；`routine_design.cpp` 放开 `Dolt` 函数；`mysql_event_design.cpp` 与 `database_tools.cpp` 补齐 `GoldenDb`、`MogDb`、`Vastbase`、`GBase8c` 事件及搜索；`scheduled_jobs.cpp` 与 `scheduled_jobs_vendor.cpp` 扩展 `supportsPgCron` 并新增 openGauss/GaussDB/MogDB/Vastbase/GBase 8c `pg_job`/`pkg_service` 调度适配器；`extended_objects.cpp` 为 TiDB 放置策略/资源组补全属性面板、创建模板与删除 DDL，并在导航树挂载 `events` 与 `scheduledJobs`。
- **P1（已完成）**：`extended_objects.cpp` 全系接入 **同义词 (`synonyms`)**（SQL Server / GoldenDB / Oracle 兼容 PG 系 11 款 / Oracle 系）、PostgreSQL 18 引擎 **Types / Domains / Extensions / Foreign Tables / Publications / Subscriptions / Event Triggers / Rules / Collations**、以及 SQL Server **User-Defined Types / Filegroups / DDL Triggers / Partition Functions & Schemes / Full-Text Catalogs**。
- **P2（已完成）**：接入 **Dolt / DoltgreSQL**（`doltBranches`/`doltTags`/`doltRemotes`）、**TimescaleDB**（`timescaleJobs`）、**Apache Cloudberry**（`dynamicTables`/`resourceGroups`）、**PolarDB-X**（`tableGroups`/`ttlJobs`）与 **CockroachDB**（`crdbSchedules`/`zoneConfigs`）。
