# Quesail 0.59.42

Delivers high-value workbench usability, enterprise authentication, SSH config import, and regression hardening improvements:

- **SQL Server Integrated & Azure Entra ID Authentication**: Added `SqlServerAuthMode` (`SqlPassword`, `WindowsIntegrated`, `AzureEntraPassword`, `AzureEntraInteractive`, `AzureEntraDefault`) to `AdvancedConnectionOptions`, connection serialization, `ConnectionOptionsEditor`, passwordless prompt handling, and `buildSqlServerOdbcConnectionString` in the native ODBC driver.
- **Qualified `schema.table` & `database.schema.table` Object Search**: Enhanced `MetadataStore::searchObjectNames` to match qualified schema/table/column queries (e.g. `order.order_info`, `mydb.order.order_info`, `order_info.user_id`) and prioritize exact qualified matches.
- **OpenSSH `Include` Directive Expansion**: Added bounded recursive `Include` glob expansion (depth, file count, byte size, and cycle guards) to OpenSSH config import.
- **Result Grid Type Color-Coding, Unix Timestamp Formatter & Pinned Result Tabs**: Added theme-aware column data-type foreground coloring, `UnixSeconds`/`UnixMilliseconds` column display formatters, view-preserving refresh (`setResultPreservingView`), and per-query pinned result snapshot tabs (`固定结果`, bounded to 8 per query tab).
- **`F5` Refresh on Data/Object/Redis Browsers, SQL Code Screenshots & Live Redis TTL Countdown**: Enabled `F5` refresh in `DataPane`, `RedisBrowserPane`, and `ObjectsPane`; added bounded 2x hi-DPI syntax-colored SQL code screenshot copy/save (`renderSqlCodeScreenshot`) in `SqlEditor`; added a 1-second live TTL countdown timer in `RedisBrowserPane`.
- **Regression Test Coverage (`tests/workbench_regression_test.cpp`)**: Added automated tests for qualified metadata search, SQL Server auth strings, OpenSSH `Include` expansion, `ResultModel` formatting/colors, code screenshot bounds, CSV quoting, XLSX decimal/leading-zero preservation, PostgreSQL `::DATE` cast + CTE completion, and cross-dialect `BIGINT` preservation.

### SQL dialects

- PostgreSQL supports setting or clearing the clustering index with `ALTER TABLE` and guarded constraint drops. Completion offers indexes from the selected table.
- SQL Server supports dropping multiple constraints and columns in one statement with independent `IF EXISTS` guards on SQL Server 2016 and later. Script analysis updates the remaining column bindings.
- Oracle supports dropping primary and unique keys, including unique keys specified by column list. Oracle and Dameng DM8 retain the applicable constraint cascade and index disposition clauses in the IR.
- MySQL preserves named `DROP FOREIGN KEY` actions in the AST and IR, including when combined with other alterations.

## 简体中文

交付工作台高频交互体验、企业级认证、SSH 配置导入与回归测试加固升级：

- **SQL Server Windows 集成认证与 Azure Entra ID 支持**：在 `AdvancedConnectionOptions`、连接持久化、连接高级设置面板及原生 ODBC 驱动中新增 5 种 `SqlServerAuthMode`（SQL 账号密码、Windows 集成认证 SSPI/NTLM、Azure Entra ID 密码/交互登录/默认凭据），并在免密模式下自动跳过密码弹窗。
- **对象搜索支持 `schema.table` 与 `database.schema.table`**：升级 `MetadataStore::searchObjectNames`，支持按 `order.order_info`、`mydb.order.order_info`、`order_info.user_id` 跨段检索并优先排序精确限定匹配。
- **OpenSSH 导入支持 `Include` 指令展开**：为 OpenSSH 配置导入增加带递归深度、文件数、总字节数与循环引用保护的 `Include` 通配展开能力。
- **结果网格数据类型着色、Unix 时间戳格式化与结果标签钉住**：支持暗/亮色主题自适应的数据类型前景色、`Unix 时间戳 (秒/毫秒)` 列格式切换、`setResultPreservingView` 视图保留刷新，以及查询面板“固定结果”快照标签页（单标签上限 8 个）。
- **`F5` 跨面板刷新、SQL 代码截图与 Redis 实时 TTL 倒计时**：数据表视图、对象浏览与 Redis 浏览现已统一支持 `F5` 刷新；SQL 编辑器右键新增“复制代码截图 / 保存代码截图”；Redis 浏览器新增 1 秒精度实时 TTL 倒计时展示。
- **新增回归测试套件（`tests/workbench_regression_test.cpp`）**：覆盖限定名检索、SQL Server 认证串、OpenSSH `Include` 展开、结果模型着色与时间戳格式、代码截图边界、CSV 引号转义、XLSX 小数与前导零保真、PostgreSQL `::DATE` 类型转换与 CTE 补全以及跨方言 `BIGINT` 保留等场景。

### SQL 方言

- PostgreSQL 支持通过 `ALTER TABLE` 设置或清除聚簇索引，补全限定在当前表的索引，也支持条件删除约束。
- SQL Server 支持在同一条语句中删除多个约束和列。SQL Server 2016 起每项可独立指定 `IF EXISTS`，脚本分析会更新剩余字段的绑定。
- Oracle 支持删除主键和按字段列表删除唯一约束。Oracle 和达梦 DM8 的级联与索引处置子句保留在 IR 中。
- MySQL 的 AST 和 IR 保留具名外键删除操作，支持与其他表修改合用。
