# Core domain engine, SQLite/HTTP/protocol adapters, i18n pack compilation, and quesail_core target.

set(_quesail_core_lib_type STATIC)
if(QUESAIL_SHARED_CORE)
    set(_quesail_core_lib_type SHARED)
endif()

set(quesail_core_sources
    # Connection profiles, security, tunneling & types
    include/quesail/background_tasks.hpp
    include/quesail/query_service.hpp
    include/quesail/web_workbench.hpp
    include/quesail/worker_protocol.hpp
    include/quesail/quesail_engine.hpp
    include/quesail/mq_workbench.hpp
    include/quesail/ai_agent.hpp
    include/quesail/ai_local_cli.hpp
    include/quesail/ai_completion.hpp
    include/quesail/local_wire_proxy.hpp
    src/core/background_tasks.cpp
    src/core/background_task_store.cpp
    src/core/catalog.cpp
    src/core/connection_archive.cpp
    src/core/connection_options.cpp
    src/core/connection_uri_format.cpp
    src/core/credentials.cpp
    src/core/expired_password.cpp
    src/core/custom_jdbc_registry.cpp
    src/core/database.cpp
    src/core/database_search_commands.cpp
    src/core/database_search_metadata.cpp
    src/core/database_tools.cpp
    src/core/database_types.cpp
    src/core/component_manifest.cpp
    src/core/driver_isolation.cpp
    src/core/api_client_tools.cpp
    src/core/docker_tools.cpp
    src/core/docker_tools_ext.cpp
    src/core/observability_workbench.cpp
    src/core/data_folder_workbench.cpp
    src/core/memcached_workbench.cpp
    src/core/smb_client.cpp
    src/core/webhdfs_ftp_extended.cpp
    src/core/tracing_workbench.cpp
    src/core/schema_registry.cpp
    src/core/oci_registry.cpp
    src/core/lakehouse_ai_workbench.cpp
    src/core/sftp_storage_client.cpp
    src/core/cloud_table_client.cpp
    src/core/workflow_scheduler.cpp
    src/core/unity_catalog.cpp
    src/core/cloud_platform_client.cpp
    src/core/obs_ops_client.cpp
    src/core/api_gateway_client.cpp
    src/core/devops_platform_client.cpp
    src/core/vespa_client.cpp
    src/core/dgraph_client.cpp
    src/core/tikv_pd_client.cpp
    src/core/emqx_client.cpp
    src/core/jenkins_client.cpp
    src/core/driver_packages.cpp
    src/core/extended_drivers.cpp
    src/core/remote_desktop_tools.cpp
    src/core/extended_catalog.cpp
    src/core/catalog_filter.cpp
    src/core/http_tunnel.cpp
    src/core/infra_connection.cpp
    src/core/local_store.cpp
    src/core/manual_jdbc_profiles.cpp
    src/core/native_wire_profiles.cpp
    src/core/profile_store.cpp
    src/core/secret_crypto.cpp
    src/core/secret_store.cpp
    src/core/ssh_inline_jumps.cpp
    src/core/ssh_network_profiles.cpp
    src/core/ssh_tunnel.cpp
    src/core/sqlite_ssh_python_fallback.cpp
    src/core/ssh_zmodem.cpp
    src/core/transport_test.cpp
    src/core/version.cpp
    resources/tunnel/tunnel.qrc

    # AI Agent & MCP runtime
    src/core/app_lock.cpp
    src/core/agent_access.cpp
    src/core/agent_commands.cpp
    src/core/agent_desktop.cpp
    src/core/agent_documents.cpp
    src/core/agent_governance.cpp
    src/core/agent_management.cpp
    src/core/agent_review.cpp
    src/core/agent_sample.cpp
    src/core/agent_server_query.cpp
    src/core/agent_ssh.cpp
    src/core/ai_agent.cpp
    src/core/ai_completion.cpp
    src/core/ai_local_cli.cpp
    src/core/ai_protocol.cpp
    src/core/ai_profiles.cpp
    src/core/ai_rag_advisor.cpp
    src/core/ai_skills.cpp
    resources/agent/quesail_agent.qrc

    # Metadata, query execution, multi-query, federation & safety
    src/core/estimated_plan.cpp
    src/core/federated_query.cpp
    src/core/metadata_catalog.cpp
    src/core/metadata_collect.cpp
    src/core/metadata_constraints.cpp
    src/core/metadata_store.cpp
    src/core/system_metadata.cpp
    src/core/multi_query.cpp
    src/core/multi_query_scope.cpp
    src/core/operation_timing.cpp
    src/core/planner_statistics.cpp
    src/core/query_analysis.cpp
    src/core/query_context.cpp
    src/core/query_cursor_paging.cpp
    src/core/query_data_source.cpp
    src/core/query_history.cpp
    src/core/query_parameters.cpp
    src/core/sql_param_template.cpp
    src/core/query_plan.cpp
    src/core/query_safety.cpp
    src/core/read_only_guard.cpp
    src/core/query_service.cpp
    src/core/query_snippets.cpp
    src/core/query_library_index.cpp
    src/core/result_export.cpp
    src/core/result_filter.cpp
    src/core/result_pivot.cpp
    src/core/result_profiler.cpp
    src/core/result_profiler_sql.cpp
    src/core/ops_script_runner.cpp
    src/core/routine_test_profiler.cpp
    src/core/script_document.cpp
    src/core/sql_editor_helpers.cpp
    src/core/sql_script_includes.cpp
    src/core/sql_file_task.cpp
    src/core/sql_file_batch.cpp
    src/core/sql_file_stream.cpp
    src/core/sql_file_error_context.cpp
    src/core/sql_policy_guard.cpp
    src/core/statement_templates.cpp
    src/core/view_column_trace.cpp
    src/core/workspace_index_store.cpp
    src/sql/lexer.cpp
    src/sql/script.cpp

    # Server accounts, debugger & object lifecycle
    src/core/dameng_debugger.cpp
    src/core/debugger.cpp
    src/core/intersystems_debugger.cpp
    src/core/mysql_accounts.cpp
    src/core/mysql_routine_debugger.cpp
    src/core/object_dependencies.cpp
    src/core/object_dependency_filters.cpp
    src/core/node_action_policy.cpp
    src/core/drop_impact.cpp
    src/core/object_management.cpp
    src/core/object_batch_sql.cpp
    src/core/catalog_batch_sql_fast.cpp
    src/core/catalog_batch_sql_fast_ext.cpp
    src/core/batch_object_rename.cpp
    src/core/table_child_batch.cpp
    src/core/scheduled_jobs.cpp
    src/core/scheduled_jobs_vendor.cpp
    src/core/server_account_catalog.cpp
    src/core/server_account_changes.cpp
    src/core/server_account_commands.cpp
    src/core/server_accounts.cpp
    src/core/yashan_debugger.cpp

    # Schema, table, routine, view, trigger, sequence & package design
    src/core/bulk_tables.cpp
    src/core/cql_indexes.cpp
    src/core/cql_table_design.cpp
    src/core/cql_values.cpp
    src/core/cql_views.cpp
    src/core/data_edit.cpp
    src/core/data_edit_cql.cpp
    src/core/data_edit_policy.cpp
    src/core/data_edit_warehouse.cpp
    src/core/data_generation.cpp
    src/core/databend_routines.cpp
    src/core/document_data_generation.cpp
    src/core/exasol_routines.cpp
    src/core/expression_routines.cpp
    src/core/extended_objects.cpp
    src/core/postgres_extended_ddl.cpp
    src/core/firebird_extended_ddl.cpp
    src/core/firebird_data_transfer.cpp
    src/core/firebird_profiler.cpp
    src/core/firebird_pure_sql_export.cpp
    src/core/firebird_schema_compare.cpp
    src/core/firebird_services.cpp
    src/core/firebird_table_design_ext.cpp
    src/core/firebird_trigger_design.cpp
    src/core/server_dashboard_firebird.cpp
    src/core/generation_configuration.cpp
    src/core/generation_regex.cpp
    src/core/generation_rules.cpp
    src/core/mysql_event_design.cpp
    src/core/mysql_trigger_design.cpp
    src/core/namespace_design.cpp
    src/core/namespace_qualifier_rewrite.cpp
    src/core/namespace_rename.cpp
    src/core/namespace_rename_preflight.cpp
    src/core/namespace_rename_fastmove.cpp
    src/core/olap_routines.cpp
    src/core/package_design.cpp
    src/core/package_members.cpp
    src/core/postgres_routine.cpp
    src/core/redshift_routines.cpp
    src/core/routine_backends.cpp
    src/core/routine_design.cpp
    src/core/sequence_design.cpp
    src/core/sequence_value_sql.cpp
    src/core/source_design.cpp
    src/core/batch_compile_fast.cpp
    src/core/duckdb_analytics.cpp
    src/core/duckdb_catalog.cpp
    src/core/duckdb_connection_options.cpp
    src/core/duckdb_ops.cpp
    src/core/mariadb_ops.cpp
    src/core/mariadb_table_features.cpp
    src/core/mariadb_schema_compare.cpp
    src/core/mariadb_migration.cpp
    src/core/mariadb_backup.cpp
    src/core/mariadb_rbac.cpp
    src/core/dameng_dba.cpp
    src/core/dameng_dba_ops.cpp
    src/core/oracle_dba.cpp
    src/core/oracle_dba_ops.cpp
    src/core/sqlserver_dba.cpp
    src/core/sqlserver_dba_ops.cpp
    src/core/postgres_dba.cpp
    src/core/mysql_dba.cpp
    src/core/oceanbase_dba.cpp
    src/core/tidb_dba.cpp
    src/core/cn_pg_dba.cpp
    src/core/cluster_endpoints.cpp
    src/core/cluster_broadcast.cpp
    src/core/cluster_drift.cpp
    src/core/cluster_probe.cpp
    src/core/cluster_ssh_telemetry.cpp
    src/core/cluster_monitors.cpp
    src/core/opengauss_cluster.cpp
    src/core/clickhouse_dba.cpp
    src/core/doris_dba.cpp
    src/core/doris_stream_load.cpp
    src/core/doris_layout_ops.cpp
    src/core/doris_mv_ops.cpp
    src/core/doris_storage_ops.cpp
    src/core/doris_profile_analyzer.cpp
    src/core/doris_ingest_wizard.cpp
    src/core/doris_governance.cpp
    src/core/db2_dba.cpp
    src/core/saphana_dba.cpp
    src/core/newsql_dba.cpp
    src/core/dba_live_monitor.cpp
    src/core/dba_health_report.cpp
    src/core/database_storage_usage.cpp
    src/core/engine_registry.cpp
    src/core/semantic_graph.cpp
    src/core/semantic_graph_layers.cpp
    src/core/semantic_graph_queries.cpp
    src/core/capability_catalog.cpp
    src/core/change_plan_pipeline.cpp
    src/core/rpc_contract_adapters.cpp
    src/core/quesail_engine.cpp
    src/core/database_storage_memory.cpp
    src/core/storage_waste_advisor.cpp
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
    src/core/apollo_commands.cpp
    src/core/etcd_dba.cpp
    src/core/nacos_dba.cpp
    src/core/consul_dba.cpp
    src/core/zookeeper_dba.cpp
    src/core/apollo_dba.cpp
    src/core/typed_cell_editor.cpp
    src/core/grid_batch_edit.cpp
    src/core/relational_quick_ops.cpp
    src/core/table_crud_templates.cpp
    src/core/column_type_spec.cpp
    src/core/sqlite_catalog.cpp
    src/core/sqlite_connection_options.cpp
    src/core/sqlite_ops.cpp
    src/core/sqlite_runtime.cpp
    src/core/sqlcipher_driver.cpp
    src/core/sqlite_table_metadata.cpp
    src/core/sqlite_table_rebuild.cpp
    src/core/sqlite_view_rename.cpp
    src/core/sqlserver_dependency_drop.cpp
    src/core/sqlserver_indexed_views.cpp
    src/core/sqlserver_view_rename.cpp
    src/core/standard_routines.cpp
    src/core/table_actions.cpp
    src/core/table_copy_diagnostics.cpp
    src/core/table_design.cpp
    src/core/table_design_impact.cpp
    src/core/table_design_rename.cpp
    src/core/table_metadata.cpp
    src/core/table_metadata_vendors.cpp
    src/core/partition_spec.cpp
    src/core/partition_metadata.cpp
    src/core/table_partition_ddl.cpp
    src/core/table_ddl_comments.cpp
    src/core/table_objects.cpp
    src/core/tablespaces.cpp
    src/core/tablespaces_extended.cpp
    src/core/trigger_design.cpp
    src/core/trigger_metadata.cpp
    src/core/vendor_routines.cpp
    src/core/vertica_routines.cpp
    src/core/view_design.cpp
    src/core/warehouse_data_edit.cpp

    # Dialect catalog, dump, schema export & vendor services
    src/core/access.cpp
    src/core/analytical_jdbc.cpp
    src/core/bigquery.cpp
    src/core/chroma.cpp
    src/core/clickhouse_database_export.cpp
    src/core/clickhouse_table.cpp
    src/core/cnosdb.cpp
    src/core/cockroach_materialized_view.cpp
    src/core/cockroach_schema_export.cpp
    src/core/cassandra_catalog.cpp
    src/core/cassandra_connection_options.cpp
    src/core/cassandra_dba.cpp
    src/core/cassandra_monitor.cpp
    src/core/cassandra_tracing.cpp
    src/core/cql_schema_export.cpp
    src/core/dameng_schema_export.cpp
    src/core/dump_config.cpp
    src/core/dump_executor.cpp
    src/core/dump_partition_helpers.cpp
    src/core/dump_schema_rewrite.cpp
    src/core/mysql_fast_dump.cpp
    src/core/local_database_create.cpp
    src/core/databend_table.cpp
    src/core/databricks_catalog.cpp
    src/core/db2_materialized_query.cpp
    src/core/db2_schema_export.cpp
    src/core/derby_objects.cpp
    src/core/dolt_catalog.cpp
    src/core/dolt_database_export.cpp
    src/core/dremio.cpp
    src/core/duckdb_schema_export.cpp
    src/core/dynamodb.cpp
    src/core/exasol_export.cpp
    src/core/firebird_schema_export.cpp
    src/core/gbase_export.cpp
    src/core/goldendb.cpp
    src/core/h2_objects.cpp
    src/core/hana.cpp
    src/core/hive_catalog.cpp
    src/core/hsql_objects.cpp
    src/core/http_documents.cpp
    src/core/ignite2_objects.cpp
    src/core/ignite3_accounts.cpp
    src/core/ignite3_objects.cpp
    src/core/impala_catalog.cpp
    src/core/informix.cpp
    src/core/innodb_tablespace_transport.cpp
    src/core/intersystems.cpp
    src/core/intersystems_atelier.cpp
    src/core/iotdb.cpp
    src/core/iris_sources.cpp
    src/core/jdbc_catalog.cpp
    src/core/jdbc_routine_call.cpp
    src/core/jdbc_url_parser.cpp
    src/core/kwdb.cpp
    src/core/kylin_actions.cpp
    src/core/kylin_catalog.cpp
    src/core/kyuubi_backend.cpp
    src/core/sql_dialect_override.cpp
    src/core/manticore.cpp
    src/core/materialize.cpp
    src/core/milvus.cpp
    src/core/modern_db_features.cpp
    src/core/nebula_design.cpp
    src/core/neo4j.cpp
    src/core/oceanbase_dump.cpp
    src/core/olap_workbench.cpp
    src/core/oracle_schema_export.cpp
    src/core/oscar.cpp
    src/core/pgwire_export.cpp
    src/core/phoenix_export.cpp
    src/core/postgres_materialized_view.cpp
    src/core/qdrant.cpp
    src/core/questdb.cpp
    src/core/redshift_catalog.cpp
    src/core/risingwave.cpp
    src/core/snowflake_catalog.cpp
    src/core/spanner.cpp
    src/core/spark_catalog.cpp
    src/core/sqlserver_schema_export.cpp
    src/core/sundb.cpp
    src/core/tdengine.cpp
    src/core/tdsql_table.cpp
    src/core/teradata_export.cpp
    src/core/teradata_source.cpp
    src/core/timescale_design.cpp
    src/core/transwarp_catalog.cpp
    src/core/vector_service.cpp
    src/core/weaviate.cpp

    # MQ, infra, search & web/worker command backends
    src/core/artemis_commands.cpp
    src/core/consul_acl.cpp
    src/core/consul_commands.cpp
    src/core/document_commands.cpp
    src/core/etcd_commands.cpp
    src/core/graph_workbench.cpp
    src/core/k8s_ldap_tools.cpp
    src/core/kafka_commands.cpp
    src/core/mq_ssh_advanced.cpp
    src/core/mq_workbench.cpp
    src/core/mqtt_commands.cpp
    src/core/nacos_accounts.cpp
    src/core/nacos_commands.cpp
    src/core/nats_commands.cpp
    src/core/olap_ts_workbench.cpp
    src/core/pubsub_commands.cpp
    src/core/pulsar_commands.cpp
    src/core/rabbitmq_commands.cpp
    src/core/redis_commands.cpp
    src/core/tair_support.cpp
    src/core/redis_ops_tools.cpp
    src/core/salesforce_commands.cpp
    src/core/service_bus_commands.cpp
    src/core/sqs_commands.cpp
    src/core/web_workbench.cpp
    src/core/worker_migration_rpc.hpp
    src/core/worker_migration_rpc.cpp
    src/core/worker_web_sync_rpc.hpp
    src/core/worker_web_sync_rpc.cpp
    src/core/worker_sql_outline.hpp
    src/core/worker_sql_outline.cpp
    src/core/worker_table_child_batch_rpc.hpp
    src/core/worker_table_child_batch_rpc.cpp
    src/core/worker_protocol.cpp
    src/core/zookeeper_commands.cpp

    # Migration, compare, BI, ER, collaboration & app infrastructure
    src/core/app_logger.cpp
    src/core/auto_updater.cpp
    include/quesail/update_service.hpp
    src/core/update_service.cpp
    src/core/automation_pipeline.cpp
    src/core/automation_pipeline_orchestration.cpp
    src/core/bi_dashboard.cpp
    src/core/chart_model.cpp
    src/core/cloud_auth.cpp
    src/core/vault_secret_client.cpp
    src/core/column_lineage.cpp
    src/core/comm_tools.cpp
    src/core/data_compare.cpp
    src/core/schema_data_compare.cpp
    src/core/database_clone.cpp
    src/core/database_clone_extended_meta.cpp
    src/core/database_clone_cql.cpp
    src/core/database_clone_postgres.cpp
    src/core/database_clone_partitions.cpp
    src/core/database_clone_metadata.cpp
    src/core/database_clone_metadata_batch.cpp
    src/core/database_clone_runners.cpp
    src/core/database_clone_same_conn.cpp
    src/core/database_clone_stream.cpp
    src/core/data_transfer.cpp
    src/core/data_transfer_batch_meta.cpp
    src/core/db_monitor.cpp
    src/core/server_dashboard.cpp
    src/core/er_compare.cpp
    src/core/er_layout.cpp
    src/core/er_model.cpp
    src/core/er_diagrams.cpp
    src/core/er_reverse.cpp
    src/core/er_reverse_ext_queries.cpp
    src/core/er_routing.cpp
    src/core/er_svg_export.cpp
    src/core/fk_navigation.cpp
    src/core/file_open_routing.cpp
    src/core/git_workspace.cpp
    src/core/git_workspace_ops.cpp
    src/core/git_diff_engine.cpp
    src/core/repo_lineage_coordinator.cpp
    src/core/grid_analytics.cpp
    src/core/cell_smart_decode.cpp
    src/core/data_staging_sql.cpp
    src/core/local_history_store.cpp
    src/core/sql_live_templates.cpp
    src/core/sql_live_templates_catalog.cpp
    src/core/fulltext_data_search.cpp
    src/core/health_inspection.cpp
    src/core/i18n.cpp
    src/core/keymap_presets.cpp
    src/core/local_file_analytics.cpp
    src/core/config_watch_ops.cpp
    src/core/memory_diagnostics.cpp
    src/core/migration_agent.cpp
    src/core/migration_assessment.cpp
    src/core/migration_dialect_caps.cpp
    src/core/migration_procedural_lower.cpp
    src/core/migration_sequence_emulation.cpp
    src/core/migration_procedural_control.cpp
    src/core/migration_package_decompose.cpp
    src/core/migration_query_rewrite.cpp
    src/core/migration_engine.cpp
    src/core/migration_engine_context.cpp
    src/core/migration_engine_exec.cpp
    src/core/migration_engine_sql.cpp
    src/core/migration_engine_verify.cpp
    src/core/migration_ir.cpp
    src/core/migration_partition.cpp
    src/core/migration_memory.cpp
    src/core/migration_task.cpp
    src/core/mq_payload_codec.cpp
    src/core/schema_payload_codec.cpp
    src/core/local_wire_proxy.cpp
    src/core/local_kv_reader.cpp
    src/core/navigation_display.cpp
    src/core/nosql_specialized_ops.cpp
    src/core/object_storage.cpp
    src/core/object_storage_advanced.cpp
    src/core/object_storage_extended.cpp
    src/core/object_storage_ops.cpp
    src/core/olap_designer.cpp
    src/core/olap_designer_alter.cpp
    src/core/pii_masking.cpp
    src/core/pii_compliance_scanner.cpp
    src/core/referential_subset.cpp
    src/core/plugin_sdk.cpp
    src/core/recovery_wizard.cpp
    src/core/schema_compare.cpp
    src/core/schema_compare_partitions.cpp
    src/core/server_tools.cpp
    src/core/sftp_sync_ops.cpp
    src/core/sql_folding.cpp
    src/core/sql_olap_lakehouse_ops.cpp
    src/core/team_sync.cpp
    src/core/third_party_import.cpp
    src/core/ui_theme.cpp
    src/core/visual_query_builder.cpp
    src/core/xlsx_codec.cpp
    resources/i18n/i18n_meta.qrc
    resources/themes/themes.qrc
    resources/engines/engines.qrc

    # Built-in HTTP/wire & worker client driver adapters
    src/drivers/artemis_stomp.cpp
    src/drivers/bigquery.cpp
    src/drivers/cassandra_worker_client.cpp
    src/drivers/clickhouse_http.cpp
    src/drivers/cloudflare_d1.cpp
    src/drivers/cnosdb.cpp
    src/drivers/data_files_catalog.cpp
    src/drivers/databend.cpp
    src/drivers/duckdb_worker_client.cpp
    src/drivers/etcd.cpp
    src/drivers/http_json.cpp
    src/drivers/http_services.cpp
    src/drivers/http_services_extended.cpp
    src/drivers/http_services_modern.cpp
    src/drivers/http_services_observability.cpp
    src/drivers/local_kv.cpp
    src/drivers/kafka_worker_client.cpp
    src/drivers/meilisearch.cpp
    src/drivers/memcached.cpp
    src/drivers/mongo_worker_client.cpp
    src/drivers/mqtt.cpp
    src/drivers/nats_wire.cpp
    src/drivers/nebula.cpp
    src/drivers/pulsar_websocket.cpp
    src/drivers/rabbitmq.cpp
    src/drivers/rabbitmq_stomp.cpp
    src/drivers/remote_sqlite.cpp
    src/drivers/rqlite.cpp
    src/drivers/search_index.cpp
    src/drivers/solr.cpp
    src/drivers/firebird_embedded.cpp
    src/drivers/sqlite_ssh.cpp
    src/drivers/tdengine_http.cpp
    src/drivers/timeseries_http.cpp
    src/drivers/turso.cpp
    src/drivers/worker_transport.cpp
    src/drivers/zookeeper_worker_client.cpp
)

