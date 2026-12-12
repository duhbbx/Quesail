# Quesail 0.59.39

- MySQL recognizes column and table `CHECK` enforcement and the `ALTER CHECK` and `DROP CHECK` actions. The compiler checks their MySQL 8.0.16 version boundary.
- PostgreSQL recognizes `DROP INDEX CONCURRENTLY`, preserves the concurrency flag in the SQL model, and detects its use inside an explicit transaction. It also supports validating and renaming table constraints.
- Oracle and Dameng DM8 recognize standalone trigger enablement, disablement, and compilation. Oracle retains its PL/SQL compiler options, and DM8 retains `COMPILE DEBUG`.
- SQL Server recognizes single, multiple, and all-trigger enablement and disablement at relation, database, and server scope. Catalog-backed analysis can report a missing target relation.

## 简体中文

- MySQL 支持列级和表级 `CHECK` 的强制执行选项，以及修改和删除检查约束。解析器检查 MySQL 8.0.16 的版本门槛。
- PostgreSQL 支持并发删除索引，保留并发选项，检查显式事务内误用，并支持校验和重命名表约束。
- Oracle 和达梦 DM8 支持启用、禁用和编译触发器。Oracle 保留 PL/SQL 编译选项，达梦保留 `COMPILE DEBUG`。
- SQL Server 支持在表或视图、数据库和服务实例作用域启用或禁用触发器。目录完整时，语义分析可报告不存在的目标表或视图。
