# Quesail 0.59.93

## 修复与改进

- **修复 `QDialogButtonBox` 切换非中文语言后按钮文案被 Qt 回退为中文的问题**（[ui_i18n_filter.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/ui_i18n_filter.cpp)、[message_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/message_dialog.cpp)、[workspace_lifecycle.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/workspace_lifecycle.cpp)）：
  - 在 `retranslateWidgetTree()` 中跳过向 `QDialogButtonBox` 发送 `QEvent::LanguageChange`（避免 Qt 内部 `retranslateStrings()` 在 macOS 系统中文环境下覆盖标准按钮与自定义按钮文本如「保存」「不保存并关闭」「取消」）；同时在 `UiAutoTranslator` 与 `MessageDialog` 中为标准按钮及自定义按钮绑定 `_qI18nKey`/`trText` 映射。
- **修复新建连接向导、驱动说明与分类列表的国际化及宽度截断**（[connection_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/connection_dialog.cpp)、[driver_manager_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/driver_manager_pane.cpp)）：
  - 修复连接配置页标题 `新建连接（%1）` / `编辑连接（%1）` / `查看连接（%1）` 及连接类型名未走 `quesail::trText` 的问题（如 `New Connection (Redis)`）。
  - 修复设置页 `官方驱动`（`driverStatus`）及向导底部选中摘要 `已选择 %1 · %2` 直接拼接 `driver.provider` 与 `driver.status` 中文原文的问题，并在驱动管理器（`DriverManagerPane`）同步对名称、厂商说明与状态文本应用 `trText`（含检索匹配）。
  - 向导底部选中摘要改为自适应宽度伸展与 `Qt::ElideRight` 省略显示（保留完整文本至 Tooltip），并对收藏切换按钮与空态提示补全 `trText`。
  - 取消新建连接左侧分类列表 `connectionCategories` 的固定 `164px` 宽度，按当前语言字体测量最长分类文本动态放宽（随 `LanguageChange` / `FontChange` 自动刷新并同步扩展向导最小宽度），避免英文/长文本分类出现省略号截断。
- **国际化与发布构建**：
  - 8 语种 JSON 词库保持 **19,481 / 19,481（100.0%）** 全覆盖，通过全部 UI/主题/i18n 规范检查，版本号升级至 **0.59.93**。

## 验证说明

- 通过 `bash scripts/check-ui-standards.sh`（0 违规，8 语种 × 13 模块 19,481 键 100.0% 覆盖）。
- 通过 `quesail-i18n-fk-tests`、`quesail-theme-system-tests`（含新增 `dialogButtonsAndConnectionI18nWidth` 用例，覆盖 `MessageDialog` 英文按钮保持、新建连接左侧分类动态加宽、底部摘要、`New Connection (Redis)` 标题及 `Official Driver` 翻译校验）与 `quesail-ui-tests connectionWizardPreservesDraftsAndFiltersTypes`。
