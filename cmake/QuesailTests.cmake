# Core, desktop, driver, and tool regression tests.

function(quesail_add_core_test target_name test_name)
    cmake_parse_arguments(ARG "" "TIMEOUT" "SOURCES;LIBS;INCLUDES;DEFS;DEPS;LABELS" ${ARGN})
    if(NOT ARG_LABELS)
        set(ARG_LABELS unit)
    endif()
    add_executable(${target_name} ${ARG_SOURCES})
    target_link_libraries(${target_name} PRIVATE quesail_core ${ARG_LIBS} ${QUESAIL_QT}::Test)
    if(ARG_INCLUDES)
        target_include_directories(${target_name} PRIVATE ${ARG_INCLUDES})
    endif()
    if(ARG_DEFS)
        target_compile_definitions(${target_name} PRIVATE ${ARG_DEFS})
    endif()
    if(ARG_DEPS)
        add_dependencies(${target_name} ${ARG_DEPS})
    endif()
    quesail_apply_host_qt_tools(${target_name})
    add_test(NAME ${test_name} COMMAND ${target_name})
    set_tests_properties(${test_name} PROPERTIES LABELS "${ARG_LABELS}")
    if(ARG_TIMEOUT)
        set_tests_properties(${test_name} PROPERTIES TIMEOUT ${ARG_TIMEOUT})
    endif()
endfunction()

function(quesail_add_desktop_test target_name test_name)
    cmake_parse_arguments(ARG "PCH" "TIMEOUT;ENVIRONMENT;SHARDS" "SOURCES;QRC;LIBS;DEPS;LABELS" ${ARGN})
    if(NOT ARG_QRC)
        set(ARG_QRC resources/branding/quesail.qrc ${quesail_icon_resources})
    endif()
    if(NOT ARG_LABELS)
        set(ARG_LABELS desktop-offscreen)
    endif()
    add_executable(${target_name} ${ARG_SOURCES} ${ARG_QRC})
    target_link_libraries(${target_name} PRIVATE quesail_desktop ${ARG_LIBS} ${QUESAIL_QT}::Test)
    set_property(TARGET ${target_name} PROPERTY AUTORCC ON)
    quesail_apply_host_qt_tools(${target_name})
    if(ARG_PCH AND QUESAIL_ENABLE_PCH)
        target_precompile_headers(${target_name} PRIVATE
            <QtTest> <QApplication> <QDialog> <QTableView> <QTabWidget> <QWidget> <QString> <QVariant> <QVector>)
    endif()
    if(ARG_DEPS)
        add_dependencies(${target_name} ${ARG_DEPS})
    endif()
    if(ARG_ENVIRONMENT)
        set(_quesail_test_env "${ARG_ENVIRONMENT}")
    else()
        set(_quesail_test_env "QT_QPA_PLATFORM=offscreen")
    endif()
    if(ARG_SHARDS AND ARG_SHARDS GREATER 1)
        foreach(_shard_idx RANGE 1 ${ARG_SHARDS})
            set(_shard_name "${test_name}-shard-${_shard_idx}")
            add_test(NAME ${_shard_name} COMMAND ${target_name} --shard ${_shard_idx}/${ARG_SHARDS})
            set_tests_properties(${_shard_name} PROPERTIES
                LABELS "${ARG_LABELS}"
                ENVIRONMENT "${_quesail_test_env}")
            if(ARG_TIMEOUT)
                set_tests_properties(${_shard_name} PROPERTIES TIMEOUT ${ARG_TIMEOUT})
            endif()
        endforeach()
    else()
        add_test(NAME ${test_name} COMMAND ${target_name})
        set_tests_properties(${test_name} PROPERTIES
            LABELS "${ARG_LABELS}"
            ENVIRONMENT "${_quesail_test_env}")
        if(ARG_TIMEOUT)
            set_tests_properties(${test_name} PROPERTIES TIMEOUT ${ARG_TIMEOUT})
        endif()
    endif()
endfunction()

# Core & service unit tests
quesail_add_core_test(quesail-server-account-tests quesail-server-accounts SOURCES tests/server_accounts_test.cpp)
quesail_add_core_test(quesail-query-preview-stream-tests quesail-query-preview-stream
    SOURCES tests/query_preview_stream_test.cpp
    INCLUDES src/core
    TIMEOUT 30)
quesail_add_core_test(quesail-debugger-tests quesail-debugger SOURCES tests/debugger_test.cpp)
quesail_add_core_test(quesail-debug-p1-tests quesail-debug-p1 SOURCES tests/debug_p1_test.cpp)
quesail_add_core_test(quesail-debug-p2-tests quesail-debug-p2 SOURCES tests/debug_p2_test.cpp)
quesail_add_desktop_test(quesail-debug-p0-ui-tests quesail-debug-p0-ui SOURCES tests/debug_p0_ui_test.cpp PCH TIMEOUT 60)
quesail_add_core_test(quesail-plan-tests quesail-estimated-plan SOURCES tests/plan_test.cpp)
quesail_add_core_test(quesail-result-export-tests quesail-result-exports SOURCES tests/result_export_test.cpp LIBS quesail_datagen)
quesail_add_core_test(quesail-query-edit-identity-tests quesail-query-edit-identity
    SOURCES tests/query_edit_identity_test.cpp
    INCLUDES src/core)
quesail_add_core_test(quesail-iotdb-export-tests quesail-iotdb-export SOURCES tests/iotdb_export_test.cpp)
quesail_add_core_test(quesail-vault-secret-client-tests quesail-vault-secret-client
    SOURCES tests/vault_secret_client_test.cpp
    LIBS ${QUESAIL_QT}::Network)
quesail_add_core_test(quesail-protocol-family-contract-tests quesail-protocol-family-contract
    SOURCES tests/protocol_family_contract_test.cpp
    LIBS ${QUESAIL_QT}::Network)
quesail_add_desktop_test(quesail-all-connectors-ui-smoke-tests quesail-all-connectors-ui-smoke
    SOURCES tests/all_connectors_ui_smoke_test.cpp PCH)
quesail_add_core_test(quesail-schema-compare-tests quesail-schema-compare SOURCES tests/schema_compare_test.cpp LIBS quesail_migration quesail_compare)
quesail_add_core_test(quesail-data-compare-tests quesail-data-compare SOURCES tests/data_compare_test.cpp LIBS quesail_compare)
quesail_add_core_test(quesail-schema-data-compare-tests quesail-schema-data-compare SOURCES tests/schema_data_compare_test.cpp LIBS quesail_compare)
quesail_add_core_test(quesail-schema-payload-codec-tests quesail-schema-payload-codec SOURCES tests/schema_payload_codec_test.cpp)
quesail_add_core_test(quesail-local-wire-proxy-tests quesail-local-wire-proxy SOURCES tests/local_wire_proxy_test.cpp)
quesail_add_core_test(quesail-local-kv-reader-tests quesail-local-kv-reader SOURCES tests/local_kv_reader_test.cpp)
quesail_add_desktop_test(quesail-redis-flush-action-tests quesail-redis-flush-action SOURCES tests/redis_flush_action_test.cpp PCH)
quesail_add_core_test(quesail-aliyun-tair-tests quesail-aliyun-tair SOURCES tests/aliyun_tair_test.cpp)
quesail_add_core_test(quesail-database-storage-usage-tests quesail-database-storage-usage SOURCES tests/database_storage_usage_test.cpp)
quesail_add_desktop_test(quesail-task-scope-tests quesail-task-scope SOURCES tests/task_scope_test.cpp PCH TIMEOUT 30)
quesail_add_desktop_test(quesail-command-registry-tests quesail-command-registry SOURCES tests/command_registry_test.cpp PCH TIMEOUT 30)
quesail_add_core_test(quesail-engine-registry-traits-tests quesail-engine-registry-traits SOURCES tests/engine_registry_traits_test.cpp)
quesail_add_core_test(quesail-semantic-graph-tests quesail-semantic-graph SOURCES tests/semantic_graph_test.cpp)
quesail_add_desktop_test(quesail-semantic-graph-workspace-tests quesail-semantic-graph-workspace SOURCES tests/semantic_graph_workspace_test.cpp PCH TIMEOUT 30)
quesail_add_core_test(quesail-capability-catalog-tests quesail-capability-catalog SOURCES tests/capability_catalog_test.cpp)
quesail_add_core_test(quesail-change-plan-tests quesail-change-plan SOURCES tests/change_plan_pipeline_test.cpp LIBS quesail_ai ${QUESAIL_QT}::Network)
quesail_add_core_test(quesail-change-plan-live-probe-tests quesail-change-plan-live-probe SOURCES tests/change_plan_live_probe_test.cpp LIBS quesail_ai)
quesail_add_core_test(quesail-change-plan-eval-tests quesail-change-plan-eval SOURCES tests/change_plan_eval_benchmark_test.cpp LIBS quesail_ai)
quesail_add_desktop_test(quesail-change-plan-card-tests quesail-change-plan-card
    SOURCES tests/change_plan_card_test.cpp
    PCH
    TIMEOUT 30)
