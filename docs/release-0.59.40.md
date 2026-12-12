# Quesail 0.59.40

- PostgreSQL recognizes standalone `ANALYZE`, `ANALYSE`, and `CHECKPOINT`. Statistics targets and versioned options are retained in the intermediate model. `ALTER TABLE … ADD CONSTRAINT … NOT VALID` preserves deferred validation for check and foreign-key constraints.
- MySQL 8.0.19 and later can parse generic `ALTER CONSTRAINT` enforcement and `DROP CONSTRAINT` alongside the existing check-specific forms.
- Oracle and Dameng DM8 accept table-wide trigger enablement and disablement, and named constraint renaming. SQL Server accepts named trigger lists and `ALL` in its table alteration form.

## 简体中文

- PostgreSQL 支持独立的 `ANALYZE`、`ANALYSE` 和 `CHECKPOINT`，IR 保留统计对象、列清单及版本化选项。添加检查约束和外键时支持 `NOT VALID`。
- MySQL 从 8.0.19 起支持按名称修改和删除约束，IR 保留通用约束语法。
- Oracle 和达梦 DM8 支持启用或禁用整张表的触发器，也支持重命名表约束。SQL Server 的 `ALTER TABLE` 支持按名称或使用 `ALL` 批量启停触发器。
