# Quesail 0.59.98

## 修复与改进

- **修复英文/多语言界面下测试连接报「客户端文本编码名称无效」Bug**（[connection_options_editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/connection_options_editor.cpp#L125-L525)）：
  - 在英文等非简体中文界面下，隐藏或处于默认状态的 `clientTextEncoding` 下拉框第 0 项被翻译为 `Auto (Follow Charset)` 后，`apply()` 仅比对中文原始字面量 `自动（跟随字符集）`，导致把已译显示文本误写入连接配置并触发 `validateConnectionOptions` 校验失败（`Invalid client text encoding name.`）；
  - 现为第 0 项绑定 `__auto__` 标记并按索引恢复默认选项；非 MySQL 系列驱动保存前直接清空 `clientTextEncoding`，MySQL 系列驱动正确识别默认自动项与已译文案。
- **修复诊断状态栏右侧截断与「元数据有效」国际化**（[editor_diagnostics.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/editor_diagnostics.cpp#L692-L742)、[editor.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/editor.cpp)、[query_pane.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.hpp#L322-L326)、[query_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.cpp#L173-L185)）：
  - 拆解并用 `quesail::trText(...)` 补全诊断状态片段（`元数据有效`、`元数据部分完成`、`已覆盖语法未发现问题`、`等待检查…` 等）及 `metadataSyncState` / 模板提示文案，并结合诊断列表严重度保留错误/警告高亮颜色；
  - 将 `#sqlCheckStatus` 最大宽度从 `240px` 放宽至 `460px` 并采用 `elidedText(..., Qt::ElideRight)` 截断保护与完整 Tooltip，彻底消除末尾文字被硬切半字的问题。
- **修复关闭连接弹窗正文、查询消息日志与 SQL 模板注释国际化**（[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp#L1711-L1717)、[query_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.cpp#L921-L940)、[trigger_design.cpp](file:///Users/a9/Projects/Quesail/src/core/trigger_design.cpp)、[statement_templates.cpp](file:///Users/a9/Projects/Quesail/src/core/statement_templates.cpp)、[sequence_design.cpp](file:///Users/a9/Projects/Quesail/src/core/sequence_design.cpp)、[standard_routines.cpp](file:///Users/a9/Projects/Quesail/src/core/standard_routines.cpp)、[visual_query_builder.cpp](file:///Users/a9/Projects/Quesail/src/core/visual_query_builder.cpp)）：
  - 合并跨行字面量并包装关闭连接提示正文、查询消息区 `执行失败：` / `查询已停止` / `已到缓存上限` / `部分单元格已截断` 等提示，同步增强 `SqlHighlighter` 对多语言 `执行失败：` 前缀的红色高亮；
  - 为触发器（含 SQL Server `SET NOCOUNT ON; -- 使用 inserted / deleted 逻辑表处理所有受影响的行`）、语句模板、序列参数、存储过程调用与可视化查询构建器生成的 `-- ...` SQL 注释接入 `quesail::trText(...)`。
- **回归测试与标准门禁**（[i18n_fk_test.cpp](file:///Users/a9/Projects/Quesail/tests/i18n_fk_test.cpp)、[theme_system_test.cpp](file:///Users/a9/Projects/Quesail/tests/theme_system_test.cpp)）：
  - 新增英文界面下 SQL Server / MySQL `ConnectionDialog` 默认编码校验、`#sqlCheckStatus` 宽度保护以及 SQL Server 触发器模板多语言测试。
- **版本**：升级至 **0.59.98**。