quesail_add_core_test(quesail-rpc-contracts-tests quesail-rpc-contracts SOURCES tests/rpc_contracts_test.cpp)
quesail_add_core_test(quesail-engine-tests quesail-engine SOURCES tests/quesail_engine_test.cpp TIMEOUT 30)
quesail_add_core_test(quesail-dba-module-tests quesail-dba-module SOURCES tests/dba_module_boundary_test.cpp LIBS quesail_dba TIMEOUT 30)
quesail_add_core_test(quesail-migration-module-tests quesail-migration-module SOURCES tests/migration_module_boundary_test.cpp INCLUDES src/core LIBS quesail_migration TIMEOUT 30)
quesail_add_core_test(quesail-migration-ddl-compat-tests quesail-migration-ddl-compat
    SOURCES tests/migration_ddl_compat_test.cpp
    INCLUDES src/core
    LIBS quesail_migration
    TIMEOUT 30)
quesail_add_core_test(quesail-ai-module-tests quesail-ai-module SOURCES tests/ai_module_boundary_test.cpp LIBS quesail_ai TIMEOUT 30)
quesail_add_core_test(quesail-datagen-module-tests quesail-datagen-module SOURCES tests/datagen_module_boundary_test.cpp LIBS quesail_datagen TIMEOUT 30)
quesail_add_core_test(quesail-compare-module-tests quesail-compare-module SOURCES tests/compare_module_boundary_test.cpp LIBS quesail_compare TIMEOUT 30)
quesail_add_desktop_test(quesail-search-index-ux-tests quesail-search-index-ux SOURCES tests/search_index_ux_test.cpp PCH)
quesail_add_core_test(quesail-query-history-tests quesail-query-history SOURCES tests/query_history_test.cpp)
quesail_add_core_test(quesail-xlsx-codec-tests quesail-xlsx-codec SOURCES tests/xlsx_codec_test.cpp)
quesail_add_core_test(quesail-third-party-import-tests quesail-third-party-import SOURCES tests/third_party_import_test.cpp)
quesail_add_core_test(quesail-data-transfer-tests quesail-data-transfer SOURCES tests/data_transfer_test.cpp)
quesail_add_core_test(quesail-database-clone-tests quesail-database-clone
    SOURCES tests/database_clone_test.cpp
    LIBS SQLite::SQLite3)
quesail_add_core_test(quesail-namespace-rename-tests quesail-namespace-rename
    SOURCES tests/namespace_rename_test.cpp
    LIBS SQLite::SQLite3)
quesail_add_core_test(quesail-namespace-rename-live-tests quesail-namespace-rename-live
    SOURCES tests/namespace_rename_live_test.cpp
    LABELS live-db
    TIMEOUT 120)
quesail_add_desktop_test(quesail-database-clone-ui-tests quesail-database-clone-ui
    SOURCES tests/database_clone_ui_test.cpp
    PCH)
quesail_add_desktop_test(quesail-table-drag-copy-tests quesail-table-drag-copy
    SOURCES tests/table_drag_copy_test.cpp
    LIBS SQLite::SQLite3
    PCH)
quesail_add_core_test(quesail-db-monitor-tests quesail-db-monitor SOURCES tests/db_monitor_test.cpp)
quesail_add_core_test(quesail-cassandra-deep-tests quesail-cassandra-deep SOURCES tests/cassandra_deep_test.cpp)
quesail_add_core_test(quesail-cassandra-dba-tests quesail-cassandra-dba SOURCES tests/cassandra_dba_test.cpp)
quesail_add_core_test(quesail-local-file-analytics-tests quesail-local-file-analytics SOURCES tests/local_file_analytics_test.cpp)
quesail_add_core_test(quesail-column-lineage-tests quesail-column-lineage SOURCES tests/column_lineage_test.cpp)
quesail_add_core_test(quesail-chart-federated-tests quesail-chart-federated
    SOURCES tests/chart_federated_test.cpp
    LIBS quesail_sql_frontend quesail_sql_lsp)
quesail_add_core_test(quesail-pii-masking-tests quesail-pii-masking SOURCES tests/pii_masking_test.cpp)
quesail_add_core_test(quesail-pii-compliance-scanner-tests quesail-pii-compliance-scanner SOURCES tests/pii_compliance_scanner_test.cpp)
quesail_add_core_test(quesail-storage-waste-advisor-tests quesail-storage-waste-advisor SOURCES tests/storage_waste_advisor_test.cpp)
quesail_add_core_test(quesail-referential-subset-tests quesail-referential-subset SOURCES tests/referential_subset_test.cpp)
quesail_add_core_test(quesail-grid-analytics-tests quesail-grid-analytics SOURCES tests/grid_analytics_test.cpp)
quesail_add_core_test(quesail-cell-smart-decode-tests quesail-cell-smart-decode SOURCES tests/cell_smart_decode_test.cpp)
quesail_add_core_test(quesail-data-staging-sql-tests quesail-data-staging-sql SOURCES tests/data_staging_sql_test.cpp)
quesail_add_desktop_test(quesail-grid-enhancements-tests quesail-grid-enhancements SOURCES tests/grid_enhancements_test.cpp PCH)
quesail_add_core_test(quesail-local-history-tests quesail-local-history SOURCES tests/local_history_store_test.cpp)
quesail_add_core_test(quesail-sql-live-templates-tests quesail-sql-live-templates SOURCES tests/sql_live_templates_test.cpp)
quesail_add_core_test(quesail-sql-param-template-tests quesail-sql-param-template SOURCES tests/sql_param_template_test.cpp)
quesail_add_core_test(quesail-result-pivot-tests quesail-result-pivot SOURCES tests/result_pivot_test.cpp)
quesail_add_core_test(quesail-result-profiler-tests quesail-result-profiler SOURCES tests/result_profiler_test.cpp)
quesail_add_core_test(quesail-ops-script-routine-profiler-tests quesail-ops-script-routine-profiler
    SOURCES tests/ops_script_and_routine_profiler_test.cpp
    LIBS SQLite::SQLite3
    TIMEOUT 60)
quesail_add_core_test(quesail-cli-ci-commands-tests quesail-cli-ci-commands
    SOURCES tests/cli_ci_commands_test.cpp apps/tools/cli_ci_commands.cpp apps/tools/cli_governance_commands.cpp
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/apps/tools"
    LIBS quesail_compare quesail_sql_lint
    TIMEOUT 60)
quesail_add_core_test(quesail-repo-lineage-impact-tests quesail-repo-lineage-impact
    SOURCES tests/repo_lineage_and_impact_test.cpp apps/tools/cli_ci_commands.cpp apps/tools/cli_governance_commands.cpp
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/apps/tools"
    LIBS quesail_compare quesail_sql_lint
    TIMEOUT 60)
quesail_add_core_test(quesail-governance-cli-mcp-tests quesail-governance-cli-mcp
    SOURCES tests/governance_cli_mcp_test.cpp apps/tools/cli_ci_commands.cpp apps/tools/cli_governance_commands.cpp
    INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/apps/tools"
    LIBS quesail_compare quesail_sql_lint
    TIMEOUT 60)
