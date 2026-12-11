# Quesail 0.59.31

Object properties now include **Dependencies**, **Dependents** and **Dependency Graph** tabs. Right-clicking a table, view, materialized view, routine, trigger, sequence, package or synonym offers **查看依赖关系** and **查看被依赖关系**, and opens the properties dialog on the matching tab. The graph is directed: the arrow points at the object that is referenced. The graph tab shows the current object's one-hop neighbourhood first; **加载完整依赖图** reads the database-wide graph on demand, with bounded node and edge counts and a truncation notice when the limit is reached.

Dependencies are read from database metadata where the product exposes a dependency catalog, including MySQL/MariaDB, the PostgreSQL family, SQL Server, the Oracle family, Db2, Firebird, SQLite, H2/HSQL/Derby, DuckDB, ClickHouse, Snowflake, BigQuery, Trino/Presto, Hive/Spark/Databricks/Impala, Teradata, Vertica, Exasol, SAP HANA, Informix, Cassandra, Databend, GBase, Redshift and Hologres. When a catalog is unavailable, Quesail conservatively parses object definitions for relation references. System schemas are excluded, permission failures are reported in the tab, and reads stay on the worker thread. The dependency graph does not edit the database.

## 简体中文

数据库对象属性新增 **依赖关系**、**被依赖关系** 和 **依赖图** 标签页。表、视图、物化视图、例程、触发器、序列、程序包或同义词的右键菜单新增 **查看依赖关系** 和 **查看被依赖关系**，打开属性窗口时直接切换到对应标签页。依赖图是有向图，箭头指向被引用的对象。依赖图标签页先显示当前对象的一层关系；点击 **加载完整依赖图** 才会读取整个数据库的依赖关系。对象数和关系数都有上限，超过上限时会提示结果已截断。

依赖关系优先从数据库的依赖目录读取，覆盖 MySQL/MariaDB、PostgreSQL 系、SQL Server、Oracle 系、Db2、Firebird、SQLite、H2/HSQL/Derby、DuckDB、ClickHouse、Snowflake、BigQuery、Trino/Presto、Hive/Spark/Databricks/Impala、Teradata、Vertica、Exasol、SAP HANA、Informix、Cassandra、Databend、GBase、Redshift、Hologres 等产品。数据库没有依赖目录或当前账号无法读取时，会保守地解析对象定义中的关系引用。系统 Schema 不包含在完整依赖图中；权限或定义不可读会在标签页中说明。读取工作保持在工作线程，依赖图只读，不会修改数据库。
