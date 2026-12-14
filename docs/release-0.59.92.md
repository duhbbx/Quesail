# Quesail 0.59.92

## 修复与改进

- **主窗口底部状态栏精简**（[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)）：
  - 隐藏主窗口底部的默认状态栏（原对象计数、连接与会话计数及任务栏条），释放垂直工作区高度，同时保留任务中心等功能对象与后台关闭保护逻辑。
- **表数据工作区（DataPane）底部栏与提示条布局优化**（[data_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_pane.cpp)、[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)）：
  - 将“修改暂存在当前页……”提示条调整至翻页与工具栏（`dataFooter`）上方，取消独立大边距导致的底部悬空观感，使提示条与翻页/字段/导出操作栏紧贴面板底部，并补充 `#dataFooter`、`#dataTransactionStatus` 主题 Token 样式与文本可选复制支持及 `%1 行 / 页` 国际化。
- **用户与权限工作台体验修复与 SQL Server 排序规则兼容**（[server_account_catalog.cpp](file:///Users/a9/Projects/Quesail/src/core/server_account_catalog.cpp)、[mysql_accounts.cpp](file:///Users/a9/Projects/Quesail/src/core/mysql_accounts.cpp)、[server_accounts_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/server_accounts_pane.cpp)、[mysql_accounts_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/mysql_accounts_pane.cpp)）：
  - 修复 SQL Server 数据库级（`sys.database_permissions`）与实例级（`sys.server_permissions`）直接权限查询在 `CASE` 表达式中混用 `p.class_desc`（系统目录排序规则）与 `DB_NAME()` / 对象名（库默认排序规则）导致的 `Cannot resolve collation conflict` 报错，统一显式应用 `COLLATE DATABASE_DEFAULT` 与 `nvarchar`。
  - 移除用户与权限面板底部的常驻空白状态条，并去除“正在与服务器通信…”过程提示；错误与通知仅在非空时按需展开并附带一键「复制」按钮，同时使权限页所有提示、错误与标题文本支持鼠标/键盘选择复制。
  - 在账号及角色列表中高亮并标注当前连接使用的账号（后缀 `(当前)`、粗体、主题强调色及悬浮提示，同步在右侧摘要显示 `当前账号`），覆盖 SQL Server / PostgreSQL / MySQL / Oracle / Weaviate 等服务端查询及各数据库通用账号回退匹配。
- **国际化与发布构建**：
  - 提取并同步 8 语种全部 **19,480 / 19,480（100.0%）** 词条覆盖，通过全部 UI/主题/国际化检查，版本号升级至 **0.59.92**。

## 验证说明

- 通过 `bash scripts/check-ui-standards.sh`（0 违规，8 语种 100.0% 覆盖）。
- 通过 `quesail-server-account-tests`（含新增 SQL Server 当前账号标记与 `COLLATE DATABASE_DEFAULT` 回归测试）、`quesail-i18n-fk-tests`、`quesail-theme-system-tests` 及 `quesail-ui-tests taskCenterRestoresGenerationAndTracksExportFile`。