add_library(quesail_core ${_quesail_core_lib_type} ${quesail_core_sources})
set_property(TARGET quesail_core PROPERTY AUTORCC ON)
quesail_apply_host_qt_tools(quesail_core)

if(QUESAIL_SHARED_CORE)
    set_target_properties(quesail_core PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    if(APPLE)
        set_target_properties(quesail_core PROPERTIES
            MACOSX_RPATH ON
            INSTALL_NAME_DIR "@rpath"
            INSTALL_RPATH "@loader_path")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(quesail_core PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
endif()

target_include_directories(quesail_core PUBLIC include)
set_source_files_properties(src/core/version.cpp PROPERTIES
    COMPILE_DEFINITIONS "QUESAIL_VERSION=\"${QUESAIL_FULL_VERSION}\";QUESAIL_CORE_VERSION=\"${PROJECT_VERSION}\"")
target_link_libraries(quesail_core PUBLIC ${QUESAIL_QT}::Core ${QUESAIL_QT}::Network SQLite::SQLite3)
if(TARGET quesail_sql_frontend)
    target_link_libraries(quesail_core PUBLIC quesail_sql_frontend)
endif()
if(TARGET quesail_sql_ide)
    target_link_libraries(quesail_core PUBLIC quesail_sql_ide)
endif()
if(TARGET quesail_sql_lsp)
    target_link_libraries(quesail_core PUBLIC quesail_sql_lsp)
elseif(TARGET quesail_sql_optimizer)
    target_link_libraries(quesail_core PUBLIC quesail_sql_optimizer)
endif()
target_link_libraries(quesail_core PUBLIC Threads::Threads)
if(QUESAIL_QT STREQUAL "Qt6")
    target_link_libraries(quesail_core PRIVATE Qt6::Core5Compat)
endif()

if(QUESAIL_QT STREQUAL "Qt6" AND NOT QUESAIL_HARMONYOS)
    find_package(Qt6 QUIET OPTIONAL_COMPONENTS WebSockets)
    if(TARGET Qt6::WebSockets)
        target_link_libraries(quesail_core PRIVATE Qt6::WebSockets)
        target_compile_definitions(quesail_core PRIVATE
            QUESAIL_HAS_PULSAR_WEBSOCKET=1
            QUESAIL_HAS_RABBITMQ_STOMP=1
            QUESAIL_HAS_ATELIER_WEBSOCKET=1)
    endif()
endif()

if(APPLE)
    target_link_libraries(quesail_core PRIVATE "-framework Security" "-framework CoreFoundation")
elseif(WIN32)
    target_link_libraries(quesail_core PRIVATE Advapi32 Crypt32 bcrypt Psapi)
    target_compile_definitions(quesail_core PRIVATE NOMINMAX)
else()
    find_package(OpenSSL REQUIRED)
    target_link_libraries(quesail_core PRIVATE OpenSSL::Crypto)
    target_compile_definitions(quesail_core PRIVATE QUESAIL_HAS_OPENSSL_CRYPTO=1)
endif()

set(quesail_i18n_out_dir "${CMAKE_BINARY_DIR}/i18n")
set(quesail_i18n_pack_outputs
    "${quesail_i18n_out_dir}/modules.json"
    "${quesail_i18n_out_dir}/schema.json"
    "${quesail_i18n_out_dir}/zh_CN.qi18n"
    "${quesail_i18n_out_dir}/zh_TW.qi18n"
    "${quesail_i18n_out_dir}/en_US.qi18n"
    "${quesail_i18n_out_dir}/fr_FR.qi18n"
    "${quesail_i18n_out_dir}/de_DE.qi18n"
    "${quesail_i18n_out_dir}/ja_JP.qi18n"
    "${quesail_i18n_out_dir}/ko_KR.qi18n"
    "${quesail_i18n_out_dir}/es_ES.qi18n")
file(GLOB_RECURSE quesail_i18n_pack_inputs CONFIGURE_DEPENDS
    "${CMAKE_SOURCE_DIR}/resources/i18n/*.json")
add_custom_command(
    OUTPUT ${quesail_i18n_pack_outputs}
    COMMAND ${Python3_EXECUTABLE} "${CMAKE_SOURCE_DIR}/scripts/compile-i18n-packs.py"
            --input "${CMAKE_SOURCE_DIR}/resources/i18n"
            --output "${quesail_i18n_out_dir}"
            --quiet
    DEPENDS "${CMAKE_SOURCE_DIR}/scripts/compile-i18n-packs.py" ${quesail_i18n_pack_inputs}
    COMMENT "Compiling on-demand compressed .qi18n translation packs"
    VERBATIM)
add_custom_target(quesail_i18n_packs DEPENDS ${quesail_i18n_pack_outputs})
add_dependencies(quesail_core quesail_i18n_packs)
set_source_files_properties(src/core/i18n.cpp PROPERTIES
    COMPILE_DEFINITIONS "QUESAIL_BUILD_I18N_DIR=\"${quesail_i18n_out_dir}\";QUESAIL_SOURCE_I18N_DIR=\"${CMAKE_SOURCE_DIR}/resources/i18n\"")

if(NOT QUESAIL_ENABLE_COVERAGE AND APPLE AND CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
    set_property(SOURCE src/core/chart_model.cpp APPEND PROPERTY COMPILE_OPTIONS "$<$<CONFIG:Release>:-O2>")
endif()

if(TARGET ZLIB::ZLIB)
    set_property(SOURCE src/core/xlsx_codec.cpp APPEND PROPERTY COMPILE_DEFINITIONS QUESAIL_XLSX_ZLIB)
    set_property(SOURCE src/core/grid_analytics.cpp APPEND PROPERTY COMPILE_DEFINITIONS QUESAIL_GRID_ZLIB)
    set_property(SOURCE src/core/dump_executor.cpp APPEND PROPERTY COMPILE_DEFINITIONS QUESAIL_DUMP_ZLIB)
    set_property(SOURCE src/core/schema_payload_codec.cpp APPEND PROPERTY COMPILE_DEFINITIONS QUESAIL_SCHEMA_ZLIB)
    set_property(SOURCE src/core/local_kv_reader.cpp APPEND PROPERTY COMPILE_DEFINITIONS QUESAIL_LOCALKV_ZLIB)
    target_link_libraries(quesail_core PRIVATE ZLIB::ZLIB)
endif()

if(QUESAIL_ENABLE_PCH)
    set_source_files_properties(
        src/core/version.cpp
        src/core/i18n.cpp
        src/core/chart_model.cpp
        src/core/xlsx_codec.cpp
        src/core/grid_analytics.cpp
        src/core/result_profiler.cpp
        src/core/result_profiler_sql.cpp
        src/core/er_diagrams.cpp
        src/core/ops_script_runner.cpp
        src/core/routine_test_profiler.cpp
        src/core/cell_smart_decode.cpp
        src/core/data_staging_sql.cpp
        src/core/local_history_store.cpp
        src/core/sql_live_templates.cpp
        src/core/sql_live_templates_catalog.cpp
        src/core/namespace_qualifier_rewrite.cpp
        src/core/namespace_rename.cpp
        src/core/namespace_rename_preflight.cpp
        src/core/namespace_rename_fastmove.cpp
        src/core/fulltext_data_search.cpp
        src/core/dump_executor.cpp
    src/core/dump_schema_rewrite.cpp
    src/core/mysql_fast_dump.cpp
        src/sql/lexer.cpp
        src/sql/script.cpp
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_precompile_headers(quesail_core PRIVATE
        <QByteArray> <QDateTime> <QHash> <QJsonArray> <QJsonDocument> <QJsonObject>
        <QList> <QMap> <QObject> <QRegularExpression> <QSet> <QString> <QStringList>
        <QVariant> <QVector> <algorithm> <atomic> <functional> <memory> <optional>
        <string> <vector>)
endif()

if(MSVC)
    target_compile_options(quesail_core PRIVATE /W4 /utf-8)
else()
    target_compile_options(quesail_core PRIVATE -Wall -Wextra -Wpedantic)
endif()
