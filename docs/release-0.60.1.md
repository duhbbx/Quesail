# Quesail 0.60.1

## 变更说明

- **DDL 触发器与表子对象右键菜单动态组合翻译**：
  - [i18n.cpp](file:///Users/a9/Projects/Quesail/src/core/i18n.cpp)：在动词组合规则中补充 `启用`、`禁用`、`重命名`、`设计`，并支持非 CJK 名词后缀（如 `Schema`）及复合对象名回退翻译，修复 `启用DDL 触发器`、`禁用DDL 触发器`、`级联删除Schema` 等组合菜单项的 8 语种翻译。
  - [navigation_actions.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/navigation_actions.cpp)：对触发器启停、表子对象启停/编辑/删除及 CockroachDB 提示文案统一应用 `quesail::trText(...)`。
- **级联删除与对象属性/浏览界面国际化**：
  - [object_dialogs.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/object_dialogs.cpp) 与 [namespace_dialog.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/namespace_dialog.cpp)：修复单对象/批量对象级联删除、重命名弹窗标题、确认按钮、动态提示及 Db2 Schema 多行说明的翻译与提取。
  - [objects_controller.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/objects_controller.cpp)、[objects_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/objects_pane.cpp) 与 [object_management.cpp](file:///Users/a9/Projects/Quesail/src/core/object_management.cpp)：补全对象浏览器标签标题 `对象`、定义预览占位符 `选择对象查看定义`、`根据目录中的表结构生成` 及静态属性描述字段的国际化。
  - [data_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_pane.cpp) 与 [query_pane.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/query_pane.hpp)：修复动态重建下拉框后出现的 `筛选字段`、`按主键排序` 与 `数据` / `结构` 等标签页标题及提示文本的国际化。
- **国际化提取、回归测试与 8 语种对齐**：
  - [i18n_fk_test.cpp](file:///Users/a9/Projects/Quesail/tests/i18n_fk_test.cpp)：补充上述词条的英文翻译与零 CJK 残留回归断言，同步更新 8 语种译文包（`19,568` 词条 100.0% 覆盖）。
