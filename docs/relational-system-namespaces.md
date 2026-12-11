# 关系型数据库系统 Database 与 Schema 统计及过滤规范

本文档统计 Quesail 当前已接入的关系型数据库（含主流关系型、国产关系型、轻量/嵌入式以及兼容 MySQL/PostgreSQL 协议的分布式/HTAP 引擎）中属于**系统内置或自带管理用途**的 Database、Schema 与目录对象规则，用于左侧导航树和查询连接/库/Schema 切换器在关闭“显示系统对象”时自动过滤。

---

## 一、过滤架构与代码入口

1. **核心判定入口**（`src/core/database_tools.cpp`）：
   - `quesail::isSystemCatalogNode(DatabaseKind driver, const CatalogNode &node)`：统一判定任意目录节点是否属于系统对象；当 `node` 为 `database` / `schema` 或其子节点时，分别提取 `database` 与 `schema` 字段交给下述两个函数判定。
   - `search_detail::isSystemDatabase(DatabaseKind driver, const QString &database)`：判定系统级 Database / Catalog / Namespace。
   - `isSystemSchema(DatabaseKind driver, const QString &schema)`：判定系统级 Schema / Owner。
2. **专用辅助判定**：
   - `interSystemsSystemSchema`（`src/core/intersystems.cpp`）：InterSystems IRIS / Caché 系统 Schema。
   - `accessSystemName`（`src/core/access.cpp`）：Microsoft Access 系统表与临时表前缀（`MSys*`、`~*`）。
   - `xuguSystemObject` / `informixSystemObject`（`src/core/jdbc_catalog.cpp`、`src/core/informix.cpp`）：在表/视图目录属性上标记系统对象。
3. **UI 消费位置**（受 `preferences_.objectNavigation.showSystemObjects` 控制）：
   - 左侧导航树：`NavigationPane::updateTreePresentation()`（`apps/desktop/navigation_pane.cpp`）调用 `quesail::isSystemCatalogNode(...)` 隐藏系统库、系统 Schema 及系统对象。
   - 顶部/查询页数据库与 Schema 切换器：`MainWindow::showNamespaceChoice()` / `MainWindow::configureQueryContext()`（`apps/desktop/query_context_controller.cpp`）以 `{"database", name, name}` 与 `{"schema", name, database, name}` 构造节点调用 `isSystemCatalogNode` 过滤下拉选项。

---

## 二、按数据库家族统计的系统 Database 与 Schema

### 1. MySQL 家族（Database 即 Schema，单层）

| 数据库 (`DatabaseKind`) | 系统 / 自带 Database | 说明与实现细节 |
| --- | --- | --- |
| **MySQL / CustomMySql / MariaDB / GreatSQL / PolarDB-X 标准版** (`MySQL`, `CustomMySql`, `MariaDB`, `GreatSql`, `PolarDbXStandard`) | `information_schema`, `mysql`, `performance_schema`, `sys` | 标准 MySQL 4 个系统库 |
| **TiDB** (`TiDB`) | 上述 4 个 + `metrics_schema`, `inspection_schema` | 包含 TiDB 监控与诊断库 |
| **OceanBase MySQL 模式** (`OceanBase`) | `oceanbase`, `__recyclebin`, `sys`, `lbacsys`, `oraauditor`, `sys_external_tbs`, `ocs`, `information_schema`, `mysql`, `performance_schema`, `__public` | `isOceanBaseSystemNamespace` 统一匹配（大小写不敏感） |
| **PolarDB MySQL** (`PolarDbMySql`) | MySQL 4 个 + `__recycle_bin__` | 含开启回收站后的 `__recycle_bin__` |
| **PolarDB-X / DRDS** (`PolarDbX`) | MySQL 4 个 + `__cdc__`, `__meta_db__`, `__recycle_bin__` | 含分布式 CDC、元数据库与回收站库 |
| **腾讯云 TDSQL MySQL** (`TdSql`) | MySQL 4 个 + `sysdb`, `__tencentdb__`, `__recyclebin`, `tdsqlsys` | 含 TDSQL 内核与回收站库 |
| **金篆 GoldenDB** (`GoldenDb`) | MySQL 4 个 + `system`, `outln`, `xdb`, `dbsnmp`, `audsys` | 兼容节点元信息与 Oracle 兼容内置库 |
| **Dolt** (`Dolt`) | MySQL 4 个 + `dolt_cluster` | 判定前通过 `database.section('/', 0, 0)` 剥离 `/branch` 后缀；对象级另过滤 `dolt_*` |
| **南大通用 GBase 8a** (`GBase8a`) | `gbase`, `gclusterdb`, `gctmpdb`, `information_schema`, `performance_schema`, `sys` | 含分布式集群协调库与临时库 |
| **SingleStore** (`SingleStore`) | `information_schema`, `memsql`, `cluster`, `performance_schema` | 含 SingleStore 集群元数据与性能库 |

