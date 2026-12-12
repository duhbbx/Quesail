# Quesail 0.59.43

Delivers an M + N unified cross-database Migration IR architecture alongside SQL Server → Dameng DM8 migration compatibility fixes, custom object type support, SQL syntax highlighting polish, and a task-list-first Migration Workbench workflow:

- **M + N Unified Migration Intermediate Representation (`include/quesail/migration_ir.hpp`, `src/core/migration_ir.cpp`, `src/core/migration_engine.cpp`, `src/core/data_transfer.cpp`)**:
  - Replaced point-to-point `M × N` conversion rules with a unified `Source -> IR -> Target` pipeline covering `DefaultExprIR`, `SequenceSpecIR`, `CustomTypeSpecIR`, `TriggerHeaderIR`, and `RoutineHeaderIR`.
  - Unlocked `sql::compiler::convertSql` IR translation for extension dialects (such as Dameng DM8, YashanDB, and OceanBase Oracle) by automatically retrying against their canonical base dialect (`Oracle` / `PostgreSQL` / `MySQL`) when direct extension lowering is declined.
- **SQL Server → Dameng DM8 Migration Compatibility Fixes (`src/core/data_transfer.cpp`, `src/core/migration_engine.cpp`)**:
  - Sequence DDLs now read the canonical `CREATE SEQUENCE` script instead of `ALTER SEQUENCE`, stripping `AS <type>` and normalizing `NO CYCLE` / `NO CACHE` / `NO ORDER` to Dameng syntax (`NOCYCLE` / `NOCACHE` / `NOORDER`).
  - Nested parentheses and SQL Server defaults such as `((0))`, `(getdate())`, `(sysutcdatetime())`, `(N'active')`, and `(NEXT VALUE FOR [schema].[seq])` are now sanitized cleanly into Dameng/Oracle/PostgreSQL compatible `DEFAULT` expressions.
  - Added `SET IDENTITY_INSERT <table_name> ON/OFF` bracketing (plus automatic retry on identity-insert errors) for Dameng DM8 `IDENTITY` columns during S5 data loading.
  - Added full source DDL extraction and cross-dialect conversion for SQL Server `CREATE TYPE ... AS TABLE` (converted to Dameng `AS OBJECT` + `AS TABLE OF`) and scalar alias types, plus `View`, `Procedure`, and `Trigger` conversion improvements and automatic `TargetDefault` case folding for Dameng targets.
- **Custom Types (`types` / `type`) Object Management Across Databases (`src/core/extended_objects.cpp`)**:
  - Enabled the `类型` (`types`) catalog folder, object listing, `DBMS_METADATA.GET_DDL` / `SYSCAT.DATATYPES` definition inspection, create templates, and `DROP TYPE ... FORCE` cascade actions for **Dameng**, **Oracle**, **OceanBase Oracle**, **YashanDB**, and **DB2**, alongside existing PostgreSQL-family and SQL Server support.
- **Migration Task List & Unique Task Naming (`include/quesail/migration_task.hpp`, `src/core/migration_task.cpp`, `apps/desktop/data_transfer_pane.cpp`, `apps/desktop/main_window.cpp`)**:
  - Opening Cross-Database Migration from the toolbar/menu now enters the **Migration Task List** (`新建任务`, `任务详情`, `修改任务`, `删除任务`, search & status filter) before opening a task's detail workbench.
  - Enforced non-empty, case-insensitive unique task names across create, rename, and save operations (`isMigrationTaskTitleAvailable`, `generateUniqueMigrationTaskTitle`).
- **Execution Progress Layout & SQL Preview Highlighting (`apps/desktop/data_transfer_pane.cpp`, `apps/desktop/editor.cpp`)**:
  - Stacked all Page 4 execution progress bars horizontally with one metric per row for clear progress tracking.
  - Expanded SQL keyword, data-type, and `@param` highlighting coverage for source/target DDL previews, kept the DDL diff splitter evenly proportioned, and ensured target DDL editing remains unlocked for active tasks without spurious edit flags.

### SQL dialects

- SQL Server supports `ALTER TABLE … SWITCH`, including source and destination partition expressions and low-priority lock options. Local analysis checks known table shapes and partition number bounds.
- PostgreSQL supports `ALTER TABLE … SET LOGGED` and `SET UNLOGGED`. Script analysis carries table persistence into publication checks and restores it on rollback.
- Oracle supports online constraint drops, including index preservation and cascade options supported by the server.
- PostgreSQL 19 diagnostics distinguish the withdrawn `FOR PORTION OF` beta syntax from released features.
- Dameng supports existence guards for adding and dropping columns. Grouped additions skip existing columns individually.

## 简体中文

