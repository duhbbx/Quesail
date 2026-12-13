# Quesail 0.59.62

## 迁移任务列表多选删除与迁移后全景分析报告

### 迁移任务列表批量管理 (`DataTransferPane`)
- **任务列表多选与批量删除**：
  - 将 [data_transfer_pane.cpp](../apps/desktop/data_transfer_pane.cpp) 中的 `MigrationTaskListModel` 升级为首列可勾选复选框，并启用 `QAbstractItemView::ExtendedSelection`（支持 `Command`/`Shift` 连续多选与跳选）。
  - 新增「全选」（`transferTaskListSelectAllBtn`）与「取消全选」（`transferTaskListClearSelBtn`）快捷按钮，动态显示批量删除数量并在删除确认后同步清理持久化任务及对应断点文件（`DataTransferPane::deleteTasksByIds()`）。

### 迁移后精细耗时、目标空间实测与可视化分析报告 (`MigrationEngine`, `MigrationReportDashboard`)
- **分阶段与分对象耗时/空间计量**（[migration_engine.cpp](../src/core/migration_engine.cpp)）：
  - 在 `runMigrationTaskInternal()` 中细化 `S6` 后置补全阶段耗时，分别统计 **加索引 (`S6_INDEX`)**、**加约束 (`S6_CONSTRAINT`)** 与 **加外键 (`S6_FK`)** 耗时并持久化至 `stepElapsedMs`。
  - 新增 `measureSchemaStorageBytes()` 跨方言实测迁移完成后的目标库占用空间（支持 SQLite、DuckDB、MySQL/MariaDB/TiDB/OceanBase、PostgreSQL、达梦 DM8、Oracle 与 SQL Server，异常或无权限时安全回退至累计迁移负载字节）。
- **迁移分析引擎与升级报告导出**（[migration_engine.hpp](../include/quesail/migration_engine.hpp)）：
  - 新增 `analyzeMigrationReport()` 与 `MigrationReportAnalysis`，汇总迁移总条目、结构对象数与实际创建对象数、成功/告警/失败/跳过计数、数据迁移行数与吞吐速率、全阶段与逐对象耗时、目标空间占比、潜在风险问题清单（执行错误、行数/抽样/外键/例程校验差异、性能瓶颈、空间倍率）、健康度评分（0–100）及综合过程评价。
  - 全面升级 `renderMigrationReportHtml()` 并新增「导出报告 HTML」，生成包含健康度评价、6 项 KPI 概览、可视化占比条、各类对象分布、最慢对象 Top 15、风险诊断与逐对象完整耗时明细的 HTML/PDF/Word/CSV 报告。
- **富图标与可视化分析看板**（[migration_report_dashboard.hpp](../apps/desktop/migration_report_dashboard.hpp)、[migration_report_dashboard.cpp](../apps/desktop/migration_report_dashboard.cpp)）：
  - 在结果页新增 `迁移分析报告` 子页签及「查看详细报告」入口，内置健康度仪表盘、状态分布环形图、6 阶段耗时柱状图、对象类型堆叠图、最慢对象排行图、空间对比图、带图标的 6 张核心指标卡片以及可排序的逐对象耗时表和潜在问题建议表。

### 回归验证
- 在 [migration_v2_test.cpp](../tests/migration_v2_test.cpp) 新增 `taskListMultiSelectBatchDelete` 与 `detailedReportAnalysisTimingStorageAndDashboard` 用例，覆盖任务列表勾选/多选批量删除、`S6_INDEX`/`S6_FK` 耗时与目标空间采集、报告分析引擎、HTML 导出与 `QPainter` 看板渲染。

## 导航筛选与精确匹配、别名重构、源码差异高亮、离线 HTML 单元格预览、Redis 目录压缩及工作台体验增强

### 左侧对象导航与数据对比 (`NavigationPane`, `DataComparePane`, `RedisBrowserPane`)
- **导航仅当前库筛选与精确匹配**：[navigation_pane.cpp](../apps/desktop/navigation_pane.cpp) 新增「仅当前库」范围切换与「精确」匹配切换及 `=` 精确前缀支持，避免分区表等同名子对象淹没精确查找结果。
- **Redis 单子目录自动折叠**：`RedisBrowserPane::collapseSingleChildGroups()` 在树形模式下自动合并仅含单一子目录的链式前缀（如 `a: -> b: -> c:` 压缩为 `a:b:c:`），保留右键刷新与删除功能。
- **数据比对左右差异对比视图**：[data_compare_pane.cpp](../apps/desktop/data_compare_pane.cpp) 新增可收起的「行左右差异对比」面板（`buildRowSideBySideDiff()`、`toggleSideBySideDiff`、`仅显示差异字段`），按 Git 风格并排对照源端与目标端字段变更。

### SQL 编辑器、DDL 预览与源码设计 (`SqlEditor`, `SqlReadOnlyView`, `SourcePane`)
- **`Shift+F6` 语句级表别名重构**：`quesail::renameSqlAliasInStatement()` 与 `SqlEditor::renameSqlAliasAtCursor()` 在当前 SQL 语句作用域内安全重命名表别名及其列限定符，跳过字符串、注释与其余语句。
- **Schema 限定符与表别名区分着色**：`highlightSqlBlock()` 为 `FROM`/`JOIN` 等表引入上下文中的 Schema 限定符（`#7c3aed`）与表别名/列别名限定符（`#b45309`）提供独立高亮色。
- **DDL 显示方式切换与默认偏好**：`SqlReadOnlyView` 新增「原始 / 格式化 / 设为默认」工具栏切换（`displayMode` / `defaultDisplayMode`），支持跨会话持久化默认显示方式。
- **源码修改/新增行左侧高亮**：`SourcePane::computeModifiedLineHighlights()` 对比服务器基线源码并在编辑器行号槽标出修改行与新增行。

### 数据视图、单元格检视与表设计器 (`DataPane`, `TablePane`, `CellInspectorDrawer`)
- **表格默认筛选条件持久化与右键联动**：[data_pane.cpp](../apps/desktop/data_pane.cpp) 支持保存默认筛选运算符（`defaultFilterOperator()`）并置顶排序，表格右键新增「筛选此列」「在筛选栏编辑当前值」与「默认筛选条件」设置。
- **表设计器列名与注释同行显示**：[table_pane.cpp](../apps/desktop/table_pane.cpp) 字段页签新增可持久化的「列名+注释同行」开关（`TableColumnModel::setInlineComments()`），提升多字段表检索效率。
- **单元格离线 HTML 预览与导出**：`CellInspectorDrawer` 为 HTML 文本与 BLOB 新增禁用外链的离线「HTML 预览」页签及「导出文件」功能。

### 回归验证
- [workbench_regression_test.cpp](../tests/workbench_regression_test.cpp) 新增对应功能与缺陷回归测试，覆盖导航搜索范围、别名重构、源码行差异、HTML 导出与离线预览、Redis 文件夹压缩、DuckDB Schema 同步、默认筛选运算符与右键联动、列名注释同行、DDL 显示模式、Schema/别名高亮、左右对比视图、筛选排序 `ORDER BY` 去重、提交后脏状态与排序状态保留、Presto 分页路由及时间戳格式化。
