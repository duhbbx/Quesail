# Quesail 0.59.94

## 修复与改进

- **用户与权限面板变更栏精简为单行紧凑布局并补全翻译**（[server_accounts_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/server_accounts_pane.cpp)）：
  - 移除 `权限变更` 区域的纵向分割拖拽与多余换行，将范围/权限/角色选择框与「拒绝」「撤权」「授权」操作按钮置于同一紧凑水平行；可选的转授复选框按需显示在下方。
  - 修复 `scope_`、`revoke_`（`撤权`）、`option_` 与 `password_` 动态切换时未经过 `quesail::trText` 的遗漏。
- **修复查询结果头（`resultHeader`）纵向被拉伸及全局紧凑工具栏纵向膨胀问题**（[query_pane.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.hpp)、[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp) 等）：
  - 为 `resultHeader`、`queryResultSearchBar`、`mongoJsonToolbar` 设置 `QSizePolicy::Fixed` 垂直策略并为 `resultBodySplitter_` 分配 `stretch = 1`，消除结果区头部被拉高留白的问题。
  - 在通用 `compactToolbarRow()` 辅助中统一为父级工具栏锁定垂直 `QSizePolicy::Fixed`，并全局排查补齐 [sql_ast_view.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/sql_ast_view.cpp)、[quick_entries.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/quick_entries.cpp)、[query_history_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_history_pane.cpp)、[git_workspace_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/git_workspace_pane.cpp) 与 [bi_dashboard_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/bi_dashboard_pane.cpp) 主体伸缩或工具栏固定高度设置。
- **修复工具栏「格式化 SQL」与结果标签标题国际化**（[query_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.cpp)）：
  - 在 `QueryPane::refreshActions()` 更新「格式化 JSON / 格式化 SQL」时绑定 `_qI18nKey` 并经 `trText` 赋值；同步为结果页标题「结果 %1」「执行计划」「图结果」补齐 `trText`。
- **增强暗色主题下复选框 / 单选框与树形导航展开箭头对比度**（[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)）：
  - 在 `applyTheme()` 中新增全局 `QCheckBox::indicator` 与 `QRadioButton::indicator` 主题样式规则（基于 `bgSurface`、`textMuted` 边框、`accent` 选中态与清晰勾选图标），彻底改善「Find SQL」等窗口在深色主题下复选框近乎不可见的问题。
  - 在 `ChromeStyle` / `drawIndicatorPrimitive()` 中统一自绘 `QStyle::PE_IndicatorBranch` 展开/收起矢量箭头，使用 `textSecondary` / `textPrimary` / `textSelected` 主题前景色确保深色与浅色主题下对象树展开箭头清晰可辨。
- **版本**：升级至 **0.59.94**。

## 验证说明

- 通过 `bash scripts/check-ui-standards.sh`（8 语种 19,481 键 100.0% 覆盖、主题对比度通过、0 违规）。
- 通过 `quesail-i18n-fk-tests`、`quesail-theme-system-tests`（含新增 `darkControlsAndLayoutGuards` 暗色复选框与树形展开箭头像素级可见性、`resultHeader` 紧凑高度及 `Format SQL` 翻译用例）与 `quesail-ui-tests queryToolbarOverflowKeepsHiddenCommandsReachable`。