quesail_add_core_test(quesail-data-edit-coverage-tests quesail-data-edit-coverage
    SOURCES tests/data_edit_coverage_test.cpp
    INCLUDES src/core
    TIMEOUT 60)
quesail_add_core_test(quesail-bulk-table-clear-policy-tests quesail-bulk-table-clear-policy
    SOURCES tests/bulk_table_clear_policy_test.cpp
    TIMEOUT 60)
quesail_add_core_test(quesail-namespace-drop-policy-tests quesail-namespace-drop-policy
    SOURCES tests/namespace_drop_policy_test.cpp
    TIMEOUT 60)
quesail_add_core_test(quesail-top20-live-regression-tests quesail-top20-live-regression
    SOURCES tests/top20_live_regression_test.cpp
    LIBS ${QUESAIL_QT}::Network
    LABELS live-db
    TIMEOUT 300)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-top20-live-regression-tests quesail-jdbc)
endif()
quesail_add_core_test(quesail-top10-golden-live-tests quesail-top10-golden-live
    SOURCES tests/top10_golden_live_test.cpp
    LIBS quesail_compare quesail_migration quesail_datagen ${QUESAIL_QT}::Network
    LABELS live-db
    TIMEOUT 600)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-top10-golden-live-tests quesail-jdbc)
endif()
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail-top10-golden-live-tests quesail_driver_plugins)
endif()
quesail_add_core_test(quesail-migration-rollback-tests quesail-migration-rollback
    SOURCES tests/migration_rollback_test.cpp
    LIBS quesail_migration SQLite::SQLite3
    TIMEOUT 60)
quesail_add_core_test(quesail-oracle-plsql-migration-live-tests quesail-oracle-plsql-migration-live
    SOURCES tests/oracle_plsql_migration_live_test.cpp
    LIBS quesail_compare quesail_migration quesail_datagen SQLite::SQLite3 ${QUESAIL_QT}::Network
    LABELS live-db
    TIMEOUT 300)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-oracle-plsql-migration-live-tests quesail-jdbc)
endif()
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail-oracle-plsql-migration-live-tests quesail_driver_plugins)
endif()
quesail_add_core_test(quesail-live-rbac-ops-tests quesail-live-rbac-ops
    SOURCES tests/live_rbac_ops_test.cpp
    LIBS quesail_migration quesail_compare quesail_datagen
    LABELS live-db
    TIMEOUT 300)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-live-rbac-ops-tests quesail-jdbc)
endif()
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail-live-rbac-ops-tests quesail_driver_plugins)
endif()
quesail_add_core_test(quesail-live-storage-xmig-tests quesail-live-storage-xmig
    SOURCES tests/live_storage_xmig_test.cpp
    LIBS quesail_migration quesail_compare quesail_datagen SQLite::SQLite3
    LABELS live-db
    TIMEOUT 300)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-live-storage-xmig-tests quesail-jdbc)
endif()
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail-live-storage-xmig-tests quesail_driver_plugins)
endif()
quesail_add_core_test(quesail-live-business-ops-tests quesail-live-business-ops
    SOURCES tests/live_business_ops_test.cpp
    LIBS quesail_compare quesail_datagen quesail_dba quesail_sql_frontend quesail_sql_lsp SQLite::SQLite3
    LABELS live-db
    TIMEOUT 300)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-live-business-ops-tests quesail-jdbc)
endif()
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail-live-business-ops-tests quesail_driver_plugins)
endif()
quesail_add_core_test(quesail-metadata-capabilities-tests quesail-metadata-capabilities
    SOURCES tests/metadata_capabilities_test.cpp
    LABELS unit
    TIMEOUT 60)
quesail_add_core_test(quesail-session-language-sync-tests quesail-session-language-sync
    SOURCES tests/session_language_sync_test.cpp
    LIBS quesail_sql_frontend
    LABELS unit
    TIMEOUT 60)
quesail_add_desktop_test(quesail-result-profile-ui-tests quesail-result-profile-ui
    SOURCES tests/result_profile_ui_test.cpp
    PCH)
quesail_add_desktop_test(quesail-wave2-desktop-ux-tests quesail-wave2-desktop-ux SOURCES tests/wave2_desktop_ux_test.cpp PCH)
quesail_add_core_test(quesail-visual-query-builder-tests quesail-visual-query-builder SOURCES tests/visual_query_builder_test.cpp LIBS quesail_compare)
quesail_add_core_test(quesail-sql-folding-dashboard-tests quesail-sql-folding-dashboard SOURCES tests/sql_folding_dashboard_test.cpp)
quesail_add_core_test(quesail-sql-script-includes-tests quesail-sql-script-includes SOURCES tests/sql_script_includes_test.cpp)
quesail_add_core_test(quesail-automation-team-sync-tests quesail-automation-team-sync SOURCES tests/automation_team_sync_test.cpp LIBS quesail_compare)
quesail_add_core_test(quesail-automation-orchestration-tests quesail-automation-orchestration SOURCES tests/automation_orchestration_test.cpp)
quesail_add_core_test(quesail-i18n-fk-tests quesail-i18n-fk SOURCES tests/i18n_fk_test.cpp LIBS quesail_migration)
quesail_add_core_test(quesail-security-logging-tests quesail-security-logging SOURCES tests/security_logging_test.cpp TIMEOUT 60)
quesail_add_core_test(quesail-git-keymap-tests quesail-git-keymap SOURCES tests/git_keymap_test.cpp)
quesail_add_core_test(quesail-packaging-manifest-tests quesail-packaging-manifest
    SOURCES tests/packaging_manifest_test.cpp
    DEFS QUESAIL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
quesail_add_core_test(quesail-cloud-auth-tests quesail-cloud-auth SOURCES tests/cloud_auth_test.cpp)
quesail_add_core_test(quesail-auto-updater-tests quesail-auto-updater SOURCES tests/auto_updater_test.cpp)
quesail_add_core_test(quesail-olap-designer-tests quesail-olap-designer SOURCES tests/olap_designer_test.cpp)
quesail_add_core_test(quesail-olap-designer-alter-tests quesail-olap-designer-alter SOURCES tests/olap_designer_alter_test.cpp)
quesail_add_desktop_test(quesail-olap-external-catalog-tests quesail-olap-external-catalog SOURCES tests/olap_external_catalog_test.cpp PCH)
quesail_add_core_test(quesail-live-doris-catalog-tests quesail-live-doris-catalog
    SOURCES tests/live_doris_catalog_test.cpp
    LABELS live-db
    TIMEOUT 180)
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail-live-doris-catalog-tests quesail_driver_plugins)
endif()
quesail_add_core_test(quesail-gaussdb-m-mode-tests quesail-gaussdb-m-mode SOURCES tests/gaussdb_m_mode_test.cpp LIBS quesail_dba)
quesail_add_core_test(quesail-sqlite-ssh-fallback-tests quesail-sqlite-ssh-fallback SOURCES tests/sqlite_ssh_fallback_test.cpp INCLUDES src/core src/drivers)
quesail_add_core_test(quesail-extended-live-regression-tests quesail-extended-live-regression
    SOURCES tests/extended_live_regression_test.cpp
    LIBS ${QUESAIL_QT}::Network
    LABELS live-db
    TIMEOUT 180)
quesail_add_core_test(quesail-web-workbench-tests quesail-web-workbench
    SOURCES tests/web_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network)
