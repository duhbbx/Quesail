# Standalone cross-database migration static library (extracted from quesail_core, ADR-0013).
# Headless tools that do not execute migration workflows (e.g. quesail-cli,
# quesail-federate, quesail-local-databases) do not link these modules.

set(quesail_migration_sources
    src/core/mariadb_migration.cpp
    src/core/worker_migration_rpc.cpp
    src/core/migration_agent.cpp
    src/core/migration_assessment.cpp
    src/core/migration_dialect_caps.cpp
    src/core/migration_table_ddl_compat.cpp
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
    src/core/migration_report_html.cpp
    src/core/migration_ir.cpp
    src/core/migration_partition.cpp
    src/core/migration_sharding.cpp
    src/core/migration_checkpoint_store.cpp
    src/core/migration_pipeline.cpp
    src/core/migration_chunk_verify.cpp
    src/core/migration_load_guard.cpp
    src/core/migration_cdc_wal.cpp
    src/core/migration_cdc_sources.cpp
    src/core/migration_cdc_engine.cpp
    src/core/migration_object_stage.cpp
    src/core/migration_memory.cpp
    src/core/migration_task.cpp
    src/core/migration_rollback.cpp
    src/core/migration_runtime.cpp
    src/core/table_drag_copy.cpp
)

add_library(quesail_migration STATIC ${quesail_migration_sources})
quesail_apply_host_qt_tools(quesail_migration)
target_include_directories(quesail_migration PUBLIC include PRIVATE src/core)
target_link_libraries(quesail_migration PUBLIC quesail_core quesail_ai SQLite::SQLite3)
