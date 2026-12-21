# Can also be built without Qt/drivers through QUESAIL_COMPILER_ONLY.
set(_quesail_sql_frontend_type STATIC)
if(QUESAIL_SHARED_CORE)
    set(_quesail_sql_frontend_type SHARED)
endif()
find_package(Threads REQUIRED)
add_library(quesail_sql_syntax ${_quesail_sql_frontend_type}
    time_zone_expression.cpp temporal.cpp qualified_interval.cpp dameng_temporal.cpp mysql_temporal.cpp oracle_calendar.cpp
    postgres_calendar.cpp sqlserver_constructors.cpp sqlserver_temporal.cpp firebird_temporal.cpp types.cpp inspection.cpp
    table_lock.cpp oracle_flashback.cpp oracle_session.cpp mysql_session.cpp dialect_ast_parser_ddl.cpp dialect_ast_parser_cmds.cpp oracle_routine_alter.cpp oracle_constraint_alter.cpp oracle_synonym.cpp
    oracle_database_link.cpp tidb_snapshot.cpp tidb_explain.cpp mysql_handler.cpp row_policy.cpp postgres_explain.cpp
    postgres_cursor.cpp sqlserver_cursor.cpp sqlserver_bulk_insert.cpp sqlserver_local_table.cpp sqlserver_alter_index.cpp oracle_multi_insert.cpp
    transaction.cpp prepared.cpp postgres_prepared.cpp sql_literal.cpp json_table.cpp sqlite_json_rows.cpp
    postgres_json.cpp postgres_json_table.cpp operator_catalog.cpp merge.cpp query_features.cpp context.cpp
    dialect_ext.cpp dialect_registry.cpp dialect_capability_traits.cpp dialect_capability_traits_syntax.cpp dialect_routine_traits.cpp dialect_printer_traits.cpp dialect_semantic_traits.cpp dialect_script_traits.cpp dialect_manifest.cpp dialect_spec.cpp dialect_spec_table.cpp dialect_completion_packs.cpp dialect_features.cpp lexical_rules.cpp lexer.cpp lexer_bridge.cpp
    parser.cpp parser_clauses.cpp parser_dialect_bridge.cpp stack_budget.cpp dml.cpp ddl.cpp ddl_table_options.cpp ddl_alter_index.cpp mysql_partition.cpp
    index_hints.cpp postgres_cte.cpp joins.cpp query_extensions.cpp spark_literals.cpp postgres_generated.cpp
    db2_path.cpp sql_trim.cpp mariadb_sequences.cpp trivia.cpp cst_syntax_tree.cpp cst_green_cache.cpp
    cst_typed_nodes.cpp cst_syntax_map.cpp cst_parser_events.cpp cst_incremental_block.cpp cst_green_arena.cpp frontends/registry.cpp frontends/mysql.cpp frontends/mysql_corpus_extensions.cpp frontends/clickhouse.cpp
    frontends/postgresql.cpp frontends/postgres_extended_ddl.cpp frontends/postgres_corpus_extensions.cpp frontends/postgres_graph_table.cpp frontends/oracle.cpp frontends/oracle_corpus_extensions.cpp frontends/sqlite.cpp frontends/sqlserver.cpp frontends/h2.cpp frontends/db2.cpp
    frontends/db2i.cpp db2i_semantic.cpp db2i_label.cpp frontends/db2z.cpp frontends/db2z_tablespace.cpp frontends/db2z_table.cpp
    db2z_storage.cpp db2z_tablespace.cpp frontends/firebird.cpp frontends/dameng.cpp frontends/trino.cpp frontends/trino_ddl.cpp
    frontends/warehouse.cpp frontends/spark_generators.cpp frontends/cloud.cpp frontends/snowflake_dynamic.cpp frontends/spanner.cpp frontends/lakehouse.cpp
    frontends/enterprise.cpp frontends/mpp.cpp frontends/vertica_projection.cpp frontends/teradata_sample.cpp frontends/timeseries.cpp frontends/telemetry.cpp
    frontends/streaming.cpp frontends/greenplum.cpp frontends/ignite.cpp frontends/office.cpp frontends/embedded_java.cpp frontends/domestic.cpp
    frontends/sharding.cpp frontends/singlestore.cpp frontends/hologres.cpp frontends/athena.cpp frontends/athena_table.cpp frontends/athena_partitions.cpp
    frontends/yellowbrick.cpp frontends/yellowbrick_partitions.cpp frontends/cratedb.cpp frontends/drill.cpp frontends/druid.cpp frontends/druid_intervals.cpp
    frontends/pinot.cpp frontends/pinot_ddl.cpp frontends/cubrid.cpp frontends/sqlanywhere.cpp frontends/ksqldb.cpp frontends/alloydb.cpp
    frontends/netezza.cpp frontends/voltdb.cpp frontends/timesten.cpp frontends/synapse.cpp frontends/fabric_warehouse.cpp frontends/fabric_copy.cpp
    frontends/edb.cpp frontends/sap_ase.cpp frontends/babelfish.cpp frontends/sap_iq.cpp frontends/sap_iq_indexes.cpp frontends/aurora_dsql.cpp
    frontends/couchbase_sql.cpp frontends/vitess.cpp vitess_vschema.cpp vitess_inspection.cpp vitess_sequence.cpp frontends/firebolt.cpp
    frontends/monetdb.cpp frontends/ydb.cpp frontends/gbase.cpp frontends/iotdb_tree.cpp frontends/gbase8c.cpp frontends/xugu.cpp
    frontends/golden.cpp frontends/manticore.cpp frontends/transwarp.cpp frontends/doltgres.cpp frontends/ivorysql.cpp frontends/sundb.cpp
    frontends/oscar.cpp frontends/vastbase.cpp frontends/highgo.cpp frontends/flink.cpp frontends/cql.cpp frontends/cql_keyspace.cpp
    frontends/cql_index.cpp frontends/mysql_ndb.cpp mysql_ndb.cpp sqlserver_table_switch.cpp sqlserver_partition_ddl.cpp mysql_tablespace.cpp
    sqlserver_statistics.cpp sqlserver_fulltext.cpp sqlserver_local_scalar.cpp oracle_qualified_iterator.cpp sqlserver_type_methods.cpp frontends/sqlserver_json.cpp
    postgres_statistics.cpp postgres_privileges.cpp postgres_role.cpp postgres_maintenance.cpp postgres_publication.cpp postgres_subscription.cpp
    postgres_extension.cpp postgres_partition.cpp postgres_table_controls.cpp postgres_inheritance.cpp postgres_temporal_constraints.cpp sqlserver_permissions.cpp
    oracle_grouping.cpp oracle_partition.cpp oracle_partition_alter.cpp oracle_domain_index.cpp oracle_index.cpp oracle_view.cpp
    oracle_privileges.cpp oracle_storage.cpp postgres_namespace.cpp postgres_types.cpp postgres_foreign_data.cpp postgres_event_trigger.cpp
    mysql_privileges.cpp mysql_account.cpp mysql_replication.cpp mysql_signal.cpp clickhouse_fill.cpp
    duckdb_wildcard.cpp duckdb_lambda.cpp duckdb_macro.cpp yugabyte_layout.cpp frontends/yugabyte.cpp mysql_online_ddl.cpp
    mysql_file_transfer.cpp tidb_index.cpp tidb_index_advisor.cpp tidb_ttl.cpp frontends/mariadb.cpp frontends/mariadb_oracle.cpp
    frontends/oceanbase.cpp frontends/tidb.cpp frontends/duckdb.cpp frontends/opengauss.cpp frontends/timescale.cpp cockroach_explain.cpp
    cockroach_snapshot.cpp frontends/cockroach.cpp syntax_helpers.cpp)