---

### 2. PostgreSQL 家族（Database → Schema 两层）

**PG 家族通用内置规则**：
- **通用系统 Database**：`template0`, `template1`（*注意：`postgres` 为默认连接与维护库，保留显示以便用户连接和切换*）
- **通用系统 Schema**：`pg_catalog`, `information_schema`, `pg_toast`, `pg_temp_*`, `pg_toast_temp_*`（*注意：`public` 为默认用户 Schema，必须保留*）

| 数据库 (`DatabaseKind`) | 额外系统 Database | 额外系统 Schema | 备注 |
| --- | --- | --- | --- |
| **PostgreSQL / CustomPostgres** (`PostgreSQL`, `CustomPostgres`) | 仅通用 | 仅通用 | 连接目录亦过滤 `NOT datistemplate`（部分驱动分支） |
| **TimescaleDB** (`TimescaleDb`) | 仅通用 | `_timescaledb_*`, `timescaledb_information`, `timescaledb_experimental` | 含超表内部分块 Schema `_timescaledb_internal` 等 |
| **CockroachDB** (`CockroachDb`) | `system` | `crdb_internal`, `pg_extension` | `defaultdb` / `postgres` 保留 |
| **YugabyteDB YSQL** (`YugabyteDb`) | `system_platform` | 仅通用 | `yugabyte` / `postgres` 保留 |
| **KWDB** (`KwDb`) | `system`, `postgres`, `template0`, `template1` | `pg_catalog`, `information_schema`, `kwdb_internal`, `pg_temp*` | `defaultdb` 保留 |
| **DoltgreSQL** (`Doltgres`) | 仅通用 | `dolt` | 对象级另过滤 `dolt_*` |
| **PolarDB PostgreSQL** (`PolarDbPostgres`) | 仅通用 | `sys`, `polar_catalog`, `polar_ivm`, `polar_matview`, `polar_matview_monitor`, `polar_autonest_dimv`, `polar_feature_utils`, `wmsys` | 目录 SQL 另排除包对应隐式命名空间 |
| **IvorySQL** (`IvorySql`) | 仅通用 | `sys` | Oracle 兼容模式系统 Schema |
| **瀚高 HighGo** (`HighGo`) | 仅通用 | `sys`, `hg_catalog`, `hg_security`, `hg_audit` + 兼容包 Schema（`dbms_alert`, `dbms_assert`, `dbms_output`, `dbms_pipe`, `dbms_random`, `dbms_utility`, `mysql`, `oracle`, `oracle_catalog`, `plunit`, `plvchr`, `plvdate`, `plvlex`, `plvstr`, `plvsubst`, `utl_file`, `wmsys`） | 兼容包 Schema 按精确名称匹配 |
| **OpenTenBase** (`OpenTenBase`) | 仅通用 | 通用 | 目录 SQL 另排除 `pg_package` 对应命名空间 |
| **金仓 KingbaseES** (`Kingbase`) | `template0`, `template1`, `security` | `sys`, `sys_catalog`, `plsql_debug`, `sys_temp_*`, `sys_toast*`, `sysaudit`, `sysmac`, `xlog_record_read`, `src_restrict` + PG 通用 | 目录 SQL 另过滤 `NOT datistemplate`；`kingbase` / `test` 保留 |
| **优炫 UXDB** (`UxDb`) | `template0`, `template1` | `information_schema`, `sys`, `ux_catalog`, `uxaudit`, `ux_toast*`, `ux_temp_*`, `plsql_debug*` + PG 通用 | 目录 SQL 另过滤 `NOT datistemplate` |
| **阿里云 Hologres** (`Hologres`) | `template0`, `template1` | `information_schema`, `pg_catalog`, `pg_toast`, `pg_temp_*`, `pg_toast_temp_*`, `hologres`, `hologres_statistic`, `hologres_streaming_mv`, `hg_recyclebin` | `postgres` 保留 |

