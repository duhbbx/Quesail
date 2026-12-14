# Quesail 0.60.11

## 国际化修复

- **导航树 SSH 子节点**：将 `ssh_terminal`、`ssh_sftp`、`ssh_forwards`、`ssh_monitor`、`ssh_systemd`、`ssh_nginx`、`ssh_docker`、`ssh_frp` 纳入 `isTranslatableNavigationLabel` 并在 `NavigationPane::isTranslatableNode` 中暴露校验；对象存储默认桶提示 `默认桶` 也已接入 `quesail::trText(...)`。
- **对象类型动态拼接**：补齐 `apps/desktop/navigation_actions.cpp`、`apps/desktop/source_pane.cpp`（含标签页标题前缀与名称标签 `LanguageChange` 实时刷新）、`apps/desktop/object_dialogs.cpp`（标题、类型标签、依赖列表「类型」列及重命名对话框）以及 `src/core/object_management.cpp`（Firebird 注释模板）中遗漏的 `catalogObjectTypeName(...)` 翻译。
- **编辑器标准右键菜单**：在 `setTextMenuIcons()` 中同步本地化 `Qt` 标准编辑动作（`撤销` / `重做` / `剪切` / `复制` / `粘贴` / `删除` / `全选`），并保留快捷键后缀，避免在 macOS 中文系统环境下于 `en_US` 界面漏出系统语言文本。
- **对象属性、依赖关系与错误弹窗**：
  - `ObjectDetailsDialog` 翻译属性表中的布尔/状态值（如 `是` -> `Yes`）、依赖来源提示（`来自数据库元数据` / `由对象定义解析` / `结果已截断`）及空态/局部图状态文案。
  - `DatabaseErrorDialog::setError()` 与 `MessageDialog::setDetailedText()` 新增 `translateErrorText()`，使不可直接被自动翻译器修改的可复制错误文本框（如 SQL Server 只读会话提示）也能按当前界面语言翻译。

## 主题修复与质量门禁

- **依赖图视图（`DependencyGraphView`）**：移除全部硬编码白色画布与固定十六进制节点配色，改为从 `quesail::activeThemeSpec()` 读取画布底色、表面色、边框色、强调色与文字色；接入 `changeEvent()` 在切换主题或语言时自动重绘，并翻译 `当前对象` 与节点类型副标题。
- **校验与回归测试**：在 `scripts/check-i18n-code.py` 中新增 `.arg(catalogObjectTypeName(...))` 未包裹翻译的静态门禁检查，并在 `tests/theme_system_test.cpp` 中增加 `i18nAndDependencyGraphRegressions` 覆盖上述全部场景。
