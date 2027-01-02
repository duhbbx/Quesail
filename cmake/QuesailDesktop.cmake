# Desktop UI static modules, quesail_desktop interface target, and main GUI application.

set(quesail_desktop_ui_sources
    apps/desktop/application_help.cpp
    apps/desktop/application_settings.cpp
    apps/desktop/application_settings_editor_prefs.cpp
    apps/desktop/git_repo_registry.cpp
    apps/desktop/saved_sql_target_store.cpp
    apps/desktop/chrome_buttons.cpp
    apps/desktop/diagnostic_card.cpp
    apps/desktop/context_select.cpp
    apps/desktop/editor_perf_helpers.cpp
    apps/desktop/env_watermark_overlay.cpp
    apps/desktop/export_paths.cpp
    apps/desktop/result_export_dialog.cpp
    apps/desktop/hex_viewer.cpp
    apps/desktop/schema_payload_dialog.cpp
    apps/desktop/schema_payload_preview_widget.cpp
    apps/desktop/wire_proxy_pane.cpp
    apps/desktop/local_kv_browser_pane.cpp
    apps/desktop/hover_details.cpp
    apps/desktop/item_view_delegates.cpp
    apps/desktop/json_code_view.cpp
    apps/desktop/keymap_dialog.cpp
    apps/desktop/memory_monitor_dialog.cpp
    apps/desktop/perf_diagnostics_tabs.cpp
    apps/desktop/perf_status_badge.cpp
    apps/desktop/unclean_exit_banner.cpp
    apps/desktop/ui_hang_watchdog.cpp
    apps/desktop/message_dialog.cpp
    apps/desktop/object_list_filter.cpp
    apps/desktop/object_tree.cpp
    apps/desktop/operation_monitor.cpp
    apps/desktop/plugin_manager_dialog.cpp
    apps/desktop/quick_action_icons.cpp
    apps/desktop/search_highlights.cpp
    apps/desktop/table_auto_fit.cpp
    apps/desktop/select.cpp
    apps/desktop/single_line_status_label.cpp
    apps/desktop/structured_code_view.cpp
    apps/desktop/task_center.cpp
    apps/desktop/task_scope.cpp
    apps/desktop/command_registry.cpp
    apps/desktop/desktop_engine_host.cpp
    apps/desktop/change_plan_card.cpp
    apps/desktop/change_plan_audit_dialog.cpp
    apps/desktop/ai_change_plan_bridge.cpp
    apps/desktop/task_hover_popup.cpp
    apps/desktop/task_toast_overlay.cpp
    apps/desktop/theme_style.cpp
    apps/desktop/toolbar_menu.cpp
    apps/desktop/ui_i18n_filter.cpp
    apps/desktop/ui_motion.cpp
    apps/desktop/ui_perf_monitor.cpp
    apps/desktop/ui_preferences_cache.cpp
    apps/desktop/update_dialog.cpp
    apps/desktop/update_center_app_tab.cpp
    apps/desktop/update_center_components_tab.cpp
    apps/desktop/update_center_changelog_tab.cpp
    apps/desktop/update_center_dialog.cpp
    apps/desktop/main_window_updates.cpp
    apps/desktop/window_appearance.cpp
    apps/desktop/font_picker_helpers.cpp
)
add_library(quesail_desktop_ui STATIC ${quesail_desktop_ui_sources})
set_property(TARGET quesail_desktop_ui PROPERTY AUTORCC ON)
quesail_apply_host_qt_tools(quesail_desktop_ui)
target_include_directories(quesail_desktop_ui PUBLIC apps/desktop)
target_link_libraries(quesail_desktop_ui PUBLIC quesail_core quesail_ai ${QUESAIL_QT}::Widgets)
set(quesail_fonts_src_dir "${CMAKE_SOURCE_DIR}/resources/fonts")
set(quesail_fonts_out_dir "${CMAKE_BINARY_DIR}/fonts")
set(quesail_font_files
    Inter-Regular.ttf
    Inter-SemiBold.ttf
    LXGWNeoXiHei.ttf
    OFL-NOTICES.txt)
set(quesail_font_outputs)
foreach(quesail_font_file IN LISTS quesail_font_files)
    add_custom_command(
        OUTPUT "${quesail_fonts_out_dir}/${quesail_font_file}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${quesail_fonts_out_dir}"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "${quesail_fonts_src_dir}/${quesail_font_file}"
                "${quesail_fonts_out_dir}/${quesail_font_file}"
        DEPENDS "${quesail_fonts_src_dir}/${quesail_font_file}"
        COMMENT "Staging bundled font ${quesail_font_file}")
    list(APPEND quesail_font_outputs "${quesail_fonts_out_dir}/${quesail_font_file}")
endforeach()
add_custom_target(quesail_fonts_assets DEPENDS ${quesail_font_outputs})
add_dependencies(quesail_desktop_ui quesail_fonts_assets)
set_source_files_properties(apps/desktop/window_appearance.cpp PROPERTIES
    COMPILE_DEFINITIONS "QUESAIL_BUILD_FONTS_DIR=\"${quesail_fonts_out_dir}\";QUESAIL_SOURCE_FONTS_DIR=\"${quesail_fonts_src_dir}\"")
