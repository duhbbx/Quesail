# Quesail 0.60.8

## 变更说明

- **ER 图全局主题适配与视图标题国际化修复**：
  - [components.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/components.hpp) 与 [er_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/er_pane.cpp)：移除 `erToolbar` 上硬编码的浅色样式表，将 `erToolbar`、`erViewToolbar` 与 `erStatus` 统一纳入全局 QSS 主题令牌；补充 `ErPane::changeEvent()` 与动态“显示注释 / 隐藏注释”按钮重译。
  - [er_canvas.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/er_canvas.hpp)、[er_canvas.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/er_canvas.cpp) 与 [main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp)：重构 ER 画布配色为基于 `quesail::activeThemeSpec()` 的 `ErPalette`，消除所有硬编码浅色/白色常量；视图卡片前缀“视图 · ”接入 `quesail::trText(...)`，并响应主题/语言实时切换及标签页惰性刷新。
  - [theme_system_test.cpp](file:///Users/a9/Projects/Quesail/tests/theme_system_test.cpp)：新增 `erPaneAndCanvasFollowAllFourThemes` 回归测试，校验 4 套内置主题下 ER 画布背景、卡片表面颜色和工具栏样式随主题正确渲染。
- **导航树“新建对象”子菜单与创建动作对象图标化**：
  - [navigation_actions.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_actions.cpp)：新增 `objectKindActionIcon(...)`，使“新建对象”子菜单内的视图、物化视图、函数、存储过程、触发器、序列、事件等创建项，以及新建序列、新建包体、新建子对象、CQL/MongoDB/表空间等创建菜单显示对应的对象专属图标。
  - [ui_test.cpp](file:///Users/a9/Projects/Quesail/tests/ui_test.cpp)：新增 `newObjectSubmenuUsesObjectSpecificIcons` 回归测试，校验“新建对象”子菜单各创建项使用对象专属图标。
- **表任务弹框、只读 DDL 状态提示、数据生成与表设计器国际化补全**：
  - [table_task_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/table_task_dialog.cpp) 与 [data_generation.cpp](file:///Users/a9/Projects/Quesail/src/core/data_generation.cpp)：为数据字典等表任务异常提示（“请选择具体的表或设备”）及占位 SQL 注释补充 `quesail::trText(...)`；将数据生成器中的规则标签（“数据库默认值”“正则文本”“数值分布”“递增整数”等）、分布方式（“均匀”“偏低”“偏高”“钟形”）及估算报告附加说明全部纳入多语言翻译。
  - [sql_formatting.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/sql_formatting.cpp)：为“已将%1设为默认 DDL 显示方式”的参数“格式化 / 原始”补充 `quesail::trText(...)`。
  - [table_pane.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/table_pane.hpp)、[table_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/table_pane.cpp)、[main_window.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/main_window.cpp) 与 [navigation_actions.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_actions.cpp)：翻译表设计器“添加 / 删除%1”、“搜索%1”（如“排序规则”选择器）与“新建表”初始标签标题，补充 `TablePane::changeEvent(LanguageChange)` 实时重译，并为导航树“新建 / 删除 / 级联删除%1”的 `%1` 参数补充 `quesail::trText(...)`。