target_include_directories(quesail_sql_syntax PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../include"
)
target_link_libraries(quesail_sql_syntax PRIVATE Threads::Threads)
target_compile_features(quesail_sql_syntax PUBLIC cxx_std_17)
set_target_properties(quesail_sql_syntax PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
if(QUESAIL_SHARED_CORE)
    set_target_properties(quesail_sql_syntax PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    if(APPLE)
        set_target_properties(quesail_sql_syntax PROPERTIES
            MACOSX_RPATH ON
            INSTALL_NAME_DIR "@rpath"
            INSTALL_RPATH "@loader_path")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(quesail_sql_syntax PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
endif()
if(MSVC)
    target_compile_options(quesail_sql_syntax PRIVATE /W4 /utf-8 /bigobj)
else()
    target_compile_options(quesail_sql_syntax PRIVATE -Wall -Wextra -Wpedantic "$<$<OR:$<CONFIG:>,$<CONFIG:Debug>>:-O2>")
endif()

add_library(quesail_sql_sema ${_quesail_sql_frontend_type}
    type_inference.cpp type_inference_rules.cpp type_inference_calls.cpp script_context.cpp script_context_observe.cpp script_context_observe_ddl.cpp script_context_dialects.cpp
    semantic.cpp semantic_checks.cpp grouping.cpp conversion.cpp conversion_ddl_rewrite.cpp conversion_dialect_rules.cpp conversion_script.cpp conversion_helpers.cpp conversion_matrix.cpp
    schema_migration_pipeline.cpp procedural_portable_converter.cpp procedural_portable_transforms.cpp procedural_advanced_transforms.cpp routine.cpp routine_blocks.cpp routine_blocks_control.cpp routine_corpus_extensions.cpp routine_semantic.cpp routine_semantic_checks.cpp routine_emit.cpp routine_printer.cpp
    model.cpp model_select.cpp model_select_clauses.cpp model_select_commands.cpp model_dialect_statements.cpp model_dml_ddl.cpp model_ddl_lowering.cpp model_expr.cpp model_ddl.cpp
    dump.cpp dump_query.cpp dump_dialects.cpp dump_dialect_ast.cpp dump_ddl.cpp dump_ddl_objects.cpp printer.cpp printer_dialect_ast.cpp printer_expr.cpp printer_query.cpp
    printer_ddl.cpp printer_ddl_objects.cpp incremental.cpp sqlserver_dynamic.cpp sqlserver_control_flow.cpp compile_driver.cpp embedded_sql_literal_check.cpp
    sema_dialect_checks.cpp postgres_distinct_on.cpp)
target_include_directories(quesail_sql_sema PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../include"
)
target_link_libraries(quesail_sql_sema PUBLIC quesail_sql_syntax PRIVATE Threads::Threads)
target_compile_features(quesail_sql_sema PUBLIC cxx_std_17)
set_target_properties(quesail_sql_sema PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
if(QUESAIL_SHARED_CORE)
    set_target_properties(quesail_sql_sema PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    if(APPLE)
        set_target_properties(quesail_sql_sema PROPERTIES
            MACOSX_RPATH ON
            INSTALL_NAME_DIR "@rpath"
            INSTALL_RPATH "@loader_path")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(quesail_sql_sema PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
endif()
if(MSVC)
    target_compile_options(quesail_sql_sema PRIVATE /W4 /utf-8 /bigobj)
else()
    target_compile_options(quesail_sql_sema PRIVATE -Wall -Wextra -Wpedantic "$<$<OR:$<CONFIG:>,$<CONFIG:Debug>>:-O2>")
endif()

# Compatibility alias target so downstream consumers linking quesail_sql_frontend keep working.
add_library(quesail_sql_frontend INTERFACE)
target_link_libraries(quesail_sql_frontend INTERFACE quesail_sql_sema)

# IDE tooling layer placed strictly above quesail_sql_ir so completion, quick-fix,
# refactoring, and formatters can legally reuse Rex/IR utilities without cycles.
add_library(quesail_sql_ide ${_quesail_sql_frontend_type}
    completion.cpp completion_recovery_scopes.cpp completion_clauses.cpp completion_dialects.cpp completion_ddl.cpp completion_cst_providers.cpp
    completion_dialect_tables.cpp completion_provider_columns.cpp completion_provider_scope_symbols.cpp
    completion_provider_olap_dialects.cpp completion_provider_query_grammar.cpp completion_provider_enterprise_dialects.cpp
    completion_provider_ddl_table.cpp completion_provider_ddl_admin.cpp
    completion_provider_registry.cpp completion_builtin_providers.cpp completion_provider_expected_type.cpp
    scope_resolver.cpp outline.cpp outline_procedural.cpp signature_help.cpp symbol_info.cpp symbol_graph.cpp
    quick_fix.cpp workspace_index.cpp workspace_index_parallel.cpp refactoring_migration.cpp refactoring_engine.cpp refactoring_query_transforms.cpp
    format_style.cpp format_style_config.cpp cst_formatter_tokens.cpp cst_formatter_doc.cpp cst_formatter_tree.cpp cst_formatter.cpp cst_formatter_postprocess.cpp cst_formatter_recovery.cpp cst_formatter_layout.cpp cst_formatter_driver.cpp cst_editor.cpp
)
target_include_directories(quesail_sql_ide PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/../../../include"
)
target_link_libraries(quesail_sql_ide PUBLIC quesail_sql_ir PRIVATE Threads::Threads)
target_compile_features(quesail_sql_ide PUBLIC cxx_std_17)
set_target_properties(quesail_sql_ide PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON AUTOMOC OFF)
if(QUESAIL_SHARED_CORE)
    set_target_properties(quesail_sql_ide PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    if(APPLE)
        set_target_properties(quesail_sql_ide PROPERTIES
            MACOSX_RPATH ON
            INSTALL_NAME_DIR "@rpath"
            INSTALL_RPATH "@loader_path")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(quesail_sql_ide PROPERTIES INSTALL_RPATH "$ORIGIN")
    endif()
endif()
if(MSVC)
    target_compile_options(quesail_sql_ide PRIVATE /W4 /utf-8 /bigobj)
else()
    target_compile_options(quesail_sql_ide PRIVATE -Wall -Wextra -Wpedantic "$<$<OR:$<CONFIG:>,$<CONFIG:Debug>>:-O2>")
endif()
add_executable(quesail-sql "${CMAKE_CURRENT_SOURCE_DIR}/../../../apps/sql/main.cpp")
target_link_libraries(quesail-sql PRIVATE quesail_sql_lsp quesail_sql_c)
set_target_properties(quesail-sql PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    AUTOMOC OFF RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    BUILD_RPATH "${CMAKE_BINARY_DIR}")
if(BUILD_TESTING AND QUESAIL_BUILD_TESTS)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME quesail-sql-grammar-tools COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/grammar_tools_test.py")
        set_tests_properties(quesail-sql-grammar-tools PROPERTIES TIMEOUT 15 LABELS "sql;unit")
    endif()
    add_executable(quesail-sql-syntax-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/syntax_fixture_test.cpp")
    target_link_libraries(quesail-sql-syntax-tests PRIVATE quesail_sql_frontend)
    set_target_properties(quesail-sql-syntax-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-syntax COMMAND quesail-sql-syntax-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/syntax")
    set_tests_properties(quesail-sql-syntax PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-completion-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/completion_test.cpp")
    target_link_libraries(quesail-sql-completion-tests PRIVATE quesail_sql_ide)
    set_target_properties(quesail-sql-completion-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
    add_test(NAME quesail-sql-completion COMMAND quesail-sql-completion-tests)
    set_tests_properties(quesail-sql-completion PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-completion-provider-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/completion_provider_test.cpp")
    target_link_libraries(quesail-sql-completion-provider-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-completion-provider-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-completion-provider COMMAND quesail-sql-completion-provider-tests)
    set_tests_properties(quesail-sql-completion-provider PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-conversion-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/conversion_test.cpp")
    target_link_libraries(quesail-sql-conversion-tests PRIVATE quesail_sql_ide)
    set_target_properties(quesail-sql-conversion-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
    add_test(NAME quesail-sql-conversion COMMAND quesail-sql-conversion-tests)
    set_tests_properties(quesail-sql-conversion PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-type-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/type_test.cpp")
    target_link_libraries(quesail-sql-type-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-type-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
    add_test(NAME quesail-sql-types COMMAND quesail-sql-type-tests)
    set_tests_properties(quesail-sql-types PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/compiler_test.cpp")
    target_link_libraries(quesail-sql-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-foundation COMMAND quesail-sql-tests)
    set_tests_properties(quesail-sql-foundation PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-symbol-graph-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/symbol_graph_test.cpp")
    target_link_libraries(quesail-sql-symbol-graph-tests PRIVATE quesail_sql_ide)
    set_target_properties(quesail-sql-symbol-graph-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-symbol-graph COMMAND quesail-sql-symbol-graph-tests)
    set_tests_properties(quesail-sql-symbol-graph PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-cst-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/cst_test.cpp")
    target_link_libraries(quesail-sql-cst-tests PRIVATE quesail_sql_ide)
    set_target_properties(quesail-sql-cst-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-cst COMMAND quesail-sql-cst-tests)
    set_tests_properties(quesail-sql-cst PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-cst-fine-grained "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/cst_fine_grained_test.cpp")
    target_link_libraries(quesail-sql-cst-fine-grained PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-cst-fine-grained PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-cst-fine-grained COMMAND quesail-sql-cst-fine-grained)
    set_tests_properties(quesail-sql-cst-fine-grained PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lexer-convergence
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/lexer_convergence_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../src/sql/lexer.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../src/sql/script.cpp")
    target_link_libraries(quesail-sql-lexer-convergence PRIVATE quesail_sql_frontend)
    set_target_properties(quesail-sql-lexer-convergence PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lexer-convergence COMMAND quesail-sql-lexer-convergence)
    set_tests_properties(quesail-sql-lexer-convergence PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-incremental-block-cst "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/incremental_block_cst_test.cpp")
    target_link_libraries(quesail-sql-incremental-block-cst PRIVATE quesail_sql_frontend Threads::Threads)
    set_target_properties(quesail-sql-incremental-block-cst PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-incremental-block-cst COMMAND quesail-sql-incremental-block-cst)
    set_tests_properties(quesail-sql-incremental-block-cst PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-dialect-roundtrip "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/dialect_roundtrip_property_test.cpp")
    target_link_libraries(quesail-sql-dialect-roundtrip PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-dialect-roundtrip PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-dialect-roundtrip COMMAND quesail-sql-dialect-roundtrip)
    set_tests_properties(quesail-sql-dialect-roundtrip PROPERTIES TIMEOUT 60 LABELS "sql;unit")
    add_executable(quesail-sql-arena-parallel-index "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/arena_and_parallel_index_test.cpp")
    target_link_libraries(quesail-sql-arena-parallel-index PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-arena-parallel-index PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-arena-parallel-index COMMAND quesail-sql-arena-parallel-index)
    set_tests_properties(quesail-sql-arena-parallel-index PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-ast-memory-layout "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/ast_memory_layout_test.cpp")
    target_link_libraries(quesail-sql-ast-memory-layout PRIVATE quesail_sql_syntax)
    set_target_properties(quesail-sql-ast-memory-layout PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-ast-memory-layout COMMAND quesail-sql-ast-memory-layout)
    set_tests_properties(quesail-sql-ast-memory-layout PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-workspace-index-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/workspace_index_test.cpp")
    target_link_libraries(quesail-sql-workspace-index-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-workspace-index-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-workspace-index COMMAND quesail-sql-workspace-index-tests)
    set_tests_properties(quesail-sql-workspace-index PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-scope-resolver "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/scope_resolver_test.cpp")
    target_link_libraries(quesail-sql-scope-resolver PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-scope-resolver PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-scope-resolver COMMAND quesail-sql-scope-resolver)
    set_tests_properties(quesail-sql-scope-resolver PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-refactoring "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/refactoring_engine_test.cpp")
    target_link_libraries(quesail-sql-refactoring PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-refactoring PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-refactoring COMMAND quesail-sql-refactoring)
    set_tests_properties(quesail-sql-refactoring PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-procedural-conversion "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/procedural_conversion_test.cpp")
    target_link_libraries(quesail-sql-procedural-conversion PRIVATE quesail_sql_frontend Threads::Threads)
    set_target_properties(quesail-sql-procedural-conversion PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-procedural-conversion COMMAND quesail-sql-procedural-conversion)
    set_tests_properties(quesail-sql-procedural-conversion PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-corpus "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/corpus_regression_test.cpp")
    target_link_libraries(quesail-sql-corpus PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-corpus PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-corpus COMMAND quesail-sql-corpus "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/samples")
    set_tests_properties(quesail-sql-corpus PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave1 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave1_test.cpp")
    target_link_libraries(quesail-sql-lab-wave1 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave1 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave1 COMMAND quesail-sql-lab-wave1)
    set_tests_properties(quesail-sql-lab-wave1 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave2 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave2_test.cpp")
    target_link_libraries(quesail-sql-lab-wave2 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave2 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave2 COMMAND quesail-sql-lab-wave2)
    set_tests_properties(quesail-sql-lab-wave2 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave3 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave3_test.cpp")
    target_link_libraries(quesail-sql-lab-wave3 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave3 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave3 COMMAND quesail-sql-lab-wave3)
    set_tests_properties(quesail-sql-lab-wave3 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave4 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave4_test.cpp")
    target_link_libraries(quesail-sql-lab-wave4 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave4 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave4 COMMAND quesail-sql-lab-wave4)
    set_tests_properties(quesail-sql-lab-wave4 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave5 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave5_test.cpp")
    target_link_libraries(quesail-sql-lab-wave5 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave5 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave5 COMMAND quesail-sql-lab-wave5)
    set_tests_properties(quesail-sql-lab-wave5 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave6 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave6_test.cpp")
    target_link_libraries(quesail-sql-lab-wave6 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave6 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave6 COMMAND quesail-sql-lab-wave6)
    set_tests_properties(quesail-sql-lab-wave6 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave7 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave7_test.cpp")
    target_link_libraries(quesail-sql-lab-wave7 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave7 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave7 COMMAND quesail-sql-lab-wave7)
    set_tests_properties(quesail-sql-lab-wave7 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave8 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave8_test.cpp")
    target_link_libraries(quesail-sql-lab-wave8 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave8 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave8 COMMAND quesail-sql-lab-wave8)
    set_tests_properties(quesail-sql-lab-wave8 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave9 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave9_test.cpp")
    target_link_libraries(quesail-sql-lab-wave9 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave9 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave9 COMMAND quesail-sql-lab-wave9)
    set_tests_properties(quesail-sql-lab-wave9 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave10 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave10_test.cpp")
    target_link_libraries(quesail-sql-lab-wave10 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave10 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave10 COMMAND quesail-sql-lab-wave10)
    set_tests_properties(quesail-sql-lab-wave10 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave11 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave11_test.cpp")
    target_link_libraries(quesail-sql-lab-wave11 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave11 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave11 COMMAND quesail-sql-lab-wave11)
    set_tests_properties(quesail-sql-lab-wave11 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave12 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave12_test.cpp")
    target_link_libraries(quesail-sql-lab-wave12 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave12 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave12 COMMAND quesail-sql-lab-wave12)
    set_tests_properties(quesail-sql-lab-wave12 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-dialect-ast-completeness "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/dialect_ast_completeness_test.cpp")
    target_link_libraries(quesail-sql-dialect-ast-completeness PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-dialect-ast-completeness PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-dialect-ast-completeness COMMAND quesail-sql-dialect-ast-completeness)
    set_tests_properties(quesail-sql-dialect-ast-completeness PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave13 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave13_test.cpp")
    target_link_libraries(quesail-sql-lab-wave13 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave13 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave13 COMMAND quesail-sql-lab-wave13)
    set_tests_properties(quesail-sql-lab-wave13 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave14 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave14_test.cpp")
    target_link_libraries(quesail-sql-lab-wave14 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave14 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave14 COMMAND quesail-sql-lab-wave14)
    set_tests_properties(quesail-sql-lab-wave14 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave15 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave15_test.cpp")
    target_link_libraries(quesail-sql-lab-wave15 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave15 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave15 COMMAND quesail-sql-lab-wave15)
    set_tests_properties(quesail-sql-lab-wave15 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave16 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave16_test.cpp")
    target_link_libraries(quesail-sql-lab-wave16 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave16 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave16 COMMAND quesail-sql-lab-wave16)
    set_tests_properties(quesail-sql-lab-wave16 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave17 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave17_test.cpp")
    target_link_libraries(quesail-sql-lab-wave17 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave17 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave17 COMMAND quesail-sql-lab-wave17)
    set_tests_properties(quesail-sql-lab-wave17 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave18 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave18_test.cpp")
    target_link_libraries(quesail-sql-lab-wave18 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave18 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave18 COMMAND quesail-sql-lab-wave18)
    set_tests_properties(quesail-sql-lab-wave18 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave19 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave19_test.cpp")
    target_link_libraries(quesail-sql-lab-wave19 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave19 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave19 COMMAND quesail-sql-lab-wave19)
    set_tests_properties(quesail-sql-lab-wave19 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave20 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave20_test.cpp")
    target_link_libraries(quesail-sql-lab-wave20 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave20 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave20 COMMAND quesail-sql-lab-wave20)
    set_tests_properties(quesail-sql-lab-wave20 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave21 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave21_test.cpp")
    target_link_libraries(quesail-sql-lab-wave21 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave21 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave21 COMMAND quesail-sql-lab-wave21)
    set_tests_properties(quesail-sql-lab-wave21 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-lab-wave22 "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_lab_wave22_test.cpp")
    target_link_libraries(quesail-sql-lab-wave22 PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-lab-wave22 PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-lab-wave22 COMMAND quesail-sql-lab-wave22)
    set_tests_properties(quesail-sql-lab-wave22 PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-corpus-probes "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/corpus_probes_test.cpp")
    target_link_libraries(quesail-sql-corpus-probes PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-corpus-probes PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-corpus-probes COMMAND quesail-sql-corpus-probes "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/corpus")
    set_tests_properties(quesail-sql-corpus-probes PROPERTIES TIMEOUT 60 LABELS "sql;unit")
    add_executable(quesail-sql-fuzz-regression "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/fuzz_regression_test.cpp")
    target_link_libraries(quesail-sql-fuzz-regression PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-fuzz-regression PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-fuzz-regression COMMAND quesail-sql-fuzz-regression)
    set_tests_properties(quesail-sql-fuzz-regression PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-dialect-traits-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/dialect_traits_convergence_test.cpp")
    target_link_libraries(quesail-sql-dialect-traits-tests PRIVATE quesail_sql_syntax)
    set_target_properties(quesail-sql-dialect-traits-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-dialect-traits COMMAND quesail-sql-dialect-traits-tests)
    set_tests_properties(quesail-sql-dialect-traits PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-completion-expected-type-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/completion_expected_type_test.cpp")
    target_link_libraries(quesail-sql-completion-expected-type-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-completion-expected-type-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-completion-expected-type COMMAND quesail-sql-completion-expected-type-tests)
    set_tests_properties(quesail-sql-completion-expected-type PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-procedural-advanced-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/procedural_advanced_conversion_test.cpp")
    target_link_libraries(quesail-sql-procedural-advanced-tests PRIVATE quesail_sql_frontend Threads::Threads)
    set_target_properties(quesail-sql-procedural-advanced-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-procedural-advanced COMMAND quesail-sql-procedural-advanced-tests)
    set_tests_properties(quesail-sql-procedural-advanced PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-property-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/property_test.cpp")
    target_link_libraries(quesail-sql-property-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-property-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-property COMMAND quesail-sql-property-tests)
    set_tests_properties(quesail-sql-property PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-outline-tests "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/outline_test.cpp")
    target_link_libraries(quesail-sql-outline-tests PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-outline-tests PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-outline COMMAND quesail-sql-outline-tests)
    set_tests_properties(quesail-sql-outline PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    add_executable(quesail-sql-formatter-styles "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/formatter_styles_test.cpp")
    target_link_libraries(quesail-sql-formatter-styles PRIVATE quesail_sql_ide Threads::Threads)
    set_target_properties(quesail-sql-formatter-styles PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
    add_test(NAME quesail-sql-formatter-styles COMMAND quesail-sql-formatter-styles)
    set_tests_properties(quesail-sql-formatter-styles PROPERTIES TIMEOUT 30 LABELS "sql;unit")
    if(QUESAIL_ENABLE_FUZZERS AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        add_executable(quesail-sql-fuzzer "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/sql/sql_fuzzer.cpp")
        target_link_libraries(quesail-sql-fuzzer PRIVATE quesail_sql_ide Threads::Threads)
        set_target_properties(quesail-sql-fuzzer PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF AUTOMOC OFF)
        target_compile_options(quesail-sql-fuzzer PRIVATE -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
        target_link_options(quesail-sql-fuzzer PRIVATE -fsanitize=fuzzer,address,undefined -fno-omit-frame-pointer)
    endif()
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 13)
        # GCC 11/12 hits optimizer timeouts or threadfull ICE (tree-cfg.cc) on large monolithic SQL test fixtures at -O3.
        foreach(sql_test_target quesail-sql-completion-tests quesail-sql-conversion-tests quesail-sql-type-tests quesail-sql-tests)
            target_compile_options(${sql_test_target} PRIVATE "$<$<CONFIG:Release>:-O0>")
        endforeach()
    endif()
endif()
