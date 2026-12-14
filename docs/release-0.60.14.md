# Quesail 0.60.14

## 国际化补全与文案修复

- **ER 模型与分组筛选项**：[er_controller.cpp](../apps/desktop/er_controller.cpp)、[er_pane.cpp](apps/desktop/er_pane.cpp) 与 [quick_entries.cpp](../apps/desktop/quick_entries.cpp) 补齐默认标签标题 `ER 模型`、分组筛选 `全部分组`、`未分组` 的翻译并在语言切换时实时刷新。
- **表子对象右键菜单与加载失败节点**：[navigation_actions.cpp](../apps/desktop/navigation_actions.cpp) 翻译 `主键` / `字段` / `索引` / `外键` / `检查` / `触发器` 参数；[navigation_pane.cpp](../apps/desktop/navigation_pane.cpp) 为 `加载失败，右键刷新重试` 与 `已停止，右键刷新重试` 标记可翻译 `note` 节点类型。
- **统一 AST 与执行计划表头**：[sql_ast_view.cpp](../apps/desktop/sql_ast_view.cpp) 翻译 `统一 AST`、树节点键名及状态文案；[estimated_plan_view.cpp](../apps/desktop/estimated_plan_view.cpp) 翻译 `FlatPlanModel` 与树表头（`算子` / `对象` / `估计行数` / `服务端 COST` 等）并响应 `LanguageChange`。
- **本地 SQL 解析与消息定位**：[query_messages.cpp](../apps/desktop/query_messages.cpp) 翻译 ` · 定位 SQL`；[query_analysis.cpp](../src/core/query_analysis.cpp) 合并跨行字面量并补齐状态标签、执行状态及本地解析说明的翻译。
- **批量清理提示与调试说明**：[bulk_table_dialog.cpp](../apps/desktop/bulk_table_dialog.cpp) 翻译只读提示框中的 `操作已阻止`、阻塞原因及注意事项；[debugger.cpp](../src/core/debugger.cpp) 与 [debug_pane.cpp](../apps/desktop/debug_pane.cpp) 合并跨行字面量并翻译调试摘要与环境检查表格项；同步更新全部 8 个语言包至 100.0%（`21,863` 条目）并在 [theme_system_test.cpp](../tests/theme_system_test.cpp) 新增回归测试。
