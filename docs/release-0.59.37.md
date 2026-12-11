# Quesail 0.59.37

Quesail 0.59.37 completes the **P0, P1, and P2 database object matrix** across all 30 audited MySQL-family, PostgreSQL-family, and SQL Server engines, verified against real engine object support in [database-object-support-matrix.md](database-object-support-matrix.md).

- **P0 Fixes & Navigation Mounting**: Enables `MogDb` and `IvorySql` sequences (`sequence_design.cpp`), restores `Dolt` stored function support (`routine_design.cpp`), adds `GoldenDb`/`MogDb`/`Vastbase`/`GBase8c` to SQL events and search filtering, expands `supportsPgCron` across PostgreSQL engines, adds a native `pg_job`/`pkg_service` scheduled job adapter for the openGauss family (`scheduled_jobs_vendor.cpp`), mounts `events` and `scheduledJobs` directly in the navigation tree, and completes `ObjectProperties`/creation/drop DDL for TiDB `placementPolicies` and `resourceGroups`.
- **P1 Cross-Family Object Completeness (`extended_objects.cpp`)**: Adds navigation browsing, property inspection, `Definition` SQL, prefilled DDL creation templates, and `DROP [CASCADE]` / `ENABLE` / `DISABLE` operations for **Synonyms** (SQL Server, GoldenDB, 11 Oracle-compatible PostgreSQL derivatives, Oracle, OceanBase Oracle, Dameng, YashanDB), PostgreSQL **Types / Domains / Extensions / Foreign Tables / Publications / Subscriptions / Event Triggers / Rules / Collations** (with `Kingbase` `sys_catalog` and `UxDb` `ux_catalog` rewrites), and SQL Server **User-Defined Types / Filegroups / Database DDL Triggers / Partition Functions & Schemes / Full-Text Catalogs**.
- **P2 Engine-Specific Objects**: Adds **Dolt / DoltgreSQL** (`doltBranches`, `doltTags`, `doltRemotes`), **TimescaleDB** (`timescaleJobs`), **Apache Cloudberry** (`dynamicTables`, `resourceGroups`), **PolarDB-X** (`tableGroups`, `ttlJobs`), and **CockroachDB** (`crdbSchedules`, `zoneConfigs`).

## 简体中文

Quesail 0.59.37 按照 [database-object-support-matrix.md](database-object-support-matrix.md) 完成了 MySQL 系、SQL Server 与 PostgreSQL 系共 30 款数据库的 **P0、P1、P2 全量对象目录与 DDL 管理补齐**。

- **P0 遗漏修复与导航树挂载**：补齐 `MogDb` 与 `IvorySql` 序列支持（`sequence_design.cpp`）；放开 `Dolt` 存储函数（`routine_design.cpp`）；将 `GoldenDb`、`MogDb`、`Vastbase`、`GBase8c` 纳入事件管理与对象搜索；扩展 PostgreSQL 全系 `pg_cron` 并新增 openGauss/GaussDB/MogDB/Vastbase/GBase 8c `pg_job` 定时作业适配器；导航树直接挂载 `events` 与 `scheduledJobs`；补全 TiDB 放置策略与资源组属性详情及增删 DDL。
- **P1 核心通用对象全系补齐（`extended_objects.cpp`）**：新增 **同义词（`synonyms`）**（SQL Server、GoldenDB、11 款 Oracle 兼容 PG 衍生库及 Oracle/OceanBase/达梦/崖山）、PostgreSQL 18 引擎 **类型与枚举 / 域 / 扩展 / 外部表 / 逻辑复制发布与订阅 / 事件触发器 / 表规则 / 排序规则**（兼容金仓 `sys_catalog` 与优炫 `ux_catalog`），以及 SQL Server **自定义数据类型与表类型 / 文件组 / 数据库级 DDL 触发器 / 分区函数与分区方案 / 全文目录**。
- **P2 引擎特色对象深化**：新增 **Dolt / DoltgreSQL**（分支 / 标签 / 远程库）、**TimescaleDB**（策略与后台任务）、**Apache Cloudberry**（动态表 / 资源组）、**PolarDB-X**（表组 / TTL 定时任务）及 **CockroachDB**（定时任务 / 区域配置）。