---

### 3. openGauss / GaussDB 家族（Database → Schema 两层）

| 数据库 (`DatabaseKind`) | 系统 Database | 系统 Schema |
| --- | --- | --- |
| **openGauss / 华为 GaussDB / 云和恩墨 MogDB / 海量 Vastbase / 南大通用 GBase 8c** (`OpenGauss`, `GaussDb`, `MogDb`, `Vastbase`, `GBase8c`) | `template0`, `template1` | `information_schema`, `pg_*`（含 `pg_catalog`, `pg_toast`, `pg_temp_*` 等）, `db4ai`, `snapshot`, `sys`, `sqladvisor`, `blockchain`, `dbe_*`（如 `dbe_perf`, `dbe_pldeveloper`, `dbe_sql_util`, `dbe_pldebugger`, `dbe_xml`）, `gs_*`（如 `gs_package`）, `cstore`, `pkg_service` |

---

### 4. Oracle 及类 Oracle 家族（连接下直接列 Schema / Owner）

| 数据库 (`DatabaseKind`) | 系统 / 自带 Schema（Owner，大小写不敏感） |
| --- | --- |
| **Oracle** (`Oracle`) | `SYS`, `SYSTEM`, `OUTLN`, `XDB`, `MDSYS`, `CTXSYS`, `ORDSYS`, `DBSNMP`, `AUDSYS`, `GSMADMIN_INTERNAL`, `OJVMSYS`, `WMSYS`, `LBACSYS`, `APPQOSSYS`, `DVSYS`, `DVF`, `GGSYS`, `ORDDATA`, `ORDPLUGINS`, `OLAPSYS`, `ANONYMOUS`, `SYSBACKUP`, `SYSDG`, `SYSKM`, `SYSRAC`, `SYS$UMF`, `DIP`, `XS$NULL`, `GSMCATUSER`, `GSMUSER`, `GSMROOTUSER`, `REMOTE_SCHEDULER_AGENT`, `DBSFWUSER`, `SI_INFORMTN_SCHEMA`, `SPATIAL_CSW_ADMIN_USR`, `SPATIAL_WFS_ADMIN_USR`, `MDDATA`, `EXFSYS`, `SYSMAN`, `MGMT_VIEW`, `TSMSYS`, `OWBSYS`, `OWBSYS_AUDIT`, `APEX_PUBLIC_USER`, `FLOWS_FILES`, `VECSYS`, `GGSHAREDCAP`, `DGPDB_INT` |
| **OceanBase Oracle 模式** (`OceanBaseOracle`) | 上述 Oracle 系统 Owner + `OCEANBASE`, `__RECYCLEBIN`, `SYS`, `LBACSYS`, `ORAAUDITOR`, `SYS_EXTERNAL_TBS`, `OCS`, `INFORMATION_SCHEMA`, `MYSQL`, `PERFORMANCE_SCHEMA`, `__PUBLIC` |
| **达梦 DM8** (`Dameng`) | `SYS`, `SYSDBA`, `SYSAUDITOR`, `SYSSSO`, `SYSDBO`, `CTISYS`, `SYSGEO`, `SYSGEO2`, `SYSJOB`, `SYSBM`, `SYSMAIL`, `SYSRESOURCE`（对象级另过滤 `MTAB$_*`, `MLOG$_*` 及 `SYS_C*` 系统索引） |
| **崖山 YashanDB** (`YashanDb`) | `SYS`, `SYSAUDITOR`, `SYSSSO`, `SYSBACKUP` |

---

### 5. SQL Server（Database → Schema 两层）

| 层级 | 系统 / 自带名称 | 说明 |
| --- | --- | --- |
| **Database** (`SQLServer`) | `master`, `model`, `msdb`, `tempdb` | 复制/托管实例可能出现的 `distribution`、`rdsadmin` 视管理需求决定，目前保留这 4 个核心系统库 |
| **Schema** (`SQLServer`) | `sys`, `INFORMATION_SCHEMA`, `guest`, `db_owner`, `db_accessadmin`, `db_securityadmin`, `db_ddladmin`, `db_backupoperator`, `db_datareader`, `db_datawriter`, `db_denydatareader`, `db_denydatawriter` | 含内置 `guest` 与 9 个固定数据库角色 Schema；**`dbo` 为默认用户 Schema，必须保留** |

