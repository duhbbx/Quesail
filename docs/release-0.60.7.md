# Quesail 0.60.7

## 变更说明

- **完善 `InfluxDB 3` 与 `Cassandra` 编译器能力全链路支持**：
  - [query_service.cpp](file:///Users/a9/Projects/Quesail/src/core/query_service.cpp)：在 `QueryService::execute()` 中放开 `DatabaseKind::InfluxDb3` 的 `options.analyzeOnly` 本地解析路由，避免被命令库分支拦截而无法执行“解析 AST”。
  - [sql_conversion.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/sql_conversion.cpp)：在 `ConversionDialog` 中为不在默认 15 项列表内但已注册前端解析器的方言（如 `InfluxDb3`、`Cassandra`、`ScyllaDb`）自动补全并选中源方言选项。
  - [ui_test.cpp](file:///Users/a9/Projects/Quesail/tests/ui_test.cpp)：扩充 `damengAndSqlDialectsEnableFormatConvertAndAst` 回归测试，端到端覆盖 `Dameng`、`InfluxDb3`、`Cassandra` 的工具栏启用、异步格式化 SQL、本地 AST 解析、规范 SQL 生成与“转换 SQL”源方言自动识别，以及 `Redis` 命令台的禁用态验证。
