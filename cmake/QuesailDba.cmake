# Standalone DBA tooling static library (extracted from quesail_core, ADR-0012).
# Zero-inbound-ref leaf DBA modules live here so headless binaries (quesail-cli,
# quesail-worker, quesail-federate, quesail-local-databases) do not link them.

set(quesail_dba_sources
    src/core/postgres_dba.cpp
    src/core/mysql_dba.cpp
    src/core/oceanbase_dba.cpp
    src/core/tidb_dba.cpp
    src/core/cn_pg_dba.cpp
    src/core/clickhouse_dba.cpp
    src/core/db2_dba.cpp
    src/core/saphana_dba.cpp
    src/core/newsql_dba.cpp
    src/core/dba_live_monitor.cpp
    src/core/dba_health_report.cpp
    src/core/snowflake_dba.cpp
    src/core/lakehouse_dba.cpp
    src/core/trino_dba.cpp
    src/core/cloud_dw_dba.cpp
    src/core/analytics_dw_dba.cpp
    src/core/tdengine_dba.cpp
    src/core/timeseries_dba.cpp
    src/core/mongodb_dba.cpp
    src/core/search_dba.cpp
    src/core/embedded_jvm_dba.cpp
    src/core/yashan_dba.cpp
    src/core/gbase_dba.cpp
    src/core/cn_pg_ext_dba.cpp
    src/core/dist_mysql_dba.cpp
    src/core/legacy_cn_dba.cpp
    src/core/milvus_dba.cpp
    src/core/dynamodb_dba.cpp
    src/core/neo4j_dba.cpp
    src/core/hbase_dba.cpp
    src/core/risingwave_dba.cpp
    src/core/etcd_dba.cpp
    src/core/nacos_dba.cpp
    src/core/consul_dba.cpp
    src/core/zookeeper_dba.cpp
    src/core/apollo_dba.cpp
    src/core/dameng_dba_ops.cpp
    src/core/oracle_dba_ops.cpp
    src/core/sqlserver_dba_ops.cpp
    src/core/doris_governance.cpp
)

add_library(quesail_dba STATIC ${quesail_dba_sources})
quesail_apply_host_qt_tools(quesail_dba)
target_include_directories(quesail_dba PUBLIC include)
target_link_libraries(quesail_dba PUBLIC quesail_core)