---

### 6. IBM 系列与其他国产 / 商业 / 分布式关系型

| 数据库 (`DatabaseKind`) | 层级 | 系统 Database | 系统 Schema / 对象规则 |
| --- | --- | --- | --- |
| **IBM Db2** (`Db2`) | Schema | 无 | `SYSCAT`, `SYSSTAT`, `SYSIBM`, `SYSIBMADM`, `SYSIBMTS`, `SYSPROC`, `SYSFUN`, `SYSPUBLIC`, `SYSTOOLS`, `DB2QP`, `SYSIBMINTERNAL`, `NULLID`, `SQLJ` |
| **IBM Informix / 南大通用 GBase 8s** (`Informix`, `GBase8s`) | Database → Schema | `sysmaster`, `sysadmin`, `sysutils`, `sysuser` | 表/视图等对象级通过 `informixSystemObject` 属性标记（不按 `informix`/`gbasedbt` Schema 名称硬过滤，避免隐藏同名用户业务表） |
| **神通 OSCAR** (`Oscar`) | Schema | 无 | `INFO_SCHEM`, `INFORMATION_SCHEMA`, `SYS`, `SYS_CATALOG`, `SYS_TOAST`, `PG_CATALOG`, `PG_TOAST`, `SYS_TEMP_*`, `PG_TEMP_*` |
| **科蓝 SUNDB** (`SunDb`) | Schema | 无 | `DEFINITION_SCHEMA`, `DICTIONARY_SCHEMA`, `FIXED_TABLE_SCHEMA`, `INFORMATION_SCHEMA`, `PERFORMANCE_VIEW_SCHEMA`, `SYS`, `SYSTEM` |
| **虚谷 XuguDB** (`XuguDb`) | Database → Schema | 不按库名过滤（见边界说明） | 系统 Schema：`SYSSSO`, `SYSAUDITOR`；系统表/视图通过 `ALL_TABLES.IS_SYS` / `ALL_VIEWS.IS_SYS` 标记为 `xuguSystemObject` |
| **Firebird** (`Firebird`) | 单库无 Schema | 无 | 按对象前缀过滤：`RDB$*`, `MON$*`, `SEC$*` |
| **InterSystems IRIS / Caché** (`Iris`, `Cache`) | Namespace → Schema | `%SYS`（`USER` 保留） | `%*` 前缀、`INFORMATION_SCHEMA`, `SYS`, `SECURITY`, `CONFIG`, `BACKUP`, `JOURNAL`, `OAUTH2`, `MONITORTOOLS`, `SQLCI`, `SQLCIPERFORMANCE`, `SQLCISTATS` |
| **Google Cloud Spanner** (`Spanner`, `SpannerPostgres`) | Schema | 无 | `INFORMATION_SCHEMA`, `SPANNER_SYS`（PG 方言另含 `pg_catalog`） |
| **SAP HANA** (`SapHana`) | Schema | 无 | `SYS`, `INFORMATION_SCHEMA`, `_SYS_*` |

---

### 7. 轻量 / 嵌入式与通用 JDBC

| 数据库 (`DatabaseKind`) | 层级 | 系统 Database | 系统 Schema / 对象规则 |
| --- | --- | --- | --- |
| **SQLite / rqlite / Turso / Cloudflare D1** (`SQLite`, `Rqlite`, `Turso`, `CloudflareD1`) | 单库（`main`） | 无（`main` 保留） | 系统表/索引过滤 `sqlite_*` 及内置函数 `builtin` |
| **DuckDB** (`DuckDb`) | 当前库 → Schema | 无（目录 SQL 已限定 `catalog_name = current_database()`） | `information_schema`, `pg_catalog`（`main` 保留） |
| **H2 / H2 Legacy** (`H2`, `H2Legacy`) | Schema | 无 | `INFORMATION_SCHEMA`（`PUBLIC` 保留） |
| **HSQLDB / HyperSQL** (`HsqlDb`) | Schema | 无 | `INFORMATION_SCHEMA`, `SYSTEM_SCHEMA`, `SYSTEM_LOBS`, `DEFINITION_SCHEMA`, `SESSION`, `SQLJ`（`PUBLIC` 保留） |
| **Apache Derby** (`Derby`) | Schema | 无 | `SYS*`, `SQLJ`, `NULLID`, `SESSION`（`APP` 保留） |
| **Microsoft Access** (`Access`) | 单库无 Schema | 无 | 系统表与临时对象过滤 `MSys*`、`~*` |
| **Custom JDBC / JDBCX** (`CustomJdbc`, `JdbcX`) | 通用 Schema | 无 | `pg_*`, `information_schema`, `sys`, `syscat`, `sysfun`, `sysibm`, `sysibmadm`, `sysibmadmin`, `sysproc`, `sysstat`, `syscs_diag`, `syscs_util` |

