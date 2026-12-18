package db

import (
	"fmt"
	"strings"
)

// ColumnSpec defines a portable table column.
type ColumnSpec struct {
	Name       string
	Type       string
	NotNull    bool
	PrimaryKey bool
	Unique     bool
}

// IndexSpec defines a non-unique secondary index.
type IndexSpec struct {
	Name    string
	Table   string
	Columns []string
}

// TableSpec defines a portable metadata table.
type TableSpec struct {
	Name    string
	Columns []ColumnSpec
}

// CoreTables lists all 17 core tables from docs/specs/web-db-schema-v1.md plus sys_setting.
func CoreTables() []TableSpec {
	return []TableSpec{
		{
			Name: "schema_migrations",
			Columns: []ColumnSpec{
				{Name: "version_id", Type: "VARCHAR(32)", NotNull: true, PrimaryKey: true},
				{Name: "applied_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_user",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true, Unique: true},
				{Name: "display_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "email", Type: "VARCHAR(128)"},
				{Name: "pw_hash", Type: "VARCHAR(255)"},
				{Name: "auth_source", Type: "VARCHAR(24)", NotNull: true},
				{Name: "is_active", Type: "SMALLINT", NotNull: true},
				{Name: "must_reset_pw", Type: "SMALLINT", NotNull: true},
				{Name: "fail_attempts", Type: "INTEGER", NotNull: true},
				{Name: "locked_until_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_role",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "role_code", Type: "VARCHAR(48)", NotNull: true, Unique: true},
				{Name: "role_name", Type: "VARCHAR(64)", NotNull: true},
				{Name: "is_builtin", Type: "SMALLINT", NotNull: true},
				{Name: "perms_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_user_role",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "role_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "project_id", Type: "VARCHAR(36)"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_project",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "proj_code", Type: "VARCHAR(48)", NotNull: true, Unique: true},
				{Name: "proj_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "remark", Type: "VARCHAR(512)"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_project_member",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "project_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "is_owner", Type: "SMALLINT", NotNull: true},
				{Name: "scope_json", Type: "CLOB_TEXT"},
				{Name: "expire_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "data_asset",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "project_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "asset_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "asset_kind", Type: "VARCHAR(24)", NotNull: true},
				{Name: "driver_key", Type: "VARCHAR(48)", NotNull: true},
				{Name: "env_tier", Type: "VARCHAR(16)", NotNull: true},
				{Name: "host", Type: "VARCHAR(255)", NotNull: true},
				{Name: "port", Type: "INTEGER", NotNull: true},
				{Name: "db_name", Type: "VARCHAR(128)"},
				{Name: "username", Type: "VARCHAR(128)"},
				{Name: "secret_blob", Type: "CLOB_TEXT"},
				{Name: "read_only", Type: "SMALLINT", NotNull: true},
				{Name: "rec_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "network_zone_id", Type: "VARCHAR(36)"},
				{Name: "jump_profile_id", Type: "VARCHAR(36)"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "env_policy",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "env_tier", Type: "VARCHAR(16)", NotNull: true, Unique: true},
				{Name: "watermark_on", Type: "SMALLINT", NotNull: true},
				{Name: "watermark_text", Type: "VARCHAR(128)"},
				{Name: "require_ticket", Type: "SMALLINT", NotNull: true},
				{Name: "allow_direct_ddl", Type: "SMALLINT", NotNull: true},
				{Name: "ssh_rec_default", Type: "SMALLINT", NotNull: true},
				{Name: "export_row_cap", Type: "INTEGER", NotNull: true},
				{Name: "policy_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "ssh_cmd_rule",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "rule_name", Type: "VARCHAR(96)", NotNull: true},
				{Name: "pattern", Type: "VARCHAR(255)", NotNull: true},
				{Name: "env_tier", Type: "VARCHAR(16)", NotNull: true},
				{Name: "action_mode", Type: "VARCHAR(16)", NotNull: true},
				{Name: "is_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "remark", Type: "VARCHAR(255)"},
			},
		},
		{
			Name: "workflow_tpl",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "tpl_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "project_id", Type: "VARCHAR(36)"},
				{Name: "active_ver_id", Type: "VARCHAR(36)"},
				{Name: "is_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "match_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "workflow_ver",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "tpl_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "ver_num", Type: "INTEGER", NotNull: true},
				{Name: "graph_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(36)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sql_ticket",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "ticket_no", Type: "VARCHAR(32)", NotNull: true, Unique: true},
				{Name: "ticket_kind", Type: "VARCHAR(24)", NotNull: true},
				{Name: "project_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "env_tier", Type: "VARCHAR(16)", NotNull: true},
				{Name: "applicant_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "workflow_ver_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "cur_node_id", Type: "VARCHAR(64)"},
				{Name: "ticket_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "risk_level", Type: "VARCHAR(16)", NotNull: true},
				{Name: "title", Type: "VARCHAR(200)", NotNull: true},
				{Name: "payload_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "policy_json", Type: "CLOB_TEXT"},
				{Name: "rollback_sql", Type: "CLOB_TEXT"},
				{Name: "exec_log_json", Type: "CLOB_TEXT"},
				{Name: "sched_exec_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "ticket_approval",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "ticket_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "node_id", Type: "VARCHAR(64)", NotNull: true},
				{Name: "approver_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "decision", Type: "VARCHAR(24)", NotNull: true},
				{Name: "remark", Type: "VARCHAR(512)"},
				{Name: "decided_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "ticket_notification_ack",
			Columns: []ColumnSpec{
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "ticket_id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "ack_state", Type: "VARCHAR(24)", NotNull: true, PrimaryKey: true},
				{Name: "ack_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "user_notification",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "category", Type: "VARCHAR(32)", NotNull: true},
				{Name: "severity", Type: "VARCHAR(16)", NotNull: true},
				{Name: "title", Type: "VARCHAR(200)", NotNull: true},
				{Name: "body", Type: "VARCHAR(1000)"},
				{Name: "ref_kind", Type: "VARCHAR(32)"},
				{Name: "ref_id", Type: "VARCHAR(64)"},
				{Name: "is_read", Type: "SMALLINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "read_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "inspect_schedule",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "cron_expr", Type: "VARCHAR(64)", NotNull: true},
				{Name: "is_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "webhook_url", Type: "VARCHAR(512)"},
				{Name: "last_run_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "inspect_report",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "schedule_id", Type: "VARCHAR(36)"},
				{Name: "score", Type: "INTEGER", NotNull: true},
				{Name: "summary_txt", Type: "VARCHAR(512)", NotNull: true},
				{Name: "report_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "triggered_by", Type: "VARCHAR(36)", NotNull: true},
				{Name: "captured_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "audit_log",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "user_id", Type: "VARCHAR(36)"},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "env_tier", Type: "VARCHAR(16)"},
				{Name: "op_kind", Type: "VARCHAR(24)", NotNull: true},
				{Name: "op_action", Type: "VARCHAR(64)", NotNull: true},
				{Name: "risk_level", Type: "VARCHAR(16)", NotNull: true},
				{Name: "client_ip", Type: "VARCHAR(64)"},
				{Name: "detail_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "chain_seq", Type: "BIGINT"},
				{Name: "prev_hash", Type: "VARCHAR(64)"},
				{Name: "row_hash", Type: "VARCHAR(64)"},
			},
		},
		{
			Name: "ssh_recording",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "env_tier", Type: "VARCHAR(16)", NotNull: true},
				{Name: "storage_key", Type: "VARCHAR(255)", NotNull: true},
				{Name: "file_bytes", Type: "BIGINT", NotNull: true},
				{Name: "duration_ms", Type: "BIGINT", NotNull: true},
				{Name: "truncated", Type: "SMALLINT", NotNull: true},
				{Name: "started_ms", Type: "BIGINT", NotNull: true},
				{Name: "ended_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_setting",
			Columns: []ColumnSpec{
				{Name: "setting_key", Type: "VARCHAR(64)", NotNull: true, PrimaryKey: true},
				{Name: "setting_val", Type: "CLOB_TEXT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "saved_query",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "title", Type: "VARCHAR(160)", NotNull: true},
				{Name: "description", Type: "VARCHAR(512)"},
				{Name: "sql_text", Type: "CLOB_TEXT", NotNull: true},
				{Name: "tags_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "visibility", Type: "VARCHAR(16)", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "migration_job",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "job_name", Type: "VARCHAR(160)", NotNull: true},
				{Name: "source_asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "target_asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "source_db", Type: "VARCHAR(128)"},
				{Name: "target_db", Type: "VARCHAR(128)"},
				{Name: "tables_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "options_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "job_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "total_tables", Type: "INTEGER", NotNull: true},
				{Name: "done_tables", Type: "INTEGER", NotNull: true},
				{Name: "total_rows", Type: "BIGINT", NotNull: true},
				{Name: "migrated_rows", Type: "BIGINT", NotNull: true},
				{Name: "progress_pct", Type: "INTEGER", NotNull: true},
				{Name: "logs_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "generated_sql", Type: "CLOB_TEXT"},
				{Name: "error_msg", Type: "CLOB_TEXT"},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "export_job",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "format", Type: "VARCHAR(16)", NotNull: true},
				{Name: "sql_text", Type: "CLOB_TEXT", NotNull: true},
				{Name: "file_path", Type: "VARCHAR(512)"},
				{Name: "row_count", Type: "BIGINT", NotNull: true},
				{Name: "mask_count", Type: "INTEGER", NotNull: true},
				{Name: "job_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "error_msg", Type: "CLOB_TEXT"},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "scheduled_sql_job",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "job_name", Type: "VARCHAR(160)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "cron_expr", Type: "VARCHAR(64)", NotNull: true},
				{Name: "sql_text", Type: "CLOB_TEXT", NotNull: true},
				{Name: "channel_id", Type: "VARCHAR(36)"},
				{Name: "enabled", Type: "SMALLINT", NotNull: true},
				{Name: "last_run_ms", Type: "BIGINT", NotNull: true},
				{Name: "last_status", Type: "VARCHAR(24)"},
				{Name: "last_summary", Type: "CLOB_TEXT"},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "notification_channel",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "channel_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "channel_type", Type: "VARCHAR(24)", NotNull: true},
				{Name: "webhook_url", Type: "VARCHAR(512)", NotNull: true},
				{Name: "secret_token", Type: "VARCHAR(255)"},
				{Name: "enabled", Type: "SMALLINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "user_mfa",
			Columns: []ColumnSpec{
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "secret_blob", Type: "CLOB_TEXT", NotNull: true},
				{Name: "enabled", Type: "SMALLINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "ticket_schedule",
			Columns: []ColumnSpec{
				{Name: "ticket_id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "scheduled_ms", Type: "BIGINT", NotNull: true},
				{Name: "window_label", Type: "VARCHAR(128)"},
				{Name: "sched_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "error_msg", Type: "CLOB_TEXT"},
				{Name: "scheduled_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "asset_privacy",
			Columns: []ColumnSpec{
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "hide_endpoint", Type: "SMALLINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "user_asset_grant",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "database_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "schema_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "access_mode", Type: "VARCHAR(24)", NotNull: true},
				{Name: "expire_ms", Type: "BIGINT", NotNull: true},
				{Name: "granted_by", Type: "VARCHAR(36)", NotNull: true},
				{Name: "remark", Type: "VARCHAR(512)"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "db_access_request",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "request_no", Type: "VARCHAR(32)", NotNull: true, Unique: true},
				{Name: "applicant_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "applicant_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "requested_scope", Type: "VARCHAR(512)", NotNull: true},
				{Name: "access_mode", Type: "VARCHAR(24)", NotNull: true},
				{Name: "expire_hours", Type: "INTEGER", NotNull: true},
				{Name: "reason", Type: "CLOB_TEXT", NotNull: true},
				{Name: "req_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "reviewer_id", Type: "VARCHAR(36)"},
				{Name: "reviewer_name", Type: "VARCHAR(128)"},
				{Name: "review_remark", Type: "VARCHAR(512)"},
				{Name: "granted_json", Type: "CLOB_TEXT"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
				{Name: "decided_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sensitive_column_tag",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "db_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "schema_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "tbl_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "col_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "category", Type: "VARCHAR(32)", NotNull: true},
				{Name: "sensitivity_lvl", Type: "VARCHAR(16)", NotNull: true},
				{Name: "mask_algo", Type: "VARCHAR(32)", NotNull: true},
				{Name: "keep_prefix", Type: "INTEGER", NotNull: true},
				{Name: "keep_suffix", Type: "INTEGER", NotNull: true},
				{Name: "exempt_roles_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "detect_source", Type: "VARCHAR(24)", NotNull: true},
				{Name: "confidence", Type: "INTEGER", NotNull: true},
				{Name: "is_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "remark", Type: "VARCHAR(512)"},
				{Name: "updated_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "break_glass_session",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "session_no", Type: "VARCHAR(32)", NotNull: true, Unique: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "db_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "schema_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "access_scope", Type: "VARCHAR(32)", NotNull: true},
				{Name: "incident_ref", Type: "VARCHAR(128)", NotNull: true},
				{Name: "reason", Type: "CLOB_TEXT", NotNull: true},
				{Name: "session_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "review_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "reviewer_id", Type: "VARCHAR(36)"},
				{Name: "reviewer_name", Type: "VARCHAR(128)"},
				{Name: "review_note", Type: "VARCHAR(512)"},
				{Name: "mfa_verified", Type: "SMALLINT", NotNull: true},
				{Name: "started_ms", Type: "BIGINT", NotNull: true},
				{Name: "expire_ms", Type: "BIGINT", NotNull: true},
				{Name: "ended_ms", Type: "BIGINT", NotNull: true},
				{Name: "reviewed_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "notification_delivery_log",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "channel_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "channel_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "channel_type", Type: "VARCHAR(24)", NotNull: true},
				{Name: "event_kind", Type: "VARCHAR(48)", NotNull: true},
				{Name: "ref_id", Type: "VARCHAR(64)"},
				{Name: "title", Type: "VARCHAR(200)", NotNull: true},
				{Name: "delivery_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "http_code", Type: "INTEGER", NotNull: true},
				{Name: "latency_ms", Type: "BIGINT", NotNull: true},
				{Name: "error_msg", Type: "CLOB_TEXT"},
				{Name: "payload_preview", Type: "CLOB_TEXT"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "online_ddl_job",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "ticket_id", Type: "VARCHAR(36)"},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "db_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "tbl_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "alter_sql", Type: "CLOB_TEXT", NotNull: true},
				{Name: "ddl_tool", Type: "VARCHAR(32)", NotNull: true},
				{Name: "job_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "progress_pct", Type: "INTEGER", NotNull: true},
				{Name: "copied_rows", Type: "BIGINT", NotNull: true},
				{Name: "total_rows", Type: "BIGINT", NotNull: true},
				{Name: "eta_sec", Type: "INTEGER", NotNull: true},
				{Name: "throttled", Type: "SMALLINT", NotNull: true},
				{Name: "max_load", Type: "VARCHAR(128)"},
				{Name: "critical_load", Type: "VARCHAR(128)"},
				{Name: "chunk_size", Type: "INTEGER", NotNull: true},
				{Name: "cutover_mode", Type: "VARCHAR(24)", NotNull: true},
				{Name: "socket_path", Type: "VARCHAR(255)"},
				{Name: "cmd_preview", Type: "CLOB_TEXT"},
				{Name: "logs_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "error_msg", Type: "CLOB_TEXT"},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "wire_proxy_token",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "token_prefix", Type: "VARCHAR(24)", NotNull: true},
				{Name: "token_hash", Type: "VARCHAR(128)", NotNull: true, Unique: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "db_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "access_mode", Type: "VARCHAR(16)", NotNull: true},
				{Name: "protocol_kind", Type: "VARCHAR(24)", NotNull: true},
				{Name: "token_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "expire_ms", Type: "BIGINT", NotNull: true},
				{Name: "conn_count", Type: "INTEGER", NotNull: true},
				{Name: "last_used_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "edge_agent",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "agent_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "zone_id", Type: "VARCHAR(64)", NotNull: true},
				{Name: "token_hash", Type: "VARCHAR(128)", NotNull: true, Unique: true},
				{Name: "agent_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "agent_ver", Type: "VARCHAR(32)"},
				{Name: "host_name", Type: "VARCHAR(128)"},
				{Name: "remote_ip", Type: "VARCHAR(64)"},
				{Name: "active_tunnels", Type: "INTEGER", NotNull: true},
				{Name: "last_hb_ms", Type: "BIGINT", NotNull: true},
				{Name: "remark", Type: "VARCHAR(512)"},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "ticket_dml_snapshot",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "ticket_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "schema_name", Type: "VARCHAR(128)"},
				{Name: "table_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "operation", Type: "VARCHAR(16)", NotNull: true},
				{Name: "row_count", Type: "INTEGER", NotNull: true},
				{Name: "snapshot_blob", Type: "CLOB_TEXT"},
				{Name: "rollback_sql", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "release_pipeline",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "release_no", Type: "VARCHAR(32)", NotNull: true, Unique: true},
				{Name: "title", Type: "VARCHAR(255)", NotNull: true},
				{Name: "description", Type: "VARCHAR(512)"},
				{Name: "ticket_kind", Type: "VARCHAR(32)", NotNull: true},
				{Name: "sql_script", Type: "CLOB_TEXT", NotNull: true},
				{Name: "stages_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "cur_stage", Type: "INTEGER", NotNull: true},
				{Name: "release_state", Type: "VARCHAR(24)", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "schema_drift_check",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "baseline_asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "baseline_db", Type: "VARCHAR(128)"},
				{Name: "baseline_schema", Type: "VARCHAR(128)"},
				{Name: "target_asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "target_db", Type: "VARCHAR(128)"},
				{Name: "target_schema", Type: "VARCHAR(128)"},
				{Name: "cron_expr", Type: "VARCHAR(64)"},
				{Name: "notify_channel_id", Type: "VARCHAR(36)"},
				{Name: "is_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "last_state", Type: "VARCHAR(24)"},
				{Name: "last_drift_count", Type: "INTEGER", NotNull: true},
				{Name: "last_diff_json", Type: "CLOB_TEXT"},
				{Name: "last_run_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "data_archive_job",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "schema_name", Type: "VARCHAR(128)"},
				{Name: "source_table", Type: "VARCHAR(128)", NotNull: true},
				{Name: "target_table", Type: "VARCHAR(128)", NotNull: true},
				{Name: "time_column", Type: "VARCHAR(128)", NotNull: true},
				{Name: "retain_days", Type: "INTEGER", NotNull: true},
				{Name: "extra_where", Type: "VARCHAR(512)"},
				{Name: "batch_size", Type: "INTEGER", NotNull: true},
				{Name: "sleep_ms", Type: "INTEGER", NotNull: true},
				{Name: "delete_source", Type: "SMALLINT", NotNull: true},
				{Name: "cron_expr", Type: "VARCHAR(64)"},
				{Name: "is_enabled", Type: "SMALLINT", NotNull: true},
				{Name: "last_state", Type: "VARCHAR(24)"},
				{Name: "last_archived_rows", Type: "BIGINT", NotNull: true},
				{Name: "last_deleted_rows", Type: "BIGINT", NotNull: true},
				{Name: "last_error", Type: "CLOB_TEXT"},
				{Name: "last_run_ms", Type: "BIGINT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "data_access_policy",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", PrimaryKey: true},
				{Name: "name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)"},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "schema_name", Type: "VARCHAR(128)"},
				{Name: "table_name", Type: "VARCHAR(128)"},
				{Name: "subject_type", Type: "VARCHAR(16)", NotNull: true},
				{Name: "subject_id", Type: "VARCHAR(128)", NotNull: true},
				{Name: "denied_columns_json", Type: "CLOB_TEXT"},
				{Name: "row_filter_expr", Type: "CLOB_TEXT"},
				{Name: "enabled", Type: "SMALLINT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "sys_dist_lock",
			Columns: []ColumnSpec{
				{Name: "lock_key", Type: "VARCHAR(128)", PrimaryKey: true},
				{Name: "owner_id", Type: "VARCHAR(128)", NotNull: true},
				{Name: "lease_until_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
	}
}

// CoreIndexes lists all secondary indexes matching web-db-schema-v1.md.
func CoreIndexes() []IndexSpec {
	return []IndexSpec{
		{Name: "idx_ur_user", Table: "sys_user_role", Columns: []string{"user_id"}},
		{Name: "idx_ur_role", Table: "sys_user_role", Columns: []string{"role_id"}},
		{Name: "idx_pm_proj", Table: "sys_project_member", Columns: []string{"project_id"}},
		{Name: "idx_pm_user", Table: "sys_project_member", Columns: []string{"user_id"}},
		{Name: "idx_asset_proj", Table: "data_asset", Columns: []string{"project_id"}},
		{Name: "idx_wfv_tpl", Table: "workflow_ver", Columns: []string{"tpl_id"}},
		{Name: "idx_tkt_proj", Table: "sql_ticket", Columns: []string{"project_id"}},
		{Name: "idx_tkt_state", Table: "sql_ticket", Columns: []string{"ticket_state"}},
		{Name: "idx_ta_tkt", Table: "ticket_approval", Columns: []string{"ticket_id"}},
		{Name: "idx_tna_user", Table: "ticket_notification_ack", Columns: []string{"user_id", "ack_state"}},
		{Name: "idx_unotif_user", Table: "user_notification", Columns: []string{"user_id", "is_read", "created_ms"}},
		{Name: "idx_is_asset", Table: "inspect_schedule", Columns: []string{"asset_id"}},
		{Name: "idx_ir_asset", Table: "inspect_report", Columns: []string{"asset_id"}},
		{Name: "idx_ir_time", Table: "inspect_report", Columns: []string{"captured_ms"}},
		{Name: "idx_aud_user", Table: "audit_log", Columns: []string{"user_id"}},
		{Name: "idx_aud_time", Table: "audit_log", Columns: []string{"created_ms"}},
		{Name: "idx_aud_chain", Table: "audit_log", Columns: []string{"chain_seq"}},
		{Name: "idx_rec_asset", Table: "ssh_recording", Columns: []string{"asset_id"}},
		{Name: "idx_sq_owner", Table: "saved_query", Columns: []string{"created_by"}},
		{Name: "idx_mig_time", Table: "migration_job", Columns: []string{"created_ms"}},
		{Name: "idx_exp_time", Table: "export_job", Columns: []string{"created_ms"}},
		{Name: "idx_exp_user", Table: "export_job", Columns: []string{"created_by"}},
		{Name: "idx_ssql_asset", Table: "scheduled_sql_job", Columns: []string{"asset_id"}},
		{Name: "idx_tsch_state", Table: "ticket_schedule", Columns: []string{"sched_state", "scheduled_ms"}},
		{Name: "idx_uag_user", Table: "user_asset_grant", Columns: []string{"user_id"}},
		{Name: "idx_uag_asset", Table: "user_asset_grant", Columns: []string{"asset_id"}},
		{Name: "idx_uag_ua", Table: "user_asset_grant", Columns: []string{"user_id", "asset_id"}},
		{Name: "idx_dar_applicant", Table: "db_access_request", Columns: []string{"applicant_id"}},
		{Name: "idx_dar_state", Table: "db_access_request", Columns: []string{"req_state"}},
		{Name: "idx_sct_asset", Table: "sensitive_column_tag", Columns: []string{"asset_id"}},
		{Name: "idx_sct_cat", Table: "sensitive_column_tag", Columns: []string{"category"}},
		{Name: "idx_bgs_user", Table: "break_glass_session", Columns: []string{"user_id"}},
		{Name: "idx_bgs_asset", Table: "break_glass_session", Columns: []string{"asset_id"}},
		{Name: "idx_bgs_state", Table: "break_glass_session", Columns: []string{"session_state", "expire_ms"}},
		{Name: "idx_ndl_chan", Table: "notification_delivery_log", Columns: []string{"channel_id"}},
		{Name: "idx_ndl_time", Table: "notification_delivery_log", Columns: []string{"created_ms"}},
		{Name: "idx_oddl_asset", Table: "online_ddl_job", Columns: []string{"asset_id"}},
		{Name: "idx_oddl_time", Table: "online_ddl_job", Columns: []string{"created_ms"}},
		{Name: "idx_wpt_user", Table: "wire_proxy_token", Columns: []string{"user_id"}},
		{Name: "idx_wpt_hash", Table: "wire_proxy_token", Columns: []string{"token_hash"}},
		{Name: "idx_wpt_state", Table: "wire_proxy_token", Columns: []string{"token_state", "expire_ms"}},
		{Name: "idx_ea_zone", Table: "edge_agent", Columns: []string{"zone_id"}},
		{Name: "idx_ea_state", Table: "edge_agent", Columns: []string{"agent_state"}},
		{Name: "idx_tds_tkt", Table: "ticket_dml_snapshot", Columns: []string{"ticket_id"}},
		{Name: "idx_rp_state", Table: "release_pipeline", Columns: []string{"release_state"}},
		{Name: "idx_sdc_tgt", Table: "schema_drift_check", Columns: []string{"target_asset_id"}},
		{Name: "idx_daj_asset", Table: "data_archive_job", Columns: []string{"asset_id"}},
		{Name: "idx_dap_asset", Table: "data_access_policy", Columns: []string{"asset_id", "enabled"}},
	}
}

// BuildCreateTableDDL renders a portable CREATE TABLE DDL statement for the given dialect.
func BuildCreateTableDDL(d Dialect, tbl TableSpec, ifNotExists bool) string {
	var cols []string
	var pks []string
	for _, c := range tbl.Columns {
		colLine := fmt.Sprintf("  %s %s", c.Name, d.MapType(c.Type))
		if c.NotNull {
			colLine += " NOT NULL"
		}
		if c.Unique && !c.PrimaryKey {
			colLine += " UNIQUE"
		}
		cols = append(cols, colLine)
		if c.PrimaryKey {
			pks = append(pks, c.Name)
		}
	}
	if len(pks) > 0 {
		cols = append(cols, fmt.Sprintf("  CONSTRAINT pk_%s PRIMARY KEY (%s)", tbl.Name, strings.Join(pks, ", ")))
	}
	header := "CREATE TABLE "
	if ifNotExists && d != DialectOracle {
		header = "CREATE TABLE IF NOT EXISTS "
	}
	return fmt.Sprintf("%s%s (\n%s\n)%s", header, tbl.Name, strings.Join(cols, ",\n"), d.TableSuffix())
}

// BuildCreateIndexDDL renders a portable CREATE INDEX DDL statement for the given dialect.
func BuildCreateIndexDDL(d Dialect, idx IndexSpec, ifNotExists bool) string {
	clause := "CREATE INDEX "
	if ifNotExists && (d == DialectSQLite || d == DialectPostgreSQL) {
		clause = "CREATE INDEX IF NOT EXISTS "
	}
	return fmt.Sprintf("%s%s ON %s (%s)", clause, idx.Name, idx.Table, strings.Join(idx.Columns, ", "))
}