quesail_add_core_test(quesail-k8s-ldap-tests quesail-k8s-ldap SOURCES tests/k8s_ldap_test.cpp)
quesail_add_core_test(quesail-plugin-sdk-tests quesail-plugin-sdk SOURCES tests/plugin_sdk_test.cpp)
quesail_add_core_test(quesail-plugin-examples-tests quesail-plugin-examples
    SOURCES tests/plugin_examples_test.cpp
    DEFS QUESAIL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
quesail_add_core_test(quesail-worker-protocol-tests quesail-worker-protocol
    SOURCES tests/worker_protocol_test.cpp
    LIBS quesail_compare ${QUESAIL_QT}::Network SQLite::SQLite3)
quesail_add_core_test(quesail-protocol-contract-tests quesail-protocol-contract
    SOURCES tests/protocol_contract_test.cpp
    DEFS QUESAIL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 30)
quesail_add_core_test(quesail-fault-injection-tests quesail-fault-injection
    SOURCES tests/fault_injection_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-worker-migration-rpc-tests quesail-worker-migration-rpc
    SOURCES tests/worker_migration_rpc_test.cpp
    LIBS quesail_migration ${QUESAIL_QT}::Network SQLite::SQLite3
    TIMEOUT 90)
quesail_add_core_test(quesail-ai-rag-mq-ssh-tests quesail-ai-rag-mq-ssh SOURCES tests/ai_rag_mq_ssh_test.cpp LIBS quesail_ai)
quesail_add_core_test(quesail-enterprise-guard-tests quesail-enterprise-guard SOURCES tests/enterprise_guard_inspection_test.cpp)
quesail_add_core_test(quesail-modern-db-features-tests quesail-modern-db-features SOURCES tests/modern_db_features_test.cpp)
quesail_add_core_test(quesail-ssh-network-profiles-tests quesail-ssh-network-profiles SOURCES tests/ssh_network_profiles_test.cpp)
quesail_add_core_test(quesail-custom-jdbc-tests quesail-custom-jdbc SOURCES tests/custom_jdbc_and_regression_test.cpp)
quesail_add_core_test(quesail-snippet-tests quesail-query-snippets SOURCES tests/query_snippets_test.cpp)
quesail_add_core_test(quesail-table-design-impact-tests quesail-table-design-impact
    SOURCES tests/table_design_impact_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-data-generation-types-tests quesail-data-generation-types
    SOURCES tests/data_generation_types_test.cpp
    INCLUDES src/core
    LIBS quesail_datagen
    TIMEOUT 30)
quesail_add_core_test(quesail-data-generation-unique-tests quesail-data-generation-unique
    SOURCES tests/data_generation_unique_test.cpp
    INCLUDES src/core
    LIBS quesail_datagen
    TIMEOUT 30)
quesail_add_core_test(quesail-data-generation-turbo-tests quesail-data-generation-turbo
    SOURCES tests/data_generation_turbo_test.cpp
    INCLUDES src/core
    LIBS quesail_datagen
    TIMEOUT 60)
quesail_add_desktop_test(quesail-data-generator-context-tests quesail-data-generator-context
    SOURCES tests/data_generator_context_test.cpp
    PCH
    TIMEOUT 30)
quesail_add_desktop_test(quesail-data-transfer-database-scope-tests quesail-data-transfer-database-scope
    SOURCES tests/data_transfer_database_scope_test.cpp
    PCH
    TIMEOUT 30)
quesail_add_desktop_test(quesail-two-level-database-scope-tests quesail-two-level-database-scope
    SOURCES tests/two_level_database_scope_test.cpp
    PCH
    TIMEOUT 30)
quesail_add_desktop_test(quesail-status-label-tests quesail-status-label
    SOURCES tests/status_label_test.cpp
    PCH
    TIMEOUT 30)
quesail_add_desktop_test(quesail-compile-error-locator-tests quesail-compile-error-locator
    SOURCES tests/compile_error_locator_test.cpp
    PCH
    TIMEOUT 30)
quesail_add_desktop_test(quesail-ui-chaos-tests quesail-ui-chaos
    SOURCES tests/ui_chaos_test.cpp
    PCH
    TIMEOUT 60)
quesail_add_core_test(quesail-table-child-batch-tests quesail-table-child-batch
    SOURCES tests/table_child_batch_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-table-ddl-comments-tests quesail-table-ddl-comments
    SOURCES tests/table_ddl_comments_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-catalog-batch-sql-fast-tests quesail-catalog-batch-sql-fast
    SOURCES tests/catalog_batch_sql_fast_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-er-reverse-dameng-batch-tests quesail-er-reverse-dameng-batch
    SOURCES tests/er_reverse_dameng_batch_test.cpp
    INCLUDES src/core
    TIMEOUT 30)
quesail_add_core_test(quesail-batch-metadata-groups-tests quesail-batch-metadata-groups
    SOURCES tests/batch_metadata_groups_test.cpp
    INCLUDES src/core
    LIBS quesail_compare
    TIMEOUT 30)
quesail_add_core_test(quesail-batch-object-rename-tests quesail-batch-object-rename
    SOURCES tests/batch_object_rename_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-server-dashboard-tests quesail-server-dashboard
    SOURCES tests/server_dashboard_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-background-task-persistence-tests quesail-background-task-persistence
    SOURCES tests/background_task_persistence_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-session-reconnect-tests quesail-session-reconnect
    SOURCES tests/session_reconnect_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-metadata-extras-tests quesail-metadata-extras
    SOURCES tests/metadata_extras_test.cpp
    INCLUDES src/core
    TIMEOUT 30)

# Core tests with optional driver / JDBC / DuckDB dependencies
quesail_add_core_test(quesail-routine-tests quesail-routines
    SOURCES tests/routine_test.cpp
    INCLUDES src/drivers)
if(QUESAIL_WITH_JDBC)
    target_compile_definitions(quesail-routine-tests PRIVATE QUESAIL_ROUTINE_JDBC=1)
    add_dependencies(quesail-routine-tests quesail-jdbc)
endif()
if(QUESAIL_DUCKDB_EMBED AND QUESAIL_DUCKDB_INCLUDE AND QUESAIL_DUCKDB_LIBRARY)
    target_include_directories(quesail-routine-tests PRIVATE "${QUESAIL_DUCKDB_INCLUDE}")
    target_link_libraries(quesail-routine-tests PRIVATE "${QUESAIL_DUCKDB_LIBRARY}")
    target_compile_definitions(quesail-routine-tests PRIVATE QUESAIL_ROUTINE_DUCKDB=1)
endif()

quesail_add_core_test(quesail-sequence-tests quesail-sequences SOURCES tests/sequence_test.cpp)
quesail_add_core_test(quesail-sql-file-error-context-tests quesail-sql-file-error-context SOURCES tests/sql_file_error_context_test.cpp)
if(QUESAIL_DUCKDB_EMBED AND QUESAIL_DUCKDB_INCLUDE AND QUESAIL_DUCKDB_LIBRARY)
    target_include_directories(quesail-sequence-tests PRIVATE "${QUESAIL_DUCKDB_INCLUDE}")
    target_link_libraries(quesail-sequence-tests PRIVATE "${QUESAIL_DUCKDB_LIBRARY}")
    target_compile_definitions(quesail-sequence-tests PRIVATE QUESAIL_SEQUENCE_DUCKDB=1)
endif()
if(QUESAIL_WITH_JDBC)
    add_dependencies(quesail-sequence-tests quesail-jdbc)
endif()

quesail_add_core_test(quesail-package-tests quesail-packages
    SOURCES tests/package_test.cpp
    INCLUDES src/core)
if(QUESAIL_WITH_JDBC)
    add_dependencies(quesail-package-tests quesail-jdbc)
endif()

quesail_add_core_test(quesail-view-tests quesail-views SOURCES tests/view_test.cpp)
quesail_add_core_test(quesail-workspace-index-store-tests quesail-workspace-index-store
    SOURCES tests/workspace_index_store_test.cpp
    TIMEOUT 30)
if(QUESAIL_DUCKDB_EMBED AND QUESAIL_DUCKDB_INCLUDE AND QUESAIL_DUCKDB_LIBRARY)
    target_include_directories(quesail-view-tests PRIVATE "${QUESAIL_DUCKDB_INCLUDE}")
    target_link_libraries(quesail-view-tests PRIVATE "${QUESAIL_DUCKDB_LIBRARY}")
    target_compile_definitions(quesail-view-tests PRIVATE QUESAIL_VIEW_DUCKDB=1)
endif()

quesail_add_core_test(quesail-tests quesail-core
    SOURCES tests/core_test.cpp
    LIBS quesail_datagen
    DEPS quesail-federate
    TIMEOUT 90)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-tests quesail-jdbc)
