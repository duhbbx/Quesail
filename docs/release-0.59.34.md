# Quesail 0.59.34

The SQL code completion popup has been redesigned as a rounded single-border card with color-coded object badges, kind pills, matched-prefix highlighting, wider dynamic sizing, and an integrated footer showing item details and keyboard hints without overlapping the item list.

Scoped table columns, aliases, and catalog objects now consistently rank ahead of general built-in functions and predicates, and SQL Server / index table hints are no longer suggested after clause keywords such as `WHERE`.

Completion can now be triggered directly at the current cursor position without typing a space or extra characters—using `Option+Space`, `Option+/`, or `Option+Esc` on macOS (`Ctrl+Space`, `Alt+/`, or `Alt+Esc` on Windows and Linux), as well as via the editor context menu (`补全 SQL`) and the `Edit` menu. Pressing `Backspace` while the completion popup is open also refreshes candidates in place.

## 简体中文

SQL 代码补全候选列表重绘为单层圆角卡片样式，包含按对象类型区分的彩色徽标、类型标签、匹配前缀高亮、更宽敞的自适应布局，以及与列表严格分隔、不会互相遮挡的底部注释与快捷键提示栏。

同时优化了候选排序与上下文判断：当前作用域的字段、别名与目录对象会稳定排在通用内置函数与谓词之前，`WHERE` 等子句关键字后不再误弹出表提示（如 `WITH`）。

在当前光标位置无需输入空格或字符即可直接触发候选列表：macOS 支持 `Option+Space`、`Option+/` 和 `Option+Esc`（Windows / Linux 支持 `Ctrl+Space`、`Alt+/` 和 `Alt+Esc`），同时支持编辑器右键菜单与“编辑”菜单中的“补全 SQL”。在候选列表展开时按 `Backspace` 退格也会实时刷新过滤结果。