交付基于 **M + N 统一中间表示（IR）架构** 的跨库转换重构、SQL Server → 达梦 DM8 迁移兼容性全面修复、跨库自定义类型支持、SQL 语法高亮增强以及以任务列表为入口的跨库迁移工作台升级：

- **M + N 统一迁移中间表示架构重构（[migration_ir.hpp](file:///Users/a9/Projects/Quesail/include/quesail/migration_ir.hpp)、[migration_ir.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_ir.cpp)、[migration_engine.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine.cpp)、[data_transfer.cpp](file:///Users/a9/Projects/Quesail/src/core/data_transfer.cpp)）**：
  - 将点对点 `M × N` 方言转换规则重构为“源库方言 → 规范 IR → 目标库方言”的 `M + N` 统一流水线，覆盖默认值（`DefaultExprIR`）、序列（`SequenceSpecIR`）、自定义类型（`CustomTypeSpecIR`）、触发器头（`TriggerHeaderIR`）与存储过程/函数签名（`RoutineHeaderIR`）。
  - 为达梦 DM8、崖山（YashanDB）、OceanBase Oracle 等扩展方言打通基准方言回退策略，复用 `sql::compiler::convertSql` 统一 AST/IR 改写引擎完成视图与脚本转换。
- **SQL Server → 达梦 DM8 迁移兼容性修复（[data_transfer.cpp](file:///Users/a9/Projects/Quesail/src/core/data_transfer.cpp)、[migration_engine.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine.cpp)）**：
  - 源库序列 DDL 改为读取标准 `CREATE SEQUENCE`（不再显示 `ALTER SEQUENCE`），并自动移除 `AS <数据类型>`、规范 `NO CYCLE` / `NO CACHE` 为达梦 `NOCYCLE` / `NOCACHE`。
  - 默认值清洗现支持多层嵌套括号（如 `((0))`、`(getdate())`、`(sysutcdatetime())`、`(N'active')`、`NEXT VALUE FOR [schema].[seq]`），准确改写为 `CURRENT_TIMESTAMP`、`.NEXTVAL` 并剥离方括号与 `N''` 前缀。
  - S5 数据写入新增达梦 DM8 `SET IDENTITY_INSERT ... ON/OFF` 与自增插入异常自动开启重试，解决含 `IDENTITY` 自增列的表写入失败问题。
  - 补充 SQL Server 表值类型（`CREATE TYPE ... AS TABLE`）读取与达梦 `AS OBJECT` + `AS TABLE OF` 转换、标量别名类型处理，以及视图、存储过程、触发器与 `TargetDefault` 大小写折叠完善。
- **跨库自定义对象（`types` / `type`）支持核查与补全（[extended_objects.cpp](file:///Users/a9/Projects/Quesail/src/core/extended_objects.cpp)）**：
  - 为**达梦（Dameng）**、**Oracle**、**OceanBase Oracle**、**崖山（YashanDB）** 及 **DB2** 补齐 `类型` 目录节点、对象列表查询、定义详情、创建模板及 `DROP TYPE ... FORCE` 级联删除操作，与 PostgreSQL 家族及 SQL Server 对齐。
- **迁移任务列表视图与全局唯一可编辑名称（[migration_task.hpp](file:///Users/a9/Projects/Quesail/include/quesail/migration_task.hpp)、[migration_task.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_task.cpp)、[data_transfer_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_transfer_pane.cpp)、[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)）**：
  - 从工具栏或菜单进入“跨库迁移”时先进入**迁移任务列表**（支持新建、修改名称、删除、状态筛选与搜索、双击或点击“任务详情”进入对应任务详情页），并支持“返回任务列表”与详情页内联重命名。
  - 全链路强制校验任务名称非空且不重复（忽略大小写）。
- **执行页单行水平进度条与 DDL 预览语法高亮增强（[data_transfer_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_transfer_pane.cpp)、[editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/editor.cpp)）**：
  - 执行监控页（Page 4）所有进度条改为水平排列、每个进度独立占一行，观感更清晰。
  - 扩充 `highlightSqlBlock` DDL/序列/自定义类型/TSQL/PLSQL 关键字与数据类型配色高亮，并修复切换对象时偶发误标“已手动编辑”与编辑框锁定问题。

### SQL 方言

- SQL Server 支持切换整表或分区，保留两端分区表达式及低优先级锁选项，并校验已知表结构和分区编号。
- PostgreSQL 支持切换表的日志持久性，脚本上下文将其用于逻辑复制发布校验，也会在事务回滚后恢复。
- Oracle 支持在线删除约束，保留索引处置与级联选项。
- PostgreSQL 19 对测试版撤回的 `FOR PORTION OF` 给出专门诊断。
- 达梦支持带存在性条件的列变更，分组加列只跳过已经存在的列。