endif()

add_executable(quesail-sql-conversion-diff tests/sql_conversion_diff_test.cpp)
target_link_libraries(quesail-sql-conversion-diff PRIVATE quesail_sql_frontend SQLite::SQLite3)
set_target_properties(quesail-sql-conversion-diff PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON AUTOMOC OFF)
add_test(NAME quesail-sql-conversion-diff COMMAND quesail-sql-conversion-diff)
set_tests_properties(quesail-sql-conversion-diff PROPERTIES TIMEOUT 30 LABELS "sql;unit")

quesail_add_core_test(quesail-native-driver-tests quesail-native-drivers
    SOURCES tests/native_driver_test.cpp
    TIMEOUT 60)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-native-driver-tests quesail-jdbc)
endif()
if(quesail_firebird_link_library)
    target_compile_definitions(quesail-native-driver-tests PRIVATE QUESAIL_TEST_HAS_FIREBIRD=1)
    target_include_directories(quesail-native-driver-tests PRIVATE "${QUESAIL_FIREBIRD_INCLUDE}")
endif()
if(QUESAIL_DUCKDB_EMBED AND QUESAIL_DUCKDB_ROOT AND NOT QUESAIL_WIN7 AND NOT QUESAIL_HARMONYOS)
    target_compile_definitions(quesail-native-driver-tests PRIVATE QUESAIL_TEST_HAS_DUCKDB=1)
    target_include_directories(quesail-native-driver-tests PRIVATE "${QUESAIL_DUCKDB_INCLUDE}")
    target_link_libraries(quesail-native-driver-tests PRIVATE "${QUESAIL_DUCKDB_LIBRARY}")
endif()

quesail_add_core_test(quesail-priority-datasources-tests quesail-priority-datasources
    SOURCES tests/priority_datasources_regression_test.cpp
    LIBS quesail_datagen ${QUESAIL_QT}::Network
    TIMEOUT 90)
if(QUESAIL_DUCKDB_EMBED AND QUESAIL_DUCKDB_ROOT AND NOT QUESAIL_WIN7 AND NOT QUESAIL_HARMONYOS)
    target_compile_definitions(quesail-priority-datasources-tests PRIVATE QUESAIL_TEST_HAS_DUCKDB=1)
    target_include_directories(quesail-priority-datasources-tests PRIVATE "${QUESAIL_DUCKDB_INCLUDE}")
    target_link_libraries(quesail-priority-datasources-tests PRIVATE "${QUESAIL_DUCKDB_LIBRARY}")
endif()

quesail_add_core_test(quesail-tier1-live-golden-tests quesail-tier1-live-golden
    SOURCES tests/tier1_live_golden_test.cpp
    TIMEOUT 120)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-tier1-live-golden-tests quesail-jdbc)
endif()

# Desktop UI tests
quesail_add_desktop_test(quesail-migration-v2-tests quesail-migration-v2
    SOURCES tests/migration_v2_test.cpp)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-migration-v2-tests quesail-jdbc)
endif()

quesail_add_desktop_test(quesail-migration-agent-tests quesail-migration-agent
    SOURCES tests/migration_agent_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-workbench-regression-tests quesail-workbench-regression
    SOURCES
        tests/workbench_regression_test.hpp
        tests/workbench_regression_test.cpp
        tests/workbench_regression_test_part2.cpp
        tests/workbench_regression_test_part3.cpp
        tests/workbench_regression_test_part4.cpp
    LIBS quesail_sql_ide
    PCH
    TIMEOUT 180)
if(TARGET quesail-jdbc)
    add_dependencies(quesail-workbench-regression-tests quesail-jdbc)
endif()

quesail_add_desktop_test(quesail-migration-compare-rollback-tests quesail-migration-compare-rollback
    SOURCES tests/migration_compare_rollback_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-desktop-track1-security-tests quesail-desktop-track1-security
    SOURCES tests/desktop_track1_security_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dump-config-tests quesail-dump-config
    SOURCES tests/dump_config_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-partition-phase1-tests quesail-partition-phase1
    SOURCES tests/partition_phase1_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-partition-phase2-tests quesail-partition-phase2
    SOURCES tests/partition_phase2_test.cpp
    TIMEOUT 60)

quesail_add_core_test(quesail-partition-phase3-tests quesail-partition-phase3
    SOURCES tests/partition_phase3_test.cpp
    INCLUDES src/core
    TIMEOUT 60)

quesail_add_desktop_test(quesail-partition-phase4-tests quesail-partition-phase4
    SOURCES tests/partition_phase4_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-partition-phase5-tests quesail-partition-phase5
    SOURCES tests/partition_phase5_test.cpp
    TIMEOUT 60)

quesail_add_core_test(quesail-dump-schema-rewrite-tests quesail-dump-schema-rewrite
    SOURCES tests/dump_schema_rewrite_test.cpp
    TIMEOUT 30)

quesail_add_core_test(quesail-tabular-import-tests quesail-tabular-import
    SOURCES tests/tabular_import_test.cpp
    TIMEOUT 60)

quesail_add_core_test(quesail-mysql-fast-dump-tests quesail-mysql-fast-dump
    SOURCES tests/mysql_fast_dump_test.cpp
    TIMEOUT 30)

quesail_add_core_test(quesail-mariadb-ops-tests quesail-mariadb-ops
    SOURCES tests/mariadb_ops_test.cpp
    TIMEOUT 30)

quesail_add_core_test(quesail-mariadb-deep-features-tests quesail-mariadb-deep-features
    SOURCES tests/mariadb_deep_features_test.cpp
    INCLUDES src/core
    LIBS quesail_migration quesail_compare quesail_sql_lint
    TIMEOUT 30)

quesail_add_core_test(quesail-mariadb-backup-rbac-tests quesail-mariadb-backup-rbac
    SOURCES tests/mariadb_backup_rbac_test.cpp
    LIBS quesail_migration
    TIMEOUT 30)

quesail_add_core_test(quesail-sqlite-table-metadata-tests quesail-sqlite-table-metadata
    SOURCES tests/sqlite_table_metadata_test.cpp
    LIBS quesail_datagen
    TIMEOUT 60)

quesail_add_core_test(quesail-sqlite-ops-and-options-tests quesail-sqlite-ops-and-options
    SOURCES tests/sqlite_ops_and_options_test.cpp
    INCLUDES src/core
    LIBS SQLite::SQLite3
    TIMEOUT 60)

quesail_add_core_test(quesail-duckdb-ops-and-options-tests quesail-duckdb-ops-and-options
    SOURCES tests/duckdb_ops_and_options_test.cpp
    INCLUDES src/core src/drivers
    TIMEOUT 60)

quesail_add_desktop_test(quesail-task-origin-restore-tests quesail-task-origin-restore
    SOURCES tests/task_origin_restore_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-tablespace-extended-tests quesail-tablespace-extended
    SOURCES tests/tablespace_extended_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-tablespace-pane-tests quesail-tablespace-pane
    SOURCES tests/tablespace_pane_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-local-database-create-tests quesail-local-database-create
    SOURCES tests/local_database_create_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-component-activation-tests quesail-component-activation
    SOURCES tests/component_activation_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-sqlserver-dba-tests quesail-sqlserver-dba
    SOURCES tests/sqlserver_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dameng-dba-tests quesail-dameng-dba
    SOURCES tests/dameng_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-oracle-dba-tests quesail-oracle-dba
    SOURCES tests/oracle_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dba-wave2-ops-tests quesail-dba-wave2-ops
    SOURCES tests/dba_wave2_ops_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-postgres-dba-tests quesail-postgres-dba
    SOURCES tests/postgres_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-mysql-dba-tests quesail-mysql-dba
    SOURCES tests/mysql_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-oceanbase-dba-tests quesail-oceanbase-dba
    SOURCES tests/oceanbase_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-tidb-dba-tests quesail-tidb-dba
    SOURCES tests/tidb_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-cn-pg-dba-tests quesail-cn-pg-dba
    SOURCES tests/cn_pg_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-opengauss-cluster-tests quesail-opengauss-cluster
    SOURCES tests/opengauss_cluster_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-cluster-support-tests quesail-cluster-support
    SOURCES tests/cluster_support_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-clickhouse-dba-tests quesail-clickhouse-dba
    SOURCES tests/clickhouse_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-dba-tests quesail-doris-dba
    SOURCES tests/doris_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-suite-tests quesail-doris-suite
    SOURCES tests/doris_suite_test.cpp
    TIMEOUT 60)
