package db

import (
	"context"
	"fmt"
	"time"
)

const migrationV11ID = "0011_enterprise_next_v11"

func enterpriseNextTables() []TableSpec {
	return []TableSpec{
		{
			Name: "er_model_project",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "model_name", Type: "VARCHAR(128)", NotNull: true},
				{Name: "driver_key", Type: "VARCHAR(48)", NotNull: true},
				{Name: "database_name", Type: "VARCHAR(128)"},
				{Name: "schema_name", Type: "VARCHAR(128)"},
				{Name: "description", Type: "VARCHAR(512)"},
				{Name: "version_no", Type: "INTEGER", NotNull: true},
				{Name: "model_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
				{Name: "updated_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "er_model_snapshot",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "model_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "version_no", Type: "INTEGER", NotNull: true},
				{Name: "note", Type: "VARCHAR(255)"},
				{Name: "model_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "org_sync_run",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "provider", Type: "VARCHAR(32)", NotNull: true},
				{Name: "trigger_mode", Type: "VARCHAR(32)", NotNull: true},
				{Name: "total_fetched", Type: "INTEGER", NotNull: true},
				{Name: "created_users", Type: "INTEGER", NotNull: true},
				{Name: "updated_users", Type: "INTEGER", NotNull: true},
				{Name: "disabled_users", Type: "INTEGER", NotNull: true},
				{Name: "revoked_grants", Type: "INTEGER", NotNull: true},
				{Name: "revoked_sessions", Type: "INTEGER", NotNull: true},
				{Name: "status", Type: "VARCHAR(32)", NotNull: true},
				{Name: "detail", Type: "CLOB_TEXT"},
				{Name: "actor_username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "jit_revocation_log",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "session_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "session_no", Type: "VARCHAR(48)", NotNull: true},
				{Name: "user_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "username", Type: "VARCHAR(64)", NotNull: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "asset_name", Type: "VARCHAR(128)"},
				{Name: "reason", Type: "VARCHAR(255)"},
				{Name: "killed_sessions", Type: "INTEGER", NotNull: true},
				{Name: "kill_details", Type: "CLOB_TEXT"},
				{Name: "revoked_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "revoked_ms", Type: "BIGINT", NotNull: true},
			},
		},
		{
			Name: "aiops_incident_report",
			Columns: []ColumnSpec{
				{Name: "id", Type: "VARCHAR(36)", NotNull: true, PrimaryKey: true},
				{Name: "asset_id", Type: "VARCHAR(36)", NotNull: true},
				{Name: "asset_name", Type: "VARCHAR(128)"},
				{Name: "trigger_kind", Type: "VARCHAR(48)", NotNull: true},
				{Name: "severity", Type: "VARCHAR(24)", NotNull: true},
				{Name: "summary", Type: "VARCHAR(512)", NotNull: true},
				{Name: "root_causes_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "drafts_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "evidence_json", Type: "CLOB_TEXT", NotNull: true},
				{Name: "created_by", Type: "VARCHAR(64)", NotNull: true},
				{Name: "created_ms", Type: "BIGINT", NotNull: true},
			},
		},
	}
}

func enterpriseNextIndexes() []IndexSpec {
	return []IndexSpec{
		{Name: "idx_er_model_updated", Table: "er_model_project", Columns: []string{"updated_ms"}},
		{Name: "idx_er_snap_model", Table: "er_model_snapshot", Columns: []string{"model_id", "version_no"}},
		{Name: "idx_org_sync_time", Table: "org_sync_run", Columns: []string{"created_ms"}},
		{Name: "idx_jit_rev_time", Table: "jit_revocation_log", Columns: []string{"revoked_ms"}},
		{Name: "idx_aiops_asset", Table: "aiops_incident_report", Columns: []string{"asset_id", "created_ms"}},
	}
}

func (s *Store) migrateEnterpriseNext(ctx context.Context) error {
	for _, tbl := range enterpriseNextTables() {
		if err := s.ensureTable(ctx, tbl); err != nil {
			return fmt.Errorf("ensure table %s: %w", tbl.Name, err)
		}
	}
	for _, idx := range enterpriseNextIndexes() {
		if err := s.ensureIndex(ctx, idx); err != nil {
			return fmt.Errorf("ensure index %s: %w", idx.Name, err)
		}
	}
	var count int
	if err := s.queryRow(ctx, "SELECT COUNT(*) FROM schema_migrations WHERE version_id = ?", migrationV11ID).Scan(&count); err == nil && count == 0 {
		_, _ = s.execWrite(ctx, "INSERT INTO schema_migrations (version_id, applied_ms) VALUES (?, ?)", migrationV11ID, time.Now().UnixMilli())
	}
	return nil
}