---

## 三、重要边界与注意事项

1. **必须保留的默认用户命名空间**（严禁当作系统对象隐藏）：
   - PostgreSQL 系：`public`
   - SQL Server：`dbo`
   - H2 / HSQLDB：`PUBLIC`
   - SQLite / DuckDB：`main`
   - Apache Derby：`APP`
   - InterSystems IRIS / Caché：`USER`
2. **保留作为默认连接库的数据库**（不自动隐藏）：
   - PostgreSQL 系：`postgres`（仅 KWDB 因以 `defaultdb` 为业务库而把 `postgres` 归入系统库）
   - CockroachDB / KWDB：`defaultdb`
   - YugabyteDB：`yugabyte`
3. **虚谷 XuguDB 的 `SYSTEM` 库与 `SYSDBA` Schema**：
   - XuguDB 默认连接库为 `SYSTEM`（`jdbc:xugu://host:5138/SYSTEM`），且 `isSystemCatalogNode` 会对所有子节点继承检查 `node.database`。若把 `SYSTEM` 库标记为系统库，会导致该库下的全部 Schema 与用户表一并被隐藏/只读锁死。
   - 不少测试与用户环境也会直接在 `SYSDBA` Schema 下建表，因此 XuguDB 不隐藏 `SYSTEM` 库和 `SYSDBA` Schema，仅隐藏 `SYSSSO`、`SYSAUDITOR` 并依赖目录查询中的 `IS_SYS` 字段过滤系统表/视图。
4. **达梦 `SYSDBA` 说明**：
   - `isSystemSchema(DatabaseKind::Dameng, ...)` 当前将 `SYSDBA` 归为系统 Schema（已有单测约束，且兼容常规只读保护）。若部分业务场景直接在 `SYSDBA` 下建业务表，可在导航树开启“显示系统对象”查看。
5. **Oracle 12c+ 动态识别延伸方向**：
   - 当前 Oracle 连接目录查询 `all_users` 按静态系统用户清单过滤；后续若需要覆盖用户自定义或补丁新增的 Oracle 维护账号，可在 12c+ 版本上按 `ALL_USERS.ORACLE_MAINTAINED = 'Y'` 标记属性作为补充（11g 仍回退静态清单）。
6. **SQL Server `distribution` / `rdsadmin`**：
   - 复制分发库 `distribution` 与云厂商托管库 `rdsadmin` 未一刀切隐藏，避免影响需要排查分发或托管任务的 DBA。

---

## 四、新增关系型驱动时的接入检查清单

1. 在 `include/quesail/database_types.hpp` 确认所属家族辅助函数（如 `isMySqlFamily`、`usesPostgresCompatibleSql`、`usesGaussCatalog`、`usesOracleSql` 等）。
2. 在 `src/core/database_tools.cpp` 中核对 `search_detail::isSystemDatabase` 与 `isSystemSchema` 是否覆盖该引擎的自带系统库和系统 Schema，并确认不会误伤默认用户 Schema（如 `public`、`dbo`、`main`）或唯一默认连接库（如 `SYSTEM`）。
3. 若引擎存在前缀型系统表或仅靠系统视图布尔列区分系统对象，在 `isSystemCatalogNode` 补充对象级判定（如 `xuguSystemObject`）。
4. 在 `tests/core_test.cpp` 为新引擎补充系统库/Schema 的正反例单元测试。
5. 同步更新本文档对应表格。