target_include_directories(quesail-doris-suite-tests PRIVATE src/core)

quesail_add_desktop_test(quesail-doris-layout-tests quesail-doris-layout
    SOURCES tests/doris_layout_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-mv-tests quesail-doris-mv
    SOURCES tests/doris_mv_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-storage-tests quesail-doris-storage
    SOURCES tests/doris_storage_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-profile-tests quesail-doris-profile
    SOURCES tests/doris_profile_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-ingest-tests quesail-doris-ingest
    SOURCES tests/doris_ingest_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-doris-governance-tests quesail-doris-governance
    SOURCES tests/doris_governance_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-db2-dba-tests quesail-db2-dba
    SOURCES tests/db2_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-saphana-dba-tests quesail-saphana-dba
    SOURCES tests/saphana_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-newsql-dba-tests quesail-newsql-dba
    SOURCES tests/newsql_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dba-live-monitor-tests quesail-dba-live-monitor
    SOURCES tests/dba_live_monitor_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dba-health-report-tests quesail-dba-health-report
    SOURCES tests/dba_health_report_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-snowflake-dba-tests quesail-snowflake-dba
    SOURCES tests/snowflake_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-lakehouse-dba-tests quesail-lakehouse-dba
    SOURCES tests/lakehouse_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-trino-dba-tests quesail-trino-dba
    SOURCES tests/trino_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-cloud-dw-dba-tests quesail-cloud-dw-dba
    SOURCES tests/cloud_dw_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-analytics-dw-dba-tests quesail-analytics-dw-dba
    SOURCES tests/analytics_dw_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-tdengine-dba-tests quesail-tdengine-dba
    SOURCES tests/tdengine_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-timeseries-dba-tests quesail-timeseries-dba
    SOURCES tests/timeseries_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-mongodb-dba-tests quesail-mongodb-dba
    SOURCES tests/mongodb_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-search-dba-tests quesail-search-dba
    SOURCES tests/search_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-embedded-jvm-dba-tests quesail-embedded-jvm-dba
    SOURCES tests/embedded_jvm_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-yashan-dba-tests quesail-yashan-dba
    SOURCES tests/yashan_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-gbase-dba-tests quesail-gbase-dba
    SOURCES tests/gbase_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-cn-pg-ext-dba-tests quesail-cn-pg-ext-dba
    SOURCES tests/cn_pg_ext_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dist-mysql-dba-tests quesail-dist-mysql-dba
    SOURCES tests/dist_mysql_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-milvus-dba-tests quesail-milvus-dba
    SOURCES tests/milvus_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dynamodb-dba-tests quesail-dynamodb-dba
    SOURCES tests/dynamodb_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-neo4j-dba-tests quesail-neo4j-dba
    SOURCES tests/neo4j_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-hbase-dba-tests quesail-hbase-dba
    SOURCES tests/hbase_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-risingwave-dba-tests quesail-risingwave-dba
    SOURCES tests/risingwave_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-etcd-dba-tests quesail-etcd-dba
    SOURCES tests/etcd_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-nacos-dba-tests quesail-nacos-dba
    SOURCES tests/nacos_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-consul-dba-tests quesail-consul-dba
    SOURCES tests/consul_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-zookeeper-dba-tests quesail-zookeeper-dba
    SOURCES tests/zookeeper_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-apollo-dba-tests quesail-apollo-dba
    SOURCES tests/apollo_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-legacy-cn-dba-tests quesail-legacy-cn-dba
    SOURCES tests/legacy_cn_dba_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-typed-cell-editor-tests quesail-typed-cell-editor
    SOURCES tests/typed_cell_editor_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-grid-batch-edit-tests quesail-grid-batch-edit
    SOURCES tests/grid_batch_edit_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-relational-quick-ops-tests quesail-relational-quick-ops
    SOURCES tests/relational_quick_ops_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-table-crud-multi-edit-tests quesail-table-crud-multi-edit
    SOURCES tests/table_crud_and_multi_edit_test.cpp
    TIMEOUT 60)

quesail_add_core_test(quesail-column-type-spec-tests quesail-column-type-spec
    SOURCES tests/column_type_spec_test.cpp)

quesail_add_core_test(quesail-server-output-tests quesail-server-output
    SOURCES tests/server_output_test.cpp)

quesail_add_desktop_test(quesail-multi-query-tests quesail-multi-query
    SOURCES tests/multi_query_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-query-messages-tests quesail-query-messages
    SOURCES tests/query_messages_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-read-only-guard-tests quesail-read-only-guard
    SOURCES tests/read_only_guard_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-password-persistence-tests quesail-password-persistence
    SOURCES tests/password_persistence_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-query-surface-spec-tests quesail-query-surface-spec
    SOURCES tests/query_surface_spec_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-jdbc-url-parser-tests quesail-jdbc-url-parser
    SOURCES tests/jdbc_url_parser_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-nosql-enhancements-tests quesail-nosql-enhancements
    SOURCES tests/nosql_workbench_enhancements_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-multi-engine-surface-tests quesail-multi-engine-surface
    SOURCES tests/multi_engine_surface_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-account-surface-tests quesail-account-surface
    SOURCES tests/account_surface_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-object-batch-sql-tests quesail-object-batch-sql
    SOURCES tests/object_batch_sql_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-transport-tests quesail-transport
    SOURCES tests/transport_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-table-reference-select-tests quesail-table-reference-select
    SOURCES tests/table_reference_select_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-editor-statement-gutter-tests quesail-editor-statement-gutter
    SOURCES tests/editor_statement_gutter_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-editor-statement-frame-tests quesail-editor-statement-frame
    SOURCES tests/editor_statement_frame_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-catalog-filter-tests quesail-catalog-filter
    SOURCES tests/catalog_filter_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-editor-bracket-pairs-tests quesail-editor-bracket-pairs
    SOURCES tests/editor_bracket_pairs_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-editor-smart-indent-tests quesail-editor-smart-indent
    SOURCES tests/editor_smart_indent_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-formatter-settings-tests quesail-formatter-settings
    SOURCES tests/formatter_settings_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-font-settings-tests quesail-font-settings
    SOURCES tests/font_settings_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-navigation-state-restore-tests quesail-navigation-state-restore
    SOURCES tests/navigation_state_restore_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-project-scope-desktop-tests quesail-project-scope-desktop
    SOURCES tests/project_scope_desktop_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-result-grid-appearance-tests quesail-result-grid-appearance
    SOURCES tests/result_grid_appearance_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-drop-impact-tests quesail-drop-impact
    SOURCES tests/drop_impact_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-sql-outline-sync-tests quesail-sql-outline-sync
    SOURCES tests/sql_outline_sync_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-result-sql-origin-tests quesail-result-sql-origin
    SOURCES tests/result_sql_origin_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-driver-error-action-tests quesail-driver-error-action
    SOURCES tests/driver_error_action_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-expired-password-tests quesail-expired-password
    SOURCES tests/expired_password_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-dba-tools-tab-tests quesail-dba-tools-tab
    SOURCES tests/dba_tools_tab_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-ui-tests quesail-ui
    SOURCES
        tests/ui_test.hpp
        tests/ui_test.cpp
        tests/ui_test_part2.cpp
        tests/ui_test_part3.cpp
        tests/ui_test_part4.cpp
    PCH
    SHARDS 4
    TIMEOUT 180)
if(QUESAIL_WITH_JDBC)
    add_dependencies(quesail-ui-tests quesail-jdbc)
endif()

quesail_add_desktop_test(quesail-menu-indicator-tests quesail-menu-indicator
    SOURCES tests/menu_indicator_test.cpp
    TIMEOUT 30)

