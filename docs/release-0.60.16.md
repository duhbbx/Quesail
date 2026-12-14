# Quesail 0.60.16

## 表权限设置弹窗交互与布局优化

- **用户 / 角色可筛选下拉框**：[table_task_dialog.hpp](../apps/desktop/table_task_dialog.hpp) 与 [table_task_dialog.cpp](../apps/desktop/table_task_dialog.cpp) 将“设置权限”弹窗中的 `User / Role` 输入框升级为可编辑、支持包含匹配的 `Select` 下拉控件（保留手动输入与一键清空），并在后台线程池异步读取服务端账号目录以及合并表权限查询返回的主体列表；选择 MySQL / MariaDB / GBase 8a 账号或双击下方权限明细行时自动拆填 `用户名` 与 `账号主机`。
- **布局防裁切与权限明细表列宽自适应**：调整表单行距、复选框最小高度与多列网格排布，消除“撤销所选权限（Revoke Selected Privileges）”底部裁切；为“当前表权限”增加标题与行斑马纹，隐藏垂直表头并在数据重置或任务完成时按表头多行文本宽度自动调整列宽（避免 `permission_name` 等列名被截断）。
- **准确的用户 / 角色空值校验提示与国际化**：[table_actions.cpp](../src/core/table_actions.cpp) 为 `GrantPrivileges` 增加 `validGranteeName(...)`（空值提示改为 `请选择或输入用户 / 角色` 而非误报 `请填写有效表名`），补齐全部 8 个语言包共 `21,870` 条目至 100.0%，并在 [theme_system_test.cpp](../tests/theme_system_test.cpp) 新增 `grantPrivilegesDialogLayoutAndDropdown` 回归测试。
