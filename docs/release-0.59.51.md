# Quesail 0.59.51

Delivers target-schema case preservation for sequence `NEXTVAL` defaults, expanded Sequence IR lowering in routine bodies, warning actionability improvements, and syntax-highlighted, draggable, copy-friendly pending error views:

- **Target Schema Casing & Sequence NEXTVAL IR (`src/core/migration_engine.cpp`, `src/core/migration_ir.cpp`)**:
  - Preserved user-selected lowercase/mixed target schema names (such as `"testaaa"`) consistently in `DEFAULT "<schema>"."<SEQ>".NEXTVAL` column constraints and Dameng identifier case folding instead of mis-folding the qualifier schema to uppercase.
  - Enhanced `DefaultExprIR` parsing (`quoted ."NEXTVAL"`, nested PostgreSQL `nextval(('...'))`, without misclassifying as UUID) and extended `RoutineBodyIR` lowering/rendering to convert `NEXT VALUE FOR`, `nextval(...)`, and `.NEXTVAL` expressions inside trigger and routine bodies across dialects.
- **Migration Warning Audit & Handling (`src/core/migration_ir.cpp`, `src/core/migration_engine.cpp`, `apps/desktop/data_transfer_pane.cpp`)**:
  - Lossless `AS BIGINT` / `AS INT` sequence conversions to Oracle/Dameng remain `AutoSuccess` instead of emitting unnecessary warnings (preserving warnings for narrower types lacking explicit bounds).
  - Warning objects always populate full explanatory reasons in execution reports, Page 3 shows conversion notes above the diff pane, and Page 5 adds detail inspection/jump plus a `确认告警已处理` (`resolveSelectedReportWarning`) action and selectable object detail pane.
- **Page 5 Pending Queue UI Polish (`apps/desktop/data_transfer_pane.hpp`, `apps/desktop/data_transfer_pane.cpp`)**:
  - Upgraded error messages to a mouse-selectable read-only `QPlainTextEdit` for smooth continuous drag selection and copying.
  - Switched both `失败执行 SQL` and `源对象 DDL` panels to syntax-highlighted `SqlEditor` tabs inside a draggable vertical `QSplitter` above the target DDL fix editor.

## 简体中文

交付序列 `NEXTVAL` 默认值目标模式名大小写一致保持、例程/触发器体内序列 IR 完整转换、对象迁移警告可查可处理闭环，以及待处理错误队列的语法高亮、纵向拖拽与连续划选复制升级：

- **模式名大小写一致与序列 NEXTVAL IR 补全（[migration_engine.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine.cpp)、[migration_ir.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_ir.cpp)）**：
  - 修复达梦 `TargetDefault` 下表默认约束 `DEFAULT "模式"."序列".NEXTVAL` 将小写目标模式名（如 `"testaaa"`）误折叠成 `"TESTAAA"` 导致 `-2670 DEFAULT 约束表达式无效` 的问题，使建表、序列默认值、序列定义及外键引用中的模式名完全一致。
  - 增强 `DefaultExprIR` 对带引号 `."NEXTVAL"`、嵌套括号 `nextval(('...'))` 的解析（并移除 `NEXTVAL(` 误判为 UUID 的分支），同时在 `RoutineBodyIR` 中支持函数/存储过程/触发器体内的 `NEXT VALUE FOR`、`nextval(...)` 与 `.NEXTVAL` 统一经 IR 跨方言转换。
- **对象迁移警告排查与闭环处理（[migration_ir.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_ir.cpp)、[migration_engine.cpp](file:///Users/a9/Projects/Quesail/src/core/migration_engine.cpp)、[data_transfer_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_transfer_pane.cpp)）**：
  - `AS BIGINT` / `AS INT` 序列向 Oracle/达梦的无损转换不再误升级为「警告」（仅在较窄整数类型缺少边界等有损情形保留告警）。
  - 执行报告与详情区完整展示告警原因；Page 3 顶部新增可划选复制的转换说明条；Page 5「全部对象处理情况」新增对象详情预览、跳转「查看与处理详情」以及「确认告警已处理」操作。
- **待处理错误队列源/失败 SQL 高亮、高度拖拽与连续划选复制（[data_transfer_pane.hpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_transfer_pane.hpp)、[data_transfer_pane.cpp](file:///Users/a9/Projects/Quesail/apps/desktop/data_transfer_pane.cpp)）**：
  - 将上方错误摘要改为只读可连续鼠标划选复制的 `QPlainTextEdit`。
  - 中部切换为带源/目标方言高亮的 `SqlEditor` 选项卡（「失败执行 SQL」+「源对象 DDL」），并与错误详情及底部「修复目标 DDL」通过纵向 `QSplitter` 自由拖拽调整高度。
