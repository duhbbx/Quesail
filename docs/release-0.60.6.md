# Quesail 0.60.6

## 变更说明

- **达梦（Dameng）与 SQL/CQL 方言查询工具栏启用修复**：
  - [query_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.cpp)：移除 `QueryPane::updateSqlActions()` 中对 `DatabaseKind::Dameng` 的过期禁用限制，并为已接入编译器前端的 `InfluxDb3` 与 `Cassandra` / `ScyllaDb` 启用“格式化 SQL”“转换 SQL”“解析 AST”等功能按钮；纯命令型数据源继续保持合理禁用，搜索/Mongo/向量库保留“格式化 JSON”。
  - [main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)：放开 `MainWindow::formatWorkspaceEditor()` 对 `InfluxDb3` 的 SQL 格式化入口，确保点击工具栏即可异步格式化。
  - [ui_test.cpp](file:///Users/a9/Projects/Quesail/tests/ui_test.cpp)：新增 `damengAndSqlDialectsEnableFormatConvertAndAst` 回归测试，覆盖达梦 DM8 下的格式化 SQL、本地 AST 解析、生成规范 SQL，以及 `InfluxDb3`、`Cassandra`、`Redis` 工具栏按钮可用状态校验。
