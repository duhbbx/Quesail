# Quesail 0.59.41

- PostgreSQL supports `CLUSTER` for a relation or all previously clustered relations. The IR retains the selected index and verbosity, and script analysis checks transaction restrictions.
- SQL Server preserves constraint enforcement and existing-row validation independently for `CHECK CONSTRAINT`, `NOCHECK CONSTRAINT`, and explicit validation on `ALTER TABLE … ADD`.
- Oracle and Dameng DM8 support named constraint enablement and disablement, including their different placement of the validation option.
- MySQL supports `ALTER TABLE … ENABLE KEYS` and `DISABLE KEYS` for MyISAM index maintenance.

## 简体中文

- PostgreSQL 支持单表及数据库级 `CLUSTER`，IR 保留索引和详细输出选项，脚本分析检查事务限制。
- SQL Server 的约束状态和历史数据校验分别进入 IR，并支持在 `ALTER TABLE … ADD` 时显式选择是否校验。
- Oracle 和达梦 DM8 支持按名称启用或禁用约束，并保留各自的校验选项位置。
- MySQL 支持 MyISAM 的 `ENABLE KEYS` 和 `DISABLE KEYS` 语法。
