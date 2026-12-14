# Quesail 0.59.97

## 修复与改进

- **暗色主题 MCP 偏好设置与标签栏空白区样式修复**（[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)、[preferences_widgets.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/preferences_widgets.hpp)、[agent_mcp_settings.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/agent_mcp_settings.cpp)）：
  - 全局添加 `QTabBar { background:transparent; border:0; }` 并为 `QTabWidget#mcpSettingsTabs` 绑定主题背景色与底部分割线，消除暗色主题下 `documentMode` 标签栏右侧的浅灰空白条；
  - 移除 `#mcpConfigPreview` 预览框与 `#mcpCapabilityCategories` 左侧工具分类栏的硬编码浅色背景与配色（`#f3f7fb`、`#f2f6fa` 等），统一绑定主题刷新并在暗色/浅色/定制主题下实时同步；
  - 替换权限徽章、矩阵分割线及驱动覆盖列表颜色为语义主题 Token，补全底部「每批语句上限」说明、范围下拉项与分类/徽章的国际化。
- **左侧导航树计数目录国际化完善**（[navigation_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_pane.cpp)）：
  - 修复 `NavigationIconDelegate::paintItemContents()` 在渲染带数量或注释角标的目录节点（如 `表 6`、`视图 1`、`文件组 1`、`DDL 触发器 1`、`分区函数 1`、`分区方案 1`、`全文目录 0` 等）时重新读取原始 `Qt::DisplayRole` 覆盖已译文本的问题，确保计数与文本宽度计算均使用翻译后名称。
- **SQL Server Unicode 乱码与对象详情/删除弹窗国际化**（[extended_objects.cpp](file:///Users/a9/Projects/Quesail/src/core/extended_objects.cpp)、[object_dialogs.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/object_dialogs.cpp)、[editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/editor.cpp)、[schema_compare_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/schema_compare_pane.cpp)、[migration_agent.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_agent.cpp)）：
  - 为 SQL Server 目录查询中的中文结果字面量补全 `N'...'` 前缀（修复 `Summary: ??? (TVP)` 及 DDL 触发器/分区函数说明乱码）；
  - 修复 Qt 6 下 `QLatin1String("对象类型")` 等非 ASCII 比较恒为假导致的属性未翻译问题，并为 `对象类型` / `摘要说明`（含 `表类型 (TVP)`、`用户自定义类型` 等）及 `confirmObjectDrop` 删除警告补全国际化；
  - 一并清理 [editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/editor.cpp)、[schema_compare_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/schema_compare_pane.cpp) 与 [migration_agent.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_agent.cpp) 中的非 ASCII `QLatin1String` 比较。
- **顶部菜单、页签后缀、AI 对话框与状态徽章国际化**（[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)、[application_help.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/application_help.cpp)、[ai_assistant.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ai_assistant.cpp)、[ai_model_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ai_model_dialog.cpp)、[sql_file_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/sql_file_dialog.cpp)）：
  - 动态更新顶部菜单「打开连接」「关闭连接」「检查更新」「正在检查更新」时同步设置 `i18nKey` 与 `trText(...)`；
  - 补全工作区页签后缀（`定义`、`数据`、`连接`、`管理指标`）、AI 提问框占位提示（含 `LanguageChange` 实时刷新）、AI 库选择器（`连接默认数据库`、`输入数据库名称`）以及模型列表/选择器「当前」状态文本国际化。
- **版本**：升级至 **0.59.97**。
