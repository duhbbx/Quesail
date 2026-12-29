#pragma once
#include "quesail/database_tools.hpp"
#include "quesail/package_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include "main_window.hpp"
#include "quesail/pii_masking.hpp"
#include <QStyleHints>
#include "quesail/agent_desktop.hpp"
#include "ai_assistant.hpp"
#include "agent_mcp_settings.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/ssh_session.hpp"
#include "query_snippet_controller.hpp"
#include "database_job.hpp"
#include "mysql_accounts_pane.hpp"
#include "server_accounts_pane.hpp"
#include "export_paths.hpp"
#include "hover_details.hpp"
#include "application_help.hpp"
#include "components.hpp"
#include "connection_controller.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include "editor_sql_tools.hpp"
#include "er_pane.hpp"
#include "event_workspace.hpp"
#include "object_design_pane.hpp"
#include "ssh_forward_pane.hpp"
#include "comm_pane.hpp"
#include "object_storage_pane.hpp"
#include "server_ops_pane.hpp"
#include "schema_compare_pane.hpp"
#include "data_compare_pane.hpp"
#include "batch_compile_pane.hpp"
#include "query_history_pane.hpp"
#include "import_wizard_dialog.hpp"
#include "data_transfer_pane.hpp"
#include "db_monitor_pane.hpp"
#include "server_dashboard_pane.hpp"
#include "file_analytics_pane.hpp"
#include "lineage_plan_pane.hpp"
#include "federated_query_pane.hpp"
#include "multi_query_pane.hpp"
#include "visual_query_builder_pane.hpp"
#include "bi_dashboard_pane.hpp"
#include "automation_pane.hpp"
#include "pii_masking_dialog.hpp"
#include "team_sync_dialog.hpp"
#include "git_workspace_pane.hpp"
#include "git_workspace_controller.hpp"
#include "query_pane_git_bar.hpp"
#include "script_repo_sidebar.hpp"
#include "script_repo_dock.hpp"
#include "top_utility_toolbar.hpp"
#include "keymap_dialog.hpp"
#include "cloud_secret_dialog.hpp"
#include "update_dialog.hpp"
#include "main_window_updates.hpp"
#include "olap_table_design_pane.hpp"
#include "infra_browser_pane.hpp"
#include "search_workbench_pane.hpp"
#include "data_generator_pane.hpp"
#include "plugin_manager_dialog.hpp"
#include "mq_ssh_tools_dialog.hpp"
#include "health_recovery_pane.hpp"
#include "modern_db_workbench_pane.hpp"
#include "ssh_network_profiles_dialog.hpp"
#include "custom_jdbc_dialog.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ui_theme.hpp"
#include "quesail/version.hpp"
#include "quesail/pii_masking.hpp"
#include "quesail/team_sync.hpp"
#include "quesail/query_history.hpp"
#include "metadata_controller.hpp"
#include "preferences_widgets.hpp"
#include "namespace_dialog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "navigation_pane.hpp"
#include "objects_pane.hpp"
#include "query_pane.hpp"
#include "query_session_controller.hpp"
#include "quick_action_icons.hpp"
#include "quick_entry_bar.hpp"
#include "quick_jump_dialog.hpp"
#include "result_model.hpp"
#include "source_pane.hpp"
#include "ssh_pane.hpp"
#include "redis_browser_pane.hpp"
#include "redis_workspace_tools.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "debug_pane.hpp"
#include "sql_formatting.hpp"
#include "startup_timing.hpp"
#include "ui_i18n_filter.hpp"
#include "table_design_controller.hpp"
#include "table_pane.hpp"
#include "table_report_dialog.hpp"
#include "table_task_dialog.hpp"
#include "task_center.hpp"
#include "memory_monitor_dialog.hpp"
#include "quesail/memory_diagnostics.hpp"
#include "workspace_session_store.hpp"
#include <QCoreApplication>
#include <QEvent>
#include <QRegularExpression>
#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QLockFile>
#include <QMenuBar>
#include "message_dialog.hpp"
#include <QMimeData>
#include <QProcess>
#include <QScopeGuard>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <utility>


namespace quesail::desktop::main_window_detail {

inline QToolButton *button(const QString &text, const QString &objectName = {}) {
    return new quesail::ui::Button(text, objectName);
}

inline QByteArray connectionsDigest(const QString &dataDirectory) {
    try {
        const auto bytes = quesail::LocalStore(quesail::localStorePath(dataDirectory))
                               .document("connections");
        if (!bytes)
            return {};
        return QCryptographicHash::hash(*bytes, QCryptographicHash::Sha256);
    } catch (...) {
        return {};
    }
}

inline bool isInInactiveTabPage(const QWidget *w, const QTabWidget *tabs) {
    if (!w || !tabs)
        return false;
    const QWidget *current = tabs->currentWidget();
    for (const QWidget *p = w; p; p = p->parentWidget()) {
        if (p == current)
            return false;
        if (tabs->indexOf(const_cast<QWidget *>(p)) >= 0)
            return true;
    }
    return false;
}

} // namespace quesail::desktop::main_window_detail
