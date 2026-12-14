# Quesail 0.59.96

## 修复与改进

- **暗色主题条目视图（Table / Tree / List）复选框全局样式**（[components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp)）：
  - 为 `QTableView::indicator`、`QTableWidget::indicator`、`QTreeView::indicator`、`QTreeWidget::indicator`、`QListView::indicator` 与 `QListWidget::indicator` 补充统一主题样式，修复暗色主题下数据迁移对象表等可勾选单元格显示纯黑系统对勾、对比度不足的问题，完全使用主题 Token 渲染，确保四套内置主题与自定义主题均清晰可见。
- **迁移 AI 副驾驶面板暗色适配、控件排版与国际化**（[migration_copilot_panel.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/migration_copilot_panel.cpp)）：
  - 移除 `ctrlBox` 硬编码浅色样式表（`#f8fafc` / `#e2e8f0`）对卡片及子标签边框的污染，改用 `styleCardPanel()` 并接入 `bindThemeRefresh()` 同步刷新卡片与状态徽章主题；
  - 将原先拥挤在单行的自愈上限轮次、多 Agent 并发与任务记忆按钮拆分为两行，并为数字输入框设置最小宽度，避免数字与标签被挤压截断；
  - 补全阶段徽章（如 `S4 对象与策略`）、任务上下文目标方言（如 `达梦 DM8`）、聊天角色前缀、数字输入框后缀以及任务记忆/知识库弹窗表头与状态的 `quesail::trText(...)` 翻译。
- **核心翻译规则与导航树、表设计器、迁移工作台国际化补全**（[i18n.cpp](file:///Users/a9/Projects/Quesail/src/core/i18n.cpp)、[navigation_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_pane.cpp)、[table_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/table_pane.cpp)、[migration_assessment.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_assessment.cpp)、[migration_engine.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine.cpp)、[migration_memory.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_memory.cpp)、[data_transfer_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_transfer_pane.cpp)）：
  - 增强 `translateRecursive()` 对已译英文前缀 + 中文策略值（如 `Object Strategy: 覆盖重建`）及动作动词 `添加`（如 `添加字段`）的拆解翻译；
  - 在 `NavigationDelegate::initStyleOption()` 中按节点类型精确识别系统目录/文件夹节点（`表`、`视图`、`函数`、`存储过程`、`触发器`、`索引视图`、`序列`、`同义词`、`类型`、`查询库`、`字段`、`索引`、`外键`、`检查` 等）并实时翻译展示文本，同时严格保留用户库名/Schema/表/对象名原文；
  - 补全 `TablePane` 页签标题（`新建表` / `修改表` / `未命名`）、动态增删工具栏按钮（`添加字段` / `删除字段`）及底部校验提示（`请填写表名`）的国际化与主题图标色 Token，同时将 `Primary Key` 列宽由 `55` 调整为 `88` 防止表头截断；
  - 补全迁移阶段、对象类型、DDL 转换状态、标识符命名策略、AI 自治模式、冲突策略标签（`覆盖重建`、`清空后写入`、`保持源大小写`）、迁移对象树（`默认`）及对象表/结果表表头与状态单元格翻译。
- **回归测试与标准门禁**（[i18n_fk_test.cpp](file:///Users/a9/Projects/Quesail/tests/i18n_fk_test.cpp)、[theme_system_test.cpp](file:///Users/a9/Projects/Quesail/tests/theme_system_test.cpp)）：
  - 新增混合冒号前缀策略串、`添加字段`、`索引视图` 与迁移标签 helper 的多语言单测，以及暗色主题下 `QTableWidget` 复选框像素亮度验证与 `MigrationCopilotPanel` 无硬编码浅色卡片验证。
- **版本**：升级至 **0.59.96**。
