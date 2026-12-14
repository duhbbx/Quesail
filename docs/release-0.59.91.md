# Quesail 0.59.91

## 修复与改进

- **AI 助手 Markdown 表格表头与代码/卡片主题渲染修复**（[ai_assistant.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ai_assistant.cpp)）：
  - 移除 `ChatReply::render` 中表格表头 `#e9f1f7`、边框 `#d4e1eb`、代码块与引用块的硬编码浅色背景/前景色，统一改用 `activeThemeSpec().colors`（`bgPanelHeader`、`textPrimary`、`border`、`bgSubtle`、`accentText`）与 `.editor` 语法 Token，并通过 `bindThemeRefresh()` 在切换主题时即时重绘现有对话气泡，彻底解决深色主题下 Markdown 表格表头白底浅字难以辨认的问题。
- **ToolbarMenu（模型 / 更多）与已收起标签页弹窗样式修复**（[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)、[popup_surface.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/popup_surface.hpp)、[workspace_tabs.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/workspace_tabs.cpp)）：
  - `ToolbarMenu` 新增不透明圆角表面自绘（`paintPopupSurface(..., menuPopupBg)`）并在 `showEvent` 中按 `sizeHint()` 重新调整尺寸，修复工具栏弹出菜单透底与横向裁剪（如 `New ER Model`、`Explain`）问题。
  - 优化「已收起标签页」弹出列表（`workspaceTabsPopup`）的行高、内边距、图标尺寸与主题配色，消除列表过密的问题，并补齐提示与空状态文案的 `trText` 本地化。
- **AI 对话系统提示注入当前界面语言**（[ai_assistant.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ai_assistant.cpp)、[ai_completion.cpp](file:///Users/a9/Projects/Quesail/src/core/ai_completion.cpp)、[migration_engine.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine.cpp)）：
  - 向 AI 助手对话、作用域记忆整理及跨库例程转换请求注入当前界面语言 `uiLanguage` 与 `uiLanguageName`，引导模型默认按当前界面语言回复。
- **全局国际化（i18n）深度排查与控件覆盖增强**（[ui_i18n_filter.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ui_i18n_filter.cpp) 及桌面端各视图模型）：
  - `UiAutoTranslator` 扩展支持 `QListWidget` 列表项（修复新建连接左侧分类列表）、`QSpinBox`/`QDoubleSpinBox` 前后缀（修复 `60 分钟` 等数值框后缀）、代理/标准模型 `QTableView`/`QTreeView` 表头刷新，以及标签/按钮文本重译后的 `updateGeometry()` 布局重算（修复表单标签截断）。
  - 补全对象浏览器（[objects_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/objects_pane.cpp)）、账号权限面板（[server_accounts_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/server_accounts_pane.cpp)、[mysql_accounts_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/mysql_accounts_pane.cpp)）、计划任务（[scheduled_jobs_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/scheduled_jobs_dialog.cpp)）、查询工作台与标签标题（[query_pane.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.hpp)、[quick_entries.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/quick_entries.cpp)、[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)）及桌面端各自定义 `headerData()` 模型的动态文案本地化，并更新 8 语种 JSON 资源包保持 **19,478 / 19,478（100.0%）** 全覆盖。

## 验证说明

- 通过 `bash scripts/check-ui-standards.sh` 全量 4 项门禁校验（`.arg()` 封装 0 遗漏、8 语种 × 13 模块 19,478 键 100.0% 覆盖、4 套主题对比度校验、增量硬编码色值扫描 0 违规）。
- 编译并运行 `quesail-i18n-fk-tests`、`quesail-theme-system-tests`（含新增列表/SpinBox/模型表头往返重译、`ToolbarMenu` 不透明与自适应宽度、AI 界面语言提示用例）、`quesail-menu-indicator-tests` 及 `quesail-ui-tests` 相关菜单用例全部通过；打包并验证 macOS `0.59.91` 单实例运行。