quesail_add_desktop_test(quesail-result-header-tests quesail-result-header
    SOURCES tests/result_header_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-adaptive-table-columns-tests quesail-adaptive-table-columns
    SOURCES tests/adaptive_table_columns_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-table-ddl-pane-tests quesail-table-ddl-pane
    SOURCES tests/table_ddl_pane_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-object-list-filter-tests quesail-object-list-filter
    SOURCES tests/object_list_filter_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-memory-diagnostics-tests quesail-memory-diagnostics
    SOURCES tests/memory_diagnostics_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-observability-diagnostics-tests quesail-observability-diagnostics
    SOURCES tests/observability_diagnostics_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-ui-perf-tests quesail-ui-perf
    SOURCES tests/ui_perf_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-theme-system-tests quesail-theme-system
    SOURCES tests/theme_system_test.cpp
    TIMEOUT 90)

quesail_add_desktop_test(quesail-script-p0-p1-tests quesail-script-p0-p1
    SOURCES tests/script_editor_p0_p1_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-system-metadata-cache-tests quesail-system-metadata-cache
    SOURCES tests/system_metadata_cache_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-er-tests quesail-er-model
    SOURCES tests/er_model_test.cpp
    QRC resources/action-icons/action_icons.qrc)
quesail_add_desktop_test(quesail-dictionary-web-html-tests quesail-dictionary-web-html
    SOURCES tests/dictionary_web_html_test.cpp
    TIMEOUT 30)
quesail_add_core_test(quesail-er-pro-modeling-tests quesail-er-pro-modeling
    SOURCES tests/er_pro_modeling_test.cpp
    LIBS quesail_compare
    TIMEOUT 60)

quesail_add_desktop_test(quesail-file-open-tests quesail-file-open
    SOURCES tests/file_open_test.cpp
    TIMEOUT 90)
