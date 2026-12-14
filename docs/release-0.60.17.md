# Quesail 0.60.17

## 全局表格表头、工具标签页、内存诊断及迁移文案国际化补全

- **全局模型 `headerData()` 与视图刷新**：
  - 为 [table_object_model.cpp](../apps/desktop/table_object_model.cpp)（Index / Foreign Key / Check / Trigger 表头）、[schema_compare_pane.cpp](../apps/desktop/schema_compare_pane.cpp)、[query_history_pane.cpp](../apps/desktop/query_history_pane.cpp)、[data_transfer_pane.cpp](../apps/desktop/data_transfer_pane.cpp)（9 个模型表头）、[lineage_plan_pane.cpp](../apps/desktop/lineage_plan_pane.cpp)、[visual_query_builder_pane.cpp](../apps/desktop/visual_query_builder_pane.cpp)（并增加 `DISTINCT` 与 `LIMIT:` 控件间距）、[git_workspace_pane.cpp](../apps/desktop/git_workspace_pane.cpp)、[automation_pane.cpp](../apps/desktop/automation_pane.cpp)、[data_compare_pane.cpp](../apps/desktop/data_compare_pane.cpp)、[infra_browser_pane.cpp](../apps/desktop/infra_browser_pane.cpp)、[result_grid.cpp](../apps/desktop/result_grid.cpp) 与 [ssh_pane.cpp](../apps/desktop/ssh_pane.cpp) 统一通过 `quesail::trText(...)` 动态翻译水平表头；[ui_i18n_filter.cpp](../apps/desktop/ui_i18n_filter.cpp) 在语言切换时同步重绘表格与树视图内容区域。
- **静态工具工作区标签页实时翻译**：
  - 在 [main_window.hpp](../apps/desktop/main_window.hpp) 与 [main_window.cpp](../apps/desktop/main_window.cpp) 新增 `addTranslatedWorkspaceTab(...)`，并在 `refreshDynamicLanguageLabels()` 中刷新 `_qI18nTabKey` 标记的标签标题；接入 [driver_manager_pane.cpp](../apps/desktop/driver_manager_pane.cpp)、[database_tools.cpp](../apps/desktop/database_tools.cpp) 以及全部 12 个工具工作区标签（驱动与运行时、结构比对、数据比对、执行历史、跨库迁移、数据库监控、本地文件分析、血缘与计划对比、跨库联邦查询、可视化查询构建、BI 看板、自动化批处理、Git SQL 工作区）。
- **内存诊断、数据库监控、执行历史与跨库迁移**：
  - [memory_monitor_dialog.hpp](../apps/desktop/memory_monitor_dialog.hpp) 与 [memory_monitor_dialog.cpp](../apps/desktop/memory_monitor_dialog.cpp)：修复火焰图搜索框将提示文本误设为输入默认值的问题（改用 `setPlaceholderText`）；拆分多行相邻字面量为逐行 `trText(...)` 复用已有译文并翻译“未启动 / 不可用 / 未启用 / 尚未加载”，响应 `QEvent::LanguageChange` 实时刷新诊断指南。
  - [db_monitor_pane.cpp](../apps/desktop/db_monitor_pane.cpp)：翻译自绘折线图图例（`活跃连接` / `运行中查询` / `阻塞会话`）并改为按文本实测宽度排版。
  - [query_history_pane.hpp](../apps/desktop/query_history_pane.hpp) 与 [query_history_pane.cpp](../apps/desktop/query_history_pane.cpp)：翻译状态文本、`全部连接` 下拉首项并在语言切换时刷新连接下拉与表头。
  - [migration_task.cpp](../src/core/migration_task.cpp)、[migration_agent.cpp](../src/core/migration_agent.cpp)、[migration_engine.cpp](../src/core/migration_engine.cpp)、[migration_copilot_panel.cpp](../apps/desktop/migration_copilot_panel.cpp) 与 [data_transfer_pane.hpp](../apps/desktop/data_transfer_pane.hpp)：翻译任务状态标签、画像分类/属性/建议徽章与兼容历史已保存检查点的对象前缀；合并跨行综合评估摘要至单行并更新全部 8 个语言包共 `21,873` 条目至 100.0%。
- **静态检查加固与回归测试**：
  - [check-i18n-code.py](../scripts/check-i18n-code.py) 新增全仓 `workspace_tab` 与 `header_data` 检查（`check-ui-standards.sh` 6/6 项 0 违规通过）；[theme_system_test.cpp](../tests/theme_system_test.cpp) 新增 `reportedPanesHeadersAndTabsTranslatedInEnUs` 端到端回归测试。
