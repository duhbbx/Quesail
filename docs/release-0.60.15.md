# Quesail 0.60.15

## 全量测试套与 Workbench 回归 Bug 修复

- **例程切分与 UAF 修复（`quesail-routines` 与多处 Core regression）**：
  - [script.cpp](../src/sql/script.cpp) 在 `postgresRoutineEnd` 中跳过 `EXECUTE AS`，修复 Snowflake 含 `EXECUTE AS CALLER` 存储过程被误切分并抛出缺少 `BEGIN … END;` 异常的问题。
  - [sql_file_task.cpp](../src/core/sql_file_task.cpp) 与 [debug_controller.cpp](../apps/desktop/debug_controller.cpp) 消除 `bytes.toStdString()` 临时对象传入 `splitStatements`/`statementSource` 导致的悬空 `std::string_view` Use-After-Free。
- **核心工具与安全校验修复（`quesail-workbench-regression`）**：
  - [application_settings.cpp](../apps/desktop/application_settings.cpp) 与 [profile_store.cpp](../src/core/profile_store.cpp) 为合法布尔字段 `deferPasswordPromptUntilStartupComplete` / `passwordless` 放行，修复设置包导入及无密预设解析误报凭证泄露问题。
  - [components.hpp](../apps/desktop/components.hpp)、[data_pane.cpp](../apps/desktop/data_pane.cpp)、[result_grid.cpp](../apps/desktop/result_grid.cpp) 与 [sql_editor_helpers.cpp](../src/core/sql_editor_helpers.cpp) 修复未显示时状态文本被 `120px` 提前截断、单行限制误伤可编辑多行粘贴、`QStandardItemModel` `"<NULL>"` 判定、`findPreviousSqlStatementOffset` 上一句跳转以及最小换行宽度过度下限问题。
  - [grid_analytics.cpp](../src/core/grid_analytics.cpp) 与 [timescale_design.cpp](../src/core/timescale_design.cpp) 修复去重基数包含 NULL 桶、不可见控制符 `<0X02>` 大小写与 Qt 6 UTC 时间戳后缀（`+00:00` → `Z`）。
  - [database.cpp](../src/core/database.cpp)、[oceanbase_dump.cpp](../src/core/oceanbase_dump.cpp)、[ssh_tunnel.cpp](../src/core/ssh_tunnel.cpp)、[query_safety.cpp](../src/core/query_safety.cpp)、[document_commands.cpp](../src/core/document_commands.cpp)、[routine_design.cpp](../src/core/routine_design.cpp)、[connection_options.cpp](../src/core/connection_options.cpp)、[data_edit.cpp](../src/core/data_edit.cpp)、[dameng_schema_export.cpp](../src/core/dameng_schema_export.cpp)、[metadata_collect.cpp](../src/core/metadata_collect.cpp)、[nacos_commands.cpp](../src/core/nacos_commands.cpp) 与 [local_store.cpp](../src/core/local_store.cpp) 修复 `IN (...)` 结尾空格、DuckDB 版本正则、`obclient` 缺少 `-h` 漏检、SSH Agent 路径换行符校验、`UPDATE ... FROM` Dry-Run 拦截、`authSource=%24external`、GaussDB `//` 换行保留、MySQL Unix Socket `..` 路径穿越校验、ClickHouse 带 `Z` 斜杠日期归一化、Dameng v6 版本识别、带引号 `schema.table` 拆分、Nacos 空命名空间/分组默认回退及 SQLite CSV 前导零列保持 `TEXT` 推断。
- **桌面 UI 与测试同步（`quesail-ui`、`quesail-views`）**：
  - [objects_pane.cpp](../apps/desktop/objects_pane.cpp)、[workspace_tabs.cpp](../apps/desktop/workspace_tabs.cpp)、[ai_assistant.cpp](../apps/desktop/ai_assistant.cpp) 与 [export_paths.cpp](../apps/desktop/export_paths.cpp) 修复多列模式过滤（支持备注列检索）、标签页工具栏 `spacing` 计算偏差、AI 代码块浅色背景（`bgSubtle`）以及结果导出筛选 `QSettings` 作用域隔离问题。
  - 同步更新 [view_test.cpp](../tests/view_test.cpp)、[ui_test.cpp](../tests/ui_test.cpp) 与 [workbench_regression_test.cpp](../tests/workbench_regression_test.cpp) 中的过时硬编码主题色、Mock 查询及行为断言。