target_compile_definitions(quesail-file-open-tests PRIVATE QUESAIL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")

quesail_add_desktop_test(quesail-infra-connections-tests quesail-infra-connections
    SOURCES tests/infra_connections_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-object-storage-tests quesail-object-storage
    SOURCES tests/object_storage_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-object-storage-advanced-tests quesail-object-storage-advanced
    SOURCES tests/object_storage_advanced_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-wave1-tests quesail-wave1
    SOURCES tests/wave1_storage_datafiles_memcached_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-wave2-tests quesail-wave2
    SOURCES tests/wave2_engines_observability_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-wave3-tests quesail-wave3
    SOURCES tests/wave3_modern_docker_api_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-wave4-tests quesail-wave4
    SOURCES tests/wave4_localkv_rdp_vnc_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-mq-workbench-tests quesail-mq-workbench
    SOURCES tests/mq_workbench_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-mq-deep-ops-tests quesail-mq-deep-ops
    SOURCES tests/mq_deep_ops_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-editor-vim-zmodem-tests quesail-editor-vim-zmodem
    SOURCES tests/editor_vim_and_zmodem_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-other-connect-deep-tests quesail-other-connect-deep
    SOURCES tests/other_connect_deep_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-mq-deep-workbench-tests quesail-mq-deep-workbench
    SOURCES tests/mq_deep_workbench_test.cpp
    TIMEOUT 90)

quesail_add_desktop_test(quesail-config-center-deep-tests quesail-config-center-deep
    SOURCES tests/config_center_deep_test.cpp
    TIMEOUT 90)

quesail_add_desktop_test(quesail-nosql-longtail-tests quesail-nosql-longtail
    SOURCES tests/nosql_longtail_test.cpp
    TIMEOUT 90)

quesail_add_desktop_test(quesail-ssh-sftp-deep-tests quesail-ssh-sftp-deep
    SOURCES tests/ssh_sftp_deep_test.cpp
    TIMEOUT 90)

quesail_add_desktop_test(quesail-sql-olap-lakehouse-tests quesail-sql-olap-lakehouse
    SOURCES tests/sql_olap_lakehouse_test.cpp
    TIMEOUT 90)

quesail_add_desktop_test(quesail-graph-workbench-tests quesail-graph-workbench
    SOURCES tests/graph_workbench_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-olap-ts-workbench-tests quesail-olap-ts-workbench
    SOURCES tests/olap_ts_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-redis-ops-tools-tests quesail-redis-ops-tools
    SOURCES tests/redis_ops_tools_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-update-dialog-tests quesail-update-dialog
    SOURCES tests/update_dialog_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-connection-copy-uri-tests quesail-connection-copy-uri
    SOURCES tests/connection_copy_uri_test.cpp
    TIMEOUT 60)

# Driver integration tests
quesail_add_core_test(quesail-postgres-tests quesail-postgres
    SOURCES tests/postgres_test.cpp
    LIBS quesail_datagen
    DEPS quesail-federate
    LABELS live-db
    TIMEOUT 120)

quesail_add_core_test(quesail-sql-live-procedural-tests quesail-sql-live-procedural
    SOURCES tests/sql_live_procedural_regression_test.cpp
    LABELS live-db
    TIMEOUT 120)

if(MYSQL_FOUND)
    find_package(${QUESAIL_QT} REQUIRED COMPONENTS Network)
    quesail_add_core_test(quesail-mysql-schema-tests quesail-mysql-schema
        SOURCES tests/mysql_schema_test.cpp
        LIBS quesail_datagen ${QUESAIL_QT}::Network
        DEFS QUESAIL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        DEPS quesail-federate
        LABELS live-db
        TIMEOUT 60)
    quesail_add_core_test(quesail-mariadb-tests quesail-mariadb
        SOURCES tests/mysql_schema_test.cpp
        LIBS quesail_datagen ${QUESAIL_QT}::Network
        DEFS QUESAIL_MARIADB_TEST=1 QUESAIL_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
        LABELS live-db
        TIMEOUT 180)
    quesail_add_core_test(quesail-mariadb-live-deep-tests quesail-mariadb-live-deep
        SOURCES tests/mariadb_live_deep_test.cpp
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
        LIBS quesail_compare ${QUESAIL_QT}::Network
        LABELS live-db
        TIMEOUT 180)
    quesail_add_core_test(quesail-mysql-auth-tests quesail-mysql-auth
        SOURCES tests/mysql_native_auth_test.cpp
        LIBS ${QUESAIL_QT}::Network OpenSSL::Crypto
        INCLUDES "${CMAKE_CURRENT_SOURCE_DIR}/src/core"
        TIMEOUT 30)
endif()

if(QUESAIL_WITH_ORACLE AND NOT CMAKE_CROSSCOMPILING)
    quesail_add_core_test(quesail-oracle-tests quesail-oracle
        SOURCES tests/oracle_test.cpp
        LIBS ${QUESAIL_QT}::Network
        LABELS live-db
        TIMEOUT 360)
endif()

if(NOT QUESAIL_HARMONYOS)
    quesail_add_core_test(quesail-agent-tests quesail-agent
        SOURCES tests/agent_access_test.cpp
        LIBS quesail_ai
        DEFS QUESAIL_TEST_AGENT_CLI="$<TARGET_FILE:quesail-cli>"
        DEPS quesail-cli)
endif()

quesail_add_core_test(quesail-firebird-extended-objects-tests quesail-firebird-extended-objects
    SOURCES tests/firebird_extended_objects_test.cpp
    LIBS quesail_compare
    TIMEOUT 120)

quesail_add_core_test(quesail-trigger-header-firebird-tests quesail-trigger-header-firebird
    SOURCES tests/trigger_header_and_firebird_test.cpp
    TIMEOUT 60)

quesail_add_core_test(quesail-gbase8s-mysql-temporal-tests quesail-gbase8s-mysql-temporal
    SOURCES tests/gbase8s_mysql_mode_and_temporal_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-column-hover-view-trace-tests quesail-column-hover-view-trace
    SOURCES tests/column_hover_view_trace_test.cpp
    PCH)

quesail_add_desktop_test(quesail-hover-locate-and-index-ddl-tests quesail-hover-locate-and-index-ddl
    SOURCES tests/hover_locate_and_index_ddl_test.cpp
    PCH)

quesail_add_desktop_test(quesail-object-dependencies-filter-tests quesail-object-dependencies-filter
    SOURCES tests/object_dependencies_filter_test.cpp
    PCH)

quesail_add_core_test(quesail-node-action-invariants-tests quesail-node-action-invariants
    SOURCES tests/node_action_invariants_test.cpp)

quesail_add_core_test(quesail-catalog-tree-cache-tests quesail-catalog-tree-cache
    SOURCES tests/catalog_tree_cache_test.cpp)

quesail_add_core_test(quesail-project-scope-tests quesail-project-scope
    SOURCES tests/project_scope_test.cpp)

quesail_add_core_test(quesail-driver-pure-logic-tests quesail-driver-pure-logic
    SOURCES tests/driver_pure_logic_test.cpp)

quesail_add_core_test(quesail-sql-optimizer-coverage-tests quesail-sql-optimizer-coverage
    SOURCES tests/sql_optimizer_coverage_test.cpp)

quesail_add_core_test(quesail-core-migration-batch-coverage-tests quesail-core-migration-batch-coverage
    SOURCES tests/core_migration_batch_coverage_test.cpp
    LIBS quesail_migration)

quesail_add_core_test(quesail-migration-scale-tests quesail-migration-scale
    SOURCES tests/migration_scale_phase1_2_test.cpp
    INCLUDES src/core
    LIBS quesail_migration SQLite::SQLite3
    LABELS unit
    TIMEOUT 60)

quesail_add_core_test(quesail-migration-cdc-tests quesail-migration-cdc
    SOURCES tests/migration_cdc_stage_test.cpp
    INCLUDES src/core
    LIBS quesail_migration SQLite::SQLite3
    LABELS unit
    TIMEOUT 60)

quesail_add_desktop_test(quesail-navigation-actions-dispatch-tests quesail-navigation-actions-dispatch
    SOURCES tests/navigation_actions_dispatch_test.cpp
    PCH)

quesail_add_desktop_test(quesail-app-lock-tests quesail-app-lock
    SOURCES tests/app_lock_test.cpp
    PCH)

quesail_add_desktop_test(quesail-update-center-tests quesail-update-center
    SOURCES tests/update_center_test.cpp
    PCH)

quesail_add_desktop_test(quesail-editor-behavior-settings-tests quesail-editor-behavior-settings
    SOURCES tests/editor_behavior_settings_test.cpp
    PCH)

quesail_add_desktop_test(quesail-git-versioning-tests quesail-git-versioning
    SOURCES tests/git_versioning_test.cpp
    PCH)

quesail_add_desktop_test(quesail-instrumentation-suite-tests quesail-instrumentation-suite
    SOURCES tests/instrumentation_suite_test.cpp
    PCH)

quesail_add_core_test(quesail-docker-deep-tests quesail-docker-deep
    SOURCES tests/docker_deep_test.cpp
    INCLUDES src/core
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-observability-workbench-tests quesail-observability-workbench
    SOURCES tests/observability_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-data-folder-workbench-tests quesail-data-folder-workbench
    SOURCES tests/data_folder_workbench_test.cpp
    TIMEOUT 60)

quesail_add_desktop_test(quesail-cache-workbench-tests quesail-cache-workbench
    SOURCES tests/cache_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-smb-webhdfs-ftp-tests quesail-smb-webhdfs-ftp
    SOURCES tests/smb_webhdfs_ftp_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-tracing-workbench-tests quesail-tracing-workbench
    SOURCES tests/tracing_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-schema-registry-tests quesail-schema-registry
    SOURCES tests/schema_registry_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-oci-registry-tests quesail-oci-registry
    SOURCES tests/oci_registry_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-lakehouse-ai-workbench-tests quesail-lakehouse-ai-workbench
    SOURCES tests/lakehouse_ai_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-sftp-cloud-tables-tests quesail-sftp-cloud-tables
    SOURCES tests/sftp_and_cloud_tables_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-workflow-scheduler-tests quesail-workflow-scheduler
    SOURCES tests/workflow_scheduler_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-s3-extended-providers-tests quesail-s3-extended-providers
    SOURCES tests/s3_extended_providers_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-unity-catalog-tests quesail-unity-catalog
    SOURCES tests/unity_catalog_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-cloud-platform-workbench-tests quesail-cloud-platform-workbench
    SOURCES tests/cloud_platform_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-obs-ops-workbench-tests quesail-obs-ops-workbench
    SOURCES tests/obs_ops_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-api-gateway-workbench-tests quesail-api-gateway-workbench
    SOURCES tests/api_gateway_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-devops-platform-workbench-tests quesail-devops-platform-workbench
    SOURCES tests/devops_platform_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-batch3-engines-tests quesail-batch3-engines
    SOURCES tests/batch3_engines_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 60)

quesail_add_desktop_test(quesail-vespa-workbench-tests quesail-vespa-workbench
    SOURCES tests/vespa_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-dgraph-workbench-tests quesail-dgraph-workbench
    SOURCES tests/dgraph_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-tikv-pd-workbench-tests quesail-tikv-pd-workbench
    SOURCES tests/tikv_pd_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-emqx-workbench-tests quesail-emqx-workbench
    SOURCES tests/emqx_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

quesail_add_desktop_test(quesail-jenkins-workbench-tests quesail-jenkins-workbench
    SOURCES tests/jenkins_workbench_test.cpp
    LIBS ${QUESAIL_QT}::Network
    TIMEOUT 90)

if(TARGET quesail-driver-host)
    quesail_add_desktop_test(quesail-driver-plugin-host-tests quesail-driver-plugin-host
        SOURCES tests/driver_plugin_host_test.cpp
        TIMEOUT 60)
    add_dependencies(quesail-driver-plugin-host-tests quesail-driver-host)
    target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE
        QUESAIL_DRIVER_HOST_EXECUTABLE="$<TARGET_FILE:quesail-driver-host>")
    if(QUESAIL_DYNAMIC_NATIVE_DRIVERS)
        target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE
            QUESAIL_DYNAMIC_NATIVE_DRIVERS=1
            QUESAIL_DRIVER_PLUGINS_BUILD_DIR="${QUESAIL_DRIVER_PLUGINS_DIR}"
            QUESAIL_DRIVER_PLUGINS_TEST_DIR="${QUESAIL_TEST_DRIVER_PLUGINS_DIR}")
        if(TARGET quesail_driver_sqlite_sample)
            add_dependencies(quesail-driver-plugin-host-tests quesail_driver_sqlite_sample)
        endif()
        if(TARGET quesail_driver_odbc)
            add_dependencies(quesail-driver-plugin-host-tests quesail_driver_odbc)
            target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE QUESAIL_ODBC_PLUGIN_ENABLED=1)
        endif()
        if(TARGET quesail_driver_redis)
            add_dependencies(quesail-driver-plugin-host-tests quesail_driver_redis)
            target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE QUESAIL_REDIS_PLUGIN_ENABLED=1)
        endif()
        if(TARGET quesail_driver_postgres)
            add_dependencies(quesail-driver-plugin-host-tests quesail_driver_postgres)
            target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE QUESAIL_POSTGRES_PLUGIN_ENABLED=1)
        endif()
        if(TARGET quesail_driver_mysql)
            add_dependencies(quesail-driver-plugin-host-tests quesail_driver_mysql)
            target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE QUESAIL_MYSQL_PLUGIN_ENABLED=1)
        endif()
        if(TARGET quesail_driver_oracle)
            add_dependencies(quesail-driver-plugin-host-tests quesail_driver_oracle)
            target_compile_definitions(quesail-driver-plugin-host-tests PRIVATE QUESAIL_ORACLE_PLUGIN_ENABLED=1)
        endif()
        if(TARGET quesail_driver_plugins)
            if(TARGET quesail-security-logging-tests)
                add_dependencies(quesail-security-logging-tests quesail_driver_plugins)
            endif()
            if(TARGET quesail-native-driver-tests)
                add_dependencies(quesail-native-driver-tests quesail_driver_plugins)
            endif()
        endif()
    endif()
endif()