if(APPLE)
    target_sources(quesail_desktop_ui PRIVATE
        apps/desktop/app_lock_monitor.hpp
        apps/desktop/context_menu_mac.mm
        apps/desktop/system_auth_mac.mm
        apps/desktop/app_lock_monitor_mac.mm)
    set_source_files_properties(
        apps/desktop/context_menu_mac.mm
        apps/desktop/system_auth_mac.mm
        apps/desktop/app_lock_monitor_mac.mm
        PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_link_libraries(quesail_desktop_ui PUBLIC "-framework AppKit" "-framework QuartzCore" "-framework LocalAuthentication")
elseif(WIN32)
    target_sources(quesail_desktop_ui PRIVATE
        apps/desktop/app_lock_monitor.hpp
        apps/desktop/system_auth_win.cpp
        apps/desktop/app_lock_monitor_win.cpp)
    target_link_libraries(quesail_desktop_ui PUBLIC credui wtsapi32)
else()
    target_sources(quesail_desktop_ui PRIVATE
        apps/desktop/app_lock_monitor.hpp
        apps/desktop/system_auth_linux.cpp
        apps/desktop/app_lock_monitor_linux.cpp)
endif()
if(QUESAIL_ENABLE_PCH)
    target_precompile_headers(quesail_desktop_ui PRIVATE
        <QAction> <QByteArray> <QColor> <QDateTime> <QDialog> <QFont> <QHBoxLayout>
        <QHash> <QIcon> <QJsonArray> <QJsonDocument> <QJsonObject> <QLabel> <QLineEdit>
        <QList> <QMap> <QMenu> <QObject> <QPainter> <QPlainTextEdit> <QPushButton>
        <QRegularExpression> <QSet> <QSplitter> <QString> <QStringList> <QTabWidget>
        <QTableView> <QTimer> <QToolButton> <QVBoxLayout> <QVariant> <QVector> <QWidget>
        <algorithm> <atomic> <functional> <memory> <optional> <string> <vector>)
endif()

set(quesail_desktop_editor_sources
    apps/desktop/bi_dashboard_dialogs.cpp
    apps/desktop/bi_dashboard_pane.cpp
    apps/desktop/cell_inspector_drawer.cpp
    apps/desktop/cell_inspector_smart_tabs.cpp
    apps/desktop/geo_preview_widget.cpp
    apps/desktop/chart_painter.cpp
    apps/desktop/chart_view_widget.cpp
    apps/desktop/editor.cpp
    apps/desktop/editor_multicursor.cpp
    apps/desktop/editor_refactoring_actions.cpp
    apps/desktop/editor_json_and_links.cpp
    apps/desktop/editor_statement_gutter.cpp
    apps/desktop/editor_statement_frame.cpp
    apps/desktop/editor_git_gutter.cpp
    apps/desktop/editor_debug_overlay.cpp
    apps/desktop/sql_diff_view.cpp
    apps/desktop/editor_indent_guides.cpp
    apps/desktop/editor_bracket_pairs.cpp
    apps/desktop/editor_smart_indent.cpp
    apps/desktop/editor_commands.cpp
    apps/desktop/editor_vim_mode.cpp
    apps/desktop/editor_completion.cpp
    apps/desktop/editor_lsp_completion_bridge.cpp
    apps/desktop/editor_lsp_session.cpp
    apps/desktop/editor_completion_popup.cpp
    apps/desktop/editor_live_template_session.cpp
    apps/desktop/editor_diagnostics.cpp
    apps/desktop/editor_session_language.cpp
    apps/desktop/editor_diagnostics_graph.cpp
    apps/desktop/editor_hover_preview.cpp
    apps/desktop/editor_search.cpp
    apps/desktop/inline_find_bar.cpp
    apps/desktop/editor_workspace_sync.cpp
    apps/desktop/federated_query_pane.cpp
    apps/desktop/lineage_plan_pane.cpp
    apps/desktop/neo4j_graph_view.cpp
    apps/desktop/query_history_pane.cpp
    apps/desktop/query_messages.cpp
    apps/desktop/query_parameter_dialog.cpp
    apps/desktop/grid_fk_peek.cpp
    apps/desktop/result_pivot_dialog.cpp
    apps/desktop/result_profile_host.cpp
    apps/desktop/result_profile_charts.cpp
    apps/desktop/result_profile_widget.cpp
    apps/desktop/result_profile_dialog.cpp
    apps/desktop/query_result_profile_controller.cpp
    apps/desktop/result_model.cpp
    apps/desktop/sql_ast_view.cpp
    apps/desktop/sql_conversion.cpp
    apps/desktop/sql_document_snapshot.cpp
    apps/desktop/sql_editor_refactoring_helpers.cpp
    apps/desktop/sql_i18n_adapter.cpp
    apps/desktop/sql_optimization.cpp
    apps/desktop/sql_smart_advisor_panel.cpp
    apps/desktop/sql_outline.cpp
    apps/desktop/sql_problems_pane.cpp
    apps/desktop/sql_refactoring_preview_dialog.cpp
    apps/desktop/sql_text_view.cpp
    apps/desktop/sql_workspace_usages_dialog.cpp
    apps/desktop/visual_query_builder_databases.cpp
    apps/desktop/visual_query_builder_pane.cpp
)
add_library(quesail_desktop_editor STATIC ${quesail_desktop_editor_sources})
quesail_apply_host_qt_tools(quesail_desktop_editor)
target_link_libraries(quesail_desktop_editor PUBLIC quesail_desktop_ui)
if(QUESAIL_ENABLE_PCH)
    target_precompile_headers(quesail_desktop_editor REUSE_FROM quesail_desktop_ui)
endif()

set(quesail_desktop_infra_sources
    apps/desktop/api_client_pane.cpp
    apps/desktop/cloud_secret_dialog.cpp
    apps/desktop/comm_advanced_widgets.cpp
    apps/desktop/comm_pane.cpp
    apps/desktop/custom_jdbc_dialog.cpp
    apps/desktop/docker_browser_pane.cpp
    apps/desktop/observability_workbench_pane.cpp
    apps/desktop/data_folder_workbench_pane.cpp
    apps/desktop/memcached_browser_pane.cpp
    apps/desktop/remote_fs_browser_pane.cpp
    apps/desktop/tracing_workbench_pane.cpp
    apps/desktop/schema_registry_pane.cpp
    apps/desktop/oci_registry_pane.cpp
    apps/desktop/lakehouse_ai_workbench_pane.cpp
    apps/desktop/cloud_table_workbench_pane.cpp
    apps/desktop/workflow_scheduler_pane.cpp
    apps/desktop/unity_catalog_pane.cpp
    apps/desktop/cloud_platform_workbench_pane.cpp
    apps/desktop/obs_ops_workbench_pane.cpp
    apps/desktop/api_gateway_workbench_pane.cpp
    apps/desktop/devops_platform_workbench_pane.cpp
    apps/desktop/vespa_workbench_pane.cpp
    apps/desktop/dgraph_workbench_pane.cpp
    apps/desktop/tikv_pd_workbench_pane.cpp
    apps/desktop/emqx_workbench_pane.cpp
    apps/desktop/jenkins_workbench_pane.cpp
    apps/desktop/extended_panes_launcher.cpp
    apps/desktop/infra_browser_pane.cpp
    apps/desktop/remote_desktop_pane.cpp
    apps/desktop/k8s_ops_dialogs.cpp
    apps/desktop/ldap_edit_dialog.cpp
    apps/desktop/mq_ssh_tools_dialog.cpp
    apps/desktop/object_storage_bookmarks.cpp
    apps/desktop/object_storage_bucket_extra.cpp
    apps/desktop/object_storage_dialogs.cpp
    apps/desktop/object_storage_inspector.cpp
    apps/desktop/object_storage_pane.cpp
    apps/desktop/object_storage_pane_ext.cpp
    apps/desktop/object_storage_sync_dialog.cpp
    apps/desktop/object_storage_tools_dialogs.cpp
    apps/desktop/object_storage_transfer.cpp
    apps/desktop/redis_tools_dialog.cpp
    apps/desktop/redis_value_formats.cpp
    apps/desktop/server_ops_pane.cpp
    apps/desktop/sftp_enhanced_dialogs.cpp
    apps/desktop/ssh_command_guard.cpp
    apps/desktop/ssh_forward_pane.cpp
    apps/desktop/ssh_key_dialog.cpp
    apps/desktop/ssh_network_profiles_dialog.cpp
    apps/desktop/ssh_pane.cpp
    apps/desktop/ssh_terminal.cpp
    apps/desktop/ssh_terminal_extras.cpp
    apps/desktop/ssh_terminal_themes.cpp
    apps/desktop/ssh_pane_advanced_ops.cpp
)
add_library(quesail_desktop_infra STATIC ${quesail_desktop_infra_sources})
quesail_apply_host_qt_tools(quesail_desktop_infra)
target_link_libraries(quesail_desktop_infra PUBLIC quesail_desktop_editor quesail_desktop_ui quesail_vterm)
if(TARGET quesail_hiredis)
    add_dependencies(quesail_desktop_infra quesail_hiredis)
endif()
if(TARGET ZLIB::ZLIB)
    set_property(SOURCE apps/desktop/redis_value_formats.cpp APPEND PROPERTY COMPILE_DEFINITIONS QUESAIL_REDIS_ZLIB)
    target_link_libraries(quesail_desktop_infra PRIVATE ZLIB::ZLIB)
endif()
if(QUESAIL_ENABLE_PCH)
    set_source_files_properties(apps/desktop/redis_value_formats.cpp PROPERTIES SKIP_PRECOMPILE_HEADERS ON)
    target_precompile_headers(quesail_desktop_infra PRIVATE
        <QAction> <QByteArray> <QColor> <QDateTime> <QDialog> <QFont> <QHBoxLayout>
        <QHash> <QIcon> <QJsonArray> <QJsonDocument> <QJsonObject> <QLabel> <QLineEdit>
        <QList> <QMap> <QMenu> <QObject> <QPainter> <QPlainTextEdit> <QPushButton>
        <QRegularExpression> <QSet> <QSplitter> <QString> <QStringList> <QTabWidget>
        <QTableView> <QTimer> <QToolButton> <QVBoxLayout> <QVariant> <QVector> <QWidget>
        <algorithm> <atomic> <functional> <memory> <optional> <string> <vector>)
endif()

set(quesail_desktop_transfer_sources
    apps/desktop/data_transfer_assess.cpp
    apps/desktop/data_transfer_databases.cpp
    apps/desktop/data_transfer_models.cpp
    apps/desktop/data_transfer_pages.cpp
    apps/desktop/data_transfer_scale_panel.cpp
    apps/desktop/data_transfer_scale_panel.hpp
    apps/desktop/data_transfer_pane.cpp
    apps/desktop/data_transfer_preview.cpp
    apps/desktop/data_transfer_rollback.cpp
    apps/desktop/file_analytics_pane.cpp
    apps/desktop/migration_copilot_panel.cpp
    apps/desktop/migration_report_dashboard.cpp
    apps/desktop/migration_report_pdf.cpp
    apps/desktop/pii_masking_dialog.cpp
    apps/desktop/schema_compare_endpoints.cpp
    apps/desktop/schema_compare_pane.cpp
    apps/desktop/schema_compare_report.cpp
    apps/desktop/third_party_import_dialog.cpp
)
add_library(quesail_desktop_transfer STATIC ${quesail_desktop_transfer_sources})
quesail_apply_host_qt_tools(quesail_desktop_transfer)
target_link_libraries(quesail_desktop_transfer PUBLIC quesail_desktop_editor quesail_desktop_ui quesail_migration quesail_compare)
if(QUESAIL_ENABLE_PCH)
    target_precompile_headers(quesail_desktop_transfer REUSE_FROM quesail_desktop_ui)
endif()

set(quesail_desktop_design_sources
    apps/desktop/batch_compile_controls.cpp
    apps/desktop/batch_compile_pane.cpp
    apps/desktop/compile_error_locator.cpp
    apps/desktop/cql_view_dialog.cpp
    apps/desktop/db_monitor_pane.cpp
    apps/desktop/server_dashboard_pane.cpp
    apps/desktop/dependency_graph_view.cpp
    apps/desktop/drop_impact_panel.cpp
    apps/desktop/er_canvas.cpp
    apps/desktop/er_diagram_bar.cpp
    apps/desktop/health_recovery_pane.cpp
    apps/desktop/modern_db_workbench_pane.cpp
    apps/desktop/nosql_specialized_dialogs.cpp
    apps/desktop/vector_workbench_dialog.cpp
    apps/desktop/mysql_accounts_pane.cpp
    apps/desktop/mysql_event_dialog.cpp
    apps/desktop/namespace_dialog.cpp
    apps/desktop/object_dialogs.cpp
    apps/desktop/olap_table_design_pane.cpp
    apps/desktop/scheduled_jobs_dialog.cpp
    apps/desktop/sequence_dialog.cpp
    apps/desktop/server_accounts_pane.cpp
    apps/desktop/sqlserver_indexed_view_dialog.cpp
    apps/desktop/table_ddl_pane.cpp
    apps/desktop/table_object_model.cpp
    apps/desktop/table_pane.cpp
    apps/desktop/table_reference_delegate.cpp
    apps/desktop/table_report_dialog.cpp
)
add_library(quesail_desktop_design STATIC ${quesail_desktop_design_sources})
quesail_apply_host_qt_tools(quesail_desktop_design)
target_link_libraries(quesail_desktop_design PUBLIC quesail_desktop_editor quesail_desktop_ui quesail_compare)
if(QUESAIL_ENABLE_PCH)
    target_precompile_headers(quesail_desktop_design REUSE_FROM quesail_desktop_ui)
endif()

set(quesail_er_sources
    apps/desktop/dictionary_document.cpp
    apps/desktop/dictionary_web_html.cpp
    apps/desktop/dictionary_wizard.cpp
    apps/desktop/er_controller.cpp
    apps/desktop/er_pane.cpp
    apps/desktop/report_export.cpp
)
set(quesail_quick_entry_sources
    apps/desktop/automation_pane.cpp
    apps/desktop/data_compare_endpoints.cpp
    apps/desktop/data_compare_pane.cpp
    apps/desktop/referential_subset_pane.cpp
    apps/desktop/data_compare_schema_mode.cpp
    apps/desktop/git_workspace_pane.cpp
    apps/desktop/git_workspace_actions.cpp
    apps/desktop/git_workspace_controller.cpp
    apps/desktop/git_file_history_dialog.cpp
    apps/desktop/query_pane_git_bar.cpp
    apps/desktop/script_repo_sidebar.cpp
    apps/desktop/script_repo_query_tree.cpp
    apps/desktop/script_repo_dock.cpp
    apps/desktop/top_utility_toolbar.cpp
    apps/desktop/editor_script_includes.cpp
    apps/desktop/tabular_import_controls.cpp
    apps/desktop/tabular_new_table_wizard.cpp
    apps/desktop/import_wizard_dialog.cpp
    apps/desktop/dump_config_dialog.cpp
    apps/desktop/dump_progress_page.cpp
    apps/desktop/database_copy_dialog.cpp
    apps/desktop/database_clone_detail_dialog.cpp
    apps/desktop/database_clone_launcher.cpp
    apps/desktop/drag_copy_tables_dialog.cpp
    apps/desktop/table_copy_launcher.cpp
    apps/desktop/partition_ops_dialog.cpp
    apps/desktop/partition_ops_pane.cpp
    apps/desktop/partition_ops_launcher.cpp
    apps/desktop/table_partition_editor.cpp
    apps/desktop/navigation_partition_actions.cpp
    apps/desktop/data_pane_partition_bar.cpp
    apps/desktop/quick_backup.cpp
    apps/desktop/task_origin_snapshots.cpp
    apps/desktop/quick_entries.cpp
    apps/desktop/query_library_pane.cpp
    apps/desktop/query_library_view.cpp
    apps/desktop/quick_entry_bar.cpp
    apps/desktop/quick_jump_dialog.cpp
    apps/desktop/team_sync_dialog.cpp
)
set(quesail_desktop_library_sources
    apps/desktop/agent_mcp_settings.cpp
    apps/desktop/ai_assistant.cpp
    apps/desktop/ai_model_dialog.cpp
    apps/desktop/batch_object_controller.cpp
    apps/desktop/batch_rename_dialog.cpp
    apps/desktop/bulk_table_dialog.cpp
    apps/desktop/connection_copy_menu.cpp
    apps/desktop/connection_controller.cpp
    apps/desktop/connection_dialog.cpp
    apps/desktop/expired_password_dialog.cpp
    apps/desktop/local_database_create_panel.cpp
    apps/desktop/new_local_database_dialog.cpp
    apps/desktop/redis_flush_action.cpp
    apps/desktop/rename_connection_dialog.cpp
    apps/desktop/rename_namespace_dialog.cpp
    apps/desktop/rename_namespace_launcher.cpp
    apps/desktop/connection_cluster_options_helper.cpp
    apps/desktop/connection_options_editor.cpp
    apps/desktop/connection_transport_tester.cpp
    apps/desktop/ssh_jump_route_dialog.cpp
    apps/desktop/connection_transfer.cpp
    apps/desktop/consul_acl_editor.cpp
    apps/desktop/cql_index_dialog.cpp
    apps/desktop/cql_table_dialog.cpp
    apps/desktop/data_generator_multi_table.cpp
    apps/desktop/data_generator_pane.cpp
    apps/desktop/data_generator_turbo_bar.cpp
    apps/desktop/data_generator_rule_helpers.cpp
    apps/desktop/data_grid_model.cpp
    apps/desktop/data_pane.cpp
    apps/desktop/data_pane_enhancements.cpp
    apps/desktop/data_staging_drawer.cpp
    apps/desktop/grid_column_freeze.cpp
    apps/desktop/grid_selection_stats.cpp
    apps/desktop/workspace_split_controller.cpp
    apps/desktop/local_history_dialog.cpp
    apps/desktop/live_template_manager_dialog.cpp
    apps/desktop/fulltext_data_search_pane.cpp
    apps/desktop/main_window_wave2_tools.cpp
    apps/desktop/database_tools.cpp
    apps/desktop/db2_mqt_dialog.cpp
    apps/desktop/debug_controller.cpp
    apps/desktop/debug_pane.cpp
    apps/desktop/debug_timeline_bar.cpp
    apps/desktop/debug_start_dialog.cpp
    apps/desktop/debug_why_not_panel.cpp
    apps/desktop/routine_profiler_panel.cpp
    apps/desktop/routine_test_window.cpp
    apps/desktop/ops_script_dialog.cpp
    apps/desktop/document_editor.cpp
    apps/desktop/driver_error_action.cpp
    apps/desktop/driver_manager_pane.cpp
    apps/desktop/driver_release_resolver.cpp
    apps/desktop/dynamodb_dialog.cpp
    apps/desktop/editor_sql_tools.cpp
    apps/desktop/estimated_plan_view.cpp
    apps/desktop/etcd_key_editor.cpp
    apps/desktop/file_open_controller.cpp
    apps/desktop/firebird_embedded_installer.cpp
    apps/desktop/sqlcipher_installer.cpp
    apps/desktop/firebird_table_ui.cpp
    apps/desktop/firebird_tools_dialog.cpp
    apps/desktop/cassandra_tools_dialog.cpp
    apps/desktop/duckdb_connection_panel.cpp
    apps/desktop/duckdb_navigation_helpers.cpp
    apps/desktop/duckdb_tools_dialog.cpp
    apps/desktop/mariadb_tools_dialog.cpp
    apps/desktop/mariadb_table_ui.cpp
    apps/desktop/dameng_tools_dialog.cpp
    apps/desktop/dameng_tools_ops_page.cpp
    apps/desktop/oracle_tools_dialog.cpp
    apps/desktop/oracle_tools_ops_page.cpp
    apps/desktop/sqlserver_tools_dialog.cpp
    apps/desktop/sqlserver_tools_ops_page.cpp
    apps/desktop/postgres_tools_dialog.cpp
    apps/desktop/mysql_tools_dialog.cpp
    apps/desktop/oceanbase_tools_dialog.cpp
    apps/desktop/tidb_tools_dialog.cpp
    apps/desktop/cn_pg_tools_pane.cpp
    apps/desktop/cn_pg_tools_dialog.cpp
    apps/desktop/cluster_broadcast_page.cpp
    apps/desktop/cluster_monitor_page.cpp
    apps/desktop/cluster_probe_dialog.cpp
    apps/desktop/query_pane_cluster_bar.cpp
    apps/desktop/dba_cluster_attach.cpp
    apps/desktop/opengauss_cluster_pages.cpp
    apps/desktop/clickhouse_tools_dialog.cpp
    apps/desktop/doris_catalog_dialogs.cpp
    apps/desktop/doris_tools_dialog.cpp
    apps/desktop/olap_deep_ops_widgets.cpp
    apps/desktop/doris_stream_load_page.cpp
    apps/desktop/doris_layout_page.cpp
    apps/desktop/doris_mv_page.cpp
    apps/desktop/doris_storage_page.cpp
    apps/desktop/doris_profile_page.cpp
    apps/desktop/doris_ingest_page.cpp
    apps/desktop/doris_governance_page.cpp
    apps/desktop/db2_tools_dialog.cpp
    apps/desktop/saphana_tools_dialog.cpp
    apps/desktop/newsql_tools_dialog.cpp
    apps/desktop/dba_live_monitor_pane.cpp
    apps/desktop/dba_live_monitor_dialog.cpp
    apps/desktop/dba_health_report_pane.cpp
    apps/desktop/dba_health_report_dialog.cpp
    apps/desktop/database_storage_monitor.cpp
    apps/desktop/semantic_graph_workspace_indexer.cpp
    apps/desktop/semantic_graph_inspector_dialog.cpp
    apps/desktop/database_storage_pane.cpp
    apps/desktop/storage_waste_pane.cpp
    apps/desktop/pii_compliance_pane.cpp
    apps/desktop/snowflake_tools_dialog.cpp
    apps/desktop/lakehouse_tools_dialog.cpp
    apps/desktop/trino_tools_dialog.cpp
    apps/desktop/cloud_dw_tools_dialog.cpp
    apps/desktop/analytics_dw_tools_dialog.cpp
    apps/desktop/tdengine_tools_dialog.cpp
    apps/desktop/timeseries_tools_dialog.cpp
    apps/desktop/mongodb_tools_dialog.cpp
    apps/desktop/search_tools_dialog.cpp
    apps/desktop/embedded_jvm_tools_dialog.cpp
    apps/desktop/yashan_tools_dialog.cpp
    apps/desktop/gbase_tools_dialog.cpp
    apps/desktop/cn_pg_ext_tools_dialog.cpp
    apps/desktop/dist_mysql_tools_dialog.cpp
    apps/desktop/legacy_cn_tools_dialog.cpp
    apps/desktop/milvus_tools_dialog.cpp
    apps/desktop/dynamodb_tools_dialog.cpp
    apps/desktop/neo4j_tools_dialog.cpp
    apps/desktop/hbase_tools_dialog.cpp
    apps/desktop/risingwave_tools_dialog.cpp
    apps/desktop/etcd_tools_dialog.cpp
    apps/desktop/nacos_tools_dialog.cpp
    apps/desktop/consul_tools_dialog.cpp
    apps/desktop/zookeeper_tools_dialog.cpp
    apps/desktop/apollo_tools_dialog.cpp
    apps/desktop/typed_cell_editor_delegate.cpp
    apps/desktop/grid_batch_edit_dialog.cpp
    apps/desktop/fk_inline_preview_popup.cpp
    apps/desktop/navigation_file_drop.cpp
    apps/desktop/navigation_table_dnd.cpp
    apps/desktop/navigation_filter_actions.cpp
    apps/desktop/navigation_catalog_cache.cpp
    apps/desktop/navigation_project_bar.cpp
    apps/desktop/navigation_project_actions.cpp
    apps/desktop/project_manager_dialog.cpp
    apps/desktop/project_scope_controller.cpp
    apps/desktop/tool_pane_project_scope.cpp
    apps/desktop/connection_dialog_scope.cpp
    apps/desktop/navigation_locate.cpp
    apps/desktop/object_filter_dialog.cpp
    apps/desktop/save_result_as_table_dialog.cpp
    apps/desktop/editor_multi_edit.cpp
    apps/desktop/favorite_queries_dialog.cpp
    apps/desktop/dba_tools_host_pane.cpp
    apps/desktop/dba_tools_launcher.cpp
    apps/desktop/sqlite_connection_panel.cpp
    apps/desktop/sqlite_tools_dialog.cpp
    apps/desktop/graph_workbench_pane.cpp
    apps/desktop/java_launch_dialog.cpp
    apps/desktop/kylin_actions.cpp
    apps/desktop/application_settings_applock.cpp
    apps/desktop/app_lock_overlay.cpp
    apps/desktop/app_lock_controller.cpp
    apps/desktop/main_window.cpp
    apps/desktop/main_window_app_lock.cpp
    apps/desktop/main_window_agent.cpp
    apps/desktop/main_window_menus.cpp
    apps/desktop/main_window_session.cpp
    apps/desktop/metadata_controller.cpp
    apps/desktop/mongo_workbench_pane.cpp
    apps/desktop/mq_mqtt_live_pane.cpp
    apps/desktop/mq_topology_dlq_dialog.cpp
    apps/desktop/mq_workbench_pane.cpp
    apps/desktop/mq_workbench_deep_ops.cpp
    apps/desktop/multi_query_pane.cpp
    apps/desktop/multi_query_views.cpp
    apps/desktop/account_paradigm_views.cpp
    apps/desktop/account_security_tools.cpp
    apps/desktop/account_surface_spec.cpp
    apps/desktop/catalog_surface_spec.cpp
    apps/desktop/scope_catalog_service.cpp
    apps/desktop/scope_cascade_controller.cpp
    apps/desktop/data_pane_json_view.cpp
    apps/desktop/data_surface_spec.cpp
    apps/desktop/kv_browser_export.cpp
    apps/desktop/config_governance_dialogs.cpp
    apps/desktop/config_watch_panel.cpp
    apps/desktop/connection_jdbc_fill.cpp
    apps/desktop/kv_browser_pane.cpp
    apps/desktop/nacos_editor.cpp
    apps/desktop/navigation_olap_catalog.cpp
    apps/desktop/navigation_actions.cpp
    apps/desktop/navigation_inline_actions.cpp
    apps/desktop/navigation_pane.cpp
    apps/desktop/navigation_state.cpp
    apps/desktop/nosql_editor_completion.cpp
    apps/desktop/nosql_syntax_highlighter.cpp
    apps/desktop/objects_controller.cpp
    apps/desktop/objects_pane.cpp
    apps/desktop/olap_ts_workbench_pane.cpp
    apps/desktop/query_context_controller.cpp
    apps/desktop/query_pane.cpp
    apps/desktop/query_pane_cql_bar.cpp
    apps/desktop/query_pane_dialect_bar.cpp
    apps/desktop/query_pane_result_tools.cpp
    apps/desktop/query_pane_script_io.cpp
    apps/desktop/query_pane_settings.cpp
    apps/desktop/query_pane_ts_bar.cpp
    apps/desktop/query_result_surface.cpp
    apps/desktop/query_safety_controller.cpp
    apps/desktop/read_only_guard_dialog.cpp
    apps/desktop/query_session_controller.cpp
    apps/desktop/query_snippet_controller.cpp
    apps/desktop/query_surface_spec.cpp
    apps/desktop/query_toolbar_extensions.cpp
    apps/desktop/redis_browser_pane.cpp
    apps/desktop/tair_browser_helpers.cpp
    apps/desktop/redis_workspace_tools.cpp
    apps/desktop/result_diff_dialog.cpp
    apps/desktop/result_grid.cpp
    apps/desktop/result_grid_appearance.cpp
    apps/desktop/result_view_options_popover.cpp
    apps/desktop/result_header.cpp
    apps/desktop/search_dialogs.cpp
    apps/desktop/search_index_mapping_builder.cpp
    apps/desktop/search_tree_actions.cpp
    apps/desktop/search_workbench_indices.cpp
    apps/desktop/search_workbench_pane.cpp
    apps/desktop/source_controller.cpp
    apps/desktop/source_pane.cpp
    apps/desktop/trigger_header_bar.cpp
    apps/desktop/application_settings_editor.cpp
    apps/desktop/application_settings_statement_frame.cpp
    apps/desktop/application_settings_editor_behavior.cpp
    apps/desktop/application_settings_safety.cpp
    apps/desktop/about_settings_page.cpp
    apps/desktop/sql_file_dialog.cpp
    apps/desktop/sql_format_profiles_ui.cpp
    apps/desktop/sql_v16_tools_dialog.cpp
    apps/desktop/sql_v16_migration_opt_dialog.cpp
    apps/desktop/editor_v16_live_bridge.cpp
    apps/desktop/sql_formatting.cpp
    apps/desktop/statement_controller.cpp
    apps/desktop/table_design_controller.cpp
    apps/desktop/table_design_rename_impact.cpp
    apps/desktop/table_task_dialog.cpp
    apps/desktop/tablespace_action_dialog.cpp
    apps/desktop/tablespace_dialog.cpp
    apps/desktop/tablespace_pane.cpp
    apps/desktop/tablespace_pane_widgets.cpp
    apps/desktop/workspace_lifecycle.cpp
    apps/desktop/workspace_session_store.cpp
    apps/desktop/workspace_tabs.cpp
    apps/desktop/zookeeper_editor.cpp
    ${quesail_er_sources}
    ${quesail_quick_entry_sources}
)
add_library(quesail_desktop_core STATIC ${quesail_desktop_library_sources})
quesail_apply_host_qt_tools(quesail_desktop_core)
target_link_libraries(quesail_desktop_core PRIVATE
    quesail_desktop_design quesail_desktop_transfer quesail_desktop_infra quesail_desktop_editor quesail_desktop_ui quesail_dba quesail_datagen quesail_compare)
if(QUESAIL_ENABLE_PCH)
    target_precompile_headers(quesail_desktop_core REUSE_FROM quesail_desktop_infra)
endif()

add_library(quesail_desktop INTERFACE)
if(APPLE OR MSVC)
    target_link_libraries(quesail_desktop INTERFACE
        quesail_desktop_core quesail_desktop_design quesail_desktop_transfer quesail_desktop_infra quesail_desktop_editor quesail_desktop_ui quesail_dba quesail_ai quesail_datagen quesail_compare quesail_migration)
else()
    target_link_libraries(quesail_desktop INTERFACE
        "$<LINK_GROUP:RESCAN,quesail_desktop_core,quesail_desktop_design,quesail_desktop_transfer,quesail_desktop_infra,quesail_desktop_editor,quesail_desktop_ui,quesail_dba,quesail_ai,quesail_datagen,quesail_compare,quesail_migration>")
endif()

set(quesail_icon_resources
    resources/connection/connection_icons.qrc
    resources/database-icons/database_icons.qrc
    resources/navigation-icons/navigation_icons.qrc
    resources/action-icons/action_icons.qrc)
set(quesail_desktop_sources apps/desktop/main.cpp)
if(QUESAIL_HARMONYOS)
    qt_add_executable(quesail MANUAL_FINALIZATION ${quesail_desktop_sources})
else()
    add_executable(quesail MACOSX_BUNDLE ${quesail_desktop_sources})
endif()
target_link_libraries(quesail PRIVATE quesail_desktop)

if(APPLE)
    set(quesail_mac_icon resources/branding/quesail.icns)
    set_source_files_properties(${quesail_mac_icon} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(quesail PRIVATE ${quesail_mac_icon})
    set_property(TARGET quesail PROPERTY MACOSX_BUNDLE_ICON_FILE quesail.icns)
    set_property(TARGET quesail PROPERTY MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/Info.plist.in")
endif()

# The runtime icon must exist on macOS too; an empty QIcon replaces the native
# application icon with the generic process icon in system UI.
target_sources(quesail PRIVATE resources/branding/quesail.qrc ${quesail_icon_resources})
set_property(TARGET quesail PROPERTY AUTORCC ON)
quesail_apply_host_qt_tools(quesail)

if(WIN32)
    enable_language(RC)
    set(quesail_win_icon "${CMAKE_CURRENT_SOURCE_DIR}/resources/branding/quesail.ico")
    configure_file(resources/branding/quesail.rc.in quesail.rc @ONLY)
    set(quesail_win_resource "${CMAKE_CURRENT_BINARY_DIR}/quesail.rc")
    set_source_files_properties("${quesail_win_resource}" PROPERTIES OBJECT_DEPENDS "${quesail_win_icon}")
    target_sources(quesail PRIVATE "${quesail_win_resource}")
endif()

if(QUESAIL_WIN7 AND MINGW)
    target_link_options(quesail PRIVATE "-Wl,--major-subsystem-version,6,--minor-subsystem-version,${quesail_win_minor}")
elseif(QUESAIL_WIN7 AND MSVC)
    target_link_options(quesail PRIVATE "/SUBSYSTEM:WINDOWS,6.0${quesail_win_minor}")
endif()

if(QUESAIL_HARMONYOS)
    math(EXPR quesail_hap_version_code
        "${PROJECT_VERSION_MAJOR} * 1000000 + ${PROJECT_VERSION_MINOR} * 1000 + ${PROJECT_VERSION_PATCH}")
    set_target_properties(quesail PROPERTIES
        QT_HARMONYOS_APP_BUNDLE_NAME "app.quesail.database"
        QT_HARMONYOS_APP_LABEL "Quesail"
        QT_HARMONYOS_APP_VERSION_NAME "${PROJECT_VERSION}"
        QT_HARMONYOS_APP_VERSION_CODE "${quesail_hap_version_code}")
    qt_add_harmonyos_permission(quesail NAME ohos.permission.INTERNET)
    qt_finalize_target(quesail)
endif()

if(APPLE AND QUESAIL_OCEANBASE_CLIENT_ROOT)
    add_custom_command(TARGET quesail POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_BUNDLE_DIR:quesail>/Contents/Frameworks"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${quesail_obclient_runtime}"
            "$<TARGET_BUNDLE_DIR:quesail>/Contents/Frameworks/${quesail_obclient_name}")
endif()

set_target_properties(quesail PROPERTIES
    MACOSX_BUNDLE_BUNDLE_NAME "Quesail"
    MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
    MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION}"
    MACOSX_BUNDLE_GUI_IDENTIFIER "app.quesail.database"
    WIN32_EXECUTABLE TRUE)

if(QUESAIL_SHARED_CORE)
    if(APPLE)
        set_target_properties(quesail PROPERTIES
            BUILD_RPATH "${CMAKE_BINARY_DIR}"
            INSTALL_RPATH "@executable_path/../Frameworks")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        set_target_properties(quesail PROPERTIES INSTALL_RPATH "$ORIGIN/../lib/quesail")
    endif()
endif()
if(TARGET quesail_driver_plugins)
    add_dependencies(quesail quesail_driver_plugins)
endif()
