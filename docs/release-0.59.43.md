# Quesail 0.59.43

- SQL Server supports `ALTER TABLE … SWITCH`, including source and destination partition expressions and low-priority lock options. Local analysis checks known table shapes and partition number bounds.
- PostgreSQL supports `ALTER TABLE … SET LOGGED` and `SET UNLOGGED`. Script analysis carries table persistence into publication checks and restores it on rollback.
- Oracle supports online constraint drops, including index preservation and cascade options supported by the server.
- PostgreSQL 19 diagnostics distinguish the withdrawn `FOR PORTION OF` beta syntax from released features.
- Dameng supports existence guards for adding and dropping columns. Grouped additions skip existing columns individually.

## 简体中文

- SQL Server 支持切换整表或分区，保留两端分区表达式及低优先级锁选项，并校验已知表结构和分区编号。
- PostgreSQL 支持切换表的日志持久性，脚本上下文将其用于逻辑复制发布校验，也会在事务回滚后恢复。
- Oracle 支持在线删除约束，保留索引处置与级联选项。
- PostgreSQL 19 对测试版撤回的 `FOR PORTION OF` 给出专门诊断。
- 达梦支持带存在性条件的列变更，分组加列只跳过已经存在的列。
