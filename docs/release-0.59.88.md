# Quesail 0.59.88

## 修复与改进

- **系统菜单栏多语言往返切换修复**（[ui_i18n_filter.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ui_i18n_filter.cpp)、[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)）：
  - 保护菜单动作原始 `i18nKey` 不被二次重译覆盖，并在重译时显式同步 `QMenuBar` 动作标题与派发 `QEvent::ActionChanged` / `QEvent::LanguageChange`，确保切换到英文或其他语种后再切回简体中文时顶部系统菜单栏完整恢复。
- **暗黑与护眼主题全控件深度适配**：
  - **导航树图标与计数对比度**（[navigation_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_pane.cpp)）：在深色主题下自动提亮偏暗的单色/低亮度对象树图标（表、视图、函数、用户、列、键、目录等）并从主题 Token 读取计数与注释颜色。
  - **连接选择器与弹出面板**（[context_select.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/context_select.cpp)、[popup_surface.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/popup_surface.hpp)）：去除下拉列表与弹出边框的硬编码白色背景，切换主题时动态刷新配色。
  - **结果网格与全局弹框/按钮**（[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)、[message_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/message_dialog.cpp)、[database_action_form.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/database_action_form.hpp)、[result_grid.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/result_grid.cpp)）：补全 `QHeaderView`、`QTableCornerButton::section`、`QAbstractScrollArea::corner` 与水平滚动条样式解决结果集左右留白问题；重构 `MessageDialog`、`DatabaseErrorDialog`、`databaseActionForm` 及单元格详情弹框全部跟随 `activeThemeSpec()`，并将完整主题样式表同步应用到全局 `QApplication`。
- **首选项外观即时预览与「应用」按钮**（[application_settings.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/application_settings.hpp)、[sql_formatting.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/sql_formatting.cpp)、[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)）：
  - 选择或鼠标悬停滑过「界面主题 / 界面语言」下拉选项时即时预览主窗口、SQL 预览框与首选项弹框自身效果；关闭下拉或取消时自动恢复到已应用配置。
  - 底部操作栏新增 **应用（Apply）** 按钮，支持在不关闭首选项窗口的情况下立即保存并生效全部配置。
- **多 AI 开发工程规范与自动化门禁**：
  - 更新 [AGENTS.md](file:///Users/a9/Projects/Quesail/AGENTS.md)、[CLAUDE.md](file:///Users/a9/Projects/Quesail/CLAUDE.md)、[ui-conventions.md](file:///Users/a9/Projects/Quesail/docs/ui-conventions.md)，新增 [check-theme-hardcode.py](file:///Users/a9/Projects/Quesail/scripts/check-theme-hardcode.py)、[check-ui-standards.sh](file:///Users/a9/Projects/Quesail/scripts/check-ui-standards.sh)、[pre-commit](file:///Users/a9/Projects/Quesail/.githooks/pre-commit) 及 CI 检查。

## 验证说明

- 通过 `bash scripts/check-ui-standards.sh` 全量 4 项门禁校验（`.arg()` 封装、8 语种 × 13 模块包、4 套主题对比度、增量硬编码色值扫描均为 0 违规）。
- `quesail-theme-system-tests` 新增菜单栏往返切换、4 套主题弹窗/表头/连接选择器一致性、首选项悬停实时预览及应用/取消回滚等 7 组自动化测试并全部通过；打包并验证 macOS `0.59.88` 单实例运行。
