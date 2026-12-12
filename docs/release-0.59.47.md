# Quesail 0.59.47

- PostgreSQL supports changing a table's access method and tablespace, with version-aware handling of the default access method and partitioned tables.
- PostgreSQL can move all tables from one tablespace to another while preserving role filters and the NOWAIT lock option.
- Dameng supports ALTER COLUMN visibility, nullability, renaming, and DEFAULT ON NULL. The IR preserves the distinction between an omitted value and an explicit NULL.

## 简体中文

- PostgreSQL 支持修改表访问方法和表空间，并按服务器版本检查默认访问方法及分区表限制。
- PostgreSQL 支持批量迁移表空间，保留角色筛选和 NOWAIT 锁选项。
- 达梦支持修改字段可见性、可空性、重命名及 DEFAULT ON NULL。IR 保留省略字段值与显式传入 NULL 的区别。
