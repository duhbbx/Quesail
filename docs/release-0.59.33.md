# Quesail 0.59.33

Built-in system database and schema filtering now covers all integrated relational databases more consistently across both the navigation tree and the query database/schema switcher, accompanied by a complete reference table in `docs/relational-system-namespaces.md`.

The update fixes openGauss built-in schema filtering, adds SQL Server `guest` and fixed database-role schemas (`db_*`), and covers SingleStore, Hologres, YugabyteDB (`system_platform`), CockroachDB (`pg_extension`), KingbaseES (`security` and system audit schemas), OceanBase (`__public`), PolarDB (`__recycle_bin__`), TDSQL (`tdsqlsys`), YashanDB (`SYSBACKUP`), Db2 (`NULLID`, `SQLJ`, `SYSIBMINTERNAL`), XuguDB (`SYSSSO`, `SYSAUDITOR`), and modern Oracle system accounts while preserving default user namespaces such as `public`, `dbo`, `main`, `APP`, `USER`, and XuguDB `SYSTEM`/`SYSDBA`.

## 简体中文

内置系统数据库与 Schema 过滤现已更完整地覆盖所有已接入的关系型数据库，同时作用于左侧导航树与查询页库/Schema 切换器，并在 `docs/relational-system-namespaces.md` 中沉淀了完整的统计清单与边界规范。

本次更新修复了 openGauss 内置系统 Schema 的过滤漏判，补齐了 SQL Server 的 `guest` 与固定角色 Schema（`db_*`），并新增或完善了 SingleStore、Hologres、YugabyteDB（`system_platform`）、CockroachDB（`pg_extension`）、金仓 KingbaseES（`security` 库及系统审计/兼容 Schema）、OceanBase（`__public`）、PolarDB（`__recycle_bin__`）、TDSQL（`tdsqlsys`）、崖山 YashanDB（`SYSBACKUP`）、IBM Db2（`NULLID`、`SQLJ`、`SYSIBMINTERNAL`）、虚谷 XuguDB（`SYSSSO`、`SYSAUDITOR`）以及 Oracle 12c+ 系统账号的过滤，同时保留 `public`、`dbo`、`main`、`APP`、`USER` 及虚谷 `SYSTEM`/`SYSDBA` 等默认用户工作空间不被误隐藏。
